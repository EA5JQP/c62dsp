#!/bin/bash
# Build the CP (DSP) app in the hifi4-dev container, then the ARM firmware
# (OpenRTX, which embeds the DSP image) in the csk6 container.
#
#   ./build_c62.sh                 # apps/hello_world
#   APP=wamr ./build_c62.sh        # another app under apps/
#   DSP_ONLY=1 ./build_c62.sh      # skip the ARM build
#   CMAKE_ARGS="-DDSP_UART_LOG=ON -DCSK6_CHIP=CSK6001_MPW" ./build_c62.sh

set -e

PROJECT_ROOT="$(cd "$(dirname "$0")" && pwd)"
APP="${APP:-hello_world}"
APP_DIR="$PROJECT_ROOT/apps/$APP"
BUILD_DIR="$PROJECT_ROOT/build/$APP"
ARM_DIR="$PROJECT_ROOT/OpenRTX"

[ -d "$APP_DIR" ] || { echo "No such app: $APP_DIR"; exit 1; }

echo "=== Step 1: Building DSP app '$APP' in hifi4-dev container ==="
docker exec -w "$PROJECT_ROOT" hifi4-dev bash -c "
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

echo "=== Step 2: Building ARM firmware (OpenRTX) in csk6 container ==="
docker exec -w "$ARM_DIR" csk6 lisa zep exec ./run_build_c62.sh

echo ""
echo "=== Builds complete! ==="
