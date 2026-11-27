#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Build the CP (DSP) app in the hifi4-dev container, then the ARM firmware
# (OpenRTX, which embeds the DSP image) in the csk6 container.
#
#   tools/build_c62.sh                 # apps/audio_fw
#   APP=hello_world tools/build_c62.sh # another app under apps/
#   DSP_ONLY=1 tools/build_c62.sh      # skip the ARM build
#   CMAKE_ARGS="-DCSK6_CHIP=CSK6001_MPW" tools/build_c62.sh
#
# HIFI4_CONTAINER (default hifi4-dev) and CSK6_CONTAINER (default csk6) name the
# containers made by tools/create_containers.sh.

set -e

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APP="${APP:-audio_fw}"
HIFI4_CONTAINER="${HIFI4_CONTAINER:-hifi4-dev}"
CSK6_CONTAINER="${CSK6_CONTAINER:-csk6}"
# docker, or rootless podman (DOCKER=... to choose)
DOCKER="${DOCKER:-$(command -v docker || command -v podman)}"
[ -n "$DOCKER" ] || { echo "Neither docker nor podman found"; exit 1; }
APP_DIR="$PROJECT_ROOT/apps/$APP"
BUILD_DIR="$PROJECT_ROOT/build/$APP"
ARM_DIR="$PROJECT_ROOT/OpenRTX"

[ -d "$APP_DIR" ] || { echo "No such app: $APP_DIR"; exit 1; }

echo "=== Step 1: Building DSP app '$APP' in $HIFI4_CONTAINER container ==="
"$DOCKER" exec -w "$PROJECT_ROOT" "$HIFI4_CONTAINER" bash -c "
    rm -rf '$BUILD_DIR' &&
    cmake -S '$APP_DIR' -B '$BUILD_DIR' -DSDK_PATH='$PROJECT_ROOT' $CMAKE_ARGS &&
    cmake --build '$BUILD_DIR' -j
"

DSP_BIN=$(ls "$BUILD_DIR"/*.bin | head -n1)
cp "$DSP_BIN" "$PROJECT_ROOT/dsp_firmware.bin"
echo "DSP image: $DSP_BIN -> dsp_firmware.bin"

[ -n "$DSP_ONLY" ] && exit 0

[ -f "$ARM_DIR/run_build_c62.sh" ] || {
    echo "OpenRTX submodule missing: run 'git submodule update --init' first"; exit 1; }
cp "$PROJECT_ROOT/dsp_firmware.bin" "$ARM_DIR/dsp_firmware.bin"

echo "=== Step 2: Building ARM firmware (OpenRTX) in $CSK6_CONTAINER container ==="
"$DOCKER" exec -w "$ARM_DIR" "$CSK6_CONTAINER" lisa zep exec ./run_build_c62.sh

echo ""
echo "=== Builds complete! ==="
