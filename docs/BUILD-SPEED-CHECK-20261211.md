# 本地构建与 GitHub Actions 速度核对（2026-12-11）

## 结论

现有数据不足以证明本地“编译 + 打包 + 下载”整轮快于 GitHub。仓库旧记录称本地整轮约 13 分钟；本次读取到的最近成功 Actions 作业分别为内核 4 分 09 秒、payload 4 分 48 秒。两项相加为 8 分 57 秒构建时间，尚未计入两阶段之间的提交、artifact 下载和再触发时间。GitHub artifact 下载需要认证，本机没有可用凭据，因此这次没有测出完整远程整轮时间。

按本次可取得的数据，只能说 GitHub 的构建作业时间低于文档中的本地整轮记录；不能据此判断端到端哪条链更快。旧交接资料估算 GitHub 全流程约 20–30 分钟，但该估算与这次读取到的近期作业时间不同，应以同一代码版本的实际端到端计时重新核对。

## GitHub 数据

| 阶段 | Actions run | 代码提交 | 开始 → 结束（UTC） | 用时 | 产物 |
|---|---:|---|---|---:|---:|
| XNU 内核 | [48355206353](https://github.com/1359352487-droid/meizu15-unixnu/actions/runs/48355206353) | `6cdae807` | 2026-12-09 16:55:42 → 16:59:51 | 4:09 | `meizu15-kernel`，5,880,953 B |
| UEFI payload | [48365738134](https://github.com/1359352487-droid/meizu15-unixnu/actions/runs/48365738134) | `cd368756` | 2026-12-09 17:46:32 → 17:51:20 | 4:48 | `meizu15-uefi-payload-debug-full`，5,342,427 B |

两次运行不是同一提交，也不是由同一内核 artifact 串起来的完整轮次；这里仅将它们作为近期作业耗时参考。GitHub API 可公开读取 run 和 artifact 元数据，但下载 artifact ZIP 返回 HTTP 401，因此没有把传输时间或下载大小误记为实测值。payload run 还生成了 20,602,654 B 的 `meizu15-uefi-payload` artifact；本次目标产物采用 debug-full ZIP 大小记录。

## 本机环境与复测限制

- 本机为 macOS 15.8.3、x86_64，仓库快照位于 Codex 工作目录。
- `scripts/local/build-round.sh` 所需的 `src/hakios-xnu-kernel-main`、`src/edk2-msm` 和 `$TMPDIR/m15root/launchd` 均不存在。
- 本地链要求的 `$TMPDIR/llvm`、`$TMPDIR/tools`、ACPICA 工具目录也不存在；当前仓库快照只带项目主仓库，没有本地链所需的完整源树和预装工具链。
- 因此本次没有启动本地全量构建，也没有拿无关的小型编译代替 XNU/UEFI 构建。
- `docs/LOCAL-CHAIN.md` 与 `docs/CONTINUE-HERE.md` 记录本地整轮约 13 分钟；该历史数值没有本次重测。

## 完成可比复测所需数据

要得出端到端结论，需在本机恢复 `scripts/local/build-round.sh` 引用的源树、工具链和 initrd；同时给本机 GitHub Actions artifact 下载提供认证。随后用同一源码版本，分别从构建开始计到可用 boot image 落盘，记录内核构建、payload 构建、artifact 下载、镜像校验各阶段耗时。
