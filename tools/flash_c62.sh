#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP

# Configuration
PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ARM_DIR="$PROJECT_ROOT/OpenRTX"
PORT="${PORT:-/dev/ttyUSB0}"
BAUD="${BAUD:-115200}"
DSP_FLASH_ADDR="0x100000"
CSK6_CONTAINER="${CSK6_CONTAINER:-csk6}"
# docker, or rootless podman (DOCKER=... to choose)
DOCKER="${DOCKER:-$(command -v docker || command -v podman)}"
[ -n "$DOCKER" ] || { echo "Neither docker nor podman found"; exit 1; }

echo "=== Step 1: Flashing ARM Firmware ==="
ARM_HEX="$ARM_DIR/build/zephyr/zephyr.hex"
ARM_BIN="$ARM_DIR/build/zephyr/zephyr.bin"

read -p "Connect device in BOOT mode and press Enter to flash ARM firmware (OpenRTX)..."

if "$DOCKER" exec "$CSK6_CONTAINER" test -f "$ARM_HEX" 2>/dev/null; then
    "$DOCKER" exec "$CSK6_CONTAINER" lisa zep exec cskburn -s "$PORT" -C 6 -b "$BAUD" 0x000000 "$ARM_HEX"
else
    if [ ! -f "$ARM_BIN" ]; then
        echo "No ARM firmware found at $ARM_HEX or $ARM_BIN!"
        exit 1
    fi
    "$DOCKER" exec "$CSK6_CONTAINER" lisa zep exec cskburn -s "$PORT" -C 6 -b "$BAUD" 0x000000 "$ARM_BIN"
fi

echo ""
read -p "ARM flashed. Reset device to BOOT mode and press Enter to flash DSP firmware..."

echo "=== Step 2: Flashing DSP Firmware ==="
if [ ! -f "$PROJECT_ROOT/dsp_firmware.bin" ]; then
    echo "No DSP firmware found at $PROJECT_ROOT/dsp_firmware.bin!"
    exit 1
fi
"$DOCKER" exec "$CSK6_CONTAINER" lisa zep exec cskburn -s "$PORT" -C 6 -b "$BAUD" "$DSP_FLASH_ADDR" "$PROJECT_ROOT/dsp_firmware.bin"

echo ""
echo "=== All done! ==="
echo ">>> IMPORTANT: Power-cycle device in NORMAL mode (not BOOT mode) before monitoring <<<"
echo ">>> Then press Enter to start picocom (Ctrl+A Ctrl+Q to exit) <<<"
read -p ""
chmod 666 "$PORT" 2>/dev/null || true
picocom -b "$BAUD" "$PORT"
