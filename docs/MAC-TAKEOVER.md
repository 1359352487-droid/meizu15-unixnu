# macOS 本地接手记录（2026-12-12）

本文件记录 Meizu 15 handoff 包在新 macOS 主机上接手后的每一步操作与判读，
每完成一项就提交并推送到本项目仓库，保持 GitHub 记录与本机状态同步。

## 1. 接手包校验

| 项 | 值 |
|---|---|
| 归档 | `Meizu15-mac-handoff-20261211.zip`（241,875,414 字节） |
| 期望 SHA-256 | `b5ccdb020a6dfb011727ea7f18b7dd7a452b3e2dce4bebb1fea98683758d3485` |
| 实测 SHA-256 | `b5ccdb020a6dfb011727ea7f18b7dd7a452b3e2dce4bebb1fea98683758d3485` |
| 结果 | 一致 |
| 解出 | 585 个文件，278 MB，根目录 `Meizu15-mac-handoff-20261211/` |
| MANIFEST 关键哈希 | 577 镜像 `084703625…0712fe3`、打包内核 `1251dae845…2d5f8` |

## 2. 本机环境（与 docs/LOCAL-CHAIN.md 里那台虚拟机的差异）

| 项 | 原本地链 | 本机 |
|---|---|---|
| macOS | 12.7.6 虚拟机 | 15.8.3（24H241） |
| 架构 | x86_64 | x86_64 |
| 核数 / 内存 | 8 / 8 GB | 12 / 16 GB |
| Xcode | 只有 CLT（clang 14） | 只有 CLT，`/Library/Developer/CommandLineTools` |
| Python | 系统 3.x | 3.9.6 |
| adb / fastboot | 有 | **没有**（真机判读仍要人工：拍屏 + 手动 fastboot） |

结论：构建侧比原虚拟机宽裕，但没有 platform-tools，本轮不驱动真机；
真机动作仍由操作者执行或另行安装 platform-tools。

## 3. 只读体检结果（未修改任何文件）

| 检查 | 命令 | 结果 |
|---|---|---|
| 工作树状态 | `git status --short --branch` | `## main...origin/main`，28 项改动（20 改 + 8 未跟踪） |
| 分支一致性 | `git rev-parse HEAD origin/main` | 都是 `fb66789ae0600e4d763802bb8586a005164c0ebf` |
| Shell 语法 | `bash -n scripts/local/*.sh scripts/build-esp.sh` | 5/5 通过 |
| Python 编译 | `python3 -m py_compile scripts/ci/*.py scripts/local/*.py` | 全部通过 |

按 README-MAC.md 的要求：**没有**执行 `git reset` / `git clean`，未提交改动原样保留。

## 4. 仓库与真机状态（接手时点）

- 仓库：`github.com/1359352487-droid/meizu15-unixnu`，远程 `main` 已到
  `973eb4391c2165a39392ca60cf5806ebe21149ed`，本地工作树停在 `fb66789`，
  远程共 88 个分支（`codex/meizu15-emmc-command568…577h` 系列齐全）。
- 设备：Meizu 15 / `881QAESM95THY`，当前阶段 eMMC 初始化（checkpoint 577）。
- 577h 镜像 `meizu15-cd368756-emmc-command577.img`（`084703625…`）已临时启动过一次，
  `boot_args = -v loader_return_after=900 checkpoint=577 rd=md0`，开机日志可见
  `checkpoint 577 delta 00000010C9000000`，但
  `rpm 577 result` / `pin result` / `core after` / `reset result` / `sd cmd1 status` / `sd ocr`
  全部缺失，约 3.5 分钟后自行返回 Flyme。
- 因此 577 硬件结果仍是**未知**，不能记为成功。

## 5. 工作队列与状态

| # | 项 | 状态 |
|---|---|---|
| 1 | 静态核对 577h 镜像内容（payload / 内核是否就是 577 探针版本） | ✅ 完成，哈希三级一致 |
| 2 | 反解内核、确认探针字符串与调用点 | ✅ 完成，`_meizu_emmc_clock400k_probe` 存在，唯一调用点在 `_bsd_autoconf` |
| 3 | 核对日志窗口与 checkpoint 语义 | ✅ 完成，`reason 0 / last cp 526` 说明 577 未命中 |
| 4 | 定位 577 未执行的真因 | ✅ 定案：卡在 `GenericARMCPU::run()` 的 `processor_start()` |
| 5 | 把 577 探针调用点前移到 `bsd_init()` 之前（三处：74 / 127 / 130） | ✅ 完成，CI 内核 `4372c68d…` 四个调用点已核对 |
| 6 | 用 578 内核出镜像并交操作者一次 `fastboot boot` | 🔄 镜像分支 `codex/meizu15-emmc-command578-payload`，run 48971243902 |
| 7 | 按本地链重建一轮镜像（可选，替代 CI） | ⬜ 待做（本机缺 LLVM/HakiOS/edk2 工具链） |

第 1–4 项的完整证据、反汇编地址与复核命令见
[`ANALYSIS-577-NOT-REACHED-20261212.md`](ANALYSIS-577-NOT-REACHED-20261212.md)。

一句话结论：577 探针从未执行，`checkpoint 577` 只是请求值；内核最后到达
`last cp 526`（`processor_start()` 里），`bsd_init()` 都没开始。延长
`loader_return_after` 或重拍同一镜像不会得到寄存器结果。

## 6. 边界

- 只用 `fastboot boot` 临时启动，不写分区，不跑 `flash_all`。
- 每次新镜像只启动一次，先准备拍照/录像。
- 启动到 UEFI 日志 ≠ eMMC 成功 ≠ iOS 启动成功。
