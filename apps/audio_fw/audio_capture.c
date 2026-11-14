/*
 * Capture from ADC01, the AON codec (left = mic, right = BK4819 RX), 48 kHz,
 * 16-bit, interleaved stereo.
 *
 * Driver call order (the stock image logs the same functions):
 *   ADC_PDM_Initialize -> PowerControl(FULL) -> Control -> SetVolume ->
 *   SetMute(unmute) -> Receive(START_NOW)
 * Control() needs the ADC powered, hence PowerControl first.
 *
 * Clocking: 48 kHz with OSR 250 runs from the 24 MHz XTAL (ADC01 only
 * supports that main clock), no audio PLL needed.
 *
 * DMA: one transfer over a ring of CAP_NBUF 10 ms frames, re-armed from the
 * completion callback (DMA ISR) once per ring, i.e. every 40 ms. Re-arming
 * goes through slow driver code running from PSRAM (up to ~260 us measured)
 * while the 16-entry codec FIFO lasts ~170 us, so each re-arm risks an
 * overrun: doing it once per ring instead of once per frame cuts those by 4.
 * (The DMA's address auto-reload, which would avoid re-arming, does not work
 * on this DMA controller: the transfer stops after the first block.) The pump
 * finds finished frames from the DMA's current destination address
 * (ADC_PDM_DmaAddr, c62 SDK addition) on its 10 ms tick, with
 * (CAP_NBUF - 1) * 10 ms of slack.
 *
 * HPF: HPF1 (DC, ~3.7 Hz) on, HPF2 off. OpenRTX also clears HPF2 itself
 * after every AudioRecord_start() (disableAdcHpf2(), it checks that R5 shows
 * the ADC enabled), so the ADC is started synchronously in the START call.
 */
#include "audio_fw.h"

#include "Driver_ADC_PDM.h"

#include <string.h>

#define CAP_NBUF        4
#define CAP_SAMPLES     (PCM_FRAME_SAMPLES * PCM_CHANNELS)	/* 16-bit samples per frame */
/* One DMA block: at most 4095 items (DMA BLOCK_TS), here halfwords. */
_Static_assert(CAP_NBUF * CAP_SAMPLES <= 4095, "capture ring exceeds one DMA block");

/* 1920 bytes per frame, in on-chip SRAM (AP SYS_RAM bank 4). PSRAM and HiFi4
 * Data RAM 0 were tried too: no difference in FIFO faults. */
SHARE_SRAM static int16_t s_cap_buf[CAP_NBUF][CAP_SAMPLES];

static bool s_adc_ready;		/* initialized, powered, configured */
static volatile bool s_running;		/* DMA ring running */
static uint32_t s_next;			/* next frame index the pump takes */
static uint32_t s_frames;		/* frames taken since the last start */
static uint32_t s_ovf, s_err, s_rings;

static void *
adc(void)
{
	return ADC_PDM01();
}

/* Current frame the DMA writes into (0..CAP_NBUF-1). */
static uint32_t
dma_frame(void)
{
	uint32_t off = ADC_PDM_DmaAddr(adc()) - (uint32_t)s_cap_buf;

	return (off / sizeof(s_cap_buf[0])) % CAP_NBUF;
}

static void
adc_event(uint32_t event_info, uint32_t usr_param)
{
	static uint32_t isr_count;
	int32_t ret = 0;

	(void)usr_param;

	/* End of the ring: start it over at once. */
	if ((event_info & CSK_ADCPDM_EVENT_RECEIVE_COMPLETE) && s_running) {
		ret = ADC_PDM_Receive(adc(), (uint32_t *)s_cap_buf, CAP_NBUF * CAP_SAMPLES,
				      ADC_PDM_BMP_STEREO, ADC_PDM_RX_FLAG_START_NOW);
		if (ret != CSK_DRIVER_OK) {
			s_running = false;
			s_err++;
		}
		s_rings++;
	}
	/*
	 * On an RX overrun the APC driver disables the channel and drops its DMA
	 * request (apc_irq_handler). Re-enable it; the pending DMA carries on.
	 * Not ADC_PDM_Abort(): its dma_channel_disable(..., wait) can spin forever
	 * on a channel whose peripheral side is off, here with interrupts masked.
	 */
	if ((event_info & (CSK_ADCPDM_EVENT_RX_FIFO_OVERRUN | CSK_ADCPDM_EVENT_OTHER_ERROR)) &&
	    s_running) {
		s_ovf++;
		ret = ADC_PDM_Enable(adc(), ADC_PDM_BMP_STEREO);
		if (ret != CSK_DRIVER_OK)
			s_err++;
	}
	diag_word(DW_ADC_ISR, ++isr_count);
	diag_word(DW_ADC_EVT, (event_info & 0xFFFFu) | ((uint32_t)ret << 16));
}

static int
gain_a(int dB)
{
	if (dB < ADC_PDM_GAIN_A_MIN_DB)
		dB = ADC_PDM_GAIN_A_MIN_DB;
	if (dB > ADC_PDM_GAIN_A_MAX_DB)
		dB = ADC_PDM_GAIN_A_MAX_DB;
	return ADC_PDM_GAIN_A_VAL(dB);
}

static int
gain_d(int dB)
{
	if (dB < ADC_PDM_GAIN_D_MIN_DB)
		dB = ADC_PDM_GAIN_D_MIN_DB;
	if (dB > ADC_PDM_GAIN_D_MAX_DB)
		dB = ADC_PDM_GAIN_D_MAX_DB;
	return ADC_PDM_GAIN_D_VAL(dB);
}

/* ADC_PDM_GAIN_{A,D}_{LEFT,RIGHT} from setParameters, in dB. */
int
capture_apply_gains(void)
{
	if (!s_adc_ready)
		return 0;

	uint32_t a = (uint32_t)gain_a(g_af.adc_gain_a[0]) | ((uint32_t)gain_a(g_af.adc_gain_a[1]) << 16);
	uint32_t d = (uint32_t)gain_d(g_af.adc_gain_d[0]) | ((uint32_t)gain_d(g_af.adc_gain_d[1]) << 16);
	int32_t ret = ADC_PDM_SetVolume(adc(), a, d,
					ADC_PDM_VOL_FLAG_A_LEFT | ADC_PDM_VOL_FLAG_A_RIGHT |
					ADC_PDM_VOL_FLAG_D_LEFT | ADC_PDM_VOL_FLAG_D_RIGHT);

	diag_word(DW_ADC_GAINS, (a & 0xFFu) | ((a >> 16 & 0xFFu) << 8) |
				 ((d & 0xFFu) << 16) | ((d >> 16 & 0xFFu) << 24));
	return ret;
}

static int32_t
adc_setup(void)
{
	int32_t ret;

	ret = ADC_PDM_Initialize(adc(), adc_event, 0, ADC_PDM_BMP_STEREO, ADC_PDM_USE_16BITS);
	if (ret != CSK_DRIVER_OK)
		return 0x100 | (ret & 0xFF);
	ret = ADC_PDM_PowerControl(adc(), CSK_POWER_FULL);
	if (ret != CSK_DRIVER_OK)
		return 0x200 | (ret & 0xFF);
	ret = ADC_PDM_Control(adc(), CSK_ADCPDM_SR_48KHZ | CSK_ADCPDM_OSR_250 |
				     CSK_ADCPDM_HPF_SET | CSK_ADCPDM_RXCFG_MIXED,
			      CSK_ADCPDM_ARG_HPF1_EN);
	if (ret != CSK_DRIVER_OK)
		return 0x300 | (ret & 0xFF);
	s_adc_ready = true;
	ret = capture_apply_gains();
	if (ret != CSK_DRIVER_OK)
		return 0x400 | (ret & 0xFF);
	ret = ADC_PDM_SetMute(adc(), 0, ADC_PDM_BMP_STEREO);
	if (ret != CSK_DRIVER_OK)
		return 0x500 | (ret & 0xFF);
	return 0;
}

/* Record START, in the service task. 0 or a stage|driver error code. */
int
capture_start(void)
{
	if (s_running)
		return 0;
	if (!s_adc_ready) {
		int32_t err = adc_setup();

		diag_word(DW_ADC_ERR, (uint32_t)err);
		if (err)
			return err;
	}

	s_next = 0;
	s_frames = 0;
	s_running = true;

	int32_t ret = ADC_PDM_Receive(adc(), (uint32_t *)s_cap_buf, CAP_NBUF * CAP_SAMPLES,
				      ADC_PDM_BMP_STEREO, ADC_PDM_RX_FLAG_START_NOW);

	if (ret != CSK_DRIVER_OK) {
		s_running = false;
		diag_word(DW_ADC_ERR, 0x600u | (ret & 0xFF));
		return 0x600 | (ret & 0xFF);
	}
	return 0;
}

/* Record STOP / unref. The ADC stays powered and configured. */
void
capture_stop(void)
{
	if (!s_running)
		return;
	s_running = false;
	ADC_PDM_Abort(adc(), ADC_PDM_BMP_STEREO);
}

/*
 * Pump: next finished frame, or NULL. A frame is finished once the DMA has
 * moved on to the next one.
 */
const int16_t *
capture_take(void)
{
	if (!s_running || s_next == dma_frame())
		return NULL;

	const int16_t *b = s_cap_buf[s_next];

	s_next = (s_next + 1) % CAP_NBUF;
	xthal_dcache_region_invalidate((void *)b, sizeof(s_cap_buf[0]));
	diag_word(DW_ADC_BLOCKS, ++s_frames);
	diag_word(DW_ADC_FAULTS, (s_ovf & 0xFFFFu) | ((s_err & 0xFFu) << 16) |
				 ((s_rings & 0xFFu) << 24));
	return b;
}
