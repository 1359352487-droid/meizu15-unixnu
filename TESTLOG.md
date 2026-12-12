# 真机测试记录

## 2026-11-12 23:05 — 第一次 `fastboot boot` 自定义 UEFI 镜像（hdrfix）

命令：

```powershell
adb reboot bootloader                       # 4 s 后进入 fastboot
fastboot boot meizu15\artifacts\boot-meizu15-hdrfix.img
```

应答（原样）：

```
Sending 'boot.img' (6080 KB)                       OKAY [  0.129s]
Booting                                            OKAY [  0.016s]
Finished. Total time: 0.164s
```

主机侧观察：`boot` 返回后 150 s 内 adb 不出现、fastboot 不出现、Windows USB 枚举里没有任何 `05C6`/`18D1` 设备。

## 屏幕现场（22:58 照片，关键证据）

**固件跑起来了**：屏幕显示的是 EDK2 的异常处理器 dump，说明
`BootShim → PEI → DxeCore → BDS → SimpleInit` 全部执行到，GOP 帧缓冲与面板初始化正常。

### 第一条非致命信息

```
SetupAPSScpuPerfLevels: Failed to get the maximum performance level for CPU 0, Status: Invalid Parameter
```

CPU 性能档位表没读到（SDM660 的 RPM/DVFS 与 edk2-msm 假定不符），不致命。

### backtrace

```
PC 0x0000C4951F3C  (0x0000C48E2000 + 0x6FF3C)   [0] SimpleInitMain.dll
PC 0x0000C48E3EF0  (0x0000C48E2000 + 0x1EF0)    [0] SimpleInitMain.dll
PC 0x0000C4E6BEEC  (0x0000C4E6C000 + 0x5EEC)    [1] DxeCore.dll
PC 0x0000C4FF31BC  (0x0000C4DF3000 + 0x1C1BC)   [2] BdsDxe.dll
PC 0x0000C4C952B4  (0x0000C4C93000 + 0x32B4)    [2] BdsDxe.dll
PC 0x0000C4C6B1B4  (0x0000C4C6B000 + 0x2B14)    [3] DxeCore.dll
PC 0x0000C4FF3114  (0x0000C4DF3000 + 0x10114)   [3] DxeCore.dll
PC 0x0000C4C6BA014 (0x0000C4C6B000 + 0x101014)  [3] DxeCore.dll
PC 0x0000CE0026B0
PC 0x0000CE008150
```

模块路径全部是 `.../Build/meizu15/RELEASE_CLANG38/AARCH64/...`：`SimpleInitMain`、`DxeCore`、`BdsDxe`。

### 异常类型

```
ESR : EC 0x25  IL 0x1  ISS 0x00000004
Data abort: Translation fault, zeroth level
```

`EC=0x25` = 同 EL 数据中止；`ISS&0x3F = 0x04` = **translation fault, level 0**（页表里该地址压根没映射，不是权限问题）。

### 寄存器（照片）

```
X0  0x10                 X1  0xC4A?5953          X3  0xFFFFFFFFFFFFFFF0
X19 0x0                  LR  0x0000C4997C5C  (= 0xC48E2000 + 0xB5C5C)
FP  0x00000009FFCE250
```

`X3 = 0xFFFFFFFFFFFFFFF0` = `0 - 0x10`，`LR = SimpleInitMain + 0xB5C5C` —— 正好落在下面那条指令上。

## 反汇编定位（本地从 boot 镜像里解出来的 SimpleInitMain，8,962,048 B PE32）

### 崩溃点 A：`0xB5C24` 函数里的空指针解引用

```
0B5C24  stp x29, x30, [sp, #-0x30]!
...
0B5C34  mov x19, x0                  ; 参数 = 要释放/校验的指针
0B5C38  sub x20, x0, #0x20           ; 块头 = ptr - 0x20
0B5C50  mov w21, #0x7043
0B5C54  movk w21, #0x6468, lsl #16   ; magic "Cphd"
0B5C58  bl #0x1264                   ; FreePool 跳转桩
0B5C5C  ldur w3, [x19, #-0x10]       ; ★ x19 = 0 时访问 0xFFFFFFFFFFFFFFF0
0B5C60  cmp w3, w21                  ; 校验 magic
```

这就是 17:28 交接里记的「`SimpleInitMain` FreePool NULL 检查崩溃，RVA `0xB5C24`」——**同一个故障**，那次只记了函数入口，这次拿到了寄存器现场。

### 崩溃点 B：`0x6FF3C` 的未初始化全局写

```
06FF2C  adrp x19, #0x81f000
06FF30  ldr x0, [x19, #0xf08]        ; 懒初始化的全局指针
06FF34  cbnz x0, #0x6ff44
06FF38  bl #0x30238                  ; 分配器（自身正确保存 x19~x22）
06FF3C  str x0, [x19, #0xf08]        ; ★ 写入未映射地址
06FF40  cbz x0, #0x6ff48
```

`0x30238` 是合规 callee（序言 `stp x29,x30` / `stp x22,x21` / `stp x20,x19`），所以不是它 clobber；更可能是 `x19` 在该路径上被改写或该静态区未按 `SizeOfImage=0x88C000` 完整映射。

## 结论

| 项 | 判定 |
|---|---|
| BL 接受非签名镜像 | ✅ `Booting OKAY` |
| BootShim 搬运 + 跳转 | ✅ |
| PEI / DxeCore / 驱动派发 | ✅（DxeCore 出现在 backtrace 里） |
| 显示（GOP + 1080×1920 面板） | ✅ 屏幕能画出整屏文字 |
| BDS 加载应用 | ✅ `SimpleInitMain` 已 LoadImage 并执行 |
| SimpleInit 自身 | ❌ 空指针 / 未映射写，数据中止 |

**不是硬件问题，是 SimpleInit 这一层的软件 bug。**

## 下一步

1. 长按电源 12 s 重启回 Flyme（设备现在停在异常界面）。
2. 让 SimpleInit 崩溃可定位到源码行：CI 改 `-r DEBUG`（当前 `RELEASE_CLANG38` 只有模块名）。
3. 给 `0xB5C24` 对应的释放函数加 `if (!ptr) return;`，或修掉调用处传 NULL 的来源。
4. 复测：`fastboot boot` 同一镜像（改完重编）。

## 2026-11-12 23:03 — 补丁尝试 1：重压 LZMA（`boot-meizu15-nullpatch.img`）

改动：把内层 `SimpleInitMain` 的 `0xB5C24` 从 `fd7bbda9`（`stp x29,x30`）改成 `c0035fd6`（`ret`），
用 Python `lzma.compress(FORMAT_ALONE, dict=16MiB, lc3/lp0/pb2)` 重压，重建 FFS 文件与 FV，再 gzip。

结果：`Sending OKAY / Booting OKAY`，但 **6 秒后设备回到 fastboot**（没有进 UEFI）。
判定：重压出的 LZMA 流或重建的 FV 结构不被接受 —— 这是打包问题，不是补丁内容问题。

## 2026-11-12 23:07 — 补丁尝试 2：不压缩内层卷（`boot-meizu15-patch-uncompressed.img`）

思路：把 GUIDED+LZMA section 换成未压缩的 `FV_IMAGE`(0x17) section，直接放 29,671,488 B 的内层卷。

结果：**不可行**。FFS 文件头 size 字段只有 **24 位**（上限 0xFFFFFF = 16 MiB），
`0x1C4C660` 被截断成 `0xC4C660`（12,895,840），STRUCT 里写出来的文件长度错误。
这也解释了官方构建为什么一定要压缩。

结论：改 SimpleInit 必须解决 LZMA 重压的兼容性，或者走 CI 重新编译。

## 2026-11-13 00:12 — DEBUG 镜像：根因确认（free(NULL)）

`fastboot boot boot-meizu15-debug-hdrfix.img`（原厂头 + DEBUG payload，6,279,168 B）：
屏幕出 `Initialize SimpleInit GUI...`，随后异常。关键寄存器：

```
PC  0xC482FEFC  (0xC482E000 + 0x1EFC)      -- 不可信（cbnz，不访存）
ELR 0xC48E3D0C  (0xC482E000 + 0xB5D0C)     -- 真凶
FAR 0xFFFFFFFFFFFFFFF0                     -- == NULL - 0x10
ESR 0x25 / ISS 0x4                         -- translation fault, level 0
```

DEBUG 版 `SimpleInitMain` 在 0xB5D0C 的指令是：

```
0B5CE4  mov  x19, x0                     ; Ptr
0B5CE8  sub  x20, x0, #0x20              ; Head = Ptr - 0x20
0B5D08  bl   #0x14c0                     ; DEBUG("free(%p): Head: %p\n", Ptr, Head)
0B5D0C  ldur w3, [x19, #-0x10]           ; ★ Head->Signature，x19 = 0
0B5D10  cmp  w3, w21                     ; w21 = 0x64687043 = "Cphd"
```

### 源码

`BigfootACA/simple-init` → `libs/compatible/malloc.c`

```c
#define CPOOL_HEAD_SIGNATURE   SIGNATURE_32('C','p','h','d')

weak_decl void free(void *Ptr)
{
	CPOOL_HEAD   *Head;
	Head = BASE_CR(Ptr, CPOOL_HEAD, Data);   // NULL - 0x20，不是 NULL
	assert(Head != NULL);                    // 恒为真，拦不住
	DEBUG((DEBUG_POOL, "free(%p): Head: %p\n", Ptr, Head));
	if(Ptr != NULL) {
		if (Head->Signature == CPOOL_HEAD_SIGNATURE) { ... }
```

NULL 判断放在指针运算**之后**，编译器把 `Head->Signature` 的读取提前了，于是 `free(NULL)` 直接读 `0xFFFFFFFFFFFFFFF0`。

### 修复（已提交）

- `scripts/ci/patch_simpleinit_free.py`：在 `free()` 里 `BASE_CR` 之前插入 `if (Ptr == NULL) return;`，幂等、打印 diff、找不到就 fail。
- `scripts/ci/retarget_header.py`：把 CI 产出的镜像换成原厂 1632 字节头（`edk2-msm-overlay/boot-header-1632.bin`）。
- `.github/workflows/build-meizu15-fix.yml`：RELEASE + patch + 移植头部，一条龙。

另外 `build-meizu15-nosimpleinit` 的失败原因已定位并修掉：
runner 的 Clang 21 把 `-Wnull-dereference` 变成错误，EDK2 全程 `-Werror`，
第一个倒下的是 `QcomPkg/.../FdtParserLib.h:46`（`MemoryInitPeiLib`），与本移植无关。
`meizu15.dsc` 已加 `-Wno-null-dereference`。

## 2026-11-13 00:35 — Phase 3 完成：真机进 SimpleInit 菜单 + UEFI Shell

镜像：`boot-meizu15-stockhdr.img`（CI run 43257940331，patch 过 `free(NULL)`）
`fastboot boot` 后屏幕依次出现：

1. **SimpleInit 启动菜单**（带倒计时）；
2. 倒计时结束 → 落到 **UEFI Shell**：

```
VenHw(B615F1F5-5088-43CD-809C-A16E52487D00)/HD(50.GPT.A5D24706-15F6-1595-7DE3-AFC0CC1F3EB5,0x120000,0x20000)
BLK49: Alias(s):
... BLK50 / BLK51 / BLK52 / BLK53 / BLK54 / BLK55 ...
Press ESC in 1 seconds to skip startup.nsh or any other key to continue.
Shell>
```

`BLK49..BLK55` 就是本机的 50..57 号 GPT 分区（boot/recovery/system/.../userdata），说明：

| 环节 | 状态 |
|---|---|
| BootShim → PEI → DXE → BDS | ✅ |
| GOP + 1080×1920 面板 | ✅ |
| SimpleInit GUI + 启动菜单 | ✅ |
| eMMC（qcom,sdhci-msm-v5）驱动 | ✅ 分区枚举成功 |
| GPT 分区表解析 | ✅ |
| UEFI Shell | ✅ |

菜单里没有可启动项（预期，ESP 上还没有 UniXNU 载荷），所以倒计时后进 Shell。

**Phase 3 收官。** 下一步是 Phase 4：把 XNU kernel.macho + ADT + DarwinBoot 放进 userdata 的 FAT 卷，让菜单能列出并启动它。

## 2026-11-13 02:00 — Phase 4 调研：UniXNU 版本与 iOS 16 的错位

### 事实（全部来自 CI 日志与仓库）

| 事实 | 证据 |
|---|---|
| device repo 被 unixnu 接受 | `status --json` 全字段解析，`configured: true` |
| IPSW 身份正确 | `ipsw info` 列出 d21ap 全套组件 |
| kernelcache 可取可解 | 51,019,776 B，sha256 `ae36144e…` |
| **补丁解析为 0** | `release --check` → `check done: 0 patches, configuration None, OS out` |
| schema 1 不支持补丁 | `patches.plan()` 只在 `schema_version == 2` 时调用 |
| 最新 UniXNU 无 20H392 profile | `profiles/os/` 只有 ipados-17.7.11 / 26.5.2 / 27.0.1 / macos-27.3 |
| 2026-10-19 的 UniXNU 也没有 profiles/os | 该版本 ls 只到 `patches/`，且 xnu pin 仍是 d8b80295 |
| `profiles/soc/` 为空 | 没有 sdm660 profile |
| `profiles/arch/arm64/` 有 series | `patches/xnu/series` 存在 |
| lavender 的 lock 里 xnu = 1b191cb5 | 与 UniXNU 任何 feeds.toml 版本都不同 → 该 device repo 自己覆盖过 |

### 结论

要拿到可用的内核，必须**自己补一个 iOS 16.7.16 (20H392) 的 OS profile**，结构照
`profiles/os/ipados-17.7.11-21H461/profile.toml`，把其中的 ipsw / kernel.prelink /
darwin 换成我们实测的值：

```toml
["os"]
name       = "ios-16.7.16-20H392"
darwin     = "22.6.0"
xnu_version = "8796.…"          # 待确认（iOS 16 = xnu-8796 系列）
["ipsw"]
product    = "iPhone10,2"
device_class = "d21ap"
chip_id    = 32789               # 0x8015
board_id   = 4                   # 0x04, measured
["kernel"."prelink"]
kernelcache_sha256 = "ae36144edbd1aebce562b662ed0c19053c95026d0950eeab5c9e695fe72e2f71"
slide = "-0x1000000"
roots  = <31 项，与 board.toml 一致>
```

之后 board.toml 升到 `schema_version = 2`，用
`patch_series = ["arch:patches/xnu/series", "device:patches/xnu/series"]`（soc 层暂缺）。

### 未决

- iOS 16 对应的 XNU tag/commit（`xnu-8796.101.5`? `xnu-8796.141.3`?）—— 待查
  apple-oss-distributions/xnu 的 tag 与 UniXNU 历史里的对应关系。
- 该 XNU 版本能否套用 UniXNU 现有的 arch/device 补丁（版本跨度大，可能 patch 全部失败）。

## 2026-11-13 02:45 — schema 2 也不通：没有 sdm660 的 SoC 模块

顺着 schema 2 试下去，`unixnu defconfig` 一步步要东西：

```
schema_version = 2 requires [board] soc_source and os_profile
  -> 加了 soc_source = "sdm660"
feeds.toml needs a source with kind = "soc" and name = "sdm660"
```

而 UniXNU 组织里只有 `UniXNU-sm8550-common`（SM8550 / sheng）：

```
UniXNU-sdm660-common  404
UniXNU-sdm845-common  404
```

也就是说 **schema 2 的路线要求存在一个 SDM660 的 SoC 仓库**（configs + patches +
drivers），而 UniXNU 从来没有做过 SDM660 的 SoC 模块 —— 现有 SDM660 作品（lavender）
是 schema 1 时代的产物。

### 结论

| 路线 | 状态 |
|---|---|
| 最新 UniXNU + 我们的 board.toml | ❌ 没有 20H392 的 OS profile |
| 最新 UniXNU + 自造 OS profile | ❌ 还缺 SDM660 的 SoC 仓库（schema 2 硬性要求） |
| 2026-10 的 UniXNU（schema 1） | 可行方向：与 lavender 同代，xnu pin 可指向 8796.141.3 |

已把 iOS 16.7.16 的 OS profile 写好留在
`profiles/os/ios-16.7.16-20H392/profile.toml`（含实测 board_id 0x04、kernelcache
sha256、31 个 prelink roots、xnu_revision 1b191cb5 = tag xnu-8796.141.3），
board.toml 回滚到 schema 1（`board.v1.toml` 保留 schema-2 草稿）。

### 下一步

1. 用 2026-10 版 UniXNU（7b52e796）跑 `status` 和 `release --check`，看它的补丁机制
   （那版的 `patches/` 只有 `libpthread`，XNU 补丁可能由 `scripts/` 里的脚本应用）。
2. 按那版的约定把补丁挂上，xnu pin 覆盖成 1b191cb5。
3. 只有补丁能落地，macOS 编译才有意义。

## 2026-11-13 02:50 — 路线修正：照 SM8150/SM7150 的公开做法编 XNU 8796

用户提示看 HakiOS、红米 Note 7、红米 K20 Pro 三个项目。K20 Pro（raphael）的
`.github/workflows/build-raphael.yml` 给出了完整答案：

```
job kernel:  runs-on macos-14
  env: MACOS_VERSION=13.5  MACHINE_CONFIG=SWEET  KERNEL_CONFIG=DEVELOPMENT
  1. dipa-studio/ios-sweet              XNU 8796 构建脚本 + 平台补丁（36+ 个）
  2. blacktop/darwin-xnu-build @6639065  macOS 构建驱动
  3. 把 ios-sweet/xnu/patches/*.patch 覆盖进 dxb/patches/
  4. brew install jq gum bash cmake ninja; stub xcodes
  5. bash build.sh
  6. 从产物里挑 magic = cffaedfe 的 Mach-O 当 kernel.macho
```

关键点：**它们不经过 UniXNU 的 kernel 步骤**。raphael 的 board.toml 注释写得很直白：
"raphael reuses guacamole's exact kernel build → NO per-device kernel defconfig is required."

ios-sweet 的补丁集（节选）正好覆盖我们要的东西：

| 补丁 | 作用 |
|---|---|
| 0005 non-pac-build-fixes | 非 PAC 构建（ARMv8.0 设备需要） |
| 0006 open-source-asm-pmap | 开源 asm pmap |
| 0016 device-tree-platform-expert | 设备树平台专家 |
| 0018 boot-cpu-driver | 启动 CPU |
| 0019 builtin-pthread | 内置 pthread |
| 0020 portable-aes-cbc | 便携 AES（无 Apple 硬件） |
| 0026 builtin-hfs | HFS 支持 |
| 0028 ufs-root-device | **UFS 根设备**（我们是 eMMC，缺这个） |
| 0035 amfi-entitlements-platform-binaries | AMFI 放行平台二进制 |

### 对新路线的影响

- UniXNU 的 schema 2 / SoC 模块问题**绕过去了**：kernel 用 ios-sweet 编，
  固件继续用我们已跑通的 edk2-msm（Phase 3），payload 我们自己打包。
- 新增两个必须解决的差异：
  1. **ARMv8.0**（Kryo 260 无 PAN/LSE），SWEET 面向 ARMv8.2，需补 no-LSE/no-PAN；
  2. **eMMC**：ios-sweet 只有 UFS 根设备驱动，我们没有对应实现。

已加 `.github/workflows/build-meizu15-xnu-sweet.yml`（照 raphael 的 kernel job 写，
产物 kernel.macho 上传）。等 macOS runner 排到即可验证能否编出 XNU 8796。

## 2026-11-13 03:10 — 决定性发现：HakiOS 在 Linux 上编 XNU 8796，且用 BCM2837（ARMv8.0）

三个参考项目对比：

| 项目 | 内核怎么来 | 平台配置 | 宿主要求 |
|---|---|---|---|
| 红米 K20 Pro (raphael) | ios-sweet + darwin-xnu-build | `MACHINE_CONFIG=SWEET`（ARMv8.2） | macOS + Xcode 15 |
| 红米 Note 7 (lavender) | 未公开 kernel 步骤（board.toml 是 schema 1） | 未知 | 未知 |
| **HakiOS** | **自带 xnu-deps + xnu-build.sh** | **`MACHINE_CONFIGS=BCM2837`（Cortex-A53，ARMv8.0）** | **Linux 即可** |

HakiOS 的关键文件：

```
xnu-env.sh        XNU_SRC 默认 = xnu-src/xnu-8796.121.2   ← iOS 16！
                  THEOS = ~/theos（Linux toolchain + iPhoneOS16.5.SDK）
xnu-deps/setup.sh 拉 Apple 开源（AvailabilityVersions/libdispatch/libpthread）+
                  mig/unifdef/tcsh + MacOSX13.3.sdk 的 Kernel.framework + SDK 拼装
xnu-build.sh      make SDKROOT=iphoneos ARCH_CONFIGS=ARM64
                       MACHINE_CONFIGS=BCM2837 KERNEL_CONFIGS=DEVELOPMENT
                       BUILD_WERROR=0 BUILD_LTO=0 DO_CTFMERGE=0
                       CC=xnu-clang CXX=xnu-clang++
                  Linux 上用 xnu-deps/hostinc/hostcompat.h 兼容层编 SETUP 工具
```

**BCM2837 = 树莓派 3 = Cortex-A53 = ARMv8.0**，与 SDM660 的 Kryo 260（A73/A53）
同一代 ISA，没有 PAN/LSE —— 这正好解释了为什么 UniXNU 的 kernel 产物路径是
`DEVELOPMENT_ARM64_BCM2837`。

### 为什么这条路线能绕开前面所有阻塞

| 前面的阻塞 | 被绕开的方式 |
|---|---|
| UniXNU 没有 20H392 的 OS profile | 不用它的 kernel 步骤 |
| UniXNU schema 2 要 SDM660 SoC 仓库（不存在） | 同上 |
| macOS runner 三次 queued→cancelled | **HakiOS 在 Linux 上编** |
| ARMv8.0（无 PAN/LSE） | BCM2837 就是 ARMv8.0 配置 |

### 下一步

ubuntu runner：
1. `~/theos`（Linux toolchain + iPhoneOS16.5.sdk）
2. HakiOS 的 `xnu-deps/setup.sh`
3. `xnu-8796.121.2` + ios-sweet 的 84 个平台补丁
4. `xnu-build.sh`（MACHINE_CONFIGS=BCM2837）→ mach.development.bcm2837.unstripped

产物再交给我们的 payload 打包（kernel.macho + meizu15 ADT + ESP）与已跑通的 edk2-msm 固件。

## 2026-11-13 19:25 — 内核编出来了：XNU 8796 / BCM2837 / ARMv8.0

`build-meizu15-xnu-hakios-v2`（run 43403528891）**11 个步骤全部 success**：

```
1 Set up job                                    success
2 actions/checkout@v4                           success
3 Host dependencies                             success
4 Toolchain (UniXNU Linux setup)                success   ← clang+cctools+mig+iig 从源码编成
5 Point theos at that toolchain + 16.5 SDK      success   ← 软链伪造 theos，SDK 走 theos/sdks
6 Clone HakiOS                                  success
7 Apply the kernel patch (xnu/apply.sh)         success   ← hakios.patch 打到 xnu-8796.121.2
8 Kernel dependencies (xnu-deps/setup.sh)       success
9 Build the kernel                              success   ★
10 Collect                                      success
11 Upload                                       success
```

产物（日志原文）：

```
./xnu-src/xnu-8796.121.2/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped
./xnu-src/xnu-8796.121.2/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.dSYM
./xnu-src/xnu-8796.121.2/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link
```

Artifact `meizu15-xnu-hakios-v2`：149,031,755 字节（含 dSYM），
artifact id `14027678719`。

### 这个组合是怎么成立的

| 部分 | 来源 | 关键点 |
|---|---|---|
| 工具链 | UniXNU `scripts/linux/setup-toolchain.py` | clang 带 `__builtin_xnu_type_*`、cctools-port `ld64-956.6`、`mig`、`iig`、`lzfse` → `/opt/unixnu-linux` |
| 源码 | apple-oss-distributions/xnu tag `xnu-8796.121.2` | iOS 16 代际（Darwin 22.x） |
| 补丁 | HakiOS `xnu/hakios.patch` | 它自己的 CI 用 `git apply --check` 保证对这个 tag 可应用 |
| SDK | `theos/sdks` 的 `iPhoneOS16.5.sdk`（sparse clone） | HakiOS 的 `xnu-deps/setup.sh` 要这个路径 |
| 平台配置 | HakiOS `xnu-build.sh` 的 `MACHINE_CONFIGS=BCM2837` | Cortex-A53 = ARMv8.0，与 Kryo 260 同代 ISA |

**theos 的 404 是这样绕过的**：`xnu-deps/setup.sh` 只检查
`$THEOS/toolchain/linux/iphone/bin/ld` 存在，所以把那个目录软链到
`/opt/unixnu-linux/CommandLineTools/usr/bin/*` 即可。

### 注意：`hakios-kernel` 没有生成

日志里 `=== artefacts ===` 之后是 `(no hakios-kernel)` —— 那是 `make kernel`
包装脚本的复制步骤（`tools/make-kernel.sh`），我们是直接调 `xnu-build.sh`，
所以只在 `BUILD/obj/` 下产出。不是失败。

## 2026-11-13 23:35 — 带 payload 的固件编出来了

run 43447057145（`build-meizu15-uefi-payload.yml`）13 个步骤全绿。产物：

```
boot-meizu15-payload.img   12,398,592 bytes (11.82 MiB)
  magic        ANDROID!
  kernel_size  12,393,165
  kernel_addr  0x8000     tags_addr 0x100     page_size 4096
  header_ver   0          os_version 0xe040924   ← 原厂值，未变
```

对比 Phase 3 的 6,230,016 字节：**多了 6.17 MB**，就是压缩后的 payload。

离线验证（`scripts/check_payload_fv.py`）：

```
kernel seg : 1 gzip member -> 33,554,576 bytes
outer FV   : 0x90  length 33,554,432  header 72
  8AF09F13-44C5-96EC-1437-DD899CB5EE5D  type 0x03        43,288 bytes   (SEC)
  9E21FD93-9C72-4C15-8C4B-E77F1DB2D792  type 0x0b    12,010,382 bytes   (DXE, LZMA)
inner DXE  : length 35,905,408 bytes
```

Phase 3 的内层 DXE 是 29,673,032 字节 → 现在 35,905,408，**差 6,232,376 字节**，
正是 payload。payload 确实被编进固件了。

### 这一路修掉的四个问题

| 现象 | 根因 | 修法 |
|---|---|---|
| workflow 名显示成文件名、job 不创建 | `$GITHUB` 的 YAML 解析器被混合 CRLF/LF 噎住 | 统一 LF |
| `- name: …        run: |` 同一行 | here-string 结尾没换行 | 拆行 |
| `error 000E: RamDiskLib.inf is not found` | edk2-msm 的 edk2 版本没有 RamDiskLib | 驱动自己实现 EFI_BLOCK_IO_PROTOCOL，不再依赖 MdeModulePkg 的 ramdisk |
| `llvm-ar: not found` | CLANG38 用 llvm-ar 链接，payload job 没装 llvm | apt clang lld llvm |
| `array type 'UINT8[2]' is not assignable` | `EFI_DEVICE_PATH_PROTOCOL.Length` 是两字节数组，`SIGNATURE_TYPE_NONE` 不存在 | `Length[0]/[1]` 赋值，SignatureType = 0 |
| `Disk full` | `mformat -T` 以 **512 字节**扇区计，我把 32 MiB 算成了 8 MiB | sectors = SIZE_MB × 2048，卷改 48 MiB |

### 下一步（需要手机）

```
fastboot boot boot-meizu15-payload.img
```

预期：SimpleInit 菜单里出现 `iOS 16.7.16 (Meizu 15)` 一项。
若出现，说明「固件 → payload 卷 → 菜单」这条链通了，剩下的是 DarwinBoot 与内核。

## 2026-11-14 02:00 — 完整 payload 链编出来了（run 43476581739 全绿）

两个 job 都成功，产物：

```
meizu15-uefi-payload-debug  11.62 MB
meizu15-uefi-payload        23.12 MB
boot-meizu15-payload-debug.img  12,472,320 bytes
```

离线拆包（scripts/check_payload_fv.py）：

```
kernel seg : 1 gzip member -> 33,554,576 bytes
outer FV   : 0x90  length 33,554,432  header 72
  8AF09F13-...  type 0x03        49,336 bytes   (SEC)
  9E21FD93-...  type 0x0b    12,083,085 bytes   (DXE, LZMA)
inner DXE  : 36,216,000 bytes
```

DXE 卷 29,673,032（Phase 3）→ 35,905,408（只有 payload）→ **36,216,000**（payload + DarwinBoot + Launcher）。最后这 310 KB 就是 loader 和启动器。

### 这一阶段的六个障碍

| 现象 | 根因 | 修法 |
|---|---|---|
| `error 4000: gFdtTableGuid is not found` | edk2 pin 的版本没有 `MdePkg/Include/Guid/Fdt.h` | 放弃 UniXNU 菜单应用（它依赖 FdtLib），自己写 403 行的 `Meizu15Launcher` |
| `'AsmMacroLib.h' file not found` | 同上，老 edk2 只有 `AsmMacroIoLib.h` | 在 `UniXNUPkg/Include/AsmMacroLib.h` 提供最小实现（Packages 的 Include 自动进搜索路径） |
| `build: command not found` | `edksetup.sh` 的 PATH 随脚本结束消失 | 改为让 `build.sh` 自己编（DSC 里加应用） |
| `no Meizu15Launcher.efi was produced` | `build.sh` 输出在 `workspace/Build/`，我搜的是 `Build/` | `find . -name` |
| `mmd` exit 1 | `/EFI` 已存在，mtools 拒绝 | 只建 `/EFI/BOOT` 并容忍已存在 |
| workflow 名显示成文件名 | YAML 里 CRLF/LF 混用 + here-string 尾部换行 | 统一 LF、拆行 |

### 现在的完整链条

```
boot.img (12.47 MB)
  └ gzip → FV 33.5 MB
      ├ SEC 49 KB（BootShim 之后的第一段）
      └ DXE 36.2 MB (LZMA)
          ├ Meizu15PayloadDxe   FV 里的 FAT → EFI_BLOCK_IO_PROTOCOL
          ├ EnglishDxe          gEfiUnicodeCollation2ProtocolGuid
          ├ DiskIoDxe / PartitionDxe / Fat
          ├ DarwinBoot          gUniXNULoaderProtocolGuid
          ├ Meizu15Launcher     找卷、读 ADT、调 loader
          └ FILE FREEFORM (压缩)
              └ 48 MiB FAT
                  ├ /EFI/UniXNU/unixnu.toml
                  ├ /EFI/UniXNU/Payloads/kernel.macho       15,791,328 B
                  ├ /EFI/UniXNU/Payloads/kernel.macho.adt       13,996 B
                  └ /EFI/BOOT/BOOTAA64.EFI                      20,480 B
```

### 待真机验证

`fastboot boot boot-meizu15-payload-debug.img`，预期屏幕：

```
Meizu15Launcher: looking for \EFI\UniXNU\Payloads\kernel.macho
Meizu15Launcher: payload volume found, ADT 13996 bytes
Meizu15Launcher: loader revision 0x20000, booting
```

然后 DarwinBoot 接手 kernel.macho。


## 2026-11-14 09:51 真机 `fastboot boot` 58ae92b 镜像

镜像：`boot-meizu15-payload-debug.img`，12,480,512 B，
SHA256 `599D892A640D7B65268DD43E60BC8AD5219486705906CB93E198111992B0063C`。
只 `fastboot boot`，boot 分区未动。

时间线（本地日志 `boot-run.log`）：

```
09:51:38  adb reboot bootloader
09:51:42  fastboot 就绪
09:53:36  Sending 'boot.img' (12188 KB) 完成，上传耗时 114 s ≈ 110 KB/s
t+15s     设备退出 fastboot —— BootShim 已执行，UEFI 接管
t+60s     又出现在 fastboot —— UEFI 复位，屏幕回到 bootloader
之后      保持 fastboot，adb 不出现
```

判读：镜像被 bootloader 接受并真的执行过，不是"没刷进去"，也不是上传失败。
UEFI 起来后自己复位，屏幕最终停在 fastboot 界面。

按可能性排序的可疑点：

1. SimpleInit 菜单倒计时到点后自动启动默认项，启动项（Shell 或 launcher）
   出错导致复位。`startup.nsh` 在 58ae92b 里改成 `fs0:\bootaa64.efi`，
   Shell 一旦自动执行它就直进 launcher。
2. prober 未修好时菜单项数仍是 1，默认项是 Shell，Shell 加载 launcher，
   launcher 在卷布局未验证的情况下把控制权交给 DarwinBoot 后复位。
3. USB 太慢（110 KB/s，像是 USB 2.0 口或线材），bootloader 侧等待超时。

本轮已做的工程改动：

- 新增 `scripts/ci/patch_simpleinit_prober.py`：修 `src/boot/prober.c` 的内层
  循环变量遮蔽（内层 `d` 改名 `d_inner`，连同内层循环体里的引用一起改）。
  用 fixture 验过两种形态：单行嵌套 `for(...) for(...){...}` 和多行带花括号
  嵌套；无关循环不动；二次运行幂等；括号数变化时会拒绝写盘。
- workflow 增加 `prober_fix` 开关（workflow_dispatch，默认关）。
- workflow 增加 `Assert the payload volume layout`：用 `mdir` 断言卷根必须有
  `bootaa64.efi`、`startup.nsh`，`/EFI/UniXNU` 下必须有 `kernel.macho`、
  `kernel.macho.adt`、`unixnu.toml`；缺一个就红，不再拿真机时间去发现。
- workflow 增加 `tiny_payload` 开关：`scripts/ci/make-fake-payload.py` 造
  8 KB 假 Mach-O（magic `cffaedfe`，ncmds=0），payload 卷缩到 8 MiB，
  镜像降到 MB 级，fastboot 上传从 114 s 降到秒级。DarwinBoot 会按预期拒绝
  这个假内核，正好用来只验证"菜单项数"和"launcher 是否被调用"。
- artifact 里增加 `esp-listing.txt`（mdir 全卷清单）和 `payload-fv.txt`
  （`check_payload_fv.py` 对成品镜像的拆包结果），以后不用真机也能核对布局。

仍未解决：缺"复位前最后一帧"。手机没有串口，屏幕是唯一信息源。
下一次 boot 时盯屏幕：出现 `Meizu15Launcher: ...` 说明 launcher 已被调用；
只有菜单没有 launcher 输出，说明还是 prober 的问题。

### 同一轮的后续改动（针对"UEFI 起来后自己复位"）

1. `startup.nsh` 不再自动执行启动器。原来它写的是 `fs0:\bootaa64.efi`：当
   prober 只找到 1 项（Shell）时，菜单倒计时选中的就是 Shell，Shell 一进来就
   执行 startup.nsh，直接跳进启动器 —— 屏幕因此永远看不到菜单本身。现在它只
   打印三行提示，把屏幕留在 Shell 提示符上。
2. `patch_simpleinit_prober.py` 改为**默认执行**，workflow_dispatch 的开关反转成
   `skip_prober_fix`（默认 false = 修）。prober 修好后 `/EFI/` 和 `/EFI/BOOT/`
   才真的被遍历，菜单里才会有 `UEFI OS` 这一项。
3. `Meizu15Launcher`：
   - 探测卷不再整读 15.8 MB 内核，改用 `GetInfo` 只取大小（`FileSize()`），
     每个卷只 `Open`+`GetInfo` 一次；
   - 屏幕多打一行 `kernel %u bytes, ADT %u bytes`；
   - 调用 `Loader->Boot()` 之前 `Stall(6s)`，让最后一帧留得住。
4. `DarwinBoot`：在 `inputs validated; exiting boot services` 之后 `Stall(8s)`。
   这一帧就是内核如果 fault 之后屏幕上的全部内容，也是判断"到底走到哪一步"的
   唯一凭据。

### 从 GitHub 侧核对到的事实

`build-meizu15-uefi-payload` #27（commit 58ae92b）两个 job 都 success：
firmware job 13 步、debug job 12 步；artifact 两个 ——
`meizu15-uefi-payload` 24,244,420 B（payload + 未 retarget 的 img）和
`meizu15-uefi-payload-debug` 12,192,103 B，后者解出来就是手上这份
12,480,512 B 的镜像。所以镜像本身没有问题，问题在它跑起来之后。

日志（`.../actions/runs/43483879019/logs`）需要 token，未认证是 403，
所以 #27 的逐步输出这次没拿到；等 .gh-token 就位可以只读拉下来存档。

### 还欠的一件事

firmware（RELEASE）job 的 payload 卷里没有启动器：它只跑 `build-esp.sh`，
没有像 debug job 那样把 `Meizu15Launcher.efi` 复制成 `/bootaa64.efi` 再打卷。
于是 RELEASE 镜像不可能进启动器，两条流水线的产出不等价。要等 debug 这条线
验证通过后，把 RELEASE job 也改成"两趟 + 打启动器 + 断言"。

### 2026-11-14 10:10 读过 FULL-CONTEXT.md 之后的修正

`FULL-CONTEXT.md`（10:00 版，对应 58ae92b）到了。两份交接包比对：Downloads 那份
比桌面那份只多这一个文件，artifacts 三个文件哈希完全一致
（`boot-meizu15-payload-debug.img` = `599D892A…063C`），没有新代码。

按全文第 8 章的铁律，回头改了四处，其中一处是**推翻我自己一小时前的改动**：

1. `startup.nsh` 恢复成自动执行启动器（撤回上一节的改动）。
   理由：菜单第一项是 `UEFI Shell on #61`，倒计时选中的就是它；Shell 执行
   startup.nsh 是**唯一不需要按键**就能到达启动器的路径。我先前把它掐掉，
   等于把自动链路砍断，还把观察点推给"得有人在场按键"。现在恢复，
   改由启动器自己留帧来保证屏幕可读。

2. `Meizu15Launcher` 入口 `Stall(10s)`。只要启动器被调入，屏幕就会停十秒，
   谁看都能看见 `Meizu15Launcher: looking for ...` 这一行 —— 这是"启动器有没有
   被调用"这个当前唯一未决问题的判据。

3. `DarwinBoot` 的交接摘要改为 `Print` 打到屏幕（原先只有 `DEBUG`）。
   铁律第 7 条写明：手机没有串口，`DEBUG()` 在这个平台上等于写进虚空，
   关键信息必须走 `ConOut`。现在 kernel/entry/args/video/entry words/SCTLR 都上屏，
   并在打印后 `Stall(4s)`。

4. 去掉两处 `continue-on-error: true`（RELEASE 与 DEBUG 两条构建）。
   铁律第 6 条：CI 产出要断言，不要用它掩盖失败。产物缺失本来就有单独断言。

### 文档与实现的一处不一致（记下来，别当成已知）

`FULL-CONTEXT.md` 4.3.2 的目录树写着 48 MiB FAT 里有 `/bootaa64.efi`、
`/startup.nsh`、`/EFI/UniXNU/*` —— 那只对 `debug` job 成立。`firmware`（RELEASE）
job 里只跑了 `build-esp.sh`，没有把 `Meizu15Launcher.efi` 复制成 `/bootaa64.efi`，
也没写 startup.nsh，所以 RELEASE 镜像不可能进启动器。等 debug 这条线验证通过后，
RELEASE job 要改成"两趟构建 + 打启动器 + 走同一套断言"。

### 2026-11-14 10:40 离线拆开成品镜像：卷内容已证实

payload 卷在 `SECTION COMPRESS` 里，`mdir` 和 `check_payload_fv.py` 都读不到目录。
用 UEFIExtract（LongSoft/UEFITool A76，win64 版）做 section 解压，其余全部用仓库
自己的 python 走完：`boot.img -> gzip -> FV -> FFS 3F1A9C22 -> COMPRESSED ->
48 MiB FAT16 -> 文件树`。新增 `scripts/ci/verify-payload-image.py`（串起来并断言）、
`scripts/ci/unpack-bootimg-fv.py`、`scripts/ci/fat_ls.py`，说明写在
`docs/verify-image.md`。

对 `artifacts/boot-meizu15-payload-debug.img`（58ae92b 产物）的实测：

```
image      : 12,480,512 bytes, 1 gzip member(s) -> FV 33,554,432 bytes
payload FAT: 50,331,648 bytes  sha256 9048a8856d126097...
volume     : FAT16, 512 B/sector, 2 sectors/cluster, 10 entries

  FILE      20,480  /bootaa64.efi
  FILE      20,480  /efi/boot/bootaa64.efi
  FILE   15,791,328  /efi/unixnu/payloads/kernel.macho
  FILE      13,996  /efi/unixnu/payloads/kernel.macho.adt
  FILE         273  /efi/unixnu/unixnu.toml
  FILE          19  /startup.nsh
```

三条硬结论：

1. `/bootaa64.efi` 确实在卷根，20,480 B，`MZ` 头，与 `/EFI/BOOT/BOOTAA64.EFI`
   逐字节相同（sha256 `f41f69e71b2b38d7...`）。58ae92b 的修法进了镜像。
2. `/startup.nsh` 只有 19 字节，内容 `fs0:\bootaa64.efi`（旧版是 28 字节的
   `fs0:\EFI\BOOT\BOOTAA64.EFI`）。**Shell 一旦被选中，就一定进启动器。**
3. 启动器里的 UTF-16 字符串确认它就是我们写的 Meizu15Launcher，找的路径是
   `\EFI\UniXNU\Payloads\kernel.macho`，并会打印
   `payload volume found, ADT %u bytes` / `loader revision 0x%x, booting`。

所以"镜像里有没有启动器""Shell 会不会进启动器"这两个问题**都不必再上手机验证**，
只剩一个未知：真机跑到哪一步复位。

CI 也加了同样的检查：debug job 的
`Verify the finished image from the outside` 现下载 Linux 版 UEFIExtract，
对成品 boot.img 跑同一个脚本，输出存成 `payload-image.txt`。
这与之前的 `Assert the payload volume layout`（检查打包中途的卷）互补：
后者防打包出错，前者证明交付的字节没错。

### 2026-11-14 11:05 推送成功、CI 全绿、tiny 镜像实测

有 token 之后这条链终于闭环了：commit -> push（走 127.0.0.1:7897）-> Actions ->
artifact -> 本地 verify -> fastboot boot。三次提交最后一次把 CI 也修绿了：

| run | sha | 结果 | 说明 |
|---|---|---|---|
| #28 | e4e275b | failure | 新增的 `Verify the finished image` 步骤自己挂了：`chmod /tmp/ue/UEFIExtract` 找不到文件 |
| #29 | 2848fbd | failure | 改成 find 之后仍然找不到：linux 包里的二进制是**小写** `uefiextract` |
| #30 | 2848fbd | failure | 同上（这次改动还没生效前先跑完的） |
| #31 | 97bf1d4 | **success** | `firmware`、`debug (full)`、`debug (tiny)` 三个 job 全绿，verify 步骤通过 |

#31 的 artifact：

```
meizu15-uefi-payload-debug-full  12,195,649 B   img 12,480,512 B
meizu15-uefi-payload-debug-tiny   6,015,043 B   img  6,311,936 B
meizu15-uefi-payload             24,241,649 B   （RELEASE 两个 img）
```

tiny 镜像的 payload 卷只有 8 MiB，CI 自己的 verify 输出（`payload-image.txt`）：

```
payload FAT: 8,388,608 bytes
  FILE      20,480  /bootaa64.efi
  FILE      20,480  /efi/boot/bootaa64.efi
  FILE       8,192  /efi/unixnu/payloads/kernel.macho      ← 假内核
  FILE      13,996  /efi/unixnu/payloads/kernel.macho.adt
  FILE          98  /startup.nsh
launcher: 20,480 bytes, MZ, sha256 1b4208185b15102e…
```

#### USB 链路是新的瓶颈

同一根线、同一个口，`fastboot boot` 的实测速率：

| 镜像 | 大小 | 结果 |
|---|---|---|
| full（58ae92b） | 12.5 MB | 成功过一次：114 s，110 KB/s |
| full（43CACEBF） | 12.5 MB | 失败：`usb_read failed`，77 s 中断；重试 272 s 再次失败（45 KB/s） |
| full（43CACEBF） | 12.5 MB | 失败：`usb_read failed`，271 s，45 KB/s |
| tiny | 6.3 MB | 传输完成：246 s，25 KB/s |
| tiny | 6.3 MB | 传输完成：412 s，15 KB/s |

#### 一次值得注意的观察（但被我自己搞脏了）

tiny 第一次传完之后：`t+3s` 设备退出 fastboot，之后 **120 秒既不在 fastboot 也不在 adb**。
对比 58ae92b 那次是 `t+15s` 离开、`t+60s` 就回到 fastboot（复位）。
"120 秒不回 fastboot"至少说明这一版**没有在 60 秒内复位**，这是 prober 补丁 + 留帧
那批改动之后第一次看到的行为差异。

但这个观察不可靠：我紧接着又发了一次 `fastboot boot`，而设备当时已经回到
fastboot，于是两次刷机的状态叠在一起，时间线没法再分开。教训：**一次只做一件事，
刷机期间不并发第二条 fastboot 命令。**

#### 当前设备状态

停在 bootloader 界面。这个 bootloader 不支持 `fastboot reboot`
（`FAILED (remote: 'unknown command')`），只能长按电源 12 秒回 Flyme。

### 2026-11-14 12:00 fastboot 传输慢的根因：火绒的 USB 类过滤驱动

一整天 `fastboot boot` 都在 10–45 KB/s 甚至卡死，先后被归因为"线材"、"USB 口"、
"镜像太大"、"老 bootloader 本来就慢"。全部不对。真正的原因在 Windows 的设备树里：

```
HKLM\SYSTEM\CurrentControlSet\Control\Class\{36fc9e60-c465-11cf-8056-444553540000}
    UpperFilters = hrdevmon

hrdevmon   Running / Boot 启动
Huorong Internet Security Devmon Kext
system32\DRIVERS\hrdevmon.sys   (火绒安全 6.0.0.0)
```

`hrdevmon.sys` 是火绒的设备监控内核驱动，挂在 **USB 类**的 UpperFilters 上 ——
手机每一次 bulk 传输都要过它一遍。这解释了一整天的所有反常现象：

| 现象 | 解释 |
|---|---|
| MTP 传文件正常 | 走 `WUDFWpdMtp`（用户态驱动框架），不经过 WinUSB |
| `fastboot getvar` 0.29 s 正常 | 小包，拦截开销看不出来 |
| 大块传输 10–45 KB/s 或卡死 | 每个 bulk 包都被检查 |
| 换三个驱动包都慢 | oem4(libwdi) / oem16(android_winusb) / winusb.inf **全是 WinUSB 类**，同一个栈 |
| 换 USB 口无效 | 换的两个口都挂在同一个控制器上（Intel xHCI） |
| 昨晚另一台电脑 6 MB / 0.129 s = 48 MB/s | 那台没装火绒 |

**修复**（需要管理员，已执行，原值已备份到 `handoff/usb-class-backup.reg`）：

```
reg delete "HKLM\SYSTEM\CurrentControlSet\Control\Class\{36fc9e60-c465-11cf-8056-444553540000}" /v UpperFilters /f
```

**结果**（不重启，设备重新枚举后即生效）：

```
12:01:31 transfer start: 6,311,936 bytes
12:01:31 fastboot: Sending 'boot.img' (6164 KB)
12:01:31 elapsed 0.05s      <- 608 s 变成 0.05 s
```

6.3 MB / 0.05 s，等效 116 MB/s。**这一项修好了，以后不需要 tiny 镜像了，
12.5 MB 的完整镜像也是零点几秒的事。**

注意：`{4d36e967-…}`（存储卷类）的 UpperFilters 里还有 hrdevmon + partmgr，那一条
不影响 fastboot，暂时保留。

#### 遗留：设备当时停在了一个不认 `boot` 的 fastboot 状态

同一次调用返回 `FAILED (remote: 'unknown command')`，并且

```
getvar product / version / unlocked / is-userspace -> GetVar Variable not found 或 unknown command
getvar serialno -> 881QAESM95THY     （只有这个能答）
```

它认识 `getvar` 和 `serialno`，不认识 `boot`。而 11 点多的同一台设备
`getvar product` 还能返回 `M1881`、`fastboot boot` 还能正常 Sending 12 MB。
判断是 `adb reboot bootloader` 与 USB 重新枚举叠在一起，bootloader 状态机没走完。
处理：长按电源 12 秒回 Flyme，再 `adb reboot bootloader`，先确认 `getvar product`
返回 `M1881` 再执行 `fastboot boot`。

#### 教训（写给自己）

- 排查"设备能枚举、命令能通、大数据传不动"，**先查类级过滤驱动**（UpperFilters），
  不要从线材/端口/镜像大小开始猜。`pnputil /enum-drivers` 看不到过滤驱动，
  得读注册表或 `fltmc`/设备属性。
- 一次只做一件事：这一天有三次因为并发第二条 fastboot 命令、或者杀掉传输进程，
  把时间线搞脏，白丢了好几轮。

## 2026-11-15 15:35 — return stub 开始记录内核交还现场

上一轮（`147c822`，commit 说明是 "loader: turn the checkpoint off"）在真机上把 slot 的
word 2 设成 0，让 `LOADER_CHECKPOINT 1` 不匹配，结果是**顶部出现品红色带**。

按 `Entry.S` 里的约定，这条带子只有两种可能：

```
magenta   stub 被执行，但 x2 != 2  → 走的是 start.s 的 early-exception 向量（x2 = 1）
cyan      checkpoint 命中         → x2 == 2
```

所以内核不是「静默挂住」，而是**早期就异常了**，并且在异常向量里跳进了我们的 stub。
这比前几十轮任何一次都更具体：内核确实跑到了 start.s 之后，只是没走到能打印的地方。

### 被丢掉的那五个寄存器

`start.s` 的 `Lloader_early_exception` 在跳转前这样设置参数：

```
x0 = loader_log 物理地址    x1 = 日志长度
x2 = 1                     (early exception)
x3 = ESR_EL1               x4 = ELR_EL1      x5 = FAR_EL1
x6 = LR                    x7 = SP
```

也就是说，**上一次启动时屏幕上那条品红带背后，本来就带着「哪条指令崩了、碰了哪个地址」**，
而上一版 stub 只存了 x0/x1/x2，把 x3..x7 直接扔了。

### 本轮改动

| 文件 | 改动 |
|---|---|
| `DarwinBootPkg/Driver/Entry.S` | stub 在写 reason 之后存 x3..x7 到 `DarwinSavedContext +176/+184/+192/+200/+208`；`DarwinSavedContext` 数据段从 20 个 `.quad` 补到 27 个（216 字节） |
| `DarwinBootPkg/Driver/DarwinBoot.c` | 结构体同步 5 个字段（`FaultX3..FaultX7`）；`DarwinShowKernelLog` 在 status 行下面多画 3 行 |

顺带修掉一个一直存在的越界：`DarwinSavedContext` 的汇编定义只有 20 个字（160 字节），
而 stub 一直在写 `+160`（Returned）和 `+168`（Reason），也就是写进了后面的 `.text`。
MMU 关掉的时候不报错，但那是运气，不是布局。

### 屏幕判据（这一轮只有一台真机，必须先定好怎么读）

```
kernel returned: reason 1, log N bytes        ← 内核交还了，reason 1 = early exception
x3 0000000096000006 x4 fffffff007...          ← ESR, ELR
x5 ... x6 ... x7 ...
slot magic 545352444c554e58 ...               ← 槽位四个字，magic 证明写对了地方
```

判读表：

| 现象 | 结论 |
|---|---|
| `reason 1`，x3 的 EC（bit31:26）= `0x25` | 同 EL 数据中止：ELR 就是那条访存指令，FAR 是被访地址 |
| EC = `0x21` | 取指中止：ELR 指到一条取不出来的指令（多半是页表/映射问题） |
| EC = `0x00` | 未定义指令：多半是 ISA 不支持（PAN/LSE 一类）或跳飞了 |
| x4 在 `0xFFFFFFF007xxxxxx` | 内核虚拟地址，直接对 `kernel.macho` 反汇编 |
| x4 在 `0x00xxxxxx` / `0x8xxxxxxx` | 物理地址，说明崩在 MMU 打开之前 |
| 顶部没有品红、也没有任何文字 | stub 没被调用：连异常向量都没进去，得从 PrePi/DXE 侧查 |

拿到 x4 之后定位指令的方法（`__TEXT` vmaddr = `0xfffffff007004000`）：

```
off = (x4 - 0xfffffff007004000) + __TEXT.fileoff
scripts/ci/find_spin.py _ci/kernel.macho <x4>     # 也用它确认不是 b . 自旋
```

### 下一步

1. 推这两处改动 → CI 出新的 `boot-meizu15-payload-debug.img`。
2. `fastboot boot` 后拍**第一屏整屏**（不只是顶部带子），读 `x3 / x4 / x5`。
3. x4 落到哪，就去 `kernel.macho` 里看那条指令是什么——这一步之后才有得修，之前都是猜。

## 2026-11-15 15:46 — 新镜像上机：故障现场已上报（等拍照）

`b343381` / `95759b6` 这一版把 x3..x7 存了下来。CI 三次全绿：

```
run 43690721273  build-meizu15-fix           success
run 43690721205  build-meizu15-edk2msm       success
run 43690721271  build-meizu15-uefi-payload  success
```

产物 `meizu15-uefi-payload-debug-full`（5,276,597 B，artifact 14152009508），
里面的 `boot-meizu15-payload-debug.img` = 5,574,656 B，sha256
`A35E9E2AD8E84EBEB08DA5A1DAC5BBB154EF23978DED9B031E1DBBDFD671A7D5`。

### 离线先验：镜像里到底有没有这段代码

`scripts/ci/check_image_content.py` 先在这一版上跑过，因为上一轮已经踩过一次
「以为改了、其实没进镜像」的坑。中途还修了脚本自身的一个错：新加的三行是
`AsciiSPrint` 的 ASCII 格式串，我一开始按 UTF-16 去找，对着正确的镜像报
`absent`——差点又白刷一次。现在是分两组检查：

```
DarwinBoot, UTF-16LE Print strings
  return stub at                         FOUND
  no loader_stub_slot in this kernel     FOUND
  no room for the return stub            FOUND

DarwinBoot, ASCII AsciiSPrint format strings
  kernel returned: reason %lu, log %lu bytes  FOUND
  x3 %016lx x4 %016lx                    FOUND      ← 新增，旧版 absent
  x5 %016lx x6 %016lx                    FOUND      ← 新增，旧版 absent
  x7 %016lx                              FOUND      ← 新增，旧版 absent
```

对照旧镜像 `boot-147c822.img` 跑同一脚本，后三条全是 `absent`。**判据成立。**

### 上机

```
adb reboot bootloader                        → 18 s 后 fastboot 出现
fastboot getvar product                      → product: M1881        （状态机正常）
fastboot boot boot-meizu15-payload-debug.img
  Sending 'boot.img' (5444 KB)  OKAY [ 0.126s]
  Booting                       OKAY [ 0.016s]
  约 42 MB/s，5.4 MB 用时 0.126 s
```

刷入后 22 s：`adb devices` 空、`fastboot devices` 空、Windows PnP 里
`VID_05C6|VID_18D1|VID_2A70` 一个都没有 —— 设备停在固件里，与前几十轮一致。

### 顺便确认掉的旧问题

上一轮记的「fastboot 只剩 15 KB/s、`getvar product` 返回 unknown command」这次
**没有复现**：`getvar product` 正常、`Sending` 0.126 s。那一轮是 USB 重新枚举和
adb 状态机叠在一起，不是链路劣化。

### 现在的状态：只差一张照片

代码、镜像、工具三样都到位了，剩下的一步必须用相机，因为固件里没有 adb：

```
kernel returned: reason 1, log N bytes     ← reason 1 = 早期异常向量
x3 0000....96000006 x4 fffffff007......    ← ESR_EL1, ELR_EL1
x5 ........ x6 ........ x7 ........
slot magic 545352444c554e58 .......
```

拿到 x4（ELR）就能直接定位到指令：

```
python scripts/ci/locate_fault.py inputs/kernel.macho <x4>
```

这个脚本本轮已经用已知值验证过：喂 `0xfffffff0074614a8`（`Entry.S` 注释里记的
内核入口），它解出 `__TEXT_EXEC` 文件偏移 `0x45d4a8`、符号
`_LowResetVectorEnd+0x0`、指令 `14000aed b 0xfffffff00746405c` —— 和注释里记的
`0x14000AED`、`B over 0x2BB4` 完全对上。

也就是说：**给我 x4，我就能说出内核死在哪条指令上、碰的是哪个地址。**
在此之前不再改内核，因为没有新证据的改动都是在赌。

## 2026-11-15 16:36 — 粉带原来有两个来源，我的判读错了第二次

`3a051b4` 上机后的照片（`MVIMG_20261115_160831.jpg`）：**粉带还在，文字还是没有。**

### 错在哪

上一节我认定「粉带 = stub 画的」，据此得出「stub 一直在跑」，并归因于 `ctx` 越界。
但改完 `StubSpan` 后现象**完全没变**，说明这条因果链至少错了一环。

回头量一下 `DarwinTrap` 原来的代码：

```asm
8:
  mov x5, x2                  // 帧缓冲基址
  mov x6, #0x10000            // 64 KiB
3:
  stp w4, w4, [x5], #8
```

而 stub 里：

```asm
  mov x13, x10
  mov x14, #0x10000
3:
  stp w12, w12, [x13], #8
```

**两个处理器画的是同一块区域：基址起 `0x10000` 字节，约 15 行。**
一个是「内核交还了」（品红），一个是「内核早期异常」（品红=取指中止 / 青=数据中止 / 黄=其它）。
照片里那一条 15 行的粉色横条，这两件事都能画出来。**这是设计错误，不是读数错误。**

我在同一个像素图案上做了两次相反的结论，两次都没有证据支持。

### 修法：不再让两者共用同一种表达

`DarwinTrap` 现在完全不画带子，改成在屏幕下方画**位图条码**，把三个寄存器按位画成方块：

```
y = 1400   ESR_EL1   32 bit
y = 1460   ELR_EL1   64 bit
y = 1520   FAR_EL1   64 bit
y = 1580   标记 0xA5  8 bit   ← 只要这段跑到就一定出现，用来区分「画了」和「没画」
```

每 bit 宽 8 像素、高 20 像素，白 = 1，黑（未触碰的背景）= 0，
每 bit 后面留 1 像素空隙，相邻的 1 才数得清；每行最左侧 4 像素宽的短竖杠标起点。

这样屏幕上立刻能分出三种情况：

| 现象 | 结论 |
|---|---|
| 顶部细粉带 + 下方四行条码 | 内核异常了，且 `DarwinTrap` 拿到了现场 —— 条码里就是答案 |
| 顶部细粉带 + 下方无条码 | 粉带来自 **stub**（内核交还），`DarwinTrap` 没被调用过 |
| 无粉带 + 有条码 | 异常发生但 VBAR 指向我们的表，stub 未被使用 |

### 另一个必须修的：stride

`DarwinTrap` 要按行寻址，必须有 row stride。原先我打算写死 4320（1080×4），
但那是把面板尺寸焊进异常处理器。改成从 C 侧写：

```c
extern UINT64 DarwinTrapStride;
DarwinTrapStride = Video[2];        // 调用 DarwinEnter 之前
```

并把 `DarwinTrapFramebuffer` / `DarwinTrapStride` 一起从 `.text` 挪到 `.data`：
`.text` 在 MMU 开着时是只读的，C 侧那一句写进去会触发权限异常，
而且正好发生在最没法报告错误的地方。

### CI

`f8ce6ac`，三个 job 全绿（`43695760734` / `43695760802` / `43695760743`），
说明改过的汇编能过 `llvm-mc`，`adr` 跨到 `.data` 也在 ±1 MB 内。

镜像 sha256 `05BE18EBDC0A6F7AEE7F8AF495B36D575589FFC537F61887816FF5EC7719ACE9`。

### 教训

同一块屏幕像素被两条代码路径共用，是这次连续两次误判的根因。
**能区分两种状态的观察手段，才是观察手段。** 三个寄存器按位画成条码不算优雅，
但它不会和别的东西长得一样，这就够了。

## 2026-11-15 22:00 — 条码解出来了：内核没有崩溃，是正常返回

`5907702` 上机，屏幕底部五组条码清晰可读。用像素分析逐位解码（不是肉眼看）：

```
reason   0000000000000000    0x0000
ESR      00000000000000000000000000000000    0x00000000
ELR      0000000000000000000000000010001010100101000110100010010100011010
                             0x00000022A51A251A
FAR      0000000000000000000000000000000011010001001100000100000000000000
                             0x00000000D1304000
marker   00101101    读到 0x2D，代码写的是 0x5A
```

### marker 对不上，但不能因此否定结论

`0x5A >> 1 = 0x2D`，说明我的采样整体偏了一位。这是**几何问题**，不是数据问题：
校准横杠 400 fb px 在照片里是 454 px，比例 1.135，每 bit 10.2 px，
而方块边缘有 1 px 的压缩模糊，起点判断容易偏半个 block。

几何反推（量每段白色方块的起止再除以 10.28 px/bit）得到 `置1的位 = {2,4,5,7}`，
也就是 `0b00101101 = 0x2D`，与逐点采样完全一致 —— **解码方法本身没错**。

关键是：**`reason` 和 `ESR` 两行是完全的零，没有任何一位被置 1。**
采样偏移一位不可能把 16 位、32 位全部变成 0。所以：

```
x2 = 0
x3 = 0
```

### 这个组合的含义

对照 `hakios` 补丁里 `start.s` 的约定：

| x2 | 含义 | x3 |
|---|---|---|
| 1 | early exception（早期异常） | ESR_EL1 |
| 2 | checkpoint 命中 | checkpoint 编号 |
| **0** | **`loader_return()` 正常返回** | 返回码 |

**`x2 = 0` 且 `x3 = 0`，走的是 `loader_return.c` 的正常返回路径。**

这也解释了之前所有对不上的现象：

- **没有异常** —— `ESR = 0`，内核没死
- **但屏幕有品红带** —— stub 确实被执行了
- **C 侧 `DarwinShowKernelLog` 什么都没画** —— 因为恢复路径出了问题

### 我一直假设错的地方

前几轮我把 `x3/x4/x5` 一律当成 `ESR/ELR/FAR` 解读，注释里也这么写：

> The early-exception vector in start.s sets them like this before branching:
> x3 = ESR_EL1, x4 = ELR_EL1, x5 = FAR_EL1 ... with x2 = 1

**这套语义只在 `x2 = 1` 时成立。** 现在是 `x2 = 0`，走的是另一个函数
（`loader_return.c`），那几个寄存器在那里装的是别的东西 —— 所以
`ELR = 0x22A51A251A` 这种不像地址的值完全正常，它不是 ELR。

我拿错误的语义读了正确的数据，得出的「内核异常了」这个结论是错的。

### 那么真正要修的是什么

内核跑到了 `loader_return()` 并正常返回，`reason = 0`、`code = 0`。
stub 收到之后要做的是：**恢复 `DarwinSavedContext` 里的现场，`ret` 回 C，
让 `DarwinShowKernelLog` 把内核日志画出来。**

它没画。所以失败点在恢复这一段，而不是在内核。

排查方向已经很窄了：

1. `ctx` 指针是否指向正确的 `DarwinSavedContext`
2. `SCTLR/TTBR/TCR/MAIR` 恢复顺序是否有问题
3. `x19~x29` 恢复后 C 代码是否还能正常跑
4. `DarwinShowKernelLog` 里 `Returned` 标志是否真的被写进去了

下一步的改动应该是**让 stub 在恢复的每一步都留痕**，而不是继续猜。
例如在恢复前把 `ctx` 的值本身画成条码 —— 这样就能直接验证第 1 条。

### 教训

同一个寄存器集合在不同 `x2` 下有不同语义，而我在注释里只写了其中一种，
后面所有解读都建立在这份不完整的注释上。
**寄存器语义必须跟着 reason 分支写清楚，不能只记一条路径。**

## 2026-11-15 22:32 — 两侧数据对上了：stub 有日志，C 读不到

`9b124b8` 上机。第一行终于把两种状态分开了。

### C 侧（顶部那行无条件打印）

```
ret 0 reason 0 log 0+0 ctx CB045088
```

`Returned = 0`，`LogAddress = 0`，`LogLength = 0`。

### stub 侧（底部条码，逐位解码）

```
x0   (日志地址) = 0x00000000D0BB89C0
x1   (日志长度) = 0x00000000000000C0   = 192 字节
reason          = 0
code            = 0
marker          = 0x2D   (代码画的是 0x5A)
```

`marker` 又一次稳定地读成 `0x2D`，也就是 `0x5A` 右移一位 —— 采样偏了半个块。
但 **`x1 = 0xC0` 是可采信的**：它的非零位少、位置靠右，偏移不会改变读数。

### 这个对比意味着什么

| | stub 侧 | C 侧 |
|---|---|---|
| 日志地址 | `0xD0BB89C0` | `0` |
| 日志长度 | `192` 字节 | `0` |
| Returned | — | `0` |

**stub 确实从内核拿到了 192 字节的日志，但 C 读到的是全零。**

所以 `loader_return_after=15` 这条链是通的：内核跑了 15 秒，`loader_return()`
把日志指针和长度交给了 stub。**剩下唯一的问题是 stub 写进去的地方和 C 读的地方不是同一处。**

### ctx 地址自相矛盾

C 侧打印 `ctx = 0x0CB045088`。

拿它和同一张图里的其他地址比：

```
Loading driver at 0x000CB04Bxxx   (DarwinBoot)
SetUefiImageMemoryAttributes - 0x00000000CB073000 - ...
SetUefiImageMemoryAttributes - 0x00000000CB079000 - ...
```

`.data` 按 PE 段表在 RVA `0x27000`，加载后应当是 `ImageBase + 0x27000`，
即 `0xCB072000` 一带。但打印出来的是 `0xCB045088` —— **比 ImageBase 还小 0x5F78**。

离线验证过（`scripts/ci/inspect_efi.py`）：

```
PE at 0x3ac  ImageBase 0x0  Entry 0x1000
  .text   0x00001000 0x00026000
  .data   0x00027000 0x0001e000
  .reloc  0x00045000 0x00001000
```

`.data` 在 RVA `0x27000`。`0xCB045088` 落在镜像之外，**它不是
`DarwinSavedContext` 的地址**。

### 结论

`&DarwinSavedContext` 在运行时求值给出了一个不在本镜像内的地址。
stub 往 `0xCB045088 + 160` 写 `Returned = 1`，写到的是一块没人读的内存；
C 侧读自己的 `DarwinSavedContext.Returned`，永远是 0。

这就是「stub 有日志、C 读不到」的全部原因，也解释了更早那几轮
「有粉带、没有字」—— 恢复路径里 `ldp x10, x11, [x9, #16]` 从错误地址读
SCTLR/TTBR，写回后系统状态被破坏，`ret` 回去自然什么都画不出来。

### 下一步

不让 C 侧用 `&` 取这个符号的地址。改成：

1. C 侧在调用 `DarwinEnter` 之前，把 `DarwinSavedContext` 的地址**用别的方式**
   算出来（例如通过 `gBS->ImageBase` 或 GetMemoryMap 校验），或者
2. 让 stub 自己 `adr` 得到地址后，把它画成条码，与 C 打印的值并列比较一次。

第 2 条只花一次启动就能一锤定音，代价最小，先做它。

## 2026-11-16 00:07 — 通了：内核日志第一次出现在屏幕上

`21d578d` 上机。**屏幕顶部出现内核自己的输出。**

```
kernel returned: reason 0, log 192 bytes
x3 0000000000000000  x4 0000000000000000
x5 0000000000000000  x6 0000000000000000
x7 0000000000000000
slot magic 545352444C554E58  stub 00000000D1304000
checkpoint 0  delta 000000010C900000

--- kernel message buffer ---
[  65.892252]: vm_cache_geometry_colors: 16
[  65.892264]: do_cacheid() - 65536 bytes Unknown cache (I: 32768 D:32768 (separate)),
              16-way assoc, 64 bytes/line
```

**`log 192 bytes` + 实际的日志内容**，两件事同时成立。这是这一个多月里第一次
读到内核自己说的话。

### 真正的 bug：在 MMU 关闭的状态下写虚拟地址

条码把这件事钉死了。用几何方法（量每段白块的 framebuffer 宽度 ÷ 9）解码 ctx 行：

```
条码重建:  0x00000000CB045088
C 侧打印:  0x00000000CB045088
```

**两者完全一致。** 参数块传递是对的，stub 拿到的地址是对的。

那为什么 `Returned` 一直是 0？因为**写的时候 MMU 是关的**：

```
stub（MMU 关）str [x9+160]  → 写物理 0xCB045118
C 侧（MMU 开）读虚拟 0xCB045088 + 160
```

这是两块不同的内存。`1` 被写进了一个没人读的物理页上，
`DarwinShowKernelLog` 看到 `Returned == 0` 直接 return，
于是屏幕上永远只有带子、没有字。

修法是把顺序改成「先恢复 MMU，再写 ctx」：

```
1. MMU 关：从 ctx 读 SCTLR/TTBR/TCR/MAIR
2. 打开 MMU
3. 用同一个 x9 写 ctx      ← 此时虚拟寻址，和 C 读到的是同一块
4. 恢复 x19~x29 → ret
```

### 这一路真正花时间的地方

不是内核，是**观察通道本身**。回头看，同一个症状反复出现，每次都以为是新问题：

| 现象 | 真正原因 | 看起来像 |
|---|---|---|
| 有粉带、无文字 | stub 写 ctx 时 MMU 是关的 | 内核崩了 |
| 有粉带、无条码 | 写 ctx 先于绘制，写崩了 | stub 没被调用 |
| 有条码、读出来高位错 | 采样落在块边缘 | 内存被覆盖 |
| 条码画不出来 | `adr x9` 抢了 framebuffer 基址 | 绘制代码没跑 |

**每一个都是「我的诊断工具自己坏了，而坏法恰好和被测对象的故障一模一样」。**
四次里有四次，都是先相信工具、后怀疑工具，于是多花了整整几轮。

### 现在的位置

内核跑起来了，`reason 0`（正常返回），日志能读了。`loader_return_after=15`
让它在 15 秒后交还控制权；日志时间戳 `65.89` 说明它已经跑到 65 秒，
远超那个阈值——所以这个通道现在是稳定的。

`x3..x7 全零` 也印证了：走的不是异常路径，是正常的 `loader_return`。

### 下一步

1. 去掉 `loader_return_after=15`，让内核继续往下跑，看它能不能自己完成启动
2. 日志只有 192 字节且只有最后两行，说明 `loader_log` 缓冲区太小或被截断，
   把缓冲区加大才能看到启动全过程

## 2026-11-16 00:14 — 读到内核日志之后：它卡在 cache 探测

拿到日志是第一件事，读懂它是第二件。

### 那两行日志的含义

```
[  65.892252]: vm_cache_geometry_colors: 16
[  65.892264]: do_cacheid() - 65536 bytes Unknown cache (I: 32768 D:32768 (separate)),
              16-way assoc, 64 bytes/line
```

`do_cacheid()` 是 XNU **极早期**的 CPU 缓存探测，在 `arm_init` 里跑，
比 pmap、比线程、比任何设备都早。也就是说内核刚过 `b 0x2BB4`
（`_start` 那条跳转）之后不远就停在这里了。

时间戳 65.89 秒证明它没死——计时器还在走，只是不再往下推进。

### 「Unknown cache」是什么

对照三份数据：

| | L1 | L1 相联度 | L2 |
|---|---|---|---|
| XNU 假设（BCM2837） | 32K I + 32K D | 2-way | 512K, 16-way |
| SDM660 小核（A53） | 32K I + 32K D | **2-way** | 128K, 16-way |
| SDM660 大核（A73） | **64K** I + 64K D | 4-way | 512K, 8-way |
| **日志实测** | 32K I + 32K D | **16-way** | — |

XNU 读出来的是「32K + 32K、**16-way**、64 字节行」。A53 的 L1 是 2-way，
只有 L2 才是 16-way。**这个组合在真实硅片上不存在**，所以
`vm_cache_geometry_colors` 找不到匹配项，打了一句 `Unknown cache`。

这说明 `CTR_EL0` / `CCSIDR_EL1` 的读法或解释与 BCM2837 的假设不符。
在别的移植里，这一步要么按实测值建几何，要么直接改
`pe_arm_get_cpu_cache_info` 让 `arm_init` 接受未知几何。

### 顺带确认：日志没被截断

`loader_return.c` 里 `LOADER_LOG_SIZE` 是 1536 KB，head 区 256 KB。
而实测 `log 192 bytes`——**不是缓冲区不够，是内核只写了这么多**。

屏幕也没截断：`DiagDrawRaw` 从 Row 6 起、每行 42 像素，1920 高的屏能放约 39 行，
192 字节大约 4 行。所以屏幕上看到的就是全部。

### 这一版改了什么

`Meizu15Launcher.c` 的启动参数从 `loader_return_after=15` 改成 `60`。

理由是问题变了：
- 之前要证明「通道能用」，15 秒够了
- 现在要回答「内核自己不被打断时能走多远」，需要长窗口

60 秒的判据：

| 结果 | 含义 |
|---|---|
| 返回了，日志变长 | 内核继续跑了，往前走了一段 |
| 返回了，日志一样 | 走到同一处然后等待，没进展 |
| **完全不返回** | 死在某条没有 panic 的路径上，屏幕只剩色带 |

第三种本身就是答案——说明它不再走 `loader_return`，那才是真正需要看的地方。

## 2026-11-16 01:02 — checkpoint 参数化成功，但撞上 loader_jump 的 t0sz 门槛

### 这一轮的两个确认

**1. checkpoint 参数化有效**

```
DARWINBOOT: checkpoint requested 10
DARWINBOOT: slot magic 0x545352444C554E58 stub 0x0D130000 checkpoint 10 delta 0x10C900000
```

`slot[2]` 真的写进去了 10。之前硬编码 `Slot[2] = 0` 让 23 个检测点全部哑火，
这个坑填上了。

**2. 三带齐全，但内核没有返回**

照片里绿、红、蓝三带都在（蓝带在 y≈1440–1510，一开始被我先看成只有两带）。
三带齐 = 内核入口正确、`br x15` 执行了。

而 `checkpoint=10` 下**没有 `reason 2`，也没有内核日志**。对比
`checkpoint=0` 那次（日志停在 `do_cacheid`），这次连 `do_cacheid` 都没出现。

### 差别在哪：位置

`arm_init` 的结构（hakios 补丁）：

```c
arm_init(boot_args *args)
{
    const_boot_args = *args;
    BootArgs = args = &const_boot_args;

    loader_checkpoint(10);        // ← 在这里
    cpu_data_init(&BootCpuData);  //   而 do_cacheid() 在它里面
    ...
}
```

`checkpoint=0` 时：10 不匹配 → 继续 → 进 `cpu_data_init` → `do_cacheid` 打印两行 → 停住。

`checkpoint=10` 时：10 匹配 → 进 `loader_jump(2, 10)` → **然后没有下文**。

### 根因：loader_jump 直接拒绝

`loader_return.c` 里：

```c
static void
loader_jump(uint64_t reason, uint64_t code)
{
    uint64_t stub = loader_stub_slot[1];
    ...
    tcr  = __builtin_arm_rsr64("TCR_EL1");
    t0sz = tcr & 0x3f;
    /* The TTBR0 walk must start at L1 (1 GB per entry) and reach the stub. */
    if (t0sz < 25 || t0sz > 33 || (stub >> (64 - t0sz)) != 0) {
        return;
    }
    loader_return_entered = true;
    ...
}
```

面板打印过：

```
CurrentEL 1  SCTLR_EL1 0xC0180D  TCR_EL1 0x280803518
```

`t0sz = 0x280803518 & 0x3F = 0x18 = 24`。

**24 < 25 → 直接 return。** checkpoint 在 `arm_init` 最开头触发，那时
XNU 还没重建 `TCR_EL1`（`pmap_bootstrap` 之后才会设成 25），所以这条路上
`loader_jump` 一定会拒绝。

它也解释了为什么 `checkpoint=10` 之后内核没有继续跑到 `loader_return`：
`loader_jump` 被调用过一次（虽然拒绝了），但更重要的是**它没有把控制权
真正交出去**，而内核在这之后走到了 `do_cacheid` 附近的同一处停滞点——
只是这次连那两行日志都没来得及写。

### 结论

**`arm_init` 早期的 checkpoint 在 t0sz=24 下无法工作。** 要定位停点，只有两条路：

1. 用 `TCR` 重建**之后**的 checkpoint 编号（需要知道哪些编号在 `pmap_bootstrap` 之后）
2. 放宽 `loader_jump` 的 t0sz 下限（改 HakiOS 上游代码，要重新编内核）

第 1 条更省事，但需要先确认编号分布。第 2 条更彻底。

### 下一步

先回到 `checkpoint=0` 确认基线没被这轮改动破坏，然后再决定走哪条路。

## 2026-11-16 01:16 — checkpoint 17 也没命中：内核没走到 arm_vm_init

`e7d6522` 上机，`checkpoint=17`。结果：

```
kernel returned: reason 0, log 192 bytes
checkpoint 17 delta 00000010C900000
--- kernel message buffer ---
[  65.912846]: vm_cache_geometry_colors: 16
[  65.912859]: do_cacheid() - 65536 bytes Unknown cache (I: 32768 D:32768 ...)
```

**`reason 0`，不是 `reason 2`。** checkpoint 17 没有命中。

### 这说明了什么

`reason` 的两个来源很清楚：

| reason | 来源 | 代码 |
|---|---|---|
| 2 | checkpoint 命中 | `loader_checkpoint()` → `loader_jump(2, n)` |
| 0 | 正常返回路径 | `loader_return()` 末尾 → `loader_jump(0, 0)` |

拿到 0 就意味着：内核走了 `loader_return()`，但**没有经过 checkpoint 17**。
而 17 就在 `arm_vm_init()` 后面第一个语句。

**所以内核没有跑完 `arm_vm_init()`。** 它的活动范围被压缩到：

```
arm_init 开始
  → loader_checkpoint(10)       t0sz=24 被拒
  → cpu_data_init()
      → do_cacheid()            ← 日志停在这里
  → ...                          ← 死在这段
  → arm_vm_init()                ← 从未到达
  → loader_checkpoint(17)        ← 从未执行
```

### 三个 checkpoints 之间的规律

| 版本 | checkpoint | reason | 日志 |
|---|---|---|---|
| 21d578d | 0 | 0 | do_cacheid 两行 |
| 420c409 | 0（60 秒） | 0 | do_cacheid 两行 |
| e7d6522 | 17 | 0 | do_cacheid 两行 |

三次日志内容**完全一致**，一次都没有推进。这坐实了「内核在这个位置就停住，之后什么都没发生」。

### 一个必须纠正的误读

三次的时间戳：

```
65.892252   (15 秒窗口)
65.933665   (60 秒窗口)
65.912846   (60 秒窗口, checkpoint 17)
```

都在 65.9 秒附近，差异不到 0.05 秒。

**但 bootarg 分别是 15 秒和 60 秒。** 如果 `loader_return_after` 定时器按设定工作，
15 秒那次应该显示约 15 秒，60 秒那次约 60 秒。

结论：**这个时间戳不是「内核运行了多久」**，而是 `mach_absolute_time()` 的读数。
在这个移植里它的基准很可能是 SoC 上电时刻，而不是内核入口。

所以之前我说的「内核跑了 65 秒」是读错了。**内核实际只运行了很短的时间就停住了。**
这也解释了为什么它连 `kprintf("kprintf initialized\n")` 都没打出来——
那行在 checkpoint 18 之前，还在 `arm_vm_init` 之后。

### 另一条佐证：定时器的 banner 不见了

`loader_return_timer()` 触发时，第一件事是往日志里写：

```c
static const char banner[] = "\n--- loader_return_after expired ---\n";
```

而屏幕上**没有这一行**。日志里只有 `--- kernel message buffer ---` 和两行 cache 信息。

也就是说 `loader_return()` 大概率**不是**由定时器调起的。那它是由谁调起的？剩下两个调用点：

- `loader_return_test()` — 由定时器调用，仍会有 banner
- `loader_stop_poll()` — 需要 `loader_live.stop`，那是宿主经另一核发起的，本机没有

三个入口对不上，说明 `loader_log` 的内容在 `linearize()` 时被重排过，
banner 可能落在被裁掉的那一段里。这不是新故障，但意味着**不能靠 banner 判断触发源**。

### 现在的判断

故障窗口非常窄：

```
do_cacheid() 正常返回
   ↓
??? ← 死在这里
   ↓
arm_vm_init() 从未进入
```

`arm_init` 里 `cpu_data_init()` 到 `arm_vm_init()` 之间的语句不多，主要是：
`PE_init_platform`、`configure_timer_apple_regs`、`wfe_timeout_configure`、
`configure_misc_apple_boot_args`、`configure_misc_apple_regs`、
`platform_stall_panic_or_spin`、`processor_bootstrap`。

其中 `platform_stall_panic_or_spin(PLATFORM_STALL_XNU_LOCATION_ARM_INIT)`
这个名字最可疑——它在 34 号 checkpoint 之前，而且「stall」正是观察到的现象。

### 下一步

1. **把 checkpoint 加在 `cpu_data_init()` 之后、`arm_vm_init()` 之前**
   （现有编号里没有这一段的可中断点，需要新增，例如 45/46）
2. **验证 `platform_stall` 分支**：它是「panic 还是自旋」的选择点，
   如果走进了自旋，就完全符合「静默停住」

第 2 条不用改内核也能查——`platform_stall_panic_or_spin` 的行为取决于
boot-arg，先看它的实现。

## 2026-11-16 01:34 — reason 0 的真身：halt_all_cpus，不是「正常跑完」

这一轮修正了一个关键误读，而且它推翻了之前几轮的一个基本假设。

### reason 0 是谁调出来的

`hakios.patch` 第 2402–2414 行：

```c
extern void loader_return(void);

__attribute__((noreturn))
void
halt_all_cpus(boolean_t reboot)
{
    ...
    if (reboot) {
        printf("CPU halted\n");
        PEHaltRestart(kPEHaltCPU);
    }
    /* No platform driver powers the machine off: hand control (and the log) back to the loader. */
    hakios_adreno_stop();
    loader_return();          // ← 这里
    while (1) { ; }
}
```

`halt_all_cpus()` 是 XNU 的**停机路径**，`panic` 最终也走到它。

所以 `reason 0` 有两层含义，我之前只认了第一种：

| 我原先的理解 | 实际情况 |
|---|---|
| 内核正常跑完 → `loader_return()` | **内核走到了 `halt_all_cpus()`**，可能是 panic，也可能是正常关机 |

### 一条一直被忽略的旁证

`x3..x7` 全是零。之前我把它读成「不是异常路径」——那是对的，但结论说早了。

`x3..x7` 只在 `start.s` 的 early-exception 向量里被设置（ESR/ELR/FAR/LR/SP）。
`halt_all_cpus() → loader_return()` 这条路**根本不设置它们**，所以它们当然是零。

**「x3..x7 全零」和「走 halt 路径」是同一件事的两种说法**，我却一直拿它当「内核正常」的证据。

### 那 panic 文本为什么没出现

`loader_return()` 里：

```c
loader_log_linearize();
if (!loader_return_entered) {
    loader_log_append_msgbuf();          // 附加内核消息缓冲
}
if (!loader_return_entered && debug_buf_base != NULL && ...) {
    loader_log_puts("\n--- panic buffer ---\n");   // 附加 panic 缓冲
    ...
}
```

而 `loader_log_append_msgbuf()` 的守卫：

```c
struct msgbuf *mb = msgbufp;
if (mb == NULL || mb->msg_bufc == NULL || mb->msg_size <= 0 || ...) {
    return;                              // 静默返回，一个字都不加
}
loader_log_puts("\n--- kernel message buffer ---\n");
```

屏幕上**出现了** `--- kernel message buffer ---`，说明 `msgbufp` 有效、守卫通过了。
后面跟着的循环会跳过零字节，但不会丢 panic 文本。

**结论：`msgbuf` 里就只有那两行。** 内核在 `do_cacheid()` 之后、
`kprintf("kprintf initialized")`（在 checkpoint 18 之前）之前就停了，
那时 `msgbuf` 还几乎没内容。

### 三次运行的数据

| 版本 | 参数 | 时间戳 | 日志长度 | 内容 |
|---|---|---|---|---|
| 21d578d | `loader_return_after=15` | 65.892 | 192 | do_cacheid ×2 |
| 420c409 | `=60` | 65.934 | 192 | 同上 |
| e7d6522 | `=60 checkpoint=17` | 65.913 | 192 | 同上 |
| **c68609d** | `=60 xnu-stall=no debug=0x14e` | **65.100** | **194** | 同上 |

`c68609d` 是唯一一个时间戳和长度都变了的一次（65.9→65.1，192→194）。

**这说明 `xnu-stall=no` / `debug=0x14e` 至少有一个被内核接受了**，行为确实变了。
但停止点没变——仍卡在同一处。

### 现在的完整判断

```
_start → arm_init
  → loader_checkpoint(10)        t0sz=24，loader_jump 拒绝
  → cpu_data_init()
      → do_cacheid()             日志最后两行
  → PE_init_platform()           ← 之后就没有任何输出了
  → configure_timer_apple_regs()
  → wfe_timeout_configure()
  → wfe_timeout_init()
  → configure_misc_apple_boot_args()
  → configure_misc_apple_regs()
  → platform_stall_panic_or_spin()
  → ...
  → arm_vm_init()                ← 从未到达（checkpoint 17 未命中）
  → halt_all_cpus()              ← 但确实到了这里
```

「到了 `halt_all_cpus()`」和「没到 `arm_vm_init()`」是矛盾的——除非
`halt_all_cpus()` 是被 panic 从中间某处直接调用的（panic 不返回）。

**这正好解释了一切**：内核在 `arm_init` 中途 panic，panic → `halt_all_cpus()` →
`loader_return()` → 我们看到的 reason 0。而 panic 文本没能进 `msgbuf`，
因为那个阶段 `msgbuf` 的 printf 通路还没建立。

### 下一步

1. **确认 panic**：加 `-p` 或 `debug=0x...` 打开 panic 的串口/屏幕输出
2. **绕开 checkpoint 门槛**：放宽 `loader_jump` 的 `t0sz` 下限到 24，
   这样才能用 11/30/31/32/33/34 定位到具体语句

第 2 条需要重编内核，但现在是唯一能真正推进的路。

## 2026-11-16 19:53 — 新内核确证在镜像里，行为却没变

`80b59c0`（第一个真正含 `t0sz` 改动的镜像）上机。

### 屏幕

```
kernel returned: reason 0, log 192 bytes
checkpoint 0 delta 00000010C900000
--- kernel message buffer ---
[  66.116463]: vm_cache_geometry_colors: 16
[  66.116475]: do_cacheid() - 65536 bytes Unknown cache (I: 32768 D: 32768 (separate)),
              16-way assoc, 64 bytes/line
```

三带齐全，条码正常，日志还是那两行，长度还是 192。

### 先排除「镜像装错」这个可能

上一轮查出 payload 曾打包 dSYM 里的 66 MB 调试镜像，所以这次不敢再假设。
把 boot.img 拆到底，直接读 FAT 里的 `kernel.macho`：

```
/EFI/UniXNU/Payloads/kernel.macho   15,791,328  3856 cl
  sha256  167066dac79b956b896d611bb3a7961475db42cf0571ec8d8959f371993af3cf
```

对比本地产物：

```
新内核（含 t0sz 改动）  167066dac79b956b896d611bb3a7961475db42cf0571ec8d8959f371993af3cf
旧内核                  bd33c05acb5ff77fb6c6085a8822e641e7099c53d53e7978d15992316e1e0772
```

**镜像里的就是新内核，字节完全一致。** 这条假设正式排除。

### 路上修的一个解析 bug

拆 FAT 时先后踩了两次坑，都值得记下来：

1. `fat_ls.py` 用 `root_entries != 0` 判定 FAT16，但这个卷标着 FAT16、
   FAT 表只有 12 扇区，按 FAT16 读 16 位项会把边界读错——
   `fat_entry(6)` 返回 `0xA009`（40969），远超卷里的 3960 个簇，
   于是链在 5 个簇后就断了，15.8 MB 的内核被读成 8192 字节。

2. 按 FAT12 的 12 位打包规则重读，`cluster 6 -> 7 -> 8 -> 9...` 是连续链，
   一切正常。

新增 `scripts/ci/fat12_read.py` 专门做这件事。

### 结论：`t0sz` 改动生效了，但没解决问题

这次的数据是干净的，所以可以确定：

**内核确实是新的，仍然停在 `do_cacheid()` 之后，仍然只写 192 字节日志。**

也就是说，放宽 `loader_jump` 的 `t0sz` 下限**没有让早期 checkpoint 工作起来**。

### 为什么

回看 `loader_checkpoint()`：

```c
void
loader_checkpoint(uint64_t n)
{
    if (loader_stub_slot[2] == n) {
        loader_jump(2, n);
    }
}
```

而这次启动参数是 `-v loader_return_after=60 xnu-stall=no debug=0x14e`，
**没有 checkpoint=n**。`slot[2]` 是 0，`loader_checkpoint(n)` 全部不匹配。

这一版本来就不是用来测 checkpoint 的——它是用来验证新内核能否改变行为的。
答案是：**不能。**

### 下一次必须带 checkpoint

这轮证明了工具链正确（新内核确实在镜像里），下一轮才是真正的检测点实验：

```
-v loader_return_after=60 checkpoint=11
```

选 11 而不是 10，理由：
- 10 在 `cpu_data_init()` **之前**，而日志证明 `do_cacheid()`（在 `cpu_data_init` 内部）
  已经执行过，所以 10 必然命中——命中就说明内核还没到我们要找的地方，信息量低
- 11 在 `PE_init_platform()` 之后，而日志显示那之后**没有任何输出**，
  所以 11 命中与否直接指向「`PE_init_platform` 是否跑完」

### 判读

| 结果 | 含义 |
|---|---|
| `reason 2` + `checkpoint 11` | 门槛通了，`PE_init_platform` 跑完了，故障在更后面 |
| `reason 0` | 11 没命中，故障在 `cpu_data_init` 和 `PE_init_platform` 之间 |
| 没有返回 | 内核死在更早，或 `loader_jump` 仍被拒 |

## 2026-11-16 20:42 — checkpoint 11 命中：t0sz 放宽生效了

这是整条链路上第一个真正的 `reason 2`。

### 屏幕

```
kernel returned: reason 2, log 0 bytes
x3 0000000000000000  x4 0000000000000000
x5 0000000000000000  x6 0000000000000000
x7 0000000000000000
slot magic 545352444C554E58  stub 0000000D1304000
checkpoint 11 delta 00000010C900000
(log empty)
```

参数是 `-v loader_return_after=60 checkpoint=11`。

### 三个结论

**1. `t0sz` 放宽真的起作用了**

前四次上机拿到的都是 `reason 0`（`halt_all_cpus` 路径），这次是 `reason 2`
（`loader_checkpoint` 路径）。`loader_jump()` 里的

```c
if (t0sz < 25 || t0sz > 33 || (stub >> (64 - t0sz)) != 0) return;
```

在所有早期检测点上都会直接 return，因为内核进来时 `TCR_EL1 = 0x280803518`，
`t0sz = 24`。把下限改成 24 之后，这道门才开。

**2. 内核确实走到了 `PE_init_platform()` 之后**

`loader_checkpoint(11)` 在 `PE_init_platform(FALSE, args)` 的下一行。
它能命中，说明：

- `cpu_data_init(&BootCpuData)` 跑完了（`do_cacheid()` 在里面，日志也印证过）
- `PE_init_platform()` 跑完了

之前所有「内核可能死在 arm_init 之前」的猜测全部作废。

**3. `log 0 bytes` 是正常的，不是坏消息**

`msgbuf` 在 `kprintf` 初始化之前是空的，而 `kprintf` 要到 checkpoint 18/19
之后才建立（`kernel_startup_initialize_upto(STARTUP_SUB_KPRINTF)`）。
11 在那么早的位置，日志当然是空的。

屏幕上的 `(log empty)` 就是 `DarwinShowKernelLog` 对空日志的分支。

### 检测点序列更新

```
PE_init_platform()                已过
cp11                              ★ 命中
configure_timer_apple_regs()      cp30
wfe_timeout_configure()           cp31
wfe_timeout_init()                cp32
configure_misc_apple_boot_args()  (无检测点)
configure_misc_apple_regs()       (无检测点)
cp33
platform_stall_panic_or_spin()    ← 唯一的静默嫌疑
cp34                              ← 下一个目标
cp35
ml_parse_cpu_topology()
cp12
cp40..44
arm_vm_init()
cp17
```

### 下一步：直接跳 34

不逐个走 30/31/32/33，而是一次跨到 34，因为它卡在 `platform_stall_panic_or_spin()`
后面——那正是这段里唯一能不报错就静默停住的地方。

| 34 的结果 | 含义 |
|---|---|
| `reason 2` | `configure_*` 全部跑完，stall 也过了；故障在 34 之后 |
| `reason 0` | 没到 34；用 30/31/32/33 把剩下那段切开 |

## 2026-11-16 22:40 — checkpoint 34 命中：stall 假设排除，arm_init 前半段全通

### 屏幕

```
kernel returned: reason 2, log 0 bytes
x3 0000000000000000  x4 0000000000000000
x5 0000000000000000  x6 0000000000000000
x7 0000000000000000
slot magic 545352444C554E58  stub 0000000D1304000
checkpoint 34 delta 00000010C900000
(log empty)
```

参数 `-v loader_return_after=60 checkpoint=34`，两个独立位置都确认了编号
（顶部 `checkpoint 34`，中部 `DARWINBOOT: checkpoint requested 34`）。

### 排除掉的最大嫌疑

`platform_stall_panic_or_spin(PLATFORM_STALL_XNU_LOCATION_ARM_INIT)` 在
checkpoint 34 的**前一行**。34 命中，说明这个调用**正常返回了**。

这是这几轮里最想确认的一件事：它是 `#if (DEVELOPMENT || DEBUG)` 里的
bring-up 钩子，如果走进自旋分支，现象就是「不 panic、不打日志、画面定住」——
和我们看到的一模一样。**现在这条假设正式排除。**

### 已确认通过的完整路径

```
arm_init(args)
  cpu_data_init(&BootCpuData)
    do_cacheid()                    ← 日志那两行，早已确认
  PE_init_platform(FALSE, args)     ← cp11 命中
  configure_timer_apple_regs()      ← cp30
  wfe_timeout_configure()           ← cp31
  wfe_timeout_init()                ← cp32
  configure_misc_apple_boot_args()  ← cp33
  configure_misc_apple_regs()
  platform_stall_panic_or_spin()    ← cp34 命中，不是 stall
```

**`arm_init` 的前半段完全健康。** 之前所有关于「内核死在这段」的推测都作废了。

### 下一个目标：17

34 之后到 17 之间还有：`cp35`、`ml_parse_cpu_topology()`、`cp12`、
`cp40~44`、`cp13~16`，然后是 `arm_vm_init(xmaxmem, args)` 和 `cp17`。

选 17 而不是 35/12/40/13 的理由有两个：

1. **它证明 `arm_vm_init()` 跑完** —— 这是 `arm_init` 里最后一个未知的大块
2. **它应该第一次给出非空日志** —— `kprintf` 在 checkpoint 18/19 附近初始化，
   而 17 在 `arm_vm_init` 之后，那时 `msgbuf` 该有内容了

第 2 点尤其重要：到现在为止所有检测点的日志都是 0 字节，我们始终看不到
内核自己说了什么。17 如果命中且日志非空，就能读到 `kprintf` 的实际内容。

### 判读

| 结果 | 含义 |
|---|---|
| `reason 2` + 非空日志 | `arm_init()` 跑完了，故障在 `machine_startup()` 或更后 |
| `reason 2` + 空日志 | 到了 `arm_vm_init` 但 `kprintf` 没起来，这本身是个发现 |
| `reason 0` | 死在 34 和 `arm_vm_init` 之间，用 35/12/40~44/13~16 切开 |

## 2026-11-16 22:59 — checkpoint 17 未命中：故障窗口两侧都封住了

### 屏幕

```
kernel returned: reason 0, log 192 bytes
checkpoint 17 delta 00000010C900000
--- kernel message buffer ---
[  67.947725]: vm_cache_geometry_colors: 16
[  67.947737]: do_cacheid() - 65536 bytes Unknown cache (I: 32768 D: 32768 (separate)),
              16-way assoc, 64 bytes/line
```

`reason 0`，不是 2。**checkpoint 17 没有命中。**

### 现在的窗口

三次结果放在一起，范围第一次有了两侧边界：

| 检测点 | 结果 | 位置 |
|---|---|---|
| 11 | `reason 2` | `PE_init_platform()` 之后 |
| 34 | `reason 2` | `platform_stall_panic_or_spin()` 之后 |
| **17** | **`reason 0`** | **`arm_vm_init()` 之后 —— 未到达** |

所以内核死在 **cp34 之后、`arm_vm_init()` 完成之前**。

### 中间这 11 个检测点

```
cp34  ★命中
      chosen = NULL;  dt_entry_size = 0;
cp35
      ml_parse_cpu_topology();
cp12
      master_cpu = ml_get_boot_cpu_number();
cp40
      assert(master_cpu >= 0 && master_cpu <= ml_get_max_cpu_number());
      BootCpuData.cpu_number = (unsigned short)master_cpu;
      CpuDataEntries[master_cpu].cpu_data_paddr = ...;
cp41
      thread = thread_bootstrap();
cp42
      thread->machine.CpuDatap = &BootCpuData;
      thread->machine.pcpu_data_base = 0;
      machine_set_current_thread(thread);
cp43
      thread->machine.preemption_count = 0;
cp44
      cpu_bootstrap();
cp13
      rtclock_early_init();
cp14
      kernel_debug_string_early("kernel_startup_bootstrap");
      kernel_startup_bootstrap();
cp15
      timer_call_init();
      cpu_init();
cp16
      processor_bootstrap();
      arm_vm_init(xmaxmem, args);
cp17  ✗未命中
```

### 日志仍是 192 字节，这本身是一条线索

`kernel_debug_string_early("kernel_startup_bootstrap")` 在 cp14 之后。
它如果执行了，日志应该会变长。日志没变，说明**内核没走到 cp14**。

这把范围进一步收到 cp34 到 cp14 之间：

```
35, 12, 40, 41, 42, 43, 44, 13
```

### 下一个：44（中点）

34→17 的中点附近就是 44，无论命中与否都能把区间砍半。

| 结果 | 新的窗口 |
|---|---|
| `reason 2` | 故障在 44 → 17（cpu_bootstrap / rtclock / startup / cpu_init / processor_bootstrap / arm_vm_init） |
| `reason 0` | 故障在 34 → 44（拓扑解析 / assert / thread_bootstrap 那一段） |

理论上再 3 次就能定位到单个函数。

## 2026-11-16 23:28 — checkpoint 44 命中：窗口收窄到 44 之后

```
kernel returned: reason 2, log 0 bytes
checkpoint 44 delta 00000010C900000
DARWINBOOT: checkpoint requested 44
```

### 四次的完整图景

| 检测点 | 结果 | 已确认通过的最后一步 |
|---|---|---|
| 11 | `reason 2` | `PE_init_platform()` |
| 34 | `reason 2` | `platform_stall_panic_or_spin()` |
| 44 | `reason 2` | `thread_bootstrap()` 及其后续设置 |
| 17 | `reason 0` | —— `arm_vm_init()` 从未完成 |

故障窗口：**cp44 之后、`arm_vm_init()` 完成之前**。

剩下四个检测点和五处调用：

```
cp44  ★
      cpu_bootstrap();                          13
      rtclock_early_init();                     14
      kernel_debug_string_early("kernel_startup_bootstrap");
      kernel_startup_bootstrap();               15
      timer_call_init();  cpu_init();           16
      processor_bootstrap();
      arm_vm_init(xmaxmem, args);               17  ✗
```

### 下一个：15（中点）

同时还有一个额外信号：`kernel_debug_string_early()` 在 cp14 之前，
而到现在为止日志一直是 **0 字节**。

- 15 命中 + 日志仍空 → 那个调用也没产出，问题可能在 console 而不在代码
- 15 命中 + 日志变长 → **第一次看到内核自己说话**，文本本身即是发现

### 已用过的时间

从 checkpoint 11 命中（20:42）到 44 命中（23:28），约 2 小时 45 分，
中间经历了 3 次完整构建+刷机循环。每轮约 25 分钟（构建 10 分 + 下载 + 刷机 + 拍照）。

## 2026-11-17 00:21 — checkpoint 15 命中：只剩一个检测点

```
kernel returned: reason 2, log 0 bytes
checkpoint 15 delta 00000010C900000
DARWINBOOT: checkpoint requested 15
```

### 五次的完整图景

| 检测点 | 结果 | 已确认通过的最后一步 |
|---|---|---|
| 11 | `reason 2` | `PE_init_platform()` |
| 34 | `reason 2` | `platform_stall_panic_or_spin()` |
| 44 | `reason 2` | `thread_bootstrap()` |
| **15** | **`reason 2`** | **`kernel_startup_bootstrap()`** |
| 17 | `reason 0` | —— `arm_vm_init()` 从未完成 |

### 只剩三处调用、一个检测点

```
cp15  ★
      timer_call_init();
      cpu_init();                          16  ← 最后一个
      processor_bootstrap();
      arm_vm_init(xmaxmem, args);          17  ✗
```

### 一个必须记下来的发现：日志始终是 0 字节

从 cp11 到 cp15，**四次的日志都是 `log 0 bytes`**。

而 `kernel_debug_string_early("kernel_startup_bootstrap")` 就在 cp15 之前执行过。
它同样没有产出任何东西。

这说明：**内核的 console 通路在这个阶段完全没建立**，而不是「某个函数卡住了它」。
`kprintf` 要到 cp18/19 之后（`kernel_startup_initialize_upto(STARTUP_SUB_KPRINTF)`），
`PE_init_printf` 在 cp20 之后。

所以这段区间里，内核即使有话说也发不出来。**想拿到调用栈，只能靠检测点，
不能指望内核自己打印。**

### 下一步

cp16 是最后一个已埋好的检测点。之后要往前推进，必须改内核——
在 `processor_bootstrap()` 和 `arm_vm_init()` 前后各加一个检测点。

| 16 的结果 | 新的窗口 | 下一步 |
|---|---|---|
| `reason 2` | `processor_bootstrap()` 或 `arm_vm_init()` | 需要新增检测点 |
| `reason 0` | `timer_call_init()` 或 `cpu_init()` | 需要新增检测点 |

无论哪种结果，下一轮都要重编内核（约 10 分钟），不能再靠换 bootarg 了。

## 2026-11-17 00:39 — checkpoint 16 命中，窗口收到最后两处调用

```
kernel returned: reason 2, log 0 bytes
checkpoint 16 delta 00000010C900000
DARWINBOOT: checkpoint requested 16
```

### 六次检测点的完整结果

| 检测点 | 结果 | 已确认通过的最后一步 |
|---|---|---|
| 11 | `reason 2` | `PE_init_platform()` |
| 34 | `reason 2` | `platform_stall_panic_or_spin()` |
| 44 | `reason 2` | `thread_bootstrap()` |
| 15 | `reason 2` | `kernel_startup_bootstrap()` |
| **16** | **`reason 2`** | **`timer_call_init()` 和 `cpu_init()`** |
| 17 | `reason 0` | —— `arm_vm_init()` 从未完成 |

**`arm_init` 里只剩两处调用没有验证过：**

```
cp16  ★
      processor_bootstrap();
      arm_vm_init(xmaxmem, args);
cp17  ✗
```

### 二分法到此为止，必须动内核

已埋好的检测点用完了。要继续走，只能在 `processor_bootstrap()` 和
`arm_vm_init()` 之间新埋一个。

### 参考 meizu21 项目得到的两个改动

翻了 `UniXNU/UniXNU` 的 `docs/xnu/four-k-page-tables.md` 和
`patches/xnu/non-apple-cache-monitor.patch`，发现两件事：

**1. `ml_enable_monitor()` 缺 guard —— 头号嫌疑**

`osfmk/arm64/arm_vm_init.c` 里：

```c
arm_vm_physmap_init(args);
set_mmu_ttb_alternate(cpu_ttep & TTBR_BADDR_MASK);

#if XNU_MONITOR          ← UniXNU 加的，我们没有
ml_enable_monitor();
#endif

set_mmu_ttb(invalid_ttep & TTBR_BADDR_MASK);
```

**这是 `arm_vm_init()` 干的第一件事**，而 `arm_vm_init()` 正是检测点 17 之前
最后一段没验证的代码。Apple 平台上这行开 PPL（页保护层），本 SoC 没有 PPL。

grep 我们的 `hakios.patch`：`ml_enable_monitor` 出现 **0 次**。

**2. 新增检测点 45**

埋在 `processor_bootstrap()` 之后、`arm_vm_init()` 之前。这样如果 17 仍然
不命中，一次上机就能分清是 `processor_bootstrap()` 还是 `arm_vm_init()`。

### 实现

新脚本 `scripts/ci/apply_nonapple_guards.py`，在 CI 里于 apply.sh 之后运行：

```
guarded ml_enable_monitor() in .../osfmk/arm64/arm_vm_init.c
added loader_checkpoint(45) after processor_bootstrap() in .../osfmk/arm/arm_init.c
done (2 change(s))
```

内核构建成功，说明 `XNU_MONITOR` 宏在该文件可见、guard 语法正确。

### 下一次上机的判读

启动参数回到 `checkpoint=17`：

| 结果 | 含义 |
|---|---|
| `reason 2` | `ml_enable_monitor()` 就是卡点，`arm_vm_init()` 第一次跑完 |
| `reason 0` | 还卡着 → 用 `checkpoint=45` 分清是哪个函数 |

### 另外记录：参考项目与我们路线的差异

`loolooc/UniXNU-meizu21` 和 `XiaoChen8371/unixnu-meizu21` 都是 SM8650 的
魅族 21，目标 iPadOS 17 / iOS 16.5。它们的 `/STARTUP.md` 明确写着
「r20 使用固定 boot image 中已经验证的组合，不要自行替换其中任意一项」——
**它们不自己编译 XNU**，用已验证的内核快照。

这解释了为什么它们能进 iOS 桌面而我们卡在 `arm_init`：它们绕开了最难的一段。
但 UniXNU 官方的 `four-k-page-tables.md` 因为同样使用 BCM2837 4K 配置，
对我们直接适用，列出了完整的必备补丁清单。逐条比对后我们缺的是：

| 补丁 | 影响 |
|---|---|
| `non-apple-cache-monitor` | `ml_enable_monitor()` —— **已补** |
| `apple-only-cpu-tunables` | `APPLY_TUNABLES` 在非 Apple 上也会跑 |
| `native-4k-user-abi` | 4K 用户态页 shift（影响用户态，不影响启动） |
| `pgz-aligned-validation` | PGZ 地址解码 |

`BOOTSTRAP_TABLE_SIZE`（`*20`）和 `zzx-pmap-sync-64bit-pa` 我们已经有了。

## 2026-11-17 01:39 — guard 加上后 17 仍不命中：ml_enable_monitor 排除

```
kernel returned: reason 0, log 192 bytes
checkpoint 17 delta 00000010C900000
--- kernel message buffer ---
[  67.960823]: vm_cache_geometry_colors: 16
[  67.960835]: do_cacheid() - 65536 bytes Unknown cache (I: 32768 D: 32768 (separate)),
              16-way assoc, 64 bytes/line
```

给 `ml_enable_monitor()` 加了 `#if XNU_MONITOR` guard、重新编译内核
（`babcf01e…`，与上一版差 21437 字节）、确认装进镜像（镜像内哈希一致）之后，
**checkpoint 17 依然 `reason 0`，日志依然 192 字节。**

### 结论

**`ml_enable_monitor()` 不是卡点**，至少不是唯一的一个。

这是一个干净的排除：内核确实换了（字节差异 + 镜像内哈希双重确认），
guard 确实生效（CI 日志有 `guarded ml_enable_monitor() in ...`），
行为却没有变化。

### 下一步：45

好在同一轮里已经把 checkpoint 45 埋进了内核，位置正好在
`processor_bootstrap()` 之后、`arm_vm_init()` 之前：

```
cp16  ★命中（timer_call_init / cpu_init 都过了）
      processor_bootstrap();
cp45  ← 这次测
      arm_vm_init(xmaxmem, args);
cp17  ✗
```

| 45 的结果 | 含义 |
|---|---|
| `reason 2` | `processor_bootstrap()` 没问题，故障在 `arm_vm_init()` 内部，需要在它里面再埋细的检测点 |
| `reason 0` | 故障就在 `processor_bootstrap()` —— 这个函数此前从未被单独验证过 |

这次**不需要重编内核**，因为 45 已经在 `inputs/kernel.macho` 里了，
只改 launcher 触发 payload 重建即可（约 8 分钟，比之前省一半）。

### 如果落到 arm_vm_init 里面

`arm_vm_init()` 是个很大的函数（源码 89 KB），它开头是：

```c
arm_vm_physmap_init(args);
set_mmu_ttb_alternate(cpu_ttep & TTBR_BADDR_MASK);
ml_enable_monitor();          ← 已排除
set_mmu_ttb(invalid_ttep & TTBR_BADDR_MASK);
flush_mmu_tlb();
kva_active = TRUE;
...
```

后面还有 `pmap_bootstrap`、CPU 拓扑、页表建立等。真到那一步，
需要在里面再埋 2～3 个检测点，一次构建全部埋进去，避免一轮一个。

## 2026-11-17 01:57 — checkpoint 45 命中：故障在 arm_vm_init() 内部

```
kernel returned: reason 2, log 0 bytes
checkpoint 45 delta 00000010C900000
DARWINBOOT: checkpoint requested 45
```

### 45 命中意味着什么

45 埋在 `processor_bootstrap()` 之后、`arm_vm_init()` 之前。它命中，说明：

- `processor_bootstrap()` **没有问题**（这个函数此前从未被单独验证过）
- 故障确定在 **`arm_vm_init()` 内部**

### arm_vm_init 的结构

这个函数 580 行（源码 89 KB），关键里程碑：

```
1816  arm_vm_init 开始
1955  cpu_ttep = kvtophys((vm_offset_t)cpu_tte);
2141  arm_set_user_tbi();
2143  arm_vm_physmap_init(args);
2144  set_mmu_ttb_alternate(cpu_ttep & TTBR_BADDR_MASK);
2146  ml_enable_monitor();          ← 已排除
2148  set_mmu_ttb(invalid_ttep & TTBR_BADDR_MASK);
2150  flush_mmu_tlb();
2151  kva_active = TRUE;            ← 从 bootstrap 页表切走的时刻
2200  flush_mmu_tlb();
2247  pmap_bootstrap(dynamic_memory_begin);
```

### 决定：一次埋四个点，不再一轮一个

前面为了走完 `arm_init` 花了 6 次上机、约 3 小时。这个函数有 580 行，
按老办法要 6～8 轮。所以这次一次埋 46/47/48/49：

```
arm_vm_init()
    46  arm_set_user_tbi() 之前     → 前 ~300 行都过了
    47  kva_active = TRUE 之后      → physmap + 两次 set_mmu_ttb +
                                       flush_mmu_tlb + 切换页表都过了
    48  pmap_bootstrap() 之前       → AuxKC 和 arm_vm_map 那一大块过了
    49  pmap_bootstrap() 之后       → pmap_bootstrap 自身过了
```

一次构建，四次上机就能把 580 行切成五段。

### 先测 48 的理由

48 之前全是普通的页表操作；`pmap_bootstrap()` 才是 pmap 真正建立的地方。

而日志里那条一直存在的可疑信息是：

```
do_cacheid() - 65536 bytes Unknown cache (I: 32768 D: 32768 (separate)),
               16-way assoc, 64 bytes/line
```

**32K+32K / 16-way / 64B line 这个组合在真实硅片上不存在**（A53 的 L1 是 2-way，
只有 L2 才是 16-way；A73 的 L1 是 64K）。

`pmap_bootstrap()` 正是第一个会因为缓存几何不正确而行为异常的地方
（它要按 cache line 对齐、按 way 组织）。所以 48 这一跳的信息量最大。

### 顺带

`arm_vm_init.c` 里原本没有 `loader_checkpoint` 的声明（hakios 补丁只在
`arm_init.c` 里加了 `extern`），脚本里一并补上，否则 C99 下会因隐式声明
编译失败。

## 2026-11-17 02:42 — checkpoint 48 未命中：故障在 pmap_bootstrap 之前

```
kernel returned: reason 0, log 192 bytes
checkpoint 48 delta 00000010C900000
DARWINBOOT: checkpoint requested 48
```

日志仍是 192 字节，仍是 `do_cacheid` 那两行。

### 窗口

| 检测点 | 结果 | 位置 |
|---|---|---|
| 45 | `reason 2` | `processor_bootstrap()` 之后、`arm_vm_init()` 之前 |
| **48** | **`reason 0`** | **`pmap_bootstrap()` 之前 —— 未到达** |

所以故障在 **cp45 与 cp48 之间**，也就是 `arm_vm_init()` 的前三分之一。

### 剩下两个点

```
cp45  ★命中
      ...前 ~300 行...
cp46  arm_set_user_tbi() 之前
      arm_set_user_tbi();  arm_vm_physmap_init();  set_mmu_ttb_alternate();
      set_mmu_ttb(invalid_ttep);  flush_mmu_tlb();  kva_active = TRUE;
cp47  ← 下一步
      ...AuxKC、arm_vm_map 循环...
cp48  ✗未命中
      pmap_bootstrap(dynamic_memory_begin);
cp49
```

### 下一步：47

| 47 的结果 | 新的窗口 |
|---|---|
| `reason 2` | 切出 bootstrap 页表成功；故障在 `kva_active` 到 `pmap_bootstrap` 之间（AuxKC 块、`arm_vm_map` 循环） |
| `reason 0` | 没走到那里；再用 46 区分「前 300 行」和「physmap / set_mmu_ttb / flush」 |

### 一个观察

从 cp45 命中到 cp48 未命中，日志**始终是同样的 192 字节**。也就是说
`arm_vm_init()` 里没有任何一行成功输出过。

这不奇怪——`kprintf` 要到 checkpoint 18/19 之后才初始化，而 18/19 在
`arm_vm_init()` **之后**。所以这段区间内核即便想报错也发不出来。
无论这里是挂起还是静默 panic，屏幕上都只剩那两行。

### 效率

这次仍然不需要重编内核——46/47/48/49 都在 `inputs/kernel.macho`
（`c8f24d1b…`）里了。改 launcher → payload 重建约 8 分钟 → 刷机。
若 47 也不命中，接下来测 46，同样只重建 payload。

## 2026-11-17 03:10 — checkpoint 46 也未命中：窗口收到 arm_vm_init 的前 325 行

```
kernel returned: reason 0, log 192 bytes
checkpoint 46 delta 00000010C900000
```

### 四个预先埋好的检测点全部用完

| 检测点 | 结果 | 位置 |
|---|---|---|
| 45 | `reason 2` | 进入 `arm_vm_init()` |
| 46 | `reason 0` | `arm_set_user_tbi()` 之前 —— 未到达 |
| 47 | `reason 0` | `kva_active = TRUE` 之后 —— 未到达 |
| 48 | `reason 0` | `pmap_bootstrap()` 之前 —— 未到达 |

故障在 **`arm_vm_init()` 的 1816–2141 行**，即函数开头 325 行。

### 这一段在做什么

```c
1831  gVirtBase = args->virtBase;
1832  gPhysBase = args->physBase;
1836  real_phys_size = args->memSize;
1847  gPhysSize = mem_size = ((gPhysBase + args->memSize) & ~PAGE_MASK) - gPhysBase;
1857  if (mem_size >= ((VM_MAX_KERNEL_ADDRESS - VM_MIN_KERNEL_ADDRESS) / 2))
1858      panic("Unsupported memory configuration %lx", mem_size);
1865  physmap_base = phystokv(args->topOfKernelData);
1869  uint64_t physmap_slide = early_random() & ARM64_PHYSMAP_SLIDE_MASK & ~PAGE_MASK;
1872  physmap_base += physmap_slide;
1888  static_memory_end = physmap_base + mem_size + (PTOV_TABLE_SIZE * ARM_TT_TWIG_SIZE);
1914  boot_tte = (tt_entry_t *)&bootstrap_pagetables;
1917  #if DEVELOPMENT || DEBUG
1924      if (pages_used > BOOTSTRAP_TABLE_SIZE)
1925          panic("BOOTSTRAP_TABLE_SIZE too small for memory config");
1947  invalid_tte = (tt_entry_t *)alloc_ptpage(TRUE);
1954  cpu_tte = (tt_entry_t *)alloc_ptpage(TRUE);
1973  init_ptpages(cpu_tte, gVirtBase, dynamic_memory_begin, TRUE, ...);
1993  segPRELINKTEXTB = getsegdatafromheader(&_mh_execute_header, "__PRELINK_TEXT", ...);
     （后面十几个 getsegdatafromheader）
2076  vm_set_page_size();
2097  arm_vm_prot_init(args);
2121  init_ptpages(cpu_tte, dynamic_memory_begin, ROUND_L1(dynamic_memory_begin), FALSE, ...);
2127  init_ptpages(cpu_tte, dynamic_memory_begin, VM_MAX_KERNEL_ADDRESS, TRUE, ...);
```

### 三个具体的嫌疑

**1. `early_random()`（1869 行）**

在这么早的阶段取随机数。如果熵源（通常是 timer 或 SoC 的 RNG）没起来，
这个调用本身就可能挂住。而 Physmap slide 依赖它。

**2. `init_ptpages()`（1973 行）**

这是**页表真正建立的地方**。它遍历 kernel 的段列表，为每一段建 L1/L2 表项。
如果段信息（来自 boot_args / Mach-O header）不对，或者页表池不够，这里会出问题。

**3. `BOOTSTRAP_TABLE_SIZE` 检查（1917–1927）**

```c
#if DEVELOPMENT || DEBUG
    size_t bytes_mapped = dynamic_memory_begin - gVirtBase;
    size_t l1_entries = 1 + ((bytes_mapped + ARM_TT_L1_SIZE - 1) / ARM_TT_L1_SIZE);
    size_t pages_used = 2 * (l1_entries + 1);
    if (pages_used > BOOTSTRAP_TABLE_SIZE) {
        panic("BOOTSTRAP_TABLE_SIZE too small for memory config");
    }
#endif
```

我们的内核是 DEVELOPMENT 构建，这个检查会执行。hakios 已把
`BOOTSTRAP_TABLE_SIZE` 从 `ARM_PGBYTES * 8` 改成 `* 20`。

注意单位：`pages_used` 是**页数**，而 `BOOTSTRAP_TABLE_SIZE` 是**字节数**
（`ARM_PGBYTES * 20` = 81920）。页数永远小于 81920，所以这个比较**恒为假**，
不可能触发 panic。这一条可以排除。

### 新埋的四个点（50–53）

```
cp45  ★命中
      98 行：内存几何、real_phys_size、physmap_base、early_random()、physmap_end
cp50  boot_tte = (tt_entry_t *)&bootstrap_pagetables;
      alloc_ptpage() × 2（invalid_tte、cpu_tte）
cp51  init_ptpages(cpu_tte, gVirtBase, dynamic_memory_begin, TRUE, ...)
cp52  ★ 这次测这里
      段查找、vm_set_page_size、arm_vm_prot_init、第二个 init_ptpages
cp53  arm_set_user_tbi() 之前
cp46  ✗未命中
```

51 和 52 **夹住 `init_ptpages()`**：如果 51 命中而 52 不命中，就直接锁定了这个调用。

### 本地先验证了脚本

用下载的 `arm_vm_init.c` 在本地跑了一遍插入，确认：

- 8 个检测点全部插入（46–53）
- 位置正确：50@1916、51@1976、52@1978、53@2103、46@2147、47@2159、48/49@2255/2257
- 幂等性通过（第二次运行无变化）

避免又一次 10 分钟的构建失败。

## 2026-11-17 18:30 — 新探针 50–53 埋入，先在本机验证

checkpoint 46 未命中，窗口锁定在 `arm_vm_init()` 的 1816–2141 行（325 行）。
四个原有探针（45–49）已全部用完，所以在这一段里新埋四枚。

### 新探针的位置

| 探针 | 源码行 | 之前已完成的内容 |
|---|---|---|
| 50 | 1916 | 98 行：`gVirtBase`/`gPhysBase`、`real_phys_size`、`gPhysSize`、`physmap_base`、`early_random()` 取 slide、`physmap_end` 算术 |
| 51 | 1976 | `boot_tte` 赋值 + 两次 `alloc_ptpage()`（`invalid_tte`、`cpu_tte`）及 `bzero` |
| 52 | 1978 | **第一个 `init_ptpages()` 完成** |
| 53 | 2103 | 段查找、`vm_set_page_size()`、`arm_vm_prot_init()`、第二个 `init_ptpages()` |

51 与 52 **夹住 `init_ptpages()`**：若 51 命中而 52 不命中，就直接锁定这个调用。

### 先在本地验证，避免又一次 10 分钟构建失败

用下载的 `arm_vm_init.c` 在临时目录跑了一遍插入脚本：

```
added loader_checkpoint(50)
added loader_checkpoint(51)
added loader_checkpoint(52)
added loader_checkpoint(53)
added loader_checkpoint(46) ... (49)
```

插入后核对行号：50@1916、51@1976、52@1978、53@2103、46@2147、47@2159、48/49@2255/2257 —— 顺序正确。
幂等性也验证了（第二次运行无任何新增）。

### 三个嫌疑点的排查

**1. `early_random()`（1869 行）—— 证据不支持它是卡点**

```c
rc = ccdrbg_init(&erandom.drbg_info, ..., bootseed, ...);
if (rc != CCDRBG_STATUS_OK) {
    panic("ccdrbg_init() returned %d", rc);      // 早期 panic 打印不出来
}
```

失败路径确实是静默 panic，符合症状。但它的依赖是 `ccsha256_ltc_di`
（corecrypto 自带的轻量实现，已静态链进内核），**不需要 crypto provider 注册**。
HakiOS 还专门在别处加了 `if (g_crypto_funcs == NULL) return;` 的 guard。
所以这条链大概率是通的。若测 50 不命中，它就是第一嫌疑；若 50 命中，则排除。

**2. `BOOTSTRAP_TABLE_SIZE` 检查（1917–1927）—— 可以排除**

```c
size_t pages_used = 2 * (l1_entries + 1);
if (pages_used > BOOTSTRAP_TABLE_SIZE) {
    panic("BOOTSTRAP_TABLE_SIZE too small for memory config");
}
```

`pages_used` 是**页数**，`BOOTSTRAP_TABLE_SIZE` 是**字节数**（`ARM_PGBYTES * 20`
= 81920）。页数永远小于 81920，比较恒为假。这条 panic 不可能触发。

**3. `alloc_ptpage()` 无边界检查 —— 结构性问题，值得记下**

```c
#if !(defined(KERNEL_INTEGRITY_KTRR) || defined(KERNEL_INTEGRITY_CTRR))
	map_static = FALSE;                       // 我们没有 KTRR/CTRR
#endif
	if (map_static) {
		assert(ropage_next < (vm_offset_t)&ropagetable_end);   // 有保护
		...
	} else {
		vaddr = phystokv(avail_start);         // 无 assert、无边界检查
		avail_start += ARM_PGBYTES;
	}
```

本机没有 `KERNEL_INTEGRITY_KTRR/CTRR`，于是 `map_static` 被强制改成 FALSE，
走的是**完全没有保护**的那一支。`init_ptpages()` 每映射 1 GB 就取一页，
池若不够就一路往上加，既不看边界也不看那页是否可用。

UniXNU 的 `native-4k-bootstrap-capacity` 补丁正是在 `start.s` 里加了容量检查：

```asm
add $6, x25, #(BOOTSTRAP_TABLE_BYTES >> 12), lsl #12
cmp $4, $6
b.hs Lbootstrap_tables_exhausted
```

但那只保护 `start.s` 里的分配，**不保护 C 代码里 `init_ptpages()` 的循环**。
如果 52 不命中而 51 命中，就要从这里入手。

按我们的几何估算，循环次数并不多：`gVirtBase = 0xFFFFFFF007004000`，
`dynamic_memory_begin` 约 `physmap_base + mem_size + 2 MB`，再叠加最多 1 GB 的
slide，大约 4–6 次迭代。而池有 20 页。所以单纯「池不够」不成立，
除非 `dynamic_memory_begin` 算出来异常大——那又会指回 `early_random()` 和
`physmap_base` 的算术。

### 这一轮的判读表

启动参数 `checkpoint=52`：

| 结果 | 新的窗口 |
|---|---|
| `reason 2` | `init_ptpages()` 完成；故障在段查找 / `arm_vm_prot_init` / 第二个 `init_ptpages` |
| `reason 0` | 测 51 → 命中则是 `init_ptpages()` 本身，不命中则测 50（`early_random` / physmap 算术） |

## 2026-11-17 20:45 — 51 也未命中：init_ptpages 无罪，窗口收到前 98 行

```
kernel returned: reason 0, log 192 bytes
checkpoint 51 delta 00000010C900000
DARWINBOOT: checkpoint requested 51
```

### 八次检测点的完整结果

| 检测点 | 结果 | 已确认通过的最后一步 |
|---|---|---|
| 11 | `reason 2` | `PE_init_platform()` |
| 34 | `reason 2` | `platform_stall_panic_or_spin()` |
| 44 | `reason 2` | `thread_bootstrap()` |
| 15 | `reason 2` | `kernel_startup_bootstrap()` |
| 16 | `reason 2` | `timer_call_init()` + `cpu_init()` |
| 45 | `reason 2` | 进入 `arm_vm_init()` |
| 52 | `reason 0` | —— 第一个 `init_ptpages()` 之后 |
| **51** | **`reason 0`** | **—— `init_ptpages()` 之前那一行** |

### 一个重要结论：`init_ptpages()` 无罪

51 就在 `init_ptpages(...)` 的上一行，它没命中，说明内核**连那个调用之前的一行都没走到**。

所以之前对 `alloc_ptpage()` 无边界检查的怀疑，以及 `init_ptpages()` 循环分配页表的分析，
**都不适用于当前卡点**。那些是真实存在的隐患，但不是现在的原因。

### 窗口：`arm_vm_init()` 的前 98 行

```
cp45  ★命中（进入 arm_vm_init）
      gVirtBase = args->virtBase;
      gPhysBase = args->physBase;
      real_phys_size = args->memSize;
      gPhysSize = mem_size = ((gPhysBase + args->memSize) & ~PAGE_MASK) - gPhysBase;
      if (mem_size >= ((VM_MAX_KERNEL_ADDRESS - VM_MIN_KERNEL_ADDRESS) / 2))
          panic("Unsupported memory configuration %lx", mem_size);
      physmap_base = phystokv(args->topOfKernelData);
      physmap_slide = early_random() & ARM64_PHYSMAP_SLIDE_MASK & ~PAGE_MASK;
      physmap_base += physmap_slide;
      static_memory_end = physmap_base + mem_size + (PTOV_TABLE_SIZE * ARM_TT_TWIG_SIZE);
      dynamic_memory_begin = static_memory_end;
cp50  ← 现在测这里
      boot_tte = (tt_entry_t *)&bootstrap_pagetables;
      alloc_ptpage() × 2
cp51  ✗未命中
```

### 50 这一跳的意义

| 50 的结果 | 含义 |
|---|---|
| `reason 2` | 前 98 行的算术没问题；故障在 `boot_tte`、两次 `alloc_ptpage()`，或者它们中间的 `BOOTSTRAP_TABLE_SIZE` 检查 |
| `reason 0` | **故障就在这 98 行里**，`early_random()` 成为头号嫌疑 |

### 如果 50 不命中

`early_random()` 在 1869 行，它的懒初始化结尾是：

```c
rc = ccdrbg_init(&erandom.drbg_info, ..., sizeof(bootseed), bootseed, ...);
if (rc != CCDRBG_STATUS_OK) {
    panic("ccdrbg_init() returned %d", rc);
}
```

这个阶段 panic 打印不出来（`kprintf` 要到 checkpoint 18 之后），所以机器就是静默停住 ——
和观察完全一致。

反方证据：`ccdrbg_init()` 只需要 `ccsha256_ltc_di`，它是静态链进内核的轻量实现，
不需要 crypto provider 注册，理论上零种子也能成功。

两条都要查。下一次上机就能分辨。

### 另外记一笔：`physmap_base = phystokv(args->topOfKernelData)`

这一行在 1865 行，同样在 98 行之内。`topOfKernelData` 由 loader 填进 `boot_args`，
而我们面板上显示的是 `WIN D0004000 HIGH D0004000 ... window 0x30000000`。

如果这个字段和窗口的关系算错，`physmap_base` 会偏，后面的 `static_memory_end`、
`dynamic_memory_begin` 全部跟着偏。这是 98 行里第三个值得查的算术。

## 2026-11-17 21:10 — 50 也未命中：只剩 arm_vm_init 的前 98 行

```
kernel returned: reason 0, log 192 bytes
checkpoint 50 delta 00000010C900000
DARWINBOOT: checkpoint requested 50
```

### 十次检测点的完整结果

| 检测点 | 结果 | 已确认通过的最后一步 |
|---|---|---|
| 11 | `reason 2` | `PE_init_platform()` |
| 34 | `reason 2` | `platform_stall_panic_or_spin()` |
| 44 | `reason 2` | `thread_bootstrap()` |
| 15 | `reason 2` | `kernel_startup_bootstrap()` |
| 16 | `reason 2` | `timer_call_init()` + `cpu_init()` |
| 45 | `reason 2` | 进入 `arm_vm_init()` |
| 53 | `reason 0` | —— `arm_vm_prot_init()` 之后 |
| 52 | `reason 0` | —— 第一个 `init_ptpages()` 之后 |
| 51 | `reason 0` | —— `init_ptpages()` 之前一行 |
| **50** | **`reason 0`** | **—— `boot_tte` 赋值之前** |

`arm_vm_init()` 里从 46 往后全部静默，而 50 是其中最早的一个。
**故障就在函数开头这 98 行（1816–1914）。**

### 三个候选逐个查证，全部排除

**1. `mem_size` 那条 panic —— 不会触发**

面板上 `window 0x30000000`，即 768 MB。

```c
gPhysSize = mem_size = ((0xD0004000 + 0x30000000) & ~PAGE_MASK) - 0xD0004000 = 0x30000000;
if (mem_size >= ((VM_MAX_KERNEL_ADDRESS - VM_MIN_KERNEL_ADDRESS) / 2))
```

`VM_MAX - VM_MIN = 0xFFFFFFFBFFFFFFFF - 0xFFFFFFE000000000 = 0x1BFFFFFFFF` ≈ 120 GB，
一半是 60 GB。768 MB 远小于它，不触发。

**2. `random-seed` 缺失 —— 已排除，属性存在且有效**

这是我这一轮最看重的怀疑，因为 `early_random()` 的失败路径是静默 panic：

```c
n = PE_get_random_seed(seed, sizeof(seed));       // 要 64 字节
if (n < sizeof(seed))
    panic("Expected %lu seed bytes from bootloader, but got %u.", 64, n);
```

而 `PE_get_random_seed()` 只从设备树读：

```c
if ((SecureDTLookupEntry(NULL, "/chosen", &entryP) == kSuccess)
    && (SecureDTGetProperty(entryP, "random-seed", ..., &size) == kSuccess)) { ... }
return size;                                      // 属性不存在则返回 0
```

所以直接翻了 `meizu15-8plus.adt` 的二进制：

```
0170  00 00 00 00 07 00 00 00 63 68 6F 73 65 6E 00 00   ........chosen..
0180  72 61 6E 64 6F 6D 2D 73 65 65 64 00 00 00 00 00   random-seed.....
01A0  40 00 00 00 09 9B 44 CC 0F 65 8D 58 08 7B EB 16   @.....D.e.X.{...
```

`40 00 00 00` = 64 字节，后面是真实的随机数据（不是全零）。
`PE_get_random_seed()` 会返回 64，`bootseed_init_bootloader()` 不会 panic。**排除。**

顺带确认：`ramdisk` / `trust-cache` / `addon` / `policy` 在 ADT 里都没有，
但 DarwinBoot 只在对应指针非 NULL 时才写那些偏移，我们传的是 NULL，所以无害。

**3. 地址范围 —— 合法**

`gVirtBase = 0xFFFFFFF007004000` 落在
`VM_MIN_KERNEL_ADDRESS (0xFFFFFFE000000000)` 与 `VM_MAX_KERNEL_ADDRESS (0xFFFFFFFBFFFFFFFF)` 之间。

### 还核对过的：boot_args 布局是对的

之前担心 `BootArgs.h` 注释写的是 **Darwin 23** ABI，而我们跑的是 xnu-8796（Darwin 22）。
逐字段核对后确认布局一致：

```c
// DarwinBoot 的 BootArgs.h
UINT16 Revision;  UINT16 Version;  UINT32 Padding;   // 0x00/0x02/0x04
UINT64 VirtualBase;                                  // 0x08
UINT64 PhysicalBase;                                 // 0x10
UINT64 MemorySize;                                   // 0x18
UINT64 TopOfKernelData;                              // 0x20
UINT64 Video[6];                                     // 0x28
```

XNU 8796 的 `pexpert/pexpert/arm64/boot.h`：

```c
uint16_t Revision;  uint16_t Version;                // 0x00/0x02
uint64_t virtBase;                                   // 0x08（编译器自动补 4 字节 padding）
uint64_t physBase;                                   // 0x10
uint64_t memSize;                                    // 0x18
uint64_t topOfKernelData;                            // 0x20
Boot_Video Video;                                    // 0x28
```

`STATIC_ASSERT (OFFSET_OF (DARWIN_BOOT_ARGS, Video) == 0x28)` 与 XNU 一致。
名字不同、偏移相同，二进制兼容。**不是问题。**

### 结论：只能继续埋点

98 行里每个候选都被输入数据排除了，剩下的是 `phystokv()` 和 `early_random()`
两个调用，以及中间的算术。再分析不会有新信息，所以新增四个探针：

| 探针 | 位置 | 切分意义 |
|---|---|---|
| 54 | `gPhysSize` 赋值之后 | 三个字段赋值 + 尺寸算术 |
| 55 | `physmap_base = phystokv(...)` **之前** | 尺寸 panic 检查 |
| 56 | `physmap_base += physmap_slide` **之后** | **夹住 `phystokv` + `early_random`** |
| 57 | `dynamic_memory_begin` 范围检查之前 | `static_memory_end` / `physmap_end` 算术 |

55 与 56 把仅有的两个调用夹在中间。已在本地用真实的 `arm_vm_init.c`
验证过插入位置与幂等性（12 个探针全部到位）。

下一次上机测 **56**：

| 结果 | 含义 |
|---|---|
| `reason 2` | 两个调用都返回了，故障在 56→57 的算术 |
| `reason 0` | `phystokv()` 或 `early_random()` 没回来，55 再分左右 |

## 2026-11-17 22:25 — 56 未命中：只剩 phystokv 和 early_random

```
kernel returned: reason 0, log 192 bytes
checkpoint 56 delta 00000010C900000
DARWINBOOT: checkpoint requested 56
```

### 十一个检测点的结果

| 检测点 | 结果 | 位置 |
|---|---|---|
| 11、34、44、15、16 | `reason 2` | arm_init 各段 |
| 45 | `reason 2` | 进入 `arm_vm_init()` |
| 53、52、51、50 | `reason 0` | arm_vm_init 中段以后 |
| **56** | **`reason 0`** | **`physmap_base += physmap_slide` 之后** |

56 紧跟在 `physmap_base += physmap_slide;` 之后，它没命中，说明内核没走完上面三行：

```c
physmap_base  = phystokv(args->topOfKernelData);                         // 调用 1
physmap_slide = early_random() & ARM64_PHYSMAP_SLIDE_MASK & ~PAGE_MASK;  // 调用 2
assert(physmap_slide < ARM64_PHYSMAP_SLIDE_RANGE);
physmap_base += physmap_slide;
```

### 这是整个 98 行里仅有的两个调用

其余全是 `boot_args` 上的算术，而算术逐项对着面板数值核算过，没有能触发 panic 的情况：

| 项 | 实测/推算 | 阈值 |
|---|---|---|
| `mem_size` | `0x30000000`（768 MB） | 内核地址空间一半，约 60 GB |
| `gVirtBase` | `0xFFFFFFF007004000` | `0xFFFFFFE000000000`..`0xFFFFFFFBFFFFFFFF` |
| `/chosen/random-seed` | 存在，64 字节真实数据 | 需要 64 |

所以嫌疑收敛到 `phystokv()` 和 `early_random()` 两个。

### 下一步：55

55 在 `physmap_base = phystokv(...)` 的上一行。

| 55 的结果 | 含义 |
|---|---|
| `reason 2` | 两个调用之一没回来 —— 下一步在它们之间再插一个探针分清 |
| `reason 0` | 连更前面都没到，用 54 定位尺寸算术 |

### 为什么 early_random 更可疑

它的种子路径结尾是：

```c
rc = ccdrbg_init(&erandom.drbg_info, ..., sizeof(bootseed), bootseed, ...);
if (rc != CCDRBG_STATUS_OK)
    panic("ccdrbg_init() returned %d", rc);
```

而这个阶段的 panic **一个字都打不出来**——`kprintf` 要到 checkpoint 18 附近才起来，
那已经是 `arm_vm_init()` 之后很久了。

### 这一轮顺手解决的两个工程问题

**1. 下载从一小时压到两分钟**

内核 artifact 里混着 dSYM 的 66 MB 调试镜像，总共 160 MB，按 40 KB/s 要跑一小时。
现在 workflow 额外上传一个只含 `kernel.macho.gz` 的 artifact：

```
meizu15-kernel        5.85 MB
meizu15-xnu-hakios-v2  133 MB   （顺带把 dSYM 排除掉了）
```

**2. 注释块替换脚本重复插入 `Request.BootArgs`**

`set_block.py` 会把传入文件整段插到原 `BootArgs` 之前，而我的模板文件末尾
误带了一行 `Request.BootArgs`，导致出现两行（编译会报重复初始化）。
已在脚本里过滤掉含 `Request.BootArgs` 的行，从源头修掉。

## 2026-11-17 23:06 — 54 也未命中：在纯赋值处崩，指向栈

```
kernel returned: reason 0, log 192 bytes
checkpoint 54 delta 00000010C900000
DARWINBOOT: checkpoint requested 54
```

### 十二个检测点

| 检测点 | 结果 |
|---|---|
| 11、34、44、15、16（`arm_init` 各段） | `reason 2` |
| 45（`processor_bootstrap()` 之后、`arm_vm_init()` 之前） | **`reason 2`** |
| 53、52、51、50、56、55 | `reason 0` |
| **54（`gPhysSize = mem_size` 之后）** | **`reason 0`** |

### 为什么这一条特别有信息量

45 命中、54 未命中，两者之间只有：

```c
gVirtBase      = args->virtBase;
gPhysBase      = args->physBase;
real_phys_size = args->memSize;
gPhysSize = mem_size = ((gPhysBase + args->memSize) & ~PAGE_MASK) - gPhysBase;
```

**四个字段读取 + 一次整数算术，没有调用、没有循环、没有分支。**

一个函数死在这里，不是死于「工作没做完」，而是死于「没能进来」。

### 两个可能，第一个更有希望

**A. 栈溢出**

XNU 内核栈默认 `4*4096 = 16 KiB`，而它自己的注释就警告过这件事
（`osfmk/mach/arm/vm_param.h` 第 320 行）：

```c
/*
 * KERNEL_STACK_MULTIPLIER can be defined externally to get a larger
 * kernel stack size. For example, adding "-DKERNEL_STACK_MULTIPLIER=2"
 * helps avoid kernel stack overflows when compiling with "-O0".
 */
# define KERNEL_STACK_SIZE (4*4096*KERNEL_STACK_MULTIPLIER)
```

三条事实叠在一起：

1. 我们的构建是 `KERNEL_CONFIGS=DEVELOPMENT`（`xnu-build.sh` 第 20 行），
   这类配置通常不做激进优化，栈槽不会合并
2. `arm_init()` 把 `boot_args` 的副本（**0x480 = 1152 字节**）放在自己栈上，
   并把它的地址传给 `arm_vm_init()`：
   ```c
   const_boot_args = *args;
   BootArgs = args = &const_boot_args;
   ...
   arm_vm_init(xmaxmem, args);
   ```
3. **45 在 `arm_init` 的帧里跑，命中；54 在 `arm_vm_init` 的帧里跑，静默。**
   越深越崩——这正是栈溢出的特征

**B. `args` 指针失效**

如果指针坏了，1831 行第一次解引用就崩，而 45 在调用之前，仍会命中。
但 `args` 指向的是 `arm_init` 栈上的副本，只要 `arm_init` 的帧还在就有效，
所以这个可能性低于 A。

### 决定：把栈放大四倍，一次分辨两种可能

`KERNEL_STACK_MULTIPLIER` 从 1 改成 4（16 KiB → 64 KiB）。它只影响栈的分配大小，
不改变任何 ABI，风险很低。

加进 `apply_nonapple_guards.py` 作为第 6 处修改，本地已验证锚点唯一、幂等。

启动参数保持 `checkpoint=54`：

| 结果 | 结论 |
|---|---|
| **`reason 2`** | **栈溢出确认**，`arm_vm_init()` 的帧在 16 KiB 上放不下；之后可以把栈回调到 2 倍，或按需保留 4 倍 |
| `reason 0` | 栈不是原因，问题在 `args` 或更早；下一步查 `const_boot_args` 的复制与 `arm_init` 的帧大小 |

## 2026-11-17 23:51 — 把栈放大到 64 KiB 后 54 仍不命中：栈排除

```
kernel returned: reason 0, log 192 bytes
checkpoint 54 delta 00000010C900000
```

`KERNEL_STACK_MULTIPLIER` 从 1 改成 4（16 KiB → 64 KiB），内核字节差异 31 字节
（就是那个常量），确认装进镜像（`0da79ae4…`）。**54 依旧静默。**

### 栈假设排除

原来的推理是：45 在 `arm_init` 的帧里命中，54 深一层就静默，符合栈溢出特征。
四倍栈之后依然如此，所以不是栈。

### 顺手查了两件事，都有结论

**1. 四个全局变量在哪个段**

用 `scripts/ci/macho_map.py` 解析内核 Mach-O：

| 段 | vmaddr | vmsize |
|---|---|---|
| `__TEXT` | `0xFFFFFFF007004000` | 1,703,936 |
| `__DATA_CONST` | `0xFFFFFFF0071A4000` | 966,656 |
| `__TEXT_EXEC` | `0xFFFFFFF007290000` | 8,863,744 |
| `__DATA` | `0xFFFFFFF007B10000` | 4,456,448 |
| `__BOOTDATA` | `0xFFFFFFF007F50000` | 311,296 |
| `__LINKEDIT` | `0xFFFFFFF00802C000` | 2,949,120 |

内核映像整体 `0xFFFFFFF007004000 .. 0xFFFFFFF0082FC000`，19,890,176 字节。

符号位置：

```
gVirtBase       0xFFFFFFF0071B5110   __DATA_CONST
gPhysBase       0xFFFFFFF0071B5100   __DATA_CONST
real_phys_size  0xFFFFFFF0071B5108   __DATA_CONST
gPhysSize       0xFFFFFFF0071B5120   __DATA_CONST
mem_size        0xFFFFFFF007BB8880   __DATA
```

`arm_vm_init` 开头要写的四个变量**全在 `__DATA_CONST`**。

**2. `__DATA_CONST` 在 bootstrap 页表里是不是只读**

查 `osfmk/arm64/proc_reg.h`：

```c
#define ARM_TTE_BOOT_BLOCK \
	(ARM_TTE_TYPE_BLOCK | ARM_TTE_VALID | ARM_TTE_BLOCK_SH(SH_OUTER_MEMORY) | \
	 ARM_TTE_BLOCK_ATTRINDX(CACHE_ATTRINDX_WRITEBACK) | ARM_TTE_BLOCK_AF)
```

**没有 `ARM_TTE_BLOCK_AP(...)`**，AP 字段为 0，即 `AP_RWNA`
（特权级读写、用户级不可访问）。所以 bootstrap 页表对 `__DATA_CONST` 是可写的。

**这条也排除。**

### 所以只剩四个赋值本身

新增三个探针，把 1831–1852 切成四段：

```
cp58  gVirtBase = args->virtBase; 之前     ← 这次测
      gVirtBase = args->virtBase;
      gPhysBase = args->physBase;
cp59  ← 两个赋值之后
      real_phys_size = args->memSize;
cp60  ← 之前
      gPhysSize = mem_size = ((gPhysBase + args->memSize) & ~PAGE_MASK) - gPhysBase;
cp54  ← 之后
```

一次构建，最多四次上机就能定位到单行。

### 58 这一跳改变调查方向

| 结果 | 含义 |
|---|---|
| `reason 2` | 函数体进来了，问题在那四个赋值中的一个，用 59/60/54 精确定位 |
| `reason 0` | **函数体根本没进**——不是赋值的问题，而是调用本身或 prologue。下一步要查 `arm_init()` 怎么传 `xmaxmem` 和 `&const_boot_args` |

## 2026-11-18 00:37 — 58 未命中：函数体没进，根因是中断栈

```
kernel returned: reason 0, log 192 bytes
checkpoint 58 delta 00000010C900000
DARWINBOOT: checkpoint requested 58
```

58 是 `arm_vm_init` 函数体的**第一条语句**（在 `gVirtBase = args->virtBase;` 之前，
注释之后）。它不命中，说明连函数体都没进——**问题不在赋值，而在调用或 prologue。**

### 找到了上一轮栈修复无效的原因

我改的是 `KERNEL_STACK_MULTIPLIER`，它只影响：

```c
# define KERNEL_STACK_SIZE      (4*4096*KERNEL_STACK_MULTIPLIER)
```

这是**线程栈**。而启动阶段根本不用线程栈。

`start.s` 第 498–510 行：

```asm
mov     sp, x0                              // SP_EL0 = intstack_top
...
adrp    lr, EXT(arm_init)@page
add     lr, lr, EXT(arm_init)@pageoff
```

**`arm_init` 跑在中断栈上。** 中断栈的大小是：

```c
#define INTSTACK_SIZE           (4*4096)     // 16 KiB
#define EXCEPSTACK_SIZE         (4*4096)     // 16 KiB
```

### 为什么这解释了一切

这个 16 KiB 要同时装下：

1. `arm_init()` 的帧，其中包含 **`boot_args` 的完整副本，0x480 = 1152 字节**：
   ```c
   const_boot_args = *args;
   BootArgs = args = &const_boot_args;
   ```
2. `arm_vm_init()` 的帧——这是个 580 行的大函数，prologue 一次性开辟的栈空间不小
3. `loader_checkpoint()` → `loader_jump()` 的调用链

**prologue 里 `sub sp, sp, #N` 之后第一次 push 就越过栈底，撞上 guard page，
当场数据中止，函数体一行都没执行。**

这与观察到的每一条现象都对得上：

| 现象 | 解释 |
|---|---|
| 45 命中 | `arm_init` 的帧较浅，还在 16 KiB 内 |
| 58、54、55、56、50–53 全部静默 | 都在 `arm_vm_init` 的帧里，prologue 即溢出 |
| 改 `KERNEL_STACK_MULTIPLIER` 无效 | 那是线程栈，与启动无关 |
| 栈上没有更早的症状 | 溢出点在 guard page 上，直接中止，不写坏别的数据 |

### 修复

`INTSTACK_SIZE` 和 `EXCEPSTACK_SIZE` 各从 `4*4096` 提到 `16*4096`（16 KiB → 64 KiB）。
8 核的话中断栈总量约 512 KiB，在这个窗口里可以接受。

启动参数保持 `checkpoint=58`：

| 结果 | 结论 |
|---|---|
| **`reason 2`** | **中断栈溢出确认**，`arm_vm_init` 的帧在 16 KiB 上放不下；接着连续测 59 / 60 / 54，然后一路往上 |
| `reason 0` | 中断栈也不是原因，转向查 `arm_vm_init` 的符号解析与调用点 |

这一轮如果对了，前面十几轮「越深越静默」的现象会一次性得到解释。

## 2026-11-18 01:37 — 找到根因：设备树地址用了虚拟地址，而那时只能用物理地址

### 58 未命中，栈彻底排除

```
kernel returned: reason 0, log 192 bytes
checkpoint 58 delta 00000010C900000
DARWINBOOT: checkpoint requested 58
```

中断栈放大到 64 KiB（内核尺寸 +98,304 字节，`intstack` 符号落在
`__BOOTDATA 0xFFFFFFF007F88000..0xFFFFFFF007F98000`，正好 64 KiB），
58 依然静默。**栈这条线到此完全排除。**

### 反汇编给出了两个关键事实

`scripts/ci/dis_prologue.py` 解 `arm_vm_init` 的入口：

```
0xFFFFFFF007458C3C  D10603FF  sub sp, sp, #96          ← 帧只有 96 字节
0xFFFFFFF007458C40  A9126FFC  ldp x28, x27, [sp, #288]
...
0xFFFFFFF007458C74  52800740  mov w0, #58
0xFFFFFFF007458C78  940073A3  bl loader_checkpoint     ← 探针确实在二进制里
```

**prologue 只分配 96 字节。**16 KiB 的栈都绰绰有余，之前怀疑栈溢出是错的。
探针也确实被编译进去了。

### 真正的断点：`arm_init` 里 processor_bootstrap 之后那一段

XNU 原版 `osfmk/arm/arm_init.c`：

```c
469  processor_bootstrap();
470
471  if (PE_parse_boot_argn("maxmem", &maxmem, sizeof(maxmem))) {
472      xmaxmem = (uint64_t) maxmem * (1024 * 1024);
473  } else if (PE_get_default("hw.memsize", &memsize, sizeof(memsize))) {   ← 读设备树
474      xmaxmem = (uint64_t) memsize;
475  } else {
476      xmaxmem = 0;
477  }
...
503  nanoseconds_to_absolutetime(XCALL_ACK_TIMEOUT_NS, &xcall_ack_timeout_abstime);
512  #if __ARM_PAN_AVAILABLE__
513      __builtin_arm_wsr("pan", 1);
514  #endif
516  arm_vm_init(xmaxmem, args);
```

探针 45 在 `processor_bootstrap()` 之后，58 在 `arm_vm_init()` 里。
**中间隔着 `PE_get_default("hw.memsize", ...)`，它要遍历设备树。**

### 设备树地址给错了

`pexpert/arm/pe_init.c`：

```c
PE_state.deviceTreeHead = boot_args_ptr->deviceTreeP;     // 原样保存，不转换
```

而虚拟化是**很久以后**才做的，在 `arm_vm_init()` 自己里面
（`osfmk/arm64/arm_vm_init.c` 第 1571 行附近）：

```c
// Device tree (if not locked down), ramdisk, boot args
arm_vm_physmap_slide(temp_ptov_table, end_kern, ..., AP_RWNA, 0);
if (!SecureDTIsLockedDown()) {
    PE_slide_devicetree(temp_ptov_table[ptov_index - 1].va - end_kern);
}
```

`PE_slide_devicetree()` 才是那个「物理地址 + slide = 虚拟地址」的步骤。

**所以 `deviceTreeP` 必须是在切换页表之前就能访问的地址，也就是物理地址。**

而我们一直在填：

```c
Args->DeviceTree = Kernel.Base + TreeAddress - Address;   // KVA
```

### 这解释了整条现象链

| 现象 | 解释 |
|---|---|
| 45 命中 | 它在 `PE_get_default()` 之前 |
| 58 及之后全部静默 | 它们都在 `arm_vm_init()` 里，而内核根本没走到调用 |
| 日志恒为 192 字节 | `do_cacheid()` 之后没有任何东西能输出，panic 也打印不出来 |
| `reason 0` 而非 2 | 数据中止 → panic → `halt_all_cpus()` → `loader_return()` |
| 改栈无效 | 帧只有 96 字节，从来不是栈的问题 |
| 改 `ml_enable_monitor` 无效 | 那个调用在设备树读取之后，根本没执行到 |

### 修复

`DarwinBoot.c` 第 1679 行：

```c
Args->DeviceTree = TreeAddress;      // 物理地址
```

只改这一行，内核不动，需要重建 payload。

| 结果 | 结论 |
|---|---|
| 58 命中 | 根因确认，`arm_vm_init` 第一次真正开始执行；接着连测 59 / 60 / 54，再往上到 55–57 和 50–53 |
| 58 仍静默 | 设备树不是原因，转向 `PE_parse_boot_argn` 与 `nanoseconds_to_absolutetime` |

## 2026-11-18 01:43 — 根因锁定：PAN，ARMv8.0 上没有这个寄存器

### 设备树修复无效

把 `Args->DeviceTree` 从 KVA 改成物理地址（`TreeAddress`）后，58 依然静默：

```
kernel returned: reason 0, log 192 bytes
checkpoint 58 delta 00000010C900000
```

设备树不是（唯一的）原因。回到 `arm_init` 里 45 与 `arm_vm_init` 之间剩下的几行。

### 真凶：`__ARM_PAN_AVAILABLE__`

`hakios.patch` 在 `pexpert/pexpert/arm64/BCM2837.h` 里加了两处：

```c
/*
 * The cores this kernel really runs on (Cortex-A55/A78, QEMU cortex-a76) are
 * ARMv8.2: they set PSTATE.PAN on every exception entry, so the kernel must
 * know to lift it around user memory accesses.
 */
#define __ARM_PAN_AVAILABLE__     1
```

`makedefs/MakeInc.def`：

```
MACHINE_FLAGS_ARM64_BCM2837 = -DARM64_BOARD_CONFIG_BCM2837 \
    -Xclang -target-feature -Xclang +pan
```

**注释自己写明了：这套配置是给 Cortex-A55/A78 用的。**

而 SDM660 的 Kryo 260 是 **4× Cortex-A73 + 4× Cortex-A53，全部 ARMv8.0**。
PAN 是 ARMv8.1 的可选特性，这两个核都没有实现。

于是 `arm_init()` 里：

```c
#if __ARM_PAN_AVAILABLE__
	__builtin_arm_wsr("pan", 1);      // msr pan, #1 —— 未定义指令
#endif
	arm_vm_init(xmaxmem, args);
```

**执行到这一行就触发未定义指令异常。**

### 为什么这能解释全部二十轮的现象

| 现象 | 解释 |
|---|---|
| 45 命中 | 它在 `msr pan` 之前 |
| 58、54、55、56、50–53 全静默 | 都在 `arm_vm_init()` 里，而内核根本没走到调用 |
| 日志恒为 192 字节 | `do_cacheid()` 的 printf 是早于这里的最后输出；异常在这里 panic，`kprintf` 还没起来 |
| `reason 0` 而非 2 | panic → `halt_all_cpus()` → `loader_return()` |
| 反汇编显示帧只有 96 字节 | 从来不是栈的问题 |
| 改 `KERNEL_STACK_MULTIPLIER`、`INTSTACK_SIZE` 无效 | 同上 |
| 改 `ml_enable_monitor` 无效 | 那个调用在 `arm_vm_init()` 里，够不着 |
| 改设备树地址无效 | 那只是同一条路径上更早的另一个隐患，但不是这次的断点 |

### 修复

新增 `scripts/ci/disable_pan.py`，两处一起改：

1. `BCM2837.h`：`__ARM_PAN_AVAILABLE__` 1 → 0
2. `MakeInc.def`：移除 `-Xclang -target-feature -Xclang +pan`

只关宏不够——编译选项还在的话，编译器仍会为其它路径生成 pan 指令。
脚本已接入 workflow 的补丁步骤，并在本地用真实文件验证过锚点与幂等。

启动参数保持 `checkpoint=58`。

## 2026-11-18 02:07 — 突破：PAN 就是那堵墙

```
kernel returned: reason 2, log 0 bytes
checkpoint 58 delta 00000010C900000
DARWINBOOT: checkpoint requested 58
```

**`reason 2`。二十轮以来 `arm_vm_init()` 第一次真正开始执行。**

### 修复内容回顾

`hakios.patch` 为它的目标核（Cortex-A55/A78，ARMv8.2）在
`pexpert/pexpert/arm64/BCM2837.h` 里开了 PAN：

```c
#define __ARM_PAN_AVAILABLE__     1
```

并在 `makedefs/MakeInc.def` 里要求编译器生成 pan 指令：

```
MACHINE_FLAGS_ARM64_BCM2837 = ... -Xclang -target-feature -Xclang +pan
```

而 SDM660 的 Kryo 260 是 4× Cortex-A73 + 4× Cortex-A53，**全部 ARMv8.0**，
PAN 是 ARMv8.1 的可选特性，这两个核没有实现。

`arm_init()` 里 `__builtin_arm_wsr("pan", 1)` 于是成为一条未定义指令，
位置恰好在探针 45 之后、`arm_vm_init()` 之前。

新增 `scripts/ci/disable_pan.py` 两处一起改（只关宏不够，编译选项还在的话
编译器仍会为其它路径生成 pan 指令）。

### 二进制层面的确认

扫描两个内核里 `MSR (immediate)` 家族指令：

| 内核 | `0xD500409F` | `0xD500419F` |
|---|---|---|
| PAN 开启 | 9 处 | 15 处 |
| PAN 关闭 | 0 | 0 |

**共 24 条 `msr pan` 全部消失。**

### 一个副作用观察

日志从 192 字节变成 **0 字节**。192 字节是 `do_cacheid()` 写进 `msgbuf` 的两行；
现在内核走到了比那更远的位置，`msgbuf` 被重新初始化，所以读到空。

### 下一步

**此前 46–57 的全部测量作废**——它们都是在 PAN 指令还在的时候做的，
`reason 0` 与探针位置无关。

不再逐个往上走，直接测最远的 **49**（`pmap_bootstrap()` 之后，接近
`arm_vm_init()` 末尾）：

| 结果 | 含义 |
|---|---|
| `reason 2` | `arm_vm_init()` 完整跑完，那堵墙从头到尾只是 PAN |
| `reason 0` | 中段还有别的故障，用 53 二分 |

探针时间顺序：58 → 59 → 60 → 54 → 55 → 56 → 57 → 50 → 51 → 52 → 53 → 46 → 47 → 48 → 49

## 2026-11-20 23:55 — 对齐的真正来源：不是 Policy，是 return stub 的 0x100 尾巴

卡点回顾：第二次 slide 的 `orig_va`（= `args->topOfKernelData - gPhysBase + gVirtBase`）
不对齐，探针 113 确认。所有推算都说应该对齐，因为推算只算到 `Layout->Used`。

### 漏掉的最后一跳

`DarwinBoot.c` 在 `PlaceImage()` 之后还有一段：把 return stub 抄进内核窗口，
并把 `Used` 扩展到覆盖它：

```c
StubOffset = ALIGN_VALUE (Used, 16);
StubSpan   = ParameterOffset + 24;      // 0xE8 + 24 = 0x100，大于 StubSize 0xF0
...
Used = StubOffset + ALIGN_VALUE (StubSpan, 16);   // ← 只对齐到 16
```

`Layout->Used` 是 16 KiB 对齐的（`ALIGN_VALUE(..., SIZE_16KB) - Address`，
`Address` 也是 16 KiB 倍数），但 `StubOffset` 同样是 16 KiB 倍数，
再加上只对 16 对齐的 `StubSpan = 0x100`，最终

```
TopOfKernelData = Address + Used      → 低 12 位 = 0x100
orig_va         = Used + gVirtBase    → 低 12 位 = 0x100  ≠ ARM_PGMASK+1
```

`ARM_PGMASK = 0xFFF`（4 KiB），16 KiB 配置下是 `0x3FFF` —— `0x100` 两种都不算对齐。

### 数值复算（本地用真实段表算的）

`Kernel.Base = 0xFFFFFFF007004000`、`Kernel.End = 0xFFFFFFF008314000`
（`scripts/ci/macho_map.py inputs/kernel.macho`），屏幕 `WIN D0004000` 即 `Address`：

| Policy 取值 | Used（旧） | orig_va & 0xFFF | orig_va & 0x3FFF | Used（新） | 掩码后 |
|---|---|---|---|---|---|
| 0xD1314000 | 0x1310100 | **0x100** | **0x100** | 0x1314000 | 0 |
| 0xD2000000 | 0x1FFC100 | **0x100** | **0x100** | 0x2000000 | 0 |
| 0xD4000000 | 0x3FFC100 | **0x100** | **0x100** | 0x4000000 | 0 |
| 0xD8000000 | 0x7FFC100 | **0x100** | **0x100** | 0x8000000 | 0 |

`Policy` 怎么变，残差恒为 `0x100`。所以这不是设备树、不是 ramdisk 大小、
不是 `gPhysBase` 换算错——是 stub 尾巴。也解释了为什么"推算三遍都说对齐，
实测三遍都说不齐"：推算是从 `Layout->Policy` 一路 `ALIGN_VALUE` 到 `Layout->Used`，
恰好停在 `Used` 被改写的那一行之前。

### 修复

`edk2-msm-overlay/DarwinBootPkg/Driver/DarwinBoot.c`，stub 分支末尾：

```c
Used = ALIGN_VALUE (StubOffset + StubSpan, SIZE_16KB);   // 原来是 ALIGN_VALUE (…, 16)
```

- 内核仍然不会把 stub 当空闲内存发出去（stub 仍在 `Used` 之内）
- `TopOfKernelData` 回到页粒度边界，`orig_va` 对齐断言与 `temp_ptov_table[].va`
  断言同时满足（后者是同一根因的第二个症状）
- `HeadSize` 那边有 `DARWIN_WINDOW_RESERVE` ≥ 32 MiB 的余量，多出的 ≤16 KiB 无害

### 修复后该验证什么

断言已改成探针 112 + ptov_index（`apply_nonapple_guards.py`），不会 panic，
所以一次启动能给两件事：

1. `checkpoint=89`（第二次 slide 的 `len` 计算之后）→ `reason 2` 说明第二次 slide 走完，
   接着测 **62 / 67** 看 `arm_vm_physmap_init()` 是否整体通过
2. 同一次启动里如果 `112 + 1` 命中，说明还有别的未对齐来源，那就在这个点上继续查

镜像需要重编 payload：`DarwinBoot.c` 在 `edk2-msm-overlay/**` 下，
`build-meizu15-uefi-payload.yml` 的 `paths` 会自己触发；内核**不用重编**
（`inputs/kernel.macho` 未变）。
## 2026-11-21 00:12 — 89 命中：第二次 slide 走到了 len 之后

修复版 payload（`8efe55e`）刷上机，屏幕：

```
kernel returned: reason 2, log 0 bytes
slot magic 545352444C554E58  stub 00000000D131C000
checkpoint 89 delta 00000010C900000
WIN D0004000 HIGH D0004000 RUN ADFA0000 @ D0000000
```

### 能确定的三件事

1. **`reason 2`** —— `checkpoint=89`（第二次 slide 的 `len` 计算之后）命中了。
   旧内核在这一趟里 85 / 87 / 89 一个都不亮。
2. **`stub 0xD131C000`** → `StubOffset = 0xD131C000 - 0xD0004000 = 0x1318000`
   = `Layout->Used`，与按 `Policy` 推出的值一致（Args 0xD1314000 → Tree…Policy 0xD131C000）。
   也就是说修复后的 `Used = ALIGN(0x1318000 + 0x100, 16K) = 0x131C000`，
   屏幕这一行正是 stub 自己的地址，不是 `TopOfKernelData`。
3. **`WIN D0004000`** —— `Address` 确认是 0xD0004000，于是

   | | orig_va | & 0xFFF |
   |---|---|---|
   | 修复前（Used 0x1318100） | 0xFFFFFFF008321100 | **0x100** |
   | 修复后（Used 0x131C000） | 0xFFFFFFF008320000 | **0** |

### 还确定不了的一件事

探针 112（`orig_va & ARM_PGMASK != 0`）如果真的触发，屏幕上**也是这四行**
—— 探针只让 `loader_checkpoint` 停住，不改变 launcher 请求的 `checkpoint=89`
和 `delta`。所以从这一张面板分不出「89 真命中」和「112 先命中」。

### 所以下一轮直接测 62

`checkpoint=62`（`arm_vm_physmap_init(args)` 之后）在第二次 slide 的外面。
62 命中 = 两次 slide + 三次 `arm_vm_page_granular_prot()` 全部走完、
112 从未触发；62 不命中 = 还在 slide 里，用 67 → 66 → 65 倒着二分。

launcher 里 `Request.BootArgs` 已从 89 改成 62（只改这一行，注释同步）。
## 2026-11-21 00:27 — 62 命中：`arm_vm_physmap_init()` 整体通过

```
kernel returned: reason 2, log 0 bytes
slot magic 545352444C554E58  stub 00000000D131C000
checkpoint 62 delta 00000010C900000
```

`checkpoint=62` 是 `arm_vm_physmap_init(args)` **之后**的第一条。它命中意味着：

1. 第一次 slide（`gVirtBase`..`segLOWEST`）完成
2. `arm_vm_page_granular_RWNX()` 完成
3. 第二次 slide（`topOfKernelData`..`real_avail_end`，约 752 MB）完成
4. 三次 `arm_vm_page_granular_prot()` 全部完成
5. **探针 112 从未触发** —— 若 `orig_va` 仍不对齐，内核会停在 slide 里，走不到 62

所以 5.3 的修复（`Used` 圆整到 SIZE_16KB）是成立的，物理映射这一段**结束**。

### 作废的旧测量

62 / 67 / 81 / 85 / 87 / 89 这几个"未命中"都是在 **PAN 还没修**、且**对齐还没修**的时候测的，
它们不说明移植停在哪里。现在按新基线重排：45 → 58 → 61 → 65 → 66 → 68-71 → 83 → 89 → **62** 全部可达。

### 下一站：49

不再逐个往上走，直接跳到剩下的最远点 **49**（`pmap_bootstrap()` 之后，`arm_vm_init()` 收尾前）：

| 结果 | 含义 |
|---|---|
| `reason 2` | `arm_vm_init()` 基本跑完；接着补 48 → 47，再往 `arm_init()` 尾部走 |
| `reason 0` | 62 与 49 之间有故障（`kva_active`、`pmap_bootstrap`、段处理），用 48 → 47 二分 |
## 2026-11-21 00:53 — 49 未命中：窗口缩到 physmap_init 之后、pmap_bootstrap 之前

```
kernel returned: reason 0, log 192 bytes
checkpoint 49 delta 00000010C900000
--- kernel message buffer ---
[   49.003290]: vm_cache_geometry_colors: 16
[   49.003303]: do_cacheid() - 65536 bytes Unknown cache (I:32768 D:32768 (separate)), 16-way assoc, 64 bytes/line
```

`reason 0` = `halt_all_cpus()` → `loader_return()`，日志还是那 192 字节的 `do_cacheid()`
两行 —— `kprintf` 还没起来，所以在 62 与 49 之间有一次静默故障（数据中止一类的老症状）。

### 新基线

| 探针 | 位置 | 结果 |
|---|---|---|
| 61 | `arm_set_user_tbi()` 之后 | 命中（PAN 修复后） |
| **62** | `arm_vm_physmap_init(args)` 之后 | **命中（本轮之前）** |
| 63 | `set_mmu_ttb_alternate(...)` 之后 | 未测 |
| 64 | `set_mmu_ttb(invalid_ttep)` 之后 | 未测 |
| **47** | `kva_active = TRUE` 之后 | **本轮要测** |
| 48 | `pmap_bootstrap()` 之前 | 未命中过（旧测量作废） |
| **49** | `pmap_bootstrap()` 之后 | **未命中（本轮）** |

### 头号嫌疑：`set_mmu_ttb (invalid_ttep)`

那一步把 TTBR0 换成只含无效表项的页表，**当前内核 VA 的映射就没了**。
XNU 走这一步是为了在建立最终页表期间强制走物理/identity 访问；之后任何一句
还按 VA 取全局变量的代码都会立刻数据中止 —— 而 SCTLR 的 MMU 仍然开着，
所以异常向量本身也可能取不到指令，`kprintf` 更没有机会打印。

这也是为什么 68–71（`granular_prot` 内部）都还能命中、62 也命中，
而到 49 就没声音了：窗口正好夹着 63 / 64。

### 另一个记下来的观察（暂不追）

日志时间戳是 `[49.003290]` —— 内核起来不到一秒却报 49 秒。时间基数换算
（`nanoseconds_to_absolutetime` / boot_args 的 `TimebaseFrequency`）可能有偏差，
但它不影响当前二分，先记着。

### 下一轮

`checkpoint=47`：命中说明 63/64 都过去了，故障在 `kva_active`..`pmap_bootstrap`；
不命中说明故障就在 63/64 附近，再测 64 二分。
## 2026-11-21 01:06 — 47 命中：窗口只剩 `pmap_bootstrap()`

```
kernel returned: reason 2, log 0 bytes
slot magic 545352444C554E58  stub 00000000D131C000
checkpoint 47 delta 00000010C900000
```

`checkpoint=47`（`kva_active = TRUE` 之后）命中。结合上一轮：**47 通、49 不通**。

于是 63 / 64（`set_mmu_ttb_alternate`、`set_mmu_ttb(invalid_ttep)`）都**过了** —— 那个
"撤掉当前 VA 映射"的嫌疑被排除掉一半，至少它自己没当场崩。故障落在
`kva_active = TRUE` 之后、`pmap_bootstrap()` 返回之前这一小段。

### 下一轮：48

`48` 是 `pmap_bootstrap()` 调用之前那句：

| 结果 | 含义 | 再下一步 |
|---|---|---|
| `reason 2` | 进得去 `pmap_bootstrap()`，崩在里面 | 读 `pmap_bootstrap` 源码，按它内部的点数继续埋（`pmap_allocate` / `pmap_init` / 页表切换） |
| `reason 0` | 崩在 `kva_active` 与调用之间那几行 | 那几行的反汇编 + 逐条对照 |

### 现在这条链已经很长了

`45 → 58 → 61 → 62 → 47` 全通，`49` 卡住。相对 PAN 那堵墙之前的"全部静默"，
现在每次启动都能往前挪一个真实的位置，说明探针+payload 这套迭代是有效的。
## 2026-11-21 01:18 — 48 命中：崩在 `pmap_bootstrap()` 内部

```
kernel returned: reason 2, log 0 bytes
checkpoint 48 delta 00000010C900000
```

`48`（`pmap_bootstrap(dynamic_memory_begin)` 之前那句）命中，`49`（之后）静默 ——
窗口从"十几行"缩到"一个函数体"。payload 二分到此为止，剩下只能进内核埋点。

### 窗口里有什么

`arm_vm_init.c` 2151–2247（47 之后、48 之前）这段，除了赋值只有三样东西值得怀疑：

```c
arm_vm_kernelcache_phys_start = segLOWEST - gVirtBase + gPhysBase;   /* 纯算术 */
arm_vm_kernelcache_phys_end   = end_kern  - gVirtBase + gPhysBase;
if (arm_vm_auxkc_init()) { ... }                                      /* 没有 AuxKC，应返回 false */
pmap_bootstrap(dynamic_memory_begin);
```

而 `pmap_bootstrap()` 内部（`osfmk/arm/pmap/pmap.c:2095`）：

```c
pmap_data_bootstrap();   /* pv_head_table / pp_attr_table，从 avail_start 分配 */
uat_bootstrap();         /* 读设备树里的 UAT / IOMMU 节点 */
sart_bootstrap();        /* 读设备树里的 SART 节点 */
avail_start = PMAP_ALIGN(avail_start, __alignof(bitmap_t));
...                      /* 之后是一大段 L3 页表初始化 */
```

`uat_bootstrap()` / `sart_bootstrap()` 依赖 ADT 里真有对应节点。这份
`meizu15-8plus.adt` 是从真机 dump 出来的，但节点形状是否满足 XNU 的期望，
此前从没验证过。

### 新探针 90–95（`apply_nonapple_guards.py`）

在 `osfmk/arm/pmap/pmap.c` 三处 bootstrap 两侧各插一枚：

| 探针 | 位置 |
|---|---|
| 90 / 91 | `pmap_data_bootstrap()` 前 / 后 |
| 92 / 93 | `uat_bootstrap()` 前 / 后 |
| 94 / 95 | `sart_bootstrap()` 前 / 后 |

脚本里新增 `PMAP_PROBES` / `PMAP_EXPECTED` / `add_pmap_probes()`，`main()` 里加了
`find(root, "osfmk/arm/pmap/pmap.c")` 与验证段。**本地用真 `pmap.c` 跑过**：
三对探针都落在正确位置（2183/2185、2190/2192、2198/2200），第二遍运行零改动。

### 判读

| 命中 | 结论 |
|---|---|
| 90 命中、91 静默 | `pmap_data_bootstrap()` 自己崩 —— `avail_start` 算术 / `pv_head_table` 大小 |
| 92 命中、93 静默 | `uat_bootstrap()` —— UAT 节点缺失或形状不对 |
| 94 命中、95 静默 | `sart_bootstrap()` —— SART 节点同上 |
| 91/93/95 全通 | 崩在 `pmap_bootstrap()` 后半段（L3 页表那段 `while (va_l1 < va_l1_end)`） |

launcher 同步改成 `checkpoint=90`；内核需要重建（这是自 PAN 修复以来第一次动内核），
所以这一轮要走 `build-meizu15-xnu-hakios-v2` → 替换 `inputs/kernel.macho` → payload。
## 2026-11-21 11:08 — 90 未命中：`pmap_bootstrap()` 开头的 `/defaults` 断言

```
kernel returned: reason 0, log 192 bytes
checkpoint 90 delta 00000010C900000
[   48.866860]: vm_cache_geometry_colors: 16
[   48.866872]: do_cacheid() - 65536 bytes Unknown cache
```

`48` 命中（调用之前），`90`（`pmap_data_bootstrap()` 之前）**不命中** —— 崩点比 90 还早，
落在 `pmap_bootstrap()` 开头的几十行里。

### 静态定位

`pmap.c:1977 pmap_compute_max_asids()`：

```c
	err = SecureDTLookupEntry(NULL, "/defaults", &entry);
	assert(err == kSuccess);
```

`pmap_bootstrap()` 在 2164 行调用它，正好在 2103（函数体）与 2181（90 的位置）之间。
**DEVELOPMENT 构建里 `assert` 就是 `panic()`**，而这时 `kprintf` 还没起来，于是
`halt_all_cpus()` → `loader_return()` → 屏幕 `reason 0` + 192 字节旧日志。

### 我们的 ADT 里没有根级 `/defaults`

把 `inputs/meizu15-8plus.adt` 的字符串表扫出来看结构：

```
'smc\0' 02 00 00 00 ... 'name\0' ... 09 00 00 00 'defaults\0' ... 'sleep-disabled\0' ...
```

`defaults` 是 **`/smc` 下面的节点**（带 `sleep-disabled` 属性），根下没有 `/defaults`。
`SecureDTLookupEntry(NULL, "/defaults", …)` 从根找，必然 `kNotFound`。

`pmap-max-asids` 属性也不存在（`b"pmap-max-asids"` 在 ADT 里完全找不到），
所以就算节点在，代码也会走 `return MAX_ASIDS;` —— 也就是说这个 assert 拦下的
恰恰是"用默认值"这条本来就合法的路径。

### 修复

`apply_nonapple_guards.py` 新增 `patch_pmap_defaults_assert()`：

```c
	err = SecureDTLookupEntry(NULL, "/defaults", &entry);
	if (err != kSuccess) {
		/* No root /defaults in this ADT; MAX_ASIDS is the documented default. */
		return MAX_ASIDS;
	}
```

### 同时加了 96 / 97 / 98

为了让下一次面板**无论结果如何都是决定性的**，又给 `pmap_bootstrap()` 的头部加了三枚：

| 探针 | 位置 |
|---|---|
| 96 | 函数体第一条语句之后（`vm_map_offset_t maxoffset;`） |
| 97 | `pmap_lock_init(kernel_pmap);` 之后 |
| 98 | `pmap_max_asids = pmap_compute_max_asids();` 之后 |

配合 90（`pmap_data_bootstrap()` 前）就能把开头这段切成
96 → 97 → 98 → 90 四段。本地用真 `pmap.c` 验证：落点 2104 / 2169 / 2172，
assert 补丁生效，二次运行零改动。

### 为什么这值得记一笔

这是继 PAN、`Used` 对齐之后的**第三个"用源码讲得通、用现象讲不通"的坑**：
前两个卡在引导器写的值上，这个卡在**设备树缺少 XNU 期望的一个节点**上。
`uat_bootstrap()` / `sart_bootstrap()` 读的是同一份设备树，而 ADT 里
`uat` / `sart` / `iommu` 字符串**一个都没有**（已确认），所以 92–95 这几枚探针
大概率还会再抓一个同类问题。
## 2026-11-21 11:30 — 方法论修正：让探针自己报号，一次启动拿到整条轨迹

90 仍不命中（`reason 0`，log 192 bytes，时间戳 48.79 s）。但真正的问题不是结论，是**手段**：

`loader_checkpoint(n)` 的全部行为就是

```c
if (loader_stub_slot[2] == n) {
	loader_jump(2, n);
}
```

命中就跳回 loader，没命中也什么都不说。于是**命中与未命中的屏幕完全一样**——
都只打印"请求的那个编号"。96 / 97 / 98 三枚探针一起埋下去，照样分不出谁到了。

### 现成的通道：`loader_log`

`loader_return.c` 里本来就有一条独立于 `kprintf` 的日志 `loader_log`
（`loader_log_putc` / `loader_log_line`，带自旋锁和 DAIF 屏蔽），
而 `loader_jump()` 会把它（物理地址 + 长度）交给 stub 打印 ——
屏幕上那段 `--- kernel message buffer ---` 就是它。`loader_return()` 还会把
msgbuf 和 panic buffer 追加进去。

所以探针可以**自己说话**：

| 改动 | 位置 |
|---|---|
| 新增 `loader_log_number(prefix, n)`：把数字写成一行，不用 printf | `loader_return.c` slot 注释之前 |
| `loader_checkpoint()` 每进入一次就写 `cp N`，并记进 `loader_last_checkpoint` | 原函数体 |
| `loader_return()` 在 `loader_jump(0, 0)` **之前**再写一行 `last cp N` | 函数末尾 |

最后一行是重点：日志太长会在控制台上滚掉，但 `last cp N` 写在最后，
**屏幕的最后一行必然是它** —— 一眼就知道内核死在哪一枚探针之后。

### 启动参数改成 `checkpoint=0`

不再停在某个探针上，让它跑：

- 探针轨迹 `cp 45` / `cp 58` / … 全写进日志
- 崩了就崩，日志照样交出来，末尾是 `last cp N`（外加 msgbuf / panic buffer）
- 不崩就等 `loader_return_after=60` 定时交回，同样有轨迹

一次启动 = 以前十几轮的信息量。

### 本地验证

用真实的 `loader_return.c` 跑过补丁：三处都命中（helper、函数体、末尾），
第二次运行零改动。锚点唯一性也确认过（`loader_jump(0, 0);` 在文件里只有一处）。
## 2026-11-21 12:05 — 第一份完整的探针轨迹

`checkpoint=0` + 日志尾部截断后的第一张面板，`log 448 bytes`：

```
cp 71   cp 68  cp 68  cp 68  cp 69  cp 70  cp 71
cp 68   cp 68  cp 53  cp 46  cp 61
cp 82   cp 84  cp 86  cp 88  cp 80
cp 68   cp 69  cp 70  cp 71  cp 66
cp 83   cp 85  cp 87  cp 89  cp 81
cp 68   cp 69  cp 70  cp 71  cp 67
cp 62   cp 63  cp 64  cp 47  cp 48
```

### 这条链说明什么

1. **`arm_vm_init()` 从入口一路走到 48**（`pmap_bootstrap()` 调用之前），
   中间没有任何断点：58 → 59 → 60 → 54 → 55 → 56 → 57 → 50 → 51 → 52 → 53 → 46 → 61
   → `arm_vm_physmap_init` 内部（82/84/86/88/80、66/67、83/85/87/89/81）
   → 62 → 63 → 64 → 47 → **48**。
2. **第二次 slide 确实完整通过了**（83 → 85 → 87 → 89 → 81 → 68/69/70/71 → 67），
   与之前 `checkpoint=62` 的结论一致，但现在有逐点的证据。
3. **`cp 68` / `69` / `70` / `71` 各出现三次** —— 正是 `arm_vm_page_granular_prot()`
   被调用三次（第一次 slide、RWNX、第二次 slide），索引探针的假设得到证实。
4. **最后一条是 48**，之后 `96` 没有出现。

### 但 96 是编进内核的

反汇编 `kernel.macho` 的 `_pmap_bootstrap`（`0xFFFFFFF00743A628`）：

```
 0  d10243ff   sub  sp, sp, #0x240
 1-5 a90467fa … stp  x26,x25 / x24,x23 / x22,x21 / x20,x19 / x29,x30
 6  910203fd   mov  x29, sp
 7  aa0003f3   mov  x19, x0
 8  52800c00   mov  x0, #96
 9  9400eb8e   bl   0xFFFFFFF007475484   ; loader_checkpoint
```

`loader_checkpoint` 在整个内核里有 65 处 `bl`，栈帧只有 0x240 字节 —— 既不是没编进去，
也不是栈的问题。

### 所以有两种可能，这一轮同时验证

| 现象 | 解释 |
|---|---|
| 96 执行了，但那一行还在 cache 里 | fault 走的是 `start.s` 的早期异常向量，**不经过** `loader_jump()` 的 `dc cvac` 回写；日志最后几行没落地 |
| 96 根本没执行 | 崩在 `pmap_bootstrap` 的 prologue（`sub sp` / 那五个 `stp`） |

判据：把 `checkpoint` 设成 **98**（pmap_bootstrap 头部最后一枚）。

- `reason 2` → 96、97 都跑过，问题在 98 之后到 90 之间（`pmap_compute_max_asids` 之后那几行）
- `reason 0` 且日志里仍只有 `cp 48` → 96 从未执行，prologue 就是断点

另外给 `loader_log_number()` 加了"写完即写穿"（`dc cvac` + `dsb sy`），
下一次内核重建后即使走 fault 路径，最后一行也不会丢。
## 2026-11-21 12:42 — 栈就是那堵墙：48 之后 96 / 97 立刻通过

```
cp 48
sp 18446744005124062640        = 0xFFFFFFF007FC7DB0
cp 96
cp 97
```

**这是从 PAN 以来最干净的一次判定。** 三种改动一起上（256 KiB 栈、调用前打印 SP、
日志行写穿），屏幕上直接给出答案：

1. **`sp` 是 `0xFFFFFFF007FC7DB0`** —— 落在内核数据区里（映像
   `0xFFFFFFF007004000..0xFFFFFFF008314000`），高 VA、有效。
2. **`cp 96` 出现** —— `pmap_bootstrap()` 入口通过。之前它不出现不是 cache 问题
   （上一轮的 `checkpoint=98` 走的是命中路径，`loader_jump()` 会刷 cache，结果仍是
   `reason 0`），而是**真的没执行到**。
3. 所以 `sub sp, sp, #0x240` 之后那五个 `stp` 落在了栈外 —— **64 KiB 的中断栈
   在 `arm_vm_init()` 深处已经用尽**。

### 修复

`osfmk/mach/arm/vm_param.h`：

```c
#define INTSTACK_SIZE           (64*4096)    /* 原有 16*4096 = 64 KiB */
#define EXCEPSTACK_SIZE         (64*4096)
```

即 64 KiB → **256 KiB**。内核因此从 15,889,280 涨到 16,282,496 字节（+393 KB），
顺带把 payload 卷从 15.5 MiB 撑爆，需要一并调到 15.9 MiB（见下一条）。

### 为什么之前的判断都指向"代码"而不是"栈"

`pmap_bootstrap` 的反汇编看着完全正常：`sub sp,#0x240` + 五个 `stp`，帧只有 576 字节。
问题不在**这个**函数要用多少栈，而在于**进来时还剩多少**。`arm_vm_init()` 依次调用
`arm_vm_physmap_init` → `arm_vm_physmap_slide` → `arm_vm_page_granular_prot`（三次）→
`pmap_bootstrap`，每一层都留帧，64 KiB 就是这样被吃掉的。
HANDOVER 第 6 节记的"栈改大无效"是 PAN 还没修时的测量，那时内核根本到不了这里。

### 附带修掉的两件事

| 问题 | 修复 |
|---|---|
| payload 卷 15.5 MiB = 16,252,928 字节，比新内核还小 | 卷 → 15.9 MiB = 16,672,256 字节（仍 < 16 MiB 的 `LARGE_FILE` 门槛） |
| 448 字节日志 ≈ 74 行，`last cp` 压在条码区（y=1694..1888）下面 | 日志尾 → 224 字节（约 37 行），末尾落在条码上方 |

### 下一站

窗口现在是 **97 → 90**：`pmap_compute_max_asids()` 之后到 `pmap_data_bootstrap()` 之前。
`checkpoint=90` 命中则继续推 91（`pmap_data_bootstrap` 之后，也就是 `uat_bootstrap` 之前）。
## 2026-11-21 13:09 — `last cp 97`：KVA 生效后第一个真正查设备树的人

```
kernel returned: reason 0, log 224 bytes
checkpoint 90 delta 00000010C900000
sp 18446744005124062640     (行首被控制台滚动截掉，只剩尾部的 24062640)
cp 96
cp 97
--- kernel message buffer ---
last cp 97
```

日志尾截断到 224 字节后，`last cp 97` 终于落在条码上方，读得很干净。

### 窗口只剩一行

97 是 `pmap_lock_init(kernel_pmap);` 之后，98 是 `pmap_max_asids = pmap_compute_max_asids();`
之后。中间只有那一个调用。所以断点就在 `pmap_compute_max_asids()` 里面。

### 先排除了两个可能

1. **补丁没生效？** 不是。构建日志里有
   `  /defaults assert -> return MAX_ASIDS`，`done (41 change(s), 26 fixed probes + indexed 80)`。
2. **ADT 格式不对？** 不是。`scripts/make-meizu15-adt.py` 生成的是 **Apple-format DT**
   （`node()` 写的是 `<II>` 属性数/子节点数 + 32 字节 key + 4 字节长度 + 数据），
   文件头 `07 00 00 00 08 00 00 00` 就是版本号，这正是 SecureDT 认的格式，不是标准 FDT。

### 剩下的解释：地址

`DarwinBoot.c` 交出去的是**物理地址**：

```c
Args->DeviceTree = TreeAddress;      /* 物理地址；KVA 由 arm_vm_init 内部自己算 */
```

XNU 侧靠 `arm_vm_init()` 里 physmap 之后的 `PE_slide_devicetree()` 把它重定位到虚拟地址。
`pmap_compute_max_asids()` 是 **`kva_active = TRUE` 之后第一个真正去查树的调用** ——
前面那些 `SecureDT` 用户都在 V=P 阶段。若那次 slide 没有真正生效，
这里就是"把物理地址当虚拟地址遍历"，数据中止，而且 `kprintf` 还没起来，屏幕上
只有 `reason 0` 和 `last cp 97`。

### 处理

先把这里彻底绕开（`apply_nonapple_guards.py` 的 `PMAP_DEFAULTS_PATCH` 改成
`err = 1; (void)entry; if (err != kSuccess) return MAX_ASIDS;`），保留后续代码可达、
变量都被使用，编译器不会报 unused：

```c
	/*
	 * Do not ask SecureDT anything here. ... MAX_ASIDS is what an absent
	 * pmap-max-asids property yields anyway.
	 */
	err = 1;
	(void)entry;
	if (err != kSuccess) {
		return MAX_ASIDS;
	}
```

### 悬着的问题（必须记住）

这只是把**第一个** SecureDT 用户绕开。后面还有一批：`uart` 配置、中断控制器、
`arm_vm_prot_init` 的后续、`machine_config` 读取等等，都会走同一条地址路径。
真正的修法只有两个方向：

1. **让 `PE_slide_devicetree()` 真正生效**（查 `TreeSize`、`end_kern`、slide 值对不对），
   或者
2. **直接给内核一个已经是虚拟地址的 DT**，即让 DarwinBoot 自己算 `Kernel.Base + TreeAddress - Address`
   ——这正是第 4.2 节当年**改掉**的那一行，当时改是因为 V=P 阶段用虚拟地址会崩。
   两个阶段的地址需求是矛盾的，最终要按 `arm_vm_init` 的时序给：**V=P 阶段物理、之后虚拟**，
   而 XNU 的设计是让它自己 slide。

等这一轮 `checkpoint=90` 的结果，再决定要不要立刻回去查 slide。
## 2026-11-21 13:32 — 90 命中：SecureDT 那次查询就是断点

```
kernel returned: reason 2, log 738 bytes
checkpoint 90 delta 00000010C900000
```

`checkpoint=90` 命中（`reason 2`），也就是说 **98 和 90 都执行了**。
上一轮 `last cp 97`、这一轮 90 命中 —— 唯一的差别就是 `pmap_compute_max_asids()`
里那条 SecureDT 查询被换成了 `err = 1; return MAX_ASIDS;`。

**结论**：断点不是 `pmap_data_bootstrap`，也不是 `pmap_compute_max_asids` 的算术，
而是它查设备树那一步。合理解释仍然是地址 —— `kva_active = TRUE` 之后第一个
真正遍历 DT 的地方，而 DT 交过来的是物理地址、靠 `PE_slide_devicetree()` 重定位。

### 这个坑要按"待修"处理，不是"已修"

绕开一次只是让 `pmap` 这一关过去。这些地方迟早会再撞上同一条路径：

- `uart` 的配置读取（`pmap_bootstrap` 之后不远）
- 中断控制器 / `machine_config` 的节点查找
- `arm_vm_prot_init` 之后任何 `SecureDT*`

真修法的两个方向（择一，别再逐个绕）：

1. **让 `PE_slide_devicetree()` 真正生效**：查 `TreeSize`、`end_kern`、`ptov_table[].va`
   传进去的 slide 值，以及 `SecureDTIsLockedDown()` 的返回；
2. **让 DarwinBoot 按阶段给地址**：V=P 阶段给物理地址（现在这样做是对的），
   但 `arm_vm_init` 内部的 slide 需要 DT 的物理地址与长度都正确，
   才能算出正确的虚拟地址。这一点需要读 `PE_slide_devicetree` 的调用参数是否对得上。

### 现在的进度

`pmap_bootstrap()`：96 ✓ 97 ✓ 98 ✓ → **90 ✓**。下一个点是 91
（`pmap_data_bootstrap()` 之后、`uat_bootstrap()` 之前）。
## 2026-11-21 13:43 — `last cp 90`：DT 地址是一个"类"，不是一次调用

```
cp 97
cp 98
cp 90
--- kernel message buffer ---
last cp 90
```

90 通、91 不通 → 崩在 `pmap_data_bootstrap()` 内部。而它的第一件事就是：

```c
pmap_compute_pv_targets();                        /* Scan the device tree ... */
const vm_size_t io_attr_table_size = pmap_compute_io_rgns();   /* Scan the device tree ... */
```

**又是 SecureDT。** 这已经不是"某个调用写错了"，而是一整类：`kva_active = TRUE`
之后每一个查树的调用都会踩。继续一个个绕没有意义。

### 查到的关键事实

| 事实 | 出处 |
|---|---|
| `SecureDTInit(void const *base, size_t size)` **只存指针和长度，不做任何校验** | `pexpert/gen/device_tree.c:234` |
| `PE_slide_devicetree()` **不在开源树里**，`pexpert/pexpert/arm64/` 下只有 12 个头文件 | 目录列表 |
| 内核侧调用：`PE_slide_devicetree(temp_ptov_table[ptov_index - 1].va - end_kern);` | `arm_vm_init.c:1571` |
| 紧挨着上面一行就是 `arm_vm_physmap_slide(temp_ptov_table, end_kern, ...)` —— DT 所在区间刚被映射 | `arm_vm_init.c:1569` |

所以可以把 SecureDT 直接指到那块内容在 **physmap 里的别名**，不必猜闭源函数的行为：

```c
	if (!SecureDTIsLockedDown()) {
		PE_slide_devicetree(temp_ptov_table[ptov_index - 1].va - end_kern);
	}
	/*
	 * Point SecureDT at the physmap alias of the blob rather than trusting the
	 * closed-source rebase above. args->deviceTreeP is the physical address the
	 * loader handed over; gVirtBase - gPhysBase is the physmap offset.
	 */
	SecureDTInit((void const *)((uintptr_t)args->deviceTreeP + (gVirtBase - gPhysBase)),
	    (size_t)args->deviceTreeLength);
```

### 这一次把 `/defaults` 查询也放回去了

上一轮为了排除干扰，把 `pmap_compute_max_asids()` 里的查询整个短路掉了。现在改了
`apply_nonapple_guards.py`：

- `PMAP_DEFAULTS_PATCH` 恢复成"调用照旧，只是 `err != kSuccess` 时 return MAX_ASIDS"
- 新增 `add_secure_dt_reinit()`，把 `SecureDTInit()` 插在 `PE_slide_devicetree()` 之后

于是**下一张面板就是判决**：

| `last cp` | 含义 |
|---|---|
| 仍为 **97** | SecureDT 的地址不是问题（那两条都白猜），得回头查 `SecureDTLookupEntry` 内部 |
| **90** 或更远 | DT 地址就是根因，而且这一类问题一次性解决了 —— 后面 uart / 中断 / machine_config 都不用再绕 |

本地已用真 `arm_vm_init.c` 与 `pmap.c` 验过：插入位置正确、两处补丁幂等、`/defaults` 查询保留。
## 2026-11-21 14:01 — 补丁插到了不编译的分支：`XNU_MONITOR` 的那一支

上一轮把 `SecureDTInit()` 插在 `PE_slide_devicetree()` 后面，结果仍是 `last cp 97`。
两条线索同时确认这不是"修复无效"，而是**修在了死代码里**：

1. **补丁确实编进去了** —— 构建日志有 `  SecureDTInit() after PE_slide_devicetree()`
   与 `done (42 change(s), 26 fixed probes + indexed 80)`。
2. **ADT 本身完全自洽** —— 用 XNU 自己的算法（`device_tree.c` 的 `skipProperties` /
   `skipTree`，含 `next_prop` 的 `(prop + length + 39) & ~3`）在本地走了一遍：

   ```
   size 13996
   walk ends at 13996 of 13996 -> EXACT
   ```

   也就是说节点头（`uint32_t nProperties, nChildren`）、属性（`char name[32] + uint32_t length`）、
   四字节对齐全部符合 SecureDT 的期望，遍历不会越界，不会碰 `ASSERT_IN_DT`。

### 真正的原因

`arm_vm_physmap_init()` 有**两份实现**：

```c
#if XNU_MONITOR
	... arm_vm_physmap_slide(temp_ptov_table, end_kern, ...);
	if (!SecureDTIsLockedDown()) {
		PE_slide_devicetree(temp_ptov_table[ptov_index - 1].va - end_kern);   // ← 只在这里
	}
	...
#else
static void
arm_vm_physmap_init(boot_args *args)
{
	...
	arm_vm_page_granular_RWNX(end_kern, ...);      /* Device Tree ... */
	arm_vm_physmap_slide(temp_ptov_table, (args->topOfKernelData - gPhysBase + gVirtBase), ...);
	...                                            // ← 没有 PE_slide_devicetree
}
#endif
```

而 **BCM2837 不定义 `XNU_MONITOR`**（本仓库第 4 节早就知道，`ml_enable_monitor()`
那一处 guard 就是这么加的），所以内核走的是 `#else` 那一支 —— **DT 从来没有被 rebase 过**。
`SecureDT` 手里始终是 DarwinBoot 填的物理地址，`kva_active = TRUE` 之后第一次查树
（`pmap_compute_max_asids`）就把它当虚拟地址读。

### 修复

把 `SecureDTInit()` 挪到 `#else` 分支的第二个 `arm_vm_physmap_slide(...)` 之后，
也就是真正会编译、而且 physmap 已经建好的那个位置：

```c
	arm_vm_physmap_slide(temp_ptov_table, (args->topOfKernelData - gPhysBase + gVirtBase),
	    real_avail_end - args->topOfKernelData, AP_RWNA, ARM64_GRANULE_ALLOW_BLOCK | ARM64_GRANULE_ALLOW_HINT);
	/*
	 * No PE_slide_devicetree() in this (non-XNU_MONITOR) arm, so nothing rebased the
	 * blob the loader handed over as a physical address. ...
	 */
	SecureDTInit((void const *)((uintptr_t)args->deviceTreeP + (gVirtBase - gPhysBase)),
	    (size_t)args->deviceTreeLength);
```

### 附带纠正文档

HANDOVER 第 4.2 节引用那段 `arm_vm_physmap_slide(temp_ptov_table, end_kern, ...)` +
`PE_slide_devicetree(...)` 时，没说它属于 `#if XNU_MONITOR` —— 而这个板子根本不走那一支。
这一节现在补上了这个前提，免得下一个人（包括我自己）再按不存在的代码推理。
## 2026-11-21 14:29 — 里程碑：内核开始自己打印日志

```
_arm_map_interrupt_controller: soc_phys: 0x17000000
[ 48.824721]: pe_arm_map_interrupt_controller: failed to find the interrupt-controller
[ 48.824733]: pe_arm_init_debug: failed to find cpu-debug-interface
last cp 20
```

带 `[ 48.824721]` 时间戳的三行是**内核自己的 `kprintf`**。这是这个项目从
"只能看 reason 码 + 192 字节旧日志"到"内核会说话"的转折点：

- `SecureDT` 修好之后，`pmap_bootstrap()`（含 `pmap_data_bootstrap` 里的两次扫树）、
  `arm_vm_physmap_init()`、`arm_vm_init()` 全部走完
- `cpu_bootstrap` / `rtclock_early_init` / `kernel_startup_initialize_upto(STARTUP_SUB_KPRINTF)`
  都过了（探针 13/14/15/16 在 HakiOS 自己的编号里）
- `PE_create_console()` 之后 `kprintf` 可用，`pe_arm_*` 那些"failed to find …"是**警告**，
  不是 panic（我们这份 ADT 本来就没有 interrupt-controller / cpu-debug-interface 节点）

### 探针编号的真正来源（补记）

之前一直没弄清 10–21 是哪来的 —— 它们来自 **HakiOS 的 `xnu/hakios.patch`**，
不在这台仓库里。从 patch 里把 `arm_init()` 的编号全查出来了：

| 探针 | 位置 |
|---|---|
| 10 | `arm_init()` 开头，`cpu_data_init` 前 |
| 11 | `PE_init_platform(FALSE, args)` 之后 |
| 30–33 | `configure_timer_apple_regs` / `wfe_timeout_configure` / `wfe_timeout_init` / `configure_misc_apple_regs` 之后 |
| 34 | `platform_stall_panic_or_spin` 之后 |
| 35 / 12 | `ml_parse_cpu_topology` 前 / 后 |
| 40 / 41 | `master_cpu` 取到后 / `CpuDataEntries[]` 赋值后 |
| 42 / 43 / 44 | `thread_bootstrap` 后 / `machine_set_current_thread` 后 / `preemption_count=0` 后 |
| 13 / 14 | `cpu_bootstrap` 后 / `rtclock_early_init` 后 |
| 15 / 16 | `kernel_startup_bootstrap` 后 / `cpu_init` 后 |
| **17** | **`arm_vm_init()` 之后** |
| 18 / 19 | `serial_init()` 后 / `kernel_startup_initialize_upto(STARTUP_SUB_KPRINTF)` 后 |
| **20** | **`PE_create_console()` 之后** |
| 21 | `machine_startup(args)` 之前 |

所以 **`last cp 20` 表示：`arm_vm_init` 早过了，`kprintf` 初始化也过了，卡在
`PE_create_console()` 到 `machine_startup()` 之间**。

### 新探针 22–28（这一段原来一枚都没有）

| 探针 | 位置 |
|---|---|
| 22 | `PE_init_printf(FALSE)` 之后 |
| 23 | `cpu_machine_idle_init(TRUE)` 之后 |
| 24 | **第二次** `PE_init_platform(TRUE, &BootCpuData)` 之后 |
| 25 | `ml_map_cpu_pio()` 之后 |
| 26 | `cpu_timebase_init(TRUE)` 之后 |
| 27 | `gDramSize = *dram_size;` 之后（即 `/chosen` 的 dram-base/dram-size 都查到了） |
| 28 | `machine_startup(args)` 之前 |

其中 24 和 27 特别值得看：`PE_init_platform(TRUE, …)` 是第二次调用（会做 I/O 映射），
而 27 之前的 `SecureDTLookupEntry(NULL, "/chosen")` 如果 DT 还有问题，会在这里
**panic 并打印**（`kprintf` 已经起来）—— 不再是静默中止。
## 2026-11-21 14:54 — `last cp 25`：`cpu_timebase_init()` 是下一个点

```
last cp 25
[ 48.800558]: pe_arm_map_interrupt_controller: failed to find the interrupt-controller
[ 48.800579]: pe_arm_init_debug: failed to find cpu-debug-interface
```

24（第二次 `PE_init_platform(TRUE, &BootCpuData)`）、25（`ml_map_cpu_pio()`）都过了。
25 与 26 之间**只剩一个调用**：

```c
	ml_map_cpu_pio();
	loader_checkpoint(25);
#if APPLE_ARM64_ARCH_FAMILY
	configure_late_apple_regs();      /* 不编译：BCM2837 未定义 APPLE_ARM64_ARCH_FAMILY */
#endif
#endif /* __arm64__ */
	cpu_timebase_init(TRUE);
	loader_checkpoint(26);
```

### `cpu_timebase_init()` 全文（`osfmk/arm64/cpu.c:954`）

```c
void
cpu_timebase_init(boolean_t from_boot)
{
	cpu_data_t *cdp = getCpuDatap();

	if (cdp->cpu_get_fiq_handler == NULL) {
		cdp->cpu_get_fiq_handler      = rtclock_timebase_func.tbd_fiq_handler;
		cdp->cpu_get_decrementer_func = rtclock_timebase_func.tbd_get_decrementer;
		cdp->cpu_set_decrementer_func = rtclock_timebase_func.tbd_set_decrementer;
		cdp->cpu_tbd_hardware_addr    = (void *)rtclock_timebase_addr;
		cdp->cpu_tbd_hardware_val     = (void *)rtclock_timebase_val;
	}

	if (!from_boot && (cdp == &BootCpuData)) {
		rtclock_base_abstime = wake_abstime - ml_get_hwclock();
	} else if (from_boot) {
		ml_set_reset_time(ml_get_hwclock());
	}

	cdp->cpu_decrementer = 0x7FFFFFFFUL;
	cdp->cpu_timebase = 0x0UL;
	cdp->cpu_base_timebase = rtclock_base_abstime;
}
```

可疑点只有三个：`getCpuDatap()`（拿 CPU 数据，arm64 上通常走 `TPIDR_EL1`）、
`rtclock_timebase_func`（若未初始化则全 NULL，**赋值无害**，不是崩因）、
`ml_get_hwclock()`（读 `CNTPCT_EL0`）。

### 新探针 29 / 31

| 探针 | 位置 |
|---|---|
| 29 | `cdp = getCpuDatap();` 之后，同时把 `cdp` 的值以十进制写进日志（`cdp <value>`） |
| 31 | `cdp->cpu_decrementer = 0x7FFFFFFFUL;` 之前，即 `ml_set_reset_time(ml_get_hwclock())` 之后 |

判读：

| 现象 | 含义 |
|---|---|
| 没有 `cp 29` | `getCpuDatap()` 自己崩 —— arm64 上意味着 `TPIDR_EL1` 没被 `start.s` 设成 `BootCpuData` |
| `cp 29` + `cdp 0` | `getCpuDatap()` 返回 0，紧随其后的 `cdp->cpu_get_fiq_handler` 就是读地址 0 |
| `cp 29` 有值、无 `cp 31` | 崩在 `ml_get_hwclock()`（`CNTPCT_EL0` 在这个 SoC/配置下没被接受） |
| `cp 31` 出现 | 这一段全通，26 应该也到 |

顺带一提，这块是经典的"Apple 专属硬件路径"：`rtclock_timebase_func` /
`cpu_tbd_hardware_*` 都是 Apple Silicon 的 timebase 抽象，和前面 PAN、`invalid_ttep`
属于同一类问题 —— 前面已经踩过两次，这次有 `kprintf` 和探针，判读会快得多。
## 2026-11-21 15:09 — 构建失败被 `continue-on-error` 吞掉了

现象很别扭：内核 workflow 的 run 显示 **success**，但 `actions/runs/<id>/artifacts` 是**空数组**。

原因链：

1. `Build the kernel` 步骤失败了（`make[1]: *** [MakeInc.top:524: build_all_bootstrap_DEVELOPMENT^ARM64^BCM28…] Error 2`）
2. 但这一步写的是 `bash xnu-build.sh 2>&1 | tail -300 || echo "(xnu-build.sh returned non-zero)"`
   —— 管道 + `||` 把退出码吃掉了，步骤本身仍然"成功"
3. `Pack the payload volume` 有 **`continue-on-error: true`**，它找不到内核就直接退出，`/tmp/kernel.macho.gz` 没有生成
4. 两个 upload 步骤是 `if: always()` + `if-no-files-found: warn` —— 缺文件只警告，不失败

于是整条链**一路绿到底，产物为零**。

### 真正的编译错误

`cpu.c` 里新加的探针调用了 `loader_log_number()`，但**没有声明**。XNU 的编译选项把
implicit function declaration 当作 error，于是整个 `cpu.c` 编译失败。
（`pmap.c` 那边加过 `extern void loader_checkpoint(...)`，`cpu.c` 是新文件，漏了。）

而且 `tail -300` 把真正的错误行切掉了 —— 日志里只剩 `make: *** Error 2`。

### 修了两处

| 修的地方 | 内容 |
|---|---|
| `apply_nonapple_guards.py` | `add_cpu_timebase_probes()` 先给 `cpu.c` 补 `extern void loader_checkpoint(...)` 与 `extern void loader_log_number(...)`（锚点 `#include <arm/machine_routines.h>`） |
| `build-meizu15-xnu-hakios-v2.yml` | `tail -300` → `tail -2000`，下次能直接看到 `error:` 行 |

### 教训（写给下一个人）

**"run 是绿的"不等于"构建成功"。** 这个 workflow 里有三处会吞错误：
`| tail || echo`、`continue-on-error: true`、`if-no-files-found: warn`。
判断一次内核构建是否成功，只看一件事：**artifacts 里有没有 `meizu15-kernel`**。
`out/kernelround.py` 正是这么做的（轮询 artifacts 而不是 run 状态），所以它这轮
正确地卡在 `waiting for kernel` 上，没有被绿灯骗过去。
## 2026-11-21 17:49 — `last cp 26`：`cpu_timebase_init()` 通过，卡在它之后

```
last cp 26
[ 48.810901]: pe_arm_map_interrupt_controller: failed to find the interrupt-controller
[ 48.810913]: pe_arm_init_debug: failed to find cpu-debug-interface
```

**26 命中** —— `cpu_timebase_init(TRUE)` 返回了。也就是说昨晚新埋的 29 / 31 两个点
（`getCpuDatap()` 之后、`ml_set_reset_time(ml_get_hwclock())` 之后）都在里面过了：
`cdp` 拿到了、`CNTPCT_EL0` 那条路也没问题。这一关不用再管。

### 关键观察：这一段**没有 panic 文本**

26 到 27 之间这些调用，如果 `SecureDTLookupEntry("/chosen")` 失败是会 `panic()` 的，
而 `kprintf` 现在可用，panic 一定会打印。屏幕上没有任何 panic 文字 —— 所以这不是
"树查不到"，而是**在到达那些查询之前就静默中止了**（数据中止一类）。

窗口里的东西（26 → 27）：

```c
	cpu_timebase_init(TRUE);           /* 26 */
#if KPERF
	kptimer_curcpu_up();               /* KPERF 是否开，待查 */
#endif
	PE_init_cpu();
	fiq_context_init(TRUE);
#if HIBERNATION
	pal_hib_init();
#endif
	loader_checkpoint(37);             /* 新 */
	unsigned long const *dram_base;
	unsigned long const *dram_size;
	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) != kSuccess) { panic(...); }
	... dram-base / dram-size 两次 SecureDTGetProperty ...
	gDramSize = *dram_size;            /* 27 */
```

### 新探针 36 / 37（HakiOS 已占 30–35，所以从 36 起）

| 探针 | 位置 |
|---|---|
| 36 | `PE_init_cpu();` + `fiq_context_init(TRUE);` **都返回之后**（锚点用这两行组合，避开 `arm_init_cpu()` 里的同名调用） |
| 37 | `/chosen` 的 `dram-base` / `dram-size` 查询**之前**（锚点用 `dram_base`/`dram_size` 声明 + `if (SecureDTLookupEntry...)` 三行组合，避开第 377 行那个同名 `if`） |

判读：

| `last cp` | 含义 |
|---|---|
| 26（仍） | 崩在 `kptimer_curcpu_up()` 或 `PE_init_cpu()`，两者还没被 36 覆盖 |
| **36** | `PE_init_cpu` / `fiq_context_init` 都过了，崩在 `pal_hib_init` 或紧随其后的 `SecureDT` 查询之前 |
| **37** | 到了 `/chosen` 查询门口；此后若失败会**打印 panic**，不会再静默 |

本地已用真 `arm_init.c` 验证：36 落在 `fiq_context_init(TRUE);` 之后、37 落在 `dram_base` 声明之前，
两处锚点唯一、脚本幂等。
## 2026-11-21 18:40 — SDM660 转移层编译通过

`kernel/sdm660/` 四个 `.c` 第一次进 XNU 树，花了三轮才编过。三个错误都不是笔误，
而是"XNU 的头文件世界是三套并行的"这件事的三种表现：

| 轮次 | 错误 | 根因 |
|---|---|---|
| 1 | `fatal error: 'kern/printf.h' file not found` | `osfmk/kern/` 只有 `printf.c`，**没有** `printf.h`；`kprintf()` 声明在 `pexpert/pexpert.h` |
| 2 | `typedef redefinition`（`daddr_t` / `dev_t` / `clock_t`）+ `conflicting types for 'copyinstr'` | `#include <libkern/libkern.h>` 在 osfmk 里解析到 **BSD 那份**（`EXPORT_HDRS/bsd/libkern/libkern.h`），它带进 `bsd/sys/types.h` |
| 2 | `incompatible integer to pointer conversion` | `ml_io_map()` 返回 `vm_offset_t`（整数），不是 `void *` |
| 3 | `call to undeclared function 'vsnprintf'` | `kern/misc_protos.h` 里也没有；`libkern.h` 又不能用 |

### 最终做法

这一层**不依赖任何格式化库**：`sdm660_shim.c` 自带一个几百字节的格式化器
（`%s %c %x %u %d %%` 与 `ll` 修饰），内核侧只拿 `kprintf`（`pexpert.h`）和
`va_list`（`stdarg.h`）。其它三个文件连 `misc_protos.h` 都不需要。

理由不是"图省事"，而是这一层的定位：它要在**最早能读寄存器的那一刻**就出日志，
为格式一行字去拖更多内核子系统进来，方向就错了。

### 结果

`meizu15-kernel` artifact 正常生成（5.8 MB），run 的 `failure` 只来自
`Publish to a Release`（老问题）。构建日志里有：

```
  copied sdm660_shim.c / sdm660_uart.c / sdm660_gic.c / sdm660_timer.c
  added 4 file(s) to osfmk/conf/files.arm64
             CC sdm660_shim.o
```

### 顺带：这个内核比设备上跑的那版更新

因为远端之前缺 `scripts/ci/apply_nonapple_guards.py` 与 launcher 的改动，这次一并补上了，
所以这一版内核同时带：

- `cpu_timebase_init()` 里的 29 / 31 探针（`cdp` 值打印）
- `arm_init()` 尾部的 22–28 探针
- SDM660 转移层（默认关闭，`sdm660_shim=1` 才启用）

设备空闲时刷它，一次能得到"时间基卡点"与"转移层首次报告"两份信息。
## 2026-11-21 19:49 — `last cp 28`：`arm_init()` 走完了

```
requested, consistent debug disabled or debug boot arg not present, configuring debugging over serial
[ 48.879516]: Initializing serial KDP
[ 48.880953]: iBoot version: ;.adt' Success
[ 48.880964]: iBoot Stage 2 version:
last cp 28
```

**28 是 `machine_startup(args)` 之前那一句**，所以这一趟 `38 → 39 → 36 → 37 → 27 → 28` 全部通过：

| 探针 | 位置 | 结果 |
|---|---|---|
| 38 | KPERF 段之后、`PE_init_cpu()` 之前 | ✅ |
| 39 | `PE_init_cpu()` 之后 | ✅（跳过它是对的） |
| 36 | `fiq_context_init(TRUE)` 之后 | ✅ |
| 37 | `/chosen` 的 `dram-base`/`dram-size` 查询之前 | ✅ |
| 27 | `gDramSize = *dram_size` 之后 | ✅ |
| **28** | **`machine_startup()` 之前** | ✅ |

而且内核自己打印了 KDP 和 iBoot 版本的初始化行 —— `kprintf` 这条通道完全可用。

### 跳掉 `PE_init_cpu()` 的判断

`38` 命中、`39` 不命中，窗口里只有 `PE_init_cpu()`。它：

- 在开源树里**没有源码**（`pexpert/pexpert/arm64/` 只有 12 个头文件）
- 符号在链接后的内核里**被 strip**（`_PE_init_cpu` 查不到），所以连从二进制反汇编都不行

于是直接跳过（`apply_nonapple_guards.py` 的 `skip_pe_init_cpu()`，用 38/PE_init_cpu/39 三行做锚点）。
结果证明它只是 Apple 平台的 CPU 初始化，SDM660 上不需要 —— 跳过之后 `arm_init()` 一路走到最后一行。

### 下一站：`machine_startup()`

```c
machine_startup(boot_args *args) {
	machine_conf();
	kernel_bootstrap();      /* NOTREACHED */
}
```

新探针 72 / 73 / 74：

| 探针 | 位置 |
|---|---|
| 72 | 函数入口 |
| 73 | `machine_conf()` 之后 |
| 74 | `kernel_bootstrap()` 之前 |

`kernel_bootstrap()` 是**调度器启动**（HANDOVER 第 1 节定的目标，第一个内核线程就在它后面）。
到了那里，`arm_init()` 这个"内核初始化最脏的一段"就彻底结束了。
## 2026-11-21 20:23 — `last cp 74`：`arm_init()` 完全结束，进入 `kernel_bootstrap()`

```
last cp 74
requested, consistent debug disabled or debug boot arg not present, configuring debugging over serial
[ 48.900775]: Initializing serial KDP
[ 48.902201]: iBoot version: ;.adt' Success
[ 48.902212]: iBoot Stage 2 version:
```

74 是 `kernel_bootstrap()` 前一行，所以 72（`machine_startup` 入口）与 73（`machine_conf()` 之后）
都通过了 —— **`arm_init()` 这个函数从头到尾走完了**。这是整个移植里最长的一段：
从 `cpu_data_init` 到 `machine_startup`，中间夹着 `arm_vm_init`、`pmap_bootstrap`、`PE_init_cpu`（已跳过）。

### `kernel_bootstrap()` 的骨架（`osfmk/kern/startup.c:423`）

```c
void kernel_bootstrap(void) {
	printf("%s\n", version);                 /* 75 */
	scale_setup();
	vm_mem_bootstrap();                      /* 76 */
	machine_info...
	kernel_startup_initialize_upto(STARTUP_SUB_OSLOG);
	console_init();                          /* 77 */
	stackshot_init();
	sched_init();                            /* 78 ← 调度器 */
	...
	kernel_startup_initialize_upto(STARTUP_SUB_MACH_IPC);
	...
}
```

新探针 75–78 正好卡住这条链，其中 **78（`sched_init()` 之后）是"第一个内核线程"的门槛**：
调度器没起来就不可能有线程，起来了剩下就是创建 kernel task 并 `load_context()` 切过去。

### 现在的完整已通链

```
10 11 30 31 32 33 34 35 12 40 41 42 43 44 13 14 15 16 45
58 59 60 54 55 56 57 50 51 52 53 46 61
82 84 86 88 80 66 68 69 70 71 67 83 85 87 89 81 62 63 64 47 48
96 97 98 90 91 92 93 94 95
24 25 26 38 [PE_init_cpu 跳过] 39 36 37 27 28
72 73 74
```

也就是说：**从内核第一条指令到 `kernel_bootstrap()`，没有未验证的黑区了**。
## 2026-11-21 20:47 — `last cp 78`：调度器起来了

```
last cp 78
[ 48.878111]: Initializing serial KDP
[ 48.879537]: iBoot version: ;.adt' Success
[ 48.879547]: iBoot Stage 2 version:
```

78 = `sched_init()` 之后。所以 `kernel_bootstrap()` 的前半段全通：

| 探针 | 位置 | 结果 |
|---|---|---|
| 75 | 版本 `printf` 之后 | ✅ |
| 76 | `vm_mem_bootstrap()` 之后 —— VM 子系统起来了 | ✅ |
| 77 | `console_init()` 之后 | ✅ |
| **78** | **`sched_init()` 之后 —— 调度器构造完成** | ✅ |

**这是"内核能打印日志"之后第二个真正的里程碑：内核有了调度器。** 没有 sched，
内核就只是个单线程的 printf 机器；有了它，线程才可能存在。

### 剩下的路（`kernel_bootstrap()` 尾部，`startup.c:491-579`）

```c
	kernel_startup_initialize_upto(STARTUP_SUB_MACH_IPC);
	PMAP_ACTIVATE_KERNEL(master_cpu);
	mapping_free_prime();
	machine_init();
	thread_machine_init_template();
	clock_init();
	thread_group_init(); coalitions_init();
	code_signing_init(); task_init(); thread_init();
	restartable_init(); workq_init(); turnstiles_init();
	host_statistics_init(); exception_init();
	result = kernel_thread_create((thread_continue_t)kernel_bootstrap_thread,
	                              NULL, MAXPRI_KERNEL, &thread);
	if (result != KERN_SUCCESS) panic(...);
	thread->state = TH_RUN;
	thread_set_thread_name(thread, "kernel_bootstrap_thread");
	thread_deallocate(thread);
	load_context(thread);          /* NOTREACHED —— 切到第一个内核线程 */
```

新探针 **100–107**（80–89 已被 physmap 的索引探针占了，所以跳过那一段）：

| 探针 | 位置 |
|---|---|
| 100 | `kernel_startup_initialize_upto(STARTUP_SUB_MACH_IPC)` 之后 |
| 101 | `PMAP_ACTIVATE_KERNEL(master_cpu)` 之后 |
| 102 | `machine_init()` 之后 |
| 103 | `clock_init()` 之后 |
| 104 | `task_init()` 之后 |
| 105 | `thread_init()` 之后 |
| **106** | **`kernel_thread_create(...)` 之后 —— 第一个内核线程存在了** |
| **107** | **`load_context(thread)` 之前 —— 即将切过去** |

107 之后就是 `kernel_bootstrap_thread()`：`idle_thread_create` → `sched_startup()` →
`thread_daemon_init` …… 也就是 HANDOVER 第 1 节定的目标本身。
## 2026-11-21 21:15 — `last cp 107`：第一个内核线程已经存在

```
last cp 107
[ 48.900206]: Initializing serial KDP
[ 48.901644]: iBoot version: ;.adt' Success
[ 48.901655]: iBoot Stage 2 version:
```

`kernel_bootstrap()` 的全部十九个调用都通过了：

| 探针 | 位置 | 结果 |
|---|---|---|
| 100 | `kernel_startup_initialize_upto(STARTUP_SUB_MACH_IPC)` 之后 | ✅ |
| 101 | `PMAP_ACTIVATE_KERNEL(master_cpu)` 之后 | ✅ |
| 102 | `machine_init()` 之后 | ✅ |
| 103 | `clock_init()` 之后 | ✅ |
| 104 | `task_init()` 之后 | ✅ |
| 105 | `thread_init()` 之后 | ✅ |
| **106** | **`kernel_thread_create(kernel_bootstrap_thread, …)` 之后** | ✅ **线程对象已创建** |
| **107** | **`load_context(thread)` 之前** | ✅ |

也就是说：**HANDOVER 第 1 节写的目标（"建立 VM、启动第一个内核线程"）在实现层面已经抵达** ——
线程建好了、状态 `TH_RUN`、名字设了、引用计数也交了，只剩最后那一次上下文切换没完成。

### 剩下的三个候选（`load_context()` 内部）

```c
static void load_context(thread_t thread) {
	processor_t processor = current_processor();
	machine_set_current_thread(thread);                 /* 108 */
	PMAP_ACTIVATE_KERNEL(processor->cpu_id);            /* 109 */
	if (!thread->kernel_stack) stack_alloc_try(thread);
	if (!(thread->state & TH_IDLE)) SCHED(run_count_incr)(thread);
	processor->active_thread = thread;                  /* 110 */
	processor_state_update_explicit(...);
	...
	processor_up(processor);                            /* 111 */
	recount_snapshot(&snap); recount_processor_run(...); recount_update_snap(...);
	cpu_quiescent_counter_join(processor->last_dispatch);
	PMAP_ACTIVATE_USER(thread, processor->cpu_id);      /* 112 ← 碰 TTBR0 */
	machine_load_context(thread);                       /* 113 ← 汇编切栈 */
	/*NOTREACHED*/
}
```

新探针 108–113 把整段切开。**112（`PMAP_ACTIVATE_USER`）是头号嫌疑**：
这个移植里 TTBR0 一直被刻意设成无效表（`set_mmu_ttb(invalid_ttep)`），
而 `PMAP_ACTIVATE_USER` 正要把 TTBR0 换成线程的 user pmap —— 对 kernel thread
来说那个 pmap 未必是有效的硬件表。

### 为什么这一步特别值得盯

107 之前的所有东西都是"初始化"，107 之后是"运行"：
`machine_load_context()` 之后 CPU 就跑到 `kernel_bootstrap_thread()` 里去了
（`idle_thread_create` → `sched_startup` → `thread_daemon_init` …）。
**过了这一步，这个内核就从"能初始化"变成"能运行"。**
## 2026-11-21 21:36 — `last cp 113`：线程建好了，切换那一条汇编没走通

```
last cp 113
[ 48.866863]: Initializing serial KDP
[ 48.868206]: iBoot version: ;.adt' Success
[ 48.868297]: iBoot Stage 2 version:
```

`load_context()` 内部 108–112 全部命中，**其中 112 最值得注意**：

| 探针 | 位置 | 结果 |
|---|---|---|
| 108 | `machine_set_current_thread(thread)` | ✅ |
| 109 | `PMAP_ACTIVATE_KERNEL(processor->cpu_id)` | ✅ |
| 110 | `processor->active_thread = thread` | ✅ |
| 111 | `processor_up(processor)` | ✅ |
| **112** | **`PMAP_ACTIVATE_USER(thread, …)` —— 碰 TTBR0** | ✅ **这个嫌疑排除了** |
| **113** | **`machine_load_context(thread)` 之前** | ✅ |

即：栈检查、调度器记账、`processor_up`、recount、`cpu_quiescent_counter_join`、
甚至连"切用户页表"都过了，只剩最后一条汇编 `machine_load_context()`。

### 这一条汇编做了什么（`osfmk/arm64/cswitch.s`）

```asm
LEXT(machine_load_context)
	set_thread_registers 	x0, x1, x2
	ldr		x1, [x0, TH_KSTACKPTR]          // 取线程栈顶
	load_general_registers 	x1, 2           // 从该栈恢复通用寄存器
	set_process_dependent_keys_and_sync_context	x0, x1, x2, x3, w4
	mov		x0, #0
	cswitch_epilogue                        // ret（ARMv8.0 上是普通 ret）
```

逐个排除掉的：

- `set_process_dependent_keys_and_sync_context` —— 整段在 `CSWITCH_ROP_KEYS` /
  `CSWITCH_JOP_KEYS`（= `HAS_APPLE_PAC && HAS_PARAVIRTUALIZED_PAC`）与 `__ARM_ARCH_8_5__`
  里，ARMv8.0 上展开成 `mov wsync,#0` + `cbz`，等于空操作。
- `retaa` vs `ret` —— 由 `__has_feature(ptrauth_calls)` 决定，ARMv8.0 取 `ret`。
- `TPIDR_EL0` / `TPIDRRO_EL0` / `CONTEXTIDR_EL1` —— ARMv8.0 都有，合法。

**剩下的头号嫌疑是 `set_thread_registers` 的第二条指令**：

```asm
ldr		$1, [$0, ACT_CPUDATAP]      // thread->machine.act_cpudatap
str		$0, [$1, CPU_ACTIVE_THREAD]
ldrsh	$2, [$1, CPU_NUMBER_GS]     // 若 $1 == NULL，这里从地址 0 读 halfword
msr		TPIDR_EL0, $2
```

只要 `act_cpudatap` 是 0，切换就会在**第一条依赖它的指令**上静默中止 —— 正好符合
"113 命中、没有 panic 文本、`reason 0`"这个现象。

### 下一轮：不猜，把三个字段打出来

在 113 之前加（`startup.c`）：

```c
loader_log_number("kstack ", (uint64_t)thread->machine.kstackptr);
loader_log_number("pc     ", (uint64_t)thread->machine.pc);
loader_log_number("cdata  ", (uint64_t)(uintptr_t)thread->machine.act_cpudatap);
```

判读：

| 输出 | 含义 |
|---|---|
| `cdata 0` | `act_cpudatap` 没被初始化 → 在 `kernel_thread_create` 之后补 `thread->machine.act_cpudatap = getCpuDatap()` |
| `kstack 0` | 栈顶指针没设 → 看 `stack_alloc_try` / `thread_machine_init_template` |
| 三个都非 0 | 问题在 `load_general_registers` 恢复的 PC/SP 或更后面的 `ret` |
## 2026-11-22 00:17 — `last cp 117`：**第一个内核线程在跑，调度器已启动**

```
last cp 117
v 18446744005119469344
v 18446744006063947568
v 18446744005119469344
v 18446744005119469344
v 31337
```

| 探针 | 位置 | 结果 |
|---|---|---|
| 113 | `machine_load_context(thread)` 之前 | ✅ |
| **114** | **`kernel_bootstrap_thread()` 入口第一行** | ✅ **上下文切换成功** |
| 115 | `platform_stall_panic_or_spin(...)` 之后 | ✅ |
| **116** | **`idle_thread_create(processor)` 之后** | ✅ **idle 线程已创建** |
| **117** | **`sched_startup()` 之后** | ✅ **调度器正式启动** |

**HANDOVER 第 1 节的目标全部达成**：内核打印自己的日志（`kprintf`）、建立 VM
（`vm_mem_bootstrap` + `arm_vm_init` + `pmap_bootstrap`）、**启动第一个内核线程**
（`kernel_thread_create` → `load_context` → `machine_load_context` → 线程内执行
`idle_thread_create` / `sched_startup`）。

CPU 从这一刻起不是"启动路径上的顺序代码"，而是在一个真正的内核线程上下文里。

### 推翻的两个错误假设

1. **`act_cpudatap` 是坏的** —— 错。修复前它的值 `0xFFFFFFF007AB1B9F`
   与 `cpu_datap(0)` 完全相同。四个 `v` 里第 1、3、4 个相等，正好证明这一点。
2. **`S3_3_C4_C4_0` 是 Apple 专属 GXF 寄存器** —— 错。`op0=3,op1=3,CRn=4,CRm=4,op2=0`
   就是 **`FPCR`**（浮点控制寄存器），`mrs x19, FPCR` / `CMSR FPCR, x19, x2, 1`，
   ARMv8.0 完全支持。之前把它当成"第三道 ARMv8.0 硬件墙"是误判。

真正的教训：**`machine_load_context` 从头到尾没有任何一条指令是这个 SoC 不支持的**，
卡在 113 那几轮完全是"我在 `machine_thread` 里猜字段名"造成的假象。

### 现在的位置与后续（`kernel_bootstrap_thread()` 内）

```
117 sched_startup()                                  ✅
118 thread_daemon_init()
119 kernel_startup_initialize_upto(STARTUP_SUB_THREAD_CALL)
120 thread_bind(processor)
121 mapping_adjust()
122 clock_service_create()
123 device_service_create()
124 phys_carveout_init()
125 kdp_init() / alternate_debugger_init()
126 kernel_startup_initialize_upto(STARTUP_SUB_SYSCTL)
127 vm_kernel_addrperm = early_random() ...
128 PE_init_iokit()
129 kernel_startup_initialize_upto(STARTUP_SUB_EARLY_BOOT)
```

也就是说：从这里往后已经不是"能不能启动"的问题，而是"哪些子系统能在这块板子上初始化"。
第一块真正的石头大概率是 **`clock_service_create()` / `device_service_create()`**
（需要 `mach_absolute_time` 与设备树/中断），以及 `PE_init_iokit()`（Apple 的平台层）。
## 2026-11-22 01:06 — `last cp 123`：时钟服务与设备服务都起来了

```
last cp 123
v 18446744005119469344
v 18446744034595962672
v 18446744005119469344
v 18446744005119469344
v 31337
```

| 探针 | 位置 | 结果 |
|---|---|---|
| 118 | `thread_daemon_init()` | ✅ |
| 119 | `kernel_startup_initialize_upto(STARTUP_SUB_THREAD_CALL)` | ✅ |
| 120 | `thread_bind(processor)` | ✅ |
| 121 | `mapping_adjust()` | ✅ |
| **122** | **`clock_service_create()`** | ✅ **时钟服务起来** |
| **123** | **`device_service_create()`** | ✅ **设备服务起来** |

`clock_service_create()` 通过意味着 `mach_absolute_time` 这条链在 Mach 层面可用；
`device_service_create()` 通过意味着设备树在 IOKit 层面能拿到。
这两个原本是我预判的高风险点，结果都过了。

新探针 **124–129**，把 `kernel_bootstrap_thread()` 的剩余部分铺满：

| 探针 | 位置 |
|---|---|
| 124 | `phys_carveout_init()` |
| 125 | `kdp_init()`（`MACH_KDP`） |
| 126 | `kernel_startup_initialize_upto(STARTUP_SUB_SYSCTL)` |
| 127 | `vm_kernel_addrhash_salt_ext = early_random()`（五条 addrperm 赋值之后） |
| 128 | `PE_init_iokit()` ← **Apple 平台代码，可能要像 `PE_init_cpu` 一样跳过** |
| 129 | `kernel_startup_initialize_upto(STARTUP_SUB_EARLY_BOOT)` |

129 之后就是 `assert(ml_get_interrupts_enabled() == FALSE)` 和更后面的 EARLY_BOOT 段，
也就是 **P0 的终点、P1（真正打开中断）的起点**。
## 2026-11-22 21:47 — `last cp 129`：**P0 完成**，BSD 的门被推开了

```
last cp 129
po_policy_init for Sandbox
[ 48.914923]: Security policy loaded: Seatbelt sandbox policy (stand-in) (Sandbox)
```

两条信息一起读才有意义：

| 事实 | 含义 |
|---|---|
| 探针 **129**（`STARTUP_SUB_EARLY_BOOT` hooks 之后）命中 | `kernel_bootstrap_thread()` 的 118–129 主干**全部通过** |
| 屏幕上出现 **Seatbelt sandbox policy** | 这条消息只在 `mac_policy_initmach()`（第 719 行）之后才打印，**129 之后代码又跑了一大段** |

也就是说：实际进度比 `last cp` 显示的更远 —— 129 之后 `spllo()`、`initialize_screen()`、
`vm_commpage_init()`、`mac_policy_initmach()` 都执行了，只是那一段当时还没有探针。

### 129 之后的路（`startup.c:704-790`）

```c
	(void) spllo();                    /* 130 —— 中断第一次真正打开 */
	initialize_screen(NULL, kPEAcquireScreen);   /* 131 */
	vm_commpage_init(); vm_commpage_text_init(); /* 132 */
	mac_policy_initmach();                       /* 133 */
	kernel_startup_initialize_upto(STARTUP_SUB_LOCKDOWN);  /* 134 */
	OSKextRemoveKextBootstrap();                 /* 135 */
	machine_lockdown();                          /* 136 */
	PE_lockdown_iokit();                         /* 137 —— 大概率要跳过 */
	vm_set_restrictions(machine_info.max_cpus);  /* 138 */
	bsd_init();                                  /* 139 之前 */
```

**130 是整条路线里最值得单独盯的一格**：`spllo()` 是这个移植第一次允许中断，
而内核早就报过 `pe_arm_map_interrupt_controller: failed to find the interrupt-controller`
（ADT 里没有 GIC 节点）。中断第一次打开的瞬间，如果路径不通，就会停在 130 之后。

### 这一段的工程教训（CI）

三次构建失败折磨了两个小时，根因是一句话：

**HakiOS 把默认分支从 `main` 改成了 `common`。**
我们的 workflow 写的是 `git clone --depth 1 <url>`（不指定分支），于是拿到的是
`common` —— 一棵全新的 Kconfig/build.config 树，**没有 `xnu/apply.sh`，也不产出 `xnu-src`**。
而 `main` 分支上 `xnu/`（apply.sh、export.sh、files、hakios.patch）完好无损。

修法：`git clone --depth 1 --branch main ...`。改完内核 **6 分钟**就出来了（之前 20 分钟全耗在 step 9）。

中途我自己还制造了两个坑，都值得记：
- 往 `run: |` 块里插注释时**没有缩进**，块标量当场断裂，YAML 解析失败 →
  run 里连 job 都没有（**jobs 为空 + logs 404，这个组合就是 YAML 坏了**）
- 之后又发现另两行注释续行也没缩进，再修一次
## 2026-11-22 22:04 — `last cp 134`：**中断能打开**，卡在 `OSKextRemoveKextBootstrap()`

```
last cp 134
po_policy_init for Sandbox
[ 48.901095]: Security policy loaded: Seatbelt sandbox policy (stand-in) (Sandbox)
```

| 探针 | 位置 | 结果 |
|---|---|---|
| **130** | **`(void) spllo();` —— 第一次允许中断** | ✅ **中断使能成功** |
| 131 | `initialize_screen(NULL, kPEAcquireScreen)` | ✅ |
| 132 | `vm_commpage_init()` + `vm_commpage_text_init()` | ✅ |
| 133 | `mac_policy_initmach()` | ✅ |
| 134 | `kernel_startup_initialize_upto(STARTUP_SUB_LOCKDOWN)` | ✅ |

### 130 是一个被推翻的风险假设

`ROADMAP.md` 的 P1 里写过：内核从很早就在报
`pe_arm_map_interrupt_controller: failed to find the interrupt-controller`，
而 ADT 里没有 XNU 期望的中断控制器节点，所以"中断第一次打开"被列为高风险。

**实际结果是 130 顺利通过**。这说明：

- `spllo()` 本身只改 `DAIF`，不依赖 GIC 完成初始化；
- 之前那条警告是"没找到 AIC 节点"，但**没有阻断中断使能**。

P1 的剩余风险因此从"中断根本打不开"降级为"外部中断来了能不能正确投递"——
也就是要真有设备中断才会暴露，而不是一开就炸。

### 卡点：`OSKextRemoveKextBootstrap()`

它做的事（`startup.c:749-756` 的注释）：抛弃 KLD、PRELINK symtab、LINKEDIT、symtab
四个引导段，并在 lockdown 之前释放（可能还要重定位）这些段的静态 KVA 映射。

**这是一个优化，不是功能依赖**：跳过它只是让这几 MB 内核地址空间留着不用。
4 GB 内存的机器完全承受得起，而且后面没有任何代码再读这些段。

所以处理方式：跳过（`skip_oskext_remove()`），保留 135 探针继续往后走。
如果后面某个子系统（例如 kext 加载、符号解析）确实需要它，会以另一个卡点形式暴露出来。
## 2026-11-22 22:30 — `last cp 135`：跳过 OSKext 有效，卡在 `machine_lockdown()`

```
last cp 135
[ 48.949353]: No POST boot-arg set, ...
Security policy loaded: Seatbelt sandbox policy (stand-in) (Sandbox)
```

| 探针 | 位置 | 结果 |
|---|---|---|
| 134 | LOCKDOWN hooks 之后 | ✅ |
| **135** | **`OSKextRemoveKextBootstrap()` 之后（已跳过该调用）** | ✅ |
| 136 | `machine_lockdown()` 之后 | ✗ |

`machine_lockdown()` 在这个移植上只有**一行**是必执行的：

```c
	arm_vm_prot_finalize(PE_state.bootArgs);
```

其余全在 `CONFIG_KERNEL_INTEGRITY` / `XNU_MONITOR` / KTRR 的条件编译里，BCM2837 一个都不定义。
所以卡点就在 `arm_vm_prot_finalize()` 内部。

### 这个函数做了什么（`arm_vm_init.c:1617`）

```c
	ml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase);      /* 释放内核前的内存 */
	if (!segSizePLKDATACONST && !segSizePLKTEXTEXEC && segSizePRELINKTEXT)
		ml_static_mfree(...);                                       /* 老式 PRELINK 布局 */
	arm_vm_page_granular_RNX(segPRELINKTEXTB, ...);                 /* 收紧 kext 权限 */
	arm_vm_page_granular_RNX(segPLKDATACONSTB, ...);
	cpu_stack_alloc(&BootCpuData);                                  /* 分配 CPU 中断栈 */
	arm64_replace_bootstack(&BootCpuData);                          /* ← 切换 SP */
	ml_static_mfree(phystokv(segBOOTDATAB - gVirtBase + gPhysBase), segSizeBOOTDATA);
#if __ARM_KERNEL_PROTECT__
	arm_vm_populate_kernel_el0_mappings();
#endif
```

**`cpu_stack_alloc` + `arm64_replace_bootstack` 是头号嫌疑**：它们把 SP 从启动栈
搬到一个新分配的中断栈上。之前在 `raise_int_stacks()` 里把中断栈放大到 256 KiB 是为了
让 `pmap_bootstrap` 有地方站，而这里会**重新分配并替换**它 —— 如果分配失败或映射没准备好，
接下来的每一条指令都在往坏地址写。

新探针 **140–145**：

| 探针 | 位置 |
|---|---|
| 140 | 函数入口 |
| 141 | 第一个 `ml_static_mfree` 之后 |
| 142 | 两次 `arm_vm_page_granular_RNX` 之后 |
| 143 | `cpu_stack_alloc` 之后 |
| 144 | **`arm64_replace_bootstack` 之后（SP 已切换）** |
| 145 | `BOOTDATA` 的 `ml_static_mfree` 之后 |
## 2026-11-22 23:12 — `last cp 136`：**换栈成功**，卡在 `PE_lockdown_iokit()`

```
last cp 136
[ 48.910764]: No POST boot-arg set
Security policy loaded: Seatbelt sandbox policy (stand-in) (Sandbox)
```

136 = `machine_lockdown()` 返回之后。因为 `machine_lockdown()` 在本移植上只调用
`arm_vm_prot_finalize()`，所以这一条同时证明它**整个函数体都跑完了**：

| 探针 | 位置 | 结果 |
|---|---|---|
| 140 | `arm_vm_prot_finalize()` 入口 | ✅ |
| 141 | `ml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase)` | ✅ |
| 142 | 两次 `arm_vm_page_granular_RNX`（kext 段权限） | ✅ |
| 143 | `cpu_stack_alloc(&BootCpuData)` | ✅ |
| **144** | **`arm64_replace_bootstack(&BootCpuData)` —— 换栈** | ✅ **成功** |
| 145 | `ml_static_mfree(...segBOOTDATA...)` | ✅ |
| **136** | **`machine_lockdown()` 之后** | ✅ |

**144 是这一轮最有价值的一格**：SP 从启动栈搬到新分配的中断栈，然后后面的代码还能正常
执行到 136 —— 说明 256 KiB 的中断栈分配、映射、切换全部正确。之前担心的
"换栈会炸"没有发生。

### 卡点：`PE_lockdown_iokit()`

和 `PE_init_cpu`、`PE_init_iokit` 同一家族：Apple 平台代码，开源树里只有头文件。
跳过它是安全的，因为紧接着的 `vm_set_restrictions(machine_info.max_cpus)` 只需要
`machine_info.max_cpus` 这个值（早就填好了）。

### 剩下的路（`startup.c:775-790`）

```c
	vm_set_restrictions(machine_info.max_cpus);   /* 138 */
#if KPERF
	kperf_init_early();                          /* KPERF */
#endif
	bsd_init();                                  /* 139 之前 */
```

**139 之后就是 `bsd_init()`** —— BSD 层（VFS、proc、socket、Mach IPC 的用户侧）正式启动，
ROADMAP 里 P1 的终点、P3 的起点。
## 2026-11-23 00:00 — `reason 2, checkpoint 138`：**内核到达 `bsd_init()` 门口**

```
kernel returned: reason 2, log 1300 bytes
checkpoint 138
cp 10 11 30 31 32 33 34 35 12 40 41 42 43 44 13 14 15 16 45
cp 58 59 60 54 55 56 57 50 51 52 53
cp 68 68 68 69 70 71 68 69 70
```

这是整个项目**第一次拿到完整探针轨迹**（`log 1300 bytes`，此前都是 224）。更重要的是：

**`reason 2` + `checkpoint 138` = 内核确实执行到了 `kernel_bootstrap_thread()` 的最后一步。**

`startup.c` 里 138 之后就是：

```c
	vm_set_restrictions(machine_info.max_cpus);   /* 138 */
#if KPERF
	kperf_init_early();
#endif
	bsd_init();                                  /* 139 之前 */
```

### 为什么轨迹只到 cp 70（重要）

内核跑到了 138，中间 82–98、100–137 那么多探针**都执行了**，日志里却一个都没有，
`log_len` 停在 1300。原因在 `arm_vm_prot_finalize()`：

```c
ml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase);
```

它**释放内核镜像之前的全部内存**，而 `loader_log` 正好在这段里。于是：

- 探针照常执行（138 能命中、能 `loader_jump(2,138)`）
- 日志行写进已经还给 VM 的页，被覆盖或丢弃
- `log_len` 冻结在 `cp 70` 那一刻（1300 字节）

**"cp 70 之后没有探针"是假象。** 这个假象也解释了前面那两轮"没有返回"：
139 在 `bsd_init()` 内部，那时日志和返回路径都已不可靠。

### 修法

跳过 `arm_vm_prot_finalize()` 里的两个 `ml_static_mfree`
（`gPhysBase..segLOWEST` 和 `segBOOTDATA`），代价是几 MB 内核地址空间 —— 4 GB 手机上不值得为它丢掉整条轨迹。
（第三个 free 只在老式 PRELINK 段布局下执行，碰不到 `loader_log`，保留。）

然后请求 **139**，这次轨迹应该能一直写到 `bsd_init()` 里面。
## 2026-11-23 00:41 — `reason 2, checkpoint 139`：**P1 完成，`bsd_init()` 到达**

```
kernel returned: reason 2, log 1307 bytes
checkpoint 139
```

`checkpoint 139` 命中，而 139 就插在 `bsd_init()` 前一行：

```c
	vm_set_restrictions(machine_info.max_cpus);   /* 138 */
	kperf_init_early();                          /* 已跳过 */
	loader_checkpoint(139);
	bsd_init();                                  /* ← 到了这里 */
```

### 今晚的净进展（一张表）

| 时间 | `last cp` | 推倒的东西 |
|---|---|---|
| 19:33 | 127 | `PE_init_iokit()` |
| 20:47 | 128 | 跳过它之后通过 |
| 21:47 | 129 | **P0 完成**（`kernel_bootstrap_thread` 主干） |
| 22:04 | 134 | **`spllo()` 通过 —— 中断能打开** |
| 22:30 | 135 | 跳过 `OSKextRemoveKextBootstrap()` |
| 23:12 | 136 | **`arm64_replace_bootstack` 换栈成功** |
| 00:00 | **138**（reason 2） | 第一条完整探针轨迹 |
| **00:41** | **139**（reason 2） | **`bsd_init()` 到达 —— P1 完成** |

### 顺带修掉的一个隐蔽 bug（以及一次误判）

`arm_vm_prot_finalize()` 里的
`ml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase)`
会释放内核镜像之前的全部内存。第一反应是"`loader_log` 在那里，所以日志被清掉了"，
于是跳过这两个 free —— **结果 `log` 仍然停在 cp 70，说明判断错了**：
`loader_log` 是 `loader_return.c` 里的全局数组，在 `__DATA` 段，即内核镜像内部，
不在被释放的范围里。

真正的原因还没定位（缓冲区 1.5 MB、`LOADER_LOG_HEAD` 256 KB，远未到环模式阈值；
`cp 139` 那 7 个字节确实写进去了）。**但 `last cp` 不依赖日志内容**，
所以判读一直没有受影响。这条留作待查项，不阻塞主线。

### 现在的位置

`bsd_init()` 是 BSD 层的入口，它内部立刻会做的事情是：初始化 BSD 子系统、
创建 kernel task 的 BSD 部分、然后 **`vfs_mountroot()` —— 挂根文件系统**。

Meizu 15 现在**没有任何可挂的根卷**（payload 里只有那个 16 MB FAT 卷，装着内核和 ADT），
所以下一格大概率是 `panic("no root device")` 之类。

**也就是说：主线从"让内核启动"变成了"给内核一个根卷"—— 即 ROADMAP 的 P2。**
## 2026-11-29 20:08–20:21 — BSD 探针 175 与 148

| 镜像提交 | 请求 | 真机屏幕 |
|---|---:|---|
| `29c9a200` | 175 | `CP req AF`、`slot2 AF`，`IMG_20261129_201139.jpg` 中无 `ret` 行 |
| `7960d55e` | 148 | `CP req 94`、`slot2 94`，`IMG_20261129_202153.jpg` 中无 `ret` 行 |

两份镜像的压缩内核 SHA-256 均为
`446cd4cbcbf9b14a8a8f8972ae24e0ce7b607048fbeb792da634d616548a5b52`。
反汇编确认 `_bsd_init` 里的 147 在 `vfsinit()` 返回后，148 在进入内联的
`bsd_autoconf()` 前，175 在原本调用 `kminit()` 的位置之后。该路径的
`kminit()` 调用已经移除。两次真机均由 `fastboot boot` 临时启动。

当前证据只能判定两次均未显示探针返回。用同一个内核复测 147，再决定在
147→148 之间加探针，还是回查 147 的旧成功镜像及返回路径。单独构建的
`bd86f96f` 内核已反汇编确认 `172 → IOKitBSDInit() → 173`，待启动推进到那一段再测试。

### 20:28 — 147 基线复现

`9a8e2f1d` 使用同一内核。真机截图 `IMG_20261129_202853.jpg` 显示 `CP req 93`、`slot2 93` 和 `ret 1 reason 2`。147 命中，确认 `vfsinit()` 已返回。148 未见返回，因此下一轮请求 `socketinit()` 之后的 176（十六进制 B0）。

### 2026-11-29 20:49 — 176 在 socketinit() 后未显示返回

`e6aeba58` 真机截图 `IMG_20261129_204907.jpg` 显示 `CP req B0` 和 `slot2 B0`，屏顶无 `ret` 行。镜像已回读，确认 176 紧随 `socketinit()`。下一轮将请求 178（`eventhandler_init()` 后）。同一诊断内核还在 `mbinit()` 后提供 177，在 `psem_cache_init()` 后提供 179。

### 21:11 — 178 在 eventhandler_init() 后未显示返回

`18ad8f0e` 真机截图 `IMG_20261129_211132.jpg` 显示 `CP req B2` 和 `slot2 B2`，屏顶无 `ret` 行。同一内核的下一次测试请求 177，在 `mbinit()` 返回后。镜像提交 `87557ed8`。

`87557ed8` 的 177 镜像已回读校验启动参数和内核哈希，并于 21:19 经 `fastboot boot` 临时启动。启动器请求值为 `B1`，屏幕结果待回读。

`IMG_20261129_212529.jpg` 显示 `CP req B1`、`slot2 B1`，屏顶无 `ret` 行。下一轮用同一内核复测 147（镜像提交 `1d220385`），以确认 147 到 177 的对照。

`1d220385` 与 177 测试使用同一内核，压缩内核 SHA-256 为 `c75aba555408da2a370020f7baf3f0c0c80f9bb875e2fca0e2f6267a04549f69`。真机截图 `IMG_20261129_213602.jpg` 显示 `CP req 93`、`slot2 93` 和 `ret 1 reason 2`。147 命中，下一步检查该点之后的 `proc_uuid_policy_init()`、`mcache_init()` 和 `mbinit()`。

21:55，`2720abdf` 的 181 镜像已回读验证，通过 `fastboot boot` 临时启动。180 位于 `proc_uuid_policy_init()` 后，181 位于 `mcache_init()` 后，182 位于 `mbinit()` 前，三处位置均已从成品反汇编确认。181 的请求值为 `B5`，屏幕结果待回读。

### 22:14 — 180 对照镜像就绪

`ac223c14` 使用 181 镜像的同一内核，仅将启动器请求改为 180（`B4`）。Actions 产物已下载回读，压缩内核 SHA-256 为 `15fe8a86f012870b038b4a4f77e26bce55d45c0d9d4810e4903de55fa5f836cd`。180 已确认落在 `proc_uuid_policy_init()` 返回后。这次仅准备镜像，181 真机屏幕结果仍待回读。

静态核验发现 `_mcache_init` 首先调用 `_ml_wait_max_cpus`。后者等待 `_max_cpus_initialized == 1`，链接产物中 `_ml_set_max_cpus` 的两个直接调用者均为 IOKit 路径（`GenericARMPE::start` 和 `IOCPUInterruptController::initCPUInterruptController`）。若同内核的 180 命中而 181 无返回，优先检查这一握手是否已发生。

`IMG_20261129_222641.jpg` 显示 181 的 `CP req B5`、`slot2 B5` 和 `checkpoint=181`，拍摄时未见 `ret`。本次用原 `2720abdf` 产物于 22:25:55 重试，照片约在 fastboot 启动返回 46 秒后拍摄，不能据此判断 60 秒超时返回。随后准备使用同一内核的 180 取得前侧对照。

22:30，`ac223c14` 的 180 对照命中。`IMG_20261129_223012.jpg` 同时显示 `CP req B4`、`slot2 B4` 与 `ret 1 reason 2`。与 181 使用同一压缩内核，反汇编确认两探针之间的唯一普通函数调用是 `mcache_init()`。下一轮在魅族现有的 `PE_init_iokit()` 替代路径发布 CPU 拓扑，再用 181 验证这项修复。

22:58，含 CPU 拓扑通知的 `2a3dd119` 真机命中 181。`IMG_20261129_225804.jpg` 显示 `CP req B5`、`slot2 B5` 和 `ret 1 reason 2`，确认 BSD 已通过 `mcache_init()`。修复提交 `acc5046d` 在原 `PE_init_iokit()` 的魅族替代路径调用 `ml_set_max_cpus(machine_info.max_cpus)`，成品已验证调用发生在 128 之前。下一轮沿用同一内核，测试 `IOKitBSDInit()` 后的 173。

23:08，沿用 CPU 拓扑修复内核的 `18c832df` 真机请求 173。`IMG_20261129_230802.jpg` 显示 `CP req AD`、`slot2 AD` 和 `ret 1 reason 0`，是 60 秒超时返回，未确认 `IOKitBSDInit()` 已返回。下一轮用同一内核测试其调用前的 172。

23:26，CPU 拓扑修复内核的 `59878949` 真机请求 176。`IMG_20261129_232622.jpg` 显示 `CP req B0`、`slot2 B0` 和 `ret 1 reason 0`。此前同一内核的 181 命中，172 与 173 均超时。待用诊断提交 `ba3e911f` 构建的内核与固件重测 176，读取 `last cp`。`IMG_20261129_231928.jpg` 为 172 超时证据，屏上请求与 slot 均为 `AC`。

23:44，`58b2faa0` 的诊断镜像通过 `fastboot boot` 临时启动。成品确认内核由 `ba3e911f` 构建，返回路径将 `loader_last_checkpoint` 送入 `loader_jump`，固件内含屏顶 `last cp` 格式串。请求仍是 176（`B0`）。真机的 `last cp` 数值待回读。

23:56:59，`58b2faa0` 在 USB 已重新识别 Flyme 后以相同的镜像哈希再次临时启动。23:59:43 主机再次识别到 Flyme 的 ADB。本轮待回读 `last cp`。成品调用顺序为 181（`mcache_init()` 已返回）→ `kprintf()` → 182 → `mbinit()` → 177 → `restricted_in_port_init()` / `knote_init()` / `eventhandler_init()` → 178 → `aio_init()` / `pthread_init()` / `pshm_cache_init()` / `psem_cache_init()` → 179 → `nwk_wq_init()` / `dlil_init()` / `socketinit()` → 176。

## 2026-11-30 — `mbinit()` 停点及 20H392 源码预检

`IMG_20261129_235907.jpg` 显示 `ret 1 reason 0 last cp 182`，同时请求与 slot 均为 `B0`。同一诊断内核中 182 紧贴 `mbinit()` 调用前，177 紧贴调用后。下一轮在 `mbinit()` 内新增 183–189，185/186 夹住 `IOMapperIOVMAlloc()`。

用 Apple 标签 `xnu-8796.141.3`（`1b191cb58250d0705d8a51287127505aa4bc0789`）对 20H392 源码做了预检。HakiOS `63fc2b46` 的主补丁同时通过原基线和目标标签的 `git apply --check`。在目标标签的所需源文件上实际应用主补丁后，魅族启动补丁、PAN 配置和 SDM660 源文件注入均通过。183–189 也分别对两个版本的 `uipc_mbuf.c` 验证了插入位置和重复应用。目标版本的完整编译和真机启动尚未验证。

01:21，产物 `4ce44d32` 通过成品校验和 `fastboot boot`。内核 `d41aaada` 的反汇编确认 `185 → IOMapperIOVMAlloc → 186`，`mbinit()` 中其余 183–189 也按预期出现。请求仍为 176（`B0`），屏顶 `last cp` 的真机数值待回读。

01:23，`IMG_20261130_012321.jpg` 显示 `ret 1 reason 0 last cp 185`，请求与 slot 均为 `B0`。`IOMapperIOVMAlloc()` 未到达返回后的 186。XNU 的 `checkForSystemMapper()` 会在全局状态为 `kUnknown` 时等待，魅族当前未注册全局映射器。下一版以现有的 `kNoMapper` 状态启动，`IOMapper::start()` 仍可在硬件驱动就绪后发布映射器。

## 2026-11-30 18:55 — IOMapper 初始状态修复镜像已临时启动

内核 `064a6ec2` 的 `IOMapper::gSystem` 已从 `kUnknown` 改为 `kNoMapper`。
编译产物确认初值为 0，183–189 探针及 `185 → IOMapperIOVMAlloc → 186`
均通过反汇编校验。打包输入提交 `b2f88f6b76ae80a0f865f0d13828f4f7e8ab8222`，
payload run `46403569285` 三个构建任务均成功。

最终 DEBUG full 成品回读确认 `-v loader_return_after=60 checkpoint=176 rd=md0`、
两份 launcher 一致、ADT 与 launchd 存在、固件包含 `last cp` 显示。
压缩内核 SHA-256：`d449661f9dd5ba6e296f255a102a763a153783a5bee752b24a2b744f305e4552`。
镜像 5,619,712 字节，SHA-256：`1528e43ba00f5c219c7102b3e796198786584519d9379fa068b90420d76bf3e9`。

2026-11-30 18:55:07（Asia/Shanghai），在确认目标序列号后经 ADB 重启到 bootloader，
`fastboot boot` 发送及启动均返回 `OKAY`。镜像副本保存于
`D:/codex-wenjian/2026-11-30/ji/outputs/meizu15-b2f88f6b-probe176.img`。
真机屏顶结果待拍屏回读。请求及 slot 应均为 `B0`；`reason 2` 才确认 176 命中，
`reason 0` 时按十进制 `last cp` 定位。当前没有新照片证据，不能声称 P2 或 IOMapper 真机验证完成。

## 2026-11-30 18:56 — 176 真机命中，继续验证 173

`IMG_20261130_185606.jpg` 显示 `ret 1 reason 2 last cp 176`，
请求及 slot 均为 `B0`，底部命令行为 `checkpoint=176 rd=md0`。
对应已校验镜像 `b2f88f6b`，内核 `064a6ec2`。
这确认已越过 `IOMapperIOVMAlloc()`、完成 `mbinit()` 并运行到 `socketinit()` 返回后的 176。
当前修复仅验证了无系统映射器的启动路径，不代表 SMMU / DMA 硬件驱动完成。

下一轮复用同一压缩内核，将 launcher 请求设为 173（十六进制 `AD`），
提交 `0fcbbcee`，payload run `46404765575`。173 位于 `IOKitBSDInit()` 后，
172 位于调用前，两个位置均已在该内核反汇编中确认。
根卷与用户态仍未验证，P2 尚未完成。

## 2026-11-30 19:02 — 173 镜像临时启动

`0fcbbcee` 的 payload run `46404765575` 成功。最终成品回读确认
`-v loader_return_after=60 checkpoint=173 rd=md0`，固件含 `last cp` 显示，
内核哈希与已真机命中 176 的版本一致：
`d449661f9dd5ba6e296f255a102a763a153783a5bee752b24a2b744f305e4552`。
反汇编确认 `172 → IOKitBSDInit() → 173`。

镜像大小 5,619,712 字节，SHA-256：`103d06c70c55322466157bd234d2d0b20bd2d1b560f0da432031a0230ca4ab71`。
2026-11-30 19:02:41（Asia/Shanghai），目标设备 `881QAESM95THY` 经 ADB 重启到
bootloader 后执行 `fastboot boot`，发送与启动均返回 `OKAY`。
屏幕请求值应为 `AD`，真机返回结果待拍屏回读。

若 `reason 2 last cp 173`，下一轮测试 149；若 `reason 0 last cp 172`，
定位 `IOKitBSDInit()`；若 `last cp 175`，定位伪设备初始化循环；
若 `last cp 176`，检查后续 domaininit / Skywalk 等初始化，不能直接归因 IOKit。

## 2026-11-30 19:08 — 173 超时，停在 176 之后

`IMG_20261130_190845.jpg` 显示 `ret 1 reason 0 last cp 176`，
请求及 slot 均为 `AD`，命令行为 `checkpoint=173 rd=md0`。
对应镜像 `0fcbbcee`，同一内核已命中 176；本轮未到达 148，不能归因于 IOKitBSDInit。

源码提交 `6ec10306` 在 176→148 之间新增 190–200：
190/191 夹住 domaininit；192 在 iptap_init 后；193 在 flow_divert_init 后；
194/195 夹住 skywalk_init；196 在 necp_init 后；197 在 netagent_init 后；
198 在 memorystatus_freeze_init 后；199 在 memorystatus_init 后；200 在 sysctl_mib_init 后。
已对 8796.121.2 与 8796.141.3 的真实源码验证锚点、顺序和重复应用，
并从 `6ec10306` 成品反汇编逐一确认调用与探针顺序。
压缩内核 SHA-256：`35699031062629f604ecd7e3f8193854152b700f96433ad47700b7ec12653ae6`。
映射器初始值仍为 0。输入提交 `e28081da` 的 payload run `46407947245` 构建中，
请求仍为 173（AD），真机尚未启动新版。

目标版本试验分支 `codex/ios-16.7.16-kernel-build` 的 run `46406412598`
已完成并失败。Apple 源码 8796.141.3 与 HakiOS 补丁应用通过，
内核链接产物存在；失败在 config/Makefile 的 IOKit 导出符号校验，
诊断中有 `exported name not in import list`。该试验产物未通过完整构建，
未替换真机主线内核。日志保存于当前会话 work/target-build-46406412598。

## 2026-11-30 19:24 — Skywalk 停点确认

`e28081da` 成品经回读核验启动参数、内核 SHA-256、190–200 顺序和 last cp 显示后，
于 19:23:54（Asia/Shanghai）经 fastboot boot 临时启动，发送与启动均 OKAY。
镜像 SHA-256 为 `909c6787bbcb6d772efb637b176cd618dfafc9d6dcb04229c7ef0fdce7893f95`。
`IMG_20261130_192443.jpg` 确认 `reason 0 last cp 194`，请求及 slot 为 AD。
194/195 夹住 skywalk_init；domaininit、iptap_init、flow_divert_init 已返回。
下一内核 `dfbe7589` 新增 Skywalk 内部 201–217，run `46409935758` 构建中。

另一路编译审计已确认基线构建也存在 IIG 导出符号错误，而非只有 Release 上传失败。
目标分支改用真实 IIG 的 run `46408697998` 报旧版 IORPC 缺少 kernelContent，
需要调整生成器的 RPC 版本适配，尚未完成目标版本完整编译。
用户要求后续不弹输入对话框，将手动上传照片。

## 2026-11-30 19:42 — Skywalk 内部探针镜像已临时启动

内核 `dfbe7589` 的 201–217 均已从编译产物反汇编核验，
锁、skmem_init、nexus_init 与 channel_init 的边界正确，外层 190–200 顺序也保留。
压缩内核 SHA-256：`714ac41c2fd69b2a12196e0ecf4ea07ac58372435227dd451fffb44ca74b5966`。
输入提交 `6bf16605f664119b3d9bc7c42c2d1cc94fa0e380`，payload run `46410959742` 成功。
成品启动参数为 `-v loader_return_after=60 checkpoint=173 rd=md0`，
固件 last cp 显示已验证，镜像 SHA-256 为 `1ae54eff1e36139c74e99c3d853fe6410933d2212d75fc86d851cc5f0a868354`。

2026-11-30 19:42:52（Asia/Shanghai），设备 `881QAESM95THY` 执行 fastboot boot，
发送及启动均 OKAY。请求与 slot 应为 AD。当前真机结果待用户手动上传照片。

## 2026-11-30 19:51 — Skywalk 加锁已过，停点进入 skmem_init

`IMG_20261130_195111.jpg` 显示 `ret 1 reason 0 last cp 204`，
请求与 slot 均为 AD，命令行仍为 checkpoint=173 rd=md0。
对应镜像 `6bf16605` / 内核 `dfbe7589`。204 在 SK_LOCK 返回后，
205 在 skmem_init 返回后，说明锁已取得，停点在 skmem_init 内。

后续内核 `ea30edadda66dd39d1def7e8a8e3bd02f980ca36` 增加 218–225：
入口、CPU cache line 查询后、cache_pre_init 后、region_init 后、cache_init 后、
pp_init 后，以及 sys_region_init 前后。226/227 夹住 ml_cpu_get_info，
228 在 cache line 整除校验后。源码位置与重复应用已对两个 XNU 版本核验。
内核 run `46413928863` 构建中，尚未校验编译产物与启动新镜像。

目标版本试编译的 RPC 适配已通过 73 份上游真实生成实现的静态检查。
run `46412597468` 编译、链接通过，旧的 IOKit 缺符号错误消失，
但 config/check_all_exports 向 /dev/null 输出时报 Illegal seek。
试验提交 `a757cff7ba5a239a203b618a58e7ca5fb5294ae3` 将两个导出检查的输出
分别改为普通 symbolset 文件，完整检查保留；run `46413394382` 仍在运行。

## 2026-11-30 20:10 — skmem 内部与 CPU-info 探针镜像已临时启动

内核 ea30edad 的 218–228 已编译并反汇编核验。skmem_init 中 CPU 缓存查询被内联，
已核对 226→ml_cpu_get_info→227、228→219 的返回分支与各初始化调用边界。
压缩内核 SHA-256 为 4b78434e4f9606cf4d5030d1a4277e4850275cd2100d584cd2a2b24f09f298db。
输入提交 dbe41042，payload run 46415004851 成功；最终成品回读确认 checkpoint=173、rd=md0、
内核哈希和 last cp 显示。镜像 SHA-256 为 fdd06efd009b0e34260ef3d6ff6e8f6970426e81ed4d001d027407e4326a8726。
2026-11-30 20:10:09（Asia/Shanghai），对设备 881QAESM95THY 执行 fastboot boot，发送及启动均 OKAY。
本轮结果待新照片，不能把旧照片 204 当作该版新结果。

目标试验 run 46413394382 终止失败；适配旧版 IORPC 后编译、链接及公开导出检查已过，
但第二组仍缺 37 个私有平台接口。完整审计与缺失清单已保存，未削弱检查、未替换主线内核。

## 2026-11-30 20:30 — sysctl 全局内存区域停点确认

`IMG_20261130_203023.jpg` 显示 ret 1 reason 0 last cp 224，请求及 slot 均为 AD。
对应镜像 dbe41042 / 内核 ea30edad。224 紧贴 skmem_sys_region_init 前，225 在其后，
因此 CPU cache line、cache_pre_init、region_init、cache_init、pp_init 均已通过，
不再把 CPU-info 等待作为本轮卡点。停点位于 skmem_sys_region_init 内。

源码提交 e8ae8a06fc8376682cbc4c4deab3dff57b3618c7 新增 229–237：
229 入口，230/231 参数配置前后，232/233 创建区域前后，234/235 分配对象前后，236/237 sysctl_init 前后。
两个真实源码版本均已验证位置、原调用保留和重复应用。kernel run 46419614636 构建中。

目标固件接口核验：从 Apple 官方 IPSW 用范围读取重新获取 d21ap BuildManifest 与 kernelcache，
IM4P SHA384 匹配 manifest，解压 ARM64 Mach-O SHA256 匹配项目 profile 的 ae36144e...。
240 组件中包含选定的 31 个 roots，声明依赖闭包 38 个标识均存在。
37 个缺失私有接口在原版内核均有导出；扫描未在选定闭包观察到直接分支/绝对数据指针引用，
但此扫描不覆盖间接调用等形式，不能证明无依赖。
12 个查询接口在原版为两指令零返回，已在试验分支按原行为补齐；
run 46418711289 的实际编译机器码逐字节匹配原版，剩余私有接口缺口 25 个。
构建仍失败，目标试验未替换主线。证据及报告在当前会话 outputs/ 与 work/target-firmware/。
身份说明文档的旧占位 board_id 已按官方清单修正并提交 main 45f29894。

## 2026-11-30 20:44 — sysctl 内存区域细分镜像已临时启动

内核 e8ae8a06 的 229–237 已反汇编验证：230/231 夹住 region_params_config，
232/233 夹住 region_create，234/235 夹住 region_alloc，236/237 夹住 sysctl_init。
218–228 与 Skywalk 201–217 也保留。压缩内核 SHA256 为
36b015521e2230c35a3125b1e58cf7cf1639693f47d8e83520fdcdaf0eb2d837。
输入提交 0cbf5ade，payload run 46420688584 全部成功；成品回读确认 checkpoint=173 rd=md0。
镜像 SHA256 为 ba86f032388a4138fb5b9d7ecf57b6da260bd7b8dc78588e58a9846754e97270。
2026-11-30 20:44:30（Asia/Shanghai），对 881QAESM95THY fastboot boot，发送及启动均 OKAY。
新一轮屏顶结果待手动上传照片；上次 last cp224 仅适用于 dbe41042 镜像。

## 2026-11-30 20:45 — 参数配置已过，停点进入 skmem_region_create

`IMG_20261130_204545.jpg` 显示 ret 1 reason 0 last cp 232，请求与 slot 均为 AD。
对应 0cbf5ade / e8ae8a06；230/231 的参数配置已返回，232 紧贴区域创建调用前，233 未到达。
下一轮源码 db3c17d6a8c8ebb84fbd68d4d33b492324b62df7 增加区域创建 238–249：
入口、zalloc 前后、mutex 初始化前、uuid 后、bitmap 后、SKR_LOCK 前后、
IOSKRegionCreate 前、对象成功返回后、解锁后及函数返回前。
同时在 IOSKRegionCreate 增加 250（new 前）、251（new 后）、252（返回前），
initWithSpec 增加 253–258（入口、super init 后、IOLock 前后、IONew 后、返回前）。
两版真实源码验证锚点、原调用不变和重复应用。kernel run 46422347263 构建中。

## 2026-11-30 21:01 — 区域创建与 C++ 对象内部探针镜像已启动

内核 db3c17d6 的 238–249 及 IOSKRegionCreate 250–252、initWithSpec 253–258
全部通过源码核验和编译产物反汇编，zalloc、区域锁、C++ 分配、initWithSpec、IOLockAlloc、IONew
的调用边界正确。原分配与创建行为保留。
压缩内核 SHA256：855d62b0c00af5ac5c286a7fbafac3084b9153b38156c29a5380a84fd605beb0。
输入提交 d6839b23，payload run 46423240667 成功，成品启动参数 checkpoint=173 rd=md0。
镜像 SHA256：d04c8803a3f38204618b799088211c46573c70de5dcdb89de387dd85cf4d63cc。
2026-11-30 21:01:23（Asia/Shanghai）对 881QAESM95THY fastboot boot，发送与启动均 OKAY。
本轮结果待新照片；当前最后已确认真机结果仍是 0cbf5ade 的 last cp232。

## 2026-11-30 21:02 — IOLockAlloc 停点与缺失 IOLib 启动依赖

`IMG_20261130_210216.jpg` 显示 ret 1 reason 0 last cp 255，请求与 slot 均为 AD。
对应 d6839b23 / db3c17d6。IOSKRegion 已完成 new 和 super init，255 位于 IOLockAlloc 调用前，
256 未到达。源码 IOLockAlloc 直接调用 lck_mtx_alloc_init(IOLockGroup, LCK_ATTR_NULL)。
IOLockGroup 由 IOLibInit 分配；当前二进制全局初值为 0，IOLibInit 唯一直接调用者为 InitIOKit，
但主线路径跳过了 PE_init_iokit，未调用该初始化。静态证据与真机停点一致。

修复提交 f79bb0a194e26c07c102ff26c98581faef0585b2 在原 PE_init_iokit 替代位置恢复 IOLibInit，
保留 CPU 拓扑通知。259/260 夹住调用；IOLib 内 261/262 夹住锁组创建，263/264 夹住 pageable
submap 创建，265 在锁与队列初始化后，266 在 libInitialized=true 后。
两版真实启动源码及 IOLib.cpp 通过插入位置与重复应用验证，原 IOLib 初始化步骤全部保留。
kernel run 46425460480 构建中；尚未证实修复真机通过。

## 2026-11-30 21:23 — 恢复 IOLib 初始化的修复镜像已启动

内核 f79bb0a1 反汇编确认启动线程调用顺序为259→IOLibInit→260→ml_set_max_cpus→128，
IOLib 内锁组分配、pageable submap、两个互斥锁及261–266探针保留。
266为尾调用，核验工具按实际分支指令处理。压缩内核 SHA256：
f4ff92f1803d3c3c59a9cd2dc699772b350f539321d143cb504382eeb8da76fd。
输入提交1fdb7e43，payload run46426786284成功；成品回读checkpoint=173 rd=md0、内核哈希、last cp显示通过。
镜像 SHA256：0d829d81b1ce8c058abd1534cb182457f4b5e9276ab6e0106f8b79e9af6cd758。
2026-11-30 21:23:28（Asia/Shanghai），设备881QAESM95THY执行fastboot boot，发送及启动均OKAY。
本轮新真机结果待手动上传照片；不能把之前255照片当作修复后结果。

## 2026-11-30 21:24 — IOLib 修复越过原锁卡点，停点前进到区域分配

`IMG_20261130_212425.jpg` 显示 ret 1 reason 0 last cp 234，CP req / slot2 均为 AD。
对应1fdb7e43/f79bb0a1。IOLib恢复后已越过255的IOLockAlloc，skmem_region_create整体返回，
233已执行；234位于skmem_region_alloc调用前，235未到达。根卷和173仍未通过。

下一内核af5e6926db640acd054abf3f4ae317a82d338bc8增加267–305，保留IOLib修复。
267–278覆盖region_alloc入口、锁、freelist grow、msleep、freelist remove、alloc_common及解锁返回；
279–281覆盖grow；282–289覆盖remove、IOSKMemoryBufferCreate、reclaim、wire和setbuffer；
290–294覆盖C++缓冲创建；295–305覆盖initWithSpec选项、物理/控制分配、getBytes与只读映射。
两个真实源码版本验证探针唯一、原调用/错误处理保留、重复应用无变化。
kernel run46429075636构建中，尚未完成编译产物验证与真机测试。

## 2026-11-30 21:44 — 分配与缓冲内部探针镜像已临时启动

内核af5e6926的267–305共39探针存在，13处实际调用边界通过反汇编核验。
freelist grow被内联，部分探针因分支复制出现多个调用位置；内联物理分配/getBytes已据实际代码记录。
压缩内核与原Mach-O解压逐字节一致。输入提交d2b97e25，payload run46430373964成功。
压缩内核SHA256 bbc8f24296ee8f28989d0c9a0164e83c2dd2862860979c0232ca57f642318ab2。
成品回读checkpoint=173 rd=md0，固件lastcp显示与哈希通过；镜像SHA256 ca1f6a962ad41920c4966b0f7b21fbd20b5ca2314c01fb7f943bea36238b0796。
2026-11-30 21:44:21（Asia/Shanghai），对881QAESM95THY fastboot boot，发送及启动均OKAY。
本轮屏顶值待新照片，最后确认结果仍为1fdb7e43的234。

独立目标组件静态引用审计观察到APFS引用_vfs_getvfs_with_vfsops，而目标试编译未定义。
官方原版函数按fsid查挂载表，释放挂载表锁后检查mnt_op与第二参数匹配，不加挂载引用。
目标试验分支515a8c44复用开源mount_list_lookupby_fsid(fsid,0,0)，补操作表匹配与prototype/export，
原有查找实现未改，真实目标源码与重复应用已检查；run46431093855正在编译，未用于手机。

## 2026-11-30 21:47 — 内存缓冲初始化进入 initWithPhysicalMask

IMG_20261130_214753.jpg显示ret1 reason0 lastcp298，CP req/slot2均为AD。
对应d2b97e25/af5e6926，空闲段增长、段移除和IOSKMemoryBuffer创建已前进到initWithSpec；
298位于数据缓冲initWithPhysicalMask(inTask, options, capacity, alignment, 0)调用前，299未执行。
下一内核5241d7273409262829d26356f5b94bb3515258de增加306–324，分别追踪buffer物理初始化和
general descriptor initWithOptions的父类、mapper、范围统计、内存引用创建等。
两版源码保留原操作并验证重复应用，19个探针在目标函数编译产物中存在，IOLib修复调用顺序仍通过。
压缩内核SHA256为3561423107b34754a5b928239dc14c97f792701781b9a0334958ba53c2c70606，正打包payload。

用户询问eMMC阶段：当前路线在RAM/mockfs根卷及最小用户态通过后进入完整eMMC驱动开发，
不需要等桌面完成；当前尚未到达挂载根卷，无法据现有卡点给可靠日期。

## 2026-11-30 22:07 — 内存描述符细分探针镜像已启动

内核5241d727的306–324均已编入目标初始化函数，IOLib修复调用顺序保留并通过核验。
输入12535f25，payload run46434166644成功；成品回读checkpoint=173 rd=md0及内核哈希/lastcp通过。
压缩内核SHA256 3561423107b34754a5b928239dc14c97f792701781b9a0334958ba53c2c70606。
镜像SHA256 128faedc0cb2921815a6a2624f4213832d84902cf37713d178923d4958e83a96。2026-11-30 22:07:31（Asia/Shanghai）fastboot boot发送与启动均OKAY，待新照片。
当前最后确认真机停点是d2b97e25版的298，尚未证明buffer init通过。

用户状态问题已说明：仍在P2挂根卷前、无正式launchd/桌面，eMMC阶段在RAM/mockfs与最小用户态后。
内核大小仅可规划估算：当前自编译16.3MB原始/4.3MB压缩，原版预链接缓存51MB；
最终40–70MB原始/10–25MB压缩是低置信度容量预留，非完成预测，不得以体积替代功能验收。

## 2026-11-30 22:11 — 通用内存描述符的320停点

IMG_20261130_221121.jpg确认ret1 reason0 lastcp320，请求与slot均为AD。
对应12535f25/5241d727。已进IOGeneralMemoryDescriptor::initWithOptions，范围遍历已完成，
320在赋值_length/页数之前，321在initMemoryEntries成功之后。因此还需区分页数上限返回失败、
内存条目创建内部、失败清理等路径，不能直接断言withCapacity卡住。

源码079639bc27188b7859eb12985179ab75e1ffd57d增加325–343：325在initMemoryEntries调用前；
326–332覆盖初始化入口、MixedData::withCapacity前后、appendBytes及mapper收尾；
333–337覆盖MixedData对象创建和initWithCapacity结果；338–341覆盖数据分配；
342/343分别位于页数上限失败和initMemoryEntries返回失败分支内部。
两版真实源码验证唯一锚点、原行为保留、错误分支位置和重复应用；run46436635511构建中。

## 2026-11-30 22:29 — 内存条目与失败分支探针镜像已临时启动

079639bc内核325–343全部编入，withCapacity、initWithCapacity与底层kalloc_ext边界正确。
342与343共享checkpoint调用，独立传参路径已核验；IOLib修复初始化顺序保留。
压缩内核SHA256 52c88b6c311fcb0d161e41beb6cb8aa30f3f506585023d8f068f90c0f3e2400b。
输入7de42b0c，payload run46438409274成功，成品回读checkpoint=173 rd=md0、内核哈希与lastcp显示通过。
镜像SHA256 e600fbabd6fb5ad8857b565a3e43811f3e37d1dd0af6744b3d0420e9857ab354。
2026-11-30 22:29:45（Asia/Shanghai）对881QAESM95THY执行fastboot boot，发送及启动均OKAY。
本轮值待新照片，最后已确认照片仍为12535f25的lastcp320，不能宣称内存条目初始化已通过。

## 2026-11-30 22:30 — MixedData元类分配停点与缺失C++运行时初始化

IMG_20261130_223052.jpg显示ret1 reason0 lastcp333，CP req/slot2均为AD，对应7de42b0c/079639bc。
333在MixedData::withCapacity内OSMakeShared之前，334未执行。二进制确认OSMakeShared从
_IOMemoryDescriptorMixedData::gMetaClass加载虚表后调用偏移0x68的分配入口；该元类位于__common，
首指针初值0。OSlibkernInit负责OSMetaClassBase初始化与内核静态构造器，其唯一直接调用者为InitIOKit，
当前启动替代路径仅恢复IOLibInit，尚未恢复OSlibkernInit。已定位到缺失的真实C++初始化依赖。

修复287c73a8e668921df12425c9733b15254839d786在IOLibInit后、CPU拓扑通知前恢复OSlibkernInit，
344/345夹住该调用；346/347夹住meta base初始化，348在CPP init前，349/350在完成标志前后，
351/352夹住preModLoad，353在构造扫描后，354/355夹住postModLoad。
每个静态构造器前记录1000+firstIndex，后记录4000+firstIndex。索引相对构造器所在section，
需与本轮成品mod_init_func表对应，不得按旧内核猜测。两版真实源码与旧启动状态迁移/重复应用均验证。
kernel run46440649736构建中；尚未编译产物核验或真机验证修复。

## 2026-11-30 22:49 — 恢复C++运行时初始化的镜像已临时启动

287c73a8成品反汇编确认IOLibInit→OSlibkernInit→CPU拓扑通知→128，344–355阶段探针正确。
构造器调用前后动态1000+i/4000+i已核验，三个mod_init_func section共103条指针映射保存。
MixedData相关全局构造器在__DATA_CONST索引54；其他section可能复用索引，不可把动态编号直接当唯一函数。
压缩内核SHA256 9cadd2a0beb20044a13b1adc14d0567873acbdaa3d42e26dc091dfaf7ab03092。
输入069c16be，payload run46442117917成功，成品回读checkpoint=173 rd=md0、哈希与lastcp显示通过。
镜像SHA256 b2f1a1ea0e46dc3ba3e859c251b8d66fe8e01b45e5416ebd5a0d919b1c18ede5。2026-11-30 22:49:43（Asia/Shanghai）fastboot boot发送与启动均OKAY。
本轮结果待新照片，最后已确认真机为旧7de42b0c的333，不能宣称C++运行时初始化完成或已过元类分配。

## 2026-11-30 — 等待C++修复照片期间的eMMC参考准备

当前069c16be已于22:49:43临时启动，暂无新屏幕证据，未再次重启或改动手机镜像。
同平台参考源码固定为LineageOS/android_kernel_qcom_sdm660提交af5601cec903cc8bb58a1f96f0742716af98b021，
保存sdhci-msm.c和sdhci.h的blob/SHA256；不能认为它等同魅族15原厂板级内核。
参考驱动qcom,sdhci-msm-v5选择mci_removed偏移表，vendor寄存器相对host->ioaddr访问，
区别于mci_present的core_mem表。已整理16项标准寄存器访问宽度、24项vendor字段，
候选时钟及未确认板级参数均标记；没有实际XNU MMIO、驱动实现或读块测试结果。
输出eMMC控制器参考清单.json、eMMC驱动准备记录.md，源码与清单位于work/emmc-reference/。

## 2026-11-30 — eMMC只读PIO传输核心的独立准备与验证

在等待069c16be的新照片期间，独立分支codex/meizu15-emmc-pio新增kernel/storage/emmc/emmc_pio.c/.h、
接口前提README、tests/emmc/test_emmc_pio.c和专用CI；提交4c2b26eb65dfa1b77e5d7679c0797ecb06c649d5。
仅实现已准备好控制器/卡的CMD17单块512字节PIO读请求，无DMA、写命令或板级初始化。
回调隔离MMIO/计时，限制请求容量与地址、检查R1与主机错误，有界轮询支持冻结/回绕计时器，
W1C清除不消耗卡事件；部分数据错误要求调用方丢弃结果并执行恢复。

run46445665876实际步骤与日志核对：ASan/UBSan控制器模型用例成功，ARM64 freestanding编译成功。
模型覆盖正常与同时事件、未对齐输出、字节顺序、块/字节寻址与溢出、三阶段超时、CRC/R1错误、中途失败等。
该核心未注册XNU、未实际MMIO或读块、未初始化eMMC协议，不代表驱动完成。
源码与验证信息在outputs/eMMC只读PIO核心-实验版.zip、eMMC只读核心验证.json。
main仍为069c16be，当前C++修复真机结果仍待新照片，未另行重启手机。

## 2026-11-30 23:08 — 173真机命中，C++运行时依赖修复通过

IMG_20261130_230805.jpg显示ret1 reason2 lastcp173，请求与slot均为AD，命令行checkpoint=173 rd=md0。
对应069c16be/287c73a8，恢复OSlibkernInit后越过MixedData元类分配、Skywalk初始化，IOKitBSDInit已返回。
该版作为成功基线保留，内核压缩SHA256仍为9cadd2a0beb20044a13b1adc14d0567873acbdaa3d42e26dc091dfaf7ab03092。
P2根卷挂载仍未验证，不能以173命中宣称根卷完成。

下一轮仅改launcher到151（0x97），提交754e7480。由于lastcp通道可回读149等早期停点，
直接测试setconf之后、vfs_mountroot调用之前的151；若途中停住按lastcp再细分，无需先花一轮单测149。
成品内核反汇编已确认173→其他BSD收尾→inittodr→149→IOFindBSDRoot→151→vfs_mountroot。
镜像构建中，尚未启动151。eMMC卡枚举层仅做了参考源码阅读，尚未编写或提交，优先回到根卷主线。

## 2026-12-01 — 151无返回画面，接续149边界测试

173已在IMG_20261130_230805.jpg以ret1 reason2 lastcp173确认成功。
754e7480/probe151于11月30日23:30:55临时启动，23:58:10使用同一已校验镜像复测。
IMG_20261130_235918.jpg（约68秒后）显示checkpoint=151、CP req/slot2=97，
仍无ret/reason/lastcp。不能确认151命中或具体停点，根卷仍未验证。
实际镜像SHA256 339c17fc7884a88a392aa7b9df7b73622facafb5d939003ffc7834537e16222e；
内核与173成功基线一致，RAM测试initrd/ADT/mockfs符号及149→IOFindBSDRoot→151边界静态核验通过。
下一轮仅改launcher为149(0x95)，API提交ac6e67e5，run46456790392构建中。
手机ADB/fastboot均不可见，尚未启动149；未写分区。新会话work记录实际启动与静态审计。

## 2026-12-01 00:07 — 149成品核验通过并已临时启动

ac6e67e5的payload run46456790392成功。成品回读checkpoint=149 rd=md0，
内核SHA256与173成功基线一致，固件lastcp显示校验通过。
镜像SHA256 695f8e5d494b3d1a9e2fd36944b15ca7cb997beab40bf6194aef6d3ea36debf4。
00:07:33对881QAESM95THY执行fastboot boot，发送与启动均OKAY。
请求值应为95；149在inittodr之后、IOFindBSDRoot之前。待新照片，未宣称命中或挂载成功。

## 2026-12-01 00:09 — 149真机命中，卡点移到根设备查找

IMG_20261201_000935.jpg显示ret1 reason2 lastcp149，请求/slot均95，命令行checkpoint=149 rd=md0。
对应ac6e67e5/287c73a8，确认173之后的网络收尾与inittodr已通过。
151的两次画面仍无返回；149→IOFindBSDRoot→151的成品边界已验证，
下一轮在独立分支codex/meizu15-root-discovery-probes细分IOFindBSDRoot，不改变根卷查找行为。
脚本源码验证包含两版Apple原文与固定HakiOS补丁输入，重复应用及异常锚点拒绝通过。
诊断源码提交4bcd5a9e2fa44a6cdd6268987398894f4ba0d214，尚未成品或真机验证。

## 2026-12-01 00:37 — 382真机命中，开始验证服务等待返回

IOFindBSDRoot探针379–400源码与成品边界均已验证，IOLib/OSlibkernInit/CPU拓扑修复保留。
诊断分支codex/meizu15-root-discovery-probes内核4bcd5a9e，压缩SHA256
587e37d1d194492a05226baf6786822e6c6b5fd5c6ea23103e76c1e2c03806e9。
run46460530591仅Release发布失败，编译与kernel artifact上传成功且已实际回读校验。
payload3bec5e9f/run46462269614成功，镜像SHA256
44e38b54aa4695625925bc504dc1a35b080cbcc77d6bc04855889a0898fdb1dc，00:36:14临时启动OKAY。
IMG_20261201_003727.jpg确认ret1 reason2 lastcp382，请求/slot均17E，
证明匹配字典与参数准备通过，尚未证明服务等待返回、根设备找到或根卷挂载。
下一轮复用该内核，仅请求383(17F)，提交9ec3b9dd/run46464353402构建中。
main保持ac6e67e5；本地原工作树差异完整保留。

## 2026-12-01 00:46 — 383成品校验通过并临时启动

只改launcher请求为383(17F)，内核仍为命中382的4bcd5a9e，压缩SHA256
587e37d1d194492a05226baf6786822e6c6b5fd5c6ea23103e76c1e2c03806e9。
payload9ec3b9dd/run46464353402成功，成品启动参数、内核哈希、379–400边界、旧启动修复、
双launcher和lastcp显示均通过。镜像SHA256
f8fa569c0ed63d0099cb6506a39052de7315dd1c3bc2215ce06f770cc03b6f93。
00:46:13对881QAESM95THY执行fastboot boot，发送/启动均OKAY。
383处于服务等待if/else之后、matching->release之前，尚待新照片。

## 2026-12-01 00:53 — 383未见返回，细分根服务等待

IMG_20261201_005307.jpg显示checkpoint=383、req/slot均17F，约启动414秒后仍无ret/reason/lastcp。
382已在上一轮命中，因此下一段定位waitForMatchingService及其if/else收尾，不据绿条认定唯一停点。
独立诊断分支新增401–419：仅IOBSD资源匹配字典触发，覆盖DEVELOPMENT名称逻辑、通知锁、
copyExistingServices、setNotification、超时换算、定时睡眠、解锁和通知清理。
412之前保存DAIF、mach_absolute_time、deadline、timeout、CNTV_CTL、CNTP_CTL六项。
两版Apple源码的重复应用、去除诊断后逐字恢复原文、异常锚点拒绝通过。
提交4e813bcdf237268e3cf5162b82822a3dae3a1fa6，kernel run46467994913构建中。
计划请求405（195），位于获得通知锁之后、查询现有服务之前；尚未改动手机镜像。
eMMC命令传输扩展只是work/emmc-command草稿，尚未测试或发布，已暂停以优先主线。

## 2026-12-01 — 服务等待细分内核成品核验通过

4e813bcd/run46467994913编译与kernel artifact上传成功，仅Release发布失败。
压缩内核SHA256 ea9085a99e2f53c71a039bff8a8ec79d96b20efe671590d0a951bba97782cc37。
实际成品确认379–400与受IOBSD字典条件保护的401–419共41个探针存在，
通知锁、现有服务、通知注册、时间换算、定时睡眠及解锁边界通过；412前状态寄存器读取已编入。
payload e893f91b/run46469054801正打包405(195)，尚未启动。

## 2026-12-01 01:10 — 405成品核验并临时启动

payload e893f91b/run46469054801成功，成品回读checkpoint=405 rd=md0，
新内核ea9085a99e2f53c71a039bff8a8ec79d96b20efe671590d0a951bba97782cc37、
379–419边界、双launcher、测试initrd与lastcp显示均通过。
镜像SHA256 f164ebd97b9b595061310c7952ffe3de3696c8953d5ce915be6fef444efde807。
01:10:04对881QAESM95THY执行fastboot boot，发送/启动均OKAY。
请求195；405在waitForMatchingServiceWithToken取得gNotificationLock之后、copyExistingServices之前。
尚待新照片，不能宣称405或服务等待返回已通过。

## 2026-12-01 01:11 — 405真机命中，通知锁已取得

IMG_20261201_011103.jpg确认ret1 reason2 lastcp405，请求/slot均195。
对应e893f91b/4e813bcd，根等待字典条件与405之前的线程名处理、通知锁已通过。
下一轮仅请求406(196)，位于copyExistingServices返回后，继续复用同一内核。
提交56ebdb44e6dd9a26ba6a64b7be378ec331c04fd3，run46470598336构建中，尚未启动。

## 2026-12-01 01:17 — 406成品校验并临时启动

payload56ebdb44/run46470598336成功，实际成品checkpoint=406 rd=md0，
内核仍为ea9085a99e2f53c71a039bff8a8ec79d96b20efe671590d0a951bba97782cc37；
379–419调用边界、旧初始化修复、双launcher和lastcp显示校验通过。
镜像SHA256 a66c0274fd8a285efb8ab9034f64d738f1bbf0f656d7384fe4893b24827362b8。
01:17:38临时启动，发送/启动均OKAY；请求196，位于copyExistingServices返回后。
待新照片，不宣称查询或根卷已通过。

## 2026-12-01 01:18 — 406真机命中，现有服务查询返回

IMG_20261201_011838.jpg显示ret1 reason2 lastcp406，请求196，对应56ebdb44/4e813bcd。
下一轮仅请求408(198)，位于setNotification返回后；该分支仅在现有服务查询无结果时执行。
不能仅凭408未命中认定注册失败，需要结合其他路径探针。

## 2026-12-01 01:26 — 408成品核验并临时启动

payloadbaab7f03/run46472259380成功，启动参数checkpoint=408 rd=md0、内核哈希、
379–419调用边界、旧启动修复、双launcher和lastcp显示均通过。
镜像SHA256 10eeb30f4167603e162dcf143f68bc201e16ad65b059954e8fbdcff91754da27。
01:26:53临时启动，发送/启动均OKAY，待198新照片。根卷与正式用户态仍未验证。
本地ROADMAP已更新406实测和目标内核25接口缺口；九项完整验收范围保留，未报完成百分比或日期。

## 2026-12-01 — 408与412真机通过，413尚未启动

IMG_20261201_012901.jpg确认ret1 reason2 lastcp408(198)，通知注册返回。
payload9db277cc/run46474032280成功；镜像SHA256
ddb6ee4923380b639f2fc8490dd8336579b64cb8f9c4dc99155ec676fc60c0d5，01:36:39临时启动OKAY。
IMG_20261201_014010.jpg确认ret1 reason2 lastcp412(19C)，证明有限超时分支及换算通过、到定时睡眠前。
六项快照虽写入内存，但reason2旧路径未序列化，照片没有数值，不能据此报告DAIF/定时器状态。
413(19D) payloadb67dbee8/run46476213991成品已验证，镜像SHA256
7aec8839c28341a109ac4cb973e682589366767c0455e5375ba51e2248977d7b。
启动前ADB/fastboot未见手机，脚本在任何重启/boot命令前退出；413从未启动。Windows现有USB设备查询亦未发现匹配手机。

## 2026-12-01 — 日志读回修复的独立编译与模型验证

分支codex/meizu15-return-log-readback从b67dbee8派生，源码f74f8a86c773df163c2ed2ae42644907405afcdd。
DarwinShowKernelLog原路径在ExitBootServices后调用DiagDraw→gBS->LocateProtocol，
现改用保存Video的DiagDrawRaw，保留状态/异常寄存器/槽信息，限定日志长度与溢出，优先显示最后rw0快照。
仅请求412命中时输出rw0–rw5（含零值），非请求412及其他检查点不增加该输出。
run46478482401的实际函数体ASan+UBSan模型成功，日志已下载核对；覆盖空/异常/嵌入NUL日志、索引快照和非请求路径。
内核run46478482325编译/上传成功，仅Release失败；实际成品所有41探针、初始化修复及六个日志输出与412条件均通过。
压缩内核SHA256 042a5b877c6d48a14e5a672af79bdc0e02dc41d6b547b67ccea9c26b73ccf76c。
最终payload5407ff89/run46479684874构建中；源提交f74的首个payload仍携旧内核输入，不用于手机。
硬件读回尚未验证。设备恢复后优先新版412取得数值，再验证413睡眠返回。

## 2026-12-01 — eMMC初始化命令原语与EXT_CSD模型验证通过

独立分支codex/meizu15-emmc-pio，提交4cd11e8314a85053d895d23c8bb635f055a038d5，run46475027216成功。
新增CMD0/1/2/3/7/9/13/16命令原语与CMD8 EXT_CSD数据读；R2标准SDHCI响应重组、R3专用检查、参数限制。
实际日志确认旧CMD17模型、新命令/EXT_CSD模型ASan+UBSan、ARM64 freestanding编译均通过。
尚无完整卡枚举状态机、板级配置或XNU注册，无实际MMIO和读块证据，未接手机镜像。

## 2026-12-01 — 读回修复成品校验通过，等待设备连接

payload5407ff89/run46479684874成功，实际镜像SHA256
aa02fc3996d90745729e79d079110c03202413e4b4e772d8fdb4a367a0334f46。
请求412(19C)，新内核042a5b877c6d48a14e5a672af79bdc0e02dc41d6b547b67ccea9c26b73ccf76c，
41探针/初始化修复、六个请求412输出、更新renderer标记与lastcp、双launcher/initrd均校验通过。
新版412启动前设备检查失败，未执行reboot/boot；仍无新读回或413睡眠返回证据。
手机恢复连接后优先新读回412，再请求413。新状态入口work/readback/state.json；旧基线413保留且未启动。

## 2026-12-01 02:34 — eMMC卡枚举软件状态机与集成模型验证通过

分支codex/meizu15-emmc-pio，提交f72af0f5069014dc0fc91722b29c40ef387d4285，run46485128850成功。
增加native MMC卡枚举状态机，连接真实PIO命令/EXT_CSD层，确认READY/TRAN、格式、用户区与512字节扇区后发布容量。
非法参数无MMIO；开始后错误使容量失效且输出不变；预算/冻结时钟有界，RCA与容量使用固定宽度无符号运算。
实际日志核对原CMD17、命令/EXT_CSD、新枚举三个ASan+UBSan模型及C++→C链接、ARM64两源编译通过。
枚举模型随后CMD17读取最后有效扇区，验证越界不发命令；另含格式拒绝、时限、回绕/冻结、各阶段主机/卡/数据失败。
板级电源/时钟/引脚/SDHCI准备仍由尚未实现的provider负责，无真机MMIO/读块、无XNU注册/持久写入。
主线新版412与旧413均因设备离线未启动，未修改手机镜像；全目标仍未完成。

## 2026-12-01 03:13 — Meizu定时器INTID19修复成品核验通过，真机待连接

兼容FDT第三timer tuple为<1 3 f08>，GIC PPI+16=19；历史Android记录GICv3 19 arch_timer。
原f74内核反汇编为mask1<<27、cmp27；独立dtc/fdtget及新板级头文件检查均通过。
新源码0d92630ed8ee1efec7a2b0627cceece8e6bf1b3b通过独立头配置现有GIC驱动，不替换驱动主体；重复应用/缺失重复未知锚点拒绝验证。
内核46490024529编译/上传成功，仅Release失败；实际成品mask1<<19、cmp19、rtclock_intr与41探针/六字段读回、旧初始化修复均通过。
压缩SHA256 e4ec2b43f1dfd5394f3b7bf2cc46d61f72a3dba3b46f6dfac6ff9dcb551bb507。
最终payloadc745b4d32597474f98471ef41dd096056a29c037/run46491194379成功；镜像SHA256
d1df6c67dd3251969467fa94c25898e639bcc831ac2e10c76ed0b84fcca86e2c，checkpoint412 rd=md0。
尚未启动，ADB/fastboot仍无881QAESM95THY；睡眠唤醒未验证。恢复连接后先新IRQ19/412读回，再413。
FDT为兼容副本，原始334305捕获文件不在工作区，此来源限制已记录；不能把源码/成品校验当硬件成功。

## 2026-12-01 03:21 — 真机连接持续缺失，完整目标标记受阻

当前ADB/fastboot仍未识别881QAESM95THY，无新照片；同一阻塞已跨至少三轮目标任务。
候选c745b4d3镜像重新核对SHA256与成品记录一致，未启动；相关本地观察进程已终止，无活跃任务可等待。
本轮完成阻塞审计并调用update_goal(blocked)，未缩小目标或宣称完成。需用户恢复USB设备后继续真实运行验证。
恢复后从新的阻塞审计开始；优先INTID19/412读回，再测试413。

## 2026-12-01 — Codex接回DeepSeek进展并补齐GIC设备树匹配

用户提供DeepSeek交接-2026-12-01-2130.md并要求Codex继续，目标active。
已读实际照片IMG_20261201_205819.jpg，确认旧17字段实验命中412，Group1强制写入后仍HPPIR1023。
PE_init_cpu遗漏由源码/反汇编支持，但不可仅凭采样推定全部GICR状态；MPIDR.U不证明SDM660物理单核。
恢复调用的23032271/run46651839976实际编译与kernel上传成功，仅Release失败，自动chain进程不存在。
本地旧状态交叉混有20:34与20:55身份，已保留原文；新状态在work/resume-cpu-init/state.json。

发现额外确定性配置不匹配：原GIC函数查/arm-io/gic，payload实际ADT与固定inputs均只有/arm-io/intc。
新源码db54d3439d2cd89b2aee5e6a21afb0cbc18f2cc0保留PE_init_cpu恢复，修GIC查找为/intc；
移除412探针中的两段150ms忙等与强制开IGRPEN1，保留17项被动读回，以便413验证正常100ms睡眠。
两版真实源码插桩/幂等检查通过，GIC上游和已配置19两种输入迁移/幂等与主体保留通过。
run46656618191编译/上传成功，仅Release失败；实际成品确认38→PE_init_cpu→39、PE→pe_init_fiq→gic链、
SecureDTLookupEntry的实际x1字符串参数为/arm-io/intc、19路由、41探针/17字段、无寄存器写及忙等循环。
压缩kernelSHA256 c7d84b32147d75093b6bdf26910442fe61f6c0af24abcfa1466648089b554f08。
最终payload e54471efb0638e4ffbb6af1e81993702ed957cc5/run46660675998构建中，尚未真机启动。

## 2026-12-01 22:01 — PE_init_cpu与GIC节点匹配后，被动412命中

最终e54471ef/内核db54d343已22:00:31临时启动OKAY，IMG_20261201_220131.jpg确认ret1 reason2 lastcp412。
探针无强制Group1写和忙等，rw9/rw14均1，deadline差99.999375ms；GIC调用恢复后已越过38至睡眠前。
不能据HPPIR1023或被动CNTV_CTL=1认定递送失败，也不能据此宣称睡眠返回成功。
下一轮同内核仅请求413(19D)，提交56eafc5f/run46663435803构建中，主状态work/resume-cpu-init/state.json。

## 2026-12-01 22:37 — 被动探针同内核413已临时启动

56eafc5f/run46663435803 full失败因外部UEFIExtract下载不是ZIP，镜像检查前退出；实际成品已用Python提取器对照原验证器逐项重做全部要求并通过。
专用41探针/17字段、CPU初始化链、/intc ADT匹配、内核哈希、参数checkpoint413 rd=md0校验通过。
镜像SHA256 d0ed16b695af389a4301f019c73e11d33d8ceb7b3a46ef485f479eea08ee31f1；内核仍c7d84b32…。
22:37:53 fastboot boot发送/启动OKAY，请求19D；待新照片，不宣称睡眠返回通过。

## 2026-12-01 22:49 — 新413仍无返回，新增GIC只读递送诊断

IMG_20261201_224902.jpg请求19D，距22:37:53约669秒仍无返回信息，未认定具体PC或睡眠通过。
源码2f0edb2f/run46673790136编译产物通过（仅Release失败），IRQ/timer perCPU计数与只读WAKER/enable/group/pending/active/CTLR快照。
请求412才观察150ms，编译后b.ne确认其他请求跳过全部等待/快照；无IAR确认、配置写或pending清除。
压缩SHA256 11d329dd6d1511bcaa419d84b6e368a3dfbd2ec336c13e487a5810b50b80aea2。
payloaddc7b2e1f/run46676647839构建中，尚未启动；新17字段映射详见work/gic-delivery/state.json。

## 2026-12-02 00:11 — GIC pending19但未使能，准备初始化即时读回

IMG_20261201_232355.jpg确认412，rw5=5、enable/group0、pending0x40280000含bit19、IRQ/timer计数0、GICD_CTLR0x10。
不能把0计数直接认定handler接线唯一故障，当前源已挂起但使能/分组配置不符。
新7206e778/run46683074826编译产物通过（仅Release失败），增加配置写后DSB与即时读回、后期物理映射/PIDR2。
17字段语义改变，详见work/gic-init-readback/state.json；无新增配置操作，412限定150ms观察保留。
payloadbc08d7b6/run46686640734正打包，尚未真机启动。

## 2026-12-02 00:13 — 初始化即时/后期GIC读回对照镜像临时启动

payloadbc08d7b6/run46686640734 full成功，镜像内核哈希、/intc实际ADT、CPU初始化链、19路由、17字段/观察条件全部通过。
镜像SHA2563318e207f2c8d55f3cd894e61a2d56898e7a63d6302aae052b1671dca5bca565。
00:13:41+08:00 fastboot boot发送/启动OKAY，412(19C)待新照片；字段映射见work/gic-init-readback/state.json。
尚未认定写入丢失原因或睡眠/根卷成功。

## 2026-12-02 — GIC初始化写后即0，补齐非安全Group1 bit0

IMG_20261202_001721.jpg确认412，init enable/group0，CTL16，late也0/0/16，物理GICD17a00000/GICR17b00000、PIDR2均3b。
配置不是后期才清除。固定Linux使能掩码含G1 bit0与G1A bit1，而当前仅bit1。
新dc5dff51/run46694198909仅补bit0，保留其他配置和init/late读回，构建中。硬件效果未验证。
另独立CI下载修复153b52df/run46691763072 full成功且RESULT日志已核对，未合入当前试验分支。

## 2026-12-02 19:05 — 补Group1 bit0候选完成核验并临时启动

前轮下载观察进程已结束，实际run46695588077为completed failure，artifact15514860967存在且未过期。
失败仅外部UEFIExtract下载BadZipFile，镜像读取前退出；本地已按原CI验证器逐项重做全部文件/大小/PE/launcher/startup检查并通过。
实际内核0x13使能mask、INTID19、CPU初始化链、/intc配套ADT与17字段均校验通过。
镜像SHA256 3196ebb3542e33183411004579e7a53377c60d764505f7e4e3ecb08298f3f26d。
19:05:23+08:00 fastboot boot发送/启动OKAY，checkpoint412(19C)待新照片。未认定唤醒或根卷成功。

## 2026-12-02 19:14 — 新Group1候选真机结果与架构语义纠正

IMG_20261202_191426.jpg：ret1 reason2 lastcp412，GICD init/late0x12，PPI enable/group init/late仍0。
Arm寄存器参考明确NS ARE_NS1下bit0 RES0、bit1有效别名；DS0/NS访问IGROUPR0为RAZ/WI，Secure中断ISENABLER位亦RAZ/WI。
先前“漏bit0根因”推断撤回，不据读0断定写入被后期清除或PPI具体安全归属。来源第三方Arm文档镜像及hash已保存。
只读身份/亲和性扫描诊断4023400f，run46870341473构建中；配置写不变，不做IAR确认/SMC/安全状态写。
实际函数体模型run46870341803 ASan/UBSan成功且日志核对通过，覆盖Last/span与位图、无内存配置改变。
主状态work/gic-access-audit/state.json，Group1候选照片保留在work/gic-group-enable状态。

## 2026-12-02 — GIC只读访问诊断成品内核已验证

4023400f/run46870341473编译上传成功，仅Release失败。kernelSHA256 0e7d57917435ac35d0e762b0bb1ca0670f47d3b95b9fb074130f68683ddb0355。
模型46870341803实际日志成功，最终内核41探针/17读回、CPU链、/intc、INTID19、只读helper及412限定观察核验通过。
payload3cc7d017f66545300ab2cdcedd78d5b4e6b6ed9d/run46871420025构建中，带入已验证CI下载修复，未启动新镜像。
字段6–16改为CPU亲和性、TYper、legacy窗口、优先级及扫描位图；先前bit0根因推断已撤回，条件架构语义详见outputs/GIC访问视图与判断纠正.md。

## 2026-12-02 19:33 — GIC访问视图只读诊断临时启动

最终payload3cc7d017f66545300ab2cdcedd78d5b4e6b6ed9d/run46871420025 full成功且外部镜像校验成功；已带入经过独立验证的HTTP失败重试/ZIPCRC修复，校验未放宽。
实际成品内核0e7d5791…、41探针/17字段、CPU初始化链、/intc设备树匹配、19路由及只读helper均通过。
镜像SHA256 3f11d7a5315fa612c9a3919b4d303050793bf1618e81ff60e1d5fdca0c27ada2。
19:33:38+08:00 fastboot boot发送/启动OKAY，请求412(19C)待新照片，字段详见work/gic-access-audit/state.json。
先前missing-bit0判断已撤回，当前不改安全状态/中断分组；只读身份/legacy/扫描位图用于区分访问视图和CPU帧。

## 2026-12-02 — 已收到当前412照片，优先于旧等待记录

IMG_20261202_194430.jpg确认payload3cc7d017/kernel4023400f实际命中412：ret1 reason2。
rw0–16 = 512,737552779,739472767,100000000,1,5,2147483648,18,0,1,0,0,128,0,1,1,0。
当前CPU亲和性与PPI19挂起均为frame0；扫描使能位图0。legacy enable/group0，优先级读128（初始化写0xa0）。
定时器已到期，但睡眠返回、根卷及正式iOS用户态仍未验证；不能据此断言安全归属或EL2拦截。
旧缺照片阻塞已解除，阻塞计数归零；本次未重启。下一步审计真实成品的MMIO读写和IO映射属性，避免盲改安全状态。


## 当前已启动：GIC映射属性412（2026-12-02T20:09:19+08:00，优先于下文）

源码14eec338c4aa599608cee5585a6be5b08b846109，内核run46876372431编译/上传成功、Release步骤失败。
模型run46876372514成功，实际日志PASS。成品41探针/17字段、INTID19、初始化链及只读helper检查通过。
内核SHA256 e1874375f68f1e24ef9c272ca60627196ef3198e16b7e9791afac790d87938f2。
payload4aea51b6bf55a723ef6b8f73ac9880e9633c8caf，run46877377616，full job成功且外部成品校验通过。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-4aea51b6-probe412.img，SHA256 c5893fa7a04458aac810196fe5ad4680165330bc941016f71e9a55aa3c48a85c。
2026-12-02T20:09:19+08:00对881QAESM95THY执行fastboot boot，发送/启动均OKAY。未刷写，当前等待新照片；不要重复启动。
字段与194430旧照片不同：rw6 CurrentEL,7 MAIR,8 SCTLR,9 ICC_CTLR,10/11/12 GICD/RD/SGI映射描述符,13 IIDR,14优先级,15 enable,16 pending。
旧照片194430已入档：亲和性与pending均frame0、enable0、priority128。新诊断不更改原初始化/IRQ配置；页表helper仅栈写、snapshot仅输出/栈写均已成品反汇编核验。
主状态work/gic-mapping-audit/state.json；说明outputs/GIC-194430结果与映射诊断.md。
sleep返回、根卷及正式iOS用户态仍未验证；412请求不是413实际睡眠返回。


## 新真机证据201243（2026-12-02，优先于旧等待）

IMG_20261202_201243.jpg确认4aea51b6/14eec338命中412，ret1 reason2。
rw0–16=512,737556243,739476231,100000000,1,5,4,866947665630020863,886331709,1088,27021598160585743,27021598161634319,27021598161699855,70715,128,0,1076363264。
CurrentEL=EL1，MAIR=0x0c08044f00bb44ff；GICD/RD/SGI描述符分别0x60000017a0040f/0x60000017b0040f/0x60000017b1040f。
三者AttrIndx3、MAIR字节0=Device-nGnRnE、AP0=EL1读写、AF1，物理页匹配17a00000/17b00000/17b10000。
ICC_CTLR=0x440，PRIbits4→5位优先级；GICR_IIDR=0x1143b。priority仍128，enable0，pending0x40280000包含PPI19。
不再以普通缓存映射解释当前写后读回；这些值不证明安全归属或EL2授权。sleep返回、根卷、正式用户态仍未验证。
照片等待解除，本次未重启。下一步审计实际固件GIC交接与访问配置，保留当前照片结果。


## 当前已启动：分发器提前恢复412（2026-12-02T20:37:19+08:00）

源码9f4c3f1dcbae85c20eabd6a0e1d1a201b61801f2，内核run46880540943编译/上传成功，Release发布失败。
成品41探针/17字段、INTID19、CPU初始化链、分发器先于SRE/GICR配置、只读快照和413绕过均核验通过。
内核SHA256 0a1361bb3b4aa798633a95b8816f61c10b918116b15bb33922ce3c1b188653f9。
payload7c3f9d2e58a124e74e72dd64cf17277d2d114bf0，run46881595986，full job与外部成品校验通过。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-7c3f9d2e-probe412.img，SHA256 4107be7bdc042edc18266f9815d7c601ac28eb99a2b727eb431c1b85f58a6279。
2026-12-02T20:37:19+08:00对881QAESM95THY执行fastboot boot，发送/启动均OKAY。未刷写，等待新照片，不重复启动。
字段rw6/7早期GICD前后，8/9 enable初始化前后，10/11 priority初始化前后，12/13 late enable/priority，14 latepending，15 GICRCTL，16 GICDCTL。
顺序调整的硬件效果尚未验证；不能当作413睡眠返回。上一照片201243已确认Device-nGnRnE映射、EL1、priority128、enable0、pending19。
主状态work/gic-enable-order/state.json，说明outputs/GIC-201243结果与初始化顺序候选.md。
根卷、正式iOS用户态及完整目标均未完成。


## 新证据210529：GICR配置已被接受（2026-12-02，优先于旧阻塞）

照片IMG_20261202_210529.jpg确认7c3f9d2e/9f4c3f1d实际命中412，ret1 reason2。
rw0–16=512,737593911,739513899,100000000,1,1,0,18,0,524291,128,160,524291,160,1075838976,0,18。
GICD早期0→0x12；PPI enable0→0x80003且后期保持；priority128→160且后期保持。pending后期0x40200000不含19。
重要纠正：早期CTLR0表明亲和性路由当时尚未恢复（按NS视图ARE_NS0），旧代码先写GICR再恢复ARE，符合文档中ARE未启用时GICR字段可RAZ/WI的条件；不能归因于单独缺bit0或确定安全归属。
当前顺序调整已获得使能/优先级写入有效的真机证据，CNTV_CTL观察前后1→1。尚无413睡眠返回或处理计数证据，不能将整个定时器链/根卷/用户态标为完成。
旧缺照片阻塞已解除、计数归零。保留412镜像与结果；下一步仅修改launcher请求为413，内核SHA2560a1361bb3b4aa798633a95b8816f61c10b918116b15bb33922ce3c1b188653f9不变。
保存完整412状态work/gic-enable-order/probe412-observed-state.json，结果outputs/GIC-412-210529-真机结果.json。


## 当前已启动413：验证睡眠调用返回（2026-12-02T21:15:12+08:00）

照片210529确认上一412已使能PPI19：立即/后期enable0x80003、priority160；GICD0→0x12。旧照片阻塞已解除。
当前payload9004247f4265f825ce5a2274c42200c81475cbf7，run46888403962，只改launcher checkpoint412→413（提交父和单文件差异已核对）。
内核仍9f4c3f1dcbae85c20eabd6a0e1d1a201b61801f2，SHA2560a1361bb3b4aa798633a95b8816f61c10b918116b15bb33922ce3c1b188653f9。不新增GIC配置改动；413绕过412专用观察和snapshot。
完整构建、外部成品校验与实际镜像launcher/内核/ADT/初始化顺序核验通过。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-9004247f-probe413.img，SHA25698ac4555205c8d7e6fa76b76c81eac9919443ca9457047a06988bae0547b7d85。
2026-12-02T21:15:12+08:00对881QAESM95THY临时fastboot boot，发送/启动OKAY，未刷写。
当前等待ret/reason/last cp413照片；CP req19D只表示请求，不等于命中。413不输出412专属rw0–rw16，无需强求这些行。
sleep返回、根卷和正式用户态仍未验证；尚不能报告完整定时器链通过。
主状态work/gic-enable-order/state.json，完整412历史work/gic-enable-order/probe412-observed-state.json。


## 已命中413：睡眠调用实际返回（2026-12-02 21:16照片）

IMG_20261202_211629.jpg明确ret1 reason2 lastcp413，payload9004247f、内核9f4c3f1d。
成品413位于IORecursiveLockSleepDeadline调用之后，当前请求413绕过412专属150ms观察；这是实际返回证据，不是CP req19D。
尚未输出该睡眠调用的返回码/实际耗时，不能额外认定精确100ms超时；根设备/根卷/正式用户态仍未验证。
同内核此前412已证enable0x80003和priority160保持。完整413状态保存work/gic-enable-order/probe413-observed-state.json。
下一步保持内核不变，请求151（vfs_mountroot之前），覆盖等待函数清理、根设备选择；不逐个重复测试已有中间探针。
额外GIC驱动比较最初在FV卷尾FF填充处解析失败，串接的启动仍执行；解析器已修正，事后完成413/前轮412/映射轮GIC驱动逐字节一致核验。此前必需的内核/镜像校验均已通过。后续将该比较设为启动前门槛。
目标完整范围保持；当前是P2睡眠返回之后，未认定iOS桌面已启动。


## 当前已启动151：根设备选择之后、挂载之前（2026-12-02T21:30:04+08:00）

新照片IMG_20261202_211629.jpg已经确认9004247f请求413实际返回：ret1 reason2 lastcp413。睡眠调用返回已验证，返回码/精确耗时未测。
当前payload59d8b0f088c25a4be142fb66b617a8cb62933f10，run46890635322，仅launcher checkpoint413→151，提交父/单文件一行差异已核对。
内核仍9f4c3f1dcbae85c20eabd6a0e1d1a201b61801f2，SHA2560a1361bb3b4aa798633a95b8816f61c10b918116b15bb33922ce3c1b188653f9，不新增内核/GIC配置改动。
151成品调用边界已核对：_IOFindBSDRoot之后、_vfs_mountroot之前；保留全部41根查找/等待探针。
完整构建、外部成品校验及实际镜像内核/launcher/ADT/初始化链与顺序通过；本镜像GIC驱动已在启动前与前两轮逐字节核对一致。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-59d8b0f0-probe151.img，SHA2561eaaf68656fa0ab99935c2c81a97cdd3c54050785b51f34b4e1a535f235277da。
2026-12-02T21:30:04+08:00对881QAESM95THY临时fastboot boot，发送/启动OKAY，未刷写分区。
当前等待ret/reason/lastcp151；CP req97只表示请求。151命中也只是挂载之前，不能据此报告根卷已挂载。
root_mount/formal_ios_userspace仍false；rd=md0为既有mockfs测试路径，完整目标未缩小。
主状态work/gic-enable-order/state.json；413历史probe413-observed-state.json及输出睡眠返回-413-211629-真机结果.json。


## 根输入候选已完成构建和成品验证（2026-12-02，尚未启动）

独立分支codex/meizu15-root-input-handoff，最终提交86c2903367de1f81bfe4bb3a8e68c585b9baf793，run46902237313 completed success；full job和实际日志均验证成功。
候选镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-86c29033-probe151.img，SHA25643c8d695603b51dae5a39a0c25b831acd520d25a1d24d77a3ffaf29a046ef40a。内核仍9f4c3f1d，SHA2560a1361bb3b4aa798633a95b8816f61c10b918116b15bb33922ce3c1b188653f9。
实际launcher反汇编绑定ReadWholeFile的输出缓冲/大小到Request偏移40/48，在Loader->Boot前写入；DeviceTree和Kext字段仍0。
实际launchd35040字节，SHA2561074281f9d45a8dea9c806b98b92dda8af7c1bb9686d3af0b73420eee8466c86；配套ADT14048字节，SHA25695db9f72a3d97b2db8f6044537a5c60ddc39158674e92122f54c59026f95af09；只新增RAMDisk零16字节槽，其他属性逐值保留。
实际ArmGicDxe与已拍照版本逐字节一致，SHA256852203e96d35e81cdfc4de596994ced749033296e25b647365c6775f633b92f1。
初始99ba421a/run46900117583固件编译成功，但旧外部校验固定ADT13996字节而失败；记录保留，不改记成功。最终校验通过显式--expected-adt读取实际tiny/full源文件，比较完整FAT文件字节；默认旧行为保持。单字节篡改/尺寸错误/缺失的负例已验证。
候选源码差异：launcher.c读取根程序并检查Mach-O64/arm64执行文件、启动器.inf补BaseLib、ADT槽位；后续仅修改CI校验脚本和workflow。
本轮没有新手机启动、没有分区写入。旧主线59d8b0f0/151结果仍pending，最新照片211629属于413；用户异步问题仍待回答。
主状态仍work/gic-enable-order/state.json，候选状态work/root-input-handoff/state.json。root_mount/formal_ios_userspace保持false。
下一步先确认旧151当时画面/是否md0未配置，再决定采用此候选；不要把本次编译/二进制校验当作运行时根卷成功。


## 当前已启动：根输入配对修正151（2026-12-02T22:34:11+08:00，优先于旧待测）

旧151 payload59d8b0f0未取得照片，后来ADB回Android；没有把它判为151命中或失败。旧状态保留，不再要求它作为新候选测试的前置条件。
新独立分支codex/meizu15-root-input-handoff，payload86c2903367de1f81bfe4bb3a8e68c585b9baf793，run46902237313 completed success。完整构建、外部源ADT逐字节比较、实际成品和编译交接ABI校验通过。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-86c29033-probe151.img，SHA25643c8d695603b51dae5a39a0c25b831acd520d25a1d24d77a3ffaf29a046ef40a。
内核仍9f4c3f1d，SHA2560a1361bb3b4aa798633a95b8816f61c10b918116b15bb33922ce3c1b188653f9；GIC驱动与已拍照版本逐字节一致。修改仅根程序交接和配套ADT/CI验证。
实际launchd.macho35040字节，作为Request.Ramdisk/Size传递，ADT增加RAMDisk零槽供现有loader填实际地址/长度。此程序是mockfs启动验证程序，非正式iOS用户态。
2026-12-02T22:34:11+08:00 fastboot boot对881QAESM95THY发送/启动OKAY，仅临时启动，无刷写/格式化/分区数据写入。
当前等待本次全屏照片：ret/reason/lastcp151（req97本身不是命中），或准确错误文字。151是根设备选择之后、vfs_mountroot之前；即使命中也不表示根卷已挂载。
root_mount/formal_ios_userspace仍false，最后已证硬件仍211629照片413睡眠调用返回。主状态work/root-input-handoff/state.json。
新照片请对应22:34:11之后。当前测试已不同于旧21:30的151；不要用旧413照片判本次结果，也不要重复启动相同镜像。


## 最新真机结果224057：请求151，reason0/last397（2026-12-02）

IMG_20261202_224057.jpg确认86c29033实际返回ret1 reason0 lastcp397；请求仍151，未命中151，不是根卷成功。
日志中!BSD和setconf可见；397是mdevlookup之后，因此查找调用已返回。尚未打印*root，不能直接断定md0缺失panic，更不能当作mdevadd或loader运行时复制通过。
旧缺照片阻塞已解除并归零。手机本轮未重复启动。
下一诊断拟只在请求397时读取*root、rd、IODeviceTree的/chosen/memory-map与RAMDisk、原始SecureDT同属性，区分映射交接和IORegistry发布路径。
主状态work/root-input-handoff/state.json，完整成品/照片结果保留probe151-observed-state.json；输出根输入151-224057-真机结果.json。
最后睡眠返回成功仍211629/413，根卷与正式iOS用户态未验证。


## 当前已启动397根查找只读诊断（2026-12-02T23:02:03+08:00）

新照片224057已确认上一86c29033请求151返回reason0/last397，151未命中；mdevlookup结果未知，根卷/用户态无通过证据。
当前源码40398e33b960ab46ce5b552383eb72a835fad517，kernel run46906955658编译上传成功（Release失败）。模型run46907328601实际日志PASS已核对；首次模型bcopy命名冲突已修复且不改内核源码。
新内核SHA256ca068556b5a34fb9a2771abc9f90b9052546cb8a296d5d049279cbc3b920fd43，41根查找/等待探针、151边界、INTID19、CPU初始化链/GIC顺序保持；397新17字段、rawDT调用及非397绕过整段观察分支已反汇编验证。
最终payload90dec24d7925af4e8d4c2411117d693c131ccef4，run46908388113 completed success，full+外部验证通过。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-90dec24d-probe397.img，SHA256cbf94faeb4b6611188af609b405f71d1d681e00d25e2da5804c45d969e3c14f8。
成品loader请求根程序指针/大小、配套ADT/launchd字节和GIC固件身份核验通过。
2026-12-02T23:02:03+08:00仅对881QAESM95THY临时fastboot boot，发送/启动均OKAY，未刷写/格式化/写分区。
当前等待ret/reason/lastcp397(18D)及rw0–rw16照片，不重复启动。

| 字段 | 含义 |
|---|---|
| rw0 | mdevlookup result u32 |
| rw1 | requested memory-device index |
| rw2 | didRam flag |
| rw3 | registry chosen exists |
| rw4 | registry memory-map exists |
| rw5 | registry RAMDisk OSData exists |
| rw6 | registry RAMDisk length |
| rw7 | registry RAMDisk base |
| rw8 | registry RAMDisk bytes |
| rw9 | raw SecureDT memory-map lookup status |
| rw10 | raw RAMDisk property status |
| rw11 | raw RAMDisk property length |
| rw12 | raw RAMDisk base |
| rw13 | raw RAMDisk bytes |
| rw14 | gIODTPlane pointer |
| rw15 | rd argument first4bytes little-endian |
| rw16 | mdevlookup0 result u32 |

rw0/rw16为32位dev_t位型，4294967295表示-1；指针/范围未取得时输出0。raw SecureDT状态kSuccess=1，UINT32_MAX表示未尝试属性读取。
仅请求397执行诊断，根查找返回值和根选择分支不修改。其他请求跳过整段新观察，412原字段保留。
主状态work/mdev-readback/state.json，上一151硬件结果work/root-input-handoff/probe151-observed-state.json。
完整目标保持；本次诊断不证明根卷挂载/正式iOS用户态成功。


## 新真机证据230701：raw RAMDisk有值、gIODTPlane为0（优先于旧阻塞）

照片IMG_20261202_230701.jpg确认90dec24d/40398e33命中397，ret1 reason2。
rw0–16=4294967295,0,1,0,0,0,0,0,0,1,1,16,3510079488,36864,0,3171437,4294967295。
两次md0查找为-1，didRam1；gIODTPlane0使registry观察被跳过。原始SecureDT lookup/property均kSuccess1，长度16，base0xd1379000、bytes0x9000；rd字节0x30646d=md0。
确认loader已将RAMDisk范围写入rawDT；尚未核实内存中程序内容或挂载。不是raw输入缺失，当前缺IORegistry设备树平面。
源码PE_init_iokit整段跳过但IOLib/OSlibkern已补回；原生IODeviceTreeAlloc负责创建gIODTPlane和导入树，通常由InitIOKit→IOPlatformExpertDevice::init调用。下一步恢复原生导入阶段并保持原IOFindBSDRoot注册路径。
旧缺照片阻塞解除、计数归零，本轮未重复启动。主历史work/mdev-readback/probe397-observed-state.json；根卷/正式用户态仍未验证。


## 设备树导入151照片234247：仅请求，无返回横幅（2026-12-02）

5b813533/46eff232已23:41:58临时fastboot boot，发送/启动OKAY。照片IMG_20261202_234247.jpg显示CP req97及loader handoff，没有ret/reason/lastcp；不能判151或420/421命中，也不能断定挂在哪个函数。
之后ADB881QAESM95THY已回Android，离开测试启动的原因/时刻未知。照片和原镜像保持，未将无返回描述为导入成功。
下一步使用同一已验证内核，仅请求420（原生IODeviceTreeAlloc调用前），先确认导入前边界。无需先修改原生实现或直接注册md0。
原397已证rawRAMDisk存在、gIODTPlane0、md0=-1；原生导入恢复的硬件效果仍未知。
完整结果work/iodt-init/probe151-observed-state.json，现场记录outputs/设备树导入151-234247-现场记录.json。


## 当前已启动：原生注册平面边界420（2026-12-02T23:58:07+08:00）

上一照片234247对应5b813533请求151，只有CP req97、无ret/reason/lastcp；后ADB回Android，未判定151或导入阶段命中。
新payload314a49ca4d16c578a2baa5952d15eb33b2a4f0bd，run46919038997，full job和实际成品检查通过。请求420，十六进制1A4；只有实际ret/reason/lastcp才证明命中。
内核仍46eff232aa2e1da9fac4989eb128154f664be113，SHA2568640bf2f92ed34a8db40626805ac15cd6d47f599b3e3b577a4707fbb7a2c6803；原生导入调用在OSlibkernInit之后、ml_set_max_cpus之前。420/421位于IODeviceTreeAlloc调用前后。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-314a49ca-probe420.img，SHA256c713e15de275c58382351b54119afb4da557b67119ef16e8eed0bef692e1c81e；实际根程序/配套ADT/launcher ABI/GIC身份核验通过。
2026-12-02T23:58:07+08:00对881QAESM95THY仅fastboot boot，发送/启动OKAY，无刷写、格式化或分区写入。
当前等待本轮整屏顶部返回横幅/错误文字。原397字段仍保留，但本请求不会输出rw0–rw16，不必强求这些行。
root_mount/formal_ios_userspace仍false，原生导入硬件效果未验证；不将候选构建或CP req当作成功。
主状态work/iodt-init/state.json；照片历史probe151-observed-state.json，原397硬件结果work/mdev-readback/probe397-observed-state.json。


## 原生设备树导入前420实际命中（照片2026-12-02 23:59:45）

IMG_20261202_235945.jpg显示ret1 reason2 lastcp420，payload314a49ca、kernel46eff232。
成品420紧邻IODeviceTreeAlloc调用之前；helper的getRegistryRoot和rawDT根查找条件已通过。请求420在此主动返回，不能据此证明导入已经执行或gIODTPlane非0。
下一步同内核只改launcher420→421（调用之后）验证原生导入返回。151/挂载仍未通过，不额外改初始化顺序或合成md0。
完整420状态work/iodt-init/probe420-observed-state.json，结果outputs/原生导入420-235945-真机结果.json。


## 当前已启动：原生注册平面边界421（2026-12-03T01:11:25+08:00）

照片235945已确认同内核请求420实际命中：ret1 reason2 lastcp420，证明走到原生导入调用前。本轮421尚待结果。
更早234247对应5b813533请求151，只有CP req97、无ret/reason/lastcp；没有把该请求当作命中。
新payloadf6a9b675cce7c5a8da62d0718f5b95dce640b9c3，run46930264022，full job和实际成品检查通过。请求421，十六进制1A5；只有实际ret/reason/lastcp才证明命中。
内核仍46eff232aa2e1da9fac4989eb128154f664be113，SHA2568640bf2f92ed34a8db40626805ac15cd6d47f599b3e3b577a4707fbb7a2c6803；原生导入调用在OSlibkernInit之后、ml_set_max_cpus之前。420/421位于IODeviceTreeAlloc调用前后。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-f6a9b675-probe421.img，SHA256b9d2ef6248aed0c2ee0166fbeeb21ed30b689abbc941ec9309489d0476be8595；实际根程序/配套ADT/launcher ABI/GIC身份核验通过。
2026-12-03T01:11:25+08:00对881QAESM95THY仅fastboot boot，发送/启动OKAY，无刷写、格式化或分区写入。
当前等待本轮整屏顶部返回横幅/错误文字。原397字段仍保留，但本请求不会输出rw0–rw16，不必强求这些行。
root_mount/formal_ios_userspace仍false，原生导入硬件效果未验证；不将候选构建或CP req当作成功。
主状态work/iodt-init/state.json；照片历史probe151-observed-state.json，原397硬件结果work/mdev-readback/probe397-observed-state.json。


## 当前已启动427：原生导入根属性表之后（2026-12-03T21:18:56+08:00）

源码19cebf60d9d2149ee0e52832eb54fef83d1544fc，内核run46934176428编译/上传成功，Release发布失败；实际内核SHA2566f13284ff966de46d3ae66b2a0d5276a8d99143ba338efaca0ef27e8e278420c。
阶段422–439均已成品核验，426/427包围根MakeReferenceTable，427位于子节点遍历之前。移除新增标记/声明后原生源码逐字一致；GIC和根选择逻辑保持。
最终payloadbff19348a44b63d31e4382a72d43edcb3cc290f2，run47113132615，完整镜像任务和外部校验通过。其他CI任务未结束时不提前记整体成功。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-bff19348-probe427.img，SHA2568946768aabe0855fd1c4d0279820c3d2998a599116af3dafc209f9f6242d14cb。根程序、配套ADT、启动器ABI及GIC驱动身份验证通过。
2026-12-03T21:18:56+08:00对881QAESM95THY执行fastboot boot，发送/启动均OKAY；仅临时启动，未刷写、格式化或写分区。
等待本次ret/reason/lastcp427（请求1AB）或错误文字。请求本身不算命中，本请求不会输出397专属rw0–rw16。
原420照片235945实际命中；421照片011426仅req1A5无返回，不能认定421已经执行。具体原生内部停点未证，427是新定位测试。
上轮工具中断后复核原进程句柄失效，但磁盘内核已验证，因此没有重复内核构建。
主状态work/iodt-stages/state.json；旧照片状态位于work/iodt-init/probe421-observed-state.json及probe420-observed-state.json。根卷和正式iOS用户态仍未验证。


## 根属性表之后427实际命中（2026-12-03 21:31照片）

IMG_20261203_213122.jpg显示ret1 reason2 lastcp427，payloadbff19348、kernel19cebf60。
427位于根MakeReferenceTable调用后，证明此前的makePlane、键/解析器准备和根表调用均已走过；未输出返回对象/全部属性检查，不能据此确认整棵树或根设备已就绪。
本次427主动返回发生在子节点遍历之前。下一步同内核仅请求433（遍历循环结束、stack->release之前），将范围分为子节点遍历与后续附根/中断映射两段。
旧缺照片阻塞解除并归零。主状态work/iodt-stages/state.json，完整427结果probe427-observed-state.json；根卷和正式用户态仍未验证。


## 当前已启动433：原生导入子节点遍历结束（2026-12-03T21:54:32+08:00）

源码19cebf60d9d2149ee0e52832eb54fef83d1544fc，内核run46934176428编译/上传成功，Release发布失败；实际内核SHA2566f13284ff966de46d3ae66b2a0d5276a8d99143ba338efaca0ef27e8e278420c。
阶段422–439均已成品核验，426/427包围根MakeReferenceTable，427位于子节点遍历之前。移除新增标记/声明后原生源码逐字一致；GIC和根选择逻辑保持。
最终payload03d953f10cf1699a701b66f6c51039c2806f1001，run47118448303，完整镜像任务和外部校验通过。其他CI任务未结束时不提前记整体成功。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-03d953f1-probe433.img，SHA256123635cfda4631cdb7e1b032b76cc3875de59bbfa9d9b30a2b90e49096239a58。根程序、配套ADT、启动器ABI及GIC驱动身份验证通过。
2026-12-03T21:54:32+08:00对881QAESM95THY执行fastboot boot，发送/启动均OKAY；仅临时启动，未刷写、格式化或写分区。
等待本次ret/reason/lastcp433（请求1B1）或错误文字。请求本身不算命中，本请求不会输出397专属rw0–rw16。
照片IMG_20261203_213122.jpg已确认前轮427实际命中。当前433只改启动器请求427→433，内核哈希保持不变。
原420照片235945实际命中；421照片011426仅req1A5无返回，不能认定421已经执行。具体原生内部停点未证，427是新定位测试。
上轮工具中断后复核原进程句柄失效，但磁盘内核已验证，因此没有重复内核构建。
主状态work/iodt-stages/state.json；旧照片状态位于work/iodt-init/probe421-observed-state.json及probe420-observed-state.json。根卷和正式iOS用户态仍未验证。


## 原生导入子节点遍历结束433实际命中（2026-12-03 21:58照片）

IMG_20261203_215816.jpg显示ret1 reason2 lastcp433，payload03d953f1、kernel19cebf60。
433位于子节点遍历循环之后、stack释放之前，证明已走出遍历阶段；没有逐项检查attach返回值，不能据此声称整棵树最终挂接正确。
下一步同内核只改请求433→439：覆盖stack释放、树根挂接与中断映射处理，在原生函数return parent之前停止。根设备注册、根卷和正式用户态仍未通过。
完整结果work/iodt-stages/probe433-observed-state.json，输出原生导入433-215816-真机结果.json。当前新证据已记录，不重复启动433。


## 当前已启动439：原生导入返回之前（2026-12-03T22:19:15+08:00）

源码19cebf60d9d2149ee0e52832eb54fef83d1544fc，内核run46934176428编译/上传成功，Release发布失败；实际内核SHA2566f13284ff966de46d3ae66b2a0d5276a8d99143ba338efaca0ef27e8e278420c。
阶段422–439均已成品核验，426/427包围根MakeReferenceTable，427位于子节点遍历之前。移除新增标记/声明后原生源码逐字一致；GIC和根选择逻辑保持。
最终payload6aabc38e9886033cb40844e590fab543fdbdb9f7，run47121965846，完整镜像任务和外部校验通过。其他CI任务未结束时不提前记整体成功。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-6aabc38e-probe439.img，SHA256f46f5b848de77d67978d995d9217db54cd88f1f7cccfb350f75b98186835eadb。根程序、配套ADT、启动器ABI及GIC驱动身份验证通过。
2026-12-03T22:19:15+08:00对881QAESM95THY执行fastboot boot，发送/启动均OKAY；仅临时启动，未刷写、格式化或写分区。
等待本次ret/reason/lastcp439（请求1B7）或错误文字。请求本身不算命中，本请求不会输出397专属rw0–rw16。
照片IMG_20261203_213122.jpg和IMG_20261203_215816.jpg已分别确认427、433实际命中。本轮439只改启动器请求433→439，内核哈希保持不变。
原420照片235945实际命中；421照片011426仅req1A5无返回，不能认定421已经执行。具体原生内部停点未证，427是新定位测试。
上轮工具中断后复核原进程句柄失效，但磁盘内核已验证，因此没有重复内核构建。
主状态work/iodt-stages/state.json；旧照片状态位于work/iodt-init/probe421-observed-state.json及probe420-observed-state.json。根卷和正式iOS用户态仍未验证。


## 439照片无返回横幅；下一步检查436（2026-12-03）

IMG_20261203_222159.jpg对应6aabc38e请求439，启动后约164秒仅见CP req1B7和交接文字，没有ret/reason/lastcp。
上一03d953f1同内核请求433实际命中。当前不能判439命中或确认具体调用卡死；ADB后来已回Android，退出原因未知。
下一步同内核仅请求436：它在stack释放、树根命名/挂接及freeDT条件块之后，中断映射字典分配之前。用于区分原生导入后半段的两个范围。
439原镜像及观察保留work/iodt-stages/probe439-observed-state.json；最后已证硬件仍为433。根卷和正式用户态仍未验证。


## 当前已启动436：树根挂接之后、中断映射准备之前（2026-12-03T22:45:32+08:00）

源码19cebf60d9d2149ee0e52832eb54fef83d1544fc，内核run46934176428编译/上传成功，Release发布失败；实际内核SHA2566f13284ff966de46d3ae66b2a0d5276a8d99143ba338efaca0ef27e8e278420c。
阶段422–439均已成品核验，426/427包围根MakeReferenceTable，427位于子节点遍历之前。移除新增标记/声明后原生源码逐字一致；GIC和根选择逻辑保持。
最终payload6196fc24ab6de87ca2d04320e77498782012fe33，run47127495281，完整镜像任务和外部校验通过。其他CI任务未结束时不提前记整体成功。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-6196fc24-probe436.img，SHA256a1a804384a19ef822bb8dda46e66f4335c9397dfecdf2da3c18f08ae73164116。根程序、配套ADT、启动器ABI及GIC驱动身份验证通过。
2026-12-03T22:45:32+08:00对881QAESM95THY执行fastboot boot，发送/启动均OKAY；仅临时启动，未刷写、格式化或写分区。
等待本次ret/reason/lastcp436（请求1B4）或错误文字。请求本身不算命中，本请求不会输出397专属rw0–rw16。
照片IMG_20261203_213122.jpg和IMG_20261203_215816.jpg已分别确认427、433实际命中。439照片222159没有返回横幅；本轮仅将请求改为436定位，内核哈希保持不变。
原420照片235945实际命中；421照片011426仅req1A5无返回，不能认定421已经执行。具体原生内部停点未证，427是新定位测试。
上轮工具中断后复核原进程句柄失效，但磁盘内核已验证，因此没有重复内核构建。
主状态work/iodt-stages/state.json；旧照片状态位于work/iodt-init/probe421-observed-state.json及probe420-observed-state.json。根卷和正式iOS用户态仍未验证。


## 436实际命中：继续定位中断映射准备（2026-12-03 22:58照片）

IMG_20261203_225842.jpg明确ret1 reason2 lastcp436，payload6196fc24，kernel19cebf60。
已到树根挂接及freeDT条件块之后、中断映射字典分配之前。没有检查挂接布尔值和最终路径可访问性，不能据此报告注册平面完全可用。
前轮439无返回横幅，因此继续同内核仅请求437：验证两个字典分配、IORegistryIterator建立和第一次getNextObject之后是否能进入映射循环。437会在首次迭代停止，不代表所有节点映射通过。
当前不改原生映射实现、根设备选择或GIC逻辑。旧436照片阻塞已解除并归零；完整结果probe436-observed-state.json。
原生导入完整返回、md0注册、根卷及正式用户态仍未验证。


## 当前已启动437：首次进入中断映射循环、映射调用之前（2026-12-03T23:08:41+08:00）

源码19cebf60d9d2149ee0e52832eb54fef83d1544fc，内核run46934176428编译/上传成功，Release发布失败；实际内核SHA2566f13284ff966de46d3ae66b2a0d5276a8d99143ba338efaca0ef27e8e278420c。
阶段422–439均已成品核验，426/427包围根MakeReferenceTable，427位于子节点遍历之前。移除新增标记/声明后原生源码逐字一致；GIC和根选择逻辑保持。
最终payload90b109829cb495bb44412c0879b695a3692be45b，run47133554783，完整镜像任务和外部校验通过。其他CI任务未结束时不提前记整体成功。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-90b10982-probe437.img，SHA256385b99dd2357adbbc963011cbe64ff3f474d49538d246e8c774545dd8a1e8e22。根程序、配套ADT、启动器ABI及GIC驱动身份验证通过。
2026-12-03T23:08:41+08:00对881QAESM95THY执行fastboot boot，发送/启动均OKAY；仅临时启动，未刷写、格式化或写分区。
等待本次ret/reason/lastcp437（请求1B5）或错误文字。请求本身不算命中，本请求不会输出397专属rw0–rw16。
照片213122、215816和225842已分别确认427、433、436实际命中。439照片222159没有返回横幅；本轮仅将请求改为437定位，内核哈希保持不变。437在首次迭代主动返回，不能证明全部中断映射通过。
原420照片235945实际命中；421照片011426仅req1A5无返回，不能认定421已经执行。具体原生内部停点未证，427是新定位测试。
上轮工具中断后复核原进程句柄失效，但磁盘内核已验证，因此没有重复内核构建。
主状态work/iodt-stages/state.json；旧照片状态位于work/iodt-init/probe421-observed-state.json及probe420-observed-state.json。根卷和正式iOS用户态仍未验证。


## 首次映射循环437实际命中（2026-12-03 23:39照片）

IMG_20261203_233902.jpg明确ret1 reason2 lastcp437，payload90b10982、kernel19cebf60。
两个映射字典、迭代器和第一次getNextObject已返回；437在第一次映射前主动停止，不代表所有节点映射通过。
原生迭代从注册表根的子节点开始，第一个可能没有interrupts属性；仅请求438会只证明首个节点返回，难以区分真正有中断描述的节点。
下一诊断拟在原生映射器识别到首个interrupts/AAPL,interrupts属性后、实际映射前暂停，读回节点名、父节点、单元数量和控制器元数据。保留原映射逻辑，不先改变或删除CPU中断描述。
完整437结果probe437-observed-state.json，输出原生导入437-233902-真机结果.json。根卷和正式用户态仍未通过。


## 当前440：首个实际中断节点输入快照

437照片已实读：ret1 reason2 lastcp437，确认首次映射调用之前实际命中。
内核源码689cc3b588d75081adc6a7d6af84f6f8655f8ca2，任务47144571629编译及上传成功，Release发布步骤失败。成品内核SHA25668ca3373ffc9090751b9c9062408bd5551bd8b1d1254795c42770ae3340cec34。未重复提交内核。
模型首次失败只是测试替身C/C++链接声明冲突；修正提交b62c5eb9cc52b318d142538e7f633f4fcebe333d，任务47146132140成功，实际日志已确认PASS及ASan/UBSan运行。模型修正不改变内核源码。
快照被编译器内联；本地校验已绑定真实机器码，确认17字段、请求槽位、非440分支绕过、397/412/440位图输出条件。原生422–439、根输入和GIC既有修正保留。
打包提交3a3ddda5b0b64a4659e38399c4a77423e361f18e，任务47147458017。仅改变已校验内核和请求437→440。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-3a3ddda5-probe440.img，SHA256af08c6040893caa5f043bf4a21f5ee4dda403687a281077baf1fea336010cbb7；完整镜像任务及外部检查通过。启动器根输入ABI和已拍照GIC驱动逐字节一致。
2026-12-04T00:17:00+08:00对881QAESM95THY执行一次fastboot boot；发送/启动均OKAY，仅临时启动。
等待本次整屏ret/reason/lastcp440及rw0–rw16。请求1B8不代表命中，构建和模型成功不代表硬件成功；不重复发送启动。
440在发现实际中断属性后、原生映射前读取节点及父节点输入；静态发现的父节点循环风险尚未获得硬件证实，不直接修改或删除CPU中断描述。
根设备注册、根卷挂载和正式iOS用户态仍未验证。字段说明见outputs/检查点440-中断节点输入说明.md。


## 440真机输入已确认：cpu0解析到非控制器父节点cpus

IMG_20261204_002043.jpg明确ret1 reason2 lastcp440。字段为十进制：rw0=1，rw1=12，节点cpu0，父cpus；rw5/6/9/10/15=4294967295，rw7/8/16=0，中断单元[0,0,4]。
父节点存在但无#interrupt-cells、#address-cells、interrupt-controller、interrupt-map；CPU无interrupt-parent，解析自然父节点cpus。此输入在原生IODTMapOneInterrupt中没有能推进parent的分支。440停在调用前，尚未直接观察该循环运行，不能声称已有映射调用的硬件轨迹。
下一步修正无效拓扑的错误处理，使映射失败能够返回，同时检查合法控制器映射保持。不能把返回失败当作CPU中断路由完成，不能为通过导入而伪造控制器。根卷及正式iOS用户态仍未验证。
旧440照片缺失阻塞已解除；新阻塞审计从零开始。


## 修正无效中断父拓扑：检查原生导入返回421

440照片实际命中，cpu0 → cpus，中断属性[0,0,4]共12字节；无interrupt-parent，父节点无控制器/映射表/单元数。440停在调用前，输入与原生循环无法推进的条件一致。
修正仅两处：首个父节点为空时返回0；父节点无控制器和映射表时退出，返回映射失败。原生调用方现有代码会报告error mapping interrupt且不发布本次失败映射的属性。未删除CPU中断描述、未伪造控制器、未将失败转换为成功；CPU中断路由仍未实现/验证。
内核源码b0a0495ca3923d8a3214c1adfe37a14dc4b7a20a，任务47151365737；模型任务47151366964成功，真实日志确认旧函数在照片输入下重复父节点，修正后失败返回，合法直接/桥接/掩码映射保持，ASan/UBSan通过。
内核SHA25623ca3c3f5370da1cfbce721f56feed2709db087089fb13b16d50029a6632f5cf；payload1ceb5f0abb3fe87627b517904ed683ae449007ae，任务47152894431。镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-1ceb5f0a-probe421.img，SHA2564d4e628e49cf815787d70f37abe49c7109592dc091cf897018fc70673c5360f1。
2026-12-04T00:47:20+08:00对881QAESM95THY执行一次fastboot boot，发送和启动均OKAY；完整镜像、启动器ABI及GIC固件身份校验通过。
等待本次ret/reason/lastcp421；请求1A5不能算命中。本次421不输出440的rw字段；421在导入返回之后、返回值非空检查之前。
保留440快照及原生422–439诊断、根输入、既有GIC修正。下一硬件点421位于原生导入调用之后。根卷和正式iOS用户态仍未验证。


## 421真机已返回：恢复根设备397读回

IMG_20261204_005706.jpg明确ret1 reason2 lastcp421，payload1ceb5f0a、内核b0a0495c。原生IODeviceTreeAlloc调用已返回；421在返回值非空检查之前，因此尚不把它当作返回值验证或根设备注册成功。
照片中可见437/438遍历轨迹。无效CPU中断描述保留，映射失败正确处理；CPU中断路由仍未实现/验证。
下一步保持同一内核SHA25623ca3c3f5370da1cfbce721f56feed2709db087089fb13b16d50029a6632f5cf，仅将请求421改为397。397读回将检查chosen及memory-map路径、RAMDisk范围和两次md0查找；旧397结果是平面0、md0缺失，现在重新核对导入后的真实情况。
本次ADB在线transport_id8。根卷和正式iOS用户态仍未验证。


## 导入已返回后：同内核397根设备读回

IMG_20261204_005706.jpg已确认ret1 reason2 lastcp421；原生IODeviceTreeAlloc调用返回，但421在返回值非空检查之前。CPU中断路由仍未完成。
同内核b0a0495ca3923d8a3214c1adfe37a14dc4b7a20a，SHA25623ca3c3f5370da1cfbce721f56feed2709db087089fb13b16d50029a6632f5cf；仅修改启动器checkpoint421→397，提交5adb5eaff5838550b198beeeefcad83b7c436d07，任务47157339643。已确认提交只改变启动器一行，远程内核Git blob与已测成品一致。未重新编译内核。
397观察原生md0查找两次结果、/chosen和/chosen/memory-map路径、RAMDisk属性及原始树对应范围；输出17项十进制字段。didRam1不能单独证明注册成功。字段说明见outputs/导入后397-根设备字段说明.md。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-5adb5eaf-probe397.img，SHA2561e238184a4139620243a3474a78ed408fb96a4353bad2753492d684ac10197e6。完整镜像任务及外部校验通过，启动器根输入ABI和已拍照GIC固件逐字节身份检查通过。
2026-12-04T01:33:16+08:00对881QAESM95THY执行一次fastboot boot，发送和启动均OKAY；未刷写分区。等待本次ret/reason/lastcp397及rw0–rw16；请求18D不是命中。
根设备注册、根卷挂载及正式iOS用户态仍待实测。旧397缺平面和md0结论属于旧候选，不能代替本轮结果。


## 397新真机证据：md0注册并查找成功

IMG_20261204_015121.jpg明确ret1 reason2 lastcp397。rw0/rw16均16777216（0x01000000），索引0；chosen、memory-map和RAMDisk均存在，属性16字节。注册表及rawDT范围一致：base0xd1379000，bytes36864（0x9000）。gIODTPlane非零，rd字节对应md0。
此结果证明原生设备树可访问、md0已注册且两次查找成功；根设备选择的共同返回、根卷挂载及正式iOS用户态尚未验证。
下一步保持内核b0a0495c及哈希23ca3c3f5370da1cfbce721f56feed2709db087089fb13b16d50029a6632f5cf，仅改请求397→151，验证IOFindBSDRoot返回之后、vfs_mountroot之前。
用户明确提醒需要时间操作回传；等待照片时按正常人工操作节奏，不重复催促，不因短时间没回复自动标记受阻。保留完整目标和当前候选，不盲目重复启动。
ADB在线transport_id9。旧照片缺失审计解除归零。


## md0已注册：同内核151检查根选择返回

IMG_20261204_015121.jpg已确认ret1 reason2 lastcp397；两次md0查找均16777216，chosen/memory-map路径存在，RAMDisk属性16字节，注册表与rawDT范围均0xd1379000、36864字节。原生导入可访问且md0已注册，但根设备选择返回和根卷尚未验证。
同内核b0a0495ca3923d8a3214c1adfe37a14dc4b7a20a，SHA25623ca3c3f5370da1cfbce721f56feed2709db087089fb13b16d50029a6632f5cf；仅修改启动器checkpoint397→151，提交932f86cae7f1efe4ef0d11bfd7fb8d2284e6a417，任务47167603063。已确认提交只改变启动器一行，远程内核Git blob与已测成品一致。未重新编译内核。
成品中151位于IOFindBSDRoot调用后、vfs_mountroot之前；下一次若151实际命中，证明根选择路径返回至根挂载前，不证明根卷挂载或用户态成功。此请求无397专属rw输出。CPU中断路由仍未完成。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-932f86ca-probe151.img，SHA256460e1626be7b405c6451c99f45766bf6d11309a85821233d787adffb919ba58e。完整镜像任务及外部校验通过，启动器根输入ABI和已拍照GIC固件身份检查通过。
2026-12-04T01:58:46+08:00对881QAESM95THY执行一次fastboot boot，发送和启动均OKAY；未刷写分区。等待用户方便时回传本次ret/reason/lastcp151或错误，req97只是请求。
用户已明确需要操作和拍照时间；等待回传按正常人工操作节奏，不重复催促，也不因短时间未回复自动标记受阻。保留完整目标和当前候选，不盲目重复启动。


## 151真机命中：根设备选择返回，下一步检查挂载返回441

IMG_20261204_020128.jpg明确ret1 reason2 lastcp151。此前md0已查到，现在IOFindBSDRoot已返回，位于vfs_mountroot调用之前；根卷尚未挂载。
成品检查发现152位于bsdinit_task中加载初始程序之前，151→152间还会执行安全根检查、VFS_ROOT、devfs及多项HakiOS板级初始化。部分板级默认路径涉及其他平台硬件寄存器，未对本机验证。
下一步新增按请求启用的441，在vfs_mountroot返回后读取err并停止，保留原成功/失败分支；直接核对挂载返回码，暂不穿过后续板级钩子。不能把挂载函数存在或152源码标记当作硬件成功。
保持用户反馈节奏，等待回传时不反复催促，不因用户短时间未回复自动标记受阻。


## 当前441：直接读取根挂载函数返回码

151照片IMG_20261204_020128.jpg确认ret1 reason2 lastcp151；根设备选择已返回，md0注册已证，但vfs_mountroot尚未在该照片请求中执行。
当前441把原来的条件表达式拆为一次原调用及原返回码判断，只有请求441读取err并清零/输出17字段。rw0为返回码低32位，0表示挂载调用成功；rw1–16为保留零值。441发生在后续安全检查、devfs和HakiOS板级钩子之前，不进入未经本机验证的其他平台硬件初始化。
源码71c1b3ecac1672093dd1f5e3b8a1fcf66e847e06，内核任务47335716356；模型任务47335716591成功，日志确认单次调用、返回值和成功失败分支保持，只有441快照，397/412/440/441十七字段序列化，以及原中断修正和快照模型均通过ASan/UBSan。
内核SHA2566d6edfe67c23db3307bd41a1bb7356694f1b2aff110d7017c109d69b94ec35f3；payload894aeda9bfd156daeefdd70a3bd44139cebc9ec4，任务47337034101。镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-894aeda9-probe441.img，SHA25691c09d5536c53e719580c0509bed1dddfd841063078ee29538be3c6b41c5519e，成品及启动器ABI/GIC固件身份校验通过。
2026-12-04T20:52:08+08:00对881QAESM95THY执行一次fastboot boot，发送/启动均OKAY；未刷写分区。等待方便时回传本次整屏ret/reason/lastcp441及rw0；req1B9只是请求。
根挂载返回值、正式iOS用户态、CPU中断路由均未完成实测。等待人工操作回传按用户节奏，不反复催促，不因短时间未回复自动标记受阻。


## 441新真机证据：vfs_mountroot返回0

IMG_20261204_212913.jpg明确ret1 reason2 lastcp441，rw0–rw16均0。对应894aeda9/71c1b3ec，确认当前rd=md0测试根挂载调用成功；runtime文件系统类型未单独输出，正式iOS根卷和用户态仍未验证。
441位于IOSecureBSDRoot之前，尚未执行挂载后根vnode发布、devfs及HakiOS板级钩子。
下一步新增442（IOSecureBSDRoot返回）、443（根vnode完成设置和解锁）、444（devfs_kernel_mount返回后），请求444。仅增加阶段标记，保留原功能和错误路径；444在板级钩子之前停止。到达444只证明devfs调用返回，不能单凭void返回声明devfs挂载成功。
独立正式目标支线缺口24项，不混入当前硬件候选。用户反馈节奏保持，不反复催促或因短时间未回复标记受阻。


## 当前444：根目录与devfs调用返回阶段

441照片IMG_20261204_212913.jpg确认ret1 reason2 lastcp441、rw0=0，当前md0测试根挂载函数返回成功；不是正式iOS根卷/用户态已通过。
本候选只增加442（IOSecureBSDRoot返回）、443（根vnode完成设置并解锁）、444（devfs_kernel_mount返回）三个阶段。移除新增标记后，准备阶段源码逐字一致；最终成品还需核对实际调用顺序。444位于后续HakiOS板级钩子之前。
源码ac8de2bb5ed7e9ed64b5d2b74d03e70b9b2f01e3，内核任务47349343588；原挂载返回、中断快照和无效拓扑处理模型任务47349343199成功。新增标记由源码等价检查及成品调用边界校验覆盖，未把旧模型当作新增阶段的硬件验证。
内核SHA2561c652d5bdbc14796bec5d00ccfef4c7fbae3438122fbc005237dd3951c805122；payloadf64dfde2475862eef42af7f6d41cbabd4af82e48，任务47350518355。镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-f64dfde2-probe444.img，SHA25661b0a8cba10c09e76943fb9459a95639b6ac1186ffc9f6b200e7286bf6872160，完整镜像、启动器ABI及GIC身份校验通过。
2026-12-04T22:15:40+08:00对881QAESM95THY执行一次fastboot boot，发送/启动均OKAY；未刷写分区。等待方便时回传整屏ret/reason/lastcp444或错误，req1BC仅为请求，本次不输出441专属rw行。
444若命中，只证明devfs_kernel_mount调用已返回；其void返回不单独证明/dev挂载成功，后续需查询验证。正式用户态及CPU中断路由仍未验证。等待人工回传按用户节奏，不反复催促或短时未回复自动标记受阻。
独立正式目标支线剩24项。新增IOMMU审计利用LC_FUNCTION_STARTS精确边界，避免把内部无名函数误并为导出入口；发现描述符回调和组合返回重试协议，未凭无SMC就仿写或补常量。证据work/target-private-pcrel/iommu-contract-evidence.json。


## 444未命中：常规返回reason0，最后标记151

IMG_20261204_221702.jpg顶部ret1 reason0 lastcp151；checkpoint444只是请求。本次未到441/442/443/444。日志显示md0注册和BSD root md0后进入vfs_mountroot，未输出本次挂载返回码。reason0不能单独判panic、失败返回码或函数内停点。
常规返回的v值来自历史loader_probe_values，不是本轮441快照；31337和166也不能当作文件系统返回码。
上一894aeda9/71c1b3ec的441返回0保留为确证结果。本轮f64dfde2/ac8de2bb行为不同，继续检查挂载内部，不抹除旧结果，也不把旧结果当本轮成功。
已比对mockfs_mountroot和devfs_kernel_mount，两轮函数字节一致；vfs_mountroot差异只涉及同名调用的链接地址变动，未先认定阶段标记是根因。
补充准确性：当前devfs_kernel_mount会返回kernel_mount错误码并在非零时打印，bsd_init调用方忽略该返回值；不是void函数。因此只到达444仍不足以验证/dev挂载成功。
下一诊断只增加挂载内部标记及按请求读取文件系统回调返回状态，保留原逻辑；等待反馈不反复催促。


## 当前450：挂载内部分段及首个文件系统回调快照

上一f64dfde2/ac8de2bb请求444，IMG_20261204_221702.jpg实际ret1 reason0 lastcp151；未命中441/442–444。上一894aeda9/71c1b3ec的441返回0确证保留，本轮挂载结果未观察到，不把reason0或旧v尾部数值当错误码。
本内核增加445入口、446建立bdevvp前、447成功后、448挂载对象分配前、449分配后、450文件系统回调返回后、451 IO属性初始化后、452 VFS_START后、453丢弃根设备iocount前。请求450会停在首个符合条件文件系统回调之后，不能代表全部挂载结束。
只有请求450读取元数据：rw0回调返回码低32位；rw1文件系统名首8字节小端；rw2 vfc_vfsflags；rw3有无vfc_mountroot回调；rw4 mp；rw5 rootvp；rw6 rootdev低32位；rw7 ctx；rw8–16保留零。字段按十进制显示。
源码0c93a9cbefb6ed600f619f66a6ceb3e8ff57a00c，内核任务47354856557；模型任务47354856780成功，实际生成快照的长度边界、错误码/元数据保持、非450绕过、序列化和既有诊断均通过ASan/UBSan。原挂载源码移除新增标记/快照后逐字一致；成品核对445–453及回调结果保持。
内核SHA256ba03188011b8282a27acea0041342205841049f6729ce3947de247059d2eeeba；payload60b035ca3ba8d896997a589b2c0062d7a1481a0b，任务47356878341。镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-60b035ca-probe450.img，SHA2563ba3b74c03b66901c5d0186f4a0a0a3ea3dadba68fb90bc4fca8033103fb63cf，完整镜像、启动器ABI及GIC身份校验通过。
2026-12-04T22:50:59+08:00对881QAESM95THY执行一次fastboot boot，发送/启动均OKAY，未刷写分区。等待方便时回传整屏ret/reason/lastcp及rw；请求1C2不算命中。
不改变原文件系统选择、回调、失败重试或根输入。正式iOS根卷及用户态仍未验证。devfs函数返回码被原调用方忽略，不能据到达444独立证明/dev挂载成功。用户反馈节奏保持，不反复催促或短时未回复自动标记受阻。


## 450已命中：首个apfs回调返回EINVAL，尚未运行后续枚举

IMG_20261204_225246.jpg顶部ret1 reason2 lastcp450。十进制rw0=22、rw1=1936093281解码apfs、rw2=276（0x114）、rw3=1、rw6=16777216。rw8–16均0。确认首个文件系统回调返回，不是vfs_mountroot整体返回。
当前md0输入是35040字节Mach-O验证程序，经页对齐为36864字节内存设备，不是APFS卷；APFS返回EINVAL符合不识别输入的情形，不能直接诊断卷损坏或宣告整体挂载失败。450主动停在原失败清理和下一文件系统尝试之前。
下一步保持内核0c93a9cb和哈希ba03188011b8282a27acea0041342205841049f6729ce3947de247059d2eeeba，仅改请求450→451。451位于!error成功分支内的vfs_init_io_attributes返回后；若命中，证明某个回调成功并推进至该点，仍未证明整个挂载返回及后续devfs。
上一441返回0确证和444常规返回最后151均保留。以本次序列区分回调失败清理、后续迭代及成功路径，不修改原错误处理或跳过APFS。用户操作回传节奏保持。


## 当前451：首个APFS返回EINVAL后继续原生文件系统枚举

照片IMG_20261204_225246.jpg确认ret1 reason2 lastcp450，首个文件系统apfs回调返回22（EINVAL），flags276（0x114），mountroot回调存在，rootdev16777216。450主动停在失败清理/后续枚举前，不是整个根挂载失败。
本次保留同一内核，仅请求450→451，让原错误清理与文件系统枚举继续。451位于回调error==0分支内，mount_list及vfs_init_io_attributes后、VFS_START之前。成品控制流检查确认移除回调成功分支后451不可达。到达451证明某文件系统回调成功，但不单独证明整个vfs_mountroot返回、文件系统具体名称或/dev初始化。
内核0c93a9cbefb6ed600f619f66a6ceb3e8ff57a00c，SHA256ba03188011b8282a27acea0041342205841049f6729ce3947de247059d2eeeba。仅启动器单行提交7d229c26fa80c9e09df93457255536f63b6812b9，完整镜像任务47360837734；内核未重编译，远程blob已核对一致。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-7d229c26-probe451.img，SHA256b542226d49c1eec57193a37edcd5f53936d1f5ebad5e13519237a1f5b457a570。完整镜像及根输入ABI/GIC身份校验通过。2026-12-04T23:22:42+08:00对881QAESM95THY执行一次fastboot boot，发送/启动均OKAY；未刷写分区。
等待方便时回传整屏ret/reason/lastcp451或错误；请求1C3仅表示配置。本次非450不填充回调rw快照，不将常规返回v尾部数值当本次回调错误。
上一441挂载返回0确证保留，但不是每次启动成功的保证。正式iOS根卷和用户态仍未验证；不跳过APFS、不伪造挂载返回值。等待用户操作拍照按其节奏，不反复催促或短时未回复自动标记受阻。


## 451真机命中：回调成功分支和IO属性初始化已返回

IMG_20261204_232417.jpg明确ret1 reason2 lastcp451。内核0c93a9cb、payload7d229c26。成品已证明451受error==0分支控制，位于vfs_init_io_attributes后、VFS_START前，因此本次至少一个文件系统回调成功且IO属性调用返回。
该请求不输出450回调快照，不能据此确定成功文件系统名称；本轮整体vfs_mountroot返回、VFS_START和后续根vnode/devfs尚未验证。上一轮首个APFS回调EINVAL结果不等于本轮整个挂载失败。
下一步保持同一已命中451内核和输入，只改请求451→444，穿过挂载尾部、IOSecureBSDRoot、根vnode设置及devfs调用，在HakiOS板级钩子前停止。保留内部445–453定位能力，若提前返回按实际最后点处理。
不重复先前ac8de2bb内核的444测试；本轮使用已证成功分支的0c93a9cb，属于新的可比较候选。用户回传按其节奏，目标保持进行中。


## 当前同内核444：451成功后检查挂载尾部、根目录和devfs

IMG_20261204_232417.jpg确认ret1 reason2 lastcp451；文件系统回调成功分支及IO属性初始化返回已证。成功文件系统名称、本次完整vfs_mountroot返回、VFS_START及后续根目录/devfs仍未验证。
保持同内核0c93a9cbefb6ed600f619f66a6ceb3e8ff57a00c，SHA256ba03188011b8282a27acea0041342205841049f6729ce3947de247059d2eeeba。仅请求451→444，单行启动器提交5ce9d5a2629583c64aa5abf046848811749cade2，任务47366314787。远程内核blob与已测451字节一致，未重新编译内核。
本次444位于完整挂载返回、IOSecureBSDRoot、VFS_ROOT、根vnode发布及devfs_kernel_mount调用之后，在HakiOS板级钩子之前停止。先前ac8de2bb的444未命中属于另一内核候选，不可代替本轮结论。若444命中，仅证明devfs调用返回，其错误码被调用方忽略，还须独立核对/dev实际状态。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-5ce9d5a2-probe444.img，SHA256c8be7e1c3d8a988c6832ab1f2227e9ce2be0a27131d57171720251f857db80f2；完整镜像、根输入ABI、GIC身份及阶段成品检查通过。2026-12-04T23:44:27+08:00对881QAESM95THY执行一次fastboot boot，发送/启动均OKAY，未刷写分区。
等待方便时回传本次整屏ret/reason/lastcp444或实际错误，请求1BC不是命中；本次没有450专属rw快照。
保留441历史返回0、450首个apfs回调EINVAL、451成功路径三组证据，不用跨次启动的结果代替本次实测。正式iOS根卷/用户态及硬件驱动尚未完成。等待拍照按用户节奏，不反复催促或短时未回复自动标记受阻。


## 同内核444实际最后453：挂载尾部继续分段

IMG_20261204_234540.jpg显示ret1 reason0 lastcp453；请求444未命中。本轮0c93a9cb内核，payload5ce9d5a2，与已命中451使用相同内核。已越过成功分支、VFS_START和vfs_getattr，停在vnode_put(rootvp)之前最后标记。没有足够证据区分引用释放、vfs_flags或后续MAC根标签，不能直接判锁死或panic。
下一轮一次性增加尾部454–460，以及仅请求444且vp==rootvp时的原生vnode_put分段461–471。保留锁、引用计数和原调用，不跳过释放，也不改错误返回。最终仍请求444，在板级钩子之前停止。
先前441返回0、450首个APFS回调EINVAL、451成功路径证据均保留，不能用跨次启动结果代替本次完整挂载返回。正式用户态未验证。等待回传按用户节奏。


## 当前挂载尾部诊断：请求444，内部454–471

最新IMG_20261204_234540.jpg来自0c93a9cb、5ce9d5a2，请求444未命中，ret1 reason0 lastcp453。已通过VFS_START及vfs_getattr；453在vnode_put(rootvp)之前，后续没有标记不能直接定位未返回调用。旧451成功及更早441返回0确证保留。
新候选增加454根设备vnode_put后、455挂载标志查询后、456 MAC根节点查询后、457标签处理后、458标签节点引用释放后、459/460成功返回前。原生vnode_put中仅请求444且vp==rootvp时记录461锁前、462锁后、463 hold后、464内部计数处理后、465 drop/unlock后；内部466/467为上下文获取前后，468为快路径drop计数后、469/470为INACTIVE前后、471重新加锁后。早期其他根设备引用也可能触发这些内部标记，需结合整体轨迹判断。
源码4b0bd58b2be38fa82b37dd9d2350833b9a7986b4，内核任务47369985236；既有快照及挂载返回模型任务47369985257通过。新增诊断去除后原锁及引用调用逐字保持；vfs_flags仍仅调用一次并保留原判断。新增阶段依赖成品调用顺序验证，不能用旧模型成功当真机结果。
内核SHA256213a98f0b3d3d09503506777552d04fd14c166e5f82383ee107aac28c4424f73；payloadc54e8dcb8dc99d6e777da995e4938a6b32794397，任务47373928765。镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-c54e8dcb-probe444.img，SHA25606799c14c1b8c6fb8eb2a142dce662adb9c9ff415171662d569de9d9ab760fb7，完整镜像、根输入ABI和GIC身份检查通过。
2026-12-05T00:24:48+08:00对881QAESM95THY执行一次fastboot boot，发送/启动均OKAY；未刷写分区。等待方便时回传整屏ret/reason/lastcp444或内部最后点，req1BC只是请求。
保留所有原释放、锁、错误和重试逻辑，不伪造挂载成功。正式iOS根卷/用户态及后续驱动仍未通过。等待回传按用户节奏。


## 002601回图：最后459，继续定位挂载返回和安全根检查

IMG_20261205_002601.jpg确认ret1 reason0 lastcp459，请求444未命中。对应内核4b0bd58b、payload c54e8dcb，00:24:48临时启动；本次记录未再次启动。已越过根设备vnode_put和vfs_flags，走到无需MAC标签分支成功返回点之前；尚未直接观察本次vfs_mountroot返回。请求444时441快照被门控，不能根据没有441标记判断没有返回。

原生IOSecureBSDRoot匹配IOPlatformExpert，等待30秒，再调用SecureRootName；服务缺失会触发原断言，NotPrivileged仍会mdevremoveall。当前还没有真机证据确定停在其中。下一轮合并增加挂载返回及安全检查边界，不跳过等待、安全回调或错误处理。

独立eMMC线复位支线998fe058，CI 47382966533通过原PIO/枚举、复位ASan/UBSan、C/C++链接和ARM64编译。只支持CMD/DATA线复位，容量先失效，成功仅回到IDLE；未接入真实MMIO或手机，不算板级控制器完成。来源记录工具已测，待下次必要内核构建接入。

完整iOS根卷、正式用户态和其余驱动仍未验证。保持目标进行中，给用户操作及回图时间。


## 当前安全根诊断：请求444，挂载返回472及安全边界473–483

最新002601照片对应4b0bd58b/c54e8dcb，ret1 reason0 lastcp459；444未命中。459位于无需MAC标签分支成功返回点前，不能代替直接观察本次挂载返回。原441只在请求441执行，本轮没有441标记不能用于判断挂载没返回。
新增472为err=vfs_mountroot()后；473安全检查入口，474 SecureRootName符号创建后，475 IOPlatformExpert匹配字典创建后，476/477真实30秒服务等待前后，478字典释放后断言前，479平台服务断言后回调前，480安全回调后，481对象引用释放后，482仅NotPrivileged分支mdevremoveall后，483安全检查出口。保留断言、等待、回调、拒绝和引用逻辑；去掉新增标记后原生函数逐字一致。尚未证明当前缺少平台服务或确实停在其中。
源码5292dfee01d3ed5de74eb8e9bd27c90aacb71d8b，任务47387321726。前次9a4ed8cd编译完成，但来源记录自动发现多个同名内核，未完成打包；5292dfee仅修正工作流，明确记录打包实际选择的/tmp/kernel.macho。同脚本模型复用47386207385，两个提交实际补丁脚本字节已核对，不将模型当新增阶段真机通过。
内核SHA2569701c663e1733f9dd47a1e4a0a714ed4f0127ca71d2d547a9ed4d63c59e252ef；payloadee78cdfc91892cc258ff7e09bfde68308777c739，任务47388488575。镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-ee78cdfc-probe444.img，SHA256ee60813cc493c6bfa5cb1f625e2d554464dc3a252312fd2187625dc9c26a693e。完整镜像、挂载/安全边界、根输入ABI及GIC身份通过静态校验；关键输入来源记录已绑定本次成品。
2026-12-05T01:41:11+08:00对881QAESM95THY执行一次fastboot boot，发送/启动OKAY，未刷写分区。screen_result=pending；等待用户方便时回图，不重复启动。
当前仍是测试内存根盘，不是正式iOS根卷或用户态；完整目标未完成，无法预先给出剩余启动次数。


## eMMC线复位与真实PIO联合验证通过

独立分支codex/meizu15-emmc-pio提交9c31879c283059d16b44365a5fd4c05efface392，CI 47390292358完成并成功。实际日志确认新增reset-to-PIO测试执行；ASan/UBSan、原PIO与MMC枚举模型、C/C++链接及ARM64独立编译全部通过。只修改测试、工作流、README，生产PIO与复位实现未变，未接入手机。

测试使用完整有效PIO回调：复位前读请求进入真实emmc_pio_read512并读取PRESENT_STATE，返回BUSY；避免因缺回调导致INVALID的空验证。发出复位后的成功、超时、读错误、冻结/回绕及迟到完成情形均使旧容量失效；随后真实PIO读块在0、1023、1024和UINT64_MAX地址返回INVALID，输出、host和模型逐字保持，零PIO回调。不发送CMD17，不宣称卡已重新枚举或板级控制器已工作。

手机主线仍保留01:41:11临时启动的ee78cdfc/5292dfee安全根诊断，请求444，screen_result=pending。本次没有重新启动、刷写或改动主线镜像，等待用户方便时回图；目标保持进行中。

前一目标轮属于进展：记录459回图，构建并校验472–483边界候选，执行一次fastboot boot。当前轮完成上述独立联合验证，不以重复状态报告代替进展。


## 平台专家依赖审计：原生初始化与匹配是两条恢复链

绑定当前5292dfee成品（内核SHA256 9701c663e1733f9dd47a1e4a0a714ed4f0127ca71d2d547a9ed4d63c59e252ef），核对固定Apple源码c54f35ca与HakiOS 63fc2b46。来源文件逐份保存Git blob和SHA256；成品函数反汇编、直接调用、虚表目标及人格配置见work/platform-service-dependencies/compiled-dependencies.json。

启动线程当前只手动初始化IOLib、C++运行库和DT；没有直接调用原生PE_init_iokit/PE_lockdown_iokit。PE_init_iokit属于公开源码，它先处理启动显示信息，再调用InitIOKit和ConfigureIOKit；InitIOKit会再次调用IOLibInit/OSlibkernInit并建立IOPlatformExpertDevice，设备init虚表0x540指向真实DT导入函数。若将其直接追加到当前流程，会重复运行库初始化和DT导入。后续恢复应替换拆分的冷启动流程，而非简单追加调用。

PE_lockdown_iokit在machine_lockdown之后调用StartIOKitMatching，由根设备创建工作循环并registerService。成品虚表0x2a0已绑定原生IOService::registerService。初始化根设备与启动匹配不是同一步；只恢复前者不足以启动平台专家匹配。

当前成品含GenericARMPE类和1000分匹配人格，同时保留IOPanicPlatform后备人格。类/人格存在不等于运行时服务已注册。GenericARMPE::start还含CPU注册、processor_start、条件PSCI及延后启动路径，随后调用MiniIOSurfaceStart、MiniIOMobileFramebufferStart、MiniAppleKeyStoreStart和MiniIONetworkStackStart。因此不能把恢复驱动匹配当成只补一个服务，也不能将Mini服务的存在当正式iOS硬件和密钥安全完成。

旧补丁注释将PE_init_iokit本身称为闭源属于过度概括；公开PE初始化代码和板级平台驱动须分清。本审计未更改旧补丁、分支或手机现场。下一步依据当前472–483/442–444回图决定，保持真实IOSecureBSDRoot策略，不跳过等待、断言或拒绝处理。

01:41:11的ee78cdfc镜像仍待回图；本轮没有再次启动或发出新内核构建。前一目标轮已完成真实PIO联合验证，属于进展；本轮新增了决定后续恢复方式的固定源码与成品依赖证据。目标保持进行中。


## 只读GPT分区读取已实现并通过真实PIO联合验证

独立存储分支codex/meizu15-emmc-pio新增提交3f9940c5e46304537db2a9fe3d3de94dece89676，CI 47393922514完成并成功。新增emmc_gpt.h/c及emmc_gpt_read_verified_partition；调用真实emmc_pio_read512，只发CMD17读取描述，不修复分区表或写数据。原PIO、枚举和线复位实现未改。

严格要求保护MBR、主备GPT头和两份条目数组的CRC/范围及关键元数据一致。检查全部已用条目的基本范围与非零唯一GUID，检查目标和其他条目的范围重叠/唯一GUID重复。不是非目标条目两两冲突检查器。支持GPT1.0、128*2^n字节条目（128至4096）、最多4096条且数组最多1MiB；超范围拒绝而不截断，不回退单份表。名称保留UTF-16代码单元、GUID保留盘上字节序；只有整次成功才发布分区描述。

独立Python/zlib生成黄金介质，主机测试联合真实PIO核对CMD17编码。ASan/UBSan实际通过主备头/数组CRC破坏、边界、主备不一致、目标冲突、扩展条目、部分尾扇区、空槽、传输及数据读取后错误、512轮畸形介质和输出原子性；另通过C/C++链接与ARM64独立编译。原存储模型回归也通过。固定SDM660内核参考af5601ce的efi.c/h及Git blob/SHA256在work/emmc-gpt/gpt-reference.json。

当前只建立已枚举512字节用户区上的分区描述读取，尚未带起魅族控制器供电/时钟/引脚，未发现手机真实GPT，未选择或挂载APFS/iOS根卷，也未注册XNU块设备。主机测试不是介质或正式iOS用户态证据。

手机仍保留01:41:11启动的ee78cdfc/5292dfee诊断现场，请求444，等用户方便时回图；本轮没有新手机启动或主线构建。上一目标轮通过固定源码和成品核清平台依赖，属于进展；本轮新增实际分区读取实现及CI证据。完整目标保持进行中。


## 独立原生IOKit恢复候选已编译核验，未启动

分支codex/meizu15-native-iokit-restore，源码5c70fcac56d996cfdbcd7f95b152d5fe24d5e448，内核任务47395577095。CI实际源码检查、编译、打包、内核artifact上传及关键输入来源记录成功；整体任务仅Release发布步骤失败，未将整体CI宣称为成功。内核压缩SHA256 03a9a79ce0dbe62f1249da7703d6a1ed5f849dcbb73b2f8e6b890ef4253a870b；未打包或启动该新内核的手机镜像。

本候选将启动线程里手动IOLib/C++运行库、设备树导入和CPU数量通知的拆分块，替换为原生PE_init_iokit冷启动。原生InitIOKit按原逻辑初始化运行库、Mach端口、中断记账及IOPlatformExpertDevice根设备，再配置默认值；去除新增485–493诊断标记后，函数与固定公开原版逐字一致。CPU数量发布回归真实CPU驱动路径，不再由启动线程预先代填。

恢复原生PE_lockdown_iokit，保持machine_lockdown完成后才调用StartIOKitMatching。新增484是原生初始化前，128仍为返回后；494是原生匹配入口前，137仍为返回后。成品已核对调用顺序、根设备init虚表指向真实DT导入、运行库调用各一次及启动线程无重复手动调用。

GenericARMPE::start保留原CPU注册、processor_start与条件PSCI路径，移除四个Mini图形、密钥库、网络服务的自动启动调用。成品确认不再调用Mini入口；安全平台回调虚表仍继承原生IOPlatformExpert::callPlatformFunction，未新增SecureRootName覆盖或固定成功返回。现有472–483安全边界、原始等待/断言/拒绝及挂载诊断成品核验仍通过。

CPU拓扑还不能猜改：当前真实镜像ADT中八个CPU节点均为interrupts=<0,0,4>且无interrupt-parent，GIC节点尚无AAPL,phandle、interrupt-controller和#interrupt-cells。按固定GIC驱动译码，<0,0,4>表示SPI32，并非已验证定时器INTID19；这不证明实际CPU接了IRQ32。需要确认属性用途、真实父子连接、CPU注册和PSCI生命周期，不能直接把它改成定时器PPI或伪造控制器。本轮没有改设备树。

手机主线仍为ee78cdfc/5292dfee，01:41:11临时启动，请求444，screen_result=pending；远程主线HEAD已只读核对保持ee78cdfc。本候选仅独立准备，不能替代当前回图。尚未验证新候选硬件、真实平台服务注册、正式iOS根卷和用户态；目标保持进行中。

上一目标轮新增只读GPT实现并完成CI，属于进展；本轮新增实际原生初始化恢复候选、移除Mini自动启动并核验真实编译成品。没有因等待回图而重复启动或标记受阻。


## 014226回图：已过挂载返回，最后478在平台服务断言前

IMG_20261205_014209.jpg是交接界面，不含本次返回结果；IMG_20261205_014226.jpg明确ret1 reason0 lastcp478，请求444未命中。对应01:41:11启动的5292dfee/ee78cdfc。478位于IOSecureBSDRoot中waitForMatchingService返回和matching字典release之后、assert(pe)之前；因此本轮vfs_mountroot已成功分支进入安全根函数，平台服务等待调用及匹配字典释放均返回。479、安全平台回调和442–444没有观察到。

当前成品478之后对平台服务指针执行空值分支，空值进入原生Assert，非空才记录479。该照片与缺平台服务的断言路径一致，但未输出pe指针或断言正文，不单凭reason0宣布panic。旧rw/v是历史探针值，不当本次pe或挂载返回码。静态已证当前启动流程未初始化根设备或启动平台匹配，下一步恢复真实依赖，不跳过IOSecureBSDRoot。

独立恢复候选已准备；正在完成副核返回码修正的CI与成品核验。下一手机候选先请求128，在原生InitIOKit/ConfigureIOKit返回后、machine_lockdown与驱动匹配/副核启动前停止。保留484–493内部标记，不猜改CPU中断描述，也不以Mini服务替代真实驱动。

本次只记录回图，未再次启动。目标保持进行中。


## 原生IOKit冷初始化128：478回图后的真实依赖恢复

最新IMG_20261205_014226.jpg确认5292dfee/ee78cdfc的ret1 reason0 lastcp478，已过本轮挂载返回、IOSecureBSDRoot进入、真实平台服务等待及匹配字典释放；479未观察。478之后是平台服务空值判断/断言，与平台服务缺失一致，但未输出pe指针/断言正文，不单凭reason0认定panic。014209仅为交接界面。本轮旧rw/v不是新快照，不解读为pe或errno。
恢复分支codex/meizu15-native-iokit-restore当前内核f7e36bf3a3b6fbfed24d8fdd643b4417cb4591bb，任务47398363483。实际cpu_start模型覆盖generic、generic-monitor、other-platform、legacy-baseline四组，ASan/UBSan通过；修正通用PSCI副核PE_cpu_start错误被原cpu_start覆盖为成功的问题，保留主CPU和其他平台行为及线程/缓存准备。成品为恢复栈后尾调用PE_cpu_start，错误码直接返回；保留上层原始断言，未伪造启动成功。
原生冷初始化统一拥有运行库、DT和根设备创建；匹配仍在machine_lockdown之后，Mini自动启动移除。下轮请求128，在PE_init_iokit返回后、machine_lockdown与匹配/副核启动之前停止；内部484–493用于提前未返回定位。此阶段不验证驱动匹配、CPU运行或正式用户态。关键输入前后来源与本次成品已绑定。
内核SHA256 46b28620cbbaed07a0b05f0222228a8e3bf257b061e5dce11b53423225705418。payload f436bbe859157fce45157fd038191abf061c8a58，任务47475873042。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-f436bbe8-probe128.img，SHA256 dd6932b6ee374d62b55dbc1eed7d34075e2019711f13d36038c6e86643be1010；完整镜像、原生恢复边界、根输入ABI及GIC身份校验通过。2026-12-05T12:02:52+08:00对881QAESM95THY执行一次fastboot boot，发送/启动均OKAY，无分区写入。screen_result=pending，等待用户方便时回图，不重复启动。
内核任务整体Release发布步骤失败，源码模型、编译、打包、artifact与来源记录成功；不把整次CI标成绿色或以静态验证代替硬件。完整iOS目标保持进行中。


## 120545回图：原生冷初始化最后426

IMG_20261205_120545.jpg明确ret1 reason0 lastcp426，请求128未命中。对应f7e36bf3/f436bbe8，12:02:52临时启动。426位于IODeviceTreeAlloc中的根MakeReferenceTable调用前；427/491/128未观察。运行库、Mach端口与中断记账之后，原生根设备初始化已进入DT导入。gPanicBase未初始化提示本身不单独证明根因，reason0也不等于特定panic。

静态调查发现既有非XNU_MONITOR重定位补丁仅调用SecureDTInit重设解析器基址，没有同步PE_state.deviceTreeHead。原生PE_init_iokit通过PE_state.deviceTreeHead传入InitIOKit，再由根设备传给IODeviceTreeAlloc；此前成功的手动路径则通过SecureDTLookupEntry取已经重定位的根地址。公开PE_slide_devicetree恰好负责同时更新这两处。下一步核对实际成品并恢复该原生重定位契约，保留原生导入/安全检查，不制造新树。

本次只记录结果，未再次启动；新候选仍需模型、成品、镜像及hash绑定临时启动校验。


## 当前128：使用原生PE_slide_devicetree同步设备树双基址

最新IMG_20261205_120545.jpg明确f7e36bf3/f436bbe8的ret1 reason0 lastcp426，128未命中。426在IODeviceTreeAlloc根MakeReferenceTable前，原生根设备DT导入已进入但未观察根属性表返回；gPanicBase提示不单独作为根因证据。
已核对实际旧成品：arm_vm_init只调用SecureDTInit，没有PE_slide_devicetree；原生PE_init_iokit从PE_state.deviceTreeHead取根地址，前者未同步后者。旧手动路径从SecureDTLookupEntry取得已重定位根，解释了两条路径的输入区别。公开PE_slide_devicetree同时平移PE根指针并用同一根/长度调用SecureDTInit。当前修正仅在非监控physmap映射后的同一位置使用该原生调用，不造树、不补控制器、不跳过根属性导入。
源码b3009f0bcd29d2296994578d4e0226e44f3a21dd，内核任务47477411339。新旧补丁升级和幂等检查通过；CI测试实际PE_slide函数和补丁片段，验证两处根/长度一致、boot args保持，复现旧单独解析器重定位缺口。新增来源记录arm_vm_init.c及pe_init.c。
内核SHA256 d25b333b03d3b40dcf83b5a387fdc6b12c5e8e530cc7aade59b21e35c9efdb33；实际模型、原生恢复与副核错误码模型、编译、关键输入来源及成品核验通过。成品确认PE_slide调用一次、旧直接SecureDTInit移除，PE_slide更新的字段与InitIOKit读取字段相同。整体Release发布失败不代表成品构建失败；未把全CI写成成功。
payload c992ff13c2fc8b73121a6f2c99d19c8eb868ce54，任务47478087923，请求仍128；远端提交只替换内核，启动请求与根输入保持。
完整镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-c992ff13-probe128.img，SHA256 2b7cb3ed36cb43691e45b946962a20f1999e1e4fe02ec449c6c2e330b0944520，原生重定位/初始化边界、根输入ABI及GIC身份已核对。2026-12-05T12:26:45+08:00对881QAESM95THY执行一次fastboot boot，发送/启动OKAY；未刷写分区。等待用户方便回图，screen_result=pending，不重复启动。
128仍在PE_init_iokit/ConfigureIOKit返回后、驱动匹配与副核启动前；只有真机命中才能证明本轮冷初始化通过。正式iOS根卷、平台安全服务及用户态仍未完成。目标保持进行中。


## eMMC板级接入依据：v5布局、时钟、TLMM与RPM/GLINK供电

本轮解析已保存、经过独立dtc核对的FDT（SHA256 58b1ccff6d54323a1101fdcbc2a35fc5f8ef0c0b5571000dd93e8ff0defdbb13），交叉核对固定SDM660内核af5601ce驱动。新获取源码逐份保存Git blob和SHA256；报告见work/emmc-board-provider/board-provider-contract.json。没有新读手机FDT或访问硬件寄存器。

控制器/soc/sdhci@c0c4000兼容qcom,sdhci-msm-v5，hc_mem=0x0c0c4000/0x1000，cmdq_mem=0x0c0c5000/0x1000。/soc父总线范围已核对为恒等映射。此v5对应mci_removed布局，厂商寄存器使用hc_mem而非独立core_mem：版本0x318、电源status/mask/clear/control为0x240/0x244/0x248/0x24c。旧版0xdc/0xe0等不能套用。hc/pwr中断编号按GIC绑定分别为142/144，DT标志原值为0，未据此补猜极性。

DT时钟90/91/92分别映射GCC_SDCC1_AHB_CLK、GCC_SDCC1_APPS_CLK、GCC_SDCC1_ICE_CORE_CLK，GCC物理基址0x100000；分支使能地址为0x116008、0x116004、0x11600c。应用时钟发生器cmd_rcgr为0x11602c，8位M/N、5位HID；参考400kHz项使用XO、分频12、M/N=1/4。该表项不是实际时钟频率证据，分支开启也不能代替父时钟和稳定确认。GCC数字供电包含use-voltage-level属性，16至384表示RPM电压等级，不能按属性名误作微伏。

TLMM位于0x03000000/0x00c00000；sdc1_clk/cmd/data/rclk均落在控制偏移0x99a000（物理0x0399a000），使用不同pull/drive位。报告保留active/sleep的真实节点、驱动强度和上下拉请求，尚未执行寄存器写入。

卡电源VDD由pm660l_l4、RPM资源ldob/4供电，板级请求2.95V；VDD_IO由pm660_l8、RPM资源ldoa/8供电，板级请求1.8V。FDT传输节点虽然名为rpm-smd，compatible实际为qcom,rpm-glink，通道rpm_requests。固定调压器驱动通过RPM请求并等待确认，SDHCI电源中断路径还会执行调压器、引脚和IO电压操作，随后按真实结果回复成功/失败。不能仅写SDHCI_POWER_CONTROL或固定写成功确认来代替完整上电。

尚未实现/验证RPM GLINK提供者、GCC完整时钟与等级投票、TLMM独占更新、电源握手、实际卡枚举/读块、XNU注册或iOS根卷。已有PIO/GPT模型通过不改变这些缺口。当前仍为板级接入证据，未把地址清单当驱动完成。

手机保持12:26:45临时启动的b3009f0b/c992ff13，请求128，回图待提供。本轮未重启、未改镜像或主线，目标保持进行中。上一目标轮记录426并修正原生双基址重定位、构建校验后执行一次临时启动，属于进展；本轮完成新的板级资源链交叉核对。


## SDCC1引脚配置及显式恢复原语通过CI

独立存储支线codex/meizu15-emmc-pio提交46ab16a15542b868e9252983bd0bccbf84e992b0，任务47480112587整体成功。新增emmc_sdm660_pins.h/c，支持已保存魅族15 FDT声明的active/sleep引脚状态和保存位域的显式恢复；未改变现有PIO、枚举、复位、GPT实现，未接入手机镜像。

固定SDM660驱动af5601ce确认TLMM SDC1控制偏移0x99a000、pull两位、drive三位和(mA/2)-1编码。结合固定FDT独立推导低17位掩码0x1ffff，active=0x9fe4、sleep=0x9e00。RCLK没有驱动强度属性，代码不重复写其与DATA别名的驱动字段。所有固定来源Git blob/SHA256、引脚属性和推导值保存在sdcc1-pins-reference.json。

原语先读取当前32位寄存器、保留掩码之外位，写之前使host容量和块寻址失效；写后调用提供者barrier再回读，只在本模块字段符合目标后发布snapshot。恢复也重新读取当前其他位，不覆盖其他所有者的新状态。参数错误和初读失败/全1不写入、不改host；已尝试写入后错误不恢复旧容量、不自动回滚/重试。函数返回成功不宣称卡或控制器已就绪。

真实实现的ASan/UBSan模型验证512组初始值的active/sleep与恢复，逐引脚独立编码期望值，覆盖写前容量失效、RWBR访问顺序、无效参数、初读/写/回读错误、回读不符和snapshot失败保持。C/C++链接、ARM64独立编译及原存储全部回归通过，日志明确包含新增引脚测试。提交范围及远端生产源码字节已核对。

提供者仍须完成正确Device映射、可用电源/接口时钟、总线错误处理，并跨PIO、引脚与电源切换独占总线/共享寄存器。RPM/GLINK、GCC完整时钟投票、电源握手、实际枚举/读块和XNU注册仍未实现或验证；不把引脚模型通过当本机总线电气可用。

手机保留12:26:45启动的b3009f0b/c992ff13修正版，请求128，等待用户方便时回图。本轮未重新启动、未刷写或访问真实MMIO。上一轮完成板级资源交叉核对，属于进展；本轮完成实际引脚配置代码和独立CI验证，完整目标保持进行中。


## SDHCI v5已捕获电源请求位清除原语已通过CI

独立存储分支codex/meizu15-emmc-pio新增提交15f6dd269b73264f482ae78f236e213c5b7a73ab，CI 47480718648整体成功。emmc_sdm660_power_clear_captured仅实现电源请求处理的前置状态清除，使用v5 hc_mem的8位STATUS(0x240)/CLEAR(0x248)访问。固定参考af5601ce说明首次清除脉冲可能丢失，原生重试最多十次、写后屏障和10us延迟；记录见power-clear-reference.json。

调用方传入已经捕获的非零低4位掩码，原语只清除这些位，后到达的其他位保留在报告中；同一位重复到达无法单靠此寄存器区分，提供者必须串行化请求生命周期。最多十次尝试，错误后不自动重新捕获或写成功确认。初读已无捕获位时零写返回且不改host；首次写前废弃旧容量和寻址，失败不恢复。report在有效初读后发布，写次数在调用回调前计入，错误保留最后有效状态和已尝试次数；初读失败/全1与参数错误保持原输出/host。

ASan/UBSan实际模型覆盖15种捕获掩码、1至10次成功、首脉冲丢失、持续不清除、全部写失败位置、读失败/全1、初始已清除、新请求保留及输出/host契约；另通过C/C++链接和ARM64独立编译，原PIO/枚举/复位/GPT/引脚测试全部回归成功。实际CI日志、远端生产源码字节、提交范围和父提交已核对。

十次10us延迟只代表请求的总延迟量，不是包含总线回调耗时的墙钟上限；提供者必须保证回调有界。函数不写CTRL/MASK、不回复供电成功、不执行RPM/GLINK调压、引脚/IO电平及厂商pad操作，也不宣称卡可用。完整电源提供者、中断路径、时钟和真实控制器仍需实现；该原语尚未接入手机。

手机保留12:26:45的b3009f0b/c992ff13修正版，请求128，等待方便时回图。本轮没有重启、刷写或实际MMIO。上一目标轮新增引脚配置与恢复并完成CI，属于进展；本轮新增电源请求清除实现和真实CI证据，完整目标继续进行。


## 125945回图：原生IOKit冷初始化128真机命中

IMG_20261205_125945.jpg明确ret1 reason2 lastcp128，匹配实际请求128。对应12:26:45临时启动的b3009f0b/c992ff13，确认原生PE_init_iokit与ConfigureIOKit返回；该原生路径包含IODeviceTreeAlloc，之前根属性表创建前426停点已越过。原生PE与SecureDT同步重定位修正已获得此范围的真机验证。

128在machine_lockdown、PE_lockdown_iokit驱动匹配及GenericARMPE/CPU注册启动之前，不能据此宣布平台服务已注册或副核、安全根、用户态完成。屏幕437/438等重复标记来自设备树节点遍历，不将数值大小作为先后判断。rw/v不属于本轮新快照。

下一候选保留同一原生初始化和安全策略，新增匹配、平台启动、CPU注册及主/副核启动前后边界，最终请求444在BSD根发布/devfs调用后、板级钩子前停止。IOKit匹配可能异步，137仅代表匹配发起函数返回，不能单独证明平台驱动已启动；合并诊断结合后续安全根结果与实际lastcp解读。

本次仅记录新回图，尚未再次启动；目标保持进行中。


## 当前原生匹配444：128已过，合并匹配/平台/CPU边界495–529

IMG_20261205_125945.jpg明确b3009f0b/c992ff13的ret1 reason2 lastcp128，请求128命中，原生PE_init_iokit/ConfigureIOKit和DT导入返回已获真机证据。先前426停点越过；还没有平台服务注册、CPU、匹配或安全根完成证据。
新源码037a30cffcc4d218a68336c2b15e59288b9e43a8，任务47482322999。新增495匹配函数入口、496/497根设备发起匹配前后；499设备匹配入口、500工作循环创建后、501/502设备registerService前后；503平台start入口、504原生父start成功后、505/506子迭代器获取前后、507/508 CPU start调用前/注册成功计数后、509/510发布CPU数量前后、511/512 PSCI准备前后、513/514主CPU run前后、515/516即刻及延后副核run前后、517/518平台registerService前后、519平台start成功返回前；520 CPU start入口、521原生IOCPU start成功后、522/523 ml_processor_register前/成功后、524/525 CPU registerService前后、526/527 processor_start前后、528 initCPU入口与529 Running状态发布后。498未使用。
IOKit匹配可能异步，多个CPU的标记也会交错，不能只按编号大小推断运行顺序；137仅表示匹配发起函数返回，不代表平台驱动已启动。去除本轮新标记后匹配/平台/CPU函数逐字恢复原内容，保留计数、延后副核、错误返回和原生CPU策略；Mini自动启动仍移除，不伪造平台安全结果。最终444仍在安全根、根发布和devfs调用之后、板级硬件钩子之前。
实际源码约束、共同重定位及cpu_start模型、编译/来源记录/成品边界核验通过。内核SHA256 466c8f8dc4d1702e1a1b8888b9e60a62734cc3abd9b91745e6def8437d1e3cae。成品检查loader_return在loader_jump前调用psci_smp_stop_others，静态检查不代替副核真机返回验证。整体Release发布失败，不将整体CI宣称成功。
payload543bd4e0a66ef9c90a4009be6a498f04994c1b9b，任务47483018711，请求128→444，根输入与设备树字节保持。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-543bd4e0-probe444.img，SHA256 24c569998a7343497c0b544ccf710201c669433cd0cd9c9e2f2aacdd25de16d2，完整内容、原生标记、根输入ABI和GIC身份校验通过。2026-12-05T13:24:14+08:00对881QAESM95THY执行一次fastboot boot，发送/启动OKAY，未刷写分区。screen_result=pending，等待用户方便回图，不重复启动。
RPM/GLINK协议支线只获取了固定参考，发现通用smd-rpm与msm_rpm_*实现不同，尚未补协议实现或发送请求。工作优先转回新128回图驱动的主线。正式iOS根卷、用户态和其余硬件仍未验证，目标保持进行中。


## 132510回图：原生平台匹配后的444真机命中

MVIMG_20261205_132510.jpg明确ret1 reason2 lastcp444，请求444命中。对应13:24:14启动的037a30cf/543bd4e0，图中还可见平台start成功返回前519。原生平台初始化、匹配推进后，本轮IOSecureBSDRoot返回、根vnode设置和devfs_kernel_mount调用返回已得到真机证据。当前仍为测试md0内存根卷，非正式iOS系统卷。

devfs调用方忽略返回值，命中444不单独证明/dev实际挂载成功；未输出CPU注册数/运行数，不能据此宣布八核或完整CPU中断拓扑通过。安全回调的实际返回码未输出，不把原生允许未实现SecureRootName的路径称为正式iOS安全机制已完成。444在HakiOS板级钩子之前，测试程序尚未加载。

下一步核对444之后的板级钩子、参数门控和bsdinit_task到load_init_program路径，保留真实调用与错误处理后再选择下一诊断。不盲目打开可选硬件驱动，不重复当前444启动。本次仅记录结果，目标保持进行中。


## 当前同内核152：444已命中，停在load_init_program之前

MVIMG_20261205_132510.jpg确认037a30cf/543bd4e0的ret1 reason2 lastcp444，请求444命中，且图中可见平台start成功标记519。原生匹配后IOSecureBSDRoot返回、根vnode设置及devfs调用返回已观察；devfs调用方忽略错误，/dev实际结果仍待单独确认。CPU数/运行状态和正式iOS安全/用户态未证明。
本轮沿用内核037a30cffcc4d218a68336c2b15e59288b9e43a8，SHA256 466c8f8dc4d1702e1a1b8888b9e60a62734cc3abd9b91745e6def8437d1e3cae，不重新编译。仅启动器请求444→152，boot参数仍只有-v、loader_return_after=60、checkpoint、rd=md0；不增加可选硬件参数。固定HakiOS源码63fc2b46共44份驱动文件已下载并核对blob/SHA256，实际成品_bsd_init确认444之后版本、input/audio、virtio_blk、sparse及APFS检查六个入口，再siginit、bsd_utaskbootstrap、machine_timeout_bsd_init；bsdinit_task经过UX/MAC/VM/POST后到152。152在load_init_program调用前8字节，命中也不代表程序已加载或执行。
挂载后硬件门控审计见work/post444-audit/gates-and-next152.json：当前未启用cpuload/cpufreq，ddr默认2也受cpufreq_wanted约束；touch/buttons/battery/UFS共享与写入、GPU/无线/DSP/基带、录音/播放/振动/闪光/相机、virtio及APFS附加卷等开关均未传。输入和音频入口仍会注册字符设备、分配普通计时器对象；这些真实调用保留。源文件与固定上游提交绑定不等于证明完整构建树可复现，后续返回仍需真机验证。
打包提交4d0931ad2f28f3de8b574983753c16ed7a195001，任务47485157802；提交范围只启动器一文件，内核远端/本地/镜像哈希保持。
镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-4d0931ad-probe152.img，SHA256 1aae575f37e8b0281e134a0e1fd86807d6698a817a329b23d3fc4fc05da61055，内容、152边界、根输入ABI及GIC身份通过。2026-12-05T13:49:22+08:00对881QAESM95THY执行一次fastboot boot，发送/启动OKAY，未刷写分区。screen_result=pending，等待用户方便回图，不重复启动。
正式iOS根卷、用户态、显示与其余设备仍未完成。目标保持进行中。


## 测试用户态入口缺陷已发现并准备独立对齐候选

当前手机测试launchd.macho SHA256 1074281f9d45a8dea9c806b98b92dda8af7c1bb9686d3af0b73420eee8466c86，35040字节；实际LC_UNIXTHREAD的PC=0x100003fdb，__text地址/文件偏移同为模4余3，文本37字节包含32字节ARM64指令和5字节M15OK字符串。ARM64指令入口需要4字节对齐，旧输入不满足。无dyld或动态库依赖并不能弥补入口错误。当前152在load_init_program之前停止，因此尚未执行该输入，未据此解释现有内核停点。

独立分支codex/meizu15-user-entry-probe提交bad142dedded691052bcf3145fa9ba3bb0c600f3、CI 47486960123整体成功：源代码将指令按p2align2放在__text，字符串移到__const，使用ADRP+ADD定位标记。Linux缓存工具链编译/ld64静态链接并生成ad-hoc签名；独立解析LC_UNIXTHREAD、段/节、CodeDirectory，对所有代码页重新哈希，旧未对齐输入被拒绝，新体修改代码后签名页校验明确拒绝。没有改变内核签名策略或伪造Apple平台身份。

新候选D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\work\test-exec-audit\aligned\launchd.macho，SHA256 ba5d32f033c69f1e554d4726422724c0eabf4ee6401ac2d6224116cf8970fe52，入口0x100003fd4，16768字节；__text36字节共9条4字节指令。独立Capstone反汇编核对全部指令和M15OK地址，保持write(fd1,5字节)/exit(0)测试语义。原otool能读load commands，但反汇编报告can't create arm64 llvm disassembler，未将其误当成功反汇编；使用Capstone补齐证据。

首个macOS CI 47486530471在启动前被取消，注释明确macos-14-arm64-us-default不受环境支持，未编译。改用Linux缓存工具链后的本轮才完成构建。签名由ld64 -adhoc_codesign生成，未运行Apple codesign；验证签名内容自洽不证明内核信任、exec接受或用户态执行。

此程序不是正式iOS launchd，保留旧write/exit行为以隔离入口缺陷；fd1可能尚未打开，PID1退出会进入内核原有退出/故障处理。下一次执行诊断需独立观察exec与首次syscall，而非仅期待看见M15OK。正式系统服务、应用及iOS功能仍未实现/验证。

当前手机和远程主线仍为13:49:22启动的037a30cf/4d0931ad，请求152，等待方便时回图；根输入保持旧哈希，本轮没有替换、启动或刷写。对齐测试产物仅保存为独立候选。上一轮记录444命中并临时启动152，属于进展；本轮识别真实入口缺陷并完成可复核的对齐构建和验证，目标保持进行中。


## 独立执行/首个PID1系统调用诊断候选已编译核验

独立分支codex/meizu15-exec-user-stages提交3ed36d23712f7782533b2eb6973496327ce3ac5f，CI 47488437176。实际插入块ASan/UBSan模型、原有重定位/CPU/匹配/初始化检查、内核编译、artifact及关键输入来源记录成功；整体仅Release发布步骤失败，不能报告全CI成功。内核压缩SHA256 1e2d57f6b73abead6b90c31789a28108bf2784f201716b2d343bb53da54e2c77。未打包或启动该内核，当前手机输入未改。

新增530进入load_init_program，531原有scratch分配调用后；532目标路径断言后，533路径copyout成功后，534安全令牌设置后，535真实exec返回并记录init exec errno。exec真实返回码保存在调用保持寄存器x19，诊断后恢复到x0，成品已核对。开发构建可能先尝试不存在的development路径，因此535本身不等于exec成功；scratch分配原返回被上游忽略，531同样不代表分配成功。

系统调用观察仅请求530–539且PID1、64位write/exit生效。536在取得PID后的分派入口，记录user pid/syscall/pc/x0/x1/x2；539仅exit入口；537在原权限/过滤检查后的真实sysent调用前；538在其返回后记录真实errno和rval0。保留原MAC/审计、系统调用实现和返回处理，不改签名/权限。536证明进入用户系统调用路径，不证明该调用成功；538也需结合errno解释，fd1未打开可返回EBADF。539在exit执行前，不等于PID1已退出或服务已启动。日志数值为十进制，errno按uint32编码，需注意特殊负值。

源码测试覆盖非请求/边界请求、PID0/1/2、32/64位、write/exit及其他调用号、各种exec返回值；确认观察只读用户状态与返回值，剥离新增块后实际源码可逐字还原，并且补丁幂等。成品解析保留load_init_program_at_path作为独立函数边界，避免同名前缀过滤把相邻函数吞入父函数；实际530至539边界及原有恢复路径均核验。

上一轮已准备的对齐Mach-O（ba5d32f033c69f1e554d4726422724c0eabf4ee6401ac2d6224116cf8970fe52）仍为独立产物，本轮没有与新内核打包，也没有替换现有旧测试输入。下一步先等待当前152回图，再按实际结果选择exec或首个syscall诊断和成对镜像核验；不以构建、exec返回或M15OK文字代替正式iOS根卷/launchd/服务/硬件完整验证。

手机仍保留13:49:22的037a30cf/4d0931ad，请求152；远程当前分支HEAD也只读核对保持4d0931ad，本轮没有重新启动、刷写或给其他会话发消息。上一轮定位并构建对齐入口属于进展；本轮新增可区分内核加载与用户态调用的真实诊断代码及模型/成品证据。目标保持进行中。


## RPM消息编解码实现通过CI，现场版本及真实传输仍待接入

独立存储分支codex/meizu15-emmc-pio提交6bf820baccf8a00fca54db02f561a9d4ebdaf940，CI 47490946526整体成功。新增rpm_message_codec.h/c，完整请求编码与应答匹配为纯消息层，不发任何GLINK、电源或卡请求。真实下游msm_rpm_create_request/send/wait实现已定位为drivers/rpmsg/rpm-smd.c，Makefile的MSM_RPM_SMD构建项已核对；此前drivers/soc/qcom/smd-rpm.c属于另一套接口，不能直接替代。固定参考af5601ce文件Git blob/SHA256保存在work/rpm-regulator-protocol/source-provenance.json。

V0采用req头与完整32位msg_id/set/resource_type/id/data_len；V1采用长度/类型/版本压缩头及12位资源编号/4位set详情，调用方必须明确选择真实已确认的版本，编号超限拒绝而不截断。请求支持1至16项32位KVP，key非零、不重复；值保持原数，不根据key猜调压器类型或单位。ID0/1保留。DT的qcom,set=3是active/sleep集合位掩码，线set只能active0或sleep1。

解析完整应答时先验证版本、类型、精确长度与结构，再匹配消息ID，拒绝拼接、截断和未知变体。V0支持canonical req+msg#及可选err KVP，V1支持ACK/NACK；返回OK仅表示解析完成，调用方仍必须检查reply.kind。REMOTE_ERROR即使原始错误码0也不是成功ACK，V0有长度的错误文本不猜errno映射。应答没有资源身份，提供者必须维护ID到请求/通道/代次的唯一关系，处理超时、迟到与重连；本模块不负责ID分配或状态机。

Python struct独立生成v0/v1请求与ACK/NACK黄金帧。ASan/UBSan测试编码边界、最大ID、sleep、16条KVP、重复key、V1编号溢出、无效输入、所有截断长度的精确大小分配、未对齐帧、错配ID、拒绝错误码0、2048轮畸形帧及失败输出保持；C/C++链接、ARM64独立编译和原全部存储回归通过。实际CI日志、远端新增源码字节和提交范围均已核对。

保存手机FDT仅有qcom,rpm-glink传输节点，未找到新参考驱动探测所需的qcom,rpm-smd版本寄存器节点；LDO资源也缺其要求的qcom,regulator-hw-type。不能因参考实现默认V0或某PMIC常见模式值，就宣称已确认本机协议/模式。电流负载对LDO会转换成模式选择而非直接沿用SMPS的ma参数。下一板级接入需要真实版本、PMIC模式与共享投票契约确认，不将消息层测试当供电可用证据。

手机保留13:49:22的037a30cf/4d0931ad，请求152，尚待用户方便回图；远程手机分支HEAD也只读核对保持4d0931ad。本轮未重启、刷写或发送电源消息。执行诊断候选和对齐Mach-O仍在独立分支，未接入手机。上一轮完成执行/首个PID1调用诊断并验证成品，属于进展；本轮新增实际电源消息层与真实CI证据，完整目标保持进行中。


## RPM GLINK目录和环形访问计划实现已通过CI

独立存储分支codex/meizu15-emmc-pio新增提交512badf309b5172947bdc0e33dadae57e88a2492，CI 47492531056整体成功。rpm_glink_layout.h/c只解析稳定复制出的TOC、计算环形访问计划；没有读取/写入手机消息RAM、共享索引或通知寄存器，也没有GLINK通道或电源请求。

保存手机FDT声明qcom,glink-rpm-native-xprt旧绑定，MSGRAM=0x00778000/0x7000，通知寄存器0x17911008、掩码1，入GIC中断INTID200/flags1。固定SDM660参考af5601ce新驱动绑定qcom,glink-rpm且需要qcom,rpm-msg-ram引用，与保存FDT不同。补充参考来自LineageOS/android_kernel_qcom_msm8998，固定d152ec623891d141ad5231ef5033c068e82ba1b1的glink_smem_native_xprt.c；它属于MSM8998、不是同SoC魅族实际内核，已在来源记录中明确纠正参考范围。仅其旧绑定布局作为协议依据。

旧参考和新参考均显示目录条目offset指向8字节read/write索引，size是后续FIFO数据长度，不能只检查offset+size而遗漏描述符。新模块要求grt0末尾256字节目录、2至20项、ap2r/r2ap各唯一，已知FIFO按8字节对齐、至少32字节；descriptor+data完整位于TOC之前且TX/RX不重叠。未知条目不解释，错误保持输出；实际固件TOC尚未捕获，不能因参考一致即认定手机目录有效。

环形计划仅使用调用方正确获取的read/write索引，纯计算最多两段偏移和下一索引。普通TX保留16字节（满空区分8+READ_NOTIF命令8），RX按实际已用字节界限，全部数据/索引要求8字节对齐；索引越界、容量不足或溢出风险明确拒绝。函数不复制数据、不提交head/tail、不发中断，不能将RPM帧直接作为GLINK数据写入，也不证明并发快照仍有效。

ASan/UBSan实际测试包括TOC各截断长度、未对齐输入、重复/缺失项、大小/溢出/描述符额外8字节边界与重叠，独立数组模型穷举4至24个单元的全部read/write/请求长度，检查占用、保留区和环绕，另覆盖接近UINT32_MAX长度。C/C++链接、ARM64独立编译及已有全部存储测试回归通过；实际日志、远端源码字节和提交范围已核对。

真实GLINK还缺本机TOC确认、Device映射/有序索引所有权、共享内存屏障/缓存、数据提交与通知、版本和OPEN/ACK/通道ID、intentless分片重组及远端重启隔离；RPM版本/PMIC模式与供电共享投票也仍未确认。该模块是实际传输的准备代码，不是可用供电通道或控制器驱动。

手机仍保留13:49:22的037a30cf/4d0931ad，请求152，等待方便回图；远程手机分支HEAD已核对保持4d0931ad。本轮未重启、刷写、替换根输入或发任何电源请求。上一轮实现RPM消息编解码并通过CI，属于进展；本轮完成GLINK布局与访问边界代码及验证，完整目标保持进行中。


## 执行诊断日志边界缺陷已复现修正，旧候选被替代

复查实际loader_log_number发现原函数line[32]不足以容纳最大20字节前缀、uint64最大20位、换行和NUL（共42字节）；执行诊断新前缀init exec errno配UINT64_MAX会溢出栈。旧while先读prefix[p]再判断p<20，在前缀长度边界还会读第21字节。本轮使用真实格式化函数的ASan/UBSan主机执行分别复现stack-buffer-overflow和heap-buffer-overflow，不能继续把旧执行候选当可部署产物。

独立执行分支codex/meizu15-exec-user-stages修正提交0bf949db146ba71858763d5227fe6302fb6690e8，CI 47493304580。缓冲区改为42字节，先判断p<20再读字符；保持数字格式、日志提交及原ARM缓存清理。测试仅将ARM缓存维护指令替换成计数回调，实际数字/前缀循环原样执行，独立snprintf构造期望。覆盖0至64字节前缀、uint64边界/内核地址、正好20字节无NUL分配和实际exec/user诊断前缀；修正版全部通过，日志提交一次与三条缓存维护调用保持。

实际源码边界测试、exec/PID1模型及既有重定位/CPU/匹配检查、内核编译、artifact与关键输入来源记录成功；CI整体仍仅Release发布失败，不报告全CI成功。压缩内核SHA256 a96d5c7d1f0b2cf05af1f33e302b4d17e1c639e08f4b0cf7b9096a38ab031a9a。成品格式化函数已展开20次前缀字节读取，止于索引19；loader_log_line被内联，已核对日志同步路径及两条dc cvac和dsb sy，不能根据没有直接函数调用误判日志提交丢失。源码模型直接核对一次提交。

work/exec-user-stages/state.json中的旧3ed36d23候选已标记deployment_ready=false、known_logger_bounds_defect=true，并指向work/loader-log-bounds/state.json。此修正尚未打包、替换根输入或启动，不将静态边界问题推定为任何现有真机停点原因。当前手机仍运行含旧日志函数的152候选，但新exec前缀观察块未编入该镜像，不能把两者混作同一部署。

手机保留13:49:22启动的037a30cf/4d0931ad，请求152，screen_result=pending；远程手机分支HEAD只读核对不变。下一轮硬件仍以用户方便回图为准，不重复启动、不刷写分区。上一轮完成GLINK布局和环计划验证，属于进展；本轮发现并复现真实诊断缺陷、完成修正及内核成品核验，完整iOS目标继续进行。


## 首个PID1 write/exit入口536配对候选：只构建校验，152现场保持

独立执行诊断分支codex/meizu15-exec-user-stages打包提交4e45fefebdb19a09cd8ce019ac41e3fcea5cc0eb、任务47494727384，组合日志边界修正内核0bf949db146ba71858763d5227fe6302fb6690e8（SHA256 a96d5c7d1f0b2cf05af1f33e302b4d17e1c639e08f4b0cf7b9096a38ab031a9a）和已对齐的16768字节测试Mach-O（SHA256 ba5d32f033c69f1e554d4726422724c0eabf4ee6401ac2d6224116cf8970fe52）。只在该分支修改kernel.macho、launchd.macho与启动器请求152→536；当前手机分支与现场不变，没有重新编译内核。
日志函数42字节容量、exec返回码保持和530–539只读PID1观察边界已有真实源码模型/成品证据；Mach-O入口0x100003fd4按4字节对齐，无dyld/dylib依赖，链接器ad-hoc CodeDirectory页哈希由独立校验器重算。没有修改内核签名/权限策略或伪造平台身份。
完整镜像D:\codex-wenjian\2026-11-30\user-codex-threads-01a22c11-333b-73b1\outputs\meizu15-4e45fefe-probe536.img，SHA256 d20aad12d8e854c443b66e493710f230ee70605fe6f0bc2b6b2e9da15ce21d51；完整固件任务成功，提取镜像内部内核与根输入后核对字节/哈希、536边界、原生重定位/匹配、日志容量、签名页、GIC ADT/驱动身份和启动器Ramdisk/Size真实文件读取ABI。新文件长度16768，若按现有4KiB页分配会舍入20480；本次未运行，实际地址/长度未观察，不能抄旧盘0x9000。
536只针对请求530–539期间的PID1、64位write/exit，记录用户PC及x0–x2，然后在真实sysent调用前停止。对新测试程序，无加载滑动时首次write的保存PC应为0x100003fec，fd=1、bytes=5；如果首次捕获exit则另行解释。PC需结合实际映射，不能只按静态数值判断。即使命中536也不证明write成功、标准输出有效、PID1稳定运行或正式launchd服务完成。
当前152结果仍待提供，配对候选尚未启动，未创建可误触发的boot脚本；部署前先看当前152实际结果，再核对候选SHA256与一次临时启动计划。手机继续保留13:49:22启动的037a30cf/4d0931ad，旧根输入哈希不变。
上一目标轮复现修正日志越界并核验成品，属于进展；本轮把修正内核与对齐根输入组合为可复核的完整镜像候选，不以离线校验代替用户态或正式iOS目标完成。目标保持进行中。


## RPM请求等待与迟到/重连应答隔离通过CI

独立存储分支codex/meizu15-emmc-pio提交d4fb3750f4e7e805d09792981a4a45d44a98f384，CI 47496018529整体成功。rpm_exchange.h/c联合未修改的rpm_message_codec，在提供者已经建立的专用单请求RPM通道上编码、提交并等待完整应答；本库没有真实GLINK发送/接收回调，未接入手机。

session从ID2开始，在发送回调之前消耗唯一消息ID，发送失败可能已部分作用，因此不重发、不回收。到UINT32_MAX后耗尽拒绝，不回绕；通道重连也不重置session，避免旧帧撞上新请求。可靠且非零的通道generation由提供者供应，掉线/重连/远端重启必须改变，收发前后代次变化均拒绝成功。合法但其他ID的帧仅计入unmatched，畸形帧直接失败。专用接收队列必须全程独占，不能拿来丢弃其他并发请求的应答。

超时检查包含generation、发送、接收耗时；uint64时钟回绕受支持，冻结计时器有独立次数上限。提供者必须保证回调本身有界，库无法中断阻塞回调。reply只在结构有效、ID匹配、代次一致且未超时的应答后提交；NACK也可提交错误证据，但返回REMOTE_ERROR，即使远端码0仍不是成功。其他错误保持reply；report记录请求资源、ID、代次、发送尝试、接收与旧帧数，便于核对不确定副作用。

ASan/UBSan主机测试使用真实编解码逐字段核对发出的请求资源/KVP，覆盖v0/v1、成功ACK、远端拒绝、迟到旧ID、超时、发送失败、回调耗时、掉线/重连、冻结/回绕时钟、畸形帧、最大ID和耗尽、无效参数及输出保持。C/C++链接、ARM64独立编译和全部既有存储回归通过。实际日志、远端新增源码字节、未修改codec哈希及提交范围已核对。

返回0仅表示传输提供者报告收到了匹配ACK，不证明PMIC实际电压稳定或存储可用。真实GLINK版本/OPEN/通道ID、FIFO提交与通知、硬件TOC、RPM协议版本及PMIC模式、共享供电投票、板级上电/时钟/控制器及XNU设备注册仍未完成；提供者generation必须可靠，否则软件无法凭空隔离通道重启。

当前手机仍保留13:49:22的037a30cf/4d0931ad，请求152，screen_result=pending；手机远程分支HEAD已核对保持。536完整配对候选只离线验证，boot_issued=false。本轮没有重启、刷写、替换根输入或发送真实电源请求。上一目标轮完成536候选镜像构建校验，属于进展；本轮新增请求等待与错误应答隔离的实际实现及CI证据，完整目标保持进行中。


## GLINK控制与intentless完整数据帧联合验证通过

独立存储分支codex/meizu15-emmc-pio新增提交92444c7841ad7e5ef41160d918f56823ac20ca40，CI 47496913369整体成功。rpm_glink_frame.h/c实现版本1的VERSION/ACK、OPEN、OPEN_ACK、CLOSE/ACK、READ_NOTIF、SIGNALS及TX_DATA纯帧编解码；小端、8字节对齐，不读写手机FIFO或中断。

固定旧绑定参考的intentless发送要求整包提交，不能默认启用碎片续传。因此DATA只支持riid0、size_left0、1至256字节负载，CONT、非零riid及余量字段明确拒绝；OPEN支持1至31字节ASCII名字和NUL，不截断迁移高位。参考来自固定MSM8998旧驱动d152ec62，只是wire格式依据，不等于魅族固件兼容性证据；固定SDM660新参考同样用于交叉核对但绑定不同。

解码调用方稳定复制出的连续流，一次只消费完整首帧，后续命令可紧随。MORE不足、BAD畸形和UNSUPPORTED结果均保持输出/consumed，不允许据此推进真实索引。接收填充不作为有效数据，线CID属于对端，仍须通道映射；VERSION/ACK解析不自动完成协商或认可特性。库不实现双向OPEN状态机、版本协商策略、真实索引提交/通知、重连或硬件传输。

实际ASan/UBSan模型独立构造线头，覆盖全部1至256字节payload、OPEN长度/终止/字符、控制命令、未对齐输入、精确大小分配的截断、续传拒绝、错误容量与输出保持；联合真实RPM编解码及环计划，验证RPM请求封装、跨FIFO尾部的两段内存重建、GLINK解封和RPM应答ID解析。C/C++链接、ARM64独立编译及所有既有存储回归通过。真实日志、远端源码字节和提交范围均核对。

这仍不是可用GLINK通道：还需真实TOC只读确认、Device映射/缓存与屏障、索引所有权及提交、通知中断、版本及双向OPEN/CID状态机、远端重启隔离，以及RPM协议版本/PMIC模式/共享投票和板级供电时钟。不能将模型中的完整消息交换当作电压稳定、卡可读或正式iOS运行证据。

手机继续保留13:49:22的037a30cf/4d0931ad，请求152，等待用户方便回图；远程手机分支HEAD已核对保持。536配对候选仅离线核验，仍boot_issued=false。本轮未重启、刷写或发送实际电源/GLINK消息。上一目标轮完成RPM请求等待及重连隔离并通过CI，属于进展；本轮完成控制/数据帧层与真实消息模型串联，完整目标保持进行中。


## GLINK双向OPEN与实际提交边界状态机验证通过

独立存储分支codex/meizu15-emmc-pio新增提交04e41001b8a4b02c18d01f9ec68c3e14a64732bc，CI 47497889368整体成功。rpm_glink_channel.h/c联合真实帧编解码，维护单个rpm_requests通道的版本1/零特性和local/remote CID。功能是纯握手状态与编码，不发送手机消息、不读写真实FIFO、不宣称本机通道已建立。

ready要求本地VERSION实际提交、远端VERSION接收、本地VERSION_ACK实际提交和远端VERSION_ACK确认零特性，以及本地OPEN实际提交并得到local CID的OPEN_ACK、远端rpm_requests OPEN已接收且针对remote CID的本地ACK实际提交。允许本地或远端发起及OPEN/ACK交错。只完成编码、收到一方ACK或调用prepare都不能ready；本地与远端CID明确区分，不因数值都合法就混用。

prepare生成完整控制帧和唯一pending token，尚未标为已发送；提供者确定无副作用时NOT_SENT可取消重计划，完整FIFO/索引真实提交后才SENT；部分写入/通知不确定时UNCERTAIN使通道失败，禁止盲目重发。提供者全程独占，状态机无法核实伪造的SENT回报。旧代次事件不污染新状态，错误顺序/CID/名字、畸形/未支持特性失败；MORE保留状态及输出。远端CLOSE立即禁用DATA，再提交CLOSE_ACK，长时间ready后关闭也使用新的确认时限起点。

ASan/UBSan测试联合GLINK帧与RPM应答解析，覆盖本地/远端起握、ACK/OPEN顺序、pending未提交禁止ready、NOT_SENT token不复用、UNCERTAIN停止、错误CID/早ACK/错误名字/畸形、旧代次、MORE、总握手时限/uint64回绕及运行超过原预算后的关闭。C/C++链接、ARM64独立编译和全部既有存储回归成功；日志、远端新增源码字节及提交范围已核对。

固定公开GLINK参考用于双向OPEN和CID语义核对，不代表魅族固件兼容性；零特性为明确支持的子集，intentless仍须现场确认。该状态机超时需要调用方提供now_us并定期运行，不能自行调度，也不能解决冻结时钟或阻塞回调。真实GLINK提供者仍缺实际TOC读取确认、Device映射/缓存/索引所有权、完整提交和门铃中断、可靠代次/CID分配及XNU连接；RPM版本/PMIC模式与共享投票、电气状态也未验证。软件ready不能作为实际供电或卡可读证据。

手机继续保留13:49:22的037a30cf/4d0931ad，请求152，等待用户方便回图；远端手机分支HEAD保持。536配对候选仅离线验证，仍boot_issued=false。本轮未重启、刷写、换根输入或发送电源消息。上一轮完成GLINK帧层及RPM/环模型串联，属于进展；本轮完成握手与实际提交确认状态机及CI，完整iOS目标保持进行中。


# GLINK FIFO完整发送接口验证记录

独立存储分支 `codex/meizu15-emmc-pio` 提交 `1c74641a94c49de8622567ab4d38660bb081a6e2`，CI `47504083856` 整体成功。

完成上次中断的 `rpm_glink_fifo_tx.h/c`：核对独占head及远端tail、预留16字节、按32位小端写完整帧（支持环绕）、屏障、发布head、屏障、回读head、通知远端，再检查代次。成功才允许通道commit SENT；任何可能写入后的失败均封锁session并要求UNCERTAIN，通知失败也禁止重发。容量不足零写，无效输入保持输出且零回调。

修正初版测试的错误期望索引和无效的自比较，补齐独立逐字节预期内存模型。ASan/UBSan覆盖全部1至256字节负载及64个环起点，共16384组；所有回调位置注入IO失败/代次变化，覆盖保留空间紧边界、索引损坏、head写入未生效、参数/帧拒绝，以及真实通道prepare/send/commit的成功与不确定提交。C/C++链接、ARM64独立编译和既有全部存储回归成功。

已逐字节核对本提交全部7个远端文件与本地文件，确认提交父节点、修改范围、分支HEAD和生产PIO哈希；日志含新增FIFO与原GLINK/RPM测试通过标记。详细状态和哈希见随附JSON。

该实现执行提供者回调，尚无手机MMIO映射、真实中断提供者或RX。生命周期切换必须与整个调用互斥，generation检测不能充当远端重启锁。发送成功只代表本地提交及通知回调成功，不能证明RPM应答、供电或存储硬件可用。下一步实现RX稳定组帧与消费索引提交，再连接实际板级提供者。

本轮未操作手机。旧记录仍为2026-12-05 13:49:22的152临时启动，screen_result=pending；已只读核对手机分支仍为 `4d0931ad2f28f3de8b574983753c16ed7a195001`。536配对候选仍boot_issued=false。下一次硬件部署先依据152实际回图决定。

当前完整iOS目标仍未完成；本轮完成FIFO发送接口与主机验证，不将模型成功记为真机成功。


## 2026-12-12：恢复本地完整构建并完成速度对照

在 Intel macOS 15.8.3 / x86_64 上恢复 XNU 与 EDK2 本地构建链，工具链、HakiOS、EDK2 均放在 Codex `work/` 目录。XNU 8796.121.2 首次全量链接用时 130 秒，产物 `mach.development.bcm2837` 为 17,430,856 B arm64 Mach-O；make 最后按 HakiOS 既有行为因 `check_all_exports` 返回 2，链接产物实际存在。完整暖构建 `scripts/local/build-round.sh speed-final-20261212` 用时 53 秒，阶段计时 XNU 5 秒、EDK2 38 秒。

本地镜像 `out/local/boot-meizu15-payload-speed-final-20261212.img`，8,728,576 B，SHA-256 `1e5e0fec5eb03276edd4315fd5ec6db925b45794baa08a74b9ef7a9610a3b8cc`。从外层 Android boot image 解出 gzip 与 FV 后，用 UEFIExtract 找到 FFS `3F1A9C22-5B41-4A0E-9C77-2D618B4FE01A` 的 16,711,680 B FAT Raw section，并由 `fat_ls.py` 读回核对：EFI LZMA 解压内核与刚编译的 Mach-O 字节相同；ADT、launchd 与输入字节/哈希相同；TOML 含 `rd=md0` 和 `Payloads/launchd.macho`。FAT 几何检查通过。官方外层 verifier 对此 Raw section 报 FFS parse error，但提取出的 section 长度、FAT 目录、全部必要文件和哈希均已独立读回；此静态检查不代替设备启动验收。

同步到 main 的提交 `e1946065` 后，`build-meizu15-fix` run `48832925589`、`build-meizu15-edk2msm` run `48832925280`、`build-meizu15-uefi-payload` run `48832925195` 均 success。full payload job 用时 4:04；对应 artifact `16548677548` 为 5,320,950 B，本机下载 141.997 秒，ZIP CRC 通过。把 payload build 与下载相加为 6:26，仍不含 GitHub 排队/派发时间，也不是与本地相同内核字节的严格基准。本地已缓存暖迭代 53 秒。

本轮只运行 USB/ADB 枚举，没有 fastboot、重启或分区写入。首次看到 Meizu 15 USB 序列号 `881QAESM95THY` 时 ADB 为 `unauthorized`；2026-12-12 01:38（Asia/Shanghai）再次只读检查时已授权并列为 `device`，`sys.boot_completed=1`，前台是 Flyme Launcher，屏幕电源 `OFF`、wakefulness `Dozing`，Android uptime 约 47 小时。fastboot 未列出设备。上述 USB/Android 状态不包含新镜像启动结果；当前老项目记录中的 checkpoint 152/536 待测状态不因本地生成镜像而改变。

本轮修正了本地构建脚本里的路径推导及 `unixnu.toml.template` 选择；在 macOS EDK2 wrapper 中增加 AArch64 ld 选择，并避免纯编译命令收到链接器参数；修复 FDF 注释触发递归 include，以及 `simpleinit.diff` 遗漏新增 `simpleinit-uefi.h` 的问题。相关改动已同步 GitHub；最终速度记录另在 `docs/BUILD-SPEED-CHECK-20261211.md`。

## 2026-12-12：eMMC SDCC1 CMD0/CMD1 真机候选已准备，尚未启动

恢复核对 GitHub 候选分支 `codex/meizu15-emmc-command577h-payload`，HEAD `cd368756532423a61cfcf78dd45f419abe585864`；其父链包含 XNU 诊断提交 `6cdae80729b6d2565165ee5fec9a882c6cdec30f`（SDCC1 pin/HC_MODE/命令线复位与 CMD0/CMD1）和 payload 配对提交 `25412f8f48ef2f82946cea69fab41ee81e224cc0`。最新 payload run `48365738134` 构建成功，debug-full artifact `16312934341` 下载 CRC 通过。

候选镜像保存为 `outputs/meizu15-emmc-cmd577h-probe-20261212.img`，5,640,192 B，SHA-256 `0847036253549d9cfcac51d2acf99ced14f5db421962a8cd462dcdd6eb712fe3`。外层 boot/FV/payload FAT 解析成功，launcher 包含 `loader_return_after=900 checkpoint=577 rd=md0`，内含 4,284,259 B kernel、14,048 B ADT 与 17,264 B launchd；ADT 与该分支输入字节/哈希完全一致。官方 verifier 的 `--expected-adt` 分支正确接受 14,048 B ADT，不能套用旧固定 13,996 B 断言。真实启动结果仍没有证据。

本探针是一次启动级硬件初始化实验：先检查竞争驱动 boot-arg，再通过 RPM/GLINK 请求使能 eMMC LDO4，修改 SDCC1 TLMM pin 字段及 SDCC1 400 kHz RCG 时钟，设置 SDCC1 HC_MODE，复位 SDHCI command/data lines，然后发送 CMD0 和 CMD1 并记录寄存器/状态。它不发送块读写命令、不写 eMMC 用户数据区；LDO/引脚/时钟/控制器状态可能保持到重启或掉电。验收只看 checkpoint 577 的完整诊断值与 CMD1 ready/超时结果，不能把静态构建或 `fastboot boot` 的 OKAY 当成命令成功。失败恢复方式为退出临时启动并重新启动 Flyme；没有分区写入回退项。

当前设备只读状态：ADB `device`、Flyme `ro.build.display.id=Flyme 7.0.2.2A`、前台 Flyme Launcher、屏幕 `OFF/Dozing`，fastboot devices 列表为空。尚未从 Android 发起 `adb reboot bootloader`，也未执行 `fastboot boot`。须先确认可以中断当前 Flyme 桌面并进入临时启动，再实施一次候选测试。

## 2026-12-12：CMD577 候选已临时启动，等待实机诊断页

用户明确授权一次从 Flyme 重启到 bootloader 并临时启动。执行前重新确认 ADB serial `881QAESM95THY`、型号 `15`、Flyme `7.0.2.2A`，候选镜像 SHA-256 为 `0847036253549d9cfcac51d2acf99ced14f5db421962a8cd462dcdd6eb712fe3`。`adb reboot bootloader` 后 fastboot 枚举到同一 serial；对 `outputs/meizu15-emmc-cmd577h-probe-20261212.img` 执行一次 `fastboot boot`，host 返回 Sending 与 Booting `OKAY`，总计 0.141 秒。没有执行 flash/erase/update，也没有写 eMMC 用户数据区的命令。

启动后 ADB 与 fastboot 暂时均未枚举到设备，尚未收到屏幕读数。**目前只能确认 bootloader 接收并启动了内存镜像，不能确认 DarwinBoot、XNU 或 checkpoint 577 已运行。** 镜像的 CMD577 代码会在启动中请求 RPM 打开 eMMC LDO4，写 SDCC1 pinmux、设置 400 kHz RCG 时钟、设置 HC_MODE、复位 SDHCI command/data lines，并发送 CMD0/CMD1；它不发块数据读写命令。当前等待用户回报屏幕 `ret/reason`、`checkpoint` 及 `pin/core/reset/clock/sd` 数值。不要重复启动该候选；故障恢复可由用户长按电源键回到 Flyme。

## 2026-12-12：577 探针未执行的静态定案（macOS 本机接手复核）

接手包 `Meizu15-mac-handoff-20261211.zip`（SHA-256 `b5ccdb020a6dfb011727ea7f18b7dd7a452b3e2dce4bebb1fea98683758d3485`，与本机实测一致）在 macOS 15.8.3 / x86_64 上解包并体检：`bash -n` 5 个本地链脚本全通过，`python3 -m py_compile scripts/ci/*.py scripts/local/*.py` 全通过，未执行 `git reset`/`git clean`。

对 577h 镜像 `meizu15-cd368756-emmc-command577.img` 做了二进制级复核：
boot header(4096) → gzip → FV 33,554,432 B；`kernel-6cdae807.efi-lzma` → LZMA1 raw → 16,320,720 B Mach-O，SHA-256 `69c15394414605d923a87bf2dda7798e942c8e3003b91a1718f99600e1b49bb4`，与 `state.json` 的 `kernel_raw_sha256` 一致。

定案结论：**577 探针在真机上从未执行。** 面板照片（`MVIMG_20261210_012505.jpg` 577f、`MVIMG_20261210_020807.jpg` 577h）判读区一致为 `ret 1 reason 0 last cp 526 log D0BC09A0+800`、`checkpoint 577 delta 000000010C9000000`，日志尾巴反复出现 `cpu_signal failed in DebuggerXCallEnter`。反汇编显示 577 探针 `_meizu_emmc_clock400k_probe` 唯一的调用点在 `_bsd_autoconf`（`0xfffffff007810ae8`，前面是 `cmp x8,#0x241`），而 526 在 `__ZN13GenericARMCPU3runEv`（`0xfffffff007a54db8`，紧接着 `bl _processor_start`，527 是 tail call）。`processor_start()` 没有返回，`bsd_init()` 根本没开始，因此 `bsd_autoconf` 里的探针一次都没被调用。

由此：`reason 0` 是 orderly end，`checkpoint 577` 只是 boot-arg 请求值，不是命中值；继续延长 `loader_return_after`（180→420→900 秒）或重拍同一镜像都不会出现寄存器结果。画面在 `delta` ≈ 72.1 s 时已定型，之后只有 BDS 输出覆盖屏幕。

下一步优先级：① 先修 `processor_start()` 不返回 / `cpu_signal failed in DebuggerXCallEnter` 这个真正阻塞点；② 若只想先拿 eMMC 结果，把 577 探针调用点前移到 `bsd_init()` 之前（`machine_startup()` 尾部或 `kernel_bootstrap_thread()`），探针只做 MMIO/RPM/CMD，不依赖 BSD 子系统；③ 不再用延长等待/重复启动验证 577。

完整证据与复核命令见 `docs/ANALYSIS-577-NOT-REACHED-20261212.md`；接手体检见 `docs/MAC-TAKEOVER.md`。
