#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
#
# Build a neural network for the c62's NPU in the c62-nn container (Linger,
# Thinker; tools/nn/Containerfile, built on first use) and get it ready for
# apps/thinker_demo:
#
#   tools/nn/nn.sh [SCRIPT.py]      default: tools/nn/example.py
#
# SCRIPT.py runs in the container with the output directory as argument and
# writes model.bin, input_N.bin and output_N.bin (Thinker's x86 executor's
# reference outputs) there: tools/nn/out/. Thinker's executor sources, the
# same version as the packer, go to tools/nn/thinker/ for the DSP build.
# Then build and run apps/thinker_demo (tools/nn/README.md).
#
# Env: IMAGE (default c62-nn), DOCKER (docker or podman).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
IMAGE=${IMAGE:-c62-nn}
DOCKER=${DOCKER:-$(command -v podman || command -v docker)}
SCRIPT=$(cd "$(dirname "${1:-$HERE/example.py}")" && pwd)/$(basename "${1:-$HERE/example.py}")
OUT=$HERE/out

"$DOCKER" image exists "$IMAGE" 2>/dev/null || "$DOCKER" image inspect "$IMAGE" >/dev/null 2>&1 ||
    "$DOCKER" build -t "$IMAGE" "$HERE"

USERNS=""
[ "$(basename "$DOCKER")" = podman ] && USERNS="--userns=keep-id"

rm -rf "$OUT"; mkdir -p "$OUT"
"$DOCKER" run --rm $USERNS --security-opt label=disable \
    -v "$(dirname "$SCRIPT"):/script:ro" -v "$OUT:/out" "$IMAGE" \
    python "/script/$(basename "$SCRIPT")" /out

# The executor sources and the chip libraries, as the image has them
rm -rf "$HERE/thinker"; mkdir -p "$HERE/thinker"
"$DOCKER" run --rm $USERNS --security-opt label=disable -v "$HERE/thinker:/dst" "$IMAGE" \
    sh -c 'cp -r /opt/thinker/executor /dst/ && cp /opt/thinker/LICENSE /dst/'
echo "model and test data in $OUT; Thinker executor in $HERE/thinker"
