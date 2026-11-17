/*
 * npu_luna.c - fargan_npu_matvec() on the CSK6: the NPU (libluna) for weights
 * in Data RAM 1, a HiFi4 kernel for the rest (the conditioning network, in
 * PSRAM).
 *
 * luna_mat_mul_q7_int32(W, x, out, n, k, 1, 0): W (n x k, int8, row-major)
 * times x (k x 1, int8), exact int32 results. All operands must be in Data RAM 1
 * (the weights are in .npu.data). At most 64 KB of W per call, counting the
 * rows rounded up to a multiple of 4: the NPU works on groups of 4 rows, and a
 * call of 409 x 160 (65,440 bytes, 66,560 rounded) gives wrong rows from row 0
 * on (measured: fargan_test self-test, 2026-11-17). Big layers are split into
 * chunks of a multiple of 8 rows.
 */
#include "fargan_npu.h"
#include "luna.h"
#include "luna_matrix_math.h"

#if defined(__clang__) || defined(__XCC__)
#include <xtensa/tie/xt_hifi4.h>
#endif

#define NPU_MAX_MATRIX 65536

static int8_t s_x[FARGAN_NPU_MAX_INPUTS] __attribute__((section(".npu.bss"), aligned(64)));
static int32_t s_out[FARGAN_NPU_MAX_OUTPUTS] __attribute__((section(".npu.bss"), aligned(64)));

int8_t *const fargan_npu_x = s_x;
int32_t *const fargan_npu_out = s_out;

uint32_t fargan_cycles(void)
{
	uint32_t c;
	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}

#define DRAM1_BASE 0x5FE00000u
#define DRAM1_SIZE 0xC0000u

static int16_t s_x16[FARGAN_NPU_MAX_INPUTS] __attribute__((aligned(8)));

/* out[n] = sum_k W[n][k] * x[k] on the HiFi4 (apps/npu_bench): AE_L8X4F loads
 * 4 int8 weights as 16-bit values << 8, AE_MULAAAAQ16 adds 4 products into a
 * 64-bit accumulator, two rows share each activation load. k % 4 == 0, rows
 * 4-byte aligned, x 8-byte aligned. ~2 MAC/cycle. */
static void matvec_hifi4(const int8_t *w, const int16_t *x, int32_t *out, int n, int k)
{
	int row = 0;

#if defined(__clang__) || defined(__XCC__)
	for (; row + 1 < n; row += 2) {
		const signed char *w0 = (const signed char *)w + row * k;
		const signed char *w1 = w0 + k;
		const ae_int16x4 *px = (const ae_int16x4 *)x;
		ae_int64 a0 = AE_ZERO64(), a1 = AE_ZERO64();

		for (int i = 0; i < k; i += 4) {
			ae_f16x4 wa, wb;
			ae_int16x4 xv;

			AE_L8X4F_IP(wa, w0, 4);
			AE_L8X4F_IP(wb, w1, 4);
			AE_L16X4_IP(xv, px, 8);
			AE_MULAAAAQ16(a0, (ae_int16x4)wa, xv);
			AE_MULAAAAQ16(a1, (ae_int16x4)wb, xv);
		}
		out[row] = AE_MOVAD32_L(AE_MOVINT32X2_FROMINT64(AE_SRAI64(a0, 8)));
		out[row + 1] = AE_MOVAD32_L(AE_MOVINT32X2_FROMINT64(AE_SRAI64(a1, 8)));
	}
#endif
	for (; row < n; row++) {
		int32_t acc = 0;
		for (int i = 0; i < k; i++)
			acc += w[row * k + i] * x[i];
		out[row] = acc;
	}
}

void fargan_npu_matvec(const int8_t *w, int n, int k)
{
	if ((uint32_t)w - DRAM1_BASE >= DRAM1_SIZE) {
		for (int i = 0; i < k; i++)
			s_x16[i] = s_x[i];
		matvec_hifi4(w, s_x16, s_out, n, k);
		return;
	}

	const int rows = (NPU_MAX_MATRIX / k) & ~7;

	for (int r = 0; r < n; r += rows) {
		int m = n - r < rows ? n - r : rows;
		luna_mat_mul_q7_int32((const q7_t *)w + r * k, s_x, s_out + r, m, k, 1, 0);
	}
}
