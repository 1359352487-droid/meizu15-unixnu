#!/bin/bash
# Build a temporary boot image that runs the Block I/O probe before the UEFI menu.
set -euo pipefail

PROJECT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(cd "$PROJECT/../../.." && pwd)
EDK=${EDK_ROOT:-$WORK/edk2-msm}
BUILD=${1:?usage: build-emmc-uefi-screen.sh <build-directory> <output-img>}
IMG=${2:?output image path required}
BM=Platform/RenegadePkg/Library/PlatformBootManagerLib
LAUNCHER=Platform/Meizu/sdm660/Meizu15Launcher/Meizu15Launcher.c
mkdir -p "$BUILD"
BUILD=$(cd "$BUILD" && pwd)
cp "$EDK/$BM/PlatformBm.c" "$EDK/$BM/PlatformBootManagerLib.inf" "$BUILD/"
trap 'cp "$BUILD/PlatformBm.c" "$BUILD/PlatformBootManagerLib.inf" "$EDK/$BM/"' EXIT

# Reuse the same physical-media filter and ReadBlocks call as the launcher.
sed -n '/^ProbeEmmc (/,/^}/p' "$PROJECT/edk2-msm-overlay/$LAUNCHER" > "$BUILD/probe-body.c"
test "$(rg -c '^ProbeEmmc \(' "$BUILD/probe-body.c")" = 1
awk -v probe="$BUILD/probe-body.c" '
    /^#include "PlatformBm.h"/ {
        print "#include <Library/BaseMemoryLib.h>"
        print "#include <Library/MemoryAllocationLib.h>"
        print "#include <Protocol/BlockIo.h>"
    }
    /^VOID EFIAPI PlatformBootManagerAfterConsole\(VOID\)$/ {
        print "#define EMMC_SECTORS 244277248ULL"
        print "#define EMMC_SECTOR_SIZE 512U"
        print "STATIC EFI_STATUS"
        while ((getline line < probe) > 0) print line
        close(probe)
    }
    { print }
    /^  EfiBootManagerConnectAll\(\);$/ { in_connect = 1; next }
    in_connect && /^  \/\/ On ARM,/ {
        in_connect = 0
        print "  gBS->SetWatchdogTimer (0, 0, 0, NULL);"
        print "  gST->ConOut->ClearScreen (gST->ConOut);"
        print "  Print (L\"MEIZU15 eMMC PROBE 581\\r\\n\");"
        print "  Status = ProbeEmmc (NULL);"
        print "  Print (L\"EMMC: result %r\\r\\n\", Status);"
        print "  for (;;) { gBS->Stall (1000000); }"
        print ""
        ++inserted
    }
    END { if (inserted != 1) exit 1 }
' "$BUILD/PlatformBm.c" > "$EDK/$BM/PlatformBm.c"
sed '/^\[Protocols\]/a\
  gEfiBlockIoProtocolGuid
' "$BUILD/PlatformBootManagerLib.inf" > "$EDK/$BM/PlatformBootManagerLib.inf"

export PATH="$WORK/toolchains/bin:/Library/Developer/CommandLineTools/bin:$WORK/toolchains/src/acpica/generate/unix/bin:$PATH"
export CLANG38_BIN="$WORK/toolchains/bin/" DEVELOPER_DIR=/Library/Developer/CommandLineTools
export WORKSPACE="$EDK" PACKAGES_PATH="$EDK/Common/edk2:$EDK/Common/edk2-platforms"
export EDK_TOOLS_PATH="$EDK/Common/edk2/BaseTools" CONF_PATH="$EDK/Common/edk2/Conf"
export GIT_CONFIG_GLOBAL="$WORK/gitconfig-proxy"
(cd "$EDK" && ./build.sh -d meizu15 -r RELEASE -O "$BUILD") > "$BUILD/build.log" 2>&1 || {
    tail -n 60 "$BUILD/build.log" >&2
    exit 1
}
python3 "$PROJECT/scripts/local/retarget_header.py" \
    "$BUILD/boot-meizu15.img" "$PROJECT/edk2-msm-overlay/boot-header-1632.bin" "$IMG"
shasum -a 256 "$IMG"
