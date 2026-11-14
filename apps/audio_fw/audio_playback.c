/*
 * Playback to DAC01 (left = DAC0 = speaker, right = DAC1 = BK4819 TX audio),
 * 48 kHz, 16-bit, interleaved stereo.
 *
 * Driver call order (the stock image logs the same functions):
 *   DAC_Initialize -> PowerControl(FULL) -> Control -> SetVolume ->
 *   SetMute(unmute) -> Send(START_NOW)
 * 48 kHz needs OSR 125 (the driver's SR/OSR table) and runs from the
 * 24 MHz XTAL, no audio PLL.
 *
 * The DAC is the playback clock. Started on the first track START, it then
 * runs for good, playing silence while no track runs (no pops, the speaker
 * amplifier and the BK4819 TX path are switched by the ARM). One DMA
 * transfer covers a ring of DAC_NBUF 10 ms frames and is re-armed from the
 * completion callback once per ring (see audio_capture.c for why not per
 * frame). On its 10 ms tick the pump reads where the DMA is (DAC_DmaAddr) and
 * refills the frames it has finished from ICStream 0, (DAC_NBUF - 1) * 10 ms
 * ahead of the DAC. Empty stream while
 * the track runs = underrun: that frame is silence and
 * cblk->flowControlFlag is set.
 *
 * Volume: cblk->volumeLR (4.12 fixed point, left in the high half), track
 * mute, master volume and master mute are applied per sample. The analog and
 * digital gains come from DAC_GAIN_* in setParameters.
 *
 * DMA writes are DMA_CACHE_SYNC_NOP in the APC driver: every buffer is
 * written back from the cache before it can be sent.
 */
#include "audio_fw.h"

#include "Driver_DAC.h"

#include <string.h>

#define DAC_NBUF    4
#define DAC_SAMPLES (PCM_FRAME_SAMPLES * PCM_CHANNELS)	/* 16-bit samples per frame */
_Static_assert(DAC_NBUF * DAC_SAMPLES <= 4095, "playback ring exceeds one DMA block");

/* 1920 bytes per frame, in on-chip SRAM (AP SYS_RAM bank 4), see audio_capture.c. */
SHARE_SRAM static int16_t s_dac_buf[DAC_NBUF][DAC_SAMPLES];

static bool s_dac_ready;		/* initialized, powered, configured */
static volatile bool s_dac_running;	/* DMA ring running */
static uint32_t s_last;			/* frame the DMA read at the last service */
static uint32_t s_blocks;		/* frames played since the start */
static uint32_t s_undf, s_send_err, s_rings, s_play_frames, s_underruns;
static bool s_flow_flag;

static void *
dac(void)
{
	return DAC01();
}

/* Current frame the DMA reads from (0..DAC_NBUF-1). */
static uint32_t
dma_frame(void)
{
	uint32_t off = DAC_DmaAddr(dac()) - (uint32_t)s_dac_buf;

	return (off / sizeof(s_dac_buf[0])) % DAC_NBUF;
}

static void
dac_event(uint32_t event_info, uint32_t usr_param)
{
	static uint32_t isr_count;
	int32_t ret = 0;

	(void)usr_param;

	/* End of the ring: start it over at once. */
	if ((event_info & CSK_DAC_EVENT_SEND_COMPLETE) && s_dac_running) {
		ret = DAC_Send(dac(), (const uint32_t *)s_dac_buf, DAC_NBUF * DAC_SAMPLES,
			       DAC_BMP_STEREO, DAC_TX_FLAG_START_NOW);
		if (ret != CSK_DRIVER_OK) {
			s_dac_running = false;
			s_send_err++;
		}
		s_rings++;
	}
	/*
	 * On a TX underrun the APC driver disables the channel and drops its DMA
	 * request (apc_irq_handler). Re-enable it; the pending DMA carries on.
	 * Not DAC_Abort(): it waits for the DMA FIFO to drain into a disabled
	 * channel, forever, with interrupts masked.
	 */
	if ((event_info & (CSK_DAC_EVENT_TX_FIFO_UNDERRUN | CSK_DAC_EVENT_OTHER_ERROR)) &&
	    s_dac_running) {
		s_undf++;
		ret = DAC_Enable(dac(), DAC_BMP_STEREO, 0);
		if (ret != CSK_DRIVER_OK)
			s_send_err++;
	}
	diag_word(DW_DAC_ISR, ++isr_count);
	diag_word(DW_DAC_EVT, (event_info & 0xFFFFu) | ((uint32_t)ret << 16));
}

static int
gain_a(int dB)
{
	if (dB < DAC_GAIN_A_MIN_DB)
		dB = DAC_GAIN_A_MIN_DB;
	if (dB > DAC_GAIN_A_MAX_DB)
		dB = DAC_GAIN_A_MAX_DB;
	return DAC_GAIN_A_VAL(dB);
}

static int
gain_d(int dB)
{
	if (dB < DAC_GAIN_D_MIN_DB)
		dB = DAC_GAIN_D_MIN_DB;
	if (dB > DAC_GAIN_D_MAX_DB)
		dB = DAC_GAIN_D_MAX_DB;
	return DAC_GAIN_D_VAL(dB);
}

/* DAC_GAIN_{A,D}_{LEFT,RIGHT} from setParameters, in dB. */
int
playback_apply_gains(void)
{
	if (!s_dac_ready)
		return 0;

	uint32_t a = (uint32_t)gain_a(g_af.dac_gain_a[0]) | ((uint32_t)gain_a(g_af.dac_gain_a[1]) << 16);
	uint32_t d = (uint32_t)gain_d(g_af.dac_gain_d[0]) | ((uint32_t)gain_d(g_af.dac_gain_d[1]) << 16);
	int32_t ret = DAC_SetVolume(dac(), a, d,
				    DAC_VOL_FLAG_A_LEFT | DAC_VOL_FLAG_A_RIGHT |
				    DAC_VOL_FLAG_D_LEFT | DAC_VOL_FLAG_D_RIGHT);

	diag_word(DW_DAC_GAINS, (a & 0xFFu) | ((a >> 16 & 0xFFu) << 8) |
				 ((d & 0xFFu) << 16) | ((d >> 16 & 0xFFu) << 24));
	return ret;
}

static int32_t
dac_setup(void)
{
	int32_t ret;

	ret = DAC_Initialize(dac(), dac_event, 0, DAC_BMP_STEREO, 0, DAC_USE_16BITS);
	if (ret != CSK_DRIVER_OK)
		return 0x100 | (ret & 0xFF);
	ret = DAC_PowerControl(dac(), CSK_POWER_FULL);
	if (ret != CSK_DRIVER_OK)
		return 0x200 | (ret & 0xFF);
	ret = DAC_Control(dac(), CSK_DAC_SR_48KHZ | CSK_DAC_OSR_125 |
				 CSK_DAC_TXCFG_STEREO_SRC_STEREO, 0);
	if (ret != CSK_DRIVER_OK)
		return 0x300 | (ret & 0xFF);
	s_dac_ready = true;
	ret = playback_apply_gains();
	if (ret != CSK_DRIVER_OK)
		return 0x400 | (ret & 0xFF);
	ret = DAC_SetMute(dac(), 0, DAC_BMP_STEREO);
	if (ret != CSK_DRIVER_OK)
		return 0x500 | (ret & 0xFF);
	return 0;
}

static void
flush_buf(int16_t *b)
{
	xthal_dcache_region_writeback(b, sizeof(s_dac_buf[0]));
}

/* Track START, in the service task: the DAC runs from now on. 0 or error code. */
int
playback_start(void)
{
	if (s_dac_running)
		return 0;
	if (!s_dac_ready) {
		int32_t err = dac_setup();

		diag_word(DW_DAC_ERR, (uint32_t)err);
		if (err)
			return err;
	}

	memset(s_dac_buf, 0, sizeof(s_dac_buf));
	xthal_dcache_region_writeback(s_dac_buf, sizeof(s_dac_buf));
	s_last = 0;
	s_blocks = 0;
	s_dac_running = true;

	int32_t ret = DAC_Send(dac(), (const uint32_t *)s_dac_buf, DAC_NBUF * DAC_SAMPLES,
			       DAC_BMP_STEREO, DAC_TX_FLAG_START_NOW);

	if (ret != CSK_DRIVER_OK) {
		s_dac_running = false;
		diag_word(DW_DAC_ERR, 0x600u | (ret & 0xFF));
		return 0x600 | (ret & 0xFF);
	}
	return 0;
}

bool
playback_dac_running(void)
{
	return s_dac_running;
}

/* ---- ICStream 0 ------------------------------------------------------------ */

static inline int16_t
sat16(int32_t v)
{
	return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
}

/* Pop one frame into dst (NULL = discard); false if none is queued. */
static bool
stream_pop(int16_t *dst, uint32_t volume_lr, bool mute)
{
	ICStream *s = &g_stream_out0;

	ICStream_Consumer_fetchRemote(s);
	if (ICStream_Consumer_isEmpty(s))
		return false;

	void *frame;

	if (ICStream_Consumer_acquireFrame(s, &frame) != IC_OK)
		return false;
	if (dst != NULL) {
		if (mute) {
			memset(dst, 0, PCM_FRAME_BYTES);
		} else if (volume_lr == 0x10001000u) {
			memcpy(dst, frame, PCM_FRAME_BYTES);
		} else {
			const int16_t *src = frame;
			int32_t vl = (int32_t)(volume_lr >> 16), vr = (int32_t)(volume_lr & 0xFFFF);

			for (int i = 0; i < PCM_FRAME_SAMPLES; i++) {
				dst[2 * i] = sat16((src[2 * i] * vl) >> 12);
				dst[2 * i + 1] = sat16((src[2 * i + 1] * vr) >> 12);
			}
		}
	}
	ICStream_Consumer_releaseFrame(s, frame);
	diag_word(DW_PUMP_STAGE, 5);
	ICStream_Consumer_commitRemote(s);
	diag_word(DW_PUMP_STAGE, 4);
	diag_word(DW_PLAY_FRAMES, ++s_play_frames);
	return true;
}

static void
drain_stream(void)
{
	g_af.track_flush = false;
	for (int i = 0; i < PCM_FIFO_FRAMES && stream_pop(NULL, 0, true); i++)
		;
}

static void
set_flow_flag(bool underrun)
{
	if (underrun != s_flow_flag) {
		s_flow_flag = underrun;
		af_track_set_flow_control(underrun);
	}
}

/* Effective per-channel volume, 4.12, from the cblk and the master volume. */
static uint32_t
current_volume(void)
{
	uint32_t v = af_track_volume_lr();
	float m = g_af.master_volume;

	if (m < 0.999f || m > 1.001f) {
		if (m < 0.0f)
			m = 0.0f;
		uint32_t l = (uint32_t)((float)(v >> 16) * m), r = (uint32_t)((float)(v & 0xFFFF) * m);

		v = (l > 0xFFFF ? 0xFFFF : l) << 16 | (r > 0xFFFF ? 0xFFFF : r);
	}
	return v;
}

static void
refill(int16_t *b)
{
	if (g_af.track_flush || !g_af.track_running) {
		drain_stream();
		memset(b, 0, sizeof(s_dac_buf[0]));
	} else {
		uint32_t vol = current_volume();

		diag_word(DW_DAC_VOLUME, vol);
		if (stream_pop(b, vol, g_af.track_muted || g_af.master_mute)) {
			set_flow_flag(false);
		} else {
			memset(b, 0, sizeof(s_dac_buf[0]));
			diag_word(DW_PLAY_UNDERRUNS, ++s_underruns);
			set_flow_flag(true);
		}
	}
	flush_buf(b);
}

/* Pump: refill every frame the DAC has finished since the last call. */
void
playback_service(void)
{
	uint32_t cur = dma_frame();

	while (s_last != cur) {
		refill(s_dac_buf[s_last]);
		s_last = (s_last + 1) % DAC_NBUF;
		s_blocks++;
	}
	diag_word(DW_DAC_BLOCKS, s_blocks);
	diag_word(DW_DAC_FAULTS, (s_undf & 0xFFFFu) | ((s_send_err & 0xFFu) << 16) |
				 ((s_rings & 0xFFu) << 24));
}

/* Before the DAC runs (and in the test-tone build): discard at 10 ms pace. */
void
playback_discard_tick(void)
{
	if (g_af.track_flush || !g_af.track_running)
		drain_stream();
	else if (!stream_pop(NULL, 0, true))
		diag_word(DW_PLAY_UNDERRUNS, ++s_underruns);
}
