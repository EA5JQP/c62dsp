# hifi4-base (CSK6 / c62 port)

Base project for writing software for the HiFi4 DSP ("CP") of the ListenAI CSK6
on the c62 board. It is ListenAI's `hifi4-base` SDK (XOS, BSP, drivers, URPC,
logging) plus a board port that produces an image the c62 ARM firmware
(OpenRTX, submodule) can load and boot.

Its main application is **`apps/audio_fw`**, an open replacement for ListenAI's
closed DSP audio firmware that OpenRTX's c62 audio driver runs on unmodified
(see `apps/audio_fw/README.md`; project status in `STATUS.md`).

## Quick start

```bash
git submodule update --init      # OpenRTX (ARM firmware, branch c62_dsp)
tools/create_containers.sh       # one-time: hifi4-dev (Xtensa toolchain) + csk6 (Zephyr/lisa)
tools/build_c62.sh               # DSP app (apps/audio_fw) + ARM firmware
tools/flash_c62.sh               # flash both over serial, then picocom
ARM_SRC=... tools/build_flash_c62.sh [--flash]   # DSP + ARM (podman, OpenRTX checkout) joined
                                 # into one image; --flash burns it in one run
```

After flashing, **power-cycle the device in NORMAL mode**. With `audio_fw`, the
OpenRTX console (UART2) shows `DSP ready` and `All services initialized`; the
DSP's own state is read over SWD (`tools/jlink_diag.sh`, `apps/audio_fw/diag.h`).
For a stock radio, use `dist/c62-openrtx-dsp/` (backup, flash, restore).

Build options: `APP=<dir under apps/>` (e.g. `hello_world`, `lsf_test`,
`npu_test`), `DSP_ONLY=1`, `CMAKE_ARGS="-DAUDIO_FW_TEST_TONE=ON -DCSK6_CHIP=CSK6001_MPW"`.

## Layout

```
apps/<app>/          one CP application per directory (CMake project)
boards/c62/          boot header + linker script + entry.S + diag helpers
cmake/sdk.cmake      stand-in for ListenAI's (unavailable) cmake/sdk.py tooling
modules/             vendor SDK libraries: xos, bsp, driver, debug(dbg), urpc, opicpy
OpenRTX/             [submodule] ARM firmware that loads/boots the DSP
tools/               build, flash and container scripts; J-Link helpers (see docs/jlink.md)
docker/              container images: Cadence Xtensa toolchain (archives not included),
                     OpenRTX/Zephyr build image (openrtx-c62/)
docs/                J-Link guide, mailbox/IPC investigation, history from helloworld_c62dsp
```

## License

The work in this repository (the c62 board port, `cmake/`, `apps/`, `tools/`,
`dist/` and the documentation) is licensed under the
**GNU General Public License v3.0 or later** (`LICENSE`), the same license as
OpenRTX, whose DSP firmware it is.

Third-party code keeps its own license and copyright notices:

| Component | License |
|---|---|
| ListenAI `hifi4-base` SDK (`modules/bsp`, `driver`, `urpc`, `opicpy`, `debug`, `apps/hello_world`, `sdk_vars.cmake`), imported unmodified in the first commit | Apache-2.0, as ListenAI confirmed (2026-11), `LICENSES/Apache-2.0.txt`; per-file headers are kept as they are (some say BSD-3-Clause, some carry a ChipSky Technology copyright). Files changed here say so at the top |
| `modules/debug` tinyprintf | LGPL-2.1-or-later |
| `modules/xos` (Cadence XOS) | MIT-style, see the file headers |
| `third_party/luna` (ListenAI `libluna.a`) | Apache-2.0, `third_party/luna/LICENSE` |
| `OpenRTX` (submodule; LSF sources compiled into some apps) | its own licenses (GPL-3.0 and others, `OpenRTX/LICENSES/`) |

The CSK6011B datasheet referenced in `docs/` is not redistributed here; it is
available from ListenAI's documentation center (<https://docs.listenai.com>).

ListenAI's original SDK README: `docs/vendor-README.md`.
