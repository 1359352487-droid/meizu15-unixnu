# 本地构建与 GitHub Actions 速度核对（2026-12-12 更新）

## 当前结论（2026-12-12）

本机已搭好 XNU + EDK2 构建环境，并成功生成含当前内核、ADT、launchd 和 `rd=md0` 配置的 Meizu 15 `boot.img`。最近一次本地完整暖构建用时 **53 秒**（XNU 5 秒、payload/EDK2 38 秒、整轮计时 53 秒）。首次干净 XNU 编译用时 **130 秒**，产出 17,430,856 字节 arm64 Mach-O。

同一提交 `e1946065` 触发的 GitHub payload workflow 全部成功，full job 用时 **4:04**；下载该 run 的 5.32 MB boot artifact 用时 **2:22**，合计已观测阶段为 **6:26**。本地暖构建为 53 秒，约快 7.3 倍。两边内核输入并非同一字节（GitHub payload 使用提交中的 `inputs/kernel.macho`，本地一键链现场编译 HakiOS/XNU），因此这是链路速度对照，不是相同二进制的严格基准。它也不含 GitHub 提交/排队/派发时间。新环境首次下载和构建工具链的时间另计。

## GitHub 历史基线（2026-12-09）

| 阶段 | Actions run | 代码提交 | 开始 → 结束（UTC） | 用时 | 产物 |
|---|---:|---|---|---:|---:|
| XNU 内核 | [48355206353](https://github.com/1359352487-droid/meizu15-unixnu/actions/runs/48355206353) | `6cdae807` | 2026-12-09 16:55:42 → 16:59:51 | 4:09 | `meizu15-kernel`，5,880,953 B |
| UEFI payload | [48365738134](https://github.com/1359352487-droid/meizu15-unixnu/actions/runs/48365738134) | `cd368756` | 2026-12-09 17:46:32 → 17:51:20 | 4:48 | `meizu15-uefi-payload-debug-full`，5,342,427 B |

两次运行不是同一提交，也不是由同一内核 artifact 串起来的完整轮次；这里只保留为历史作业参考。历史 debug-full ZIP 下载实测为 333.75 秒；2026-12-12 对同提交最新 artifact 的下载更快，见下节。

## 同提交 GitHub 运行与下载（2026-12-12）

提交 [`e1946065`](https://github.com/1359352487-droid/meizu15-unixnu/commit/e1946065dad48ffdd78a334c1f0d7b04ef2755a0) 触发的三个 Actions run 均成功：

| workflow | run | 运行耗时 | 结果 |
|---|---:|---:|---|
| `build-meizu15-fix` | [48832925589](https://github.com/1359352487-droid/meizu15-unixnu/actions/runs/48832925589) | 2:06 | success |
| `build-meizu15-edk2msm` | [48832925280](https://github.com/1359352487-droid/meizu15-unixnu/actions/runs/48832925280) | 2:03 | success |
| `build-meizu15-uefi-payload` full job | [48832925195](https://github.com/1359352487-droid/meizu15-unixnu/actions/runs/48832925195) | 4:04 | success |

full payload artifact `16548677548` 为 5,320,950 B；本机密钥只用于向 GitHub API 申请签名下载，实际传输 **141.997 秒（2:22）**。ZIP CRC 检查通过，SHA-256 为 `2a1222e3cdc7defb58f4dd0b87c5ddbc8709781a80f7a4417d8030442d1396a9`。payload 构建加下载为 6:26；从提交到下载还要加 workflow 排队与派发时间，未计入。

## 本地构建实测

- 主机：macOS 15.8.3、x86_64、12 logical CPU、16 GiB RAM；本地 XNU 使用 `-j6`。
- XNU 8796.121.2 首次全量构建实测 130 秒，`mach.development.bcm2837` SHA-256 `9fb61f9def829a11459bc74ee58ab7633c2a900f5e2ecd89cf65e921e2981284`。make 最后仍因 HakiOS 已知的 `check_all_exports` 返回 2，但链接的 Mach-O 已生成并通过文件类型检查。
- 最终成功的完整暖构建命令：`scripts/local/build-round.sh speed-final-20261212`；内核阶段 5 秒、EDK2 阶段 38 秒、总计 53 秒。产物 `out/local/boot-meizu15-payload-speed-final-20261212.img`，8,728,576 B，SHA-256 `1e5e0fec5eb03276edd4315fd5ec6db925b45794baa08a74b9ef7a9610a3b8cc`。
- 内核先按 DarwinBoot 接受的 EFI LZMA 格式压缩为 4,378,864 B。ESP 为 16,711,680 B，SHA-256 `9b1408a38a0880a33848fdee59f9e1295ad12fca92fd338ffefe12ddfa059fb9`；FAT 几何检查通过。读回其 FAT body 后，内含 kernel、ADT、launchd、`unixnu.toml`，kernel/ADT/launchd 的哈希分别与构建输入一致。
- 外层镜像已由 `check_payload_fv.py` 解开并找到目标 Freeform 文件；UEFIExtract 报告中该文件的 Raw section 解出了上述 16,711,680 B FAT image。仓库外层验证脚本针对该原始 Raw section 返回非零，因此我直接用其解出的实际 body 交给仓库 `fat_ls.py` 读回校验。静态文件检查不能证明手机已启动；本轮未执行 fastboot 或手机验收。首次只读检查发现 ADB unauthorized；2026-12-12 01:38（Asia/Shanghai）再次检查时已授权并列为 `device`，Flyme 已启动，前台为 launcher，屏幕电源为 OFF、wakefulness 为 Dozing。这个状态没有提供新镜像的启动结果。
- 旧文档“本地约 13 分钟”是另一台 macOS 12 VM 上的历史数值；本次当前主机的暖构建为 53 秒，干净内核构建为 130 秒，不能把二者的缓存条件混为一谈。

## 环境与工具链

工具链和两份上游源树都放在本机 Codex `work/` 目录，不进 EFI 或主项目文件树。EDK2 源码与子模块按仓库 pin 下载；AArch64 binutils 2.41 源码在 macOS 15 上遇到 zlib 和旧 bison 兼容问题，改用系统 zlib、关闭 gprofng 后构建可用交叉链接器。尚未进行手机启动验收或任何 EFI/固件写入。

下一轮如果要做严格对照，应把本地和 GitHub 固定到同一源码提交，并分别记录 clean build、warm build、artifact 下载及镜像落盘时间；GitHub run 还要把排队与两段 workflow 的提交/派发时间计入。
