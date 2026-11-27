#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Build the DSP application (hifi4-dev container) and the ARM firmware
# (OpenRTX in its Zephyr container), join both images into a single file and,
# optionally, flash that file with one cskburn run.
#
#   tools/build_flash_c62.sh                 # build DSP + ARM, join into c62_full_image.bin
#   tools/build_flash_c62.sh --flash         # ... and flash it at 0x0 (needs BOOT mode)
#   APP=hello_world tools/build_flash_c62.sh # another app under apps/
#   tools/build_flash_c62.sh --arm-dsp       # put OpenRTX's own DSP image at 0x100000
#   tools/build_flash_c62.sh --skip-dsp      # reuse the last DSP build output
#   tools/build_flash_c62.sh --skip-arm      # reuse the last ARM build output
#   DSP_BIN=/path/to/image.bin tools/build_flash_c62.sh   # join a specific DSP image
#
# The joined image follows the flash layout of the c62 board
# (OpenRTX platform/targets/c62/c62.dts):
#
#   0x000000  slot0_partition  ARM (OpenRTX) image, up to 1 MiB
#   0x100000  dsp_firmware     DSP image,           up to 1 MiB
#
# Both images are written by a single cskburn command at address 0x0.
#
# Note: the OpenRTX build pins ListenAI's stock DSP image by hash; the ARM image
# does not embed it, it only sits next to zephyr.bin. The joined image takes the
# DSP image built here (apps/audio_fw by default, which serves OpenRTX's audio),
# or the stock one with --arm-dsp.
#
# Tunables (environment): APP, CMAKE_ARGS, ARM_SRC, WEST_WS, OUT, DSP_BIN,
# HIFI4_CONTAINER, HIFI4_IMAGE, ARM_IMAGE, ARM_BUILD_NAME, PORT, BAUD.

set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"

APP="${APP:-audio_fw}"
CMAKE_ARGS="${CMAKE_ARGS:-}"

ARM_SRC="${ARM_SRC:-}"   # an OpenRTX checkout with a west workspace (WEST_WS)
WEST_WS="${WEST_WS:-$HOME/.cache/openrtx-c62-ws}"
ARM_BUILD_NAME="${ARM_BUILD_NAME:-build_c62_flash}"
ARM_IMAGE="${ARM_IMAGE:-localhost/openrtx-c62}"
ARM_WS_MOUNT=/workspaces/openrtx
ARM_SRC_MOUNT="$ARM_WS_MOUNT/OpenRTX"

HIFI4_CONTAINER="${HIFI4_CONTAINER:-hifi4-dev}"
HIFI4_IMAGE="${HIFI4_IMAGE:-localhost/hifi4-dsp-env:test}"

VENDOR_DSP_CACHE="${VENDOR_DSP_CACHE:-$HOME/.cache/c62/dsp_firmware_vendor.bin}"
OUT="${OUT:-$PROJECT_ROOT/c62_full_image.bin}"

DSP_BIN="${DSP_BIN:-}"
ARM_DSP=0
FLASH=0
SKIP_DSP=0
SKIP_ARM=0

PORT="${PORT:-/dev/ttyUSB0}"
BAUD="${BAUD:-115200}"

usage() { sed -n '4,30p' "$0" | sed 's/^# \{0,1\}//'; }

while (($#)); do
    case "$1" in
        --flash)     FLASH=1 ;;
        --arm-dsp)   ARM_DSP=1 ;;
        --skip-dsp)  SKIP_DSP=1 ;;
        --skip-arm)  SKIP_ARM=1 ;;
        -h|--help)   usage; exit 0 ;;
        *)           echo "unknown option: $1 (try --help)" >&2; exit 2 ;;
    esac
    shift
done

die()  { echo "error: $*" >&2; exit 1; }
step() { echo; echo "=== $* ==="; }

command -v podman >/dev/null || die "podman not found"
podman image exists "$HIFI4_IMAGE" || die "image $HIFI4_IMAGE missing (see docker/Containerfile)"
podman image exists "$ARM_IMAGE" || die "image $ARM_IMAGE missing"
[ -n "$ARM_SRC" ] || die "set ARM_SRC to the OpenRTX checkout to build (e.g. ARM_SRC=~/src/OpenRTX)"
[ -d "$ARM_SRC" ] || die "ARM source tree not found: $ARM_SRC"
[ -d "$WEST_WS/.west" ] || die "west workspace not found: $WEST_WS"

PAD=$((0x100000))   # flash offset of the DSP partition

# ---------------------------------------------------------------- DSP build --

BUILD_DIR="$PROJECT_ROOT/build/$APP"
DSP_IMAGE=""

if ((SKIP_DSP)); then
    DSP_IMAGE="$(ls "$BUILD_DIR"/*.bin 2>/dev/null | head -n1 || true)"
    [ -n "$DSP_IMAGE" ] || die "no previous DSP image in $BUILD_DIR (drop --skip-dsp)"
    step "Reusing DSP image: $DSP_IMAGE"
else
    step "Building DSP app '$APP' in $HIFI4_CONTAINER"

    if ! podman container exists "$HIFI4_CONTAINER" 2>/dev/null; then
        echo "creating container $HIFI4_CONTAINER"
        podman run -d --name "$HIFI4_CONTAINER" --userns=keep-id \
            -v "$PROJECT_ROOT:$PROJECT_ROOT:Z" -w "$PROJECT_ROOT" \
            "$HIFI4_IMAGE" tail -f /dev/null >/dev/null
    elif [ "$(podman inspect -f '{{.State.Running}}' "$HIFI4_CONTAINER")" != "true" ]; then
        podman start "$HIFI4_CONTAINER" >/dev/null
    fi

    podman exec -w "$PROJECT_ROOT" "$HIFI4_CONTAINER" bash -c "
        rm -rf '$BUILD_DIR' &&
        cmake -S '$PROJECT_ROOT/apps/$APP' -B '$BUILD_DIR' \
              -DSDK_PATH='$PROJECT_ROOT' $CMAKE_ARGS &&
        cmake --build '$BUILD_DIR' -j
    "

    DSP_IMAGE="$(ls "$BUILD_DIR"/*.bin 2>/dev/null | head -n1 || true)"
    [ -n "$DSP_IMAGE" ] || die "DSP build produced no .bin in $BUILD_DIR"
fi

# ---------------------------------------------------------------- ARM build --

ARM_BUILD_HOST="$ARM_SRC/$ARM_BUILD_NAME"
ARM_IMAGE_BIN="$ARM_BUILD_HOST/zephyr/zephyr.bin"

if ((SKIP_ARM)); then
    [ -f "$ARM_IMAGE_BIN" ] || die "no previous ARM image at $ARM_IMAGE_BIN (drop --skip-arm)"
    step "Reusing ARM image: $ARM_IMAGE_BIN"
else
    step "Building ARM firmware in $ARM_IMAGE"

    # Offline copy of the DSP image OpenRTX pins/embeds, avoiding a download
    # on every fresh build. Not used as the joined DSP unless --arm-dsp.
    vendor_mount=()
    cmake_dsp_arg=""
    if [ -f "$VENDOR_DSP_CACHE" ]; then
        vendor_mount=(-v "$(dirname "$VENDOR_DSP_CACHE"):/vendor-dsp:ro")
        cmake_dsp_arg="-- -DC62_DSP_FIRMWARE=/vendor-dsp/$(basename "$VENDOR_DSP_CACHE")"
    fi

    podman run --rm --userns=keep-id --security-opt label=disable \
        -v "$WEST_WS:$ARM_WS_MOUNT" \
        -v "$ARM_SRC:$ARM_SRC_MOUNT" \
        "${vendor_mount[@]}" \
        -w "$ARM_SRC_MOUNT" "$ARM_IMAGE" \
        bash -c "west build -b c62 -d '$ARM_BUILD_NAME' . $cmake_dsp_arg"

    [ -f "$ARM_IMAGE_BIN" ] || die "ARM build produced no $ARM_IMAGE_BIN"

    # Keep the pinned image for the next offline build.
    pinned="$ARM_BUILD_HOST/zephyr/dsp_firmware.bin"
    if [ ! -f "$VENDOR_DSP_CACHE" ] && [ -f "$pinned" ]; then
        mkdir -p "$(dirname "$VENDOR_DSP_CACHE")"
        cp "$pinned" "$VENDOR_DSP_CACHE"
        echo "cached pinned DSP image: $VENDOR_DSP_CACHE"
    fi
fi

# ------------------------------------------------------------- pick DSP bin --

if ((ARM_DSP)); then
    DSP_IMAGE="$ARM_BUILD_HOST/zephyr/dsp_firmware.bin"
    [ -f "$DSP_IMAGE" ] || die "--arm-dsp: no DSP image at $DSP_IMAGE"
fi
if [ -n "$DSP_BIN" ]; then
    DSP_IMAGE="$DSP_BIN"
fi
[ -f "$DSP_IMAGE" ] || die "DSP image not found: $DSP_IMAGE"

PINNED="$ARM_BUILD_HOST/zephyr/dsp_firmware.bin"
if [ -f "$PINNED" ] && ! cmp -s "$DSP_IMAGE" "$PINNED"; then
    echo
    echo "note: joined DSP image is not ListenAI's stock image ($PINNED)."
    echo "      OpenRTX audio needs a DSP image that serves its LSF audio services"
    echo "      (apps/audio_fw does; hello_world, lsf_test and npu_test do not)."
fi

# -------------------------------------------------------------------- merge --

step "Joining images"

arm_size=$(stat -c%s "$ARM_IMAGE_BIN")
dsp_size=$(stat -c%s "$DSP_IMAGE")

(( arm_size <= PAD )) || die "ARM image is $arm_size B, larger than the 1 MiB slot"
(( dsp_size <= PAD )) || die "DSP image is $dsp_size B, larger than the 1 MiB partition"

# 0xFF is the erased-flash value, so the gap stays erased if written as-is.
dd if=/dev/zero bs=1M count=1 status=none | tr '\000' '\377' > "$OUT"
dd if="$ARM_IMAGE_BIN" of="$OUT" conv=notrunc status=none
dd if="$DSP_IMAGE" of="$OUT" bs=1M seek=1 conv=notrunc status=none

cmp -n "$arm_size" "$ARM_IMAGE_BIN" "$OUT" ||
    die "verification failed: ARM image differs at offset 0"
cmp -n "$dsp_size" -i "$PAD":0 "$OUT" "$DSP_IMAGE" ||
    die "verification failed: DSP image differs at offset 0x100000"

out_size=$(stat -c%s "$OUT")

echo
echo "  ARM image : $ARM_IMAGE_BIN ($arm_size B) -> 0x000000"
echo "  DSP image : $DSP_IMAGE ($dsp_size B) -> 0x00100000"
echo "  output    : $OUT ($out_size B)"
echo "  sha256    : $(sha256sum "$OUT" | cut -d' ' -f1)"

# -------------------------------------------------------------------- flash --

if ((FLASH)); then
    [ -e "$PORT" ] || die "serial device not found: $PORT (set PORT=...)"
    echo
    echo ">>> Put the radio in BOOT mode: radio off, hold the lower side key,"
    echo ">>> power on, then release. The screen stays dark."
    read -r -p ">>> Press Enter to flash $OUT ..."

    podman run --rm --userns=keep-id --group-add keep-groups \
        --security-opt label=disable \
        --device "$PORT" -v "$OUT:/image.bin:ro" \
        "$ARM_IMAGE" \
        cskburn -s "$PORT" -C 6 -b "$BAUD" 0x000000 /image.bin

    echo
    echo "=== Flashed. Power-cycle the radio in NORMAL mode. ==="
else
    echo
    echo "To flash it in one go (BOOT mode: lower side key + power):"
    echo "  podman run --rm --userns=keep-id --group-add keep-groups \\"
    echo "    --security-opt label=disable \\"
    echo "    --device $PORT -v $OUT:/image.bin:ro $ARM_IMAGE \\"
    echo "    cskburn -s $PORT -C 6 -b $BAUD 0x000000 /image.bin"
    echo
    echo "or simply re-run: $0 --skip-dsp --skip-arm --flash"
fi
