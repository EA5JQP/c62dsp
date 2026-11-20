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
sudo ./create_containers.sh      # one-time: hifi4-dev (Xtensa toolchain) + csk6 (Zephyr/lisa)
./build_c62.sh                   # DSP app (apps/audio_fw) + ARM firmware
./flash_c62.sh                   # flash both over serial, then picocom
./build_flash_c62.sh [--flash]   # DSP + ARM (podman, ~/Repos/OpenRTX) joined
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
arch/min-rt/         vendor LSP (generic; images built with it do NOT boot on c62)
OpenRTX/             [submodule] ARM firmware that loads/boots the DSP
tools/jlink_diag.sh  read DSP diag words over J-Link (see docs/jlink.md)
docs/                J-Link guide, mailbox/IPC investigation, history from helloworld_c62dsp
```

## License

The work in this repository (the c62 board port, `cmake/`, `apps/`, `modules/hwfp`,
`tools/`, `dist/` and the documentation) is licensed under the
**GNU General Public License v3.0 or later** (`LICENSE`), the same license as
OpenRTX, whose DSP firmware it is.

Third-party code keeps its own license and copyright notices:

| Component | License |
|---|---|
| ListenAI `hifi4-base` SDK (`modules/bsp`, `driver`, `urpc`, `opicpy`, `debug`, `arch/`), imported unmodified in the first commit | as published by ListenAI; files with a header say BSD-3-Clause (ListenAI) or carry a ChipSky Technology copyright |
| `modules/debug` tinyprintf | LGPL-2.1-or-later |
| `modules/xos` (Cadence XOS) | MIT-style, see the file headers |
| `third_party/luna` (ListenAI `libluna.a`) | Apache-2.0, `third_party/luna/LICENSE` |
| `modules/hwfp` tanh/sigmoid approximations (from Opus) | BSD-3-Clause |
| `OpenRTX`, `third_party/Codec2-mod`, `third_party/Codec2-mod-neural` (submodules; LSF and Codec2 sources compiled into some apps) | their own licenses (OpenRTX: GPL-3.0 and others, `OpenRTX/LICENSES/`; Codec2: LGPL-2.1) |

The CSK6011B datasheet referenced in `docs/` is not redistributed here; it is
available from ListenAI's documentation center (<https://docs.listenai.com>).

---

## Original vendor README

hifi4-base
==========

HIFI4 基础工程。

## 环境需求

1. Linux
2. Python 3
3. [CMake](https://cmake.org/)
4. [Ninja](https://ninja-build.org/)
5. XtensaTools

## 快速上手

```sh
export XT_DEVTOOLS=/path/to/xtensa/tools
export XTENSAD_LICENSE_FILE=10086@license

# 下载基础工程
git clone https://cloud.listenai.com/listenai/hifi4-base.git --recursive
cd hifi4-base

# 编译 hello world
python3 ./cmake/sdk.py build -t xtensa -p app
```

## 最佳实践

`app` 目录是一个最小项目，可以作为工程模板使用。工程可以脱离 hifi4-base 在独立的仓库中管理。

```sh
export TOOLCHAIN_VARIANT=xtensa
export XT_DEVTOOLS=/path/to/xtensa/tools
export XTENSAD_LICENSE_FILE=10086@license
export HIFI4_BASE=/path/to/hifi4-base

cd /path/to/your/project
python3 $HIFI4_BASE/cmake/sdk.py build
```

详细用法可查阅 `sdk.py --help`
