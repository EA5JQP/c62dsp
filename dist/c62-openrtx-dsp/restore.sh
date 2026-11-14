#!/bin/bash
# Put the stock firmware back: write a full backup made by backup.sh.
#   ./restore.sh backup_YYYYMMDD_HHMMSS
set -e
. "$(dirname "$0")/common.sh"
cd "$DIR"
B="${1:?usage: ./restore.sh backup_<date>}"
(cd "$B" && sha256sum -c SHA256SUMS)
boot_mode
cskburn --verify-all 0x0 "$B/flash_full_4M.bin"
echo "Stock firmware restored. Power-cycle the radio in NORMAL mode."
