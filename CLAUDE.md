# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A base for writing firmware for the HiFi4 DSP ("CP", Xtensa core `venus_hifi4`, RTOS XOS) of the ListenAI CSK6 on the c62 board. It is ListenAI's `hifi4-base` SDK (first commit = untouched vendor import) plus a c62 board port taken from the earlier `../helloworld_c62dsp` project. The ARM side ("AP", Cortex-M33, Zephyr/OpenRTX) lives in the `OpenRTX` submodule (branch `c62_dsp`). It embeds the DSP image, loads it into PSRAM and boots the CP.

## Build / flash

No tests or linters. The toolchains live in Docker containers that bind-mount the repo at the same absolute path. The host has no Xtensa toolchain.

```bash
git submodule update --init
sudo ./create_containers.sh                 # hifi4-dev (image $HIFI4_IMAGE) + csk6 (listenai/csk6)
./build_c62.sh                              # apps/hello_world -> build/hello_world/venus_cp.{elf,bin,map} -> dsp_firmware.bin, then ARM build
APP=foo DSP_ONLY=1 ./build_c62.sh           # build only apps/foo
CMAKE_ARGS="-DDSP_UART_LOG=ON" ./build_c62.sh
./flash_c62.sh                              # interactive: ARM @0x0, DSP @0x100000 (cskburn), then picocom; PORT/BAUD override
```

- The ARM image must be rebuilt after every DSP change, because it embeds `OpenRTX/dsp_firmware.bin`.
- Flashing needs BOOT mode. Afterwards **power-cycle in NORMAL mode**, otherwise nothing runs.
- CMake options: `CSK6_CHIP` = `CSK6001` (default, production silicon) or `CSK6001_MPW` (engineering sample; compiles out the AP2CP sub-IRQ support). `DSP_UART_LOG` (CP prints on UART2 TX @ PB8; check the pin is free first).

## Build system

`cmake/sdk.cmake` stands in for ListenAI's unavailable `cmake` submodule (`sdk.py`). Apps keep the vendor API: `include(${SDK_PATH}/cmake/sdk.cmake)` before `project()`, then `add_binary_target(name)` (applies `sdk_vars.cmake` flags, builds `modules/` as static libs `xos dbg bsp driver opicpy urpc`, creates `name.elf` + `name.bin`), then `set_link_script(name dir)`. If `dir` has a `board.cmake` it is included (that's `boards/c62`); otherwise `dir` is used as an LSP via `-mlsp`. Toolchain root: `$XT_DEVTOOLS` (default `/opt/hifi4`) + `RI-2021.7-linux`. To add an app, copy `apps/hello_world` and point `set_link_script` at `${SDK_PATH}/boards/c62`. `apps/wamr` still uses `arch/min-rt` and needs `WAMR_ROOT_DIR`.

## Boot path (boards/c62) — differs from the vendor LSP on purpose

The vendor `arch/min-rt` image (reset vector at `0x60000000`, VECBASE `0x60000400`) does **not** match what the c62 ARM loader expects. `boards/c62` reproduces the layout that was proven on hardware:

- `c62_dsp.ld`: a 0x48-byte header at `0x60000000` (values copied from the production DSP image; word 2 = VECBASE, entry `_dsp_start`), then `.entry_code`. Vectors are linked at `0x60008700` using the vendor per-vector offsets, with a 4-byte literal slot before each vector (XOS vectors are built with `-mlongcalls`). Everything else (code, data, bss, heap 64K, stack 32K) is in PSRAM. SDK "fast" sections (`.iram0.text`, `.dram0.*`) are folded into PSRAM too. `.data` is not copied, because the image is loaded in place.
- `entry.S`: `_bootstrap_entry` writes boot status/magic, sets VECBASE from the header and jumps to `_dsp_start`. `_dsp_start` invalidates caches, copies the vectors to IRAM `0x5FF00000`, switches VECBASE, zeroes BSS, sets WindowStart/Base, ATOMCTL, MEMCTL and PS (WOE=1), then `call8 main`. The standard crt1 `_start` is linked (via `-mlsp=min-rt` specs) but never runs, so there are no C++ constructors and no libc init.
- `main()` must follow the vendor sequence: `xos_set_clock_freq(CRM_GetCpFreq())`, create threads, `xos_start_system_timer(0, freq/100)`, `xos_start(0)`. Without the system timer, `xos_thread_sleep*` and XOS timers never fire (that was the root of several problems in `docs/mailbox-ipc-issues.md`).
- Windowed ABI everywhere. Never `call0` into C.

## Debugging

By default the CP has no console. `boards/c62/include/c62_diag.h` writes shared-PSRAM words that the ARM firmware prints once per second: `0x60700000` boot status, `0x60700004` magic, `0x6070000C` DIAG0, `0x60700010` DIAG1, `0x60700018` = `0xDEAD0000` if `main` returns. Always use the helpers (they do `dhwb` + `dsync`). `0x60700014` is not visible to the ARM. hello_world markers: DIAG0 `0xCC00000N` = boot stages, `0xCAFE_nnnn` = 1 Hz counter, `0xDEAD_xxxx` = XOS fatal error code. DIAG1 `0xBEEF_nnnn` = 4 Hz counter. Optional UART logging uses `CLOG*` from `modules/debug` after `logInit()`. Calling `CLOG*` without `logInit()` would crash (no output function set).

## Known issues and pitfalls

- `docs/mailbox-ipc-issues.md`: AP↔CP mailbox hardware works, but interrupts never fired and URPC/LSF `lsf_connect()` blocked on both sides. That was observed with the old build (no system timer, `CSK6001_MPW`), so re-test it on this base before assuming it still applies. LSF (`lsf_*`) is not part of this SDK. Only URPC is (`modules/urpc`); LSF sources live in OpenRTX.
- `docs/helloworld-status.md`: history of the previous project (VECBASE bootstrap order, UART pinctrl on the ARM side, `-O2`/`-Os` dead-code elimination of benchmark loops: use `volatile` results and runtime seeds such as `xos_get_ccount()`).
- XOS has no time slicing between equal priorities. Threads at the same priority must block or yield.
- `modules/xos` is compiled with `-Werror` and strict warnings.
