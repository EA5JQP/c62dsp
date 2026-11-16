/*
 * hwfp array functions for xt-clang builds (see include/hwfp.h): plain C,
 * which xt-clang compiles to the FPU. GCC builds use hwfp_vec.S.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "hwfp.h"

float hwfp_vdot(const float *a, const float *b, int n)
{
	float s = 0.0f;
	for (int i = 0; i < n; i++)
		s += a[i] * b[i];
	return s;
}

void hwfp_vaxpy(float *y, const float *a, const float *x, int n)
{
	for (int i = 0; i < n; i++)
		y[i] += *a * x[i];
}

void hwfp_vmul(float *z, const float *x, const float *y, int n)
{
	for (int i = 0; i < n; i++)
		z[i] = x[i] * y[i];
}

void hwfp_vadd(float *z, const float *x, const float *y, int n)
{
	for (int i = 0; i < n; i++)
		z[i] = x[i] + y[i];
}

void hwfp_vtanh(float *y, const float *x, int n)
{
	for (int i = 0; i < n; i++)
		y[i] = hwfp_tanh(x[i]);
}

void hwfp_vsigmoid(float *y, const float *x, int n)
{
	for (int i = 0; i < n; i++)
		y[i] = hwfp_sigmoid(x[i]);
}

void hwfp_vglu(float *y, const float *x, const float *g, int n)
{
	for (int i = 0; i < n; i++)
		y[i] = x[i] * hwfp_sigmoid(g[i]);
}
