#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Back up the radio's whole flash (4 MB: firmware, DSP image, factory data,
# calibration, settings, channels) BEFORE flashing anything. Reads it twice
# and only keeps the backup if both reads are identical.
#   ./backup.sh            -> backup_<chipid-or-date>/flash_full_4M.bin
set -e
. "$(dirname "$0")/common.sh"
cd "$DIR"
OUT="backup_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUT"
boot_mode
echo "Reading 4 MB (about 12 min at 115200 baud)..."
cskburn --read "0x0:$FLASH_SIZE:$OUT/flash_full_4M.bin"
boot_mode
echo "Reading it again to verify..."
cskburn --read "0x0:$FLASH_SIZE:$OUT/flash_full_4M.check.bin"
[ -n "$DRY_RUN" ] && exit 0
if cmp -s "$OUT/flash_full_4M.bin" "$OUT/flash_full_4M.check.bin"; then
    rm "$OUT/flash_full_4M.check.bin"
    (cd "$OUT" && sha256sum flash_full_4M.bin > SHA256SUMS)
    [ "$(stat -c %s "$OUT/flash_full_4M.bin")" -eq $((FLASH_SIZE)) ] || { echo "Backup has the wrong size!"; exit 1; }
    echo "Backup OK: $DIR/$OUT/flash_full_4M.bin (keep a copy somewhere safe)"
else
    echo "The two reads differ: backup NOT usable. Check the cable/baud and run again."
    exit 1
fi
