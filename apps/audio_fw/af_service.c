/*
 * DSP side of ListenAI's audio binder services, as OpenRTX's c62 audio
 * client uses them (see af_proto.h for the wire format):
 *
 *   ServiceManager     getService(123 | 234)
 *   AudioFlinger       createTrack, openRecord, set/getParameters,
 *                      (set)MasterVolume, (set)MasterMute
 *   AudioPolicyService getOutput, getInput (start/stop/release are local
 *                      stubs in the client, answered anyway)
 *   AudioTrack         getCblk, start, stop, flush, mute, pause, unref
 *   AudioRecord        getCblk, start, stop, unref
 *
 * One output (handle 1), one input (handle 2), one track and one record.
 * All calls arrive as LSF property sets, queued to af_service_task() by the
 * RPC thread (LSF_PROPERTY_CONTEXT_TASK), so handlers may block.
 */
#include "audio_fw.h"
#include "af_proto.h"

#include "xos_msgq.h"
#include "ic_allocator.h"

#include <string.h>

extern IC_Allocator *g_pAllocator;

struct af_state g_af = {
	.master_volume = 1.0f,
	.sampling_rate = PCM_SAMPLE_RATE,
};

#define AF_OUTPUT_HANDLE 1
#define AF_INPUT_HANDLE  2
#define AF_OBJECT_IFACE  1	/* interface ID of the one track / record */

#define SM_BINDER     BINDER_U32(PROPERTY_GROUP_ID_AUDIOFLINGER, ISERVICEMANAGER_PROPERTY, 0)
#define AF_BINDER     BINDER_U32(PROPERTY_GROUP_ID_AUDIOFLINGER, IAUDIOFLINGER_PROPERTY, 0)
#define APS_BINDER    BINDER_U32(PROPERTY_GROUP_ID_AUDIOFLINGER, IAUDIOPOLICYSERVICE_PROPERTY, 0)
#define TRACK_BINDER  BINDER_U32(PROPERTY_GROUP_ID_AUDIOFLINGER, IAUDIOTRACK_PROPERTY, AF_OBJECT_IFACE)
#define RECORD_BINDER BINDER_U32(PROPERTY_GROUP_ID_AUDIOFLINGER, IAUDIORECORD_PROPERTY, AF_OBJECT_IFACE)

/* Control blocks: the client uses the pointer as is, so same address on both cores. */
SHARE_SRAM static audio_track_cblk_t s_track_cblk;
SHARE_SRAM static audio_track_cblk_t s_record_cblk;

/* Track buffer as the client sees it: the whole playback FIFO. */
#define TRACK_FRAME_COUNT (PCM_FRAME_SAMPLES * PCM_FIFO_FRAMES)

/* ---- replies --------------------------------------------------------------- */

static uint32_t s_rpc_count;

/* Zeroed reply block in the CP-alloc / AP-free pool; NULL if the pool is full. */
static void *
rets_alloc(size_t size)
{
	if (size < sizeof(int))
		size = sizeof(int);
	void *p = IC_Allocator_alloc(g_pAllocator, size);

	if (p != NULL)
		memset(p, 0, size);
	return p;
}

/* Flush the reply to shared memory and hand it over as lsf_set()'s result. */
static int
rets_send(void *p, size_t size)
{
	if (p == NULL)
		return 0;
	IC_Sharemem_updateAndDetach(p, size < sizeof(int) ? sizeof(int) : size);
	return (int)p;
}

static int
reply_status(int status)
{
	struct af_status_rets *r = rets_alloc(sizeof(*r));

	diag_word(DW_RPC_RESULT, (uint32_t)status);
	if (r != NULL)
		r->status = status;
	return rets_send(r, sizeof(*r));
}

/* For the calls whose _RETS is one 32-bit value that is not a status. */
static int
reply_u32(uint32_t v)
{
	uint32_t *r = rets_alloc(sizeof(*r));

	diag_word(DW_RPC_RESULT, v);
	if (r != NULL)
		*r = v;
	return rets_send(r, sizeof(*r));
}

static int
reply_binder(int status, uint32_t binder)
{
	struct sm_getService_rets *r = rets_alloc(sizeof(*r));	/* same layout as createTrack/openRecord */

	diag_word(DW_RPC_RESULT, binder);
	if (r != NULL) {
		r->status = status;
		r->binder = binder;
	}
	return rets_send(r, sizeof(*r));
}

/* ---- key=value parameters ------------------------------------------------ */

static int *
param_slot(const char *key, size_t len)
{
	static const struct {
		const char *name;
		int *slot;
	} keys[] = {
		{ "samplingRate",         &g_af.sampling_rate },
		{ "channels",             &g_af.in_channels },
		{ "ADC_PDM_GAIN_A_LEFT",  &g_af.adc_gain_a[0] },
		{ "ADC_PDM_GAIN_D_LEFT",  &g_af.adc_gain_d[0] },
		{ "ADC_PDM_GAIN_A_RIGHT", &g_af.adc_gain_a[1] },
		{ "ADC_PDM_GAIN_D_RIGHT", &g_af.adc_gain_d[1] },
		{ "DAC_GAIN_A_LEFT",      &g_af.dac_gain_a[0] },
		{ "DAC_GAIN_D_LEFT",      &g_af.dac_gain_d[0] },
		{ "DAC_GAIN_A_RIGHT",     &g_af.dac_gain_a[1] },
		{ "DAC_GAIN_D_RIGHT",     &g_af.dac_gain_d[1] },
	};

	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		if (strlen(keys[i].name) == len && memcmp(keys[i].name, key, len) == 0)
			return keys[i].slot;
	return NULL;
}

static bool
parse_int(const char *s, size_t len, int *out)
{
	bool neg = false;
	int v = 0;
	size_t i = 0;

	if (len > 0 && (s[0] == '-' || s[0] == '+')) {
		neg = s[0] == '-';
		i = 1;
	}
	if (i == len)
		return false;
	for (; i < len; i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		v = v * 10 + (s[i] - '0');
	}
	*out = neg ? -v : v;
	return true;
}

/* "k=v;k=v": known integer keys are stored, unknown keys ignored. */
static int
params_set(const char *s, size_t len)
{
	int status = AF_NO_ERROR;
	size_t pos = 0;

	while (pos < len) {
		size_t end = pos;

		while (end < len && s[end] != ';')
			end++;
		size_t eq = pos;

		while (eq < end && s[eq] != '=')
			eq++;
		if (eq < end) {
			int *slot = param_slot(&s[pos], eq - pos);
			int v;

			if (slot != NULL) {
				if (parse_int(&s[eq + 1], end - eq - 1, &v))
					*slot = v;
				else
					status = AF_BAD_VALUE;
			}
		}
		pos = end + 1;
	}
	diag_word(DW_RATE, (uint32_t)g_af.sampling_rate);
	diag_word(DW_CHANNELS, (uint32_t)g_af.in_channels);
	return status;
}

static size_t
fmt_int(char *dst, int v)
{
	char tmp[12];
	size_t n = 0, len = 0;
	unsigned u = v < 0 ? (unsigned)-v : (unsigned)v;

	do {
		tmp[n++] = (char)('0' + u % 10);
		u /= 10;
	} while (u);
	if (v < 0)
		dst[len++] = '-';
	while (n)
		dst[len++] = tmp[--n];
	return len;
}

/* "k;k" -> "k=v;k=v" for the known keys. */
static int
params_get(const char *keys, size_t len)
{
	char out[256];
	size_t olen = 0, pos = 0;

	while (pos < len) {
		size_t end = pos;

		while (end < len && keys[end] != ';')
			end++;
		size_t klen = end - pos;
		int *slot = param_slot(&keys[pos], klen);

		if (slot != NULL && olen + klen + 14 < sizeof(out)) {
			if (olen)
				out[olen++] = ';';
			memcpy(&out[olen], &keys[pos], klen);
			olen += klen;
			out[olen++] = '=';
			olen += fmt_int(&out[olen], *slot);
		}
		pos = end + 1;
	}

	size_t size = sizeof(struct af_getParameters_rets) + olen;
	struct af_getParameters_rets *r = rets_alloc(size);

	if (r != NULL) {
		r->keyValuePairs_bytes = olen;
		memcpy(r + 1, out, olen);
	}
	diag_word(DW_RPC_RESULT, olen);
	return rets_send(r, size);
}

/* ---- control blocks -------------------------------------------------------- */

static void *
cblk_init(audio_track_cblk_t *c, uint32_t frameCount, int streamID, uint8_t out)
{
	memset(c, 0, sizeof(*c));
	c->frameCount = frameCount;
	c->streamID = streamID;
	c->loopStart = 0xFFFFFFFFu;
	c->loopEnd = 0xFFFFFFFFu;
	c->volumeLR = 0x10001000u;	/* unity, 4.12 */
	c->sampleRate = PCM_SAMPLE_RATE;
	c->frameSize = PCM_CHANNELS * PCM_CELL_SIZE;
	c->channels = PCM_CHANNELS;
	c->flowControlFlag = 1;
	c->out = out;
	c->bufferTimeoutMs = MAX_STARTUP_TIMEOUT_MS;
	xthal_dcache_region_writeback(c, sizeof(*c));
	return c;
}

/* Track volume as the client writes it: 4.12 fixed point, left << 16 | right. */
uint32_t
af_track_volume_lr(void)
{
	xthal_dcache_region_invalidate((void *)&s_track_cblk.volumeLR, IC_MAX_DCACHE_LINESIZE);
	return s_track_cblk.volumeLR;
}

/* Underrun indication; flowControlFlag has its own cache line. */
void
af_track_set_flow_control(bool underrun)
{
	s_track_cblk.flowControlFlag = underrun ? 1 : 0;
	xthal_dcache_region_writeback(&s_track_cblk.flowControlFlag, IC_MAX_DCACHE_LINESIZE);
}

/* ---- dispatchers ----------------------------------------------------------- */

static int
sm_call(const struct af_call_hdr *h, size_t size)
{
	const struct sm_getService_args *a = (const void *)h;

	if (h->funcID != ISERVICEMANAGER_GETSERVICE || size < sizeof(*a))
		return reply_binder(AF_INVALID_OPERATION, BINDER_INVALID_PORT);
	if (a->name == AUDIOFLINGER_SERVICENAME)
		return reply_binder(AF_NO_ERROR, AF_BINDER);
	if (a->name == AUDIOPOLICYSERVICE_SERVICENAME)
		return reply_binder(AF_NO_ERROR, APS_BINDER);
	return reply_binder(AF_NAME_NOT_FOUND, BINDER_INVALID_PORT);
}

static int
af_call(const struct af_call_hdr *h, size_t size)
{
	switch (h->funcID) {
	case IAUDIOFLINGER_CREATE_TRACK: {
		const struct af_createTrack_args *a = (const void *)h;

		if (size < sizeof(*a))
			return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);
		/*
		 * sharedBuffer is not checked: AudioTrack_createTrack() forwards its
		 * `void **sharedBuffer` parameter, the address of a local, never NULL.
		 */
		if (a->output != AF_OUTPUT_HANDLE || a->channelCount != PCM_CHANNELS ||
		    a->sampleRate != PCM_SAMPLE_RATE)
			return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);
		g_af.track_running = false;
		g_af.track_flush = true;
		g_af.track_muted = false;
		g_af.track_alive = true;
		cblk_init(&s_track_cblk, TRACK_FRAME_COUNT, 0 /* stream 0 */, 1);
		diag_state();
		return reply_binder(AF_NO_ERROR, TRACK_BINDER);
	}
	case IAUDIOFLINGER_OPEN_RECORD: {
		const struct af_openRecord_args *a = (const void *)h;

		if (size < sizeof(*a))
			return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);
		/* The client always gets the full stereo frame and picks its channels. */
		if (a->input != AF_INPUT_HANDLE || a->sampleRate != PCM_SAMPLE_RATE ||
		    a->channelCount < 1 || a->channelCount > PCM_CHANNELS ||
		    (a->frameCount != 0 && a->frameCount != PCM_FRAME_SAMPLES))
			return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);
		g_af.record_running = false;
#ifndef AUDIO_FW_TEST_TONE
		capture_stop();
#endif
		g_af.record_alive = true;
		/* streamID is relative to the client's input base (3). */
		cblk_init(&s_record_cblk, PCM_FRAME_SAMPLES, 0, 0);
		diag_state();
		return reply_binder(AF_NO_ERROR, RECORD_BINDER);
	}
	case IAUDIOFLINGER_SET_PARAMETERS: {
		const struct af_setParameters_args *a = (const void *)h;

		if (size < sizeof(*a) || size - sizeof(*a) < a->keyValuePairs_bytes)
			return reply_status(AF_BAD_VALUE);
		static uint32_t calls;

		diag_word(DW_PARAM_COUNT, ++calls);
		int status = params_set((const char *)(a + 1), a->keyValuePairs_bytes);

#ifndef AUDIO_FW_TEST_TONE
		/* Live gain changes; before the first record / track start these are no-ops. */
		if (status == AF_NO_ERROR &&
		    (capture_apply_gains() != 0 || playback_apply_gains() != 0))
			status = AF_INVALID_OPERATION;
#endif
		return reply_status(status);
	}
	case IAUDIOFLINGER_GET_PARAMETERS: {
		const struct af_getParameters_args *a = (const void *)h;

		if (size < sizeof(*a) || size - sizeof(*a) < a->keys_bytes)
			return params_get("", 0);
		return params_get((const char *)(a + 1), a->keys_bytes);
	}
	case IAUDIOFLINGER_SET_MASTER_VOLUME: {
		const struct af_setMasterVolume_args *a = (const void *)h;

		if (size < sizeof(*a))
			return reply_status(AF_BAD_VALUE);
		g_af.master_volume = a->volume;
		return reply_status(AF_NO_ERROR);
	}
	case IAUDIOFLINGER_MASTER_VOLUME: {
		struct af_masterVolume_rets *r = rets_alloc(sizeof(*r));

		if (r != NULL)
			r->volume = g_af.master_volume;
		return rets_send(r, sizeof(*r));
	}
	case IAUDIOFLINGER_SET_MASTER_MUTE: {
		const struct af_setMasterMute_args *a = (const void *)h;

		if (size < sizeof(*a))
			return reply_status(AF_BAD_VALUE);
		g_af.master_mute = a->mute;
		return reply_status(AF_NO_ERROR);
	}
	case IAUDIOFLINGER_MASTER_MUTE: {
		struct af_masterMute_rets *r = rets_alloc(sizeof(*r));

		if (r != NULL)
			r->mute = g_af.master_mute;
		return rets_send(r, sizeof(*r));
	}
	default:
		return reply_status(AF_INVALID_OPERATION);
	}
}

static int
aps_call(const struct af_call_hdr *h, size_t size)
{
	switch (h->funcID) {
	case IAUDIOPOLICYSERVICE_GETOUTPUT: {
		const struct aps_getOutput_args *a = (const void *)h;

		/* 0 = no output. The client asks once per rate/count/latency query too. */
		if (size < sizeof(*a))
			return reply_u32(0);
		g_af.output_open = true;
		return reply_u32(AF_OUTPUT_HANDLE);
	}
	case IAUDIOPOLICYSERVICE_GETINPUT: {
		const struct aps_getInput_args *a = (const void *)h;

		if (size < sizeof(*a))
			return reply_u32(0);
		g_af.input_open = true;
		return reply_u32(AF_INPUT_HANDLE);
	}
	case IAUDIOPOLICYSERVICE_STARTOUTPUT:
	case IAUDIOPOLICYSERVICE_STOPOUTPUT:
	case IAUDIOPOLICYSERVICE_RELEASEOUTPUT:
	case IAUDIOPOLICYSERVICE_STARTINPUT:
	case IAUDIOPOLICYSERVICE_STOPINPUT:
	case IAUDIOPOLICYSERVICE_RELEASEINPUT:
		return reply_status(AF_NO_ERROR);
	default:
		return reply_status(AF_INVALID_OPERATION);
	}
}

static int
track_call(const struct af_call_hdr *h, size_t size)
{
	if (h->target_binder != TRACK_BINDER || !g_af.track_alive) {
		if (h->funcID == IAUDIOTRACK_GET_CBLK)
			return reply_u32(0);
		return reply_status(AF_INVALID_OPERATION);
	}

	int status = AF_NO_ERROR;

	switch (h->funcID) {
	case IAUDIOTRACK_GET_CBLK:
		return reply_u32((uint32_t)&s_track_cblk);
	case IAUDIOTRACK_START:
#ifndef AUDIO_FW_TEST_TONE
		/* The DAC starts with the first track and then keeps running. */
		if (playback_start() != 0) {
			status = AF_NO_INIT;
			break;
		}
#endif
		g_af.track_running = true;
		break;
	case IAUDIOTRACK_STOP:
	case IAUDIOTRACK_PAUSE:
		g_af.track_running = false;
		break;
	case IAUDIOTRACK_FLUSH:
		g_af.track_flush = true;
		break;
	case IAUDIOTRACK_MUTE:
		if (size < sizeof(struct track_mute_args))
			status = AF_BAD_VALUE;
		else
			g_af.track_muted = ((const struct track_mute_args *)h)->bMute != 0;
		break;
	case IBINDER_FUNCID_UNREF:
		g_af.track_running = false;
		g_af.track_flush = true;
		g_af.track_alive = false;
		break;
	default:
		status = AF_INVALID_OPERATION;
		break;
	}
	diag_state();
	return reply_status(status);
}

static int
record_call(const struct af_call_hdr *h, size_t size)
{
	(void)size;
	if (h->target_binder != RECORD_BINDER || !g_af.record_alive) {
		if (h->funcID == IAUDIORECORD_GET_CBLK)
			return reply_u32(0);
		return reply_status(AF_INVALID_OPERATION);
	}

	int status = AF_NO_ERROR;

	switch (h->funcID) {
	case IAUDIORECORD_GET_CBLK:
		return reply_u32((uint32_t)&s_record_cblk);
	case IAUDIORECORD_START:
		/* Synchronous: OpenRTX touches ADC01 right after this returns. */
#ifndef AUDIO_FW_TEST_TONE
		if (capture_start() != 0) {
			status = AF_NO_INIT;
			break;
		}
#endif
		g_af.record_running = true;
		break;
	case IAUDIORECORD_STOP:
		g_af.record_running = false;
#ifndef AUDIO_FW_TEST_TONE
		capture_stop();
#endif
		break;
	case IBINDER_FUNCID_UNREF:
		g_af.record_running = false;
		g_af.record_alive = false;
#ifndef AUDIO_FW_TEST_TONE
		capture_stop();
#endif
		break;
	default:
		status = AF_INVALID_OPERATION;
		break;
	}
	diag_state();
	return reply_status(status);
}

/* LsfProperty_OnSetFunc: runs in af_service_task(). The int it returns goes
 * back to the client as lsf_set()'s value: the address of the _RETS block. */
static int
af_on_set(int group_id, int property_id, LsfVariant *var)
{
	(void)group_id;

	if (var == NULL || var->variant_type != type_membuf ||
	    var->u.memBuf.size < sizeof(struct af_call_hdr) || var->u.memBuf.pData == NULL)
		return reply_status(AF_BAD_VALUE);

	const struct af_call_hdr *h = var->u.memBuf.pData;
	size_t size = var->u.memBuf.size;

	diag_word(DW_RPC_COUNT, ++s_rpc_count);
	diag_word(DW_RPC_BINDER, h->target_binder);
	diag_word(DW_RPC_FUNC, (uint32_t)h->funcID);

	switch (property_id) {
	case ISERVICEMANAGER_PROPERTY:     return sm_call(h, size);
	case IAUDIOFLINGER_PROPERTY:       return af_call(h, size);
	case IAUDIOPOLICYSERVICE_PROPERTY: return aps_call(h, size);
	case IAUDIOTRACK_PROPERTY:         return track_call(h, size);
	case IAUDIORECORD_PROPERTY:        return record_call(h, size);
	default:                           return reply_status(AF_INVALID_OPERATION);
	}
}

/* ---- registration and task ------------------------------------------------- */

#define AF_PROP_FLAGS (LSF_PROPERTY_FLAG_SYNC | LSF_PROPERTY_FLAG_SET_ONLY)

static LsfPropertyConfig s_af_property_defs[AF_PROPERTY_COUNT] = {
	{ .property_id = ISERVICEMANAGER_PROPERTY,     .flag = AF_PROP_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIOFLINGER_PROPERTY,       .flag = AF_PROP_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIOTRACK_PROPERTY,         .flag = AF_PROP_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIORECORD_PROPERTY,        .flag = AF_PROP_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIOPOLICYSERVICE_PROPERTY, .flag = AF_PROP_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
};

/* Property calls are posted here as LsfMsg (8 bytes). */
#define SVC_QUEUE_LEN 8
XOS_MSGQ_ALLOC(s_svc_q, SVC_QUEUE_LEN, sizeof(LsfMsg));

int
af_service_init(void)
{
	if (xos_msgq_create(s_svc_q, SVC_QUEUE_LEN, sizeof(LsfMsg), 0) != XOS_OK)
		return -1;
	if (lsf_export_properties(PROPERTY_GROUP_ID_AUDIOFLINGER, s_af_property_defs,
				  AF_PROPERTY_COUNT) != 0)
		return -1;
	for (int i = 0; i < AF_PROPERTY_COUNT; i++)
		lsf_register(PROPERTY_GROUP_ID_AUDIOFLINGER, i, af_on_set, NULL,
			     LSF_PROPERTY_CONTEXT_TASK, s_svc_q);
	for (unsigned i = 0; i < DW_COUNT; i++)
		diag_word(i, 0);
	return 0;
}

int
af_service_task(void *arg, int32_t wake)
{
	(void)arg;
	(void)wake;
	for (;;) {
		LsfMsg msg;

		if (xos_msgq_get(s_svc_q, (uint32_t *)&msg) == XOS_OK)
			lsf_defaultMsgProc(&msg);
	}
	return 0;
}
