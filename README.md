# hifi4-base (CSK6 / c62 port)

Base project for writing software for the HiFi4 DSP ("CP") of the ListenAI CSK6
on the c62 board. It is ListenAI's `hifi4-base` SDK (XOS, BSP, drivers, URPC,
logging) plus a board port that produces an image the c62 ARM firmware
(OpenRTX, submodule) can load and boot.

## Quick start

```bash
git submodule update --init      # OpenRTX (ARM firmware, branch c62_dsp)
sudo ./create_containers.sh      # one-time: hifi4-dev (Xtensa toolchain) + csk6 (Zephyr/lisa)
./build_c62.sh                   # DSP app (apps/hello_world) + ARM firmware
./flash_c62.sh                   # flash both over serial, then picocom
./build_flash_c62.sh [--flash]   # DSP + ARM (podman, ~/Repos/OpenRTX) joined
                                 # into one image; --flash burns it in one run
```

After flashing, **power-cycle the device in NORMAL mode**. Expected UART output
(printed by the ARM side from shared PSRAM):

```
[DSP] prime=0xcafe0001  mac=0xbeef0004
[DSP] prime=0xcafe0002  mac=0xbeef0008
```

DIAG0 (`0xCAFE_nnnn`) advances by 1 per second and DIAG1 (`0xBEEF_nnnn`) by 4 per
second (the ARM firmware still labels them `prime`/`mac` from the earlier demo).

Build options: `APP=<dir under apps/>`, `DSP_ONLY=1`,
`CMAKE_ARGS="-DDSP_UART_LOG=ON -DCSK6_CHIP=CSK6001_MPW"`.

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
