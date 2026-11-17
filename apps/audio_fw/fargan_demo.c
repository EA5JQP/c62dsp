/*
 * fargan_demo.c - AUDIO_FW_FARGAN_DEMO: neural Codec2 decoding on the DSP,
 * audible through the speaker.
 *
 * A low-priority thread decodes the test bitstreams embedded in the image
 * (apps/fargan_test/model/testvec_demo.bin, 8 LibriSpeech sentences) with
 * FARGAN (apps/fargan_test: HiFi4 + NPU, int8), one after another with a
 * pause between them, forever. It upsamples 16 kHz -> 48 kHz and fills a ring
 * of RING_SAMPLES; when the ring is full it sleeps.
 *
 * playback_render() (streams.c) calls fargan_demo_take() for every frame it
 * renders while OpenRTX's track runs and is not muted: the speaker channel
 * (left) is replaced with the ring's samples, the BK4819 TX channel (right) is
 * left as OpenRTX sent it. So whenever OpenRTX plays something (FM receive with
 * the squelch open, M17 receive, a beep) the sentences are heard instead, at
 * the track's volume; between those times decoding pauses.
 *
 * Diag words: DW_DEMO_FRAMES (20 ms frames decoded), DW_DEMO_PLAYED (10 ms
 * frames played), DW_DEMO_UNDERRUNS (10 ms frames the ring was short),
 * DW_DEMO_LOAD (decode time per 20 ms frame in thousands of CP cycles: average
 * over the last 50 frames << 16 | maximum since boot; 6,000 = real time at
 * 300 MHz).
 */
#include <math.h>
#include <string.h>
#include <xtensa/xos.h>

#include "audio_fw.h"
#include "c2fargan.h"
#include "diag.h"
#include "fargan_demo.h"
#include "fargan_npu.h"
#include "luna.h"
#include "ClockManager.h"

#define RING_SAMPLES	24000		/* 0.5 s at 48 kHz */
#define UP		3		/* 16 kHz -> 48 kHz */
#define TAPS_PER_PHASE	16
#define TAPS		(UP * TAPS_PER_PHASE)
#define PAUSE_FRAMES	40		/* 0.8 s between sentences */
#define DEMO_PRIORITY	2		/* below everything else (heartbeat 6) */
#ifndef FARGAN_DEMO_GAIN_Q12
#define FARGAN_DEMO_GAIN_Q12 2048	/* x0.5 on top of the track volume */
#endif

struct tv_entry {
	uint32_t offset, bytes;
	char name[24];
};
extern const uint8_t fargan_testvec[];	/* fargan_test/weights.S */

static int16_t s_ring[RING_SAMPLES];
static volatile uint32_t s_wr, s_rd;	/* free-running sample counters */
static uint32_t s_played, s_underruns;

static float s_h[TAPS];			/* interpolation filter, polyphase */
static float s_hist[TAPS_PER_PHASE];	/* last 16 kHz inputs, newest first */

/* libluna calls printf() on error paths; there is no console. */
int
printf(const char *fmt, ...)
{
	(void)fmt;
	return 0;
}

static int16_t to16(float v);

#ifdef FARGAN_DEMO_SNAPSHOT
/*
 * Debug (AP 0x280BF200, free part of the diag page in Data RAM 1):
 *   +0x000  int16[640]: 16 kHz output of frames SNAP_FRAME, +1 of sentence 0,
 *           decoded once with interrupts disabled before the demo starts
 *   +0x500  int16[640]: the same frames from the normal (interrupted) run
 *   -0x080  (AP 0x280BF180) marker 0x5A5A0000 | stage, int8 self-test wrong outputs, stack
 *           bytes never touched, self-test layers, byte sums of the
 *           conditioning weights, the NPU weights, the test bitstreams: at
 *           start (+0xC10) and after the interrupt-free decode (+0xC1C)
 */
static uint32_t
bytesum(const int8_t *p, uint32_t n)
{
	uint32_t s = 0;

	for (uint32_t i = 0; i < n; i++)
		s += (uint8_t)p[i];
	return s;
}

static void
sums(volatile uint32_t *out)
{
	out[0] = bytesum(fargan_cond_weights, fargan_cond_weights_end - fargan_cond_weights);
	out[1] = bytesum(fargan_npu_weights, 746368);
	out[2] = bytesum((const int8_t *)fargan_testvec, 13904);
}
#define SNAP_FRAME	50
#define SNAP		((volatile int16_t *)0x5FEBF200)
#define SNAP_INFO	((volatile uint32_t *)0x5FEBF180)

static uint32_t
selftest(void)
{
	uint32_t wrong = 0;

	for (int l = 0; l < fargan_nb_layers; l++) {
		const fargan_layer *L = &fargan_layers[l];

		for (int k = 0; k < L->nb_inputs; k++)
			fargan_npu_x[k] = (int8_t)((k * 13 + l * 7) % 255 - 127);
		fargan_npu_matvec(L->weights, L->nb_outputs, L->nb_inputs);
		for (int n = 0; n < L->nb_outputs; n++) {
			int32_t acc = 0;
			for (int k = 0; k < L->nb_inputs; k++)
				acc += L->weights[n * L->nb_inputs + k] * fargan_npu_x[k];
			wrong += acc != fargan_npu_out[n];
		}
	}
	return wrong;
}

static void
snap(int slot, int f, const float *pcm)
{
	if (f == SNAP_FRAME || f == SNAP_FRAME + 1)
		for (int i = 0; i < C2F_SAMPLES_PER_FRAME; i++)
			SNAP[slot * 640 + (f - SNAP_FRAME) * C2F_SAMPLES_PER_FRAME + i] = to16(pcm[i]);
}
#endif

static XosThread s_thread;
static uint8_t s_stack[96 * 1024] __attribute__((aligned(16)));
static uint64_t s_dec_mem[2048];	/* c2f_decoder, 16 KB */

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

static int32_t
demo_task(void *arg, int32_t unused)
{
	const uint32_t count = ((const uint32_t *)fargan_testvec)[1];
	const struct tv_entry *tv = (const struct tv_entry *)(fargan_testvec + 8);
	c2f_decoder *dec = (c2f_decoder *)s_dec_mem;
	uint32_t frames = 0, max_kc = 0, window = 0, window_n = 0;
	float pcm[C2F_SAMPLES_PER_FRAME];

	(void)arg;
	(void)unused;
	/* As in the vendor CP startup: NPU clock on, NPU out of reset */
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all)
		IP_SYSCTRL->REG_SW_RESET_NPU.all = 0;
	luna_init();
	filter_init();
#ifdef FARGAN_DEMO_SNAPSHOT
	{
		volatile uint8_t probe;
		uint8_t *lo = s_stack, *hi = (uint8_t *)&probe - 1024;
		uint32_t ps, untouched = 0;

		for (uint8_t *p = lo; p < hi; p++)
			*p = 0xA5;
		sums(&SNAP_INFO[4]);
		SNAP_INFO[1] = selftest();
		SNAP_INFO[3] = fargan_nb_layers;
		c2f_init(dec);
		ps = xos_disable_interrupts();
		for (int f = 0; f <= SNAP_FRAME + 1; f++) {
			c2f_decode_float(dec, pcm, fargan_testvec + tv[0].offset + f * C2F_BYTES_PER_FRAME);
			snap(0, f, pcm);
		}
		xos_restore_interrupts(ps);
		while (lo + untouched < hi && lo[untouched] == 0xA5)
			untouched++;
		SNAP_INFO[2] = untouched;
		sums(&SNAP_INFO[7]);
		SNAP_INFO[0] = 0x5A5A0001u;
	}
#endif

	for (uint32_t utt = 0;; utt = (utt + 1) % count) {
		const uint8_t *bits = fargan_testvec + tv[utt].offset;
		uint32_t n = tv[utt].bytes / C2F_BYTES_PER_FRAME;

		c2f_init(dec);
		for (uint32_t f = 0; f < n; f++) {
			uint32_t t0, kc;

			wait_room(UP * C2F_SAMPLES_PER_FRAME);
			t0 = fargan_cycles();
			c2f_decode_float(dec, pcm, bits + f * C2F_BYTES_PER_FRAME);
			kc = (fargan_cycles() - t0) / 1000;
			ring_put(pcm, C2F_SAMPLES_PER_FRAME);
#ifdef FARGAN_DEMO_SNAPSHOT
			if (utt == 0 && frames < n) {
				snap(1, f, pcm);
				if (f == SNAP_FRAME + 1)
					SNAP_INFO[0] = 0x5A5A0002u;
			}
#endif

			max_kc = kc > max_kc ? kc : max_kc;
			window += kc;
			if (++window_n == 50) {
				diag_set(DW_DEMO_LOAD, (window / 50) << 16 | (max_kc & 0xFFFF));
				window = window_n = 0;
			}
			diag_set(DW_DEMO_FRAMES, ++frames);
		}
		for (int i = 0; i < PAUSE_FRAMES; i++) {
			wait_room(UP * C2F_SAMPLES_PER_FRAME);
			ring_put(NULL, C2F_SAMPLES_PER_FRAME);
		}
	}
	return 0;
}

void
fargan_demo_start(void)
{
	if (c2f_size() > sizeof(s_dec_mem))
		return;
	xos_thread_create(&s_thread, NULL, demo_task, NULL, "fargan", s_stack, sizeof(s_stack),
			  DEMO_PRIORITY, NULL, 0);
}

void
fargan_demo_take(int16_t *frame, int32_t vol_q12)
{
	int32_t g = (int32_t)(((int64_t)vol_q12 * FARGAN_DEMO_GAIN_Q12) >> 12);

	if (s_wr - s_rd < PCM_FRAME_SAMPLES) {
		for (int i = 0; i < PCM_FRAME_SAMPLES; i++)
			frame[PCM_CHANNELS * i] = 0;
		diag_set(DW_DEMO_UNDERRUNS, ++s_underruns);
		return;
	}
	for (int i = 0; i < PCM_FRAME_SAMPLES; i++) {
		int32_t v = (s_ring[(s_rd + i) % RING_SAMPLES] * g) >> 12;
		frame[PCM_CHANNELS * i] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
	}
	s_rd += PCM_FRAME_SAMPLES;
	diag_set(DW_DEMO_PLAYED, ++s_played);
}
