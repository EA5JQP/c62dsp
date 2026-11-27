#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Usage: sudo tools/create_containers.sh
# Creates both containers with bind mounts for building.

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HIFI4_IMAGE="${HIFI4_IMAGE:-hifi4-dsp-env:test}"

set -e

echo "=== Recreating hifi4-dev with bind mount ==="
docker stop hifi4-dev 2>/dev/null || true
docker rm   hifi4-dev 2>/dev/null || true
docker run -d --name hifi4-dev \
  -v "$PROJECT_ROOT:$PROJECT_ROOT" \
  -w "$PROJECT_ROOT" \
  "$HIFI4_IMAGE" \
  tail -f /dev/null

echo "=== Creating csk6 with bind mount ==="
docker stop csk6 2>/dev/null || true
docker rm   csk6 2>/dev/null || true

DEVICE_OPT=""
if [ -e "/dev/ttyUSB0" ]; then
  DEVICE_OPT="--device /dev/ttyUSB0"
else
  echo "Warning: /dev/ttyUSB0 not found, starting csk6 container without serial device mapping."
fi

docker run -d --name csk6 \
  -v "$PROJECT_ROOT:$PROJECT_ROOT" \
  -w "$PROJECT_ROOT/OpenRTX" \
  $DEVICE_OPT \
  listenai/csk6 \
  tail -f /dev/null

echo "=== Installing build dependencies in csk6 ==="
docker exec -u root csk6 apt-get update -qq
docker exec -u root csk6 apt-get install -y -qq meson cmake libcodec2-dev python3-pip
docker exec -u root csk6 pip install --upgrade meson
docker exec -u root csk6 apt-get remove -y -qq meson

echo "Done. Both containers are running with bind mounts."
echo "  hifi4-dev -> DSP builds via: docker exec hifi4-dev ..."
echo "  csk6      -> ARM builds via: docker exec csk6 lisa zep exec ..."
