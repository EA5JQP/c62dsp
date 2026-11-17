/*
 * hwfp array functions for GCC builds (see include/hwfp.h): 2-way SIMD loops
 * on the HiFi4 FPU. Each FP instruction works on both 32-bit halves of an
 * AE_DR register, so a 64-bit load (ae_l32x2) brings in two elements; a
 * 32-bit load (ae_l32) replicates one into both halves (odd tail).
 *
 * Windowed ABI, GCC soft-float convention: pointers and ints in a2..a7, a
 * float result in a2. Arrays 8-byte aligned.
 *
 * tanh/sigmoid: Opus' tanh_approx/sigmoid_approx (BSD-3-Clause, Copyright (c)
 * 2018 Mozilla, 2008-2011 Octasic Inc., 2012-2017 Jean-Marc Valin).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

	.section .rodata
	.align	8
hwfp_tanh_k:				/* N0 N1 N2 D0 D1 D2 */
	.float	952.52801514, 96.39235687, 0.60863042
	.float	952.72399902, 413.36801147, 11.88600922

	.text

	.macro	FUNC name
	.global	\name
	.type	\name, @function
	.align	4
\name:
	entry	a1, 32
	.endm

/* ---- float hwfp_vdot(const float *a, const float *b, int n) --------------- */

	FUNC	hwfp_vdot
	const.s	aed0, 0			/* two pair accumulators (latency) */
	const.s	aed1, 0
	const.s	aed6, 0			/* scalar tail accumulator */
	srai	a5, a4, 2
	loopnez	a5, 1f			/* 4 elements per iteration */
	ae_l32x2.ip aed2, a2, 8
	ae_l32x2.ip aed3, a3, 8
	ae_l32x2.ip aed4, a2, 8
	ae_l32x2.ip aed5, a3, 8
	madd.s	aed0, aed2, aed3
	madd.s	aed1, aed4, aed5
1:	extui	a5, a4, 0, 2
	loopnez	a5, 2f
	ae_l32.ip aed2, a2, 4
	ae_l32.ip aed3, a3, 4
	madd.s	aed6, aed2, aed3
2:	add.s	aed0, aed0, aed1
	ae_s32x2.i aed0, a1, 0		/* add the two halves */
	ae_l32.i aed1, a1, 0
	ae_l32.i aed2, a1, 4
	add.s	aed1, aed1, aed2
	add.s	aed1, aed1, aed6
	rfr	a2, aed1
	retw

/* ---- void hwfp_vaxpy(float *y, const float *a, const float *x, int n) ------ */

	FUNC	hwfp_vaxpy
	ae_l32.i aed0, a3, 0		/* scale, both halves */
	srai	a6, a5, 1
	loopnez	a6, 1f
	ae_l32x2.ip aed1, a4, 8
	ae_l32x2.i aed2, a2, 0
	madd.s	aed2, aed1, aed0
	ae_s32x2.ip aed2, a2, 8
1:	bbci	a5, 0, 2f
	ae_l32.i aed1, a4, 0
	ae_l32.i aed2, a2, 0
	madd.s	aed2, aed1, aed0
	ae_s32.l.i aed2, a2, 0
2:	retw

/* ---- void hwfp_vmul/vadd(float *z, const float *x, const float *y, int n) -- */

	.macro	BINOP name, insn
	FUNC	\name
	srai	a6, a5, 1
	loopnez	a6, 1f
	ae_l32x2.ip aed0, a3, 8
	ae_l32x2.ip aed1, a4, 8
	\insn	aed0, aed0, aed1
	ae_s32x2.ip aed0, a2, 8
1:	bbci	a5, 0, 2f
	ae_l32.i aed0, a3, 0
	ae_l32.i aed1, a4, 0
	\insn	aed0, aed0, aed1
	ae_s32.l.i aed0, a2, 0
2:	retw
	.endm

	BINOP	hwfp_vmul, mul.s
	BINOP	hwfp_vadd, add.s

/* ---- tanh core ------------------------------------------------------------
 * In: aed0 = x (both halves). Out: aed3 = tanh(x). Scratch aed1..aed7.
 * Constants (TANH_SETUP): aed8 N0, aed9 N1, aed10 N2, aed11 D0, aed12 D1,
 * aed13 D2, aed14 +1, aed15 -1. a8 scratch. */

	.macro	TANH_SETUP
	movi	a8, hwfp_tanh_k
	ae_l32.i aed8, a8, 0
	ae_l32.i aed9, a8, 4
	ae_l32.i aed10, a8, 8
	ae_l32.i aed11, a8, 12
	ae_l32.i aed12, a8, 16
	ae_l32.i aed13, a8, 20
	const.s	aed14, 1
	neg.s	aed15, aed14
	.endm

	.macro	TANH_CORE
	mul.s	aed1, aed0, aed0	/* x2 */
	ae_mov	aed2, aed9
	madd.s	aed2, aed10, aed1	/* N1 + N2*x2 */
	ae_mov	aed3, aed8
	madd.s	aed3, aed2, aed1	/* num = N0 + (..)*x2 */
	ae_mov	aed4, aed12
	madd.s	aed4, aed13, aed1	/* D1 + D2*x2 */
	ae_mov	aed5, aed11
	madd.s	aed5, aed4, aed1	/* den = D0 + (..)*x2 */
	mul.s	aed3, aed3, aed0	/* num*x */
	recip0.s aed6, aed5		/* 1/den: seed + two Newton steps */
	const.s	aed7, 1
	msub.s	aed7, aed5, aed6
	maddn.s	aed6, aed6, aed7
	const.s	aed7, 1
	msub.s	aed7, aed5, aed6
	maddn.s	aed6, aed6, aed7
	mul.s	aed3, aed3, aed6
	min.s	aed3, aed3, aed14
	max.s	aed3, aed3, aed15
	.endm

/* ---- two streams at once (the main loops) ------------------------------------
 * The FP latency is 4 cycles and every element is one long dependency chain,
 * so two independent streams (two pairs = 4 elements) are interleaved
 * instruction by instruction. Registers are reused as values die, so one
 * stream needs four: in x (also den), x2 (also 1/den), a (temporary), b
 * (result). Same constants as TANH_CORE (aed8..aed15). */

	.macro	TANH_PAIR xA, x2A, aA, bA, xB, x2B, aB, bB
	mul.s	\x2A, \xA, \xA		/* x2 */
	mul.s	\x2B, \xB, \xB
	ae_mov	\aA, aed9
	ae_mov	\aB, aed9
	madd.s	\aA, aed10, \x2A	/* N1 + N2*x2 */
	madd.s	\aB, aed10, \x2B
	ae_mov	\bA, aed8
	ae_mov	\bB, aed8
	madd.s	\bA, \aA, \x2A		/* num */
	madd.s	\bB, \aB, \x2B
	mul.s	\bA, \bA, \xA		/* num*x; x free */
	mul.s	\bB, \bB, \xB
	ae_mov	\aA, aed12
	ae_mov	\aB, aed12
	madd.s	\aA, aed13, \x2A	/* D1 + D2*x2 */
	madd.s	\aB, aed13, \x2B
	ae_mov	\xA, aed11
	ae_mov	\xB, aed11
	madd.s	\xA, \aA, \x2A		/* den, in x; x2 free */
	madd.s	\xB, \aB, \x2B
	recip0.s \x2A, \xA		/* 1/den, in x2: seed + two Newton steps */
	recip0.s \x2B, \xB
	const.s	\aA, 1
	const.s	\aB, 1
	msub.s	\aA, \xA, \x2A
	msub.s	\aB, \xB, \x2B
	maddn.s	\x2A, \x2A, \aA
	maddn.s	\x2B, \x2B, \aB
	const.s	\aA, 1
	const.s	\aB, 1
	msub.s	\aA, \xA, \x2A
	msub.s	\aB, \xB, \x2B
	maddn.s	\x2A, \x2A, \aA
	maddn.s	\x2B, \x2B, \aB
	mul.s	\bA, \bA, \x2A
	mul.s	\bB, \bB, \x2B
	min.s	\bA, \bA, aed14
	min.s	\bB, \bB, aed14
	max.s	\bA, \bA, aed15
	max.s	\bB, \bB, aed15
	.endm

	/* sigmoid of two streams: in aed0/aed4, out aed2/aed6 */
	.macro	SIGMOID_PAIR
	const.s	aed2, 3			/* 0.5 */
	const.s	aed6, 3
	mul.s	aed0, aed0, aed2
	mul.s	aed4, aed4, aed6
	TANH_PAIR aed0, aed1, aed2, aed3, aed4, aed5, aed6, aed7
	const.s	aed2, 3
	const.s	aed6, 3
	const.s	aed0, 3
	const.s	aed4, 3
	madd.s	aed2, aed0, aed3	/* 0.5 + 0.5*tanh */
	madd.s	aed6, aed4, aed7
	.endm

	/* sigmoid(x) = 0.5 + 0.5*tanh(0.5*x); in aed0, out aed4 */
	.macro	SIGMOID_CORE
	const.s	aed7, 3			/* 0.5 */
	mul.s	aed0, aed0, aed7
	TANH_CORE
	const.s	aed4, 3
	const.s	aed7, 3
	madd.s	aed4, aed7, aed3
	.endm

/* ---- void hwfp_vtanh(float *y, const float *x, int n) ---------------------- */

	FUNC	hwfp_vtanh
	TANH_SETUP
	srai	a5, a4, 2
	loopnez	a5, 1f			/* 4 elements: two interleaved pairs */
	ae_l32x2.ip aed0, a3, 8
	ae_l32x2.ip aed4, a3, 8
	TANH_PAIR aed0, aed1, aed2, aed3, aed4, aed5, aed6, aed7
	ae_s32x2.ip aed3, a2, 8
	ae_s32x2.ip aed7, a2, 8
1:	bbci	a4, 1, 2f		/* one more pair */
	ae_l32x2.ip aed0, a3, 8
	TANH_CORE
	ae_s32x2.ip aed3, a2, 8
2:	bbci	a4, 0, 3f		/* odd element */
	ae_l32.i aed0, a3, 0
	TANH_CORE
	ae_s32.l.i aed3, a2, 0
3:	retw

/* ---- void hwfp_vsigmoid(float *y, const float *x, int n) ------------------- */

	FUNC	hwfp_vsigmoid
	TANH_SETUP
	srai	a5, a4, 2
	loopnez	a5, 1f
	ae_l32x2.ip aed0, a3, 8
	ae_l32x2.ip aed4, a3, 8
	SIGMOID_PAIR
	ae_s32x2.ip aed2, a2, 8
	ae_s32x2.ip aed6, a2, 8
1:	bbci	a4, 1, 2f
	ae_l32x2.ip aed0, a3, 8
	SIGMOID_CORE
	ae_s32x2.ip aed4, a2, 8
2:	bbci	a4, 0, 3f
	ae_l32.i aed0, a3, 0
	SIGMOID_CORE
	ae_s32.l.i aed4, a2, 0
3:	retw

/* ---- void hwfp_vglu(float *y, const float *x, const float *g, int n) ------- */

	FUNC	hwfp_vglu
	TANH_SETUP
	srai	a6, a5, 2
	loopnez	a6, 1f
	ae_l32x2.ip aed0, a4, 8		/* g */
	ae_l32x2.ip aed4, a4, 8
	SIGMOID_PAIR
	ae_l32x2.ip aed0, a3, 8		/* x */
	ae_l32x2.ip aed4, a3, 8
	mul.s	aed2, aed2, aed0
	mul.s	aed6, aed6, aed4
	ae_s32x2.ip aed2, a2, 8
	ae_s32x2.ip aed6, a2, 8
1:	bbci	a5, 1, 4f
	ae_l32x2.ip aed0, a4, 8
	SIGMOID_CORE
	ae_l32x2.ip aed0, a3, 8
	mul.s	aed4, aed4, aed0
	ae_s32x2.ip aed4, a2, 8
4:	bbci	a5, 0, 2f
	ae_l32.i aed0, a4, 0
	SIGMOID_CORE
	ae_l32.i aed0, a3, 0
	mul.s	aed4, aed4, aed0
	ae_s32.l.i aed4, a2, 0
2:	retw
