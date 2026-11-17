/*
 * fp_bench: single-precision floating point on the HiFi4, compiled C against
 * the hardware FP instructions.
 *
 * The core's FPU (HiFi4 VFPU) works on the 64-bit AE_DR registers
 * (aed0..aed15): add.s, madd.s, ... with wfr/rfr to move values from/to the
 * address registers. GCC can't allocate those registers, so it compiles
 * float C to software floating point; the hardware path here is inline
 * assembly. Built with either toolchain (XTENSA_TOOLCHAIN=gcc|xcc).
 *
 * No XOS: main() runs everything once, then spins.
 * Results in HiFi4 Data RAM 1 at AP 0x28060000 (read over SWD):
 *   +0x00  magic 0x46504231 ("FPB1"), compiler (1 = GCC, 2 = xt-clang), count
 *   +0x10  records of 4 words: test id, iterations, minimum cycles of RUNS
 *          runs (whole test), result bits (float)
 * DIAG0 (AP 0x280BF00C): 0xBF0000tt while test tt runs, 0x900D00nn when done.
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "c62_diag.h"
#include "hwfp.h"

#define RESULTS   ((volatile uint32_t *)0x5FE60000)	/* AP 0x28060000 */
#define MAGIC     0x46504231u
#define RUNS      5
#define N_DOT     256
#define N_CHAIN   1024
#define N_LIBM    64

enum test {
	T_DOT_C = 1,		/* dot product, C */
	T_DOT_HW,		/* dot product, hardware madd.s (inline asm) */
	T_CHAIN_C,		/* x = x * a + b, dependent, C */
	T_CHAIN_HW,		/* same, hardware madd.s */
	T_DIV_C,		/* y = 1.0f / x, C */
	T_SQRT_C,		/* sqrtf */
	T_EXP_C,		/* expf */
	T_TANH_C,		/* tanhf */
	T_SIGMOID_C,		/* 1 / (1 + expf(-x)) */
	/* hwfp (modules/hwfp): cycles per call/element; result = max error */
	T_HW_TANH,		/* hwfp_tanh, max abs error vs tanhf over [-8, 8] */
	T_HW_SIGMOID,		/* hwfp_sigmoid, max abs error vs 1/(1+expf(-x)) */
	T_HW_RECIP,		/* hwfp_recip, max rel error vs 1.0f/x */
	T_HW_MADD,		/* hwfp_madd chain, result */
	T_HW_VDOT,		/* hwfp_vdot, |result - dot_c| */
	T_HW_VAXPY,		/* hwfp_vaxpy, max abs diff vs C */
	T_HW_VMUL,		/* hwfp_vmul, max abs diff vs C */
	T_HW_VADD,		/* hwfp_vadd, max abs diff vs C */
	T_HW_VTANH,		/* hwfp_vtanh, max abs error vs tanhf */
	T_HW_VSIGMOID,		/* hwfp_vsigmoid, max abs error */
	T_HW_VGLU,		/* hwfp_vglu, max abs error vs x*sigmoid(g) */
	T_HW_VTANH_ODD,		/* hwfp_vtanh with n odd (tail), max abs error */
	T_HW_VSIGMOID_ODD,	/* hwfp_vsigmoid, n = 7 */
	T_HW_VGLU_ODD,		/* hwfp_vglu, n = 7 */
};

static float s_a[N_DOT] __attribute__((aligned(8))), s_b[N_DOT] __attribute__((aligned(8))), s_x[N_LIBM];
#define N_ACC 1024
static float s_v[N_ACC] __attribute__((aligned(8)));	/* inputs over [-8, 8] */
static float s_y[N_ACC] __attribute__((aligned(8)));
static float s_ref[N_ACC] __attribute__((aligned(8)));

static volatile float s_sink;
/* Inputs read at run time, so no compiler can fold a test into a constant. */
static volatile float s_x0 = 0.5f, s_ka = 0.999f, s_kb = 0.001f;
static volatile int s_n_dot = N_DOT, s_n_chain = N_CHAIN;
static uint32_t s_count;

static inline uint32_t ccount(void)
{
	uint32_t c;
	__asm__ volatile("rsr.ccount %0" : "=a"(c) :: "memory");
	return c;
}

static uint32_t bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, sizeof(u));
	return u;
}

static float from_bits(uint32_t u)
{
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void record(enum test t, uint32_t n, uint32_t cycles, float result)
{
	volatile uint32_t *r = RESULTS + 4 + s_count * 4;
	r[0] = t;
	r[1] = n;
	r[2] = cycles;
	r[3] = bits(result);
	RESULTS[3] = ++s_count;
}

#define TIME(min, expr)						\
	do {							\
		(min) = UINT32_MAX;				\
		for (int run_ = 0; run_ < RUNS; run_++) {	\
			uint32_t t0_ = ccount();		\
			expr;					\
			s_sink = res;	/* result before t1 */	\
			uint32_t dt_ = ccount() - t0_;		\
			if (dt_ < (min))			\
				(min) = dt_;			\
		}						\
	} while (0)

/* ---- C versions (soft or hard float, as the compiler decides) ------------- */

__attribute__((noinline)) static float dot_c(const float *a, const float *b, int n)
{
	float s = 0.0f;
	for (int i = 0; i < n; i++)
		s += a[i] * b[i];
	return s;
}

__attribute__((noinline)) static float chain_c(float x, float a, float b, int n)
{
	for (int i = 0; i < n; i++)
		x = x * a + b;
	return x;
}

/* ---- hardware FP: madd.s on AE_DR registers ---------------------------------
 * The compilers never use aed0..aed2 in this code (GCC: not at all; xt-clang:
 * -mno-coproc), so they need no clobber. madd.s is fused (one rounding). */

__attribute__((noinline)) static float dot_hw(const float *a, const float *b, int n)
{
	uint32_t r;

	__asm__ volatile(
		"wfr	aed0, %[zero]\n"
		"loopnez %[n], 1f\n"
		"l32i	a8, %[pa], 0\n"
		"l32i	a9, %[pb], 0\n"
		"addi	%[pa], %[pa], 4\n"
		"addi	%[pb], %[pb], 4\n"
		"wfr	aed1, a8\n"
		"wfr	aed2, a9\n"
		"madd.s	aed0, aed1, aed2\n"
		"1:\n"
		"rfr	%[r], aed0\n"
		: [r] "=a"(r), [pa] "+a"(a), [pb] "+a"(b)
		: [n] "a"(n), [zero] "a"(0)
		: "a8", "a9", "memory");
	return from_bits(r);
}

__attribute__((noinline)) static float chain_hw(float x, float a, float b, int n)
{
	uint32_t r;

	/* aed0 = x; per step aed1 = b, aed1 += aed0 * a, aed0 = aed1 */
	__asm__ volatile(
		"wfr	aed0, %[x]\n"
		"wfr	aed2, %[a]\n"
		"wfr	aed3, %[b]\n"
		"loopnez %[n], 1f\n"
		"ae_mov	aed1, aed3\n"
		"madd.s	aed1, aed0, aed2\n"
		"ae_mov	aed0, aed1\n"
		"1:\n"
		"rfr	%[r], aed0\n"
		: [r] "=a"(r)
		: [x] "a"(bits(x)), [a] "a"(bits(a)), [b] "a"(bits(b)), [n] "a"(n)
		: "memory");
	return from_bits(r);
}

/* ---- library functions -------------------------------------------------- */

#define LIBM_LOOP(expr)						\
	({ float acc_ = 0.0f;					\
	   for (int i = 0; i < N_LIBM; i++) {			\
		float x = s_x[i];				\
		acc_ += (expr);					\
	   }							\
	   acc_; })

int main(void)
{
	uint32_t cyc;
	float res = 0.0f;

	c62_diag0(0xBF000000u);
	for (int i = 0; i < 4 + 64; i++)
		RESULTS[i] = 0;
	RESULTS[0] = MAGIC;
#if defined(__clang__) || defined(__XCC__)
	RESULTS[1] = 2;
#else
	RESULTS[1] = 1;
#endif

	/* Enable all coprocessors (the HiFi4/FP state is coprocessor 1); without
	 * XOS nothing switches them lazily. */
	__asm__ volatile("movi a8, 0xFF\n wsr.cpenable a8\n rsync" ::: "a8");

	for (int i = 0; i < N_DOT; i++) {
		s_a[i] = (float)((i * 37) % 101 - 50) / 64.0f;
		s_b[i] = (float)((i * 53) % 97 - 48) / 32.0f;
	}
	for (int i = 0; i < N_LIBM; i++)
		s_x[i] = (float)(i - N_LIBM / 2) / 16.0f;	/* -2 .. 2 */

	c62_diag0(0xBF000000u | T_DOT_C);
	TIME(cyc, res = dot_c(s_a, s_b, s_n_dot));
	record(T_DOT_C, N_DOT, cyc, res);

	c62_diag0(0xBF000000u | T_DOT_HW);
	TIME(cyc, res = dot_hw(s_a, s_b, s_n_dot));
	record(T_DOT_HW, N_DOT, cyc, res);

	c62_diag0(0xBF000000u | T_CHAIN_C);
	TIME(cyc, res = chain_c(s_x0, s_ka, s_kb, s_n_chain));
	record(T_CHAIN_C, N_CHAIN, cyc, res);

	c62_diag0(0xBF000000u | T_CHAIN_HW);
	TIME(cyc, res = chain_hw(s_x0, s_ka, s_kb, s_n_chain));
	record(T_CHAIN_HW, N_CHAIN, cyc, res);

	c62_diag0(0xBF000000u | T_DIV_C);
	TIME(cyc, res = LIBM_LOOP(1.0f / (x + 3.0f)));
	record(T_DIV_C, N_LIBM, cyc, res);

	c62_diag0(0xBF000000u | T_SQRT_C);
	TIME(cyc, res = LIBM_LOOP(sqrtf(x + 3.0f)));
	record(T_SQRT_C, N_LIBM, cyc, res);

	c62_diag0(0xBF000000u | T_EXP_C);
	TIME(cyc, res = LIBM_LOOP(expf(x)));
	record(T_EXP_C, N_LIBM, cyc, res);

	c62_diag0(0xBF000000u | T_TANH_C);
	TIME(cyc, res = LIBM_LOOP(tanhf(x)));
	record(T_TANH_C, N_LIBM, cyc, res);

	c62_diag0(0xBF000000u | T_SIGMOID_C);
	TIME(cyc, res = LIBM_LOOP(1.0f / (1.0f + expf(-x))));
	record(T_SIGMOID_C, N_LIBM, cyc, res);

	/* ---- hwfp ---------------------------------------------------------- */
	for (int i = 0; i < N_ACC; i++)
		s_v[i] = -8.0f + 16.0f * (float)i / (float)(N_ACC - 1);

	{
		float err = 0.0f, e;

		c62_diag0(0xBF000000u | T_HW_TANH);
		for (int i = 0; i < N_ACC; i++) {
			e = fabsf(hwfp_tanh(s_v[i]) - tanhf(s_v[i]));
			err = e > err ? e : err;
		}
		TIME(cyc, res = hwfp_tanh(s_x0));
		record(T_HW_TANH, 1, cyc, err);

		c62_diag0(0xBF000000u | T_HW_SIGMOID);
		err = 0.0f;
		for (int i = 0; i < N_ACC; i++) {
			e = fabsf(hwfp_sigmoid(s_v[i]) - 1.0f / (1.0f + expf(-s_v[i])));
			err = e > err ? e : err;
		}
		TIME(cyc, res = hwfp_sigmoid(s_x0));
		record(T_HW_SIGMOID, 1, cyc, err);

		c62_diag0(0xBF000000u | T_HW_RECIP);
		err = 0.0f;
		for (int i = 0; i < N_ACC; i++) {
			float x = s_v[i] + (s_v[i] >= 0.0f ? 0.001f : -0.001f);
			e = fabsf(hwfp_recip(x) * x - 1.0f);
			err = e > err ? e : err;
		}
		TIME(cyc, res = hwfp_recip(s_x0));
		record(T_HW_RECIP, 1, cyc, err);

		c62_diag0(0xBF000000u | T_HW_MADD);
		TIME(cyc, ({ float x = s_x0; for (int i = 0; i < s_n_chain; i++)
				x = hwfp_madd(s_kb, x, s_ka); res = x; }));
		record(T_HW_MADD, N_CHAIN, cyc, res);

		c62_diag0(0xBF000000u | T_HW_VDOT);
		float ref = dot_c(s_a, s_b, N_DOT);
		TIME(cyc, res = hwfp_vdot(s_a, s_b, s_n_dot));
		record(T_HW_VDOT, N_DOT, cyc, fabsf(res - ref));

		/* element-wise: reference in C, compare */
#define CMP_ARRAYS(n) ({ float m_ = 0.0f; for (int i = 0; i < (n); i++) {	\
		float d_ = fabsf(s_y[i] - s_ref[i]); m_ = d_ > m_ ? d_ : m_; } m_; })

		c62_diag0(0xBF000000u | T_HW_VAXPY);
		for (int i = 0; i < N_DOT; i++)
			s_ref[i] = s_b[i] + s_ka * s_a[i];
		TIME(cyc, ({ memcpy(s_y, s_b, sizeof(s_b)); hwfp_vaxpy(s_y, (const float *)&s_ka, s_a, s_n_dot); res = s_y[0]; }));
		record(T_HW_VAXPY, N_DOT, cyc, CMP_ARRAYS(N_DOT));

		c62_diag0(0xBF000000u | T_HW_VMUL);
		for (int i = 0; i < N_DOT; i++)
			s_ref[i] = s_a[i] * s_b[i];
		TIME(cyc, ({ hwfp_vmul(s_y, s_a, s_b, s_n_dot); res = s_y[0]; }));
		record(T_HW_VMUL, N_DOT, cyc, CMP_ARRAYS(N_DOT));

		c62_diag0(0xBF000000u | T_HW_VADD);
		for (int i = 0; i < N_DOT; i++)
			s_ref[i] = s_a[i] + s_b[i];
		TIME(cyc, ({ hwfp_vadd(s_y, s_a, s_b, s_n_dot); res = s_y[0]; }));
		record(T_HW_VADD, N_DOT, cyc, CMP_ARRAYS(N_DOT));

		c62_diag0(0xBF000000u | T_HW_VTANH);
		for (int i = 0; i < N_ACC; i++)
			s_ref[i] = tanhf(s_v[i]);
		TIME(cyc, ({ hwfp_vtanh(s_y, s_v, N_ACC); res = s_y[0]; }));
		record(T_HW_VTANH, N_ACC, cyc, CMP_ARRAYS(N_ACC));

		c62_diag0(0xBF000000u | T_HW_VSIGMOID);
		for (int i = 0; i < N_ACC; i++)
			s_ref[i] = 1.0f / (1.0f + expf(-s_v[i]));
		TIME(cyc, ({ hwfp_vsigmoid(s_y, s_v, N_ACC); res = s_y[0]; }));
		record(T_HW_VSIGMOID, N_ACC, cyc, CMP_ARRAYS(N_ACC));

		c62_diag0(0xBF000000u | T_HW_VGLU);
		for (int i = 0; i < N_DOT; i++)
			s_ref[i] = s_a[i] / (1.0f + expf(-s_v[i]));
		TIME(cyc, ({ hwfp_vglu(s_y, s_a, s_v, N_DOT); res = s_y[0]; }));
		record(T_HW_VGLU, N_DOT, cyc, CMP_ARRAYS(N_DOT));

		c62_diag0(0xBF000000u | T_HW_VTANH_ODD);
		for (int i = 0; i < 7; i++)
			s_ref[i] = tanhf(s_v[100 + i]);
		s_y[7] = 12345.0f;	/* must stay untouched */
		hwfp_vtanh(s_y, &s_v[100], 7);
		float odd_err = CMP_ARRAYS(7);
		if (s_y[7] != 12345.0f)
			odd_err = 99.0f;
		record(T_HW_VTANH_ODD, 7, 0, odd_err);

		for (int i = 0; i < 7; i++)
			s_ref[i] = 1.0f / (1.0f + expf(-s_v[100 + i]));
		s_y[7] = 12345.0f;
		hwfp_vsigmoid(s_y, &s_v[100], 7);
		odd_err = CMP_ARRAYS(7);
		if (s_y[7] != 12345.0f)
			odd_err = 99.0f;
		record(T_HW_VSIGMOID_ODD, 7, 0, odd_err);

		for (int i = 0; i < 7; i++)
			s_ref[i] = s_a[i] / (1.0f + expf(-s_v[100 + i]));
		s_y[7] = 12345.0f;
		hwfp_vglu(s_y, s_a, &s_v[100], 7);
		odd_err = CMP_ARRAYS(7);
		if (s_y[7] != 12345.0f)
			odd_err = 99.0f;
		record(T_HW_VGLU_ODD, 7, 0, odd_err);
	}

	s_sink = res;
	c62_diag0(0x900D0000u | s_count);
	for (;;)
		;
	return 0;
}
