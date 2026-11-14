/*
 * CP audio firmware for the CSK6 (c62), replacing ListenAI's closed DSP image
 * for OpenRTX's c62 audio driver. See docs/milestone2-plan.md.
 *
 *   main.c        boot, LSF bring-up: fence 0 ("DSP ready"), ICStreams 0, 1
 *                 (playback, DSP = consumer) and 3 (capture, DSP = producer)
 *   af_service.c  ServiceManager / AudioFlinger / AudioPolicy / Track / Record
 *   audio_pump.c  10 ms stream pacing (phase 2b: synthetic 1 kHz capture,
 *                 playback discarded)
 *
 *   DIAG0: 0xCC00000N boot stages (1 main, 2 clock, 3 threads created)
 *          0x2A0000nn control thread stages:
 *            01 lsf_init, 02 fence, 03 streams, 04 properties,
 *            05 lsf_connect returned, 06 fence synced, 07 fence notified,
 *            08 stream 0 synced, 09 stream 1 synced, 0A stream 3 synced,
 *            0B pump started
 *          0x2AEE00nn bring-up failed at stage nn
 *          0xDEAD_xxxx XOS fatal error code
 *   DIAG1: 0xBEEF_nnnn 4 Hz heartbeat
 *   Mirror words AP 0x280BF0C0..: see audio_fw.h (DW_*)
 */
#include "ClockManager.h"
#include "audio_fw.h"
#include "xos_thread.h"
#include "ic_fence.h"

#define TASK_PRIO_LOW     (6)
#define TASK_PRIO_SVC     (7)
#define TASK_PRIO_CTL     (8)
#define TASK_PRIO_PUMP    (9)

#define DIAG_STAGE(n) c62_diag0(0x2A000000u | (n))

/* ---- streams ---------------------------------------------------------------- */

/* PCM FIFOs in AP SYS_RAM bank 4 next to the ICStreamShare objects: apAddrOffset 0. */
SHARE_SRAM static uint8_t s_pcm_out0[PCM_FIFO_BYTES];
SHARE_SRAM static uint8_t s_pcm_out1[PCM_FIFO_BYTES];
SHARE_SRAM static uint8_t s_pcm_in0[PCM_FIFO_BYTES];

ICStream g_stream_out0, g_stream_out1, g_stream_in0;

static ICStream *
stream_create(ICStream *obj, int id, uint8_t *buf, int mode)
{
	ICStream_Config cfg = {
		.mode = mode,
		.share = NULL,
		.cellSize = PCM_CELL_SIZE,
		.channelCount = PCM_CHANNELS,
		.sampleCountPerFrame = PCM_FRAME_SAMPLES,
		.frameCount_In = 1,
		.frameCount_Out = 1,
		.frameCount_InternalBuf = PCM_FIFO_FRAMES,
		.apAddrOffset = 0,
	};
	ICStream *s = ICStream_ctor(obj, &cfg, id, buf, PCM_FIFO_BYTES, mode);

	if (s != NULL) {
		/* The ARM reads the share block straight from memory. */
		xthal_dcache_region_writeback(s->share, sizeof(struct ICStreamShare));
	}
	return s;
}

/* ---- threads ------------------------------------------------------------------ */

static XosThread ctl_tcb, svc_tcb, pump_tcb, fast_tcb;
static __attribute__((aligned(16))) uint8_t ctl_stk[XCHAL_TOTAL_SA_SIZE + 0x2000];
static __attribute__((aligned(16))) uint8_t svc_stk[XCHAL_TOTAL_SA_SIZE + 0x2000];
static __attribute__((aligned(16))) uint8_t pump_stk[XCHAL_TOTAL_SA_SIZE + 0x1000];
static __attribute__((aligned(16))) uint8_t fast_stk[XCHAL_TOTAL_SA_SIZE + 0x600];

__attribute__((__noreturn__)) void
XosFatalProc(int32_t code, const char *msg)
{
	(void)msg;
	c62_diag0(0xDEAD0000u | ((uint32_t)code & 0xFFFFu));
	while (1)
		;
}

static void
fail(uint32_t stage)
{
	c62_diag0(0x2AEE0000u | stage);
	for (;;)
		xos_thread_sleep_msec(1000);
}

static int32_t
ctl_task(void *arg, int32_t wake)
{
	(void)arg;
	(void)wake;

	lsf_init();
	DIAG_STAGE(0x01);

	/* Everything the ARM asks for must exist before lsf_connect(). */
	ICFenceHandle fence = ICFence_Creator_createObj(0);
	if (fence == NULL)
		fail(0x02);
	DIAG_STAGE(0x02);

	if (!stream_create(&g_stream_out0, STREAM_OUT0_ID, s_pcm_out0, ICSTREAM_MODE_CONSUMER) ||
	    !stream_create(&g_stream_out1, STREAM_OUT1_ID, s_pcm_out1, ICSTREAM_MODE_CONSUMER) ||
	    !stream_create(&g_stream_in0, STREAM_IN0_ID, s_pcm_in0, ICSTREAM_MODE_PRODUCER))
		fail(0x03);
	DIAG_STAGE(0x03);

	if (af_service_init() != 0)
		fail(0x04);
	DIAG_STAGE(0x04);

	lsf_connect();		/* returns once the RPC server runs */
	DIAG_STAGE(0x05);

	/* The ARM registers its push handler (ICFence_syncWithRemote), then waits. */
	ICFence_syncWithRemote(fence);
	DIAG_STAGE(0x06);
	ICFence_notify(fence, 1);
	DIAG_STAGE(0x07);

	/* AudioSystem_initialize() -> StreamManager_connect(): 0, 1, then 3. */
	ICStream_Consumer_syncWithProducer(&g_stream_out0);
	DIAG_STAGE(0x08);
	ICStream_Consumer_syncWithProducer(&g_stream_out1);
	DIAG_STAGE(0x09);
	ICStream_Producer_syncWithConsumer(&g_stream_in0);
	DIAG_STAGE(0x0A);

	/* Only now are the push templates of all three streams known. */
	xos_thread_create(&pump_tcb, 0, audio_pump_task, 0, "pump", pump_stk, sizeof(pump_stk),
		TASK_PRIO_PUMP, NULL, 0);
	DIAG_STAGE(0x0B);

	for (;;)
		xos_thread_sleep_msec(1000);
	return 0;
}

static int32_t
fast_task(void *arg, int32_t wake)
{
	(void)arg;
	(void)wake;
	for (uint32_t i = 0;; i++) {
		c62_diag1(0xBEEF0000u | (i & 0xFFFFu));
		xos_thread_sleep_msec(250);
	}
	return 0;
}

int
main(void)
{
	c62_diag0(0xCC000001u);

	xthal_set_cache_prefetch(XTHAL_DCACHE_PREFETCH_OFF);
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all) IP_SYSCTRL->REG_SW_RESET_NPU.all = 0xCAFE000C;

	uint32_t cpfreq = CRM_GetCpFreq();
	xos_set_clock_freq(cpfreq);
	xos_register_fatal_error_handler(XosFatalProc);
	c62_diag0(0xCC000002u);

	xos_thread_create(&ctl_tcb, 0, ctl_task, 0, "ctl", ctl_stk, sizeof(ctl_stk),
		TASK_PRIO_CTL, NULL, 0);
	xos_thread_create(&svc_tcb, 0, af_service_task, 0, "svc", svc_stk, sizeof(svc_stk),
		TASK_PRIO_SVC, NULL, 0);
	xos_thread_create(&fast_tcb, 0, fast_task, 0, "fast", fast_stk, sizeof(fast_stk),
		TASK_PRIO_LOW, NULL, 0);
	c62_diag0(0xCC000003u);

	xos_start_system_timer(0, xos_get_clock_freq() / 100);
	xos_start(0);

	return -1;  // never reached
}
