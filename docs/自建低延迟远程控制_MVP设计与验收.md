# 自建低延迟远程控制 MVP 设计与验收

## 1. 目标与范围

两端自行实现，服务部署在自己的机器上。首版交付一个 Windows 被控端、一个 Windows 主控端、一套可自建的异地信令与 STUN/TURN 服务。目标体验是交互跟手、弱网时画面主动降档、网络允许时点对点传输，以及公网彻底断开时仍可在局域网使用设备 ID 和临时密码连接并控制。

首版取 **Windows 11 x64 ↔ Windows 11 x64、单显示器、SDR、单主控、有人值守**。被控端在普通用户的交互桌面运行，每次新会话由被控端确认，可随时本地断开。每端至多维持一个控制会话。交付桌面档 `1080p60`、游戏档 `1080p120` 和弱网档 `720p30`。游戏档以参考硬件和指定游戏场景为验收范围。手柄、文件、剪贴板、多屏、HDR、无人值守、移动端、锁屏/UAC 安全桌面放在 MVP 之后。

### 客户端形态与发布计划

- **M1 双程序**。被控机运行 `remote-host.exe`，主控机运行 `remote-viewer.exe`。两个程序在同一仓库内独立构建，并通过各自的 Qt 界面完成验收。
- **后续完整版**。把主控和被控入口合到同一个 Qt 客户端，打成一个 Windows 安装包。用户可以在同一客户端内发起远控或开启被控。
- **后续 Lite 版**。保留独立的 `remote-host.exe` 作为 Lite 被控端，可由完整版的主控入口连接。

从双程序阶段起，主控与被控入口复用会话、信令和 RTC 模块。被控端采集与输入注入、主控端解码与呈现分别放在对应模块，供后续完整版直接使用。

## 2. 技术选型

| 层 | 首版选择及理由 |
| --- | --- |
| 语言与构建 | **C++20、Qt 6 Quick/QML、CMake Presets**。两端媒体和设备层直接接 Windows/D3D11 接口，RTC 与 UI 各自经 C++ 接口衔接。原生 libwebrtc 用上游 GN/Ninja 单独构建，CMake 导入固定提交的头文件和产物。M0 固定 Qt、RTC 提交、编译器、运行库、SDK 和构建参数，并验证整应用链接与分发。 |
| RTC | C++ libwebrtc `PeerConnection`，一路 H.264 视频、一路 Opus 音频、两个 DataChannel。通过编码器和解码器工厂接入硬件实现，使用 RTC 拥塞控制、反馈、发送配速、ICE、DTLS-SRTP 和 SCTP。 |
| 被控端 | DXGI Desktop Duplication 取桌面，D3D11 做缩放和像素格式转换，NVIDIA NVENC 编 H.264，WASAPI loopback 采系统声并接入 RTC 音频设备适配层，`SendInput` 执行普通桌面会话的键鼠输入。 |
| 主控端 | NVIDIA NVDEC 硬解 H.264，GPU 上将 NV12 转换到约定的 RGBA D3D11 纹理，交给 Qt Quick 渲染线程。WASAPI 播放音频。首版双端均采用 NVIDIA 参考机，以实际启用硬编、硬解和 GPU 纹理路径为验收项。 |
| 自建服务器 | Linux 上运行 C++/Qt Core + Network + WebSockets 的小型信令进程，用 OpenSSL 验证设备签名。WSS 在部署入口终止 TLS，内部信令端口仅限回环访问。coturn 提供 STUN 和 TURN/UDP，同一套配置可自建部署。每个实例手动预登记设备与允许路由的设备对，服务端无账号体系。 |

M0 先实测 `1080p120` 的 H.264 profile/level 协商、无 B 帧码流和硬解实际吞吐。Qt 窗口用 D3D11 后端，视频纹理避免 CPU 回读。解码输出经 CUDA/D3D11 互操作写入预注册的 RGBA 纹理池，Qt 在场景图渲染线程包装纹理并保留其生命周期，按 GPU 同步结果交接和归还。记录实际 GPU 拷贝。Windows 两端均需实测，硬件规格或解码器宣称支持某个 level 不能替代测试。参考资料见末尾。

### `linux-uuremote` 能补什么

本地审查提交 `0b343d4`。`src/transport.rs`、`src/viewer/rtc.rs` 和 `src/bin/uu-selftest.rs` 可参考 WebRTC 会话、候选传递、数据通道、关键帧反馈和回环自检。`src/nvenc.rs` 与 `src/bin/uuremote-host.rs` 可参考 H.264 编码接入、队列压力及弱网反馈，尤其适合用已有的阻塞发送、编码器重建和 SDL 软解路径反推性能测试。

新项目独立建仓。该项目的 X11/SDL、Rust/WebRTC 和网易云入口对应另一套平台和接入方式。Windows 采集、硬解与 Qt 呈现、独立信令、本地凭据验证、自建 TURN 部署以及真机验收仍由新项目实现。其 README 将 `2K@76fps` 标在特定编码路径下，首版的端到端帧率按 A3 真机测量。

## 3. 核心术语与连接模式

- **主控端 / 被控端**分别指呈现画面并发送输入、采集画面和声音并执行输入的设备。**设备身份**是本机持久密钥标识。**设备 ID**用于在本地网络查找被控端。**授权**允许通过身份和凭据验证的设备开启一次会话。
- **信令**交换授权、SDP 和 ICE 候选。**ICE**探测并选择连通路径。**STUN**帮助发现 NAT 映射。**TURN**在直连失败时转发 RTC 流量。两端上报实际选中的候选对及候选类型，作为路径判定依据。
- **LAN ID 入口**指输入 9 位设备 ID 和临时密码来发现被控端的本地 IPv4 信令地址。**LAN P2P**指媒体实际走两端局域网地址。**异地 P2P**指媒体在不同出口之间直接传输。**中继**指选中候选对任一侧为 `relay`。连接入口和实际数据路径分别记录。
- **首帧**从被控端授权会话开始，到主控显示第一帧新画面。临时密码连接以被控端验证通过为起点，人工批准连接以本地席位批准为起点。另记主控点击至首帧总耗时，适用时单列人工批准时间。**呈现帧率**按实际显示的不同源画面计数。**输入到画面反馈**从主控物理输入触发至被控端响应出现在主控屏幕。

| 用户入口 | 信令 | RTC 路径 |
| --- | --- | --- |
| 内网 ID 直连 | 主控填写 9 位设备 ID 和临时密码，本机或同子网发现被控端的本地 WSS 地址。临时密码验证通过即授权本次连接 | 两端仅收集允许网卡的 IPv4 `host` 候选。应用禁用候选 mDNS 名称替换及外部依赖。可路由跨子网仍纳入验收，需要单独实现可达的设备发现。 |
| 自建设备列表，同处内网 | 两个预登记设备登录自建 WSS，主控选设备，被控端批准 | 同轮 ICE 包含 `host` 和 STUN 得到的候选。验证可达的 LAN 候选实际生效。 |
| 自建设备列表，异地 | 同上，信令服务器转发双方签名的会话消息 | 先用 host/STUN 候选限时尝试直连。首个有效直连窗口初定 5 秒，计时起点为双方描述就绪并允许开始 ICE 检查。超时清理本次尝试，再用双方临时 TURN 凭证发起 relay-only 尝试。首版支持两端可达 TURN/UDP 的场景，IPv6 与仅允许 TCP 的网络另行验收。 |

LAN ID 模式独立运行，允许禁用公网出口、公共 DNS 和自建服务。在线模式下显示 `LAN 直连`、`异地直连`、`TURN 中继` 或 `路径未知`。`relay` 优先判定，直连范围以实际端点地址及本机可达 LAN 路由配置判定，地址不可见或范围不明时显示未知。异地打洞验收使用禁用 VPN 和虚拟覆盖网络的独立出口。

## 4. 分层职责与运行流程

| 层 | 负责内容 |
| --- | --- |
| `ui` | Qt 界面提供启停被控、显示和输入设备 ID 与临时密码、设备列表、请求批准、画质档位、路径状态、本地停止和诊断导出。UI 订阅会话状态快照，视频交给渲染线程。 |
| `session` | 设备信任、会话授权、协议版本、超时和生命周期。`等待授权 → 协商 → 运行 → 恢复或结束`。拒绝、超时、撤销和结束都能清理资源。每次连接尝试有独立 ID，忽略旧尝试的回调和控制包。 |
| `signaling` | 两个实现 `LanSignaling` 与 `ServerSignaling`。共用一套有版本和长度限制的消息 `request / approve / offer / answer / candidate / close`。局域网独立运行，服务端只登记在线状态、校验路由权限、转发和签发 TURN 凭证。 |
| `rtc` | 工厂、媒体轨、候选配置、路径统计、重连和控制通道。严重断链或 2 秒未收到有效控制心跳时停止远程输入并释放按键，心跳周期 500 ms。同一已批准会话可做一次 10 秒内的重新建链，成功后从全松开状态恢复。失败回到显式断开。 |
| `media` | 被控端采集、GPU 缩放、硬编、系统声，主控端硬解、呈现与播放。采集待编码和解码待呈现各只保留最新的一帧，GPU 在途缓冲池有固定上限。已编码的参考帧由 RTC 管理，若出现不可恢复的积压走帧丢弃/关键帧恢复机制，避免随意丢 H.264 参考帧。 |
| `input` | 一个可靠有序通道传按键、按钮、滚轮和释放事件。无重传的无序通道传最新运动状态并丢弃旧序号。桌面模式发绝对坐标，按钮事件附带点击位置。游戏模式发本轮鼠标捕获内的累计相对位移，接收端按序号取差值。可靠通道发送捕获切换，并附按钮发生时的运动序号。释放或重连时重置计数。失焦、断线、超时、撤销和退出都清空双方输入状态。 |
| `telemetry` | 会话状态迁移、实际候选对、RTT、码率、采集/编码/解码/呈现计数、丢帧、队列年龄和质量变化。正常用户入口和测试入口共用这套事件。 |

画质以 libwebrtc 的分配码率为网络预算。编码器运行中响应码率，不因调整码率重建会话。应用层根据持续低预算切换 `1080p120 → 1080p60 → 720p30`，恢复使用更长的稳定窗口并逐档升回用户上限。应用是唯一决定分辨率和帧率档位的组件，M0 验证 RTC 内置缩放与应用档位的配置。初始调参从连续 2 秒低于当前档位预算时降档、连续 5 秒超过上一档预算且队列恢复时逐档升回开始。分辨率切换后主动出关键帧，记录目标与实际分辨率/帧率。降档优先保住交互和音频，避免积压越拖越长。

## 5. 信任边界

| 边界 | 约束 |
| --- | --- |
| 同一局域网也可能有陌生设备 | 被控端显式打开 LAN 监听，绑定所选 IPv4 地址并生成 9 位设备 ID 和有效期 5 分钟的 96 位随机临时密码。UDP 发现使用 HMAC-SHA-256 验证持有密码并绑定查询随机数、IPv4 端点和 TLS 证书及设备公钥指纹。主控验证证书指纹和有效期后通过 WSS 提交绑定当前会话的密码证明。自签名或 IP 主机名差异的例外仅用于该指纹匹配的当前连接。被控端验证密码和主控签名后立即消耗密码并授权会话，下次连接需要新的密码。 |
| 设备身份与会话权力 | 两端设备各持有 Windows CNG 生成的持久 P-256 签名密钥，使用当前用户保护的密钥存储。请求和授权签名覆盖协议版本、双方设备、角色、随机挑战、会话 ID 与尝试 ID，交换的一次性挑战在短窗口内有效。在线与 LAN 使用同一端侧身份校验。重新启动、过期、重放和另一个设备复用旧会话都要失败。 |
| 自建信令和媒体 | 初版在线模式连接预登记的设备。每个服务器部署预登记设备公钥并校验登录挑战，再检查路由权限。服务端能看到在线状态和信令元数据。对端在交给 RTC 之前验证签名和会话绑定，签名范围包括精确 SDP 字节及 DTLS 指纹、ICE 候选、消息类型和序号，防止信令替换对端或媒体指纹。严格控制单消息和候选数量。 |
| TURN 和服务器资源 | 服务器在看到有效的双方会话授权后才签发短期 TURN 凭证。共享密钥仅部署侧持有，限制分配数量、带宽和内网目标访问。凭证按租约限制使用时长，配合 coturn 配额约束重用。TURN 转发已由 RTC 加密的媒体和控制流量。按照配置验证失效凭证、越权访问与资源限制，长会话要覆盖分配刷新。 |
| Windows 桌面和诊断 | 双端完成身份认证、被控本地授权、RTC 通道就绪后才启动受控资源，输入在有效会话通道且控制已启用时才注入。不提权。退出、心跳超时或撤销时先锁输入并释放按键，停止采集与播放。诊断默认脱敏，无私钥、令牌、原始 SDP、按键内容或桌面录制。验收抓包单独按用例保管。 |

协议采用固定类型、大小上限和确定的签名编码规则，先按层校验版本、身份和状态，再分发业务。签名采用 ECDSA P-256/SHA-256，明确签名字节格式，并用同一跨平台测试向量覆盖 Windows CNG 和 Linux OpenSSL。候选允许乱序到达，但应绑定本次尝试，去重并限量。先于描述到达的候选短暂缓存，收到对应描述再提交。首版测试应覆盖 `SendInput` 在目标程序内是否确实产生动作，包括相对移动、组合键和长按后异常退出。

## 6. 验收环境、测量方法和基线

建议参考机各用一台搭载 RTX 3060 或等效 NVIDIA 硬件的 Windows 11 x64 主机，两端接入千兆有线网，测试显示器均固定为 1080p 144 Hz 或以上。M0 在 `docs/lab.md` 锁定实际硬件、GPU 驱动、屏幕刷新率、Qt 渲染后端、游戏版本和可重复场景。LAN 性能用例要求空载 RTT ≤2 ms。高帧率源先用带逐帧 ID 的 `120 fps` 动态夹具，游戏体验另外用选定游戏的固定操作或录像回放场景确认，要求源端本机在同场景也能稳定输出目标帧率。

| ID | 场景 | 通过条件 |
| --- | --- | --- |
| A1 | 离线首次连接与复连 | 两台机器重启应用，物理断开路由器 WAN，禁用外部 DNS 和自建服务。输入被控端显示的设备 ID 和临时密码，确认连接自动建立且画面、系统声和键鼠可用。重启后用新凭据再次自动连接。各跑 10 次，全部成功。选中候选两侧为 `host`，端侧与网关证据显示应用层没有访问外部信令、DNS、STUN 或 TURN。内网有路由的跨子网再跑 3 次。 |
| A2 | 桌面档 | 通过 A1 链路串流动态夹具。`1080p60` 实际呈现平均 ≥57 fps，帧间隔 p95 ≤25 ms，输入到画面反馈 p50 ≤45 ms、p95 ≤75 ms。 |
| A3 | 游戏档 | 通过 A1 链路用 `1080p120` 串流。实际呈现平均 ≥114 fps，帧间隔 p95 ≤17 ms，输入到画面反馈 p50 ≤35 ms、p95 ≤55 ms。指定游戏运行 10 分钟，选定高动态片段的实际呈现平均 ≥110 fps，并完成相对鼠标移动、长按、连击和本地停止。记录同一场景本地与远程的帧率和 CPU/GPU 负载。 |
| A4 | 在线入口走 LAN | 自建 WSS 可达，两端仍在同一 LAN，从设备列表连接 10 次全部成功。选中对为 LAN `host ↔ host`，TURN 媒体转发计数为 0。 |
| A5 | 异地直连 | 在两个独立 IPv4 NAT 出口，关闭 VPN 和覆盖网络，无端口转发，两端均使用实验夹具中允许 UDP 打洞的 NAT 配置。10 次均完成连接并选中非 `relay` 路径。两侧出口抓包与 STUN 映射验证打洞。再在两条不同真实公网接入上成功复现一次，保留拓扑与候选对。每个额外实网组合记录直连、中继和失败次数。 |
| A6 | 自动 TURN 兜底 | 网关阻断双方直接 UDP，仅允许连接自建信令、STUN、TURN 监听端口和分配的 UDP 中继端口范围，使用在线正常入口。10 次均自动转为 `relay`、能播放并接收控制，TURN 分配字节增长。移除 TURN 服务后应给出有限时、可理解的失败结果。本项采用自动选路，强制 `relay-only` 用例归入集成测试。 |
| A7 | 弱网自适应与恢复 | 在线直连、`1080p120` 动态夹具已达稳态。双向增加各 20 ms 时延与 2% 随机丢包，将视频方向整形为 3 Mbps，反向保持 5 Mbps。10 秒内进入 `720p30`，稳态每秒均有新帧，三分钟内能操作并播放测试音，控制到画面反馈 p95 ≤250 ms。恢复至视频方向 ≥30 Mbps、反向 ≥5 Mbps 并移除人造丢包和附加延迟后，30 秒内逐档回到 `1080p120` 且实际恢复到 ≥114 fps。全过程保持会话，不能出现超过 1 秒的连续冻结。重复 3 次并保存整形时刻、分辨率、帧率、码率及时间序列。 |
| A8 | 授权、拒绝和断线 | 错误设备 ID、错误、过期或已消耗的临时密码、拒绝、撤销、错误证书、错误签名、旧会话控制包都无法读取画面或注入输入。正常退出、杀主控进程和切断链路时，在本地关闭或连续 2 秒未收到已认证控制心跳后，再于 250 ms 内释放全部远程按住的键和按钮。链路恢复时执行一次重新建链或显式结束，历史按键不重播。 |
| A9 | 启动、音频与稳定性 | A1/A4/A5/A6 各记录 10 次会话授权至首帧。LAN p95 ≤2 秒，异地直连 p95 ≤5 秒，自动 TURN p95 ≤10 秒。桌面和游戏档均以音视频同步测试夹具采集，绝对音画差 p95 ≤80 ms。LAN 游戏档和 TURN 桌面档各连续运行 30 分钟，进程无崩溃、无会话自断、拍屏无持续卡死，日志可解释资源用量和异常。 |

A2/A3 各跑 3 轮，预热 10 秒后每轮采样 120 秒，每轮至少 100 次可识别的输入反馈。门槛按单轮计算，汇总保留每轮结果。输入发出后 1 秒内无反馈的事件计为失败，A2/A3 每轮要求零失败。呈现帧率从实际显示的唯一源帧 ID 计算，重复帧和 Qt 重绘不计。PresentMon 的显示事件可和应用记录的帧 ID 对齐，若固定渲染配置下无法可靠对齐，用至少 240 fps 的拍屏视频识别夹具帧 ID。端到端输入延迟用同一画面拍输入触发 LED 和主控显示，或用同一个采集时钟读取输入触发与屏幕光电传感器。跨机器单调时钟只计算各自的阶段耗时。首帧优先在两台物理同地但走独立出口的设备上用同一采集时钟测量。异地采样要保存时钟对齐方式与误差上限，过线按上界判断。

## 7. 自动化验证与运行证据

| 层级 | 回归用例 | 运行位置与通过证据 |
| --- | --- | --- |
| 单元测试 | 用虚拟时钟验证密码有效期、一次性使用、拒绝、撤销、签名绑定、状态转换、候选分类、旧包拒绝、按键清理、档位迟滞、有界队列。 | 每次提交用 CTest 运行，输出 JUnit。 |
| 集成测试 | 使用产品的真实会话管理、TLS/WSS 和 `PeerConnection`。用测试媒体源与输入记录器验证双端数据流、媒体只在会话授权后启动、候选乱序、SDP 篡改拒绝、正常关闭和超时清理。部署测试 coturn 验证凭证发放、过期、异地路由限制及中继。 | Windows CI 双进程和 Linux 服务测试。生成结构化双端日志与服务日志。测试辅助入口使用独立构建目标。 |
| 网络与 GUI 验收 | 从两个发布构建的正常 Qt 界面发起，覆盖 A1/A4/A5/A6/A8。网关脚本应用阻断和整形并保存快照，驱动或记录批准、拒绝与按键超时结果。 | 两台 Windows 参考机及可配置网关。自动判定候选对、转发字节、首帧、释放时限。人工操作只补真实游戏、拔 WAN、音画与拍屏的采样。 |
| 性能与弱网 | 覆盖 A2/A3/A7/A9。夹具输出可识别帧号和同步音视频标记，跑完自动计算呈现帧率、帧间隔、丢失率、输入反馈 p50/p95、切档耗时和冻结次数。 | 两台真机和指定显示器。使用采集记录、应用 JSONL、RTC Stats、PresentMon CSV 或拍屏。验证脚本输出每项阈值及实测值。 |

下列证据存入 `artifacts/<build-id>/<run-id>/`。

```text
manifest.json              # 提交、二进制哈希、依赖版本、参考机、驱动、网络拓扑、测试参数
host.jsonl                 # 同一会话下的采集、编码、输入执行和关闭事件
viewer.jsonl               # 会话、解码、呈现及画质事件
signaling.jsonl / turn.log # 在线用例的授权与中继记录
route.json                 # 选中候选对、候选类型及网络夹具证据的索引
metrics.json / junit.xml   # 逐项样本、分位数、阈值、是否通过
capture/                   # 必要的抓包、呈现和拍屏原始数据
```

统一事件至少有 `run_id`、`session_id`、`attempt_id`、进程角色、本机单调时间和事件名。路径变化记录前后候选类型与时间。验收包保留受限内网的拓扑证明，普通诊断导出使用脱敏地址。缺硬件、缺网络条件或缺原始证据的用例标记 `NOT_RUN`，有相应证据且过线才标记 `PASS`。

## 8. 新仓库结构与运行命令

```text
apps/{host,viewer,signald}/            # 三个进程入口与 Qt 界面
src/{session,signaling,rtc,media,input,telemetry}/
tests/{unit,integration,lab}/
deploy/                              # Compose、TLS 入口、coturn、设备登记和配置样例
scripts/                             # 网络夹具调用、证据收集和阈值判定
third_party/versions.lock             # libwebrtc 提交、编译器、SDK、Qt、coturn 镜像等
CMakePresets.json
```

以下命令是新仓库需实现并写进 README 的入口。Windows 机从固定依赖和同一提交构建，发布目录含 Qt 运行时。离线验收从安装完成后重启的状态开始，不触发构建或下载。

```powershell
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release --output-on-failure --output-junit artifacts/ctest.xml
cmake --install out/build/windows-release --config Release --prefix out/stage

# 两台参考机各运行对应端，使用应用内正常连接入口
.\out\stage\bin\remote-host.exe --log-dir .\artifacts\host
.\out\stage\bin\remote-viewer.exe --log-dir .\artifacts\viewer

# 收齐同一轮的双端、网关和测量文件后执行验收判定
pwsh -File .\scripts\Verify-Run.ps1 -RunDir .\artifacts\build-001\lan-offline-001 -Case A1
```

```bash
# 在自建 Linux 服务器运行，先填 TLS、公开地址、设备登记和 TURN 密钥配置
docker compose -f deploy/compose.yaml config --quiet
docker compose -f deploy/compose.yaml up -d --build --wait
docker compose -f deploy/compose.yaml ps
docker compose -f deploy/compose.yaml logs --no-color
```

`compose.yaml` 明确 WSS 的 TCP 443、TURN 的 UDP 3478 与可配置的 UDP 中继端口范围，提供健康检查和停止命令。`Verify-Run.ps1` 输出实际值、阈值、证据路径与结论。通过返回 `0`，门槛失败返回 `1`，证据缺失或未运行返回 `2`。`docs/lab.md` 记录每个用例的拓扑、批准/断网/切网操作顺序、抓包点和配置恢复命令。

## 9. 开工顺序与完成判定

| 阶段 | 交付内容 | 完成时提交的证据 |
| --- | --- | --- |
| M0 工具链和视频试验 | 构建、链接、发布 Qt 应用和固定提交的原生 RTC。用合成 H.264 流及回环 RTC 验证 NVENC → RTP → NVDEC → Qt GPU 纹理，并用选定游戏验证 DXGI 的采帧与 `SendInput`。 | 干净 Windows 参考机构建记录、发布包启动、H.264 协商参数、硬编硬解与纹理路径、实际显示帧率。把两端 GPU/Qt 互操作和 H.264 `1080p120` 协商风险留在本阶段解决。 |
| M1 离线可用版 | 独立主控端和被控端。同网段和可路由跨子网的 ID 直连、临时密码自动授权、重启后复连、画面、声音、键鼠、本地停止。 | 正常 GUI 入口通过 A1、A2、本地范围的 A8，以及 A9 的 LAN 首帧和桌面档音画部分。 |
| M2 游戏和自适应 | 实际呈现的 `1080p120`、游戏相对鼠标、运行中调码率、降档和恢复。 | A3 通过。先在 LAN 整形环境验证 A7 的同等门槛，留存弱网前后和按键到画面的证据。 |
| M3 自建联网版 | 自建 WSS、设备白名单、STUN/ICE 异地直连、自动 TURN、路径诊断与恢复。 | A4、A5、A6、在线 A7 以及 A8、A9 的剩余用例通过。在自建服务器从发布配置重建部署并复跑关键路径。 |

**首个可交付版本在 M1 完成。完整 MVP 在同一个候选发布构建上通过 A1 至 A9 后完成。**发布包、依赖锁定、运行手册、CI 结果、真机证据和阈值判定应可追溯到同一提交。真机验收失败或缺证据时保留实际状态，记录原因再复测。本文件里的帧率、延迟和直连比例均为拟议验收条件，实测值在新项目的运行证据中填写。

## 10. 参考资料

- WebRTC 原生构建、视频编码接口与 DataChannel。 [WebRTC Native Build](https://webrtc.googlesource.com/src/+/refs/heads/main/docs/native-code/development/) · [VideoEncoder](https://webrtc.googlesource.com/src/+/refs/heads/main/api/video_codecs/video_encoder.h) · [RFC 8831](https://www.rfc-editor.org/rfc/rfc8831.html)
- ICE、TURN 与实际候选对统计。 [RFC 8445](https://www.rfc-editor.org/info/rfc8445/) · [RFC 8656](https://www.rfc-editor.org/rfc/rfc8656.html) · [WebRTC Stats](https://www.w3.org/TR/webrtc-stats/) · [coturn 配置](https://github.com/coturn/coturn/blob/master/README.turnserver)
- Windows 采集、系统声与输入。 [Desktop Duplication](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api) · [WASAPI Loopback](https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording) · [SendInput](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput)
- 硬件编解码、纹理互操作与呈现。 [NVENC](https://docs.nvidia.com/video-technologies/video-codec-sdk/13.1/nvenc-video-encoder-api-prog-guide/index.html) · [NVDEC](https://docs.nvidia.com/video-technologies/video-codec-sdk/13.1/nvdec-video-decoder-api-prog-guide/index.html) · [CUDA/D3D11](https://docs.nvidia.com/cuda/cuda-driver-api/cuda_driver_api/group__CUDA__D3D11.html) · [Qt D3D11 纹理](https://doc.qt.io/qt-6/qnativeinterface-qsgd3d11texture.html) · [PresentMon](https://github.com/GameTechDev/PresentMon)
- 参考实现。 [Alex-Yori/linux-uuremote](https://github.com/Alex-Yori/linux-uuremote)
