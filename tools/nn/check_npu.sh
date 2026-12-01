#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
#
# Read apps/thinker_demo's results from the radio over SWD (J-Link) and
# compare its outputs with those of Thinker's x86 executor (tools/nn/out).
# Reads only; the radio keeps running. Exit status 1 if any output differs.
#
#   tools/nn/check_npu.sh
#
# Env: JLINK_DIR (default ~/tools/jlink-venus), JLINK_SPEED (default 1000).
# exec DisableAutoUpdateFW keeps the J-Link DLL away from the probe firmware.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
JLINK_DIR=${JLINK_DIR:-$HOME/tools/jlink-venus}
CMD=$(mktemp); OUT=$(mktemp); trap 'rm -f "$CMD" "$OUT"' EXIT
printf 'exec DisableAutoUpdateFW\nconnect\nmem32 0x280BF200, 100\nqc\n' > "$CMD"
(cd "$JLINK_DIR" && ./JLinkExe -device Cortex-M33 -if SWD -speed "${JLINK_SPEED:-1000}" \
    -autoconnect 1 -nogui 1 -CommandFile "$CMD" </dev/null 2>&1) | grep '^280BF' > "$OUT" || true
python3 - "$OUT" "$HERE/out" <<'PY'
import os, struct, sys
w = []
for line in open(sys.argv[1]):
    w += [int(x, 16) for x in line.split('=')[1].split()]
if not w:
    sys.exit("no data (probe connected? SWD enabled?)")
if w[0] != 0x7E570000:
    sys.exit("not done: %08x (0x7E57EEnn: failed at step nn, Thinker status %d)"
             % (w[0], w[1] - (1 << 32) if w[1] >> 31 else w[1]))
count, size = w[2], w[3]
print("%d inputs, output %d bytes; NPU memory %d B, PSRAM %d B; tForward %d..%d cycles"
      % (count, size, w[4], w[5], w[6], w[7]))
data = b"".join(struct.pack("<I", x) for x in w[16:])
labels = {}
lab = os.path.join(sys.argv[2], "labels.txt")
if os.path.exists(lab):
    for line in open(lab):
        f = line.split()
        labels[int(f[0])] = " ".join(f[1:4])
bad = 0
for n in range(count):
    got = data[n * size:(n + 1) * size]
    ref = open(os.path.join(sys.argv[2], "output_%d.bin" % n), "rb").read()
    same = got == ref
    bad += not same
    print("%d %-28s %s  %s" % (n, labels.get(n, ""), "same" if same else "DIFFERS",
                               " ".join("%d" % (b - 256 if b > 127 else b) for b in got)))
print("all outputs identical to Thinker's x86 executor" if not bad else "%d outputs differ" % bad)
sys.exit(1 if bad else 0)
PY
