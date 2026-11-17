/* fargan_kernels.h - FARGAN's float loops, HiFi4 SIMD or plain C (fargan_kernels.c) */
#ifndef FARGAN_KERNELS_H
#define FARGAN_KERNELS_H

#include <stdint.h>

float fargan_maxabs(const float *x, int n);
void fargan_quant(int8_t *q, const float *x, float inv, int n);
void fargan_rescale(float *out, const int32_t *acc, const float *scale, float s, const float *bias, int n);
void fargan_tanh(float *y, const float *x, int n);
void fargan_sigmoid(float *y, const float *x, int n);
int fargan_kernels_selftest(float *err);

#endif
