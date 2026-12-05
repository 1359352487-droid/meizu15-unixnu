# Meizu 15 eMMC PIO transport preparation

This directory implements a polled CMD17 single-block read transport, native
MMC initialization/status command primitives, CMD8 EXT_CSD reads and a bounded
native-card enumeration sequence on an already prepared bus. It
is not registered with XNU and performs
no physical MMIO until a provider supplies callbacks. Passing model tests does
not prove the Meizu controller works.

Before connecting it to a controller, the provider must establish clocks,
regulators, reset state and pins. CMD17 additionally needs a selected card in
transfer state, 512-byte block length and correct capacity/addressing mode.
EXT_CSD needs native MMC transfer state and uses a fixed 512-byte register
transfer independently of the user-area sector size or known capacity.
The provider must serialize requests, enable
command/data status reporting, gate interrupt signals for polling, and provide
MMIO callbacks with correct widths, ordering, and an appropriate monotonic clock.
An error leaves recovery to the provider and invalidates the entire output,
including bytes read before a mid-transfer failure. Power-up sequencing,
controller recovery, power management, multiple blocks, DMA, GPT, XNU block-device
integration and writes are outside this transport.

The implementation checks command/data inhibit before issuing a request,
acknowledges only request-related W1C interrupt bits, rejects host/card errors,
handles block and byte addressing without overflow, and bounds polling even if
the supplied time source stops advancing. Except for BUSY/INVALID before a
request is issued, an error requires a recovered host/card state. The bounded polling fallback
does not prove the provider's delay/time implementation meets hardware timing.

`emmc_pio_command` accepts only CMD0/1/2/3/7/9/13/16 with command-specific
arguments. Response flags cannot be supplied by the caller. R3 deliberately
disables CRC/index checking and is not interpreted as an R1 status. R2 is
normalized most-significant word first using the standard SDHCI response layout;
providers must establish whether their controller has a response-layout quirk.
The four response words are committed only after success. CMD7 follows the
pinned native MMC reference's R1 selection and no-response deselection; callers
must separately establish ready/transfer state with CMD13 before reading data.
The interface exposes no programming, erase, partition-switch or high-speed
configuration command. CMD8 here means MMC SEND_EXT_CSD, not SD SEND_IF_COND.

`emmc_identify_card` runs CMD0 -> bounded CMD1 negotiation -> CID -> RCA ->
CSD -> card selection -> ready/transfer-state polling -> EXT_CSD -> a final
ready check. It publishes sector capacity and sector addressing only after
all gates succeed. Once an attempt starts, a failure invalidates the host's
capacity while leaving the caller's card-info output unchanged. Invalid
arguments perform no MMIO and leave the original host configuration intact.
Per-command timeouts remain unchanged; polling command attempts are limited
by their remaining stage budget. An iteration limit also bounds a stopped
time source. An initial BUSY before a command is issued can be retried in
the power/status loops; actual command/data errors require provider recovery.

Enumeration currently accepts sector-addressed native MMC with SPEC_VERS=4,
EXT_CSD revision>=3, compatible EXT_CSD structure, a selected user partition
and active 512-byte sectors. Known fields remain usable with a future EXT_CSD
revision. A selected boot/RPMB/GP partition, 4 KiB active data sectors or an
unknown layout is rejected, without changing partitions or guessing capacity.
The caller supplies the actual board-approved OCR voltage range and RCA,
establishes stable power/native pins (DAT3/nCS high), and sets a 100-400 kHz
identification clock before calling. No clock, power, reset-controller, bus
width, timing or persistent configuration is changed by this library.
CMD0 resets volatile card protocol state; it must not be issued on a bus in
use by another driver. No user-area programming or erase command is exposed.

The sequence and field meanings were checked against the separately pinned
MMC protocol sources in `protocol-reference.json`. These are reference facts,
not evidence that a Meizu board provider or actual card has been verified.
The host model executes the real command/PIO implementation, enforces ordering,
checks capacity publication, then reads the last valid block through CMD17.
It also covers invalid/unsupported formats, frozen/wrapping clocks, stage
budgets including command time, status transitions, host/card/data failures,
and C++ linkage to the C interfaces. Hardware validation is still required.

The command/EXT_CSD model additionally checks exact command encodings, golden
R2 response reconstruction, R3 OCR bits, initialization before capacity exists,
forbidden opcodes/arguments without MMIO, unchanged response output on error,
bounded frozen/wrapping-clock timeouts and EXT_CSD partial/error transfers.

Register meanings were checked against the public SDHCI register interface and
the pinned reference files below. The transport is newly written and does not
copy the platform driver's clock/regulator/DLL implementation:

- Reference repository: `LineageOS/android_kernel_qcom_sdm660`
- Reference commit: `af5601cec903cc8bb58a1f96f0742716af98b021`
- `drivers/mmc/host/sdhci.h` SHA256:
  `511df9defa0fdc168491b25b774c7b343df54df92ae46c57afce549ddf2b20a5`
- `drivers/mmc/host/sdhci-msm.c` SHA256:
  `435931a15e6c249f5275bf03ea744a0937214b8f9f59ad74a38526678467b9d8`

Host model verification:

```sh
cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -Ikernel/storage/emmc kernel/storage/emmc/emmc_pio.c \
  tests/emmc/test_emmc_pio.c -o $TMPDIR/test-emmc-pio
$TMPDIR/test-emmc-pio
```

The controller model verifies successful and simultaneous status events,
unaligned output and endian conversion, stale W1C clearing without consuming
card events, command/data/transfer timeouts, frozen and wrapping clocks,
command/data CRC errors, partial transfer errors, R1 errors, invalid requests
and byte-address overflow. It rejects unexpected register writes and checks
that the command is exactly CMD17 with read-only PIO configuration.


## 命令线和数据线的复位原语

emmc_sdhci_reset.h/c新增emmc_sdhci_reset_lines，供已供电、有接口时钟且独占访问的标准SDHCI控制器恢复使用。只对0x2f寄存器进行8位访问，允许CMD、DATA及两者组合（2、4、6），拒绝RESET_ALL。

发出复位前即废弃host.sectors和块寻址状态，成功只表示所请求复位位已清除，不能据此认为卡可读。参数错误、复位已忙及初读0xff不会发送复位，也不改host。复位超时或执行后错误保留容量失效状态；轮询有100ms上限和独立次数上限，应对冻结与回绕计时器。调用方须重新检查卡状态、板级恢复约束并枚举，才可恢复CMD17读取。

固定参考af5601ce的MSM驱动仍使用SDHCI标准复位入口，但控制器复位ALL会关卡总线电源，且存在CQE及厂商恢复处理。本模块不实现RESET_ALL、CQE或厂商复位变通；也不替代电源、时钟、引脚、总线宽度/时序、实际卡枚举或XNU块设备注册。尚未接入手机内核，不访问真实MMIO、不发送卡命令、不写存储。

测试覆盖真实8位回调顺序、邻接寄存器保持、复位位完成/不清除、读失败、迟到完成、冻结/回绕计时、容量失效及无效掩码，使用ASan/UBSan、C/C++链接和ARM64独立编译。模型通过不能报告本机控制器或介质已工作。


线复位模型现与真实emmc_pio.c联合链接：先用完整有效的PIO回调证明复位前读请求能够到达PRESENT_STATE，再检查复位成功、执行后错误、超时、冻结和回绕情形下，失效容量使CMD17读请求返回INVALID，输出、host和模型状态保持，且零PIO回调。此检查没有重新枚举或恢复卡就绪状态，也不属于真机介质验证。


## 只读GPT分区读取

emmc_gpt_read_verified_partition通过现有emmc_pio_read512读取指定的1起始条目编号。只发CMD17，不发卡写入、修复分区表或切换eMMC分区命令。要求已成功枚举的512字节用户区及独占、可用总线；不会建立板级供电、时钟或引脚状态。

接口严格要求保护MBR、两份GPT 1.0头和两份条目数组均通过CRC与介质边界检查，主备GUID、可用范围、条目格式及数组CRC一致。验证所有已用条目的基本范围/非零唯一GUID，以及目标与其他条目的重叠或唯一GUID重复。它不是非目标条目之间的全盘冲突检查器。损坏或单份GPT不会自动回退/修复。

支持128*2^n字节条目（128至4096）、1至4096条且数组不超过1MiB；超出支持范围明确拒绝，不截断。名称保留UTF-16代码单元，GUID保持盘上混合字节序，不作字符串字节序猜测。整次成功后才发布分区描述，空槽返回NOT_FOUND，失败保持调用方输出，PIO错误原样返回。容量/介质状态和错误恢复由串行化提供者负责。

此模块未选择iOS根卷，未解释APFS容器/卷或系统卷签名，未注册XNU块设备，也未接入手机。需要实际板级控制器读取、真实分区发现及后续文件系统验证，不能把主机测试当介质或iOS用户态完成。

主机测试使用Python标准库zlib生成独立CRC黄金介质，并联合真实PIO实现核对CMD17编码；覆盖主备CRC、边界、扩展条目、尾扇区填充、目标重叠/重复GUID、空槽、传输/数据已读后错误、畸形介质及失败原子输出。另有C/C++链接及ARM64独立编译。固定公开参考记录见gpt-reference.json，代码为本项目新写。


## 魅族15 SDCC1引脚配置原语

emmc_sdm660_pins.h/c实现已固定板型的active/sleep引脚状态与显式恢复。回调访问映射TLMM基址0x03000000内偏移0x99a000的32位寄存器，仅更新低17位。CLK/CMD/DATA驱动强度及四根信号上下拉来自保存FDT；RCLK没有声明驱动强度，不对其别名驱动字段再写一次。编码与来源见sdcc1-pins-reference.json。

提供者必须已建立正确Device映射、可用电源/接口时钟、总线错误处理，并跨整个调用、PIO和电源切换独占总线与共享寄存器。库不获取XNU锁、不建立MMIO映射、不启用时钟/调压器。写之前使host容量与块寻址失效，成功也不恢复卡就绪；后续必须由真实提供者恢复控制器/重新枚举。参数错误、初读错误或全1不会写入或改host，发出写后失败则保留容量失效。snapshot仅成功时发布；错误后不会自动回滚或重试硬件写。

写入后先执行提供者barrier再回读，只核验本模块字段；初始值、其他位和显式恢复语义均由模型覆盖。restore只取调用方保存的低17位，重新读取当前高位后合并，避免覆盖其他所有者的新状态；恢复也会使卡容量失效。读回一致只证明该寄存器模型/路径，不证明总线电气状态、RPM/GLINK供电、实际频率、控制器或介质可用。

ASan/UBSan测试独立逐引脚构造期望编码，覆盖512组随机初始值的active/sleep/恢复、无效参数、读写错误、回读不符与输出保持，验证容量在写回调前已失效；另验证C/C++链接和ARM64独立编译。本模块尚未接入手机镜像，也没有实际MMIO读写。


## SDHCI v5电源请求位的有界清除

emmc_sdm660_power_clear_captured处理调用方已捕获的低4位电源请求，仅通过8位回调读hc_mem+0x240、写hc_mem+0x248。固定参考驱动指出首个清除脉冲可能丢失，本实现最多写十次，每次提供者barrier后延迟10us再回读。只清除传入的捕获位，后到达的其他位保留并报告；同一位重复到达无法仅靠该状态寄存器区分，提供者须串行化请求生命周期。

report在初读有效后发布，写次数在调用写回调前计入，因为返回错误的写也可能已部分作用。失败保留最后有效状态及尝试次数供恢复，不能将错误当无副作用重新执行。初读失败/全1及参数错误不改host/report或写硬件。首读已无捕获位时直接成功，零写、不改host；否则首次写前使旧容量和寻址失效，失败不恢复。最多十次延迟合计100us是本函数请求的延迟量，并非包括回调耗时的墙钟上限；回调必须由提供者保证有界。

该接口只完成请求位清除，不写POWER_CTRL/成功ACK、不更新成功供电状态、不发卡命令、不建立GLINK/RPM、电源、时钟、引脚或中断驱动。真实供电提供者仍须按请求执行调压、引脚/IO电平及厂商pad处理，根据实际结果确认成功/失败。清除成功不代表上电完成、卡就绪或介质可读。尚未接入手机。

ASan/UBSan模型覆盖全部15种捕获掩码、1至10次成功边界、首脉冲丢失、持续不清除、所有写失败位置、读错误/全1、初始已清除、无效参数、新请求位保留、8位访问顺序、写前容量失效和部分失败报告；另有C/C++链接及ARM64独立编译。


## RPM电源通信消息编解码

rpm_message_codec.h/c是GLINK传输和真实调压器提供者所需的纯消息层。固定参考为af5601ce的drivers/rpmsg/rpm-smd.c（MSM_RPM_SMD构建项），不能用通用drivers/soc/qcom/smd-rpm.c替代。库按调用方明确选择的v0或v1编码32位KVP请求，支持1至16个非零且无重复键；小端布局、长度、V1的12位资源编号和active0/sleep1状态均显式检查，不截断。不决定调压器单位/模式、不聚合共享投票，也不分配或复用消息ID。

完整组帧后的应答解析严格验证版本、长度、类型及消息ID，再提交结果。V0支持canonical req头、msg#四字节ID及可选单个err KVP；V1支持ACK/NACK。拒绝拼接、截断、错版本和未知消息。decode返回OK只表示解析完成，调用方必须检查reply.kind，REMOTE_ERROR即使错误码0仍不是成功ACK。V0错误原文有长度，无NUL保证；不猜测其errno映射。应答本身没有资源身份，提供者必须将ID唯一关联到请求、通道和代次，处理超时、迟到应答及重连，不能仅因ID相等就发布供电成功。

编码使用局部完整帧，输入/容量错误不修改输出缓冲区与output_bytes；解析失败或ID错配不修改reply。所有byte读取无对齐要求、无内存分配。Python struct独立生成请求及ACK/NACK黄金帧，ASan/UBSan测试v0/v1、边界ID/set、全部截断长度、未对齐输入、重复key、V1编号溢出、远端拒绝及2048轮畸形帧；另有C/C++链接和ARM64独立编译。

协议版本不能从此库自动猜测。保存手机FDT的qcom,rpm-glink节点并未给出新参考探测器要求的qcom,rpm-smd版本寄存器节点，LDO资源也未声明新驱动要求的qcom,regulator-hw-type；因此参考默认版本或PMIC4/5模式值不等于本机现场已确认。qcom,set=3是DT请求集合位掩码，不是线set=3。真实GLINK/RPMSG通道、版本识别、PMIC类型/模式、共享投票聚合、供电状态机仍待实现/验证。此模块未接入手机，不发送任何电源或存储命令。


## RPM GLINK目录与环形访问计划

rpm_glink_layout.h/c提供纯解析/计算模块，不连接消息RAM。保存手机FDT声明旧qcom,glink-rpm-native-xprt绑定，消息RAM 0x00778000/0x7000，通知0x17911008掩码1、入中断INTID200。固定SDM660新驱动要求另一绑定与phandle，不能直接替换。旧绑定语义参考固定MSM8998仓库d152ec62，仅是同协议旧驱动参考，绝非SDM660魅族实际固件证据。

解析调用方稳定复制出的末256字节grt0目录，条目offset指向8字节读写索引，size表示其后的FIFO数据长度。两个已知目录项ap2r/r2ap必须唯一、8字节对齐、数据至少32字节；描述符与全部数据都必须在TOC之前，TX/RX区间不重叠。未知目录项不解释。目录数量限2至20，与旧参考一致。模块不重置head/tail、不复制共享数据或发通知，错误时输出保持。

TX/RX计划仅用调用方有序读取的索引计算最多两段偏移，禁止越界和不对齐。普通TX保留16字节（8字节满空区分加8字节READ_NOTIF保留），不是READ_NOTIF特殊发送接口；RPM负载仍须被正确封装为GLINK帧，不能直接塞FIFO。模型独立用数组枚举4至24个8字节单元的读写索引和请求长度，并覆盖极大uint32环绕，验证占用/空闲、保留区及失败输出保持。另验证TOC截断、重复项、描述符+数据边界、互相重叠与未对齐输入，配合ASan/UBSan、C/C++链接及ARM64独立编译。

实际传输还需要只读取得本机TOC、建立Device映射、索引所有权和屏障/缓存契约、FIFO提交、共享中断通知、版本/OPEN/OPEN_ACK控制、通道ID、intentless分片/重组、远端重启隔离及RPM请求代次。此模块未验证固件真实TOC，不实现上述传输，不发送任何电源消息；全套库仍未带起控制器或正式iOS存储。


## RPM单请求等待、超时及应答隔离

rpm_exchange.h/c联合实际rpm_message_codec，在提供者已建立的专用单请求RPM通道上编码/提交并等待完整匹配应答。库本身不实现GLINK/MMIO，不发送真实消息，尚未接入手机。提供者须保证全程串行、所有回调有界、帧组装完整及通道代次可靠；不用于会丢弃其他并发请求应答的共享接收队列。

session首次初始化从ID2开始，在每次发送回调之前消耗ID；失败发送也可能已部分执行，因此不重发、不回收、不回绕。到UINT32_MAX后明确耗尽，重连不重置session。generation必须是非零且单调唯一的本地通道代次，掉线、重连或远端重启均改变；收发前后不一致拒绝本次成功。合法旧ID帧计入unmatched，畸形帧终止请求，不尝试另一协议版本。超时检查包含收发回调耗时；支持uint64计数器回绕，冻结时用独立迭代上限结束。实际阻塞回调不能靠本库修复。

reply只在完整、ID匹配、代次一致且未超时的ACK/NACK后提交；NACK返回REMOTE_ERROR，即使远端错误码0也不能成功。其他失败保持reply；report有效后记录消息ID、资源、代次、发送尝试、接收次数和旧帧计数以供恢复。无效请求/回调/时间参数/编码输入不修改session、reply或report，也不调用提供者。返回0只表示匹配ACK，不能证明电压稳定、卡/时钟或控制器可用。

测试联合真实编解码检查请求资源/KVP，覆盖两版协议成功、NACK、旧帧、超时、冻结与计数器回绕、回调延迟、发送不确定失败、重连/掉线、畸形帧、ID耗尽与错误输出保持；另验证C/C++链接及ARM64编译。该新写状态机采用明确有界语义，不复制参考内核可能无限等待或未知消息ID当成功的策略。


## GLINK控制与intentless完整数据帧

rpm_glink_frame.h/c纯编码/解析版本1的VERSION/ACK、OPEN、OPEN_ACK、CLOSE/ACK、READ_NOTIF、SIGNALS及TX_DATA命令。每帧小端、8字节对齐；OPEN支持1至31字节ASCII名并追加NUL，不支持名称长度高位的迁移标识。数据帧最大256字节，采用riid=0、size_left=0的intentless整包语义；CONT、非零riid或续传明确拒绝。固定旧参考要求intentless发送完整提交，不盲目启用分片。来源范围见glink-frame-reference.json，旧MSM8998参考不等于魅族实际固件。

解码从稳定复制的连续流只消费一条完整帧，支持后续帧紧接；不足返回MORE且输出保持，畸形/未支持帧不得据此推进FIFO索引。填充字节不被当负载，接收允许任意填充值。命令字段、数据长度、名称终止和边界均显式核对，输出复制内容不保留输入指针。VERSION/ACK只解析版本，不自动接受features或完成协商；线上CID是对端的编号，不能直接作为本地CID使用。

此模块没有通道状态机、真实FIFO读写、head/tail提交、通知或硬件访问。OPEN双向握手、版本协商、CID映射、通道关闭/重启、硬件TOC确认及RPM协议/PMIC模式仍需提供者实现/确认。库只是为实际GLINK/RPM路径准备帧格式，不把编码成功当通道或供电成功。

ASan/UBSan测试独立构造线头，对所有1至256字节负载、OPEN边界、控制命令、截断精确大小分配、未对齐输入、畸形/未支持帧和失败输出保持进行校验；联合真实RPM编解码及环计划，演示RPM帧封装、跨FIFO尾部拆分/重建、解封和消息ID应答解析。另有C/C++链接与ARM64编译，所有既有存储回归一同执行。


## 单个RPM通道的GLINK握手状态机

rpm_glink_channel.h/c联合真实帧编解码，维护专用rpm_requests通道的版本1/零特性、local/remote CID与双向OPEN/ACK状态。零特性是明确支持的保守子集，不回显未实现特性；intentless须由板级提供者事先实际确认。解析VERSION/ACK、编码OPEN或收到一方OPEN_ACK都不等于ready，须本地VERSION/ACK实际提交、远端双方版本确认、本地OPEN实际提交且被确认、远端OPEN已接收并由本地OPEN_ACK实际提交。

prepare生成下一控制帧和不可复用token，只登记pending，不标成已发送；FIFO资源不足可确定无副作用后NOT_SENT取消，完整数据和索引真实提交后才SENT。部分写/索引提交/通知结果不确定时UNCERTAIN使通道失败，不自动重发。提供者必须全程独占并正确报告提交结果，状态机不能核实虚构的SENT回报。

incoming OPEN_ACK使用local CID；remote OPEN/DATA/SIGNALS/CLOSE使用remote CID。未ready的DATA、错误CID/名字/顺序、未支持特性/版本或畸形消息使通道失败，输入不完整MORE不推进；旧generation事件只返回STALE，不污染当前状态。关闭立即禁用DATA并生成匹配remote CID的CLOSE_ACK，关闭ACK有独立时限起点，不会因通道已运行超过原握手预算而立即超时。token、代次与CID分配由提供者契约约束，远端重启必须改变可靠代次，不能重新初始化掩盖旧帧。

本模块仅纯状态/编码，不读写真实共享内存、提交索引或通知中断，不建立XNU通道线程或RPM资源。超时仅在调用方传入now_us时检查，不会自行运行计时器；冻结时钟/调度失效还需外层有界轮询。通道ready不证明本机固件已握手、RPM应答或电压稳定。

实际ASan/UBSan测试联合GLINK帧及RPM应答编解码，覆盖本地/远端发起、OPEN与ACK交错顺序、尚未commit禁止ready、NOT_SENT重计划token不复用、UNCERTAIN失败、错CID、早到ACK、旧代次、不完整消息、超时/时钟回绕及长时间运行后关闭。C/C++链接、ARM64编译和原全部存储模型回归一同执行。实际Device映射/缓存/索引发布与门铃中断仍未接入。


## FIFO完整发送与不确定提交隔离

rpm_glink_fifo_tx.h/c用提供者回调执行普通完整帧发送：核对独占head和远端tail、保留16字节、按小端32位写数据（允许环绕）、屏障、发布head、屏障、回读head、通知，再检查代次。调用成功才可给通道状态机commit SENT；任何可能写入后的失败都封锁session，必须按UNCERTAIN处理，通知失败也禁止重发。BUSY零写。无效参数/不完整帧不回调，保持输出；READ_NOTIF专用保留区发送不支持。

session初始head只能在已隔离生命周期中真实捕获，不清空远端FIFO。所有对象互不重叠，输入帧稳定；唯一TX写者、Device映射、缓存/屏障、回调有界和异常报告由板级保证。生命周期变化与调用互斥，generation是失效检测，不能作为与远端重启互斥的锁。索引回读仅证明本地发布；notify成功不代表远端ACK、RPM成功或供电稳定。失败后的数据即便尚未发布也按不确定副作用封锁，库不做回滚或自动重试。

ASan/UBSan逐字节独立模型覆盖全部1至256负载和64个环起点（16384组），逐回调IO/代次变化、16字节保留紧边界、索引损坏/发布未生效、拒绝输入输出保持以及真实通道prepare/send/commit衔接。C/C++链接、ARM64编译和既有存储回归一同执行。本模块仍无真实MMIO回调、RX、门铃提供者或XNU连接，未访问手机。


## GLINK接收快照与消费提交

rpm_glink_fifo_rx.h/c增加单帧接收回调接口，复用FIFO访问提供者和真实帧解析器。先读取远端已发布head并获取屏障，在该快照内按8字节增量复制，最多272字节，不提前读取下一帧。空或不完整帧不推进tail；畸形/不支持帧封锁session，不能跳过未知协议。

完整帧复制后再次核对唯一读者的tail，屏障、发布tail、屏障并回读验证。只有READ_NOTIF在消费确认后通知远端。任何tail写尝试后的失败均视为不确定副作用并封锁；包括回读/通知失败。输出仅全部成功后发布，调用方不得因输出保持而重发或重置旧生命周期。generation只用于失效检测，不能代替远端重启互斥；超时和板级映射、缓存/屏障、异常报告仍由调用方负责。

独立黄金线内DATA覆盖1至256字节与64个起点，共16384个环；测试逐字节核对输出、非目标内存保持、发布快照后追加、下一帧不读、每个回调IO/代次故障、READ_NOTIF、截断/畸形、外部tail变化和实际通道版本接收。此模块未接真实MMIO、中断、完整握手或RPM调压器，不证明供电或介质可读。


## 双向GLINK传输连接与RPM调用

rpm_glink_transport.h/c将真实通道状态机、FIFO收发和rpm_exchange_u32连接。初始化仅验证已确认目录及初始索引边界，不读取TOC或重置远端。每个step最多接收一帧并提交一条控制帧，双向VERSION/OPEN实际提交和确认后才能ready。发DATA用本地CID，收DATA按远端CID校验，控制帧不作为RPM应答交给等待器。

TX空间不足且零副作用时取消prepare；部分写、索引或通知结果不确定会封锁整条链路。RX先确认tail消费，再更新通道；IO、错误CID、协议或代次变化停止，不丢帧继续。CLOSE立即禁用数据并尽力提交ACK。等待器使用导出的rpm_glink_transport_exchange_ops，保留消息ID、超时、迟到应答隔离和NACK语义；发送BUSY不自动重发，ID仍依等待器规则消耗。

联合测试以真实收发和RPM等待器驱动模拟对端，V0/V1、两种OPEN/ACK顺序和128个环起点共512组，逐字核对请求资源与KVP；覆盖控制通知、signals、错ID隔离、ACK/NACK、错误CID、CLOSE、冻结时钟超时、容量不足及逐FIFO回调故障。另检查C/C++链接和ARM64编译。调用方仍须定期调度非阻塞step，并用可靠预算限制整体握手等待。

真实魅族TOC/intentless、Device映射、缓存/屏障、远端重启互斥、门铃中断、可靠代次及CID分配仍由板级提供者建立。本模块未连接XNU或手机MMIO，也未实现PMIC资源单位、共享投票、电气验证和eMMC供电时序。匹配RPM ACK不能报告实际供电或介质可用。


## 只读TOC目录捕获

rpm_glink_toc_capture.h/c从调用方已建立的MSGRAM映射末256字节读取两份目录，各64次32位访问，前后屏障与代次检查。所有256字节一致后才由真实目录解析器检查布局，完全成功才发布快照，失败保持输出。不读取FIFO索引，不写任何地址，不发通知，也不执行自动重试。

提供者仍须正确Device映射、缓存/屏障、回调有界、独占生命周期和远端重启隔离。双读一致不能排除ABA或混合快照，不能代替互斥。返回成功只说明复制一致且参考格式有效，不证明本机协议版本、索引所有权或通道就绪；不能直接据此初始化传输会话。

测试验证128次精确32位目录访问、256个字节位置的变化、每个回调故障/代次变化、输出原子性、真实解析器的重叠/边界拒绝，以及极大映射长度的偏移算术；另检查C/C++链接与ARM64编译。没有真实手机MMIO访问。


## 原厂依据的LDO有效线上投票

rpm_ldo_votes.h/c聚合同一LDO资源的有效线上投票，enable/uv/lsmd取最大、ma求和，active和sleep独立处理。缺少显式sleep集合时仅计算effective_sleep继承active，不自动生成sleep请求。always-on政策拒绝去电计划。同owner允许两条不相交集合输入，重复集合拒绝；电流总和超过8191mA明确失败，不环绕。输出只在完整成功时提交。

输入是提供者已经整理好的有效线上值，电流单位为mA、模式为本机旧式0/1。它不替代原始uA/system_load转换、禁用缓存、投票注册/删除、阈值选择、共享master管理或实际传输。有效enable0输入的其他字段仍按原厂函数参与聚合，不能假设等于零。四项KVP映射到真实消息编码器；本模块不分配消息ID、不发送电源请求、不做电压稳定判断。

320组黄金结果来自用户备份内核SHA256 027c0ae128a25387f4bab7d2db85ef89e4f169190a58268665021a7ffa3ade17的rpm_vreg_aggregate_params纯机器码，在电脑普通内存上执行，无MMIO；黄金来源记录随文件保存。测试联合实际V0编码器独立检查字节、资源及set，覆盖集合继承、owner冲突、always-on、模式/电压/电流边界和原子输出。CI另验证ASan/UBSan、C/C++和ARM64。仍需真实板级供电提供者及硬件验证。


## LDO逐集合ACK确认状态

rpm_ldo_apply.h/c连接有效投票聚合、真实V0请求编码及应答等待。初始化要求调用方已经独立确认本地master完整基线；不从全零对象猜测硬件状态。apply按active、sleep顺序，只有匹配ACK后更新相应组的确认值；第二组失败保留第一组的成功证据，整体不报告complete。不确定发送、NACK或超时会使受影响组失去确认并停止状态，禁止自动回滚或重发，消息ID仍由原等待器管理且不回收。代次变化使全部确认失效。

原来没有显式sleep时省略sleep仍继承active；一旦已有显式sleep，后续省略时明确写成目标active，不能靠不发请求恢复旧继承。两组共用墙钟预算，冻结时钟由原等待器次数限制，提供者回调仍必须有界。本接口只支持ldoa/ldob旧式LDO，保留always-on政策。无效输入零回调且保持state/session/report。

测试联合真实V0等待器和编码器，逐字检查资源、集合、四项KVP，覆盖相同值免发送、部分ACK、NACK、发送失败、超时、代次变化、ID耗尽、共用预算和时钟回绕。还检查C/C++、ASan/UBSan、ARM64及既有存储回归。尚无手机电源访问、XNU连接或电气测量；调用方仍须实现消费者生命周期、可靠初始基线、板级跨轨时序和稳定性确认。完整ACK不能等同介质可读。
