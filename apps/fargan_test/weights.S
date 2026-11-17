/* The int8 weights (tools/export_model.py):
 *   fargan_npu_weights   subframe network, NPU-visible Data RAM 1 on the CSK6
 *                        (c62_dsp.ld: .npu.data, copied from PSRAM by entry.S)
 *   fargan_cond_weights  conditioning network, PSRAM (cached), read by the HiFi4.
 *                        Not Data RAM 0: 67 KB there came back corrupted (the
 *                        RAM is smaller than the configured 128 KB and wraps;
 *                        2026-11-17)
 * and, unless FARGAN_TESTVEC_BIN is undefined, the test bitstreams.
 * The *_BIN macros are the files' paths as string literals. */

    .section .npu.data, "aw"
    .balign 64
    .global fargan_npu_weights
fargan_npu_weights:
    .incbin FARGAN_NPU_WEIGHTS_BIN
    .balign 4

    .section .rodata.fargan_cond, "a"
    .balign 64
    .global fargan_cond_weights
    .global fargan_cond_weights_end
fargan_cond_weights:
    .incbin FARGAN_COND_WEIGHTS_BIN
fargan_cond_weights_end:
    .balign 4

#ifdef FARGAN_TESTVEC_BIN
    .section .rodata.testvec, "a"
    .balign 4
    .global fargan_testvec
fargan_testvec:
    .incbin FARGAN_TESTVEC_BIN
    .balign 4
#endif
