# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Shared by backup.sh / flash.sh / restore.sh. cskburn runs from the
# localhost/openrtx-c62 container (rootless podman), talking to the radio's
# serial port in BOOT mode.
PORT="${PORT:-/dev/ttyUSB0}"
BAUD="${BAUD:-115200}"     # proven; faster rates may work with your adapter
CHIP="${CHIP:-venus}"      # CSK6 family name for cskburn
FLASH_SIZE=0x400000        # C62: 4 MB QSPI flash
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"   # also when sourced by hand

cskburn() {
    if [ -n "$DRY_RUN" ]; then echo "[dry run] cskburn -s $PORT -C $CHIP -b $BAUD $*"; return 0; fi
    podman run --rm --userns=keep-id --group-add keep-groups --security-opt label=disable \
        --device "$PORT" -v "$DIR:$DIR" -w "$DIR" localhost/openrtx-c62 \
        /opt/cskburn/bin/cskburn -s "$PORT" -C "$CHIP" -b "$BAUD" "$@"
}

boot_mode() {
    echo
    echo ">>> Put the radio in BOOT mode: power off, hold the lower side key, power on,"
    echo ">>> release the key (the screen stays dark). Then press Enter."
    [ -n "$DRY_RUN" ] || read -r _
}
