/* fargan_audio.h - AUDIO_FW_FARGAN / AUDIO_FW_FARGAN_DEMO, see fargan_audio.c */
#ifndef FARGAN_AUDIO_H
#define FARGAN_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void fargan_audio_start(void);	/* creates the decoder thread */
/* Speaker (left) channel of a playback frame from the ring; pump thread. */
void fargan_audio_take(int16_t *frame, int32_t vol_q12);
/* Live: one "key=value" of setParameters; true if it was a c2f key. */
bool fargan_audio_param(const char *s, size_t len);

#endif
