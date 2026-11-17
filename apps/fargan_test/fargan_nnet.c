/*
 * fargan_nnet.c - Opus' nnet_default.c for FARGAN on the CSK6: int8 layers
 * (LinearLayer.weights set, see fargan_npu.h) through the backend with dynamic
 * int8 activations, float layers (none left) as in Opus.
 *
 * The int8 path is quant_eval.py's W8A8d variant: x_q = round(x / s),
 * s = max|x| / 127, then out[n] = scale[n] * s * sum_k w_q[n][k] x_q[k] + bias[n].
 */
#include "fargan_npu.h"

/* Opus' float code, renamed compute_linear_float() etc. */
#define RTCD_ARCH float
#include "nnet_arch.h"

fargan_prof_t fargan_prof;

static void linear_int8(const LinearLayer *l, float *out, const float *in)
{
	const int n = l->nb_outputs, k = l->nb_inputs;
	int8_t *xq = fargan_npu_x;
	const int32_t *acc = fargan_npu_out;
	float m = 0.f, inv, s;
	uint32_t t0, t1, t2;

	celt_assert(k <= FARGAN_NPU_MAX_INPUTS && n <= FARGAN_NPU_MAX_OUTPUTS);
	t0 = fargan_cycles();
	for (int i = 0; i < k; i++) {
		float a = in[i] < 0.f ? -in[i] : in[i];
		if (a > m)
			m = a;
	}
	if (m < 1e-12f)
		m = 1e-12f;
	s = m * (1.f / 127.f);
	inv = 127.f / m;
	for (int i = 0; i < k; i++) {
		float v = in[i] * inv;
		int q = (int)(v < 0.f ? v - 0.5f : v + 0.5f);
		xq[i] = (int8_t)(q > 127 ? 127 : (q < -127 ? -127 : q));
	}
	t1 = fargan_cycles();
	fargan_npu_matvec((const int8_t *)l->weights, n, k);
	t2 = fargan_cycles();
	if ((const int8_t *)l->weights >= fargan_cond_weights && (const int8_t *)l->weights < fargan_cond_weights_end)
		fargan_prof.cond += t2 - t1;
	else
		fargan_prof.npu += t2 - t1;
	for (int i = 0; i < n; i++)
		out[i] = (float)acc[i] * (l->scale[i] * s);
	if (l->bias)
		for (int i = 0; i < n; i++)
			out[i] += l->bias[i];
	fargan_prof.quant += (t1 - t0) + (fargan_cycles() - t2);
	fargan_prof.calls++;
}

void compute_linear_c(const LinearLayer *linear, float *out, const float *in)
{
	if (linear->float_weights) {
		compute_linear_float(linear, out, in);	/* not used: no float layer left */
	} else {
		linear_int8(linear, out, in);
	}
}

void compute_activation_c(float *output, const float *input, int N, int activation)
{
	compute_activation_float(output, input, N, activation);
}

void compute_conv2d_c(const Conv2dLayer *conv, float *out, float *mem, const float *in, int height,
		      int hstride, int activation)
{
	compute_conv2d_float(conv, out, mem, in, height, hstride, activation);
}
