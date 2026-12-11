#!/bin/bash
# Build a complete local Meizu 15 image: XNU, payload ESP, EDK2 firmware, boot header.
# Optional environment variables: HAKIOS_ROOT, EDK_ROOT, MEIZU_OUT_DIR, INITRD_FILE,
# LLVM_ROOT, TOOLS_ROOT, ACPICA_ROOT, JOBS.
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
PROJECT_ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
WORK_ROOT=$(cd "$PROJECT_ROOT/../../.." && pwd)
NAME=${1:?usage: build-round.sh <output-name>}

HAKIOS_ROOT=${HAKIOS_ROOT:-$WORK_ROOT/hakios-xnu-kernel}
EDK_ROOT=${EDK_ROOT:-$WORK_ROOT/edk2-msm}
MEIZU_OUT_DIR=${MEIZU_OUT_DIR:-$PROJECT_ROOT/out/local}
INITRD_FILE=${INITRD_FILE:-$PROJECT_ROOT/inputs/launchd.macho}
LLVM_ROOT=${LLVM_ROOT:-/Library/Developer/CommandLineTools}
TOOLS_ROOT=${TOOLS_ROOT:-$WORK_ROOT/toolchains}
ACPICA_ROOT=${ACPICA_ROOT:-$WORK_ROOT/toolchains/src/acpica}
JOBS=${JOBS:-6}

OBJECTS_ROOT=$HAKIOS_ROOT/xnu-src/xnu-8796.121.2/BUILD/obj
BUILD_DIR=$OBJECTS_ROOT/DEVELOPMENT_ARM64_BCM2837
KERNEL=$BUILD_DIR/mach.development.bcm2837
PACKED_KERNEL=$MEIZU_OUT_DIR/kernel-$NAME.macho.lzma
PAYLOAD=$EDK_ROOT/Platform/Meizu/sdm660/payload/unixnu-esp.img
IMAGE=$MEIZU_OUT_DIR/boot-meizu15-payload-$NAME.img

for path in "$HAKIOS_ROOT/xnu-build.sh" "$EDK_ROOT/build.sh" \
            "$PROJECT_ROOT/inputs/meizu15-8plus.adt" "$INITRD_FILE" \
            "$EDK_ROOT/Platform/Meizu/sdm660/meizu15-local-payload.fdf.inc" \
            "$PROJECT_ROOT/edk2-msm-overlay/boot-header-1632.bin"; do
  [ -f "$path" ] || { echo "build-round: required file not found: $path" >&2; exit 1; }
done

grep -Fq '!include Platform/Meizu/sdm660/meizu15-local-payload.fdf.inc' \
  "$EDK_ROOT/Platform/Meizu/sdm660/meizu15.fdf.inc" || {
    echo "build-round: local payload include is missing from the EDK2 FDF" >&2
    exit 1
  }
mkdir -p "$MEIZU_OUT_DIR" "$(dirname "$PAYLOAD")"

export PATH="$TOOLS_ROOT/bin:$LLVM_ROOT/bin:$ACPICA_ROOT/generate/unix/bin:$PATH"
export DEVELOPER_DIR=${DEVELOPER_DIR:-/Library/Developer/CommandLineTools}
export GIT_CONFIG_GLOBAL=${GIT_CONFIG_GLOBAL:-$WORK_ROOT/gitconfig-proxy}
export THEOS=${THEOS:-$HAKIOS_ROOT/xnu-deps/theos-mac}
export CLANG38_BIN="$TOOLS_ROOT/bin/"

TOTAL_START=$SECONDS
KERNEL_START=$SECONDS

# Avoid the stale timestamp loop seen on VMs whose wall clock moves backwards.
if [ -d "$OBJECTS_ROOT" ]; then
  find "$OBJECTS_ROOT" -maxdepth 1 -type f -name '.*timestamp*' -delete
fi

set +e
(cd "$HAKIOS_ROOT" && ./xnu-build.sh -j"$JOBS" -k) \
  >"$MEIZU_OUT_DIR/kernel-$NAME.log" 2>&1
KERNEL_RC=$?
set -e
[ -f "$KERNEL" ] || {
  echo "build-round: XNU produced no kernel (make exit $KERNEL_RC)" >&2
  tail -n 80 "$MEIZU_OUT_DIR/kernel-$NAME.log" >&2
  exit 1
}
KERNEL_SECONDS=$((SECONDS - KERNEL_START))
echo "kernel: $(wc -c < "$KERNEL" | tr -d ' ') bytes; make exit $KERNEL_RC; ${KERNEL_SECONDS}s"

python3 "$SCRIPT_DIR/lzma-pack.py" "$KERNEL" "$PACKED_KERNEL"
INITRD="$INITRD_FILE" "$SCRIPT_DIR/make-esp.sh" \
  "$PACKED_KERNEL" "$PROJECT_ROOT/inputs/meizu15-8plus.adt" "$PAYLOAD" 16320

EDK_START=$SECONDS
(
  cd "$EDK_ROOT"
  export WORKSPACE=$EDK_ROOT
  export PACKAGES_PATH="$EDK_ROOT/Common/edk2:$EDK_ROOT/Common/edk2-platforms"
  export EDK_TOOLS_PATH="$EDK_ROOT/Common/edk2/BaseTools"
  export CONF_PATH="$EDK_ROOT/Common/edk2/Conf"
  ./build.sh -d meizu15 -r RELEASE
) >"$MEIZU_OUT_DIR/edk2-$NAME.log" 2>&1 || {
  tail -n 100 "$MEIZU_OUT_DIR/edk2-$NAME.log" >&2
  exit 1
}
EDK_SECONDS=$((SECONDS - EDK_START))

python3 "$SCRIPT_DIR/retarget_header.py" \
  "$EDK_ROOT/boot-meizu15.img" \
  "$PROJECT_ROOT/edk2-msm-overlay/boot-header-1632.bin" \
  "$IMAGE"
TOTAL_SECONDS=$((SECONDS - TOTAL_START))

test -s "$IMAGE"
file "$IMAGE"
ls -lh "$IMAGE"
echo "timing: xnu=${KERNEL_SECONDS}s edk2=${EDK_SECONDS}s total=${TOTAL_SECONDS}s"
