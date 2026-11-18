/*
 * fargan_audio.c - neural Codec2 decoding (FARGAN, apps/fargan_test: NPU +
 * HiFi4, int8) on the speaker channel. Two builds:
 *
 * AUDIO_FW_FARGAN (live): OpenRTX keeps decoding M17 voice with classic
 *   Codec2 and also forwards every 8-byte Codec2 3200 frame to the DSP as the
 *   AudioFlinger parameter "c2f=<16 hex digits>" ("c2f_reset=1" when a decode
 *   stream starts; getParameters("c2f") answers "c2f=1" so OpenRTX knows this
 *   image takes them). The frames go into a queue; the decoder thread turns
 *   them into 16 kHz speech, upsamples it to 48 kHz and fills a ring. While
 *   the ring is primed (PRIME_SAMPLES), the speaker channel plays it instead
 *   of OpenRTX's classic audio; when it runs dry (end of the transmission, a
 *   late frame) the classic audio comes back until the ring is primed again.
 *
 * AUDIO_FW_FARGAN_DEMO: the decoder thread decodes the test sentences in the
 *   image (apps/fargan_test/model/testvec_demo.bin) in a loop instead, and the
 *   speaker channel plays them whenever OpenRTX's track runs.
 *
 * FARGAN_AB (with AUDIO_FW_FARGAN, -DAUDIO_FW_DEFINES=FARGAN_AB=1): A/B test by ear.
 *   FARGAN plays on odd transmissions (the 1st, 3rd, ... since boot), with a
 *   short 1 kHz beep where it takes over; even ones stay classic.
 *
 * Either way the BK4819 TX channel (right) is left as OpenRTX sent it, and
 * playback_render() (streams.c) calls fargan_audio_take() for every frame it
 * renders while the track runs and is not muted.
 *
 * Diag words: DW_DEMO_FRAMES (20 ms frames decoded), DW_DEMO_PLAYED (10 ms
 * frames played from the ring), DW_DEMO_UNDERRUNS (ring ran dry while
 * playing; live: also the end of every transmission), DW_DEMO_LOAD (decode
 * time per 20 ms frame in thousands of CP cycles: average over the last 50
 * frames << 16 | maximum since boot; 6,000 = real time at 300 MHz). Live
 * only: DW_DEMO_QUEUE (frames received << 16 | frames dropped, queue full).
 */
#include <math.h>
#include <string.h>
#include <xtensa/xos.h>

#include "ClockManager.h"
#include "audio_fw.h"
#include "c2fargan.h"
#include "diag.h"
#include "fargan_audio.h"
#include "fargan_npu.h"
#include "luna.h"

#define RING_SAMPLES	24000		/* 0.5 s at 48 kHz */
#define UP		3		/* 16 kHz -> 48 kHz */
#define TAPS_PER_PHASE	16
#define TAPS		(UP * TAPS_PER_PHASE)
#define DECODER_PRIORITY 2		/* below everything else (heartbeat 6) */
#define FRAME_OUT	(UP * C2F_SAMPLES_PER_FRAME)	/* ring samples per Codec2 frame */

#ifdef AUDIO_FW_FARGAN_DEMO
#define PAUSE_FRAMES	40		/* 0.8 s between sentences */
#ifndef FARGAN_GAIN_Q12
#define FARGAN_GAIN_Q12	2048		/* x0.5 on top of the track volume */
#endif
#else
#define QUEUE_FRAMES	64		/* 1.28 s of Codec2 frames */
/* M17 delivers two Codec2 frames every 40 ms: prime with 80 ms (was 100) */
#ifndef FARGAN_PRIME_MS
#define FARGAN_PRIME_MS	80
#endif
#define PRIME_SAMPLES	(48 * FARGAN_PRIME_MS)
#ifndef FARGAN_GAIN_Q12
#define FARGAN_GAIN_Q12	4096		/* as the classic decoder's output */
#endif
#endif

static int16_t s_ring[RING_SAMPLES];
static volatile uint32_t s_wr, s_rd;	/* free-running sample counters */
static uint32_t s_played, s_underruns;

static float s_h[TAPS];			/* interpolation filter, polyphase */
static float s_hist[TAPS_PER_PHASE];	/* last 16 kHz inputs, newest first */

static XosThread s_thread;
static uint8_t s_stack[96 * 1024] __attribute__((aligned(16)));
static uint64_t s_dec_mem[2048];	/* c2f_decoder, 16 KB */
static uint32_t s_frames, s_max_kc, s_window, s_window_n;

#ifndef AUDIO_FW_FARGAN_DEMO
static uint8_t s_queue[QUEUE_FRAMES][C2F_BYTES_PER_FRAME];
static volatile uint32_t s_q_wr, s_q_rd;	/* free-running frame counters */
static volatile uint32_t s_reset_seq;		/* bumped by "c2f_reset" ... */
static volatile uint32_t s_reset_at;		/* ... before queue frame s_reset_at */
static uint32_t s_q_received, s_q_dropped;
static XosSem s_q_sem;
/* decoder -> pump: a new stream starts at ring sample s_ring_start */
static volatile uint32_t s_ring_epoch, s_ring_start;
static uint32_t s_epoch_seen, s_overs;		/* pump side */
static bool s_primed;
#ifdef FARGAN_AB
static int s_beep_frames;	/* 10 ms frames of beep left */
#endif
#endif

/* libluna calls printf() on error paths; there is no console. */
int
printf(const char *fmt, ...)
{
	(void)fmt;
	return 0;
}

/* ---- decoder thread side -------------------------------------------------- */

/* Windowed sinc, cutoff 7.4 kHz at 48 kHz, gain UP (zero-stuffing loses it). */
static void
filter_init(void)
{
	const float fc = 7400.f / 48000.f, pi = 3.14159265f;

	for (int i = 0; i < TAPS; i++) {
		float t = i - (TAPS - 1) / 2.f;
		float sinc = t == 0.f ? 2.f * fc : sinf(2.f * pi * fc * t) / (pi * t);
		float win = 0.5f - 0.5f * cosf(2.f * pi * (i + 0.5f) / TAPS);
		s_h[i] = UP * sinc * win;
	}
}

static int16_t
to16(float v)
{
	v *= 32768.f;
	v = v > 32767.f ? 32767.f : v < -32767.f ? -32767.f : v;
	return (int16_t)(v < 0.f ? v - 0.5f : v + 0.5f);
}

/* n inputs at 16 kHz (NULL: silence) -> UP * n samples into the ring */
static void
ring_put(const float *in, int n)
{
	for (int i = 0; i < n; i++) {
		memmove(&s_hist[1], &s_hist[0], (TAPS_PER_PHASE - 1) * sizeof(float));
		s_hist[0] = in != NULL ? in[i] : 0.f;
		for (int p = 0; p < UP; p++) {
			float acc = 0.f;
			for (int j = 0; j < TAPS_PER_PHASE; j++)
				acc += s_h[j * UP + p] * s_hist[j];
			s_ring[s_wr % RING_SAMPLES] = to16(acc);
			s_wr++;
		}
	}
}

static void
wait_room(uint32_t samples)
{
	while (RING_SAMPLES - (s_wr - s_rd) < samples)
		xos_thread_sleep_msec(10);
}

/* decode one frame into the ring, keep the load statistics */
static void
decode_frame(c2f_decoder *dec, const uint8_t *bits)
{
	float pcm[C2F_SAMPLES_PER_FRAME];
	uint32_t t0, kc;

	wait_room(FRAME_OUT);
	t0 = fargan_cycles();
	c2f_decode_float(dec, pcm, bits);
	kc = (fargan_cycles() - t0) / 1000;
	ring_put(pcm, C2F_SAMPLES_PER_FRAME);

	s_max_kc = kc > s_max_kc ? kc : s_max_kc;
	s_window += kc;
	if (++s_window_n == 50) {
		diag_set(DW_DEMO_LOAD, (s_window / 50) << 16 | (s_max_kc & 0xFFFF));
		s_window = s_window_n = 0;
	}
	diag_set(DW_DEMO_FRAMES, ++s_frames);
}

#ifdef AUDIO_FW_FARGAN_DEMO
struct tv_entry {
	uint32_t offset, bytes;
	char name[24];
};
extern const uint8_t fargan_testvec[];	/* fargan_test/weights.S */

static void
decoder_loop(c2f_decoder *dec)
{
	const uint32_t count = ((const uint32_t *)fargan_testvec)[1];
	const struct tv_entry *tv = (const struct tv_entry *)(fargan_testvec + 8);

	for (uint32_t utt = 0;; utt = (utt + 1) % count) {
		const uint8_t *bits = fargan_testvec + tv[utt].offset;
		uint32_t n = tv[utt].bytes / C2F_BYTES_PER_FRAME;

		c2f_init(dec);
		for (uint32_t f = 0; f < n; f++)
			decode_frame(dec, bits + f * C2F_BYTES_PER_FRAME);
		for (int i = 0; i < PAUSE_FRAMES; i++) {
			wait_room(FRAME_OUT);
			ring_put(NULL, C2F_SAMPLES_PER_FRAME);
		}
	}
}
#else
static void
decoder_loop(c2f_decoder *dec)
{
	uint32_t reset_seen = s_reset_seq;

	c2f_init(dec);
	for (;;) {
		xos_sem_get(&s_q_sem);
		for (;;) {
			uint32_t seq = s_reset_seq, at = s_reset_at;

			/* the reset takes effect exactly before the new stream's first frame */
			if (seq != reset_seen && (int32_t)(s_q_rd - at) >= 0) {
				reset_seen = seq;
				c2f_init(dec);
				memset(s_hist, 0, sizeof(s_hist));
				s_ring_start = s_wr;
				s_ring_epoch++;
			}
			if (s_q_rd == s_q_wr)
				break;
			decode_frame(dec, s_queue[s_q_rd % QUEUE_FRAMES]);
			s_q_rd++;
		}
	}
}
#endif

static int32_t
decoder_task(void *arg, int32_t unused)
{
	(void)arg;
	(void)unused;
	/* As in the vendor CP startup: NPU clock on, NPU out of reset */
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all)
		IP_SYSCTRL->REG_SW_RESET_NPU.all = 0;
	luna_init();
	filter_init();
	decoder_loop((c2f_decoder *)s_dec_mem);
	return 0;
}

void
fargan_audio_start(void)
{
	if (c2f_size() > sizeof(s_dec_mem))
		return;
#ifndef AUDIO_FW_FARGAN_DEMO
	xos_sem_create(&s_q_sem, XOS_SEM_WAIT_PRIORITY, 0);
#endif
	xos_thread_create(&s_thread, NULL, decoder_task, NULL, "fargan", s_stack, sizeof(s_stack),
			  DECODER_PRIORITY, NULL, 0);
}

/* ---- service thread side (live) ------------------------------------------ */

#ifndef AUDIO_FW_FARGAN_DEMO
static int
hexval(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool
fargan_audio_param(const char *s, size_t len)
{
	if (len >= 9 && memcmp(s, "c2f_reset", 9) == 0) {
		s_reset_at = s_q_wr;
		s_reset_seq++;
		xos_sem_put(&s_q_sem);
		return true;
	}
	if (len >= 4 + 2 * C2F_BYTES_PER_FRAME && memcmp(s, "c2f=", 4) == 0 &&
	    (len == 4 + 2 * C2F_BYTES_PER_FRAME || s[4 + 2 * C2F_BYTES_PER_FRAME] == ';' ||
	     s[4 + 2 * C2F_BYTES_PER_FRAME] == '\0')) {
		uint8_t frame[C2F_BYTES_PER_FRAME];

		for (int i = 0; i < C2F_BYTES_PER_FRAME; i++) {
			int hi = hexval(s[4 + 2 * i]), lo = hexval(s[5 + 2 * i]);
			if (hi < 0 || lo < 0)
				return true;	/* ours, but malformed: dropped */
			frame[i] = (uint8_t)(hi << 4 | lo);
		}
		s_q_received++;
		if (s_q_wr - s_q_rd >= QUEUE_FRAMES) {
			s_q_dropped++;
		} else {
			memcpy(s_queue[s_q_wr % QUEUE_FRAMES], frame, sizeof(frame));
			s_q_wr++;
			xos_sem_put(&s_q_sem);
		}
		diag_set(DW_DEMO_QUEUE, s_q_received << 16 | (s_q_dropped & 0xFFFF));
		return true;
	}
	return false;
}
#endif

/* ---- pump side ------------------------------------------------------------ */

void
fargan_audio_take(int16_t *frame, int32_t vol_q12)
{
	int32_t g = (int32_t)(((int64_t)vol_q12 * FARGAN_GAIN_Q12) >> 12);

#ifdef AUDIO_FW_FARGAN_DEMO
	if (s_wr - s_rd < PCM_FRAME_SAMPLES) {
		for (int i = 0; i < PCM_FRAME_SAMPLES; i++)
			frame[PCM_CHANNELS * i] = 0;
		diag_set(DW_DEMO_UNDERRUNS, ++s_underruns);
		return;
	}
#else
	bool play = true;

	if (s_ring_epoch != s_epoch_seen) {	/* new stream: drop the old one's tail */
		s_epoch_seen = s_ring_epoch;
		if ((int32_t)(s_ring_start - s_rd) > 0)
			s_rd = s_ring_start;
		s_primed = false;
		s_overs++;
#ifdef FARGAN_AB
		s_beep_frames = 3;
#endif
	}
#ifdef FARGAN_AB
	play = s_overs & 1;	/* A/B test: FARGAN on odd overs, classic on even ones */
#endif
	if (!s_primed) {
		if (s_wr - s_rd < PRIME_SAMPLES)
			return;			/* classic audio stays */
		s_primed = true;
	}
	if (s_wr - s_rd < PCM_FRAME_SAMPLES) {
		s_primed = false;		/* classic audio until primed again */
		diag_set(DW_DEMO_UNDERRUNS, ++s_underruns);
		return;
	}
	if (!play) {				/* classic audio, ring consumed in step */
		s_rd += PCM_FRAME_SAMPLES;
		return;
	}
#endif
	for (int i = 0; i < PCM_FRAME_SAMPLES; i++) {
		int32_t v = (s_ring[(s_rd + i) % RING_SAMPLES] * g) >> 12;
		frame[PCM_CHANNELS * i] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
	}
#ifdef FARGAN_AB
	if (play && s_beep_frames > 0) {	/* marks where FARGAN takes over: 30 ms, 1 kHz */
		for (int i = 0; i < PCM_FRAME_SAMPLES; i++)
			frame[PCM_CHANNELS * i] = (int16_t)(6000.f * sinf(2.f * 3.14159265f * 1000.f *
							      (float)i / 48000.f));
		s_beep_frames--;
	}
#endif
	s_rd += PCM_FRAME_SAMPLES;
	diag_set(DW_DEMO_PLAYED, ++s_played);
}
