/*
 * hwfp_test: FPU state across XOS thread switches.
 *
 * The HiFi4 FPU registers are coprocessor 1; XOS saves them lazily, when a
 * thread touches the FPU after another one used it. Two threads use hwfp at
 * the same time:
 *   low  (prio 5): hwfp_vtanh over 1024 values + hwfp_vdot, in a tight loop
 *   high (prio 7): every 2 ms (timer interrupt -> preemption mid-loop)
 *                  hwfp_vsigmoid + hwfp_vglu
 * Every result is compared bit for bit with a reference computed before the
 * threads start. Corrupted FPU state shows up as mismatches.
 *
 * DIAG0 (AP 0x280BF00C): 0x7E570000 | low-thread passes (16 bits)
 * DIAG1 (AP 0x280BF010): 0x7E5A0000 | high-thread passes
 * Data RAM 1, AP 0x28060000: magic 0x48575454, low passes, low mismatches,
 * high passes, high mismatches.
 */
#include <stdint.h>
#include <string.h>

#include "ClockManager.h"
#include "c62_diag.h"
#include "hwfp.h"
#include "xos.h"

#define N 1024
#define N_HIGH 256
#define RESULTS ((volatile uint32_t *)0x5FE60000)	/* AP 0x28060000 */

#define STACK(name, bytes) static __attribute__((aligned(16))) uint8_t name[XCHAL_TOTAL_SA_SIZE + (bytes)]
STACK(s_low_stack, 0x1000);
STACK(s_high_stack, 0x1000);
static XosThread s_low, s_high;

#define F __attribute__((aligned(8)))
static float s_x[N] F, s_tanh_ref[N] F, s_low_out[N] F;
static float s_g[N_HIGH] F, s_sig_ref[N_HIGH] F, s_glu_ref[N_HIGH] F, s_high_out[N_HIGH] F;
static float s_dot_ref;

static uint32_t mismatches(const float *a, const float *b, int n)
{
	return memcmp(a, b, n * sizeof(float)) != 0;
}

static int32_t low_task(void *arg, int32_t unused)
{
	(void)arg;
	(void)unused;
	for (uint32_t pass = 1;; pass++) {
		hwfp_vtanh(s_low_out, s_x, N);
		float dot = hwfp_vdot(s_x, s_tanh_ref, N);

		RESULTS[2] += mismatches(s_low_out, s_tanh_ref, N) + (dot != s_dot_ref);
		RESULTS[1] = pass;
		if ((pass & 0xFF) == 0)
			c62_diag0(0x7E570000u | ((pass >> 8) & 0xFFFFu));
	}
	return 0;
}

static int32_t high_task(void *arg, int32_t unused)
{
	(void)arg;
	(void)unused;
	for (uint32_t pass = 1;; pass++) {
		xos_thread_sleep_msec(2);
		hwfp_vsigmoid(s_high_out, s_g, N_HIGH);
		uint32_t bad = mismatches(s_high_out, s_sig_ref, N_HIGH);
		hwfp_vglu(s_high_out, s_x, s_g, N_HIGH);
		bad += mismatches(s_high_out, s_glu_ref, N_HIGH);

		RESULTS[4] += bad;
		RESULTS[3] = pass;
		c62_diag1(0x7E5A0000u | (pass & 0xFFFFu));
	}
	return 0;
}

int main(void)
{
	c62_diag0(0x7E570000u);
	RESULTS[0] = 0x48575454u;
	for (int i = 1; i < 5; i++)
		RESULTS[i] = 0;

	for (int i = 0; i < N; i++)
		s_x[i] = -6.0f + 12.0f * (float)i / (float)N;
	for (int i = 0; i < N_HIGH; i++)
		s_g[i] = 5.0f - 10.0f * (float)i / (float)N_HIGH;

	/* References, single-threaded: the FPU is enabled by hand for main(). */
	__asm__ volatile("movi a8, 0x2\n wsr.cpenable a8\n rsync" ::: "a8");
	hwfp_vtanh(s_tanh_ref, s_x, N);
	s_dot_ref = hwfp_vdot(s_x, s_tanh_ref, N);
	hwfp_vsigmoid(s_sig_ref, s_g, N_HIGH);
	hwfp_vglu(s_glu_ref, s_x, s_g, N_HIGH);
	__asm__ volatile("movi a8, 0\n wsr.cpenable a8\n rsync" ::: "a8");

	xos_set_clock_freq(CRM_GetCpFreq());
	xos_thread_create(&s_low, NULL, low_task, NULL, "low", s_low_stack,
			  sizeof(s_low_stack), 5, NULL, 0);
	xos_thread_create(&s_high, NULL, high_task, NULL, "high", s_high_stack,
			  sizeof(s_high_stack), 7, NULL, 0);
	xos_start_system_timer(0, xos_get_clock_freq() / 1000);	/* 1 ms tick */
	xos_start(0);
	return -1;
}
