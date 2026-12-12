# 578：把 577 eMMC 探针提前到 `bsd_init()` 之前（三个可达点）

## 1. 为什么

[`ANALYSIS-577-NOT-REACHED-20261212.md`](ANALYSIS-577-NOT-REACHED-20261212.md) 已定案：
577f / 577h 真机面板均为 `ret 1 reason 0 last cp 526`，日志尾巴反复
`cpu_signal failed in DebuggerXCallEnter`，而 `bsd_autoconf()` 的 175 与紧随其后的
原探针调用都没有留下任何 `rpm/pin/core/reset/clock/sd` 行。
唯一自洽的解释是：内核在 `bsd_init()` 之前就卡在 `GenericARMCPU::run()` 的
`processor_start()`（`0xfffffff007a54db8`，527 是 tail call），
原调用点（`0xfffffff007810ae8`，`bsd_autoconf` 内）从未到达。

## 2. 改了什么

分支 `codex/meizu15-emmc-command578-kernel`，父提交
`6cdae80729b6d2565165ee5fec9a882c6cdec30f`（577f 内核）。
只改一个文件：`scripts/ci/apply_nonapple_guards.py`。

新增 `add_meizu_emmc_early_call()`，在**三个都早于 `bsd_init()`** 的位置插入同一行：

```c
	if (loader_stub_slot[2] == 577) meizu_emmc_clock400k_probe();
```

| 文件 | 锚点 | 阶段 |
|---|---|---|
| `osfmk/arm64/machine_routines.c` | `loader_checkpoint(74);` 之后（`kernel_bootstrap()` 之前） | 调度器启动前 |
| `osfmk/kern/startup.c` | `loader_checkpoint(127);` 之后（`early_random()` 之后） | IOKit 之前 |
| `osfmk/kern/startup.c` | `(void) spllo();` 之前 | 第一次开中断前 |

同时补 `extern void meizu_emmc_clock400k_probe(void);` 与
`extern uint64_t loader_stub_slot[4];`。

为什么三处都插：现有证据只确定「卡点在 `bsd_init()` 之前」，还没有确定它相对
74 / 127 / 130 的精确位置。三处都插、由探针自带的 `attempted` 原子标志保证
**只真正执行一次**，一轮构建就能覆盖三种时序，不必再猜一轮。
原 `bsd_autoconf()` 调用点保留，同样只做一次判空返回。

幂等：重复运行只打印 `already present`（本地用 `osfmk/arm64/machine_routines.c`
与 `osfmk/kern/startup.c` 的临时副本验证过两次调用）。

## 3. 为什么这些位置安全

| 设施 | 74 | 127 | 130 |
|---|---|---|---|
| `loader_stub_slot` 已写入 | ✅ | ✅ | ✅ |
| `ml_io_map_with_prot` / pmap | ✅ | ✅ | ✅ |
| `mach_absolute_time` / `delay_for_interval` | ✅ | ✅ | ✅ |
| `PE_parse_boot_argn`（探针内的 competing 检查） | ✅ 早期 PE 已解析 boot-args | ✅ | ✅ |
| 早于 `bsd_init()` | ✅ | ✅ | ✅ |

探针不依赖 BSD / IOKit，只碰 RPM、GCC、TLMM、SDHCI 寄存器，所以放在
`machine_startup()` 之后的任意点都可以。

## 4. 判读（一次启动）

boot-arg 保持 `-v loader_return_after=900 checkpoint=577 rd=md0`（launcher 已固定）。

| 面板 | 含义 | 下一步 |
|---|---|---|
| `reason 2` + `last cp 577` + 日志尾出现 `sd result` / `sd cmd1 status` / `sd ocr` | 探针真的跑了 | 按数值判 CMD1 / OCR |
| `last cp` 仍是 526 | 三个插入点都在卡点之后 | 说明 526 在 `machine_startup()` 之前，转查更早阶段 |
| `last cp` 是 74 / 127 / 130 之一（新编号） | 探针在该点被调用但没走完 | 用探针的 `rpm 577 result` 等负值定位 |
| 全黑 / 无 ret 行 | 探针早期碰了不该碰的寄存器 | 用 `x3/x4/x5`（ESR/ELR/FAR）定位 |

面板只画日志最后 448 字节（窗口 2048 字节），第一次启动建议全程录像。

## 5. 构建链

- 内核：分支 push 自动触发 `build-meizu15-xnu-hakios-v2`；最近一次成功的流水线里
  `Build the kernel` / `Pack the payload volume` / `Upload the kernel alone` 都是 success
  （只有 `Publish to a Release` 失败，所以产物只走 Actions artifact）。
- 镜像：把内核 LZMA 打包成 `inputs/kernel.macho` 推到 payload 分支
  （`codex/meizu15-emmc-command577h-payload` 已固定 `checkpoint=577`），
  push `inputs/**` 触发 `build-meizu15-uefi-payload`。
- 真机：`fastboot boot` 一次，录像，不写分区。

## 6. 二进制验证（本机，构建产物反汇编）

CI run `48969807428`（commit `aa9b89e9`）的 `Build the kernel` /
`Pack the payload volume` 都是 success（只有 `Publish to a Release` 失败，
所以产物只走 Actions artifact）。拿到 `meizu15-kernel` artifact 后本机核对：

| 项 | 值 |
|---|---|
| Mach-O | 16,337,112 B，ARM64 EXECUTE |
| SHA-256 | `4372c68dc9657e9bdb5e2cbcd69f167f055f6b27fdff0245c05652b23f1387e6` |
| 探针函数 | `_meizu_emmc_clock400k_probe` @ `0xfffffff007477c80` |
| 调用点 1 | `0xfffffff007465df0` — `_machine_startup`（`loader_checkpoint(74)` 之后） |
| 调用点 2 | `0xfffffff007317cc4` — `_kernel_bootstrap_thread`（`loader_checkpoint(127)` 之后） |
| 调用点 3 | `0xfffffff007317d40` — `_kernel_bootstrap_thread`（`spllo()` 之前） |
| 调用点 4 | `0xfffffff007810b08` — `_bsd_autoconf`（原有的 577 调用，保留） |
| EFI LZMA | 4,283,846 B，SHA-256 `5dc1809eeabadd50daf7146ea3f90a3b8967ebd4183279792e08ec71bff671fe` |

四个调用点都在，说明注入脚本在真实树上的锚点全部命中，且三处新插入点分别落在
`machine_startup()` 与 `kernel_bootstrap_thread()` 里，均早于 `bsd_init()`。

镜像分支：`codex/meizu15-emmc-command578-payload`（父提交 `cd368756`，即 577h payload），
只替换 `inputs/kernel.macho`（上面的 LZMA），launcher 仍是
`-v loader_return_after=900 checkpoint=577 rd=md0`。push `inputs/**` 触发
`build-meizu15-uefi-payload` run `48971243902`。
