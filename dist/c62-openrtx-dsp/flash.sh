#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Flash OpenRTX (0x000000) + the DSP firmware (0x100000). Only the first 2 MB
# are touched: factory data, calibration, settings and channels stay as they are.
#   ./flash.sh                              the audio_fw image
#   DSP=dsp_firmware_tone.bin ./flash.sh    fallback without codec access
#   OPENRTX=openrtx_c62.bin ./flash.sh      older af710205 ARM build instead of upstream
# Refuses to run without a verified backup (./backup.sh) unless NO_BACKUP=1.
set -e
. "$(dirname "$0")/common.sh"
cd "$DIR"
DSP="${DSP:-dsp_firmware.bin}"
OPENRTX="${OPENRTX:-openrtx_c62_upstream.bin}"
sha256sum -c SHA256SUMS
if [ -z "$NO_BACKUP" ] && ! ls backup_*/SHA256SUMS >/dev/null 2>&1; then
    echo "No verified backup found (backup_*/). Run ./backup.sh first (or NO_BACKUP=1)."
    exit 1
fi
boot_mode
cskburn --verify-all 0x000000 "$OPENRTX" 0x100000 "$DSP"
echo
echo "Done. Power-cycle the radio in NORMAL mode."
echo "Optional console (UART2): picocom -b 115200 $PORT   (Ctrl+A Ctrl+Q to quit)"
