# 魅族 15 XNU 与 eMMC 移植交接

2026 年 12 月 13 日。可接手。已在真机复现 UEFI 从内置 eMMC 读块。当前排查点是引导交接后，XNU 是否到达读块探针，以及当时 SDCC1 的状态。XNU 直接读块、块设备接入、根卷挂载、launchd 和 SpringBoard 均未验收。保持以上原目标。

## 真机证据

| 镜像 | 已验证结果 | 仍未知 |
| --- | --- | --- |
| 581，UEFI Block I/O | 找到 61 个句柄，唯一容量匹配的磁盘末尾 LBA 为 244277247，扇区 512 字节，接口要求 4 字节对齐。LBA 0 和 1 读成功，`MBR 1 GPT 1`，CRC32 分别为 `A22AB8BA` 和 `1337DF93`。 | 尚未核验完整 GPT 分区表和任何文件系统。 |
| 580，XNU PIO | Fastboot 启动成功。面板显示正确的内核长度 `4395367 -> 17482976`、`checkpoint requested 580` 和 `-v loader_return_after=900 checkpoint=580 rd=md0`，随后画出引导交接标记。之后 ADB 再次识别到原手机。 | 照片没有 `ret … cp …`，无法判断是否到达 `bsd_autoconf`、是否发过 CMD17，也不能据此定性为 SDHCI 超时。Android 再次上线的原因未知。 |

原照片在 `[LOCAL_PATH]`。581 对应 `[local photo]`，580 对应 `[local photo]`。更早的 `[local photo]` 只拍到旧探针镜像的 UEFI 菜单。581 在菜单前运行并保留结果，复现使用这一版。

## 本机路径

- 当前项目为 `[LOCAL_PATH]`。原交接为项目下 `docs/HANDOFF-20261213.md`。用户最早给出的 `default-workspace/docs` 路径没有该文件。当前项目工作树有已有未提交改动。
- 实际 XNU 树为 `[LOCAL_PATH]`。同一 `ji/work` 下有 `edk2-msm` 和 `android-platform-tools/platform-tools`。
- 同目录的接续记录包含 580 面板编码。构建日志在本交付目录上一级的 `work/emmc-build/pio.daapA8/kernel.log`、`pio-package.FndbDP/` 和 `screen.I52nZS/`。

| 同目录镜像 | SHA-256 |
| --- | --- |
| `boot-meizu15-emmc-screen-581-20261213.img` | `7dd6d0812d95bc06c855116c2d50e747c697b2773823003b419c69e36d0a8404` |
| `boot-meizu15-emmc-pio-580-20261213.img` | `563a633e5b380533e7af3a91e1330aa6042290f19c451f273bdc10e159b9ba27` |

## 代码和构建

- 项目内 `scripts/local/build-emmc-uefi-screen.sh` 可重建 581。它在 UEFI 连接设备后调用与 `Meizu15Launcher.c` 相同的 Block I/O 探针，打印后保留屏幕。不会进入 XNU。构建时对 EDK2 文件的临时替换已经恢复。
- 项目内 `scripts/local/install-emmc-pio.py` 将 580 挂到本地 XNU 的 `bsd_autoconf`，位置在 `loader_checkpoint(175)` 之后。代码在 `kernel/storage/emmc/meizu_emmc_inherited.inc` 和 `emmc_pio.c`。580 检查继承的电源、时钟与空闲状态，掩住轮询相关中断的外部信号，设置 PIO，采用 CMD17 读块，先等缓冲区并取数据再等传输完成。不发送 CMD0 或 CMD16，不改 TLMM、RPM、时钟及电压设置。
- 580 独立打包时从活跃的 EDK2 `DarwinBoot.c` 临时移除了前一轮的 TLMM 写入和裸 SDHCI 寄存器探测，保留面板返回诊断，打包后恢复原文件。镜像内启动器请求 580。XNU 内核实际编译、链接和 strip，确认含 `_meizu_emmc_inherited_probe` 与 `_emmc_pio_read_inherited`；整套构建仍有 IOKit 等符号表错误。重建时检查本轮时间戳、这两个符号以及镜像内启动器和内核，避免误用旧产物。
- `kernel/storage/emmc/tests/inherited_pio.c` 与 `tests/cmd1_argument.c` 分别和 `emmc_pio.c`、`emmc_sdcc1_cmd.c` 编译。已用 Clang 的 ASan、UBSan 通过。旧 CMD0/CMD1 参数地址已从 `0x00` 改为 `0x08`，本地 XNU 白名单和仓库模板也已同步。最后的白名单同步晚于 580 打包，不影响该镜像使用的 PIO 路径。旧初始化路径没有因此获得真机验收。

## 接手后的第一轮

1. **先证明调用点和返回通道。** 基于 580 做一个不访问 MMIO 的镜像。在 `bsd_autoconf` 入口，先让能够在面板看到的返回字段报告固定标记。将没有命中入口、请求值未匹配、返回失败这三种情况分开。照片里的 `CP req 244` 是十六进制的 580。可见行有叠字，不能从 `slot2 244004000` 这串复合文字断定内核读到了错误的槽值。可以对照 `DarwinBoot.c` 的 `Slot[2] = Checkpoint` 与 XNU 中的实际读取，或单独打印读值。历史测试的 `578-early` 已到过 577，可作为代码与镜像对照。
2. 入口和回传验收后，在同一调用点先只读 SDCC1 的 `Present State`、`Clock Control`、`Power Control`，通过面板回传。用 581 这个成功基线做固件侧同一份快照，再比较 `ExitBootServices` 前后。若 580 返回 inactive 或 busy，先定位状态变化。避免重新引入已经多次导致复位的未验证访问。
3. 控制器状态满足条件后才跑 580 PIO。记录每块 CRC32，与 581 的两个 CRC 对照。然后读取并验证完整 GPT，再把只读提供者接到 XNU 块设备层。根卷和用户空间启动另设真机验收。

手机序列号 `REDACTED_DEVICE_ID`。镜像只用 `fastboot -s REDACTED_DEVICE_ID boot <img>` 临时启动。Android 处于 ADB 可控状态时，可在用户授权下用 `adb -s REDACTED_DEVICE_ID reboot bootloader` 切换。每轮保留一张最终画面，命令返回 OKAY 不能代替屏幕结果。禁止 flash、erase、写手机分区和改动本机 EFI。交接文档本身不授予任何设备操作权限。
