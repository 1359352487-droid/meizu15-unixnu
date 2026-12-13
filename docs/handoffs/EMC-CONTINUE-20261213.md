# 魅族 15 eMMC 接续记录

目标是在真机上从 XNU 读取这块 eMMC，随后验证分区和根卷。2026 年 12 月 13 日的测试使用独立镜像，只用 `fastboot boot`，禁止 flash、erase 和分区写入。电脑的 EFI 保持原样。

## 固件读块真机结果

`boot-meizu15-emmc-blockio-20261213.img` 已通过 Fastboot 启动。用户照片 `[local photo]` 显示进入 UEFI 主菜单，未记录到 `EMMC:` 行。新镜像 `boot-meizu15-emmc-screen-581-20261213.img` 在主菜单前直接运行同一个 Block I/O 探针并保留结果。581 的 SHA-256 为 `7dd6d0812d95bc06c855116c2d50e747c697b2773823003b419c69e36d0a8404`。

用户照片 `[local photo]` 证明 581 通过 UEFI Block I/O 成功读取内置 eMMC 的 LBA 0 和 1。磁盘末尾 LBA 为 244277247，扇区为 512 字节，共 61 个句柄，唯一匹配。面板显示 `MBR 1 GPT 1` 和 `result Success`。两块的 CRC32 分别为 `A22AB8BA` 和 `1337DF93`。这验证了固件阶段块读取，XNU 接手后的读取仍需单独验收。

- `matches 1` 且 `MBR 1 GPT 1` 表示固件块接口成功读到预期签名。保存 CRC 用于比对。
- `matches 0` 表示当前 UEFI 环境未发现符合条件的块设备。仍需查看 SDCC1 的实际状态。
- 若停在 `reading LBA 0-1`，记录最后一行与是否重启。固件驱动可能没有从读调用返回。

镜像 SHA-256 为 `6ffe25795e0d8d1cda20d67939079780affdcdae2a52057d2fcf858d460ed9e4`。

## 下一轮已构建的内核镜像

`boot-meizu15-emmc-pio-580-20261213.img` 装入 checkpoint 580，在 `bsd_autoconf` 走继承固件状态的 SDHCI PIO 路径。它不发 CMD0 或 CMD16，不接触先前实验的 TLMM、RPM、时钟和电压设置。仅在检测到控制器空闲且电源和时钟就绪时尝试 CMD17。LBA 0 读到 MBR 签名后才读 LBA 1。

镜像 SHA-256 为 `563a633e5b380533e7af3a91e1330aa6042290f19c451f273bdc10e159b9ba27`。本地寄存器模拟测试已通过。XNU 内核完成链接，整套 XNU 构建另有 IOKit 等符号表错误。已核对内核符号、镜像中的启动器和内核内容，尚未真机运行 580。

把面板的十进制 `cp` 转为 16 位十六进制。上半字 `58000000` 表示 LBA 0 完成，低半字 `000055AA` 表示 MBR 签名。上半字 `58010000` 与低半字 `47505421` 表示两块均成功且 GPT 签名匹配。上半字第 8 到 15 位为错误码的绝对值，最低字节给出命令、缓冲区或数据完成阶段。错误时低半字给出 SDHCI 中断状态。`5800FF00` 表示 MMIO 映射失败。

以上只证明诊断与首块读验证。接入内核块设备、挂载根卷、启动 launchd 和 SpringBoard 仍未完成。
