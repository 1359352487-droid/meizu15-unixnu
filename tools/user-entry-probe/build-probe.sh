#!/bin/bash
# Build the mockfs test executable locally. The caller supplies a private directory.
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
out=${1:?pass the probe build directory}
sdk=${2:?pass the local iPhoneOS SDK directory}
test -d "$sdk"
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$out"
/usr/bin/clang -target arm64-apple-ios14.0 -isysroot "$sdk" -c "$src/user-entry-probe.S" -o probe.o
/usr/bin/ld -ld_classic -arch arm64 -static -e _start -platform_version ios 14.0 14.0 \
  -adhoc_codesign -o launchd.macho probe.o
/usr/bin/codesign --verify --strict launchd.macho
python3 -I "$src/verify_user_probe.py" launchd.macho
