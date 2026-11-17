/*
 * fargan_test: Codec2 3200 -> FARGAN (Codec2-mod-neural) offline on the CSK6.
 *
 * Codec2 parameter decoding and the conditioning network run on the HiFi4 in
 * float; the subframe network's matrix products run on the NPU in int8
 * (fargan_npu.h). The test bitstreams (20 LibriSpeech utterances, model/
 * testvec.bin) are in the image; the host asks for one utterance at a time and
 * reads the 16 kHz output in windows over SWD, then compares it with the host
 * build of the same code (host/) and with the PyTorch reference.
 *
 * No XOS: main() runs everything. Exchange area: AP shared SRAM bank 4 (CP and
 * AP 0x200C0000, 64 KB, readable over SWD; free while no LSF runs):
 *   +0x000  words, see enum io
 *   +0x080  self-test details per layer (selftest())
 *   +0x400  window: up to WIN int16 samples
 * Host protocol (tools/run_dsp.py): write REQ = seq << 24 | utt << 12 | win,
 * wait for ACK == REQ, read NSAMP samples. A new utterance is decoded
 * completely (timed) before its first window is returned.
 * UPTIME counts 100 ms periods since the DSP started, while idle: if it goes
 * back, the ARM rebooted and reloaded the DSP (and zeroed this bank).
 * DIAG0 (AP 0x280BF00C): 0xF6A00000 | stage, 0xF6AD0000 | utt while decoding,
 * 0xF6A0900D when idle, 0xDEAD00xx on errors.
 */
#include <stdint.h>
#include <string.h>

#include "ClockManager.h"
#include "c62_diag.h"
#include "luna.h"
#include "c2fargan.h"
#include "fargan_npu.h"
#include "fargan_kernels.h"

#define IO      ((volatile uint32_t *)0x200C0000)
#define IO_DATA ((int16_t *)0x200C0400)
#define WIN     32000
#define MAGIC   0x4E414746u	/* "FGAN" */

enum io {
	W_MAGIC, W_STATE, W_NUTT, W_C2F_SIZE,
	W_CPU_HZ, W_NPU_HZ, W_ST_LAYERS, W_ST_WRONG,
	W_ST_COMPARED, W_REQ, W_ACK, W_NSAMP,
	W_TOTAL, W_FRAMES, W_CYC_MAX, W_CYC_LO,
	W_CYC_HI, W_NPU_LO, W_NPU_HI, W_QUANT_LO,
	W_QUANT_HI, W_COND_LO, W_COND_HI, W_CALLS,
	W_ST_FIRST_BAD, W_UPTIME, W_KT_RESULT, W_KT_ERR,
	W_UNALIGNED, W_ACT_LO, W_ACT_HI, W_WORDS
};

enum state { S_INIT = 1, S_SELFTEST, S_READY, S_DECODING, S_ERROR = 0xDEAD };

struct tv_entry {
	uint32_t offset, bytes;
	char name[24];
};
extern const uint8_t fargan_testvec[];	/* weights.S */

#define MAX_SAMPLES (500 * C2F_SAMPLES_PER_FRAME)	/* longest test file: 490 frames */
static int16_t s_pcm[MAX_SAMPLES] __attribute__((aligned(64)));
static uint64_t s_dec_mem[2048];	/* c2f_decoder, 16 KB */

/* libluna calls printf() on error paths; the min-rt printf may trap. */
int printf(const char *fmt, ...)
{
	(void)fmt;
	return 0;
}

/* AP SRAM is write-back cached on the CP */
static void flush(const volatile void *p, uint32_t bytes)
{
	for (uint32_t a = (uint32_t)p & ~31u; a < (uint32_t)p + bytes; a += 32)
		__asm__ volatile("dhwb %0, 0" ::"r"(a) : "memory");
	__asm__ volatile("dsync" ::: "memory");
}

static uint32_t read_req(void)
{
	__asm__ volatile("dhi %0, 0\n dsync" ::"r"(&IO[W_REQ]) : "memory");
	return IO[W_REQ];
}

static void io_set(enum io w, uint32_t v)
{
	IO[w] = v;
	flush(&IO[w], 4);
}

static void fail(uint32_t code)
{
	io_set(W_STATE, S_ERROR << 16 | code);
	c62_diag0(0xDEAD0000u | code);
	for (;;)
		;
}

/* Every NPU layer once with a fixed input against the HiFi4: exact int32.
 * Per layer the wrong outputs (IO word 32 + layer) and the first wrong row
 * (IO word 64 + layer, 0xFFFF = none). */
static void selftest(void)
{
	uint32_t wrong = 0, compared = 0, first_bad = 0;

	for (int l = 0; l < fargan_nb_layers; l++) {
		const fargan_layer *L = &fargan_layers[l];
		const int8_t *w = L->weights;
		uint32_t lw = 0, lfirst = 0xFFFF;

		for (int k = 0; k < L->nb_inputs; k++)
			fargan_npu_x[k] = (int8_t)((k * 13 + l * 7) % 255 - 127);
		memset(fargan_npu_out, 0x55, L->nb_outputs * 4);
		fargan_npu_matvec(w, L->nb_outputs, L->nb_inputs);
		for (int n = 0; n < L->nb_outputs; n++) {
			int32_t acc = 0;
			for (int k = 0; k < L->nb_inputs; k++)
				acc += w[n * L->nb_inputs + k] * fargan_npu_x[k];
			if (acc != fargan_npu_out[n]) {
				if (!lw)
					lfirst = n;
				lw++;
			}
			compared++;
		}
		if (l < 32) {
			IO[32 + l] = lw;
			IO[64 + l] = lfirst;
		}
		if (lw && !wrong)
			first_bad = (uint32_t)l << 16 | lfirst;
		wrong += lw;
	}
	IO[W_ST_LAYERS] = fargan_nb_layers;
	IO[W_ST_WRONG] = wrong;
	IO[W_ST_COMPARED] = compared;
	IO[W_ST_FIRST_BAD] = first_bad;
	flush(IO, 0x180);
}

static uint32_t decode(uint32_t utt)
{
	const uint32_t *hdr = (const uint32_t *)fargan_testvec;
	const struct tv_entry *e = (const struct tv_entry *)(fargan_testvec + 8) + utt;
	const uint8_t *bits = fargan_testvec + e->offset;
	uint32_t frames = e->bytes / C2F_BYTES_PER_FRAME, max = 0;
	uint64_t total = 0;
	c2f_decoder *dec = (c2f_decoder *)s_dec_mem;

	if (utt >= hdr[1] || frames * C2F_SAMPLES_PER_FRAME > MAX_SAMPLES)
		fail(3);
	c62_diag0(0xF6AD0000u | utt);
	io_set(W_STATE, S_DECODING);
	c2f_init(dec);
	memset(&fargan_prof, 0, sizeof(fargan_prof));
	for (uint32_t f = 0; f < frames; f++) {
		uint32_t t0 = fargan_cycles(), dt;

		c2f_decode(dec, s_pcm + f * C2F_SAMPLES_PER_FRAME, bits + f * C2F_BYTES_PER_FRAME);
		dt = fargan_cycles() - t0;
		total += dt;
		if (dt > max)
			max = dt;
	}
	IO[W_TOTAL] = frames * C2F_SAMPLES_PER_FRAME;
	IO[W_FRAMES] = frames;
	IO[W_CYC_MAX] = max;
	IO[W_CYC_LO] = (uint32_t)total;
	IO[W_CYC_HI] = (uint32_t)(total >> 32);
	IO[W_NPU_LO] = (uint32_t)fargan_prof.npu;
	IO[W_NPU_HI] = (uint32_t)(fargan_prof.npu >> 32);
	IO[W_QUANT_LO] = (uint32_t)fargan_prof.quant;
	IO[W_QUANT_HI] = (uint32_t)(fargan_prof.quant >> 32);
	IO[W_COND_LO] = (uint32_t)fargan_prof.cond;
	IO[W_COND_HI] = (uint32_t)(fargan_prof.cond >> 32);
	IO[W_CALLS] = fargan_prof.calls;
	IO[W_UNALIGNED] = fargan_prof.unaligned;
	IO[W_ACT_LO] = (uint32_t)fargan_prof.act;
	IO[W_ACT_HI] = (uint32_t)(fargan_prof.act >> 32);
	flush(IO, W_WORDS * 4);
	return frames * C2F_SAMPLES_PER_FRAME;
}

int main(void)
{
	uint32_t ack = 0, cur = 0xFFFFFFFFu, total = 0, beat;

	/* FPU (coprocessor 1) and the rest: no XOS to enable them lazily */
	__asm__ volatile("movi a8, 0xFF\n wsr.cpenable a8\n rsync" ::: "a8");
	c62_diag0(0xF6A00001u);
	for (int i = 0; i < W_WORDS; i++)
		IO[i] = 0;
	IO[W_STATE] = S_INIT;
	IO[W_NUTT] = ((const uint32_t *)fargan_testvec)[1];
	IO[W_C2F_SIZE] = c2f_size();
	if (((const uint32_t *)fargan_testvec)[0] != 0x56543243u)	/* "C2TV" */
		fail(1);
	if (c2f_size() > sizeof(s_dec_mem))
		fail(2);

	/* As in the vendor CP startup: NPU clock on, NPU out of reset */
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all)
		IP_SYSCTRL->REG_SW_RESET_NPU.all = 0;
	IO[W_CPU_HZ] = CRM_GetCpFreq();
	IO[W_NPU_HZ] = CRM_GetNpuFreq();
	luna_init();
	IO[W_STATE] = S_SELFTEST;
	flush(IO, W_WORDS * 4);

	c62_diag0(0xF6A00002u);
	selftest();
	{
		float err;
		IO[W_KT_RESULT] = fargan_kernels_selftest(&err);
		memcpy((void *)&IO[W_KT_ERR], &err, 4);
		flush(IO, W_WORDS * 4);
		if (IO[W_KT_RESULT])
			fail(0x40 | IO[W_KT_RESULT]);
	}
	IO[W_MAGIC] = MAGIC;
	io_set(W_STATE, S_READY);
	c62_diag0(0xF6A0900Du);

	beat = fargan_cycles();
	for (;;) {
		uint32_t req = read_req(), utt, win, n;

		if (req == ack) {
			if (fargan_cycles() - beat > IO[W_CPU_HZ] / 10) {
				beat += IO[W_CPU_HZ] / 10;
				io_set(W_UPTIME, IO[W_UPTIME] + 1);
			}
			continue;
		}
		utt = (req >> 12) & 0xFFF;
		win = req & 0xFFF;
		if (utt != cur) {
			total = decode(utt);
			cur = utt;
		}
		n = win * WIN < total ? total - win * WIN : 0;
		if (n > WIN)
			n = WIN;
		memcpy(IO_DATA, s_pcm + win * WIN, n * 2);
		flush(IO_DATA, n * 2);
		IO[W_NSAMP] = n;
		IO[W_STATE] = S_READY;
		IO[W_ACK] = req;
		flush(IO, W_WORDS * 4);
		ack = req;
		c62_diag0(0xF6A0900Du);
	}
}
