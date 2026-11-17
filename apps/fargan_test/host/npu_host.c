/* npu_host.c - fargan_npu_matvec() in plain C, for the host reference build. */
#include "fargan_npu.h"

static int8_t s_x[FARGAN_NPU_MAX_INPUTS];
static int32_t s_out[FARGAN_NPU_MAX_OUTPUTS];

int8_t *const fargan_npu_x = s_x;
int32_t *const fargan_npu_out = s_out;

uint32_t fargan_cycles(void)
{
	return 0;
}

void fargan_npu_matvec(const int8_t *w, int n, int k)
{
	for (int i = 0; i < n; i++) {
		int32_t acc = 0;
		for (int j = 0; j < k; j++)
			acc += w[i * k + j] * s_x[j];
		s_out[i] = acc;
	}
}
