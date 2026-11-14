/*
 * Stream pump. Woken through one semaphore by:
 *   - the ADC01 DMA completion (audio_capture.c): each finished 10 ms block
 *     is copied into ICStream 3 while the record runs, dropped if the ARM
 *     lags and the FIFO is full;
 *   - the DAC01 DMA completion (audio_playback.c): finished blocks are
 *     refilled from ICStream 0; the DAC is the playback clock;
 *   - a periodic 10 ms XOS timer: before the DAC first runs, playback frames
 *     are discarded at that pace. In the AUDIO_FW_TEST_TONE build (no codec
 *     access at all) the timer also drives a 1 kHz capture tone and playback
 *     is always discarded.
 */
#include "audio_fw.h"

#include "xos_timer.h"

#include <string.h>

static XosTimer s_tick_timer;
static XosSem s_wake_sem;
static volatile uint32_t s_ticks;	/* timer expiries, ISR */
static uint32_t s_ticks_done;

static uint32_t s_cap_frames, s_cap_drops;

void
pump_wake(void)
{
	xos_sem_put(&s_wake_sem);
}

static void
tick_isr(void *arg)
{
	(void)arg;
	s_ticks++;
	xos_sem_put(&s_wake_sem);
}

#ifdef AUDIO_FW_TEST_TONE
/* 1 kHz at 48 kHz: 48 samples per period, exactly 10 periods per frame. */
static const int16_t s_sine_1k[48] = {
	0, 1069, 2120, 3135, 4096, 4987, 5793, 6499,
	7094, 7568, 7913, 8122, 8192, 8122, 7913, 7568,
	7094, 6499, 5793, 4987, 4096, 3135, 2120, 1069,
	0, -1069, -2120, -3135, -4096, -4987, -5793, -6499,
	-7094, -7568, -7913, -8122, -8192, -8122, -7913, -7568,
	-7094, -6499, -5793, -4987, -4096, -3135, -2120, -1069,
};

static const int16_t *
tone_frame(void)
{
	static int16_t frame[PCM_FRAME_SAMPLES * PCM_CHANNELS];

	for (int i = 0; i < PCM_FRAME_SAMPLES; i++) {
		frame[2 * i] = s_sine_1k[i % 48];	/* left: mic */
		frame[2 * i + 1] = s_sine_1k[i % 48];	/* right: BK4819 RX */
	}
	return frame;
}
#endif

/* One interleaved stereo 10 ms frame into ICStream 3. */
static void
capture_push(const int16_t *src)
{
	ICStream *s = &g_stream_in0;

	/*
	 * The empty-frame semaphore trails the shared indices (the ARM moves
	 * head_index first, then sends the RPC that bumps the semaphore), and
	 * releaseFrame() asserts on it: check both.
	 */
	ICStream_Producer_fetchRemote(s);
	if (xos_sem_test(&s->sema_producerEmptyFrames) <= 0 || ICStream_Producer_isFull(s)) {
		diag_word(DW_CAP_DROPS, ++s_cap_drops);
		return;
	}

	void *frame;

	if (ICStream_Producer_acquireFrame(s, &frame) != IC_OK)
		return;
	memcpy(frame, src, PCM_FRAME_BYTES);
	ICStream_Producer_releaseFrame(s, frame);
	diag_word(DW_PUMP_STAGE, 3);
	ICStream_Producer_commitRemote(s);
	diag_word(DW_PUMP_STAGE, 2);
	diag_word(DW_CAP_FRAMES, ++s_cap_frames);
}

int
audio_pump_task(void *arg, int32_t wake)
{
	(void)arg;
	(void)wake;

	xos_sem_create(&s_wake_sem, XOS_SEM_WAIT_PRIORITY, 0);
	xos_timer_init(&s_tick_timer);
	xos_timer_start(&s_tick_timer, xos_msecs_to_cycles(PCM_FRAME_MS),
			XOS_TIMER_PERIODIC, tick_isr, NULL);

	for (uint32_t loops = 0;; loops++) {
		diag_word(DW_PUMP_STAGE, 1);
		xos_sem_get(&s_wake_sem);
		diag_word(DW_PUMP_LOOPS, loops);
		diag_word(DW_MBX_WITHDRAWN, urpc_mbox_server_withdrawn());
		diag_word(DW_PUMP_STAGE, 2);

#ifndef AUDIO_FW_TEST_TONE
		const int16_t *block;

		while ((block = capture_take()) != NULL)
			if (g_af.record_running)
				capture_push(block);
		/* DAC completions: the playback clock once the DAC runs. */
		diag_word(DW_PUMP_STAGE, 4);
		if (playback_dac_running())
			playback_service();
#endif
		diag_word(DW_PUMP_STAGE, 6);
		while (s_ticks_done != s_ticks) {
			s_ticks_done++;
#ifdef AUDIO_FW_TEST_TONE
			if (g_af.record_running)
				capture_push(tone_frame());
#endif
			if (!playback_dac_running())
				playback_discard_tick();
		}
	}
	return 0;
}
