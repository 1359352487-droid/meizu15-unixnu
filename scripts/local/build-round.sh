#!/bin/bash
# Build a complete local Meizu 15 image: XNU, payload ESP, EDK2 firmware, boot header.
# Optional environment variables: HAKIOS_ROOT, EDK_ROOT, MEIZU_OUT_DIR, INITRD_FILE,
# LLVM_ROOT, TOOLS_ROOT, ACPICA_ROOT, JOBS, MEIZU_PREBUILT_KERNEL.
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
PROJECT_ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
WORK_ROOT=$(cd "$PROJECT_ROOT/../../.." && pwd)
NAME=${1:?usage: build-round.sh <output-name>}
case "$NAME" in
  *[!a-zA-Z0-9._-]*|.|..) echo "Invalid output name: $NAME" >&2; exit 1 ;;
esac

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
MEIZU_OUT_DIR=$(cd "$MEIZU_OUT_DIR" && pwd)
PACKED_KERNEL=$MEIZU_OUT_DIR/kernel-$NAME.macho.lzma
IMAGE=$MEIZU_OUT_DIR/boot-meizu15-payload-$NAME.img
ROUND=$(mktemp -d "$MEIZU_OUT_DIR/build-$NAME.XXXXXX")
LOCK=$EDK_ROOT/.meizu15-esp-build.lock
mkdir "$LOCK" || { echo "Another EDK2 payload build holds $LOCK" >&2; exit 1; }
cleanup() {
  if [ -f "$ROUND/original-esp.img" ]; then
    cp "$ROUND/original-esp.img" "$PAYLOAD"
  fi
  rmdir "$LOCK"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
cp "$PAYLOAD" "$ROUND/original-esp.img"

export PATH="$TOOLS_ROOT/bin:$LLVM_ROOT/bin:$ACPICA_ROOT/generate/unix/bin:$PATH"
export DEVELOPER_DIR=${DEVELOPER_DIR:-/Library/Developer/CommandLineTools}
export GIT_CONFIG_GLOBAL=${GIT_CONFIG_GLOBAL:-$WORK_ROOT/gitconfig-proxy}
export THEOS=${THEOS:-$HAKIOS_ROOT/xnu-deps/theos-mac}
export CLANG38_BIN="$TOOLS_ROOT/bin/"

TOTAL_START=$SECONDS
KERNEL_START=$SECONDS

if [ -n "${MEIZU_PREBUILT_KERNEL:-}" ]; then
  KERNEL=$MEIZU_PREBUILT_KERNEL
  test -s "$KERNEL" || { echo "Prebuilt kernel unavailable: $KERNEL" >&2; exit 1; }
  echo "Using explicit prebuilt kernel: $KERNEL"
else
  # Avoid the stale timestamp loop seen on VMs whose wall clock moves backwards.
  if [ -d "$OBJECTS_ROOT" ]; then
    find "$OBJECTS_ROOT" -maxdepth 1 -type f -name '.*timestamp*' -delete
  fi

  KERNEL_LOG="$MEIZU_OUT_DIR/kernel-$NAME.log"
  touch "$ROUND/kernel-build-start"
  KERNEL_RC=0
  (cd "$HAKIOS_ROOT" && ./xnu-build.sh -j"$JOBS" -k) >"$KERNEL_LOG" 2>&1 || KERNEL_RC=$?

  if [ ! -s "$KERNEL" ] || { [ "$KERNEL_RC" -ne 0 ] &&
      { [ ! "$KERNEL" -nt "$ROUND/kernel-build-start" ] ||
        ! grep -Eq '^built kernel at .*/mach\.development\.bcm2837$' "$KERNEL_LOG"; }; }; then
    echo "build-round: no usable kernel from this build (make exit $KERNEL_RC)" >&2
    tail -n 80 "$KERNEL_LOG" >&2
    exit 1
  fi
  if [ "$KERNEL_RC" -ne 0 ]; then
    echo "Warning: XNU build exited $KERNEL_RC after producing a new kernel. See $KERNEL_LOG." >&2
  fi
fi

KERNEL_SECONDS=$((SECONDS - KERNEL_START))
echo "kernel: $(wc -c < "$KERNEL" | tr -d ' ') bytes; ${KERNEL_SECONDS}s"

python3 "$SCRIPT_DIR/lzma-pack.py" "$KERNEL" "$PACKED_KERNEL"

EDK_START=$SECONDS
build_edk() {
  mkdir -p "$ROUND/$1"
  (
    cd "$EDK_ROOT"
    export WORKSPACE=$EDK_ROOT
    export PACKAGES_PATH="$EDK_ROOT/Common/edk2:$EDK_ROOT/Common/edk2-platforms"
    export EDK_TOOLS_PATH="$EDK_ROOT/Common/edk2/BaseTools"
    export CONF_PATH="$EDK_ROOT/Common/edk2/Conf"
    ./build.sh -d meizu15 -r RELEASE -O "$ROUND/${2:-$1}"
  ) >"$ROUND/$1.log" 2>&1 || {
    tail -n 100 "$ROUND/$1.log" >&2
    return 1
  }
}
build_edk launcher
LAUNCHER_REL=workspace/Build/meizu15/RELEASE_CLANG38/AARCH64/Meizu15Launcher.efi
LAUNCHER="$ROUND/launcher/$LAUNCHER_REL"
test -s "$LAUNCHER"
LAUNCHER="$LAUNCHER" INITRD="$INITRD_FILE" "$SCRIPT_DIR/make-esp.sh" \
  "$PACKED_KERNEL" "$PROJECT_ROOT/inputs/meizu15-8plus.adt" "$ROUND/esp.img" 16320

cp "$LAUNCHER" "$ROUND/packed-launcher.efi"
LAUNCHER="$ROUND/packed-launcher.efi"
cp "$ROUND/esp.img" "$PAYLOAD"
verify_firmware() {
python3 "$SCRIPT_DIR/retarget_header.py" \
  "$ROUND/$1/boot-meizu15.img" \
  "$PROJECT_ROOT/edk2-msm-overlay/boot-header-1632.bin" \
  "$ROUND/verified.img" || return 1
python3 "$SCRIPT_DIR/verify-meizu15-payload.py" "$ROUND/verified.img" "$ROUND/esp.img"
}
FV="$ROUND/launcher/workspace/Build/meizu15/RELEASE_CLANG38/FV"
if [ "${MEIZU_REUSE_OBJECTS:-0}" = 1 ] && [ -d "$FV" ] &&
   mv "$FV" "$ROUND/initial-FV" &&
   build_edk incremental launcher && verify_firmware launcher; then
  echo "Verified firmware with reused launcher objects"
else
  build_edk firmware
  verify_firmware firmware
fi
EDK_SECONDS=$((SECONDS - EDK_START))
MOUNT=$(mktemp -d "$ROUND/esp-mount.XXXXXX")
hdiutil attach -readonly -nobrowse -mountpoint "$MOUNT" "$ROUND/esp.img" >/dev/null
trap 'hdiutil detach "$MOUNT" >/dev/null; cleanup' EXIT
for path in bootaa64.efi EFI/BOOT/BOOTAA64.EFI EFI/UniXNU/launcher.efi; do
  cmp "$LAUNCHER" "$MOUNT/$path"
done
cmp "$PACKED_KERNEL" "$MOUNT/EFI/UniXNU/Payloads/kernel.macho"
cmp "$PROJECT_ROOT/inputs/meizu15-8plus.adt" "$MOUNT/EFI/UniXNU/Payloads/kernel.macho.adt"
hdiutil detach "$MOUNT" >/dev/null
trap cleanup EXIT
mv "$ROUND/verified.img" "$IMAGE"
TOTAL_SECONDS=$((SECONDS - TOTAL_START))

test -s "$IMAGE"
file "$IMAGE"
ls -lh "$IMAGE"
echo "timing: xnu=${KERNEL_SECONDS}s edk2=${EDK_SECONDS}s total=${TOTAL_SECONDS}s"
