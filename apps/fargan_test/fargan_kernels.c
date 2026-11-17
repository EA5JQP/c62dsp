/*
 * fargan_kernels.c - the float loops of FARGAN's int8 layers and activations,
 * with HiFi4 2-way float SIMD under xt-clang (scalar float C costs ~7 cycles
 * per operation there, apps/fp_bench) and plain C elsewhere (host build, GCC).
 *
 * SIMD paths take any alignment (rescale: acc and scale 8-byte aligned, which
 * the backend buffer and the exported tables are) and any n. tanh/sigmoid are
 * Opus' rational approximations (vec.h tanh_approx), the same arithmetic in
 * pairs.
 * fargan_kernels_selftest() compares every SIMD path with the scalar one.
 */
#include <stdint.h>
#include "fargan_kernels.h"
#include "fargan_npu.h"

#if defined(__XTENSA__) && (defined(__XCC__) || defined(__clang__))
#include <xtensa/tie/xt_hifi4.h>
#define FARGAN_SIMD 1
#endif

#define N0 952.52801514f
#define N1 96.39235687f
#define N2 0.60863042f
#define D0 952.72399902f
#define D1 413.36801147f
#define D2 11.88600922f

/* ---- scalar ---------------------------------------------------------------- */

static float maxabs_c(const float *x, int n)
{
	float m = 0.f;

	for (int i = 0; i < n; i++) {
		float a = x[i] < 0.f ? -x[i] : x[i];
		if (a > m)
			m = a;
	}
	return m;
}

static void quant_c(int8_t *q, const float *x, float inv, int n)
{
	for (int i = 0; i < n; i++) {
		float v = x[i] * inv;
		int r = (int)(v < 0.f ? v - 0.5f : v + 0.5f);
		q[i] = (int8_t)(r > 127 ? 127 : (r < -127 ? -127 : r));
	}
}

static void rescale_c(float *out, const int32_t *acc, const float *scale, float s, const float *bias, int n)
{
	for (int i = 0; i < n; i++)
		out[i] = (float)acc[i] * (scale[i] * s) + (bias ? bias[i] : 0.f);
}

static float tanh_c(float x)
{
	float x2 = x * x;
	float num = (N2 * x2 + N1) * x2 + N0;
	float den = (D2 * x2 + D1) * x2 + D0;
	float y = num * x / den;

	return y > 1.f ? 1.f : (y < -1.f ? -1.f : y);
}

static void tanh_vc(float *y, const float *x, int n)
{
	for (int i = 0; i < n; i++)
		y[i] = tanh_c(x[i]);
}

static void sigmoid_vc(float *y, const float *x, int n)
{
	for (int i = 0; i < n; i++)
		y[i] = .5f + .5f * tanh_c(.5f * x[i]);
}

/* ---- SIMD ------------------------------------------------------------------ */

#ifdef FARGAN_SIMD
/*
 * Unaligned pair loads/stores (XT_LASX2IP / XT_SASX2IP through an alignment
 * register) so any float array works; an odd last element goes through the
 * scalar code. The FPU's results take ~4 cycles and xt-clang does not overlap
 * loop iterations here, so the loops work on 4 independent pairs at a time.
 */
#define LD(v) XT_LASX2IP(v, al, px)
#define ST(v) XT_SASX2IP(v, ao, py)

static float maxabs_s(const float *x, int n)
{
	const xtfloatx2 *px = (const xtfloatx2 *)x;
	ae_valign al = XT_LASX2PP(px);
	xtfloatx2 m0 = (xtfloatx2)0.f, m1 = m0, m2 = m0, m3 = m0, v0, v1, v2, v3;
	float m;
	int i = 0;

	for (; i + 7 < n; i += 8) {
		LD(v0); LD(v1); LD(v2); LD(v3);
		m0 = XT_MAX_SX2(m0, XT_ABS_SX2(v0));
		m1 = XT_MAX_SX2(m1, XT_ABS_SX2(v1));
		m2 = XT_MAX_SX2(m2, XT_ABS_SX2(v2));
		m3 = XT_MAX_SX2(m3, XT_ABS_SX2(v3));
	}
	for (; i + 1 < n; i += 2) {
		LD(v0);
		m0 = XT_MAX_SX2(m0, XT_ABS_SX2(v0));
	}
	m = XT_RMAX_S(XT_MAX_SX2(XT_MAX_SX2(m0, m1), XT_MAX_SX2(m2, m3)));
	if (i < n) {
		float t = maxabs_c(x + i, 1);
		m = t > m ? t : m;
	}
	return m;
}

static inline ae_int32x2 quant_x2(xtfloatx2 v, xtfloatx2 vinv, ae_int32x2 hi, ae_int32x2 lo)
{
	ae_int32x2 r = XT_TRUNC_SX2(XT_FIROUND_SX2(XT_MUL_SX2(v, vinv)), 0);

	return AE_MAX32(AE_MIN32(r, hi), lo);
}

#define PUT8(r, q) do { (q)[0] = (int8_t)AE_MOVAD32_H(r); (q)[1] = (int8_t)AE_MOVAD32_L(r); } while (0)

/* q = clamp(round(x * inv)), round half away from zero as quant_c */
static void quant_s(int8_t *q, const float *x, float inv, int n)
{
	const xtfloatx2 *px = (const xtfloatx2 *)x;
	ae_valign al = XT_LASX2PP(px);
	xtfloatx2 vinv = inv, v0, v1, v2, v3;
	ae_int32x2 hi = AE_MOVDA32(127), lo = AE_MOVDA32(-127), r0, r1, r2, r3;
	int i = 0;

	for (; i + 7 < n; i += 8) {
		LD(v0); LD(v1); LD(v2); LD(v3);
		r0 = quant_x2(v0, vinv, hi, lo);
		r1 = quant_x2(v1, vinv, hi, lo);
		r2 = quant_x2(v2, vinv, hi, lo);
		r3 = quant_x2(v3, vinv, hi, lo);
		PUT8(r0, q + i); PUT8(r1, q + i + 2); PUT8(r2, q + i + 4); PUT8(r3, q + i + 6);
	}
	for (; i + 1 < n; i += 2) {
		LD(v0);
		r0 = quant_x2(v0, vinv, hi, lo);
		PUT8(r0, q + i);
	}
	if (i < n)
		quant_c(q + i, x + i, inv, 1);
}

/* acc and scale 8-byte aligned (backend buffer, exported tables), out/bias any */
static void rescale_s(float *out, const int32_t *acc, const float *scale, float s, const float *bias, int n)
{
	const ae_int32x2 *pa = (const ae_int32x2 *)acc;
	const xtfloatx2 *ps = (const xtfloatx2 *)scale, *px = (const xtfloatx2 *)bias;
	xtfloatx2 *py = (xtfloatx2 *)out, vs = s, c0, c1, c2, c3, b0, b1, b2, b3, y0, y1, y2, y3;
	ae_valign al = AE_ZALIGN64(), ao = AE_ZALIGN64();
	ae_int32x2 a0, a1, a2, a3;
	int i = 0;

	b0 = b1 = b2 = b3 = (xtfloatx2)0.f;
	if (bias)		/* priming reads memory: never from NULL */
		al = XT_LASX2PP(px);
	for (; i + 7 < n; i += 8) {
		AE_L32X2_IP(a0, pa, 8); AE_L32X2_IP(a1, pa, 8); AE_L32X2_IP(a2, pa, 8); AE_L32X2_IP(a3, pa, 8);
		XT_LSX2IP(c0, ps, 8); XT_LSX2IP(c1, ps, 8); XT_LSX2IP(c2, ps, 8); XT_LSX2IP(c3, ps, 8);
		if (bias) {
			LD(b0); LD(b1); LD(b2); LD(b3);
		}
		c0 = XT_MUL_SX2(c0, vs); c1 = XT_MUL_SX2(c1, vs); c2 = XT_MUL_SX2(c2, vs); c3 = XT_MUL_SX2(c3, vs);
		y0 = b0; y1 = b1; y2 = b2; y3 = b3;
		XT_MADD_SX2(y0, XT_FLOAT_SX2(a0, 0), c0);
		XT_MADD_SX2(y1, XT_FLOAT_SX2(a1, 0), c1);
		XT_MADD_SX2(y2, XT_FLOAT_SX2(a2, 0), c2);
		XT_MADD_SX2(y3, XT_FLOAT_SX2(a3, 0), c3);
		ST(y0); ST(y1); ST(y2); ST(y3);
	}
	for (; i + 1 < n; i += 2) {
		AE_L32X2_IP(a0, pa, 8);
		XT_LSX2IP(c0, ps, 8);
		if (bias)
			LD(b0);
		y0 = b0;
		XT_MADD_SX2(y0, XT_FLOAT_SX2(a0, 0), XT_MUL_SX2(c0, vs));
		ST(y0);
	}
	XT_SASX2POSFP(ao, py);
	if (i < n)
		rescale_c(out + i, acc + i, scale + i, s, bias ? bias + i : 0, 1);
}

/* 1 / d: reciprocal seed and two Newton steps (relative error ~1e-7) */
static inline xtfloatx2 recip_x2(xtfloatx2 d)
{
	xtfloatx2 r = XT_RECIP0_SX2(d), e;

	e = (xtfloatx2)1.f; XT_MSUB_SX2(e, d, r); XT_MADD_SX2(r, r, e);
	e = (xtfloatx2)1.f; XT_MSUB_SX2(e, d, r); XT_MADD_SX2(r, r, e);
	return r;
}

/* den = D2 x^4 + D1 x^2 + D0 >= D0 > 0: no zero or sign issues for the seed */
static inline xtfloatx2 tanh_x2(xtfloatx2 x)
{
	xtfloatx2 x2 = XT_MUL_SX2(x, x), num = N1, den = D1, n0 = N0, d0 = D0;

	XT_MADD_SX2(num, (xtfloatx2)N2, x2);	/* N2 x2 + N1 */
	XT_MADD_SX2(den, (xtfloatx2)D2, x2);
	XT_MADD_SX2(n0, num, x2);		/* (..) x2 + N0 */
	XT_MADD_SX2(d0, den, x2);
	return XT_MAX_SX2(XT_MIN_SX2(XT_MUL_SX2(XT_MUL_SX2(n0, x), recip_x2(d0)), (xtfloatx2)1.f),
			  (xtfloatx2)-1.f);
}

static inline xtfloatx2 sigmoid_x2(xtfloatx2 x)
{
	xtfloatx2 half = .5f, r = half;

	XT_MADD_SX2(r, half, tanh_x2(XT_MUL_SX2(x, half)));	/* .5 + .5 tanh(x / 2) */
	return r;
}

#define ACT_LOOP(f)							\
	const xtfloatx2 *px = (const xtfloatx2 *)x;			\
	xtfloatx2 *py = (xtfloatx2 *)y, v0, v1, v2, v3;			\
	ae_valign al = XT_LASX2PP(px), ao = AE_ZALIGN64();		\
	int i = 0;							\
	for (; i + 7 < n; i += 8) {					\
		LD(v0); LD(v1); LD(v2); LD(v3);				\
		v0 = f(v0); v1 = f(v1); v2 = f(v2); v3 = f(v3);		\
		ST(v0); ST(v1); ST(v2); ST(v3);				\
	}								\
	for (; i + 1 < n; i += 2) {					\
		LD(v0);							\
		ST(f(v0));						\
	}								\
	XT_SASX2POSFP(ao, py)

static void tanh_vs(float *y, const float *x, int n)
{
	ACT_LOOP(tanh_x2);
	if (i < n)
		tanh_vc(y + i, x + i, 1);
}

static void sigmoid_vs(float *y, const float *x, int n)
{
	ACT_LOOP(sigmoid_x2);
	if (i < n)
		sigmoid_vc(y + i, x + i, 1);
}
#endif

#ifdef FARGAN_SIMD
#define PICK(simd, scalar) simd
#else
#define PICK(simd, scalar) scalar
#endif

float fargan_maxabs(const float *x, int n)
{
	return PICK(maxabs_s, maxabs_c)(x, n);
}

void fargan_quant(int8_t *q, const float *x, float inv, int n)
{
	PICK(quant_s, quant_c)(q, x, inv, n);
}

void fargan_rescale(float *out, const int32_t *acc, const float *scale, float s, const float *bias, int n)
{
	PICK(rescale_s, rescale_c)(out, acc, scale, s, bias, n);
}

void fargan_tanh(float *y, const float *x, int n)
{
	PICK(tanh_vs, tanh_vc)(y, x, n);
}

void fargan_sigmoid(float *y, const float *x, int n)
{
	PICK(sigmoid_vs, sigmoid_vc)(y, x, n);
}

/* ---- self-test ------------------------------------------------------------- */

static float absf(float v) { return v < 0.f ? -v : v; }

/* returns 0 or a failing check number; *err = max difference seen in tanh/sigmoid */
int fargan_kernels_selftest(float *err)
{
#ifdef FARGAN_SIMD
	static float x[64] __attribute__((aligned(8))), a[64] __attribute__((aligned(8))),
		b[64] __attribute__((aligned(8))), sc[64] __attribute__((aligned(8))),
		bi[64] __attribute__((aligned(8)));
	static int32_t acc[64] __attribute__((aligned(8)));
	static int8_t q1[64], q2[64];
	uint32_t seed = 12345;
	float e = 0.f;

	for (int i = 0; i < 64; i++) {
		seed = seed * 1103515245u + 12345u;
		x[i] = ((int32_t)(seed >> 8) - (1 << 23)) * (1.f / (1 << 21));	/* about -4..4 */
		sc[i] = 1e-3f * (i + 1);
		bi[i] = 0.01f * i - 0.3f;
		acc[i] = (int32_t)(seed >> 12) - (1 << 19);
	}
	x[7] = -4.75f;		/* the maximum |x| */
	x[10] = 2.5f / 127.f * 4.75f;	/* a rounding tie */
	if (maxabs_s(x, 64) != maxabs_c(x, 64))
		return 1;
	quant_s(q1, x, 127.f / 4.75f, 64);
	quant_c(q2, x, 127.f / 4.75f, 64);
	for (int i = 0; i < 64; i++)
		if (q1[i] - q2[i] > 1 || q2[i] - q1[i] > 1)
			return 2;
	rescale_s(a, acc, sc, 0.37f, bi, 64);
	rescale_c(b, acc, sc, 0.37f, bi, 64);
	for (int i = 0; i < 64; i++)
		if (absf(a[i] - b[i]) > 1e-5f * (1.f + absf(b[i])))
			return 3;
	tanh_vs(a, x, 64);
	tanh_vc(b, x, 64);
	for (int i = 0; i < 64; i++)
		e = absf(a[i] - b[i]) > e ? absf(a[i] - b[i]) : e;
	sigmoid_vs(a, x, 64);
	sigmoid_vc(b, x, 64);
	for (int i = 0; i < 64; i++)
		e = absf(a[i] - b[i]) > e ? absf(a[i] - b[i]) : e;
	rescale_s(a, acc, sc, 0.37f, 0, 63);
	rescale_c(b, acc, sc, 0.37f, 0, 63);
	for (int i = 0; i < 63; i++)
		if (absf(a[i] - b[i]) > 1e-5f * (1.f + absf(b[i])))
			return 7;
	/* unaligned arrays, odd lengths */
	tanh_vs(a + 1, x + 1, 61);
	tanh_vc(b + 1, x + 1, 61);
	for (int i = 1; i < 62; i++)
		e = absf(a[i] - b[i]) > e ? absf(a[i] - b[i]) : e;
	if (maxabs_s(x + 1, 63) != maxabs_c(x + 1, 63))
		return 5;
	rescale_s(a + 1, acc, sc, 0.37f, bi + 1, 63);
	rescale_c(b + 1, acc, sc, 0.37f, bi + 1, 63);
	for (int i = 1; i < 64; i++)
		if (absf(a[i] - b[i]) > 1e-5f * (1.f + absf(b[i])))
			return 6;
	*err = e;
	if (e > 1e-5f)
		return 4;
#else
	*err = 0.f;
#endif
	return 0;
}
