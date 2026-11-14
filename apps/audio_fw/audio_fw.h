/*
 * apps/audio_fw: shared definitions between main.c (boot, LSF bring-up),
 * af_service.c (binder services) and audio_pump.c (stream pacing).
 */
#ifndef AUDIO_FW_H
#define AUDIO_FW_H

#include "xos.h"
#include "c62_diag.h"
#include "ic_stream.h"
#include "lsf.h"

#include <stdbool.h>
#include <stdint.h>

/* ---- streams (contract with OpenRTX's StreamManager.c) ------------------- */

#define STREAM_OUT0_ID    0	/* playback, DSP = consumer */
#define STREAM_OUT1_ID    1	/* playback, unused by OpenRTX */
#define STREAM_IN0_ID     3	/* capture, DSP = producer */

#define PCM_SAMPLE_RATE   48000
#define PCM_CELL_SIZE     2	/* 16-bit */
#define PCM_CHANNELS      2
#define PCM_FRAME_SAMPLES 480	/* 10 ms */
#define PCM_FRAME_BYTES   (PCM_FRAME_SAMPLES * PCM_CHANNELS * PCM_CELL_SIZE)
#define PCM_FIFO_FRAMES   4
#define PCM_FIFO_BYTES    (PCM_FIFO_FRAMES * PCM_FRAME_BYTES)
#define PCM_FRAME_MS      10

extern ICStream g_stream_out0, g_stream_out1, g_stream_in0;

/* AP SYS_RAM bank 4 (0x200C0000): same address on both cores. */
#define SHARE_SRAM __attribute__((section(".share_sram.data"), aligned(IC_MAX_DCACHE_LINESIZE)))

/* ---- audio state, written by the service task, read by the pump ---------- */

struct af_state {
	bool output_open;
	bool input_open;
	bool track_alive;
	bool record_alive;
	volatile bool track_running;
	volatile bool record_running;
	volatile bool track_flush;	/* pump drops queued playback frames */
	bool track_muted;
	bool master_mute;
	float master_volume;
	/* setParameters values */
	int sampling_rate;
	int in_channels;
	int adc_gain_a[2], adc_gain_d[2];	/* [0] left = mic, [1] right = BK4819 RX */
	int dac_gain_a[2], dac_gain_d[2];	/* [0] left = speaker, [1] right = BK4819 TX */
};

extern struct af_state g_af;

int af_service_init(void);	/* export + register the five properties */
int af_service_task(void *arg, int32_t wake);
int audio_pump_task(void *arg, int32_t wake);

/* ---- diagnostics ----------------------------------------------------------
 * DIAG0/DIAG1 through c62_diag0/1. Extra words in the Data RAM mirror only,
 * AP 0x280BF0C0 + 4*idx (cleared by tools/flash_dsp_jlink.sh).
 */
enum {
	DW_RPC_COUNT,		/* +C0 */
	DW_RPC_BINDER,		/* +C4 last target binder */
	DW_RPC_FUNC,		/* +C8 last funcID */
	DW_RPC_RESULT,		/* +CC last status (or handle) returned */
	DW_CAP_FRAMES,		/* +D0 capture frames produced */
	DW_CAP_DROPS,		/* +D4 capture ticks with the FIFO full */
	DW_PLAY_FRAMES,		/* +D8 playback frames consumed */
	DW_PLAY_UNDERRUNS,	/* +DC playback ticks with the FIFO empty while running */
	DW_STATE,		/* +E0 bit0 record running, bit1 track running, bit2 record alive, bit3 track alive */
	DW_RATE,		/* +E4 samplingRate */
	DW_CHANNELS,		/* +E8 channels */
	DW_PARAM_COUNT,		/* +EC setParameters calls */
	DW_ADC_ERR,		/* +F0 ADC setup/start error: stage<<8 | driver code (0 = ok) */
	DW_ADC_GAINS,		/* +F4 register values: A_L | A_R<<8 | D_L<<16 | D_R<<24 */
	DW_ADC_BLOCKS,		/* +F8 frames taken since the last record start */
	DW_ADC_FAULTS,		/* +FC FIFO overruns | recovery errors<<16 | rings<<24 */
	/* Continues above the first 64 bytes (not cleared by the flash script,
	 * af_service_init() zeroes them at boot). */
	DW_DAC_ERR,		/* +100 DAC setup/start error: stage<<8 | driver code (0 = ok) */
	DW_DAC_GAINS,		/* +104 register values: A_L | A_R<<8 | D_L<<16 | D_R<<24 */
	DW_DAC_BLOCKS,		/* +108 frames played since the DAC started */
	DW_DAC_FAULTS,		/* +10C FIFO underflows | recovery errors<<16 | rings<<24 */
	DW_DAC_VOLUME,		/* +110 effective volume, 4.12 per channel, L<<16 | R */
	DW_PUMP_STAGE,		/* +114 where the pump is: 1 waiting, 2 capture, 3 capture commit,
				 *      4 playback, 5 playback commit, 6 timer work */
	DW_PUMP_LOOPS,		/* +118 pump wake-ups */
	DW_ADC_ISR,		/* +11C ADC callbacks (ISR) */
	DW_ADC_EVT,		/* +120 last ADC event_info | last re-arm result << 16 */
	DW_DAC_ISR,		/* +124 DAC callbacks (ISR) */
	DW_DAC_EVT,		/* +128 last DAC event_info | last re-send result << 16 */
	DW_MBX_WITHDRAWN,	/* +12C CP->AP messages withdrawn (AP not reading) | bit31 = AP lost now */
	DW_COUNT
};

/* audio_playback.c (DAC01) */
int playback_start(void);	/* track START: 0 or error code; the DAC then runs for good */
int playback_apply_gains(void);	/* no-op until the DAC is set up */
bool playback_dac_running(void);

void playback_service(void);	/* pump: refill finished DAC blocks */
void playback_discard_tick(void);	/* pump, 10 ms timer, while the DAC does not run */

/* af_service.c: the track's shared control block */
uint32_t af_track_volume_lr(void);
void af_track_set_flow_control(bool underrun);

/* audio_capture.c (ADC01) */
int capture_start(void);	/* record START: 0 or error code */
void capture_stop(void);
int capture_apply_gains(void);	/* no-op until the ADC is set up */
const int16_t *capture_take(void);	/* pump: next finished 10 ms block or NULL */

/* modules/urpc (c62 port): withdrawn-message count, bit 31 = AP currently lost */
uint32_t urpc_mbox_server_withdrawn(void);

/* audio_pump.c: wake the pump (ISR-safe) */
void pump_wake(void);

static inline void
diag_word(unsigned idx, uint32_t val)
{
	uint32_t a = C62_DIAG_MIRROR_BASE + 0xC0u + 4u * idx;

	*(volatile uint32_t *)a = val;
	__asm__ volatile("dhwb %0, 0\n\tdsync" ::"r"(a) : "memory");
}

static inline void
diag_state(void)
{
	diag_word(DW_STATE, (g_af.record_running ? 1u : 0u) | (g_af.track_running ? 2u : 0u) |
			    (g_af.record_alive ? 4u : 0u) | (g_af.track_alive ? 8u : 0u));
}

#endif /* AUDIO_FW_H */
