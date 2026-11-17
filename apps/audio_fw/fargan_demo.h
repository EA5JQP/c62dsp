/* fargan_demo.h - AUDIO_FW_FARGAN_DEMO, see fargan_demo.c */
#ifndef FARGAN_DEMO_H
#define FARGAN_DEMO_H

#include <stdint.h>

void fargan_demo_start(void);	/* creates the decoder thread */
/* Replace the speaker (left) channel of a playback frame; pump thread. */
void fargan_demo_take(int16_t *frame, int32_t vol_q12);

#endif
