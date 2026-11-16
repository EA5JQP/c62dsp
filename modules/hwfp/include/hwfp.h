/*
 * hwfp: single-precision floating point on the HiFi4 FPU, for code built with
 * either toolchain.
 *
 * The core's FPU (HiFi4 Vector FP) works on the 64-bit AE_DR registers
 * (aed0..aed15), 2-way SIMD. GCC can't allocate those registers and compiles
 * float C to soft float (~15x slower for multiply-add, 4-7x for libm;
 * apps/fp_bench). This module gives the hot operations a hardware path:
 *
 *   GCC:       scalar helpers as inline assembly (values moved with wfr/rfr),
 *              array functions as SIMD assembly loops (src/hwfp_vec.S);
 *   xt-clang:  the same API in plain C (src/hwfp_vec.c), which xt-clang
 *              compiles to the FPU itself. (Inline assembly with fixed AE_DR
 *              registers isn't safe there: xt-clang keeps floats in them and
 *              ignores clobbers.)
 *
 * tanh/sigmoid are Opus' rational approximations (dnn/vec.h, tanh_approx and
 * sigmoid_approx; BSD-3-Clause, Copyright (c) 2018 Mozilla, 2008-2011 Octasic
 * Inc., 2012-2017 Jean-Marc Valin), the numerics of the FARGAN C runtime.
 * Reciprocal: Cadence's RECIP.S sequence (seed + two Newton steps, < 1 ulp).
 *
 * Rules:
 *   - thread context only, never in interrupt handlers (XOS saves the FPU
 *     state lazily per thread, not around interrupts);
 *   - the FPU registers are coprocessor 1 ("AudioEngineLX"): XOS threads get
 *     it lazily (their stacks need XCHAL_TOTAL_SA_SIZE extra); without XOS,
 *     set CPENABLE bit 1 first;
 *   - arrays for the hwfp_v* functions 8-byte aligned; any n.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef HWFP_H
#define HWFP_H

#include <stdint.h>
#include <string.h>

/* ---- array functions (src/hwfp_vec.S or src/hwfp_vec.c) ------------------ */

float hwfp_vdot(const float *a, const float *b, int n);			/* sum a[i]*b[i] */
void hwfp_vaxpy(float *y, const float *a, const float *x, int n);	/* y[i] += *a * x[i] */
void hwfp_vmul(float *z, const float *x, const float *y, int n);	/* z[i] = x[i]*y[i] */
void hwfp_vadd(float *z, const float *x, const float *y, int n);	/* z[i] = x[i]+y[i] */
void hwfp_vtanh(float *y, const float *x, int n);			/* y[i] = tanh(x[i]) */
void hwfp_vsigmoid(float *y, const float *x, int n);			/* y[i] = sigmoid(x[i]) */
void hwfp_vglu(float *y, const float *x, const float *g, int n);	/* y[i] = x[i]*sigmoid(g[i]) */

/* ---- scalar helpers ---------------------------------------------------------- */

#define HWFP_TANH_N0 952.52801514f
#define HWFP_TANH_N1 96.39235687f
#define HWFP_TANH_N2 0.60863042f
#define HWFP_TANH_D0 952.72399902f
#define HWFP_TANH_D1 413.36801147f
#define HWFP_TANH_D2 11.88600922f

#if defined(__clang__) || defined(__XCC__)

static inline float hwfp_madd(float acc, float a, float b) { return acc + a * b; }
static inline float hwfp_mul(float a, float b) { return a * b; }
static inline float hwfp_add(float a, float b) { return a + b; }
static inline float hwfp_min(float a, float b) { return a < b ? a : b; }
static inline float hwfp_max(float a, float b) { return a > b ? a : b; }
static inline float hwfp_recip(float x) { return 1.0f / x; }
static inline float hwfp_div(float a, float b) { return a / b; }

static inline float hwfp_tanh(float x)
{
	float x2 = x * x;
	float num = (HWFP_TANH_N2 * x2 + HWFP_TANH_N1) * x2 + HWFP_TANH_N0;
	float den = (HWFP_TANH_D2 * x2 + HWFP_TANH_D1) * x2 + HWFP_TANH_D0;
	return hwfp_max(-1.0f, hwfp_min(1.0f, num * x / den));
}

#else	/* GCC: inline assembly; GCC never uses AE_DR, so nothing to clobber */

static inline uint32_t hwfp_bits_(float f)
{
	uint32_t u;
	memcpy(&u, &f, sizeof(u));
	return u;
}

static inline float hwfp_float_(uint32_t u)
{
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

/* r = op(a, b) on aed0/aed1 */
#define HWFP_BINOP_(insn, a, b) ({						\
	uint32_t r_;								\
	__asm__("wfr aed0, %1\n\twfr aed1, %2\n\t" insn " aed0, aed0, aed1\n\t"	\
		"rfr %0, aed0" : "=a"(r_) : "a"(hwfp_bits_(a)), "a"(hwfp_bits_(b)));	\
	hwfp_float_(r_); })

static inline float hwfp_mul(float a, float b) { return HWFP_BINOP_("mul.s", a, b); }
static inline float hwfp_add(float a, float b) { return HWFP_BINOP_("add.s", a, b); }
static inline float hwfp_min(float a, float b) { return HWFP_BINOP_("min.s", a, b); }
static inline float hwfp_max(float a, float b) { return HWFP_BINOP_("max.s", a, b); }

/* acc + a*b, one rounding */
static inline float hwfp_madd(float acc, float a, float b)
{
	uint32_t r;
	__asm__("wfr aed0, %1\n\twfr aed1, %2\n\twfr aed2, %3\n\t"
		"madd.s aed0, aed1, aed2\n\trfr %0, aed0"
		: "=a"(r) : "a"(hwfp_bits_(acc)), "a"(hwfp_bits_(a)), "a"(hwfp_bits_(b)));
	return hwfp_float_(r);
}

/* 1/x: Cadence's RECIP.S sequence, seed + two Newton steps */
/* aed<r> = 1 / aed<x>, aed<t> scratch */
#define HWFP_RECIP_ASM_(x, r, t)						\
	"recip0.s aed" #r ", aed" #x "\n\t"					\
	"const.s aed" #t ", 1\n\tmsub.s aed" #t ", aed" #x ", aed" #r "\n\t"	\
	"maddn.s aed" #r ", aed" #r ", aed" #t "\n\t"				\
	"const.s aed" #t ", 1\n\tmsub.s aed" #t ", aed" #x ", aed" #r "\n\t"	\
	"maddn.s aed" #r ", aed" #r ", aed" #t "\n\t"

static inline float hwfp_recip(float x)
{
	uint32_t r;
	__asm__("wfr aed0, %1\n\t" HWFP_RECIP_ASM_(0, 1, 2) "rfr %0, aed1"
		: "=a"(r) : "a"(hwfp_bits_(x)));
	return hwfp_float_(r);
}

static inline float hwfp_div(float a, float b)
{
	return hwfp_mul(a, hwfp_recip(b));
}

/* Opus tanh_approx: x*num(x^2)/den(x^2), clamped to [-1, 1] */
static inline float hwfp_tanh(float x)
{
	static const float k[8] __attribute__((aligned(8))) = {
		HWFP_TANH_N0, HWFP_TANH_N1, HWFP_TANH_N2, HWFP_TANH_D0,
		HWFP_TANH_D1, HWFP_TANH_D2, 1.0f, -1.0f,
	};
	uint32_t r;

	__asm__("wfr aed0, %1\n\t"			/* x */
		"mul.s aed1, aed0, aed0\n\t"		/* x2 */
		"ae_l32.i aed2, %2, 8\n\t"		/* num = N2 */
		"ae_l32.i aed3, %2, 4\n\t"
		"madd.s aed3, aed2, aed1\n\t"		/* N1 + N2*x2 */
		"ae_l32.i aed2, %2, 0\n\t"
		"madd.s aed2, aed3, aed1\n\t"		/* num = N0 + (..)*x2 */
		"ae_l32.i aed3, %2, 20\n\t"		/* D2 */
		"ae_l32.i aed4, %2, 16\n\t"
		"madd.s aed4, aed3, aed1\n\t"		/* D1 + D2*x2 */
		"ae_l32.i aed3, %2, 12\n\t"
		"madd.s aed3, aed4, aed1\n\t"		/* den = D0 + (..)*x2 */
		"mul.s aed2, aed2, aed0\n\t"		/* num*x */
		HWFP_RECIP_ASM_(3, 5, 6)		/* aed5 = 1/den */
		"mul.s aed2, aed2, aed5\n\t"
		"ae_l32.i aed3, %2, 24\n\t"
		"min.s aed2, aed2, aed3\n\t"		/* clamp to 1 */
		"ae_l32.i aed3, %2, 28\n\t"
		"max.s aed2, aed2, aed3\n\t"		/* and -1 */
		"rfr %0, aed2"
		: "=a"(r) : "a"(hwfp_bits_(x)), "a"(k) : "memory");
	return hwfp_float_(r);
}

#endif

/* Opus sigmoid_approx */
static inline float hwfp_sigmoid(float x)
{
	return hwfp_madd(0.5f, 0.5f, hwfp_tanh(hwfp_mul(0.5f, x)));
}

#endif /* HWFP_H */
