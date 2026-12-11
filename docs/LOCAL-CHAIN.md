# 本地构建链（macOS，不依赖 CI）

> 2026-11-24 的 macOS 12 VM 记录是历史环境。2026-12-12 已在 Intel macOS 15.8.3 主机恢复本地构建；
> 暖构建一轮用时 53 秒，首次干净 XNU 构建用时 130 秒。实测和哈希见
> [`BUILD-SPEED-CHECK-20261211.md`](BUILD-SPEED-CHECK-20261211.md)。

## 1. 这台机器的真实条件（会决定改法）

| 项 | 事实 | 后果 |
|---|---|---|
| macOS | 15.8.3，x86_64，12 logical CPU / 16 GiB | 仅安装 Command Line Tools；内核使用 `-j6` |
| Xcode | 没装 Xcode.app；CLT clang 17.0.0 | `iig` 使用 HakiOS 自带替身 |
| Homebrew | 没装 | `brew install` 不可用（也不需要） |
| 网络 | `github.com` 直连基本不通 | 一切走 `gh-proxy.com` / `ghfast.top` |
| `sudo` | 可用 | 只在装系统工具时才需要 |

**不需要 Xcode.app**：`xnu-deps/setup.sh` 的 `theos_mac()` 用 `xcrun -f` 把 CLT 的
`ld nm otool strip lipo libtool nmedit ctf_insert codesign_allocate install_name_tool`
链成 theos 的样子；`iig` 用 HakiOS 自己的替身（`xnu-deps/host/bin/iig`）。

## 2. 工具链（全部装在 `/tmp`，可重装）

| 工具 | 来源 | 装到 |
|---|---|---|
| CLT（clang 14 / mig / unifdef） | Xcode Command Line Tools | 系统 |
| GNU AArch64 binutils | 2.41 源码；系统 zlib，关闭旧 bison 不支持的 gprofng | Codex `work/toolchains/bin` |
| NASM | 2.16.01 | Codex `work/toolchains/bin` |
| ACPICA iasl | ACPICA 源码的 `make iasl` | Codex `work/toolchains/src/acpica/generate/unix/bin` |
| clang / SDK / mig | macOS 15 Command Line Tools + HakiOS `xnu-deps/setup.sh` | 系统和 HakiOS `xnu-deps/` |

```bash
export PATH="$PWD/../toolchains/bin:/Library/Developer/CommandLineTools/bin:$PWD/../toolchains/src/acpica/generate/unix/bin:$PATH"
```

## 3. 内核

```bash
export DEVELOPER_DIR=/Library/Developer/CommandLineTools
export GIT_CONFIG_GLOBAL=$PWD/.gitconfig-proxy     # 把 github.com 重写到 gh-proxy.com
export THEOS=$PWD/xnu-deps/theos-mac

# 1) 源码 + 补丁（tarball 分支，约 1 分钟）
XNU_TARBALL=../tarballs/xnu-8796.121.2.tar.gz bash xnu/apply.sh

# 2) meizu15 自己的补丁
F=$(find xnu-src -path '*/osfmk/arm64/loader_return.c')
sed -i '' 's/t0sz < 25 || t0sz > 33/t0sz < 24 || t0sz > 33/' "$F"   # 让早期 checkpoint 能显示
python3 ../meizu15-unixnu-main/scripts/ci/apply_nonapple_guards.py "$PWD/xnu-src"
python3 ../meizu15-unixnu-main/scripts/ci/disable_pan.py          "$PWD/xnu-src"
python3 ../meizu15-unixnu-main/scripts/ci/install_sdm660_shim.py  "$PWD/xnu-src"

# 3) 工具链（首次拉取 SDK 与依赖；安装在当前工作副本）
bash xnu-deps/setup.sh --stage1
bash xnu-deps/setup.sh --stage2

# 4) 编内核（本机首次干净构建实测 130 秒；warm 轮次 5 秒）
./xnu-build.sh -j6 -k
```

产物：

```
xnu-src/xnu-8796.121.2/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/
    mach.development.bcm2837              17,498,352 B   ← 25 驱动，LZMA 打包用这个
    mach.development.bcm2837.unstripped   22 MB
```

**两个必须知道的坑**：

1. **`check_all_exports` 一定失败，这是设计如此**（HakiOS `xnu/README.md` 原话）。
   `make` 返回 2 不代表没编出来，看产物时间戳。
2. **路径不能有空格**（XNU 的 Makefile 会炸）。

## 4. payload 打包

仓库里已经放好脚本：`scripts/local/`（`build-round.sh` / `make-esp.sh` / `build-esp.sh` /
`lzma-pack.py` / `retarget_header.py` / `watch-and-flash.sh` / `unixnu.toml.template`），
超层的 edk2 改动在 `patches/edk2/`（`edk2-top.diff`、`edk2-submodule.diff`、`simpleinit.diff`）。

```bash
# 一轮：编内核 → 打 ESP（含 LZMA 内核 + ADT + initrd）→ 编固件 → 套 boot header
scripts/local/build-round.sh <name>
# 产物：out/boot-meizu15-payload-<name>.img
```

ESP 必须 **< 16 MiB**（否则 GenFds 把 FV 提升为 FFS3，`Meizu15PayloadDxe` 的 `GetNextFile` 失步）。
17.5 MB 的 25 驱动内核靠 **LZMA** 进得去：`DarwinBoot.c` 判断首字节 `0x5D` 就按 EFI LZMA
（5 字节 props + 8 字节 size + 流）解压，其它情况原样使用。ESL 侧 `unixnu.toml` 里
`args = "-v keepsyms=1 debug=0x8 rd=md0"`、`initrd = "Payloads/launchd.macho"`。

### 4.1 为 macOS 改的九处（都在本地副本，`patches/edk2/top.diff` 记录）

| # | 文件 | 问题 | 改法 |
|---|---|---|---|
| 1 | `build.sh` | BSD `getopt` 没有 `-l` | 手写 `while [ $# -gt 0 ]` |
| 2 | `build.sh` | bash 3.2 没有 `typeset -l/-u` | 用 `tr` 折叠大小写 |
| 3 | `SimpleInit/src/host/rootfs.c` | 缺 `PATH_MAX`；Darwin 的 `st_atim/st_mtim` 名为 `st_atimespec/st_mtimespec` | `<limits.h>` + `#ifdef __APPLE__` |
| 4 | `SimpleInit/scripts/gen-rootfs-source.sh` | `ld -b binary` 在 Darwin 不存在 | `.incbin`，符号名保持 `_binary_rootfs_bin_start/_end` |
| 5 | `SimpleInit/include/uefi.h` | 大小写不敏感文件系统上 `#include <Uefi.h>` 命中自己 | 改名 `simpleinit-uefi.h`，61 处引用跟着改 |
| 6 | `tools/BootShim/Makefile` | 没有 `aarch64-linux-gnu-*` | `clang --target=aarch64-none-elf`、`llvm-objcopy` |
| 7 | `tools/tools_def.txt` | AArch64 没有 `-DEFIAPI=`；`-flto` 需要 LLVMgold（macOS 包没有） | 加 `-DEFIAPI=`，删 `-flto` 与 `-llto-aarch64` |
| 8 | `tools/tools_def.txt` | 链接器 | `-fuse-ld=bfd`（GNU ld），**不加任何 `-z max-page-size`** |
| 9 | `BaseTools/Source/C/GenFw/Elf64Convert.c` | lld `-r` 段只对齐 32 字节，GenFw 想把 ADRP 改 ADR | `if (mCoffAlignment < 0x1000)` → `if (0)`，保持 ADRP |

第 9 条是最后一块拼图：保持 ADRP 后 PE 段偏移与 ELF 一致（mod 4 KB），
GenFw 的 `relative relocations require identical offsets` 检查也过了。

## 5. 固件构建与头文件

```bash
cd edk2-msm
TOOL_ROOT=$(cd ../toolchains && pwd)
export PATH="$TOOL_ROOT/bin:/Library/Developer/CommandLineTools/bin:$TOOL_ROOT/src/acpica/generate/unix/bin:$PATH"
export CLANG38_BIN="$TOOL_ROOT/bin/"
export WORKSPACE=$PWD PACKAGES_PATH=$PWD/Common/edk2:$PWD/Common/edk2-platforms \
       EDK_TOOLS_PATH=$PWD/Common/edk2/BaseTools CONF_PATH=$PWD/Common/edk2/Conf
./build.sh -d meizu15 -r RELEASE          # 暖构建实测约 38 秒
python3 scripts/local/retarget_header.py edk2-msm/boot-meizu15.img \
  edk2-msm-overlay/boot-header-1632.bin out/boot-meizu15-payload-<name>.img
```

`meizu15.fdf.inc` 里**不含** payload 的 `FILE FREEFORM`：本地构建把
`meizu15-local-payload.fdf.inc` include 进来（见该文件头注释），CI 因为拿不到
`payload/unixnu-esp.img` 所以不 include，两边都能编。

## 6. 刷机与判读

```bash
tools/platform-tools/adb -s <device-serial> reboot bootloader
tools/platform-tools/fastboot -s <device-serial> boot out/boot-meizu15-payload-<name>.img
# 或者插上就自动刷：
scripts/local/watch-and-flash.sh
```

屏上判读（顶部）：

```
kernel returned: reason 2, log 1307 bytes     ← reason 2 = 命中；0 = 崩了/超时
checkpoint 139 / last cp 139                  ← last cp 最可靠
v 18446744005119469344                        ← loader_probe_values[]
WIN <addr> HIGH <n> RUN <n> @ <n>             ← AllocateWindow 的读数（窗口落点）
LOAD <addr> USED <n> WANT <n>                 ← 窗口地址 / 已用 / 需要
```

## 7. 坑的记录

- **`Meizu15Launcher` 现在在固件里**（`meizu15.fdf.inc` 有 `INF`），所以 `Request.BootArgs`
  与环境 `unixnu.toml` 的 `args` **两份都生效**；改一处不生效时先看另一处。
- **payload 被 LZMA 压缩在 `FVMAIN_COMPACT` 里**，在 FD 明文搜 `FAT16` 永远搜不到。
- **`GenFds` 省略 payload 时没有明显报错**，必须解 FD 验证（`scripts/ci/verify-payload-image.py`）。
- **虚拟机时钟会跳**，`BUILD/obj/.*timestamp*` 落在未来会让 `make` 永久挂起，构建前删掉。
- **microSD/ESP 用 `hdiutil` 造**（`make-esp.sh`）：mtools 在 macOS 12 上装不了；
  hdiutil 出 FAT16/1 KiB 簇，mformat 出 FAT12/4 KiB 簇，EDK2 两种都认。

## 8. 2026-12-12 主机的可复现路径

当前本地副本都位于 Codex 的 `work/` 临时目录，工具链不写入系统 PATH，也不提交进项目仓库：

```text
work/
├── hakios-xnu-kernel/   # HakiOS main + XNU 8796.121.2
├── edk2-msm/            # EDK2 固件与子模块
├── toolchains/          # AArch64 binutils、NASM、ACPICA、macOS wrapper
└── gitconfig-proxy      # 只用于该工作副本的 GitHub 镜像规则
```

先在 HakiOS 副本执行 `xnu/apply.sh`、`xnu-deps/setup.sh --stage1` 和 `--stage2`，再从项目仓库应用 `apply_nonapple_guards.py`、`disable_pan.py`、`install_sdm660_shim.py`，并按本节 §3 放宽 loader 的 `t0sz` 下限。CLT 提供 XNU 所需的 Apple 工具和 SDK；EDK2 用 Codex `work/toolchains/bin` 下的 clang/ld/ar/objcopy wrapper。

EDK2 副本需初始化 pinned 子模块，再应用 `patches/edk2/edk2-top.diff`、`edk2-submodule.diff`、`simpleinit.diff`，复制项目的 `DarwinBootPkg`、`UniXNUPkg`、`Platform/Meizu/sdm660` 和设备配置。为本地固件单独复制 `meizu15-local-payload.fdf.inc`，并在 `meizu15.fdf.inc` 末尾加入一条 include：

```text
!include Platform/Meizu/sdm660/meizu15-local-payload.fdf.inc
```

注释中不能再出现这条 include 字样，因为 EDK2 FDF 预处理器也会解析注释并把它视为递归 include。`simpleinit.diff` 必须包含新建的 `include/simpleinit-uefi.h`；项目补丁已保留该文件内容，解决大小写不敏感文件系统上的 UEFI 头文件冲突。

完成这些准备后，`scripts/local/build-round.sh <name>` 会依次编 XNU、压缩内核、建 ESP、编固件、恢复 Meizu boot header。脚本从仓库位置推导路径，可用 `HAKIOS_ROOT`、`EDK_ROOT`、`MEIZU_OUT_DIR`、`INITRD_FILE`、`TOOLS_ROOT`、`ACPICA_ROOT`、`JOBS` 环境变量覆盖默认值。它只生成工作目录中的镜像，不刷机。
