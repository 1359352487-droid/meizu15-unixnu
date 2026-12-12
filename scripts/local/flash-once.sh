#!/bin/bash
# 一次性的临时启动：把设备切到 bootloader，fastboot boot 一个镜像，然后等它自己回来。
# 只做内存启动，不 flash / 不 erase / 不写任何分区。
#
#   scripts/local/flash-once.sh <image.img> [serial]
#
# 平台工具按下面顺序找：$PLATFORM_TOOLS、<repo>/tools/platform-tools、PATH 里的 fastboot。
# 如果 fastboot 报 usb_write/usb_read failed (e00002ed)：拔插 USB 再跑一次，
# 或长按电源让手机回系统，然后重跑本脚本。
set -euo pipefail

IMG=${1:?usage: flash-once.sh <image.img> [serial]}
SERIAL=${2:-${ANDROID_SERIAL:-REDACTED_DEVICE_ID}}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)

PT=${PLATFORM_TOOLS:-}
if [ -z "$PT" ]; then
  for c in "$REPO/tools/platform-tools" "$REPO/../../tools/platform-tools"; do
    [ -x "$c/fastboot" ] && { PT=$c; break; }
  done
fi
if [ -n "$PT" ]; then
  ADB=$PT/adb
  FB=$PT/fastboot
else
  ADB=$(command -v adb)
  FB=$(command -v fastboot)
fi
[ -x "$FB" ] || { echo "flash-once: fastboot not found" >&2; exit 1; }
[ -f "$IMG" ] || { echo "flash-once: no such image: $IMG" >&2; exit 1; }

echo "image  : $IMG ($(wc -c < "$IMG" | tr -d ' ') bytes)"
echo "sha256 : $(shasum -a 256 "$IMG" | cut -d' ' -f1)"
echo "serial : $SERIAL"

# 已经在 bootloader 就直接发；否则从 Android 侧切过去。
if "$FB" devices | grep -q "^$SERIAL"; then
  echo "fastboot: already in bootloader"
else
  "$ADB" -s "$SERIAL" reboot bootloader
  for _ in $(seq 1 40); do
    "$FB" devices | grep -q "^$SERIAL" && { echo "fastboot: enumerated"; break; }
    sleep 1
  done
fi

START=$(date '+%Y-%m-%dT%H:%M:%S%z')
echo "boot   : $START  —— 启动后 20–70 秒是关键窗口，请录像或连拍"
if ! "$FB" -s "$SERIAL" boot "$IMG"; then
  cat >&2 <<'EOF'
fastboot 传输失败。常见处理：
  1) 拔掉 USB 线，等 3 秒再插回，然后重跑本脚本；
  2) 仍然失败就长按电源 10 秒让手机回 Flyme，再重跑；
  3) 换一根数据线/换一个 USB 口（USB2 口更稳）。
镜像没有被发送，设备也没有被写入任何分区。
EOF
  exit 1
fi
echo "boot   : OKAY (只做了临时启动，未写分区)"
