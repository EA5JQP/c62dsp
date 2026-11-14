/*
 * CSK6 (c62) HiFi4 CP bootstrap.
 *
 * Ported from helloworld_c62dsp/c62_dsp_hello/src/entry.S (proven on hardware).
 * Replaces the standard Xtensa reset vector / crt1 path: the AP-side loader
 * enters at _bootstrap_entry (header + 0x48), which reports boot status in
 * shared PSRAM and jumps to _dsp_start.
 *
 * Changes vs. the original:
 *   - vector copy size comes from the linker (_vecbase_start/_vecbase_size)
 *     instead of a hard-coded 0x280, which truncated the DoubleException vector
 *   - _dsp_start lives in .dsp_start.text so the linker script can place it
 *     first in .text (keeps `j _dsp_start` in range)
 */

#include <xtensa/coreasm.h>

/* Shared-PSRAM status words read by the ARM side (see include/c62_diag.h) */
#define C62_STATUS_HI   0x607   /* 0x607 << 20 = 0x60700000 */

.section .entry_code, "ax"
.align 4
.global _bootstrap_entry
_bootstrap_entry:
    /* status = 0x42: bootstrap reached */
    movi    a3, C62_STATUS_HI
    slli    a3, a3, 20
    movi.n  a4, 0x42
    s32i.n  a4, a3, 0
    dhwb    a3, 0
    dsync

    /* optional pre-init hook from header word 1 */
    movi    a3, 0x600
    slli    a3, a3, 20
    l32i.n  a2, a3, 4
    beqz.n  a2, 1f
    callx0  a2
1:
    movi.n  a0, 0
    wsr.intenable a0

    /* VECBASE from header word 2 (PSRAM copy of the vectors) */
    l32i.n  a2, a3, 8
    wsr.vecbase a2
    rsync

    /* status = 1, magic = 0x600d0001, word2 = 2, word3 = 0xD0000001 */
    movi    a3, C62_STATUS_HI
    slli    a3, a3, 20
    movi.n  a4, 1
    s32i.n  a4, a3, 0
    dhwb    a3, 0
    dsync

    movi    a4, 0x63
    slli    a4, a4, 16
    addi    a4, a4, -1
    sub     a4, a3, a4
    s32i.n  a4, a3, 4
    dhwb    a3, 4
    dsync

    movi.n  a4, 2
    s32i.n  a4, a3, 8
    dhwb    a3, 8
    dsync

    addi    a2, a3, 12
    movi.n  a4, 13
    slli    a4, a4, 28
    addi    a4, a4, 1
    s32i.n  a4, a2, 0
    dhwb    a2, 0
    dsync

    j       _dsp_start

.section .dsp_start.text, "ax"
.global _dsp_start
.type _dsp_start, @function
.align 4
_dsp_start:
    /* --- Cache invalidation (matching production firmware sequence) --- */

    /* I-cache pass 1: iiu (32KB, 64B/iter) */
    movi    a3, 0
1:  iiu     a3, 0
    iiu     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x8000
    blt     a3, a4, 1b
    isync

    /* I-cache pass 2: iii (16KB, 64B/iter) */
    movi    a3, 0
2:  iii     a3, 0
    iii     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x4000
    blt     a3, a4, 2b
    isync

    /* D-cache pass 1: diu (16KB, 64B/iter) */
    movi    a3, 0
3:  diu     a3, 0
    diu     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x4000
    blt     a3, a4, 3b

    /* D-cache pass 2: dii (4KB, 64B/iter) */
    movi    a3, 0
4:  dii     a3, 0
    dii     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x1000
    blt     a3, a4, 4b

    /* --- Copy vector table from PSRAM to IRAM ---
     * Vectors reach their handlers via literals placed in the 4-byte slot
     * before each vector (l32r is PC-relative), so a verbatim copy is safe.
     */
    .extern _vecbase_start
    .extern _vecbase_size
    movi    a2, _vecbase_start
    movi    a3, 0x5FF00000
    movi    a4, _vecbase_size

5:  l32i    a5, a2, 0
    s32i    a5, a3, 0
    addi    a2, a2, 4
    addi    a3, a3, 4
    addi    a4, a4, -4
    bnez    a4, 5b

    /* Flush D-cache writes + invalidate I-cache for the copied vectors */
    movi    a2, 0x5FF00000
    movi    a3, _vecbase_size
6:  dhwb    a2, 0
    iii     a2, 0
    addi    a2, a2, 32
    addi    a3, a3, -32
    bgez    a3, 6b
    dsync

    /* VECBASE = 0x5FF00000 (IRAM, matching production firmware) */
    movi    a2, 0x5FF00000
    wsr.vecbase a2
    rsync

    .extern __stack
    .extern _bss_start
    .extern _bss_end
    .extern main

    movi    a1, __stack

    /* Zero .bss */
    movi    a4, _bss_start
    movi    a5, _bss_end
    movi    a3, 0
    bgeu    a4, a5, 8f
7:  s32i.n  a3, a4, 0
    addi    a4, a4, 4
    bltu    a4, a5, 7b
8:

    /* Window registers (matching production firmware) */
    movi    a0, 0
    movi    a2, 1
    wsr.windowstart a2
    wsr.windowbase a0
    rsync

    /* ATOMCTL = 0x15 (matching production firmware) */
    movi    a3, 0x15
    wsr.atomctl a3

    rsil    a2, 1

    /* MEMCTL |= 1 (matching production firmware) */
    rsr.memctl a3
    movi    a4, 1
    or      a3, a3, a4
    wsr.memctl a3

    /* PS.WOE=1, PS.UM=1, PS.EXCM=0, PS.INTLEVEL=0 */
    movi    a2, 0x00040020
    wsr.ps  a2
    rsync

    call8   main

    /* main returned: write 0xDEAD0000 to 0x60700018 and spin */
    movi    a2, C62_STATUS_HI
    slli    a2, a2, 20
    addi    a2, a2, 0x18
    movi    a3, 0xDEAD0000
    s32i    a3, a2, 0
    dhwb    a2, 0
    dsync

.Lspin:
    j       .Lspin
