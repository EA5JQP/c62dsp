/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * A neural network on the NPU with Thinker: the model and test inputs that
 * tools/nn/nn.sh made (nn_data.S) go through Thinker's executor once each.
 * No XOS: main() runs them and then spins.
 *
 * Results in HiFi4 Data RAM 1 at 0x5FEBF200 (AP 0x280BF200), read over SWD
 * by tools/nn/check_npu.sh, which compares the outputs with Thinker's x86
 * executor's (tools/nn/out/output_N.bin):
 *   [0]  0x7E570000 done, 0x7E57EEnn failed at step nn (status in [1])
 *   [1]  Thinker status of the failed step (0 = T_SUCCESS)
 *   [2]  number of inputs   [3] output size in bytes
 *   [4]  NPU working memory used (Data RAM 1)   [5] PSRAM used
 *   [6]  cycles of the fastest tForward   [7] of the slowest
 *   [16...] the outputs, one after the other
 * DIAG0 (tools/jlink_diag.sh): 0x7E57000N at step N, then the same as [0].
 *
 * Thinker's memory plan: areas of type 2 must be NPU-reachable (HiFi4 Data
 * RAM 1: .sharedmem.bss, see boards/c62/c62_dsp.ld); the others go in PSRAM.
 */
#include <stdint.h>
#include <string.h>

#include "ClockManager.h"
#include "c62_diag.h"
#include "luna.h"
#include "thinker/thinker.h"
#include "thinker/thinker_status.h"

#define RESULTS     ((volatile uint32_t *)0x5FEBF200u)
#define OUT_WORDS   16
#define SHARE_SIZE  (64 * 1024)
#define PSRAM_SIZE  (256 * 1024)

extern const int8_t nn_model[], nn_model_end[], nn_inputs[], nn_inputs_end[];

static int8_t share_buf[SHARE_SIZE] __attribute__((section(".sharedmem.bss"), aligned(64)));
static int8_t psram_buf[PSRAM_SIZE] __attribute__((aligned(64)));
static int8_t input_buf[4096] __attribute__((aligned(64)));

#if !defined(__clang__) && !defined(__XCC__)
/* GCC (newlib): Cadence's C library has vectorized memset/memcpy under these
   names, which the prebuilt libluna calls; newlib's do the same job. */
void *__vec_memset(void *d, int c, size_t n) { return memset(d, c, n); }
void *__vec_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
#endif

/* Thinker moves data between PSRAM and the NPU's memory with these. The
   SDK's opicpy uses the DMA controller, waiting for its interrupt; this demo
   runs without XOS and interrupts, so it copies with the CPU, as opicpy does
   on FPGA builds. A CPU copy from PSRAM (cached) into Data RAM 1 is
   coherent; the NPU never reads PSRAM. */
void dma_cpy_async(int chn, void *dst, void *src, int32_t size)
{
	(void)chn;
	memcpy(dst, src, size);
}

void dma_wait_complete(int chn)
{
	(void)chn;
}

void opi_psram_cpy_out(void *dst, void *src, int32_t size)
{
	memcpy(dst, src, size);
}

static uint32_t ccount(void)
{
	uint32_t c;

	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}

static void step(uint32_t n)
{
	c62_diag0(0x7E570000u | n);
}

static int fail(uint32_t n, int status)
{
	RESULTS[1] = (uint32_t)status;
	RESULTS[0] = 0x7E57EE00u | n;
	c62_diag0(0x7E57EE00u | n);
	return -1;
}

static int run(void)
{
	tMemory mem[16];
	int32_t nmem = 0;
	uint32_t used_share = 0, used_psram = 0, tmin = ~0u, tmax = 0;
	tModelHandle model;
	tExecHandle exec;
	tData in, out;
	const uint32_t model_size = (uint32_t)(nn_model_end - nn_model);
	int i, n, st;

	step(1);
	if ((st = tInitialize()) != T_SUCCESS)
		return fail(1, st);
	step(2);
	if ((st = tGetMemoryPlan(mem, &nmem, nn_model, model_size)) != T_SUCCESS)
		return fail(2, st);
	for (i = 0; i < nmem; i++) {
		uint32_t sz = (mem[i].size_ + 63) & ~63u;

		if (mem[i].dptr_)
			continue;
		if (mem[i].dev_type_ == 2) {
			if (used_share + sz > SHARE_SIZE)
				return fail(3, (int)mem[i].size_);
			mem[i].dptr_ = (addr_type)(uintptr_t)(share_buf + used_share);
			used_share += sz;
		} else {
			if (used_psram + sz > PSRAM_SIZE)
				return fail(4, (int)mem[i].size_);
			mem[i].dptr_ = (addr_type)(uintptr_t)(psram_buf + used_psram);
			used_psram += sz;
		}
	}
	RESULTS[4] = used_share;
	RESULTS[5] = used_psram;
	step(5);
	if ((st = tModelInit(&model, (int8_t *)nn_model, model_size, mem, nmem)) != T_SUCCESS)
		return fail(5, st);
	step(6);
	if ((st = tCreateExecutor(model, &exec, mem, nmem)) != T_SUCCESS)
		return fail(6, st);

	/* Each input: as many bytes as the model's input has elements */
	if ((st = tGetInputInfo(exec, 0, &in)) != T_SUCCESS)
		return fail(7, st);
	uint32_t in_size = 1;
	for (i = 0; i < in.shape_.ndim_; i++)
		in_size *= in.shape_.dims_[i];
	in_size *= (in.dtype_ & 0xF);
	if (in_size > sizeof(input_buf) || in_size * NN_COUNT != (uint32_t)(nn_inputs_end - nn_inputs))
		return fail(8, (int)in_size);

	uint32_t out_size = 0;
	for (n = 0; n < NN_COUNT; n++) {
		memcpy(input_buf, nn_inputs + n * in_size, in_size);
		in.dptr_ = input_buf;
		if ((st = tSetInput(exec, 0, &in)) != T_SUCCESS)
			return fail(9, st);
		uint32_t t0 = ccount();
		st = tForward(exec);
		uint32_t t = ccount() - t0;
		if (st != T_SUCCESS)
			return fail(10, st);
		tmin = t < tmin ? t : tmin;
		tmax = t > tmax ? t : tmax;
		if ((st = tGetOutput(exec, 0, &out)) != T_SUCCESS)
			return fail(11, st);
		out_size = out.dtype_ & 0xF;
		for (i = 0; i < out.shape_.ndim_; i++)
			out_size *= out.shape_.dims_[i];
		if ((n + 1) * out_size > 4 * 240)
			return fail(12, (int)out_size);
		/* outputs one after the other, from word 16 on */
		for (i = 0; i < (int)out_size; i++)
			((volatile uint8_t *)&RESULTS[OUT_WORDS])[n * out_size + i] =
				((const uint8_t *)out.dptr_)[i];
	}
	RESULTS[2] = NN_COUNT;
	RESULTS[3] = out_size;
	RESULTS[6] = tmin;
	RESULTS[7] = tmax;
	RESULTS[1] = 0;
	RESULTS[0] = 0x7E570000u;
	c62_diag0(0x7E570000u);
	return 0;
}

int main(void)
{
	for (int i = 0; i < 256; i++)
		RESULTS[i] = 0;
	step(0);

	/* As in the vendor CP startup: NPU clock on, NPU out of reset */
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all)
		IP_SYSCTRL->REG_SW_RESET_NPU.all = 0;
	luna_init();

	run();
	for (;;)
		;
}
