# 577 探针在真机上从未执行：证据、根因与下一步

2026-12-12，macOS 本机接手后对 `meizu15-cd368756-emmc-command577.img`
（SHA-256 `0847036253549d9cfcac51d2acf99ced14f5db421962a8cd462dcdd6eb712fe3`）
做了二进制级复核。结论先说：

**577 探针（`meizu_emmc_clock400k_probe`）没有执行，一次都没有。
内核在 `GenericARMCPU::run()` 的 `processor_start()` 里停住，最后一个 checkpoint 是 526，
而 577 的调用点在 `bsd_autoconf()` 里，排在 526 之后很远。
继续延长 `loader_return_after` 或重拍同一镜像都不会有寄存器结果。**

## 1. 现场证据（照片，不是推断）

`diagnostics/hardware-photos/MVIMG_20261210_012505.jpg`（577f）与
`MVIMG_20261210_020807.jpg`（577h）两张面板照片，判读区内容完全一致：

```
ret 1 reason 0 last cp 526 log D0BC09A0+800
x3 000000000000020E  x4 00000022A51A251A
x5 00000000D138C000  x6 0000000000000000
x7 000000000000020E
slot magic 54535244C554E58 stub 00000000D138C000
checkpoint 577 delta 000000010C9000000
```

逐条含义：

| 项 | 值 | 含义 |
|---|---|---|
| `reason 0` | orderly end | 内核走的是 `loader_return()` 的正常返回，不是 checkpoint 命中（那是 reason 2） |
| `last cp 526` | 526 | 内核最后到达的 checkpoint 是 526，之后一个都没到 |
| `x3 / x7` | `0x20E` = 526 | 与 `last cp` 自洽 |
| `log D0BC09A0+800` | 2048 字节 | 裁剪后的日志窗口（`LOADER_RETURN_TAIL 2048`） |
| `checkpoint 577` | 请求值 | 只是 boot-arg 里请求的号码，**不是命中的号码** |

日志尾巴（面板第 6 行起，只画最后 448 字节）里能读到的内容：

```
last cp 526
v 18446744005119502112
v 18446744056059854640
v 18446744005119502112
v 18446744005119502112
v 31337
v 166
setUserImageMemoryAttributes - 0x0000000CA240000 - ...
setUefiImageMemoryAttributes - 0x0000000C9F40000 - ...
[ 38.525487]: cpu_signal failed in DebuggerXCallEnter     ← 反复出现
[ 38.525492]: cpu_signal failed in DebuggerXCallEnter
[ 38.525496]: cpu_signal failed in DebuggerXCallEnter
```

`last cp 526` 出现在日志里，说明这是内核自己写的 `loader_last_checkpoint`；
`cpu_signal failed in DebuggerXCallEnter` 的密集重复说明次级 CPU 起来之后一直在
`DebuggerXCallEnter` 里失败重试。

## 2. 二进制级复核（本机，可复现）

从镜像里解出的内核与 `kernel-6cdae807.efi-lzma` 一致：

```
镜像  -> boot header(4096) -> gzip -> FV 33,554,432 B
kernel-6cdae807.efi-lzma  -> LZMA1 raw(lc3 lp0 pb2, dict 16 MiB) -> 16,320,720 B
解出 Mach-O SHA-256 69c15394414605d923a87bf2dda7798e942c8e3003b91a1718f99600e1b49bb4
（= state.json 的 kernel_raw_sha256，= MANIFEST 的 packed_kernel_sha256 解压结果）
```

符号与调用点（`llvm-objdump -d`，地址为内核链接地址）：

```
fffffff007477c60  _meizu_emmc_clock400k_probe          ← 577 探针本体

调用点只有一个：
fffffff007810aac  mov  w0, #0xaf            ; 175   ← kminit 之后的 checkpoint
fffffff007810ab0  bl   _loader_checkpoint
fffffff007810abc  ldr  x8, [x19, #0x10]     ; slot[2] = 请求的 checkpoint
fffffff007810ac0  cmp  x8, #0x22c           ; 556
fffffff007810ac4  b.eq ...
fffffff007810ac8  cmp  x8, #0x22d           ; 557
fffffff007810ad0  cmp  x8, #0x22e           ; 558
fffffff007810ad8  cmp  x8, #0x22f           ; 559
fffffff007810ae0  cmp  x8, #0x241           ; 577
fffffff007810ae4  b.ne 0xfffffff007810aec
fffffff007810ae8  bl   _meizu_emmc_clock400k_probe   ← 只有请求 577 才进
```

这段代码位于 `_bsd_autoconf`（`0xfffffff007810a90`）里，也就是 `bsd_init()` 的
后半段。而照片上的 526 在完全不同的地方：

```
fffffff007a54da8  __ZN13GenericARMCPU3runEv:
fffffff007a54db8  mov  w0, #0x20e            ; 526
fffffff007a54dbc  bl   _loader_checkpoint
fffffff007a54dc0  ldr  x0, [x19, #0xa0]
fffffff007a54dc4  bl   _processor_start      ← 卡在这里
fffffff007a54dc8  mov  w0, #0x20f            ; 527（tail call，永远没执行到）
fffffff007a54dd4  b    _loader_checkpoint
```

**顺序结论**：`GenericARMCPU::run()`（cp 526/527）在 CPU 平台驱动启动阶段，
`bsd_autoconf()`（cp 175 起、577 探针所在）在 `bsd_init()` 里，晚得多。
`last cp 526` 意味着 `processor_start()` 没有返回，527 都没打成，
`bsd_init()` 根本没开始，577 探针自然一次都没被调用。

## 3. 为什么三个版本都一样

577f / 577g / 577h 三次启动的差别只在 payload/launcher 的等待时间与 LZMA 内核小改动，
探针调用点都在 `bsd_autoconf`。阻塞点在更早的 `processor_start`，所以三次结果必然相同：
`reason 0`、`last cp 526`、没有寄存器结果。延长 `loader_return_after`
（180 → 420 → 900 秒）只改变等待时长，不改变执行位置，也不可能等到结果。

## 4. 下一步（按优先级）

1. **先把阻塞点修掉，再谈 eMMC**：`processor_start()` 不返回 + `cpu_signal failed in
   DebuggerXCallEnter` 密集重复，是本轮真正的故障。用 checkpoint 527 之后的探针确认
   `processor_start` 的返回路径，或直接用 `x3/x4/x5` 判读它在等哪个 CPU/CIP 事件。
2. **如果只想先拿到 eMMC 寄存器结果**：把 577 探针的调用点前移到 `bsd_init()` 之前
   （例如 `machine_startup()` 尾部或 `kernel_bootstrap_thread()` 里），
   这样它不再依赖 `bsd_init()` 能走到 `bsd_autoconf()`。探针本体只做 MMIO/RPM/CMD，
   不依赖 BSD 子系统，前移是安全的。
3. **不要**再用延长 `loader_return_after`、重刷同一镜像、重复拍照的方式验证 577；
   画面在第 72 秒左右就已经定型（`delta 0000010C9000000` ns ≈ 72.1 s），
   之后的变化只有 BDS 覆盖屏幕。

## 5. 复核命令（本机可重跑）

```bash
# 1) 镜像 -> FV
python3 scripts/ci/unpack-bootimg-fv.py artifacts/latest-images/meizu15-cd368756-emmc-command577.img out.fv

# 2) 解编译打包内核并核对哈希
python3 - <<'EOF'
import lzma, pathlib, hashlib
p = pathlib.Path('diagnostics/emmc-command577/kernel-6cdae807.efi-lzma').read_bytes()
raw = lzma.decompress(p[13:], format=lzma.FORMAT_RAW,
        filters=[{"id": lzma.FILTER_LZMA1, "lc":3, "lp":0, "pb":2, "dict_size":1<<24}])
print(len(raw), hashlib.sha256(raw).hexdigest())
EOF
# 期望：16320720 69c15394414605d923a87bf2dda7798e942c8e3003b91a1718f99600e1b49bb4

# 3) 找探针调用点与 526 的位置
llvm-objdump -d --no-show-raw-insn kernel.bin | grep -n "meizu_emmc_clock400k_probe\|#0x20e\|GenericARMCPU3runEv" | head
```

## 6. 判读纪律（沿用）

- `checkpoint N` 出现在面板上只代表 **boot-arg 请求了 N**；命中与否看 `reason` 与 `last cp`。
- `reason 0` = orderly end，`reason 2` = 命中 checkpoint，其余 = 早期异常路径。
- 面板只画日志最后 448 字节；窗口本身裁剪到 2048 字节。想看更早的行，必须在更早的时刻录像。
