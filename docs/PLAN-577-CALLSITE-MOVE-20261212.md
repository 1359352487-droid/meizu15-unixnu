# 577 探针调用点前移方案（供下一轮 CI 构建）

依据 [`ANALYSIS-577-NOT-REACHED-20261212.md`](ANALYSIS-577-NOT-REACHED-20261212.md)：
577 探针唯一的调用点在 `bsd_autoconf()`，而真机 `last cp 526` 说明内核卡在
`GenericARMCPU::run()` 的 `processor_start()`，`bsd_init()` 从未开始。
所以要么先修 CPU 启动，要么把探针前移到 `bsd_init()` 之前。本文只给出后者，
因为它是一次性、可回退、能立刻拿到 eMMC 寄存器结果的改动。

## 1. 现状（源码位置）

`diagnostics/emmc-command577/fixture/bsd/kern/bsd_init.c`

```
285:  extern void meizu_emmc_clock400k_probe(void);

1163: bsd_autoconf(void)
1165:     kprintf("bsd_autoconf: calling kminit\n");
1166:     kminit();
1167:     loader_checkpoint(175);
1169:     if (loader_stub_slot[2] == 557) meizu_rpm_index_readonly_probe();
1170:     if (loader_stub_slot[2] == 558) meizu_rpm_version_once_probe();
1171:     if (loader_stub_slot[2] == 559) meizu_rpm_rx_scan_probe();
1172:     if (loader_stub_slot[2] == 577) meizu_emmc_clock400k_probe();   ← 唯一调用点
1173:     if (loader_stub_slot[2] == 575) meizu_emmc_clock400k_probe();
```

注入方是 `scripts/ci/apply_nonapple_guards.py`（577 内核分支版本）：

```
MEIZU_RPM_VERSION_RX_SCAN_DECL = 'extern void meizu_emmc_clock400k_probe(void);\n'
MEIZU_RPM_VERSION_RX_SCAN_CALL = '\tif (loader_stub_slot[2] == 577) meizu_emmc_clock400k_probe();\n'
```

`bsd_init()` 本体在 `bsd_init.c:845` 附近调用 `bsd_autoconf()`（`0xfffffff007810aac`
打出 checkpoint 175 之前的所有代码都在 `bsd_init` 里）。因此在 `bsd_init()` 入口、
`bsd_autoconf()` 之前插入同样的调用也**不够**：那仍在 526 之后。

## 2. 方案：在 `machine_startup()` 尾部插入一次调用

`machine_startup()`（`osfmk/arm64/machine_routines.c`）在 `pmap_bootstrap()` 之后、
`kernel_bootstrap()` 之前，对应既有探针 72/73/74（见 `apply_nonapple_guards.py`
的 `add_machine_startup_probes()`）。它早于 IOCPU 平台驱动的 `start()/run()`，
因此早于 526。

改动（等价三层，任选其一落地）：

1. `apply_nonapple_guards.py` 的 `add_machine_startup_probes()` 里，
   在 `\tloader_checkpoint(74);\n` 之后追加：
   ```python
   needle = "\tloader_checkpoint(74);\n"
   extra  = "\tif (loader_stub_slot[2] == 577) meizu_emmc_clock400k_probe();\n"
   ```
   并把 `MEIZU_RPM_VERSION_RX_SCAN_DECL` 里的 `extern` 声明同时加到该文件头部
   （`machine_routines.c` 已经 extern 了 `loader_checkpoint`，同一处加即可）。
2. 保留 `bsd_autoconf()` 里的原调用（探针自带 `attempted` 原子标志，
   第二次进入直接 `goto finished`，不会重复操作寄存器），这样两边都安全。
3. 用 `loader_stub_slot[2] == 577` 作为唯一门控，不加新 boot-arg。

### 为什么可以在 `machine_startup` 里跑

探针只用这些设施，均在该点已就绪：

| 设施 | 就绪时机 | 说明 |
|---|---|---|
| `loader_stub_slot` | 启动即写入 | firmware 在 `Entry.S` 槽位写入 |
| `PE_parse_boot_argn` | 很早 | `loader_return_after` 已在用 |
| `ml_io_map_with_prot` | `pmap_bootstrap()` 之后 | 探针只做物理窗口映射 |
| `delay_for_interval` / `mach_absolute_time` | `machine_startup` 之前 | 定时器已初始化 |
| `loader_log_line` / `loader_log_number` | 很早 | 全项目探针都在用 |

探针不依赖 BSD、不依赖 IOKit、不发数据命令，只碰 RPM/GLCC/TLMM/SDHCI 寄存器。

## 3. 验收（一次启动就够）

- boot-arg 保持 `-v loader_return_after=900 checkpoint=577 rd=md0`。
- 判读顺序：先看 `last cp`。若这次 `last cp` 变成 577 且 `reason 2`，说明探针真的跑了，
  面板日志尾部应出现 `sd result` / `sd cmd1 status` / `sd ocr` 等行。
- 若 `last cp` 仍是 526，说明 `machine_startup` 也没走到，那就是更早的问题：
  继续按 526/527 之间的 `processor_start()` 排查，不要再改探针。
- 面板只画日志最后 448 字节；第一次启动建议全程录像，不要只拍最后一张。

## 4. 另一条并行线（更根本）

`cpu_signal failed in DebuggerXCallEnter` 在 38.5 s 附近密集重复、`527` 从未打出，
说明 `processor_start()` 没有返回。这条修好之后，`bsd_init()` 才能开始，
后续 `vfs_mountroot()` / 根卷才谈得上。建议在 526/527 之间补一对只读探针
（记录 `processor_start` 的输入 CPU ID、`CIP`/`CORE_START` 状态、返回值），
先确认它在等哪个 CPU，再决定是否跳过次级 CPU 启动。

## 5. 不建议做的事

- 继续延长 `loader_return_after`（画面在 ≈72.1 s 已定型，等待时长与执行位置无关）。
- 反复重刷同一 SHA-256 的镜像并重拍（结论必然相同）。
- 在没有 527 之前证据的情况下继续堆 eMMC 寄存器写入。
