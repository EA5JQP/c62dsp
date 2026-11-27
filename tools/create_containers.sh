#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Usage: tools/create_containers.sh   (with docker: sudo, unless in group docker)
# Creates both containers with bind mounts for building. The repo is mounted at
# the same absolute path inside. HIFI4_CONTAINER / CSK6_CONTAINER rename them.

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HIFI4_IMAGE="${HIFI4_IMAGE:-hifi4-dsp-env:test}"
HIFI4_CONTAINER="${HIFI4_CONTAINER:-hifi4-dev}"
CSK6_CONTAINER="${CSK6_CONTAINER:-csk6}"
# docker, or rootless podman (DOCKER=... to choose)
DOCKER="${DOCKER:-$(command -v docker || command -v podman)}"
[ -n "$DOCKER" ] || { echo "Neither docker nor podman found"; exit 1; }
# Rootless podman: keep the user's uid in the container, don't relabel the repo.
RUN_OPTS=()
case "$DOCKER" in *podman) RUN_OPTS=(--userns=keep-id --security-opt label=disable) ;; esac

set -e

echo "=== Recreating $HIFI4_CONTAINER with bind mount ==="
"$DOCKER" stop "$HIFI4_CONTAINER" 2>/dev/null || true
"$DOCKER" rm   "$HIFI4_CONTAINER" 2>/dev/null || true
"$DOCKER" run -d --name "$HIFI4_CONTAINER" "${RUN_OPTS[@]}" \
  -v "$PROJECT_ROOT:$PROJECT_ROOT" \
  -w "$PROJECT_ROOT" \
  "$HIFI4_IMAGE" \
  tail -f /dev/null

echo "=== Creating $CSK6_CONTAINER with bind mount ==="
"$DOCKER" stop "$CSK6_CONTAINER" 2>/dev/null || true
"$DOCKER" rm   "$CSK6_CONTAINER" 2>/dev/null || true

DEVICE_OPT=""
if [ -e "/dev/ttyUSB0" ]; then
  DEVICE_OPT="--device /dev/ttyUSB0"
else
  echo "Warning: /dev/ttyUSB0 not found, starting csk6 container without serial device mapping."
fi

"$DOCKER" run -d --name "$CSK6_CONTAINER" "${RUN_OPTS[@]}" \
  -v "$PROJECT_ROOT:$PROJECT_ROOT" \
  -w "$PROJECT_ROOT/OpenRTX" \
  $DEVICE_OPT \
  listenai/csk6 \
  tail -f /dev/null

echo "=== Installing build dependencies in csk6 ==="
"$DOCKER" exec -u root "$CSK6_CONTAINER" apt-get update -qq
"$DOCKER" exec -u root "$CSK6_CONTAINER" apt-get install -y -qq meson cmake libcodec2-dev python3-pip
"$DOCKER" exec -u root "$CSK6_CONTAINER" pip install --upgrade meson
"$DOCKER" exec -u root "$CSK6_CONTAINER" apt-get remove -y -qq meson

echo "Done. Both containers are running with bind mounts."
echo "  $HIFI4_CONTAINER -> DSP builds (tools/build_c62.sh)"
echo "  $CSK6_CONTAINER -> ARM builds via lisa (tools/build_c62.sh), cskburn (tools/flash_c62.sh)"
