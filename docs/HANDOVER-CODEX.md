# 交接记录：XNU 移植到魅族 15

写给完全没有上文记忆的接手者。读完应该能：看懂屏幕、跑通一轮构建、知道下一步做什么、不重复已经排除的尝试。

- 最后更新：2026-11-29
- 仓库：`https://github.com/1359352487-droid/meizu15-unixnu`（分支 `main`，HEAD `ea0fcd4a`）
- 设备：魅族 15（M8810，SDM660 / Kryo 260，4 GB，1080×1920，eMMC），序列号 `881QAESM95THY`
- 工作目录：`E:\DSH文件`，仓库在 `E:\DSH文件\meizu15-unixnu`

---

## 1. 目标

把 Apple 开源的 XNU（`xnu-8796.121.2`，iOS 16.x 内核）跑在魅族 15 上，最终目标是起 `launchd` 与 SpringBoard。

启动链：

```
BootROM → ABL → UEFI（edk2-msm 派生，含 DarwinBoot 驱动）
        → ESP 里的 Meizu15Launcher（BOOTAA64.EFI）
        → DarwinBoot 装载 kernel.macho 并跳转
        → XNU
```

**关键前提：kernel 是"裸跳"，没有 Apple 的 iBoot。** 所以 Apple platform expert 的数据结构不存在，一批 Apple 专属初始化必须跳过（见 §3.1）。

分层目标：

| 层 | 内容 | 状态 |
|---|---|---|
| L1 | 内核打印、建 VM、起调度器 | ✅ 2026-11-22 |
| L1.5 | 跑完 `kernel_bootstrap_thread()`，进 `bsd_init()` | ✅ 2026-11-28 |
| **L2（P2）** | **根卷挂载 + `bsd_init()` 走完** | 🔄 **当前，见 §2** |
| L3 | `launchd` / SpringBoard | 未开始 |
| L4 | 显示、触摸、GPU、音频、WiFi、蜂窝 | 未开始 |

---

## 2. 当前进度（精确到探针编号）

### 2.1 探针机制

内核里插了 `loader_checkpoint(n)`：

- **命中**（`loader_stub_slot[2] == n`）→ 立刻经返回桩跳回固件 → 屏上 `ret 1 reason 2`
- **不命中** → 写一行日志，继续执行
- **60 秒超时**（`loader_return_after=60`）→ orderly 返回 → `reason 0`

屏上判据：

```
ret 1 reason 2 log D0BB89A0+592 ctx CAF64098
     ^        ^
     |        +-- 2 = 命中返回；0 = 超时（卡住了）
     +-- 1 = 返回桩执行过；0 = 桩没跑

CP req 93 slot2 93 D0004000 RUN ADFA0000 @ D00
        ^         ^
        |         +-- 内核真正比较的字（必须等于 CP req）
        +-- launcher 解析出的 checkpoint=，十六进制

slot1 D137C000 slot3 10C900000 3000000
      ^                ^
      |                +-- Address - Kernel.Base（PA−VA）
      +-- 返回桩物理地址 = Address + Used
```

### 2.2 已经验证到哪一步

```
kernel_bootstrap_thread
  100-129  HakiOS / arm_vm_init / pmap                ✅ 命中过
  130-139  kernel_bootstrap 尾部                      ✅ reason 2
  140-146  arm_vm_prot_finalize                       （未单独测）
  150      bsd_init() 第一条语句                       ✅ reason 2
  153      throttle_init() 之后                        ✅ reason 2
  154      kauth_init() 之后                           ✅ reason 2
  155      bsd_bufferinit() 之后                       ✅ reason 2
  156      IOKitInitializeTime() 之后                  ✅ reason 2
  ── vfsinit() 内部，见 §2.3 ──
  147      vfsinit() 返回                              ✅ reason 2
  ── 147 之后还有 120 个调用，见 §2.4 ──
  172      kminit() 之后                              ❌ 不命中，且无 ret 行 → 已跳过 kminit
  149      inittodr / 挂载循环之前                     未测到
  151      vfs_mountroot() 之前                        未测到
  152      挂载成功 + load_init_program                未测到（这就是 P2 判据）
```

### 2.3 `vfsinit()` 的 vfsconf 表（从内核里读出来的）

`vfsconf` 是 `struct vfstable *`，指向 0x60 步长数组，`maxvfsslots = 9`，`vfc_name` 在元素偏移 0。
循环里插了 `loader_checkpoint(160 + i)`。

| 探针 | 名字 | 真机结果 |
|---|---|---|
| 160 | `devfs` | reason 2 ✅ |
| 161 | `bindfs` | reason 2 ✅ |
| 162 | `ramfs` | reason 2 ✅ |
| **163** | **`hfs`** | **reason 0 ❌ 不返回 → 已跳过** |
| 164 | `apfs` | 隐含通过（165 命中） |
| 165 | `mockfs` | reason 2 ✅ |
| 166 | `routefs` | reason 2 ✅ |
| 167/168 | `<unassigned>` | 借用作尾部探针 |

循环之后：`170`（`vnode_authorize_init()` 之后）✅、`169`（`decmpfs_init()` 之前）✅、
**`decmpfs_init()` 不返回 → 已跳过**、`nspace_resolver_init()`、`vfsinit()` 返回 → `147` ✅。

### 2.4 147 之后到挂载的完整调用序列（反汇编，120 个调用）

```
147 checkpoint
kprintf, proc_uuid_policy_init, mcache_init, mbinit, restricted_in_port_init,
knote_init, eventhandler_init, aio_init, pthread_init, pshm_cache_init,
psem_cache_init, nwk_wq_init, dlil_init, socketinit, domaininit, iptap_init,
flow_divert_init, skywalk_init, necp_init, netagent_init,
memorystatus_freeze_init, memorystatus_init, sysctl_mib_init,
kprintf, **kminit**, checkpoint(172), **IOKitBSDInit**, dtrace_postinit, loopattach,
ether_family_init, cfil_init, pkt_mnglr_init, utun_register_control,
ipsec_register_control, netsrc_init, nstat_init, tcp_cc_init,
mptcp_control_register, net_init_run, inittodr, checkpoint(149),
IOFindBSDRoot, ..., checkpoint(151), **vfs_mountroot**, ...
```

关键地址（内核 VA，窗口 `0xD0004000`）：

| 符号 | VA |
|---|---|
| `_loader_checkpoint` | `0xFFFFFFF007475530` |
| `kminit` 调用点 | `0xFFFFFFF007807688` |
| `IOKitBSDInit` 调用点 | `0xFFFFFFF0078076c0` |
| `_vfs_mountroot` 调用点 | `0xFFFFFFF0078077f4` |

**`bsd_autoconf()` 被编译器内联**——镜像里没有任何 `bl _bsd_autoconf`，所以插在它函数体里的探针（174/175）永远不会执行。

---

## 3. 已放弃的方案

### 3.1 已跳过的内核调用（Apple 平台代码 / 缺硬件 / 不返回）

全部在 `scripts/ci/apply_nonapple_guards.py`，每个函数带证据注释。

| 调用 | 位置 | 为什么跳过 |
|---|---|---|
| `PE_init_cpu()` | `arm_init()` | 开源树无源码（`pexpert/pexpert/arm64/` 只有头文件），符号被 strip |
| `PE_init_iokit()` | `kernel_bootstrap_thread` 127→128 | 同上 |
| `PE_lockdown_iokit()` | 136→137 | 同上 |
| `OSKextRemoveKextBootstrap()` | 134→135 | 抛弃引导段只是优化，跳过只多占几 MB |
| `kperf_init_early()` | 138→139 | PMU 性能计数器；**且它会让整轮不返回** |
| `platform_stall_panic_or_spin(PLATFORM_STALL_XNU_LOCATION_BSD_INIT)` | `bsd_init()` 首行 | DEVELOPMENT 内核专属，读未初始化的 platform 数据，停下且超时 |
| `hfs` 的 `vfs_init()` | `vfsinit()` 循环 | 不返回（163 探针 reason 0）；P2 用 mockfs，不需要 hfs |
| `decmpfs_init()` | `vfsinit()` 尾部 | 不返回（169 命中、167 不命中）；压缩格式支持，P2 不需要 |
| `kminit()` | `bsd_init()`，147 之后 | 不返回且**关中断**（连 60 秒超时都不触发）；内核模块加载，P2 不需要 |

下一个嫌疑：**`IOKitBSDInit()`**（`checkpoint(172)` 之后）。它与 `PE_init_iokit` 同族，尚未验证。

### 3.2 已经证明走不通的技术路线（别再试）

| 试过的 | 结论 |
|---|---|
| `git clone --depth 1 <HakiOS>` | **必须 `--branch main`**——默认分支已改成 `common`（Kconfig 树，没有 `xnu/apply.sh`） |
| `git push` 推代码 | `github.com:443` 长期不通。**改走 GitHub API**（`scripts/ci/api_push_many.py`） |
| 看 CI run 是不是绿的 | 这个 workflow 有三处吞错（`\| tail \|\| echo`、`continue-on-error: true`、`if-no-files-found: warn`）。**只认 artifacts**；反过来红 run 也可能带完整内核（只是 Publish 那步挂了） |
| 手动 `workflow_dispatch` 触发构建 | token 没有 `workflow` scope，403。改 `scripts/ci/**` 里的注释来触发 |
| 改 `configs/**` 触发内核重建 | 不在 workflow `paths` 里，不会触发 |
| 认为 `INTSTACK_SIZE` 改大"无效" | 错。那次测量在 PAN 修复之前；改成 64×4096 后 96/97 立刻通过 |
| 猜 `machine_thread` 成员名 | `pc`、`act_cpudatap` 在本树都不存在，要用偏移（从 `_machine_load_context` 反汇编取：`act_cpudatap` = thread+0x1c8，`kstackptr` = thread+0x158） |
| `extern char BootCpuData[]` | 符号不存在（链接失败），用 `cpu_datap(0)` |
| `find(root, "osfrmk/arm/arm_vm_init.c")` | 路径是 **`osfrmk/arm64/`** |
| 认为 `S3_3_C4_C4_0` 是 Apple 专属 | 它就是 **`FPCR`**，ARMv8.0 完整支持 |
| 跳过 `ml_static_mfree` 保护 `loader_log` | 判断错了：`loader_log` 在 `__DATA`（镜像内部），不在被释放范围 |
| **把内核窗口挪到 `0xEC7E0000`**（`AllocateWindowInDram` 优先） | 窗口一挪，stub 跟着挪到 `0xEDB58000`，`loader_jump()` 的 `tcr_el1` 检查不过就**静默 ret**，所有 checkpoint 都不返回，白查十几轮。**窗口固定 `0xD0004000`**（map walker 优先） |
| **用 `replace(..., 1)` / `re.sub(..., count=1)` 改 `checkpoint=`** | 文件里注释也写过 `checkpoint=161`，会先命中注释 → 提交说 165、屏上仍是 199，白跑两轮。**必须用 `work/set_checkpoint.py`** |
| **靠日志内容定位** | `log D0BB89A0+48E` 里从头到尾只有固件自己写的 `DARWINBOOT: …`，内核的 `cp` 行从不出现；改成画尾部也只画到固件文本。**只用命中式探针（reason 2 / reason 0）** |
| **往 `bsd_autoconf()` 函数体里插探针** | 它被内联了，那些探针不会执行 |
| 以为 `147` 之后就是 `bsd_autoconf()` | 错。147 之后还有 120 个调用，`bsd_autoconf` 的内容被内联在中间 |

### 3.3 推倒过的四道墙（同一个模式：源码假设了 Apple 硬件有、ARMv8.0 没有的东西）

| # | 墙 | 根因 | 修法 |
|---|---|---|---|
| 1 | **PAN** | ARMv8.0 没有 PAN 寄存器（ARMv8.1 才有），`msr pan` 是未定义指令 | `scripts/ci/disable_pan.py` |
| 2 | **`TopOfKernelData` 的 `0x100` 尾巴** | 追加 return stub 后 `Used` 只按 16 字节对齐，`arm_vm_physmap_slide` 的 `orig_va` 不对齐 | `Used = ALIGN_VALUE(StubOffset + StubSpan, SIZE_16KB)` |
| 3 | **中断栈耗尽** | `pmap_bootstrap()` 的 prologue 要 ~0x240 字节，64 KiB 栈已用尽 | `INTSTACK_SIZE`/`EXCEPSTACK_SIZE` → 64×4096 |
| 4 | **设备树从未 rebase** | `PE_slide_devicetree()` 只在 `#if XNU_MONITOR` 分支里 | 在 `#else` 分支、第二次 slide 之后补 `SecureDTInit()` |

---

## 4. 下一步（按顺序）

### 第 0 步：确认 `kminit` 跳过有效

**已构建好、可直接刷的镜像**（2026-11-29 19:47 产出，已核对镜像内 launcher）：

```
out/ci-ea0fcd4a-boot.img       5,623,808 B
  launcher      checkpoint=172
  kernel.macho  4,266,954 B     ← 含 kminit() 跳过
```

刷它，看屏顶：

| 屏顶 | 含义 |
|---|---|
| `ret 1 reason 2` + `CP req AC` | 跳过有效，`bsd_init()` 继续往 `IOKitBSDInit` 走 |
| 又没有 `ret` 行 | 卡点在 `kminit` 之前（`kprintf` 或 `memorystatus_init` 之后那段） |

### 第 1 步：`IOKitBSDInit()`

`172` 命中后，`173`（`IOKitBSDInit()` 之后）是下一个判据。
**改完必须反汇编确认** `0x8076c0` 之后真的有 `bl _loader_checkpoint`（历史上 173 曾没插进二进制）。

若不返回 → 按 §3.1 的做法注释掉它。

### 第 2 步：摸到挂载

依次请求 `149`（`inittodr` 之后）→ `151`（`vfs_mountroot` 之前）→ **`152`（挂载成功 + `load_init_program`）**。

**`152` 命中 = P2 达成**：mockfs 根卷挂上了。

### 第 3 步：P3

根卷挂上后是 `load_init_program(p)` → exec `launchd`。那里会碰 AMFI / 代码签名 / `__TEXT` 映射，是全新的战场。

---

## 5. 环境与操作

### 5.1 路径与凭据

| 项 | 值 |
|---|---|
| 工作目录 | `E:\DSH文件` |
| 仓库 | `E:\DSH文件\meizu15-unixnu` |
| GitHub token | `C:\Users\54714\Documents\deepseek-harness\default-workspace\.gh-token` |
| adb / fastboot | `C:\Users\54714\Desktop\搞机工具箱9.91\` |
| 设备序列号 | `881QAESM95THY` |

`api.github.com` 可达，`github.com:443` 不通——所有 git 操作走 API。

### 5.2 两条 CI 工作流

| 工作流 | 触发条件 | 耗时 | 产物 |
|---|---|---|---|
| `build-meizu15-xnu-hakios-v2.yml` | 改 `scripts/ci/**` 或 `kernel/sdm660/**` | ~12 min | `meizu15-kernel` |
| `build-meizu15-uefi-payload.yml` | 改 `edk2-msm-overlay/**` 或 `inputs/**` | ~8 min | `meizu15-uefi-payload-debug-full`（`boot.img`） |

`build-meizu15-xnu-hakios-v2` 的 `Publish to a Release` 步骤一直失败（`gh release create`），**artifact 照常产出**，`conclusion: failure` 不必慌。

### 5.3 改探针参数（8 分钟一轮，改 launcher）

```bash
cd /e/DSH文件 && python work/set_checkpoint.py 172
```

它只改 `Request.BootArgs` 那一行，推送后**回读校验**，并同步本地文件。

### 5.4 改内核探针（约 20 分钟一轮）

1. 改 `scripts/ci/apply_nonapple_guards.py`（加 patch 函数 + 在 `main` 里接线）
2. 用 tempfile 做幂等自测（脚本里每个函数都有现成自测，照抄）
3. `python -m py_compile scripts/ci/apply_nonapple_guards.py`
4. `python scripts/ci/api_push_many.py "消息" <显式路径...>`
5. 等内核工作流 → 拉 `meizu15-kernel` → EFI LZMA 打包 → 推 `inputs/kernel.macho` → 触发 payload

LZMA 打包格式（`work/fetch_kernel.py` 里有实现）：

```python
filters = [{'id': lzma.FILTER_LZMA1, 'lc': 3, 'lp': 0, 'pb': 2, 'dict_size': 1 << 24}]
packed = bytes([0x5D,0,0,0,1]) + struct.pack('<Q', len(macho)) + lzma.compress(macho, format=lzma.FORMAT_RAW, filters=filters)
```

（5 字节属性 + 8 字节原始大小 + raw 流）

### 5.5 刷机

```bash
BOX="C:/Users/54714/Desktop/搞机工具箱9.91"
"$BOX/adb.exe" -s 881QAESM95THY reboot bootloader
sleep 25
"$BOX/fastboot.exe" -s 881QAESM95THY boot out/ci-<sha>-boot.img
```

`fastboot boot` 只写内存，不碰 eMMC，**可逆**。`adb devices` 为 0 时先请用户插线。

### 5.6 读屏

唯一观测通道是**用户拍屏**。要能看清：第一行 `ret …`、`CP req …` 大字行。
屏上 `cmdline:` 行是判断"是不是新镜像"的可靠依据（看 `checkpoint=` 的值）。

---

## 6. 判读速查

| 屏上 | 含义 | 动作 |
|---|---|---|
| `ret 1 reason 2` + `CP req <期望>` | 探针命中 | 目标达成，往下走 |
| `ret 1 reason 0` | 60 秒超时，卡住但中断开着 | 二分插探针逼近 |
| **没有 `ret` 行**，只有 `CP req …` | 卡住且**关中断**，或返回桩没跑 | 同上，属于"更硬的卡" |
| `CP req X` ≠ 你设的值 | launcher 没更新 | 用 `set_checkpoint.py` 重设并回读 |
| `slot2` ≠ `CP req` | slot 写入失败 | 极少见，查固件窗口/stub 逻辑 |
| `cmdline:` 里没有你设的 `checkpoint=` | 镜像不是那一版 | 重新构建 payload |

---

## 7. 工具与文档索引

| 路径 | 用途 |
|---|---|
| `work/set_checkpoint.py` | **改 launcher 参数并回读校验**（唯一正确做法） |
| `scripts/ci/api_push_many.py` | 一次提交多文件（走 API） |
| `work/fetch_kernel.py` / `fetch_payload.py` | 等 CI 并下载 artifact |
| `scripts/ci/apply_nonapple_guards.py` | **所有内核补丁与探针**，每函数带证据注释 |
| `edk2-msm-overlay/DarwinBootPkg/Driver/DarwinBoot.c` | 固件：窗口分配、return stub、屏上诊断 |
| `edk2-msm-overlay/Platform/Meizu/sdm660/Meizu15Launcher/Meizu15Launcher.c` | 启动参数（`Request.BootArgs`） |
| `docs/CONTINUE-HERE.md` | 更长的项目日志（历史证据、早期决策） |
| `docs/LOCAL-CHAIN.md` | 本地构建链（macOS 虚拟机，13 分钟一轮，已验证能起内核） |

---

## 8. 一句话

内核已经跑完 `kernel_bootstrap_thread`、进了 `bsd_init()`、穿过整个 `vfsinit()`（跳过 `hfs` 与 `decmpfs_init`），
现在卡在 `kminit()`（已跳过，待验证）。**下一个路标 `IOKitBSDInit()`，再往后三步就是 `vfs_mountroot()` —— mockfs 根卷第一次被真正挂载，那就是 P2。**
