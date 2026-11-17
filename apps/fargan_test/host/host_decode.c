/*
 * host_decode.c - the host reference for fargan_test: the same FARGAN code,
 * weights and int8 arithmetic as on the CSK6, with the NPU replaced by plain C.
 *
 *   host_decode in.c2 out.raw     (16 kHz, 16-bit little endian mono)
 */
#include <stdio.h>
#include <stdlib.h>
#include "c2fargan.h"

int main(int argc, char **argv)
{
	FILE *in, *out;
	uint8_t bits[C2F_BYTES_PER_FRAME];
	int16_t pcm[C2F_SAMPLES_PER_FRAME];
	c2f_decoder *dec;

	if (argc != 3) {
		fprintf(stderr, "usage: %s in.c2 out.raw\n", argv[0]);
		return 1;
	}
	in = fopen(argv[1], "rb");
	out = fopen(argv[2], "wb");
	if (!in || !out) {
		perror("fopen");
		return 1;
	}
	dec = c2f_create();
	while (fread(bits, 1, sizeof(bits), in) == sizeof(bits)) {
		c2f_decode(dec, pcm, bits);
		fwrite(pcm, sizeof(pcm[0]), C2F_SAMPLES_PER_FRAME, out);
	}
	c2f_destroy(dec);
	fclose(in);
	fclose(out);
	return 0;
}
