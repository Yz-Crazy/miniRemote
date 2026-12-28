# miniRemote

当前是局域网远程协助开发版。支持控制的被控端默认勾选键鼠授权，开启协助前可改为只读。`remote-host` 和 `remote-viewer` 是独立的 Qt Quick 应用。主控端使用被控端的 9 位固定设备 ID 和有效验证码，默认在本机或同一 IPv4 子网发起 WSS 连接。可路由的私网子网之间可选用[站点目录](docs/lab.md#M1-站点目录)。验证码验证通过即授权本次连接，一个实例同时接受一个会话。远程协助开关默认关闭，监听地址默认选择 `127.0.0.1`。

正式里程碑见 [MVP 设计与验收](docs/自建低延迟远程控制_MVP设计与验收.md)。Windows 的 `full` 和 macOS 的 `macos-rtc` 使用原生 WebRTC 视频，新版 Windows 原生主控支持 H.265 和 H.264，旧版 macOS 主控使用 VideoToolbox 硬解 H.264；Windows `clients` 和 `macos-dev` 使用 WSS 上的 JPEG。两端须使用相同版本和视频协议。Windows `full` 双机可选共享系统声音和桌面键鼠控制。新版 Windows `full` 支持游戏相对鼠标，双机游戏实测待完成。

## 构建与运行

GitHub Actions 的 Windows `clients` 和 `full` 使用 sccache 0.16.0 复用 CMake 的 C++ 编译结果。本地构建无需安装。首次运行可能全部未命中；在同一分支再次运行后，查看任务末尾的 `Post Set up C++ compiler cache`，对比 `Cache hits` 和 `Cache misses`。即使命中，构建日志也会列出编译任务，链接、测试和打包仍照常执行。macOS Actions 构建目前暂停，待 macOS 重构后恢复。

### macOS 旧版 Qt 原型

新版 macOS 主控和被控客户端将使用 Swift、SwiftUI 和 AppKit，不依赖 Qt。详见[macOS 原生客户端](docs/自建低延迟远程控制_MVP设计与验收.md#macos-原生客户端)。下列命令仅适用于旧版原型。

需要 CMake 3.24 或以上、Qt 6.8.2（Quick、Quick Controls 2、WebSockets、Test）、OpenSSL 3.6.0 或以上、支持 C++20 的 Xcode 工具链。实际验证环境见 [third_party/versions.lock](third_party/versions.lock)。如果 Qt 或 OpenSSL 安装在自定义位置，配置时分别传入 `-DCMAKE_PREFIX_PATH=/path/to/qt` 和 `-DOPENSSL_ROOT_DIR=/path/to/openssl`。

```sh
cmake --preset macos-dev
cmake --build --preset macos-dev --parallel
ctest --preset macos-dev --output-on-failure
open out/build/macos-dev/remote-host.app --args --test-picture
open out/build/macos-dev/remote-viewer.app
```

`macos-dev` 被控端加 `--test-picture` 时共享带帧号的动态测试图。默认仅建立连接，macOS 桌面采集尚未接入。应用应从已退出的状态按上述方式启动，避免复用原来的进程。

### 旧版 macOS 主控接收 Windows WebRTC 视频和系统声音

macOS Actions 构建目前暂停，暂停期间不会产出新的安装包。Intel Mac 可按下方步骤本地构建 `macos-rtc`。恢复 CI 后，可从同一提交的 Actions「macOS WebRTC」下载 **`miniRemote-macos-x64-apps.zip`**。`macos-rtc` 只接入 H.264 解码，无法在 Mac 被控端发送测试图。联测请使用 Windows `full` 被控端。两端各自内置 Qt、QML、OpenSSL 和 WebRTC，无需安装开发工具。当前使用临时签名，未经 Apple 公证，首次打开可能受到 macOS 安全策略限制。

如需从源码构建，可下载同一提交的 `miniRemote-macos-x64-rtc`，将动态库和版本文件解压到仓库的 `out/rtc-mac/`，也可按[实验手册](docs/lab.md)编译依赖。准备好上文的开发环境后运行以下命令。

```sh
cmake --preset macos-rtc
cmake --build --preset macos-rtc --parallel 4
ctest --preset macos-rtc --output-on-failure
open out/build/macos-rtc/remote-viewer.app
```

在 Intel Mac 上本地打包时，使用同一套 Qt 6.8.2 的 `qmake`、`macdeployqt` 和 Python 3.9 或以上版本运行 `python3 scripts/package-macos.py`。脚本解压后检查两个应用的签名、依赖和离屏启动，通过后输出 `out/miniRemote-macos-x64-apps.zip`。

恢复 Actions 构建后，工作流会按固定的 SHA-256 校验 OpenSSL 3.6.5 源码，针对 macOS 13.0 编译，避免把运行器系统版本要求带入安装包。CI 打包时另加 `--check-deployment-target`，核对程序、框架、插件和动态库的 x86_64 最低系统版本。使用本机 Homebrew 依赖时，最低系统版本可能更高。该检查不能替代在目标系统上启动验证。

在 Windows `full` 包运行 `bin\remote-host.exe --test-picture`，选择与 Mac 同子网的 IPv4 地址并打开远程协助。Mac 用设备 ID 和验证码连接，确认状态为“WebRTC 视频已连接”、帧号持续变化，结束会话后画面清空。再去掉 `--test-picture` 重启 Windows 被控端测试主屏幕。两端允许本地网络通信，视频使用 UDP。协议不匹配时连接会结束，不会自动切换到 JPEG。

### Windows 双机性能测试

两台电脑使用同一版 `full`。建立正常 WebRTC 会话并选好画质，在主控「会话信息 → 双机性能测试」选择游戏或桌面，点击「开始双机测试」。默认 10 分钟，也可选 2 分钟或 30 秒。自行操作游戏，测试不改变当前画质或控制权限。点击工具栏倒计时可提前结束。主控主窗口「测试报告」可打开本机 HTML 与 JSON 文件夹。详见[测试步骤和测量范围](docs/lab.md#双机性能测试与报告)。

### Windows 原生构建

在 VS 2022 的 x64 开发者终端中使用 Ninja、Qt 6.8.2 的 MSVC x64 版及匹配架构的 OpenSSL 3.6.0 开发库。`PATH` 需要包含 Qt 和 OpenSSL 的运行库目录，Qt 安装需提供 `windeployqt`、OpenSSL TLS 后端和 JPEG 插件。`QT_ROOT` 与 `OPENSSL_ROOT` 指向各自的安装根目录，`OPENSSL_ROOT` 的 `bin` 下应有同一套 `libcrypto` 和 `libssl` DLL。

```powershell
cmake --preset windows-release "-DCMAKE_PREFIX_PATH=$env:QT_ROOT" "-DOPENSSL_ROOT_DIR=$env:OPENSSL_ROOT"
cmake --build --preset windows-release
ctest --preset windows-release --output-on-failure
cmake --install out/build/windows-release --config Release --prefix out/stage
```

安装入口把 `remote-host.exe`、`remote-viewer.exe`、Qt/QML、插件和 OpenSSL DLL 放入 `out/stage/bin`。在安装了 x64 Visual C++ 运行库的 Windows 上，从资源管理器打开该目录中的两端，按下文验证连接和画面。用新的暂存目录验收可以避免上一轮残留的文件影响结果。

构建支持旧 NVIDIA 驱动的 `full` 客户端时，在配置命令中同时传入 `MINIREMOTE_M0_RTC_DIR`、`MINIREMOTE_NV_HEADERS`（12.2）和 `MINIREMOTE_NV81_HEADERS`（8.1）。两个头文件目录均指向含 `ffnvcodec/` 的 `include/`。源码版本见 `third_party/versions.lock`，Windows CI 的 `full` 包默认启用两套接口。运行时按驱动报告的 API 版本自动选择，用户无需安装 SDK。详见[旧驱动验证](docs/lab.md#Windows-NVIDIA-旧驱动验证)。

Windows CI 的 `full` 构建启用 AMD AMF H.264 编解码。本地检出 `third_party/versions.lock` 固定的 AMD AMF v1.4.36，增加 `-DMINIREMOTE_AMF_HEADERS=<AMF>/amf/public/include`。编译仅需头文件，运行时从系统目录加载 AMD 驱动的 `amfrt64.dll`。AMF 和 oneVPL 可分别启用。详见[AMD 验证](docs/lab.md#Windows-AMD-AMF-H264-编解码)。

Windows CI 的 `full` 包也启用 Intel QSV 编码与 oneVPL 解码。本地构建可检出 `third_party/versions.lock` 固定的 Intel libvpl v2.13.0，在上述配置中增加 `-DMINIREMOTE_VPL_HEADERS=<libvpl>/api`。只使用头文件，运行时动态加载系统目录的 `libvpl.dll`。未配置头文件或驱动不支持时仍可使用 NVIDIA 和 DXVA。详见[核显验证](docs/lab.md#Windows-Intel-H264-编解码)。

Windows `full` 本地构建可选启用 [OpenH264 与 FFmpeg 软件回退](docs/lab.md#Windows-H264-软件回退)。缺少硬编的被控端可用 OpenH264，缺少硬解的主控端可用 FFmpeg。使用软件的一侧需要启用对应后端并提供相应 DLL。主控仍需要 D3D11 设备。默认 CI 包尚未启用这组选项，也不分发这些 DLL。

开发版 Windows 身份使用当前用户应用数据目录内的 PEM 文件，安全性依赖该用户目录的 ACL。正式 CNG 存储尚未接入。

M0 的固定版本 WebRTC 构建入口、Qt 探针和验收步骤见 [实验手册](docs/lab.md)。

### M1 Windows 视频联测

推送到 `main` 或 `m1/webrtc-video` 会自动触发 Windows Release，分别构建 `clients` 和 `full`。其他分支可从 Run workflow 选择分支手动运行。Windows 双机联测时，从同一次构建下载 `miniRemote-windows-x64-full`，两端解压同一包。与 Mac 联测时，核对两个工作流的提交号是否一致。本地编译按实验手册传入重新构建的 `MINIREMOTE_M0_RTC_DIR`，旧版 DLL 不提供视频接口。

在包根目录先运行 `.\bin\remote-host.exe --test-picture` 和 `.\bin\remote-viewer.exe`，按下节连接。确认显示“WebRTC 视频已连接”、测试图帧号持续变化，本地结束后清屏。退出被控端后去掉 `--test-picture` 再启动，验证主屏共享。双机联测时在可信的本地网络为两个应用允许 UDP 通信，记录两端构建号、环境、连接方式、画面和断开结果。

`full` 被控端在 WebRTC 就绪后才通过 DXGI 采集主屏幕。后台线程按档位取最新画面，桌面静止时低频复用本次连接的最近一帧。切换系统显示模式导致采集失效时会结束会话，待显示器稳定后重新连接。

新版 Windows `full` 包在 `bin` 中提供 DXGI 和 H.264 探针。用 Python 3.9 或更高版本在包根目录执行 `python scripts/run-video-m1.py --seconds 30` 检查本机采集、硬编和硬解。排查双机卡顿时，按[对照步骤](docs/lab.md#Windows-双机卡顿复测)用 `scripts/compare-video-m1.py` 启动两端并汇总 CPU 回读与 GPU 直通的分段耗时。

每次连接时，被控端检查编码器、主控端检查解码器。两端 Windows `full` 的 RTC DLL 都导出 `remoteVideoCreateHevcV1` 时，同一显卡组合先试 H.265 Main 硬编硬解，再试 H.264，随后换卡。硬件组合均不可用时可按方向使用 OpenH264 编码或 FFmpeg 解码，初始档位为 H.264 720p30。旧 DLL 沿用 H.264 协商。发送端按主屏优先选择 NVENC、AMD AMF 或 Intel QSV。接收端逐卡尝试，NVIDIA 先试 NVDEC，AMD 先试 AMF，Intel 先试 oneVPL，厂商硬解不可用时试本卡 DXVA，其他显卡直接试 DXVA。macOS 可用 VideoToolbox 硬解。双方均支持 Windows 游戏档时 v1 优先协商 High 5.1，仍使用 NVENC 和 NVDEC。Windows `clients` 和 macOS 保留各自既有的兼容协商。纯硬件路径无需安装 FFmpeg。

Windows 被控端协商到硬编且主屏直连 NVIDIA 显卡、未旋转时，默认尝试用 D3D11 缩放桌面纹理并转换为 NV12，直接交给 NVENC。纹理路径不可用时，回到 CPU 回读并保持原格式硬编。AMF 和 QSV 目前使用系统内存 NV12 输入。可在启动被控端前设置 `MINIREMOTE_FORCE_CPU_CAPTURE=1` 做对照。被控端日志的 `capture_path` 记录实际路径，主控端的「画面传递」只描述接收端呈现。详见[双机复测](docs/lab.md#Windows-双机卡顿复测)。

在「会话信息」查看选定的编解码器、编码和解码模式。Windows `full` 主控只接受 H.265 或 H.264 原生呈现路径，不呈现 JPEG。旧 JPEG 对端会提示升级客户端。无共同视频方案时停止连接。Windows `full` 主控仅通过原生 DXGI 交换链呈现 RTC 视频，NVDEC 使用 CUDA 转换，AMF、oneVPL 与 DXVA 使用 D3D11 视频处理器转换，FFmpeg 在 CPU 转换后上传 RGBA。如果视频原生交接或 DXGI 提交失败，窗口会显示错误并停用键鼠转发，不回退到 Qt Quick 或 CPU 解码。交换链通过同一设备的 RGBA 纹理复制提交，尚未实现直接 NV12 扫描输出。查看「画面传递」确认实际路径。macOS 原生视频要求双方具备可协商的 H.264 能力。双机性能和延迟仍待验收。两端需要同一提交的新版 WebRTC 库，详见[联测步骤](docs/lab.md#M1-视频编解码协商)。

两端都支持[视频故障恢复](docs/lab.md#Windows-运行中编解码恢复)时，编解码器失效后会暂停键鼠、清除画面并重新协商。硬解优先尝试同卡 DXVA，同卡 H.265 不可用时尝试 H.264，再尝试其他显卡，最后按需启用已安装的软件编解码器。每次连接只自动恢复一次，所有候选共用 10 秒。恢复后画质回到省流（720p30 上限），如需继续控制，请在授权仍有效时重新勾选键鼠转发。旧端、候选耗尽、超时或再次故障时需要重新连接。

[开发基线](docs/自建低延迟远程控制_MVP设计与验收.md#分辨率帧率与画质策略)涵盖省流、高清、超清、原画四档画质。被控端硬编码提供五档帧率，最高目标为 4K144。OpenH264 软编码只提供 30 和 60 fps。主控端使用 FFmpeg 软解 H.264 时跟随被控端发送帧率。当前 Windows 客户端在硬件探测和双方协商通过后可选以下组合。

在主控会话窗口点击工具栏的当前画质（窄窗口显示「画质」），分别选择省流、高清、超清、原画和帧率，点「应用」一次提交。选择画质时保留所选帧率。若两端没有协商出这个组合，相关选项和「应用」会禁用，改选可用帧率即可。按 Esc 或在面板外点击可取消。界面上的标称码率用于说明预设，传输上限按下列组合执行。

| 画质 | 当前可协商帧率（fps） | 对应传输码率上限（Mbps） |
| --- | --- | --- |
| 省流 · 720p | 30、60、90、120、144 | 3、3、3、3、3 |
| 高清 · 1080p | 30、60、90、120、144 | 5、8、8、16、8 |
| 超清 · 2K | 30、60、90、120、144 | 9、15、14、30、14 |
| 原画 · 4K | 30、60、90、120、144 | 20、40、30、30、30 |

两端使用画质协商 v4 和导出 `remoteVideoCreateHighRateV1` 的 Windows WebRTC 库时，H.265 硬件路径逐档探测表中 20 个组合。4K90/120 使用 Main 5.2 或更高级别，4K144 需要 Main 6.1。

H.264 纯硬件组合超过 60 fps 或 1080p 时，双方均需选中支持游戏档的 NVIDIA 路径。两端的库还导出 `remoteVideoCreateAvcUhdV1` 时，H.264 可探测 720p、1080p、2K 的全部五档帧率和 4K30/60。1080p144、2K90/120/144 和 4K60 需要 High 5.2。缺少该导出时，H.264 最高仍为 1080p。传输上限保留历史档位值，切换帧率时标称码率不变。

两端支持[画质协商 v5](docs/Windows多显卡编解码与自动降级.md#Windows-软件与混合画质协商-v5) 且 WebRTC 库导出 `remoteVideoCreateSoftwareV1` 时，OpenH264 可尝试四种分辨率各 30/60 fps，FFmpeg 解码跟随被控端的 H.264 发送帧率。两端按实际交集启用档位，旧协议的软件会话保持 720p30。可选档位表示通过了配置与能力检查，持续帧率受 CPU、显卡和网络影响。

旧库仍按原能力协商。仅支持 V6 或 Main 4.1 时，硬件基础档位为 720p30、1080p30 和 1080p60。High 5.1 可增加 1080p120，Main 5.1 可增加 1080p120、2K30/60/120 和 4K30/60。双方支持画质协商 v4 时还可按能力增加 720p60/120。

实际分辨率受采集尺寸限制，实际呈现帧率取决于两端性能、显示器刷新率和网络。切换不改变被控端的显示设置。打开菜单会停止键鼠转发。被控端确认后更新目标，无法应用时回退，重连恢复省流 30 FPS。

档位是上限。画面保持比例，不放大小屏；静态桌面、CPU 性能和网络都会影响实际帧率。「会话信息」分别显示目标上限、实际接收尺寸、接收帧率、呈现帧率和估算编码码率。Windows 原生窗口统计 DXGI 提交，实际显示帧率和输入延迟须在双机环境测量。

配对后通过 WSS 交换签名的完整 SDP（含 DTLS 指纹和 ICE 候选），每端仅接受与 WSS 对端 IPv4 一致的单个 UDP host 候选，协商失败结束会话。双机测试时，在被控端切换窗口、静止 10 秒再恢复操作，检查主控画面保持并更新。断开后更换屏幕内容并重新连接，确认清屏且不会重现上一轮画面。

### Windows 被控端共享系统声音（开发版）

使用两台不同的设备，Windows 被控端使用 `full`，主控端使用同一提交的 Windows `full` 或 macOS `macos-rtc`。被控端在开启远程协助前勾选「共享系统声音」，再按下节步骤连接。该选项默认关闭，不写入配置。它共享默认播放设备的全部声音（包括通知），不打开麦克风。连接建立后主控端用默认播放设备播放。关闭远程协助即可停止；再次开启前可取消勾选。

仅在认证和 WebRTC 加密连接就绪后启动音频设备。系统声音和视频共用一条连接，采用 Opus 音频。音频设备失败会结束会话。为避免回声，同机连接请关闭共享声音。macOS 仅支持接收和播放，不采集系统声音。旧版主控提示「此主控端不支持系统声音」时，更新主控应用，或在被控端关闭协助、取消共享声音后重新开启。原生桥接接口已更新，本地构建两端均需重新编译 WebRTC 库，不能复用旧版 DLL 或 dylib。

CTest 的 `m1-video` 在 Windows `full` 构建使用真实 PeerConnection，在 `clients` 和 `macos-dev` 构建使用媒体替身。两种测试均经过本机 WSS 认证，检查画面变化、合成双频音、结束清屏、签名绑定和版本不兼容。合成音不经过物理音频设备。

### 一次性控制通道授权

启动时默认勾选「允许鼠标」和「允许键盘」，本机打开「允许他人远程协助」时生效。本轮协助开启期间，每次连接都按所选权限授权。每次重连仍需验证设备身份和有效验证码，主控端需重新勾选转发。JPEG 版本不提供该选项。

**真实桌面（两台机器）**：Windows `full` 被控端正常启动，不带 `--test-picture`。选择局域网地址，开启协助前在「桌面控制」核对权限。取消「允许键盘」仅授予主屏鼠标控制，取消「允许鼠标」则为只读。键盘输入会发送到前台应用。只向可信人员提供验证码。真实桌面的同机连接保持只读。

**主控操作**：看到画面后，按需勾选「转发鼠标」或「转发键盘」。没有键盘授权时不显示键盘开关。键盘只在会话画面获得焦点时转发，支持英文字母、数字、Shift、Ctrl、方向键和部分编辑导航键，不提供输入法文字同步。开启键盘转发时，在主控按 Esc 可停止两种转发，但不撤销授权。切走会话窗口或最小化也会释放键鼠，切回后须重新勾选。

**游戏鼠标（Windows full）**　先勾选「转发鼠标」，需要键盘时也勾选「转发键盘」，关闭会话信息面板后点击「游戏鼠标」。光标会隐藏并锁在画面中央，移动鼠标可连续转向。这个功能与画质档位无关。按 Esc 即可退出并停止键鼠转发，即使没有键盘授权也能退出。返回桌面操作时重新勾选「转发鼠标」。旧被控端、未授权和真实桌面同机连接不提供游戏鼠标。详见[双机游戏验证](docs/lab.md#Windows-游戏相对鼠标)。

**被控端停止控制**：点击「撤销授权」或在真实桌面按住本机 Esc，主控会话窗口恢复「只读预览」，画面继续更新。若撤销通知发送或校验失败，则结束会话。主动撤销后，重连仍为只读。要重新授权，请关闭协助、确认键鼠选项后再开启。

控制通道就绪后，撤销授权或结束连接可在被控端点「释放记录 → 复制 JSON」，查看最近一次停止控制的原因和本机释放耗时。记录不含按键内容，只保留在内存中，再次授权或退出前请先复制。测试画面只记录通知，不代表真实桌面已释放键鼠。详见[键鼠释放计时](docs/lab.md#键鼠释放计时)。

**安全回环（可同机）**：Windows `full` 被控端用 `--test-picture` 启动，在「控制通道」保留两项默认勾选并开启协助。主控开启相应转发后，鼠标操作显示圆点、按钮和滚轮值；按住键盘按键显示绿色方块和按住的键数，不显示输入内容，不操作系统桌面。

详见[双控制通道回环](docs/lab.md#M1-双控制通道回环)。原生库需从同一提交重新构建。

### 本机和局域网连接

跨子网时由管理员在两端分别配置 `site-directory.json`，重启确认两边均显示「站点目录」。主控只向登记的 IPv4 单播查询，不会回退广播；被控限制主控来源和公钥指纹。仍须手动开启协助并使用有效验证码。不需要公网服务，尚待跨子网真机验证。以下同网段广播步骤适用于未配置目录的默认模式。

主控端和被控端均需升级到支持验证码设置的新版本（协议 v3）。两台电脑联测时将它们接入同一 IPv4 子网，且网络须允许设备间的 UDP 广播及通信。若防火墙拦截，仅在被控端为可信本地网络放行入站 UDP `47822`（设备发现）和所选 TCP 端口（WSS，默认 `47821`）。

关闭远程协助后可修改监听端口。使用 `1–65535` 的十进制整数，不加前导零。成功开启协助后才保存端口；端口被占用或保存失败时，协助保持关闭。重启后保留端口，但默认仍关闭协助并选择回环地址。主控端按设备 ID 自动发现端口，无需手动填写。

1. 在被控端选择 IPv4 地址和验证方式，再打开右上角的「允许他人远程协助」。同机测试请选择 `127.0.0.1`。
2. 在主控端填入被控端的设备 ID 和任一已启用的验证码，然后点击「请求连接」。
3. 验证通过后自动连接。Windows 默认共享当前用户桌面的主屏幕。WebRTC 构建等视频连接就绪后开始采集；JPEG 预览限制为 960×540、每秒最多 8 帧、一次一帧在途。
4. 主控端自动打开独立会话窗口，按原比例显示画面和接收分辨率。主窗口保留设备指纹和连接状态，点击「显示会话」可找回最小化的窗口。
5. 关闭会话窗口、点击「本地结束」或在主窗口点击「断开」都会结束连接并清屏。被控端关闭「允许他人远程协助」也会结束会话。主控端可在原主窗口输入当前有效验证码重新连接。

主控端点「首帧记录」可查看最近 10 次点击连接至首次画面换帧的耗时、未出画次数和 P50/P95，支持复制脱敏 JSON。记录只保留在内存中，切换测试设备前请清空。此读数不等同于被控端授权到主控屏幕实际显示的耗时。

在独立会话窗口右上角点「会话信息」，可查看每秒更新的网络往返延时、接收端帧处理延时、接收帧率、带宽和视频丢包率，以及加密通道、编解码器、编码模式、采集方式和两端 IP、版本、系统。「加密通道」按「传输协议 + 连接方式」显示，例如「UDP + 局域网直连」。打开和关闭会话信息时，键鼠继续转发。面板内的点击和滚动只操作本地界面，面板外的远程画面仍可操作。切走窗口、最小化、撤销或断开后不会自动恢复。IP 仅在本次会话内展示，分享截图前请遮挡。

原生构建需要新版 WebRTC 库（含 `remoteVideoCreateV6`、`remoteVideoSendTexture`、`remoteVideoTakeFrame`、`remoteVideoSetWakeup`、`remoteVideoCanSubmit` 和 `remoteVideoStatsV3`），建议两端使用同提交的 Actions 产物。当前 WebRTC 仅允许 UDP 直连，不提供 TURN 中继。缺少统计、等待样本或旧被控端未提供的信息显示「—」。

排查卡顿时，打开「会话信息 → 视频分段耗时」，对照画面流畅时和卡顿时的采集排队、编码、收发缓冲、解码和 Qt 换帧耗时。各项按区间独立统计，不能相加作为端到端延迟。详见[统计口径与复测](docs/lab.md#Windows-双机卡顿复测)。

## 验证码与测试

两端升级后，设备 ID 正确且被控端确认验证码不匹配时，主控显示「验证码错误」。请核对临时码是否已刷新、所用验证方式是否已启用。设备离线、ID 不匹配、网络不通或旧版被控端未返回错误时，主控仍显示「未找到可连接的设备」。

- 9 位设备 ID 由持久设备公钥派生，同一本机数据目录重启后沿用该 ID。全局唯一分配需要统一的设备注册服务。
- 可选择仅随机、仅自定义，或两者均可用。自定义验证码由 8–16 位英文字母和数字组成，至少各含一个。修改后旧的自定义验证码失效。双模式下任一种有效验证码即可连接。
- 16 字符的临时验证码默认隐藏，眼睛按钮可切换显示。「立即刷新」可使旧码立即失效。自动刷新可选每次远程结束（默认）、每小时、每 12 小时、每 24 小时或关闭。设为关闭时，重启仍沿用当前码，手动刷新可更换。定时刷新从上次生成起算，已建立会话继续运行。
- 两端通过 scrypt 派生验证码密钥，再用 HMAC-SHA-256 证明持有该密钥。发现响应绑定查询随机数、IPv4 端点、TLS 证书和设备公钥指纹。主控端核验证书指纹与有效期，两端以 P-256/SHA-256 签名核验当前会话。自定义验证码只保存派生密钥，临时码保存在用户私有配置中。当前入口限定在可信局域网，发现证明仍可被用于离线猜测低强度自定义验证码。
- macOS 开发版的私钥存放在各自用户的 `~/Library/Application Support/miniRemote-host/` 和 `~/Library/Application Support/miniRemote-viewer/`。设备密钥由当前用户目录保管，历史配对记录不参与会话授权。正式 Windows 密钥存储按设计使用 CNG。
- 两端连接后每 500 ms 发送心跳，连续 2 秒未收到当前会话的心跳即结束连接。CTest 覆盖回环与本机非回环接口的自动连接、验证模式、验证码刷新和重启保留、旧会话签名、TLS 证书及设备身份验证、预览帧门控和断线清屏。没有非回环 IPv4 时跳过对应的单机接口测试。
