# 魅族 15（M8810 / SDM660）跑 XNU —— 交接记录（2026-12-13 终版）

合并两份并行记录：
- `docs/HANDOFF-20261213.md`（本会话：XNU 侧 SDCC1 逐寄存器实测）
- `outputs/HANDOFF-DEEPSEEK-20261213.md` + `outputs/魅族15-eMMC-接续记录.md`（固件侧 Block I/O 读块成功）

---

## 1. 目标

在魅族 15（M8810，SDM660 / Kryo 260，4 GB，eMMC 116 GiB）上运行 Apple 开源的
XNU（`xnu-8796.121.2`，iOS 16.7.16 / `20H392` 的内核基线），逼近 iPhone10,2 + iOS 16 的运行环境。

| 层级 | 内容 | 状态 |
|---|---|---|
| L1 | 内核自举、建 VM、起第一个内核线程 | ✅ 2026-11-22（探针 117） |
| L1.5 | `kernel_bootstrap_thread()` 走完、进 `bsd_init()` | ✅ 2026-11-23（探针 139） |
| L2 | 根卷 + launchd + SpringBoard | ⬜ **当前主战场** |
| L3 | 显示 / 触摸 / GPU / 音频 / Wi-Fi / 蜂窝 | ⬜ 未开始 |

L2 前置 = eMMC 可读。所有工作围绕 `0xc0c4000.sdhci`（SDCC1）。

---

## 2. 今天已经证实的硬事实

### 2.1 固件侧：eMMC 读块**成功**（基线）

镜像 `boot-meizu15-emmc-screen-581-20261213.img`
（SHA-256 `7dd6d0812d95bc06c855116c2d50e747c697b2773823003b419c69e36d0a8404`）

真机照片 `[local photo]`：

```
matches 1        （61 个句柄中唯一容量匹配）
last LBA 244277247，扇区 512 B，要求 4 字节对齐
MBR 1  GPT 1     result Success
LBA0 CRC32 = A22AB8BA      LBA1 CRC32 = 1337DF93
```

**结论：硬件通路、卡、Block I/O 栈都正常。这张 CRC 表是后面 XNU 读块的对照标准。**
重建脚本：`scripts/local/build-emmc-uefi-screen.sh`。

### 2.2 XNU 侧：SDCC1 寄存器实测（本会话）

稳定基线镜像 `578-delay2`
（SHA-256 `caafe3c96ecdfd4af7456de416249529d094c15bdba0dd304889ec917be671fb`）：

```
ret 1 reason 0 cp 300647809024   →  0x46_00018000
```

| 项 | 实测 | 说明 |
|---|---|---|
| `Present State (0x24)` | `0x01F800F0` | CMD/DAT inhibit 全 0，控制器空闲 |
| `Version (0x00)` | `0` | 该 SoC 版本寄存器不在标准偏移 |
| `CORE_MCI_VERSION (0x318)` | `0x1000006B` | vendor 寄存器组活着 |
| `CORE_MCI_STATUS (0x324)` | `0x00007800` | — |
| `GCC AHB CBCR (0x16008)` | `0x20008001` | bit0 CLK_ENABLE=1，AHB 时钟已开 |
| `GCC CFG_RCGR (0x1602C)` | `0` → 写 `0x2017` 读回 `0x72` | SRC_SEL=XO、DIV=18，可写 |
| `GCC RCG_N (0x16034)` | 写 `0xFC` 读回 `0xF2` | 部分位硬件修正 |
| `Power Control (0x29)` | `0x0B` → 写 `0x0F` 成功 | 写通道通 |
| `Clock Control (0x2C)` | `0x46` | stable + SD Clock Enable + div `0x40` |
| `CMD0` | `int_status bit0 = 1` | **命令真正发出并完成** |
| `CMD1` | `int_status = 0x18000` | bit16 CMD Timeout，卡不应答 |

### 2.3 卡的真实参数（Android 侧 root 读取）

```
mmc0: new HS400 MMC card at address 0001
mmcblk0: mmc0:0001 DV6DMB 116 GiB
actual clock 192000000 Hz    vdd 1.65–1.95 V（1.8 V）
CMDQ depth 16，64-bit ADMA
DTS: vdd_supply = rpm-regulator-ldob4 (2950 mV / 570 mA)
     io_supply  = rpm-regulator-ldoa8 (1800 mV, always-on)
```

### 2.4 决定性证据：卡在固件阶段就已初始化

把 Qualcomm 的 SDCC 栈（`DALSys/ClockDxe/SPMI/DALTLMM/SdccDxe`）打进 FV 后真机打印：

```
ASSERT_EFI_ERROR (Status = Already started)
DXE_ASSERT!: [SdccDxe] SdccDxe.c (2455): !EFI_ERROR (Status)
```

→ **eMMC 已被 bootloader 初始化过**。所以「XNU 从零初始化 SDCC1」这个前提是错的：
正确方向是「继承固件状态，直接做数据面读块」。

### 2.5 XNU 侧 PIO 读块：已构建，未验收

镜像 `boot-meizu15-emmc-pio-580-20261213.img`
（SHA-256 `563a633e5b380533e7af3a91e1330aa6042290f19c451f273bdc10e159b9ba27`）

- 挂在 `bsd_autoconf`（`loader_checkpoint(175)` 之后），代码在
  `kernel/storage/emmc/meizu_emmc_inherited.inc` 与 `emmc_pio.c`
- 不发 CMD0/CMD16，不碰 TLMM/RPM/时钟/电压；检查继承的 power/clock/空闲状态后直接 CMD17
- 真机启动成功，面板显示 `checkpoint requested 580`，但**照片里没有 `ret … cp …`**
  → 是否到达 `bsd_autoconf`、是否发过 CMD17 仍未知
- 面板编码约定：`cp` 高半字 `58000000` = LBA0 完成 + 低半字 `000055AA` = MBR 签名；
  `58010000` + `47505421` = 两块成功且 GPT 匹配；`5800FF00` = MMIO 映射失败

---

## 3. 放弃的方案（12 条，别再重复踩）

| # | 方案 | 原因 |
|---|---|---|
| 1 | 用 `last cp` 递增延长等待拿 577 结果 | 577 调用点在 `bsd_autoconf`，`526/127` 是别的打点覆盖，延长无意义 |
| 2 | 探针前移到 `machine_startup`（checkpoint 74） | 太早，异常向量未建，一碰 IO 就死 |
| 3 | `loader_probe_values` 的 `v` 行 / `kprintf` / 日志尾巴做输出 | `initialize_screen` 之后 stub 画不全，只有 `cp` 行稳定 |
| 4 | 读/写 `CORE_VENDOR_SPEC (0x20C)` | 读或写都会复位（多次复现） |
| 5 | 轮询循环里读 `RESPONSE0 (0x10)` | 命令未落定读响应 → 复位 |
| 6 | 换分频 `0x10/0x20/0x80`、一次启动跑两轮命令 | 只有 `div=0x40` + 单周期能返回 |
| 7 | Power Control 改 1.8 V（`0x0B`） | 复位；`0x0F` 是唯一能返回的档位 |
| 8 | 内核侧访问 TLMM（`0x399A000`、逐 pin ctl `0x3973000`） | 读就异常或挂死（内核与 UEFI 都读不到该页） |
| 9 | Android 侧 dump 寄存器（`/dev/mem`、`regmap/address`、`registers`、`clk_summary`） | `/dev/mem` 不存在；`regmap/address` 被 SELinux 拦；顺序读 MMIO 直接超时 |
| 10 | 把 Qualcomm SDCC 栈打进 FV 再初始化一次 | `SdccDxe` 断言 `Already started`，卡死 |
| 11 | 裸发 CMD16/CMD17（不配 Transfer Mode/ADMA） | 复位：数据路径没配置就发数据命令 |
| 12 | 用 RPM/GLINK 开 LDO4 | RPM 交互是本移植最早挂死点（577f/577h 历史结论） |

---

## 4. 下一步（按顺序，带判据）

### 第一步：证明 580 的调用点与返回通道（最高优先）

做一个**不访问 MMIO** 的镜像：在 `bsd_autoconf` 入口就让 `cp` 报一个固定标记。

- 看到标记 → 调用点通，问题在 SDCC1/mac 状态
- 看不到 → 调用点没到（或槽位不匹配），与 580 的 PIO 代码无关

照片里 `CP req 244`（= 580 的十六进制）与 `slot2 244004000` 属复合串，不能据此断定槽位读错；
可对照 `DarwinBoot.c` 的 `Slot[2] = Checkpoint` 与 XNU 侧实际读取，或单独打印读值。
历史 `578-early` 到过 577，可作代码/镜像对照。

### 第二步：固件与 XNU 两侧的 SDCC1 状态快照对比

同一组寄存器（`Present State 0x24`、`Clock Control 0x2C`、`Power Control 0x29`）
在 581 里（`ExitBootServices` 之前）打一次，XNU 侧再打一次，比对：

- 两侧一致且空闲 → 直接进 PIO 读块
- XNU 侧变 inactive/busy → 先定位是谁改的（很可能就是先前那批实验留下的状态）

### 第三步：跑 580 PIO，对照 CRC

- LBA0 读到 `0xAA55`（MBR）后读 LBA1；两块 CRC32 必须等于
  `A22AB8BA` / `1337DF93`
- 一致 → 数据面通；不一致 → 逐字节比对，先看 offset 0 与 GPT 头

### 第四步：接块设备层

只读块设备提供者接入 XNU → 读完整 GPT → 挂根卷 → launchd → SpringBoard（逐项真机验收）。

---

## 5. 可复现镜像

| 镜像 | SHA-256 | 说明 |
|---|---|---|
| `out/boot-meizu15-578-delay2.img` | `caafe3c96ecdfd4af7456de416249529d094c15bdba0dd304889ec917be671fb` | **XNU 稳定基线**（power 0x0F + div 0x40 + CMD0/CMD1） |
| `578-early` | `bb2a8fb6049fd1283aa57ecee83752515404c08a474ee97d776a9b9e78e66622` | 证明 577 调用点可达 |
| `579-sdcc2` | `b91ac47266ac35bb2fe3e087f75ae071258ca651aebe6f413822c98ed6ed062d` | 厂商栈进 FV（会断言，仅作证据） |
| `579-cmd17` | `80594266a628a50a9f3ebc9cbdf9df118472775ce129eab552b9696ec2a2ff67` | 裸 CMD16/17（会复位） |
| `581`（固件块读） | `7dd6d0812d95bc06c855116c2d50e747c697b2773823003b419c69e36d0a8404` | **eMMC 读块成功基线** |
| `580`（XNU PIO） | `563a633e5b380533e7af3a91e1330aa6042290f19c451f273bdc10e159b9ba27` | 已构建，未验收 |

任何新实验前**先刷 `578-delay2` 确认设备与链路正常**。

---

## 6. 本机路径与构建

- 项目：`[LOCAL_PATH]`
- XNU 树：`[LOCAL_PATH]`
- EDK2：`[LOCAL_PATH]`
- 构建：`scripts/local/build-round.sh <tag>`（暖构建 55–70 s）
- 刷机：`scripts/local/flash-once.sh <img>`（**只 `fastboot boot`**，绝不 flash/erase/写分区）
- 581 固件块读：`scripts/local/build-emmc-uefi-screen.sh`
- 580 PIO 注入：`scripts/local/install-emmc-pio.py`

### 本地链的六处修补（重建失败先看这里）

1. 守卫脚本锚点容忍（本地树是 handoff 演进版，不是 577f）
2. 30 个 `kernel/storage/emmc/*` + `files.arm64` 里的 11 个条目
3. `loader_return.c` helper 块去重（`loader_probe_values` `[17]` vs `[6]`）
4. `kernel/sdm660/sdm660_irq_config.h` 复制到 `osfmk/arm64/`
5. `make-esp.sh`：根目录放 launcher，`startup.nsh` 用 `printf '%s\r\n'`
6. **EDK2 增量构建会复用旧 `Meizu15Launcher.efi`**：改 launcher 参数前必须删
   `workspace/Build/meizu15/RELEASE_CLANG38/AARCH64/Platform/Meizu/sdm660/Meizu15Launcher`

---

## 7. 操作纪律

- 设备序列号 `REDACTED_DEVICE_ID`；只用 `fastboot -s REDACTED_DEVICE_ID boot <img>`
- 每轮**必须留一张最终画面**；`OKAY` 不能代替屏幕结果
- 面板只显示有限文本，`cp` 是唯一稳定回传通道
- 进程终止后绝不复用同一镜像
- 禁止写手机分区、禁止改动本机 EFI
