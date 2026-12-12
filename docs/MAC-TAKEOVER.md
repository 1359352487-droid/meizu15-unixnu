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

## 5. 下一步队列（按顺序执行，每项完成后提交）

1. 静态核对 577h 镜像内容：确认镜像里的 payload / 内核就是 577 探针版本
   （字节级，而不是只看 CI 结论），排除"镜像里根本没有探针"这一类。
2. 反解 `kernel-6cdae807.efi-lzma` 与 payload FV，确认
   `rpm 577 result` 等字符串确实存在于内核二进制中，并定位 577 探针函数入口。
3. 核对 `loader_return.c` 的日志窗口：确认探针输出会不会在窗口关闭后才写，
   或者被后续 checkpoint 覆盖（历史上出现过"日志窗口边界"问题）。
4. 按本地链重建一轮可复现镜像（`scripts/local/build-round.sh`），与 CI 产物做哈希对照，
   确认本地链在本机能产出等价镜像。
5. 给出下一步最小改动方案，交操作者真机一次性临时启动。

## 6. 边界

- 只用 `fastboot boot` 临时启动，不写分区，不跑 `flash_all`。
- 每次新镜像只启动一次，先准备拍照/录像。
- 启动到 UEFI 日志 ≠ eMMC 成功 ≠ iOS 启动成功。
