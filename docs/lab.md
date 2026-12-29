# M0 实验手册

验收以 [MVP 设计与验收](自建低延迟远程控制_MVP设计与验收.md) 第 9 节为准。每轮使用 `artifacts/<build-id>/<run-id>/` 保存命令、退出码、提交及工作区状态、系统、工具版本和原始输出。运行并达标记 `PASS`，执行后不达标记 `FAIL`，缺设备或必要证据记 `NOT_RUN`。

## M1.5 核心解耦进度

`src/api/SessionApi.h` 定义 C++20 会话接口，覆盖连接、授权、断开、输入、画质、状态快照、详情、统计和帧交接。`remote-api` 不链接 Qt。`remote-core` 和 `remote-session` 内部仍使用 Qt 的网络、事件循环和图像类型。Qt 客户端位于 `apps/qt/`，平台实现位于 `platform/windows/` 和 `platform/apple/`。

QML 通过 `SessionPresentation` 读取状态和操作会话。帧到达时，`PreviewItem` 在会话所属线程取得 `VideoFrame`，渲染线程优先使用原生纹理，必要时复制为 ARGB32。帧有效性或尺寸改变时才通知相应的 QML 属性。原生纹理只在帧租约内有效，场景图先释放纹理包装再释放帧。断开时会话清空当前帧并通知预览控件，随后关闭视频对端。

### Windows 独立构建和重连回归

在仓库根目录使用 x64 MSVC PowerShell，按 README 配置 Qt 和 OpenSSL 的路径。每次使用新的输出目录。以下命令分别使用传输替身和原生 WebRTC，第二组的 RTC 产物和 NVIDIA 头文件路径按本机实际位置设置。

```powershell
$options = @("-DCMAKE_PREFIX_PATH=$env:QT_ROOT", "-DOPENSSL_ROOT_DIR=$env:OPENSSL_ROOT")
./scripts/check-core-m15.ps1 -OutputDirectory out/m15-plain -CMakeOptions $options
$options += @("-DMINIREMOTE_M0_RTC_DIR=$PWD/out/rtc", "-DMINIREMOTE_NV_HEADERS=$PWD/out/nv-codec-headers/include")
./scripts/check-core-m15.ps1 -OutputDirectory out/m15-rtc -CMakeOptions $options
```

脚本将源码复制到不含 `apps/qt/` 的目录，使用 `windows-release` 从空目录构建。检查输出目录的 `core.xml` 和 `*-dependencies.txt`。四项测试必须实际执行并通过。`dumpbin /dependents` 检查公共接口测试不直接依赖 Qt，其他测试不直接依赖 Qt Quick 或 QML。无界面构建不生成 Qt Quick 纹理探针，完整客户端构建保留该探针。

在完整源码的 Windows Release 构建中执行 `ctest --preset windows-release -R '^m1-viewer(-scale-150)?$' --no-tests=error --output-on-failure`。与独立测试串行运行，避免争用发现端口。`sessionWindowLifecycle` 覆盖错误验证码、四次正常连接、最小化后断开与复连、旧帧和统计清理。将 JUnit、依赖清单和测试日志归档到当轮证据目录。回环使用合成画面和测试输入接收器，双机验收另行记录。

### Windows 原生会话窗口回归

在 Windows `full` 构建目录下运行 `ctest -R '^m2-dxgi-preview(-session)?(-scale-150)?$' -V --no-tests=error`。准备待测硬件编解码器，保持桌面已解锁、测试窗口可见且无遮挡。核对两轮的 `nativeSessionWindow` 和 `dxgiPreview` 都实际执行并通过。缺硬件导致跳过时对应硬件检查记为 `NOT_RUN`。

本机回环用红色合成帧检查普通窗口和最大化窗口进出全屏、鼠标位置，以及打开会话信息、切换画质、关闭面板后两处采样点的颜色。静止帧用例单独检查裁剪恢复，不依赖下一帧到达。150% 用例通过 Qt 缩放因子运行。跨屏 DPI 变化、双机延迟与物理显示帧率需要另测。

### Windows H.264 软件回退

在 Windows x64 `full` 构建基础上启用两个可选头文件目录。具体版本和校验值见 `third_party/versions.lock`。使用 Cisco OpenH264 v2.6.0 源码的 `codec/api`，以及 FFmpeg 8.1.1 的开发头文件（包括生成的 `libavutil/avconfig.h`）。FFmpeg 使用 MSVC、NASM 2.16.03、Git Bash 和 GNU Make 4.4.1 从源码构建。进入 VS x64 开发环境并在 FFmpeg 源码根目录使用 Bash 执行以下命令。

```bash
sh ./configure --toolchain=msvc --arch=x86_64 --target-os=win64 --prefix=../ffmpeg-sdk \
  --disable-static --enable-shared --disable-autodetect --disable-programs --disable-doc \
  --disable-debug --disable-network --disable-everything --disable-avformat --disable-avdevice \
  --disable-avfilter --disable-swresample --enable-decoder=h264 --enable-swscale --extra-cflags=-MD
make -j4
make install
```

仅安装中文 MSVC 语言包时，若配置脚本报告 `Unknown C compiler cl.exe` 且链接测试报 LNK1136，核对 `cl.exe -nologo-` 的版本行。本机在构建工作目录复制出 `configure.local`，将检测行的 `grep -q ^Microsoft` 改为 `grep -q Microsoft` 后用该副本配置。编译器探测通过后检查构建摘要，启用的解码器应仅有 h264，硬件加速列表为空。

已有完整 Release 缓存时，在项目根目录使用 PowerShell 执行以下命令。下例假设 SDK 和源码分别放在 `out/ffmpeg-sdk` 与 `out/openh264-2.6.0`。从 Cisco 官方站点取得的 `openh264-2.6.0-win64.dll.bz2` 需先核对校验值、阅读随附许可并解压到 `out/downloads`。本地应用不会自动下载 DLL。

```powershell
$b = 'out/build/windows-release'
cmake -S . -B $b "-DMINIREMOTE_OPENH264_HEADERS=$PWD/out/openh264-2.6.0/codec/api" `
  "-DMINIREMOTE_FFMPEG_HEADERS=$PWD/out/ffmpeg-sdk/include"
cmake --build $b --parallel 4
Copy-Item out/downloads/openh264-2.6.0-win64.dll $b
Copy-Item out/ffmpeg-sdk/bin/avcodec-62.dll,out/ffmpeg-sdk/bin/avutil-60.dll,out/ffmpeg-sdk/bin/swscale-9.dll $b
ctest --test-dir $b -R '^(m1-core|m1-software-h264|m2-dxgi-preview(-session)?(-scale-150)?)$' -V --no-tests=error
```

- 仅软件编码需要 OpenH264，软件解码需要三个 FFmpeg DLL。使用应用目录和 System32 搜索，核对加载版本。安装测试时把所需文件放在暂存目录的 `bin`。默认安装脚本和 CI 不打包这些运行库。发布前需单独核对 Cisco 二进制许可、专利条件、FFmpeg 构建配置、许可文本和对应源码的提供方式。
- `m1-h264-tests.exe --software` 检查 SPS、P 帧、IDR、帧率估计抖动、码率变动、320×180 到 1280×720、红色 NV12 与 RGBA 回读、五帧池和销毁后的帧租约。运行库不完整时返回 77，记为 `NOT_RUN`。检查 `softwareSession` 三个方向组合在默认和 150% 缩放下均实际运行。该用例仅屏蔽相应方向的硬件候选，仍通过真实的运行库探测、配对、WebRTC 和原生窗口出画。检查 `unavailableSoftware` 三个拒绝用例均未启动采集。
- V6 桥接要求每次成功编码均有输出，OpenH264 关闭内部跳帧，会提示无法严格控制码率。720p30 是分辨率与帧率上限，3 Mbps 是配置目标。弱网码率、持续吞吐、无硬件编解码的老显卡及双机性能需另测。原生 DLL 内部固定的 NVENC/NVDEC 字符串不能用于确认实际模式，请查看会话信息和窗口日志。

本轮本机合成源记录见 `artifacts/667f2f2-local/soft-001/`。

### Windows AMD AMF H.264 编解码

在 Windows x64 `full` 构建中指定 `-DMINIREMOTE_AMF_HEADERS=<AMF>/amf/public/include`，版本见 `third_party/versions.lock`。只使用头文件，不随包复制驱动 DLL。发布前核对 AMF 的 MIT 声明及标准相关许可说明。

1. 运行 `m1-h264-tests.exe --amf-checks`，检查 High 4.2 参数集、IDR/P 帧及非法输出拒绝。系统缺少 `amfrt64.dll` 时，测试夹具更改适配器副本的厂商 ID。核对每个可用 DXVA 设备的 `PASS missing AMF -> same adapter DXVA`、实际颜色和 LUID。有其他硬编时还需看到 `PASS missing AMF -> next encoder`。缺对应条件的分项记 `NOT_RUN`。
2. 在具备 H.264 硬编硬解的 AMD 设备上运行 `m1-h264-tests.exe --amf`。每卡应有两条 `PASS AMF -> AMF`，覆盖 720p30、1080p60、首个 IDR、P 帧、请求 IDR、调速、尺寸切换、颜色与纹理租约。有本卡 DXVA 时检查 `also DXVA true`，有 NVENC 时另测 NVENC → AMF。无 AMD 适配器返回 77，存在 AMD 但无法完成该硬件用例返回 1。仅单方向可用的设备另用正常入口按方向验证。
3. 按原生窗口步骤运行默认和 150% 缩放，检查 `dxgiPreview(amf)`、`nativeSessionWindow(high42)`、设备和解码器标识。AMD 主屏使用 High 4.2 时核对被控端的 GPU 编码引擎、主控端的 AMF 或 DXVA 标识和画面。High 5.1 仍走 NVIDIA。双机吞吐、弱网切档、首帧与稳定性按 A2、A3、A7、A9 单独验收。

本机记录见 `artifacts/fa36c56-local/amf-001/`。缺驱动回退使用模拟厂商 ID 和实际 Intel、NVIDIA 设备。AMD 真机验收为 `NOT_RUN`。

### Windows Intel H.264 编解码

检查日志中的 `oneVPL stage=encode_sync` 和 `oneVPL stage=decode_sync`。状态 1 表示等待 500 ms 后异步工作仍在进行。编码端应在位流描述符离开作用域前关闭编码器和会话，解码端应先关闭解码器再释放表面。记录超时方向与下一次打开结果，单次解码失败沿用原关键帧判定规则。

在 Windows x64 `full` 配置中增加 `-DMINIREMOTE_VPL_HEADERS=<libvpl>/api`。使用 `third_party/versions.lock` 固定的 Intel libvpl 头文件。系统目录需有驱动提供的 `libvpl.dll` 和可用的 Intel 硬件运行时。测试保留原 DXGI 索引，名称相同的适配器按 LUID 区分。

1. 在构建目录运行 `ctest -R '^m1-intel-h264$' -V --no-tests=error`，或设置 `$env:QT_FORCE_STDERR_LOGGING='1'` 后运行 `./m1-h264-tests.exe --intel`。未打开任何 Intel 硬解时返回 77。只记录实际执行的适配器和方向。
2. 检查两档合成红色画面的 QSV → oneVPL 回环、High 4.2 SPS、首帧、P 帧、请求 IDR、码率与帧率变化、NV12/RGBA 读回、设备 LUID、分辨率变化及五帧池的释放与恢复。若本卡 DXVA 可用，还应有 `also DXVA true`。有 NVENC 时另测 NVENC → oneVPL。帧率配置通过不代表持续吞吐达标。
3. 运行上述原生会话窗口回归。检查 `dxgiPreview(onevpl)` 和 `nativeSessionWindow(high42)` 的实际输出。主屏连接 Intel 且 oneVPL 可用时，后者应显示 oneVPL。协商到 High 5.1 时仍使用 NVDEC。旧 RTC DLL 内部统计名称固定为 NVENC/NVDEC，不能作为实际后端的证据。
4. 在未启用 Intel 头文件的构建中重复 High 4.2 回环，检查主屏 Intel 的 DXVA 和可用的 NVENC。单独验证无 Intel 运行库的目标机、仅核显的双机互通以及真实桌面性能。

本机 HD 630 和 GTX 1050 Ti 的合成源记录见 `artifacts/d8dc42c-local/intel-001/`。QSV 接收系统内存 NV12，oneVPL 解码输出留在 D3D11 设备上。每次同步等待上限为 500 毫秒。

HD 630 上从 1080p60 的 6,000 kbps 请求降至 2,000 kbps 时，驱动报告 `MFX_WRN_INCOMPATIBLE_VIDEO_PARAM`，实际配置为 2,148 kbps。测试覆盖降码率、携带参数集的 IDR 和恢复升码率。检查日志中的 `requested_kbps` 与 `actual_kbps`。后者为读回的驱动目标值，实际网络吞吐需另测。连续合成帧记录见 `sequence.log`，固定 Intel 和自动选择各运行 320×180、1280×720、1920×1080 三组，每组 120 帧。

### Windows H.264 DXVA 硬解

在 Windows `full` 构建目录执行 `ctest -R '^m1-dxva-(probe|decode)$' -V --no-tests=error`。也可设置 `$env:QT_FORCE_STDERR_LOGGING='1'` 后分别执行 `./m1-h264-tests.exe --probe-dxva` 和 `./m1-h264-tests.exe --decode-dxva`。

- `probe` 记录每个适配器的 H.264、H.265 Main 解码器创建结果。创建成功仅代表资源可分配。
- `decode` 用 H.264 High 4.2 合成帧逐卡检查 IDR、P 帧、变分辨率、NV12 和 RGBA 回读、适配器 LUID、帧池饱和恢复和解码器销毁后的帧租约。本机有可用 NVENC 时额外编码 720p、1080p 红色画面并交给每张可用卡解码。缺 NVENC 时这两项单独记为 `NOT_RUN`。无可用 DXVA 解码器时返回 77，未打开的适配器均不计通过。
- 窗口回归检查 `nativeSessionWindow(default)`、`nativeSessionWindow(high42)` 和 `dxgiPreview(nvdec/dxva)` 的实际结果。核对日志中 `session decoder` 和会话信息的解码模式。旧版 RTC DLL 的内部实现名固定为 NVDEC，不能据此认定实际解码后端。故障注入用例会主动提交无效纹理并验证停用输入和断开重连。

本机合成源与 WebRTC 回环证据见 `artifacts/078f8f6-local/dxva-001/`。AMD、无 NVIDIA 设备的独立主控、双机时延及实际呈现帧率需另测。

### Windows NVIDIA 旧驱动验证

在 Windows x64 开发者终端中使用固定提交的 RTC 产物和两套 FFmpeg/nv-codec-headers。下面的路径沿用 Windows CI 布局。旧接口只用于 Windows 会话编解码和 `m1-h264-tests`，不改变独立 M0 探针和外部 FFmpeg 的版本要求。

```powershell
cmake --preset windows-release -B out/build/nv-dual `
    "-DCMAKE_PREFIX_PATH=$env:QT_ROOT" "-DOPENSSL_ROOT_DIR=$env:OPENSSL_ROOT" `
    "-DMINIREMOTE_M0_RTC_DIR=$PWD/out/rtc" "-DMINIREMOTE_NV_HEADERS=$PWD/out/nv-codec-headers/include" `
    "-DMINIREMOTE_NV81_HEADERS=$PWD/out/nv-codec-headers-81/include"
cmake --build out/build/nv-dual --parallel 4
$env:QT_FORCE_STDERR_LOGGING = '1'
./out/build/nv-dual/m1-h264-tests.exe --require-encoder
ctest --test-dir out/build/nv-dual --output-on-failure --no-tests=error
```

驱动报告的 NVENC 最高版本达到 12.2 时使用新版接口。8.1 至低于 12.2 时，双版本构建选择 8.1 低延迟预设，使用固定 20 个 H.264 解码表面。8.1 没有逐帧解码状态查询，检查解析、解码、阻塞映射、帧复制和解除映射的返回值。新版仍检查逐帧状态。设备能力探测失败时，按双方共同能力尝试其他 GPU 或 H.264 软件路径，无共同方案时终止视频连接。混合显卡上，Intel 主屏可能需要 CPU 回读，接收端 Qt 也可能使用 CPU 图像转换。

严格模式要求编码和解码均可用，核对 6 条 PASS 和退出码 0。默认模式仍允许只测硬解，缺硬解返回 77。对照测试使用独立构建目录并指定 `-DMINIREMOTE_NV81_HEADERS=`。在 391.25 上，开启 `MINIREMOTE_VIDEO_TRACE=1` 运行 `m1-video-tests.exe authenticatedVideoAndStop -o -,txt`，双版本构建的两端应记录 `hardware_h264=true`，仅 12.2 的对照组应记录 `false`。合成回环不计为 A2 双机通过。

### macOS 独立构建和联合回归

先在仓库根目录验证不查找 Qt 的公共头文件，再复制源码到新目录。独立测试使用本机回环、合成图像和测试输入接收器。各构建依次运行，避免争用发现端口。

```sh
cmake --preset macos-api -DBUILD_TESTING=ON
cmake --build --preset macos-api --parallel 4
ctest --test-dir out/build/macos-api --output-on-failure

mkdir -p out
root=$(mktemp -d "$PWD/out/m15-check.XXXXXX")
mkdir "$root/source"
cp -R CMakeLists.txt src third_party tests platform scripts "$root/source/"
test ! -e "$root/source/apps/qt"
cmake -S "$root/source" -B "$root/build" -DCMAKE_BUILD_TYPE=Debug \
    -DMINIREMOTE_BUILD_QT_APPS=OFF -DBUILD_TESTING=ON
cmake --build "$root/build" --parallel 4
otool -L "$root/build/m1-video-tests" "$root/build/pairing-tests"
ctest --test-dir "$root/build" --output-on-failure -R '^(m15-api-types|m1-core|m1-video|pairing)$'
```

核对 `otool` 输出中没有 Qt Quick 和 QML。复测原生 WebRTC 时，另用空构建目录，改用 `-DCMAKE_BUILD_TYPE=Release`，增加 `-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 -DMINIREMOTE_M0_RTC_DIR="$PWD/out/rtc-mac"`。核对固定提交及桥接源码，当前库应导出 `remoteVideoCreateV6`。回到完整仓库，依次按 README 运行 `macos-dev` 和 `macos-rtc` 的配置、构建和 CTest 命令。离屏界面测试跳过 Metal，需另查 `m1-metal-preview` 中的 `metalPreview()` 是否实际通过。

2026-12-26 在 Intel Mac 上，纯 C++ 接口测试通过 1/1，无界面开发版和 WebRTC 版各通过 4/4，完整 `macos-dev` 和 `macos-rtc` 各通过 23/23。两次独立 Metal 测试均通过。命令、JUnit、依赖检查和测试日志见 `artifacts/m15-0a03ade-worktree/combined-20261226-1845/manifest.json`。Windows 发布构建和双机 A1、A2、本地 A8、A9 的 LAN 首帧及桌面音画验收仍为 `NOT_RUN`。

## M1 主控点击至首帧（A9 辅助诊断）

Windows full 使用原生 DXGI 提交，macOS 和 WSS 预览使用 Qt 换帧。记录从主控端点击「请求连接」到首帧提交或换帧的耗时。DXGI 提交仅表示 Present 调用成功，不证明画面已扫描到物理显示器。会话窗口标题显示「点击至首帧 … ms」。数值使用主控端单调时钟，包含发现、认证、建链、解码与绘制，不能作为被控端授权至主控物理显示的耗时。

用同一构建的两个客户端连接，记录构建号、测试图或实际桌面、网络环境和每次连接的标题读数。错误验证码应无读数，正常连接每次只显示一个结果，缩放、重绘不改变结果，断开后复连重新计时。未出现画面时记录失败，不填 0。A9 正式 LAN 验收仍需用同一采集时钟或有误差上界的对齐证据测量 10 次授权至显示，p95 ≤2 秒。

### M1 首帧自动汇总（A9 辅助诊断）

Windows `full` 或 macOS 开发包在本轮测试中设置 `MINIREMOTE_VIDEO_TRACE=1`。主控端首次完成呈现会输出 `video_first_swap`（Qt）或 `video_first_present`（DXGI）。相应的 `authorization_to_first_swap_ms` 或 `authorization_to_first_present_ms` 使用主控端单调时钟，起点是收到签名授权，终点是对应的 Qt 换帧或 DXGI Present 成功。点击耗时字段也随事件名称使用 `swap` 或 `present`。事件只写入标准错误，不包含设备 ID、地址或验证码。

把同一轮 10 次连接的主控端日志保存为 JSONL 后运行：

```powershell
python scripts/check-first-frame-m1.py .\viewer-1.jsonl .\viewer-2.jsonl .\viewer-3.jsonl
$LASTEXITCODE
```

脚本要求 10 个不同的会话尝试都同时有 `video_start` 和对应的首帧事件。Qt 换帧样本按最近秩计算 `authorization_to_first_swap_ms` 的 p95，默认阈值为 2,000 ms。样本不足、缺首帧、重复事件或字段损坏时输出 `NOT_RUN` 并返回 2，10 次完整样本超出阈值时输出 `FAIL` 并返回 1，完整且过线时输出 `PASS` 并返回 0。该日志使用主控端时钟，不能替代两台物理设备同一采集时钟的正式 A9 首帧证据。

### M1 30 分钟会话稳定性日志（A9 辅助诊断）

日志中的视频事件应依次为一次 `video_start`、连续的 `video_sample` 和可选的 `video_end`。出现结束事件时，最后一次采样到结束的间隔也计入 `max_sample_gap_ms`，超过上限记为 `FAIL`。事件顺序错误记为 `NOT_RUN`。

用 Windows `full` 包中的 Python 3.9 以上脚本和同一构建的两端。主控、被控分别在包根目录启动记录。按 A9 场景，LAN 档要求 `direct_udp`，TURN 档要求 `relay`。共享系统声音保持开启，正常连接后连续运行至少 30 分钟。结束时先正常断开会话，再退出客户端。

被控端：

```powershell
python scripts/compare-video-m1.py --record auto --out artifacts
```

主控端：

```powershell
python scripts/compare-video-m1.py --record viewer --out artifacts
```

把脚本打印出的 `host.jsonl`、`viewer.jsonl` 路径复制到任一端，LAN 游戏档示例：

```powershell
python scripts/check-stability-m1.py 'C:\runs\host.jsonl' 'C:\runs\viewer.jsonl' --route direct_udp
```

TURN 桌面档把 `--route` 改为 `relay`。汇总要求两端为同一构建、同一会话、同一连接尝试且声音已启用。被控端必须持续使用 `d3d11_nv12_nvenc`。主控端至少 30 分钟每个采样都有新接收帧和 Qt 换帧，默认采样间隔上限 2.5 秒，路径必须保持符合本轮要求。提前结束、零帧区间、遥测断档、路径变化或进程异常返回 `FAIL`。缺日志、少于 30 分钟或两端标识不一致返回 `NOT_RUN`。成功时 `stability_status=PASS`，但整体 `A9=NOT_RUN`，因为日志采样不能证明屏幕没有持续卡死。仍须保留两端原始日志、环境、路径证据和拍屏录像，用录像补足物理冻结检查。

在主控端主窗口点「首帧记录」查看本次运行最近 10 次已有结果的尝试。新一轮开始前及更换设备、画面来源或网络后先清空。每轮结束点「复制 JSON」，保存为该轮的 `first-swap.json`。复制内容不含设备 ID、验证码、地址或指纹，退出程序后不再保留内存记录。

- `click_to_first_swap_ms` 按时间从早到晚排列。出画时即记录一次；验证失败、取消或出画前断开记为 `null` 并累加 `no_frame_count`。等待中的连接不计入。
- `p50_ms`、`p95_ms` 仅使用有读数的样本，采用最近秩法（升序第 ⌈样本数 × 分位数⌉ 项）。全部未出画时两项均为 `null`。不得用成功样本的分位数掩盖失败，也不据此判定 A9 通过。

## M1 会话信息

使用同一提交的 Windows `full` 被控端和 macOS `macos-rtc` 或 Windows `full` 主控端，更新两端原生库。通过正常 GUI 连接，打开控制窗口右上角「会话信息」，等待至少 3 秒。指标每秒更新，异步 RTC 报告在下次采样时读取，缺样本显示「—」。

- 网络延时：WebRTC 取当前选中 ICE 候选对的 RTT；WSS 预览取 WebSocket ping/pong 的 RTT。不能当作单向时延。
- 帧延时：WebRTC 按相邻报告的视频累计处理时长增量除以解码帧数增量，从该帧首包到达主控至解码完成；JPEG 仅计本地解码。接收帧率按主控交付给界面的新帧数除以实际采样秒数，不计算窗口重绘。两者不代替 A2 物理反馈或 A9 首帧验收。
- 带宽：选中候选对上下行字节增量换算为比特率，含该连接承载的音视频及控制，不含独立 WSS 信令。视频丢包率为区间新增丢包数（负值按 0）除以新增收到包与新增丢包之和；无包时不计算。JPEG 只统计图像下行载荷，不推测 TCP 丢包。
- 视频编码码率是发送端同一视频 SSRC 的 RTP 载荷字节减去重传字节后按报告间隔换算的估算值，包含视频载荷描述符，不是编码器输出字节精确计数。被控端在 WSS 心跳中附带可选的 `video_kbps`。缺报告或计数回退不显示。
- 实际分辨率取解码后的图像尺寸。Qt 呈现帧率按窗口完成换帧的新图像数除以采样时长，同一图像重绘不重复计数。该值不保证源端内容变化，也不能代替 A2 的物理显示测量。
- 「加密通道」显示「传输协议 + 连接方式」。RTC 仅在实际选中两端 host/UDP 候选后显示「UDP + 局域网直连」「UDP + 本机回环」或「UDP + 站点直连」。WSS 预览对应显示 TCP。中继标签仅用于实际 relay 候选，未知协议显示「—」，不代表已接入 TURN。主控和被控 IP 分别来自当前 WSS 本地与对端地址，不保存到首帧记录。
- 协议 v3 的授权消息可附 `host_info`（系统、应用版本、采集方式）及独立的 `host_info_signature`，绑定当前会话和尝试。未提供或签名无效时不显示这些字段，原有授权和媒体签名校验不变。

分别用测试图、Windows 主屏、开启及关闭声音复测。核对采集方式、协商的编解码器和模式、Opus、版本和当前地址；对比静止桌面与动态画面的下行变化。按住测试键时打开「会话信息」，确认按键保持按下，松开后远端同步释放。检查面板内点击和滚动仅在本地生效，面板外可继续操作远端。关闭面板后确认转发仍有效。面板打开时切走窗口或撤销权限，关闭面板后不得恢复转发。缩小窗口确认可滚动，断开确认菜单关闭、重连不沿用旧数据。另用同版 JPEG 双端验证 TCP/WSS 及缺失项。记录构建、拓扑和结果，截图先遮挡地址。

### 双机性能测试与报告

功能范围与交付顺序见[一键双机性能测试及报告生成](自建低延迟远程控制_MVP设计与验收.md#一键双机性能测试及报告生成)和[跨平台开发与发布顺序](自建低延迟远程控制_MVP设计与验收.md#跨平台开发与发布顺序)。

#### Windows 双机操作

1. 两台 Windows 真机使用同一份 Release `full` 客户端。被控端正常开启远程协助，按需授权键鼠，打开 Xonotic 或目标桌面。主控端用设备 ID 和验证码连接。在「会话信息」确认画质、当前解码器和网络路径。JPEG 预览没有此入口，未声明测试能力的旧版被控端会显示不支持。
2. 固定场景和画质，等画面稳定后打开「会话信息 → 双机性能测试」。场景只作记录。选择 30 秒、2 分钟或 10 分钟，点击「开始双机测试」。面板自动收起，两端显示倒计时。需要相对鼠标时在主控确认键鼠转发和「游戏鼠标」。游戏由测试者操作，复测时使用相同地图、路线或演示片段。测试期间保持画面可见。
3. 到时自动保存。提前结束时先按 Esc 退出游戏鼠标，再点工具栏倒计时，在面板点击「结束」。提前结束、会话断开或数据覆盖不足会生成部分报告。主控端在「会话信息」打开本次报告，或回到主窗口点「测试报告」。Windows 默认位置为 `%LOCALAPPDATA%\miniRemote-viewer\reports`，同名 HTML 可离线阅读，JSON 保留两端时序。报告仅保存在主控，强杀主控进程或磁盘不可写可能无法保存。
4. 验证自动结束、手动结束、断线及重连。各轮 `run_id` 唯一，按 `session_id` 和 `attempt_id` 关联会话。查看两端样本数、质量档、分辨率、媒体轮次、编解码器和负载。报告不含桌面录像、按键内容、口令、IP、设备指纹或原始 SDP。分享前核对报告中的系统、硬件型号与驱动版本。

已签名的 `host_info.performance_version=1` 表示支持该扩展。会话就绪后，主控在现有 TLS 心跳的 `performance_v1` 中请求本轮 ID 和时长，被控端在心跳回传限定字段。主控结束后从心跳移除请求。被控端在下一次心跳、连接断开或本地超时后停止。无需独立端口或脚本。主控按轮次过滤，按被控端本地经过时间去重。两端分别使用单调时钟，启动时间会相差心跳传输时间，禁止跨机直接相减。

采样沿用约 1 秒一次的实时统计，丢弃点击前已开始的区间。相邻区间间隔超过 2.5 秒或起止覆盖不足时标为部分报告。表格是有效区间值的算术平均和最近秩分位数。采集提交帧率按成功提交给视频通道的帧计算。RTT 变化为相邻同路由样本的绝对差，抖动缓冲为每帧平均等待。Windows CPU 为系统负载，GPU 为所有适配器中最忙引擎的进程利用率之和，后台查询结果在后续采样写入。旧编码路径或系统计数器不可用时可能缺字段。GPU 型号优先按选中的编解码设备记录，软件路径显示默认适配器。

提交空档按主控新画面 DXGI 提交或 Qt 换帧回调统计，包含起止等待，超过 50 ms 与超过 1 秒分别计数。静止桌面、最小化或视频恢复也可能形成空档。帧间隔分位只统计相邻回调。报告中的高负载、丢包和空档为诊断提示。真实显示帧率、冻结和输入到画面反馈仍需按 A3 采集外部证据，并保留同场景本地对照。报告本身不判定 A3 通过。

#### macOS 双机回归计划（待实施）

按主控 → 被控分别执行以下用例。使用支持 WebRTC 的发布构建，先选双方均支持的桌面档。新版 macOS 客户端使用 Swift、SwiftUI 和 AppKit，不依赖 Qt。待原生采集和编码就绪后再验收 Mac 被控端。

| 方向 | 检查重点 |
| --- | --- |
| macOS → Windows | 在 Mac 主控发起 30 秒测试，确认两端倒计时和自动结束。断开后从 Mac 主窗口打开历史报告，核对 Windows 采集与编码、Mac 解码与换帧或呈现数据。 |
| Windows → macOS | 在 Windows 主控发起 2 分钟测试并提前结束。确认 Mac 被控停止采样，Windows 保存部分报告。另测拒绝或撤销屏幕录制权限，确认测试不会绕过授权。 |
| macOS → macOS | 两台 Mac 运行默认 10 分钟测试，核对本地 HTML 与 JSON。另起一轮中途断开，再重连测试，确认保留部分报告，新旧样本互不混用。 |

每个方向核对系统与芯片型号、CPU/GPU 负载、实际编解码器及渲染路径。平台不提供的指标应显示缺失。对照 JSON 原始样本复算 HTML 的样本数、均值和 p95。另测旧端不支持、报告目录不可写时的提示和会话可用性。按方向分别归档构建号、设备环境、操作步骤和脱敏报告。macOS 桌面回归与 Windows 游戏档 A3 分开判定。

### Windows 双机卡顿复测

两端使用同一构建的 Windows `full`，同时更新含 `remoteVideoCreateV6`、`remoteVideoSendTexture`、`remoteVideoSetWakeup`、`remoteVideoCanSubmit` 和 `remoteVideoStatsV3` 的原生库。每轮固定同一组设备、网络、显示器刷新率和窗口大小，保留构建号、显卡和驱动版本。

Windows 被控端取帧时若 NVENC 正在编码，DXGI 继续采集，应用只保留最新一帧。硬编空闲后会话线程再取帧并提交。每次覆盖都从新帧就绪时重新计时。已提交给 WebRTC 的帧仍由 WebRTC 调度。JPEG 沿用原有发送策略。

`m1-video` 的 `asyncDesktopDeliversLatestFrameAndStopsOnFailure` 模拟硬编繁忙期间连续发布 100 帧，核对一次采集通知、99 次替换、恢复后只取最后一帧及繁忙期间的采集错误上报。`encoderWakeupDoesNotCrossSessions` 检查断开前已排队和断开后才完成的通知。双机复测时，用优化前后的构建分别跑同一段 1080p60 动态画面，对比替换数、采集后排队、提交至硬编入口及 A2 输入反馈。替换数增加本身不能说明延迟改善。

**双机自动记录与对照**

从同一次 Actions 构建解压新版 Windows `full` 包，两端各自在包根目录打开 PowerShell，使用 Python 3.9 或更高版本。每轮先启动被控端，再启动主控端。脚本只给本次子进程设置环境变量，仍通过正常界面开启协助、验证和连接。每次启动只连接一次，选「高清 · 1080p60」，让同一段动态桌面持续至少 135 秒，然后断开并退出两端应用。固定声音、硬件、网络、刷新率和窗口大小，另存两端 CPU/GPU 负载与驱动信息。

| 轮次 | 被控端 | 主控端 |
| --- | --- | --- |
| CPU 回读 | `python scripts/compare-video-m1.py --record cpu` | `python scripts/compare-video-m1.py --record viewer` |
| 自动选择 | `python scripts/compare-video-m1.py --record auto` | `python scripts/compare-video-m1.py --record viewer` |

每次命令打印本次的 `artifacts/<提交号>/video-*/host.jsonl` 或 `viewer.jsonl` 路径。保留原文件，按轮次复制四份到同一目录，依次命名为 `cpu-host.jsonl`、`cpu-viewer.jsonl`、`auto-host.jsonl`、`auto-viewer.jsonl`。在包根目录汇总，按实际位置填写文件路径。

```powershell
python scripts/compare-video-m1.py --compare cpu-host.jsonl cpu-viewer.jsonl auto-host.jsonl auto-viewer.jsonl
```

- 脚本启用 `MINIREMOTE_VIDEO_TRACE=1`，保存构建号、模式、进程退出码、采集路径和 `video_start`、`video_sample` 事件。事件包含本次运行、会话和尝试 ID 及本机单调时间，不包含地址、设备 ID、验证码、按键或画面。默认启动不输出这些事件。
- 两端分别从首次高清档采样开始预热 10 秒，统计后续 120 秒内报告的读数。两端按会话和尝试 ID 匹配。缺路径证据、自动轮回退 CPU、重复连接、版本或声音不一致、切离高清档、非 1920×1080 GPU 呈现、采样中断超过 2 秒等情况退出码为 2，保留原记录排查。此处只判断诊断数据是否适合对照。
- 成功时打印 GPU 轮减去 CPU 轮的均值差，保存 `metrics.json`。两轮均保留各项读数的样本数、均值和 p95，替换计数另列总数。缺失字段不按零计算。被控端采集耗时以微秒计，主控端耗时以毫秒计。各项为约每秒报告值的统计，p95 反映这些报告值的分布。Qt 换帧和分段耗时不能证明物理呈现帧率及输入反馈延迟。A2 仍记 `NOT_RUN`，按设计稿另做三轮唯一源帧和物理反馈测量。

#### A2 双机拍屏测量

在两台 Windows 参考机上使用同一新版 `full` 包，按 A1 从主窗口连接真实主屏。两端均按设计稿记录设备、驱动、刷新率、LAN 路径和空载 RTT。以下采用同一台恒定帧率高速相机拍摄输入触发 LED 和主控端屏幕。LED 在主控发出空格键按下事件时同步点亮。普通键盘背光或软件指示灯无法提供这个时间基准。

1. 每轮用上表的 `--record auto` 和 `--record viewer` 启动两端。选高清 1080p60，确认 H.264 硬编硬解、GPU 纹理呈现和键盘转发均已开启。关闭遮挡画面的面板，鼠标移出标记区。被控端在包根目录另开 PowerShell，运行下方夹具。它在主屏全屏运行 150 秒，按 120 fps 生成源帧号，保持 1080p60 传输档位不变。请等它正常退出后再断开并退出客户端。提前按 Esc 会取消本轮。
2. 相机以至少 240 fps 拍摄，保留原片。选取主控首次完整显示夹具标记的相机帧为零点。前 10 秒预热，之后 120 秒操作，最后再保留 1 秒检查末次反馈。预热和尾段不触发新输入。采样段内从第 11 秒开始每 1.1 秒短按一次空格并松开，共 105 次。相邻触发须间隔超过 1 秒，避免反馈窗口重叠。保持夹具在被控端前台，主控焦点在会话窗口。每次按下会让最左两格黑白互换，长按自动重复不计。
3. 将本轮原始拍屏、`fixture.json`、`host.jsonl` 和 `viewer.jsonl` 归档到同一轮目录。按下面示例从同一原片提取两路灰度样本。把 `$first`、`$fps`、两处裁剪坐标换成现场值。屏幕裁剪区从左侧反馈对起，覆盖其后完整的 36 格帧号，取标记条中心窄行。LED 区只取灯芯。固定曝光与机位，不补帧、不删帧、不按慢动作播放速率换算。

```powershell
# 被控端
.\bin\remote-m0-texture-probe.exe --a2 | Set-Content -Encoding utf8 fixture.json
if ($LASTEXITCODE -ne 0) { throw 'Fixture failed' }

# 分析机，在各轮目录执行。裁剪参数顺序为宽、高、左、上
$first = 0
$fps = 240
$trim = "trim=start_frame=${first}:end_frame=$($first+131*$fps)"
ffmpeg -v error -i camera.mp4 -vf "$trim,crop=1824:16:0:532,scale=38:1:flags=area,format=gray" -fps_mode passthrough -f rawvideo screen.gray
if ($LASTEXITCODE -ne 0) { throw 'Screen extraction failed' }
ffmpeg -v error -i camera.mp4 -vf "$trim,crop=8:8:1880:532,scale=1:1:flags=area,format=gray" -fps_mode passthrough -f rawvideo led.gray
if ($LASTEXITCODE -ne 0) { throw 'LED extraction failed' }

# 包根目录，三个目录各对应一次独立连接
python scripts/compare-video-m1.py --camera round1 round2 round3 --capture-fps 240
```

另测 CPU 对照时，用 `--record cpu` 启动被控端，汇总三轮时加 `--cpu`。保持同一组设备和场景。脚本检查每轮两端日志、采集路径、源端换帧记录和相机帧号，按相机时钟统计首次出现的唯一帧和 LED 上升沿至反馈翻转的间隔。亮度按 8 位灰度计，LED 熄灭 ≤64、点亮 ≥192，互补格灰度差至少 64。帧号倒退、标记模糊或样本不全时保留原片核查。不要删去卡顿片段。相机时间分辨率为 `1000 / fps` 毫秒。

`metrics.json` 保留三轮逐帧索引、触发与反馈配对及最近秩分位数。每轮要求实际显示 ≥57 fps、帧间隔 p95 ≤25 ms、输入反馈 p50 ≤45 ms 且 p95 ≤75 ms，至少 100 次可识别反馈，超过 1 秒或无反馈的事件必须为零。退出码 0 表示三轮拍屏指标通过，1 表示有实测不达标，2 表示证据不足或无法配对。请同时核对原片与日志确实来自同一轮。脚本不自动核验原片来源、物理环境、A1 拓扑或 CPU/GPU 负载，这些证据仍需单独归档。

**仅检查 Windows 发送端 GPU 纹理路径**

在被控端的 `bin` 目录打开新的 PowerShell 窗口。以下命令每次启动正常界面。第一轮按正常流程开启协助、验证连接、测试并退出被控端，再运行第二轮。关闭该 PowerShell 窗口即可清除本次测试的环境变量。

```powershell
$env:QT_FORCE_STDERR_LOGGING = "1"
$env:MINIREMOTE_FORCE_CPU_CAPTURE = "1"
Start-Process .\remote-host.exe -Wait -RedirectStandardError .\capture-cpu.log
$env:MINIREMOTE_FORCE_CPU_CAPTURE = "0"
Start-Process .\remote-host.exe -Wait -RedirectStandardError .\capture-auto.log
Select-String -Path .\capture-cpu.log,.\capture-auto.log -Pattern "capture_path="
```

确认两轮都协商 H.264 硬编，第一轮应记录 `capture_path=cpu_readback reason=forced`。第二轮在 NVIDIA 直连、未旋转的主屏上，首帧纹理编码成功后才记录 `capture_path=d3d11_nv12_nvenc`。检查后续是否出现回退，分开记录各次连接。主控端「画面传递」仅反映接收端呈现。缺少发送端日志时，GPU 直通记 `NOT_RUN`。

- 采集线程在归还 DXGI 帧前复制到最多 4 张自有 BGRA 纹理，编码线程对选中帧做等比缩放和颜色转换，复用一张已注册的 NV12 纹理。完成同步取码流并解除映射后才再次使用。动态桌面、静止切档和反复断开重连都要检查颜色、比例、出画和显存占用。
- `software_codec`、`rotation`、`non_nvidia_display` 表示使用 CPU 采集路径。`d3d11_multithread`、`d3d11_texture`、`texture_pool_full`、`desktop_size`、`invalid_target`、`rtc_texture`、`nvenc_texture_open`、`nvenc_texture_encode` 表示资源、提交或编码失败。本次连接回到 CPU 回读，H.264 仍由 NVENC 编码。验证回退后静止桌面也能恢复出画。重新连接时重新选择路径。

「会话信息 → 视频分段耗时」每秒刷新。分别记录流畅时和卡顿时的读数，结合 RTT、丢包率和帧率比较。各阶段使用本机时钟，异步报告和心跳存在采样偏移，以下区间均值不能相加或用来推算单向网络延迟。

| 读数 | 采样范围 |
| --- | --- |
| DXGI 等待新帧、回读与缩放 | 对实际取走的帧，分别测量本次取帧调用至纹理回调、回调至 CPU 图像就绪（含复制、映射和旋转）。静止补帧跳过两项，复用旧纹理切档只计回读与缩放。等待新帧受画面变化频率影响。GPU 路径没有 CPU 回读样本，回读与缩放显示「—」。 |
| 采集后排队、被替换的采集帧 | 从图像就绪到会话线程取走最新帧。替换数是本期取帧前被覆盖的待提交帧总数，与网络丢包分开记录。 |
| 格式转换与提交 | 会话线程缩放、像素格式转换及同步提交给 WebRTC 的耗时。测试图从此项开始。GPU 路径只计纹理提交，缩放与 NV12 转换在硬编入口之后执行。 |
| 提交至硬编入口 | H.264 帧从 WebRTC 视频源打时间戳至进入硬件编码器，包含 RTC 调度和预处理。起点在同步提交调用内。 |
| 视频编码、发送等待 | WebRTC 累计编码时间增量除以新增编码帧数，累计发送等待增量除以新增发送包数。 |
| 接收抖动缓冲、视频解码 | WebRTC 累计缓冲时间增量除以移出缓冲的新增帧数，累计解码时间增量除以新增解码帧数。两者与「收包至解码」有重叠。 |
| 解码交付后排队、被替换的解码帧 | 视频接收回调至会话线程取走该帧的等待时间，另计本期在接收槽中被新帧覆盖的次数。 |
| 预览接帧至呈现 | Qt 路径记录新画面首次触发 `frameSwapped`。Windows full 记录新帧到 DXGI `Present` 成功的时间。实际显示和输入反馈按 A2 单独测量。 |

被控端在现有 WSS 心跳中附带可选的 `video_timing_v1` 对象。耗时以整数微秒传递，包含有样本的 `acquire_us`、`readback_us`、`queue_us`、`submit_us`、`encoder_wait_us`、`encode_us`、`send_delay_us`，另用 `replaced` 记录帧数。主控忽略未知字段，缺样本时清空对应读数。断开后清空所有统计。旧端可忽略该对象，JPEG 会话不显示此分组。

1. 先关闭声音，用 `--test-picture` 连续移动指针和点击。再正常启动被控端，拖动同一窗口、滚动同一文档。分别在 720p30、1080p60 下观察，记录延迟是持续固定、越来越大，还是偶发停顿。静止桌面约每 500 ms 补帧，比较帧率时保持画面持续变化。
2. 每轮打开「会话信息」，在未被面板遮挡的画面上继续操作。保持画面动态，例如在被控端本地持续滚动，等至少 3 秒，记录编解码器、画面传递、实际分辨率、ICE RTT、帧延时、接收和呈现帧率、丢包率、编码码率。截图前遮挡地址。复测最卡的组合时只改变声音开关。
3. 在拖动期间撤销授权，核对按键释放和画面持续更新。断开并重连，检查没有旧画面和输入重放。按 A2 测量物理输入反馈和唯一帧呈现，单独保存原始拍屏和测量记录。

## Windows 原生首连与复连

在支持 v3 和运行中恢复的 Release 构建中，设置 `$env:MINIREMOTE_VIDEO_TRACE='1'`，从构建目录运行 `.\m2-dxgi-tests.exe nativeSessionWindow:default`。该用例从新进程启动，第一次出画后断开，再用当前有效验证码立即连接。两次均应通过硬件视频和原生 DXGI 出画断言。日志按 `run_id` 分组，再按 `session_id`、`attempt_id` 区分每次连接。

- 对比两端 `video_probe` 的 `elapsed_ms` 和 `cache_hits`。前者包括后台排队及回到会话线程的时间，后者是本次复用的硬件候选数。首次应为零，设备稳定时立即复连双方均应命中。若触发运行中恢复，`initial=false` 的探测应为零命中。
- 记录主控 `video_first_present` 的 `click_to_first_present_ms` 和 `authorization_to_first_present_ms`，分别比较点击至首帧、授权至首帧。单机合成图回环数据只用于定位，A9 仍按双机原口径验收。
- 运行 `.\video-recovery-tests.exe pendingProbe`，核对两端分别取消后重连、超时、撤销、验证码过期和能力不可用。探测未完成时不得开始采集，旧连接的结果不得批准新连接。

## Windows 运行中编解码恢复

1. 在原生 v3 构建上用 `dumpbin /exports miniremote_m0_rtc.dll` 核对 `remoteVideoCreateHevcV1`、`remoteVideoCreateRoutedV1` 和 `remoteVideoCodecFailed`。运行 `ctest --test-dir out/build/codec-001 -R '^(video-recovery|m1-video|m2-dxgi-preview(-session)?)$' --output-on-failure`，按本地构建目录调整路径。
2. `video-recovery` 通过测试替身覆盖编码、解码、同卡 DXVA、换卡、High 5.1 回到 High 4.2、OpenH264、FFmpeg、音频线程重启、同时失败、选定设备消失、普通 RTC 错误、恢复超时、候选耗尽、撤销、断开、旧端及无效签名。检查旧轮次按键包被拒、首帧确认前不能控制、成功后再次失效会断开。
3. 设置 `$env:MINIREMOTE_VIDEO_TRACE='1'`，运行 `.\m2-dxgi-tests.exe nativeSessionWindow:default`。默认选择 H.265 且双方首选卡均支持 H.264 时，窗口出画后会注入一次编码器致命错误。按 `session_id` 和 `attempt_id` 对齐两端 `video_pause`、下一轮 `video_start` 和 `video_recovered`，检查 `media_round` 递增、画质归零、两端 `elapsed_ms` 不超过 10000。没有恢复事件时只记录窗口测试结果。换用缺少新增导出的旧 DLL 验证正常出画。
4. 双机使用正常 Qt 入口，在授权的故障测试环境复查真实编解码失效、按键和按钮释放、音频重启、撤销、应用退出和手动重新勾选控制。普通网络故障不应触发编解码重选。合成画面、回环和注入错误均不能替代真机设备故障及 A2、A3、A7、A8、A9 验收。

## 画质和帧率基线验收

按 [产品画质基线](自建低延迟远程控制_MVP设计与验收.md#分辨率帧率与画质策略)验证共 76 项。H.265 硬编硬解、H.264 硬编硬解、H.264 硬编 → FFmpeg 软解各测 4 种分辨率 × 5 种帧率，共 60 项。OpenH264 软编分别配合 H.264 硬解和 FFmpeg 软解，各测 4 种分辨率 × 2 种帧率（60、30 fps），共 16 项。两台设备互换角色时分别归档。

1. 先运行 `ctest -R '^m15-api-types$' --output-on-failure` 检查共享基线。用合成源逐档试编、读取实际参数、检查码流参数集。解码侧使用独立已知码流，记录首帧是否需要后续输入或排空缓冲。单帧解码成功只能计入功能验证。
2. 在正常主控窗口分别固定画质切帧率、固定帧率切画质，核对两端协商结果、视频参数和实际呈现。覆盖相同分辨率切换帧率、4K144 降到省流30、旧版连接、不支持的组合及编码器失效。确认没有 H.265 软件路径，H.264 双向混合都按实际方向显示。被控端使用或回退到 OpenH264 时，确认不展示或协商 90、120、144 fps。被控端硬编时，在码流规格和尺寸兼容的条件下从硬解切到 FFmpeg，确认发送帧率不因软解降档，单独记录实际解码与呈现帧率。
3. 按组合记录目标、协商值、实际编解码器、分辨率、采集/编码/接收/呈现帧率、标称与实际码率、延迟、掉帧及降档原因。省流标称码率留空。旧报告 `quality_index` 继续按 v3 解释。硬编码路径请求 144 fps 而编码器回读 60 时，144 fps 配置验证记 `FAIL`。实际帧率缺少持续采样时性能验收记 `NOT_RUN`。
4. 使用匹配的显示器、刷新率和动态内容独立进行双机验证。保留 A2、A3、A7 原有门槛。其他组合单列实测值，缺少设备、对应码流或验收依据的项目记 `NOT_RUN`。

## M1 视频编解码协商（现有 v3）

新版 Windows full 两端均支持原生协商 v3 时，检查 DLL 导出 `remoteVideoCreateHevcV1`。设置 `MINIREMOTE_VIDEO_TRACE=1` 核对两端 `video_start.hardware_h265` 和主控 `video_first_present.gpu_texture`。

- 运行 `bin/m1-h264-tests.exe --hevc`，记录各适配器的 DXVA HEVC 样本结果及通过的收发组合。检查各可用档位（含 1440p 和 4K）的 NV12 与 RGBA 红色画面、丢帧后 IDR 恢复、调速和 NVIDIA 纹理输入。无可用组合返回 77。单档提示 unavailable 时该档记为 `NOT_RUN`。
- 在两端检查 `remoteVideoCreateHevc51V1` 导出，运行 `m1-video-tests.exe nativeHevc51BridgeLoopback` 核对 SDP、码率边界、错误参数及 4K120 拒绝。用 `m2-dxgi-tests.exe nativeSessionWindow:default` 核对 `video_start.hevc_tiers`、菜单与双方交集，并检查切档后实际收到的纹理尺寸。缺少扩展导出时应保留旧版协商。
- 用两台 Windows 真机以相同步骤互换角色，合成测试图与真实桌面分开。逐档记录 1080p120、1440p30/60/120、4K30/60 的目标与实际像素、采集和呈现帧率、帧间隔及网络码率。双端确认 H.265 硬件路径，使用足够分辨率与刷新率的显示器。合成回环不计作持续性能通过。
- `m1-video` 中的 `nativeHevcBridgeLoopback` 使用固定 IDR 和 4096 字节填充数据验证 RTP 分片重组及 SDP 校验。`m2-dxgi-preview-session` 检查默认窗口和禁用 HEVC 编码后回到 H.264，`m2-dxgi-preview` 检查软件回退与性能报告。使用旧 DLL 复测默认和 High 4.2 窗口。合成图回环与双机性能分开验收。

兼容协商 v1 复用 WSS 握手。RTC 被控端在 `hello` 提示 `codec_version=1`。主控在 `request` 提交 `video_decoders`，被控端在 `approve` 返回 `video_encoders` 和选定的 `video`。能力值 1 已停用，不能出现在掩码中。2 代表硬件 H.264，4 代表可选的 High 5.1 扩展且必须同时有位 2。拒绝未知位、非法值或协商中途缺失的字段。在 v1 下 Windows `full` 主控只请求 H.264，缺少硬解或无共同硬件格式时终止连接。

`hello.h264_high51=true` 只提示被控端能识别扩展位。没有该提示时主控不发送位 4，主控未请求时被控端也不返回位 4。Windows 两端须使用导出 `remoteVideoCreateHigh51` 的 RTC 库，被控端额外试建 1080p120 编码器。双方能力交集包含位 2 和 4 时使用 `rtc-h264-high51` 前缀，SDP 的 `profile-level-id` 为 `640033`。普通硬件 H.264 保持 `64002a`。offer 和 answer 必须匹配签名配置，使用 `packetization-mode=1` 和 `level-asymmetry-allowed=1`。用 `MINIREMOTE_VIDEO_TRACE=1` 核对两端 `video_start.h264_high51`。

请求签名绑定解码能力，授权签名绑定双方能力和选定的媒体配置，SDP 签名沿用同一配置及当前会话和尝试。RTC 视频连接要求双方明确声明并签署编解码能力。协商不一致或无交集时结束会话，不能启动采集。重连重新检测。JPEG 不参与协商。

Windows `full` 使用已锁定的 `MINIREMOTE_NV_HEADERS` 编译，运行时从系统目录加载驱动。D3D11 纹理编码使用主屏所在设备。发送端试建 1080p60 NVENC，缺少 NVENC 时按适配器顺序尝试已启用的 AMF 或 QSV。接收端检查 NVDEC H.264 8 位 4:2:0 能力及解析器，缺少 NVDEC 时检查 AMF、oneVPL 或 DXVA。Mac 接收端试建强制硬解的 VideoToolbox 会话。探测不等于实际吞吐。硬编不使用 B 帧，按 RTC 分配调整码率，关键帧带 SPS/PPS。奇数尺寸裁掉最右一列或最下一行。每轮媒体保持已签名的编解码格式。纹理编码失败后改用 CPU 回读并以关键帧恢复硬编。CPU 路径编码也失败或连续三次关键帧解码失败时，按双方协商结果执行恢复或断开。

1. 重新构建原生库（含 `remoteVideoCreateV6`、`remoteVideoSendTexture`、`remoteVideoTakeFrame`、`remoteVideoSetWakeup`、`remoteVideoCanSubmit` 和 `remoteVideoStatsV3`），运行 `m1-video` 和 `pairing`，核对双端能力匹配、回退、无交集、签名绑定、旧版请求及重连清理。原生构建的 `nativeH264BridgeLoopback` 用固定 IDR 和编解码替身检查真实 PeerConnection、发送端可提交状态、错误 profile 拒绝、纹理引用释放、纹理失败后恢复 CPU 输入、奇数裁边、NV12 转换和编码失败上报，不能代替硬件验收。
2. 源码构建可运行 `ctest --preset windows-release -R m1-h264-hardware -V`（Mac 换成 `macos-rtc`）。检查红色 IDR/P 帧和 320×180 → 640×360 → 320×180 切换。无硬解时跳过，记 `NOT_RUN`；仅在同时可用 NVENC 时额外检查编解码回环和码率切换。Windows `full` 包的 `bin` 目录包含该硬件测试程序。
3. 使用同提交 Windows `full` 被控端和 Windows `full` 或 macOS `macos-rtc` 主控端，先用测试图，再用实际主屏。Windows `full` 主控仅有集显时检查 oneVPL 或 DXVA，所有硬解均不可用时验证 FFmpeg 回退，缺少兼容软件解码器时确认拒绝连接。换用能运行 NVENC 的被控端搭配 NVDEC 或 VideoToolbox 主控端，按协商结果确认「会话信息」为 H.265 或 H.264 硬件编解码，同时核对系统 GPU 视频引擎活动。记录两端版本、显卡、驱动、所选模式及出画情况。
4. 两种模式都按下节切档、开启声音验证 Opus、断开重连，核对画面更新、控制授权和清屏。Windows `full` 主控只呈现原生 H.265 或 H.264，检查「GPU · DXGI 独立交换链」。故意提交没有原生纹理的 H.264 帧，确认窗口显示错误、清除视频并停用键鼠转发；重连确认恢复呈现。无桌面硬件条件的 CTest 不计入 A3。Mac 主控使用硬解和 Qt Metal 后端时核对「GPU · Metal 纹理」，切到 Qt 软件渲染后端后应显示「CPU · 图像转换」。以上不计为 A2 性能通过。

在有图形会话和硬解的 Mac 上运行 `ctest --preset macos-dev -R m1-metal-preview -V`，确认 `metalPreview` 实际执行。用固定红色 IDR 验证 VideoToolbox 解码、Metal 颜色转换、Qt 窗口画面和清屏。测试在 CPU 回读时返回蓝色，检查 GPU 模式下回读次数为零，并验证无原生纹理时回退到蓝色。窗口抓图仅用于测试，不能替代双机 WebRTC 联测。

Windows 接收端最多保留 5 个设备缓冲，全部占用时继续解码参考帧并跳过该帧呈现。NVDEC 输出先在设备内复制 NV12，主控只对选中的帧执行 CUDA 转换和一次 RGBA 设备内拷贝。纹理按缓冲首次使用时注册，以 CUDA 映射和解除映射同步。正常纹理路径不回读像素，Windows 原生主控交接失败时显示错误并停用键鼠转发。硬解测试在解码器关闭后校验旧帧，Windows 额外在首块 NVIDIA 适配器读取 D3D11 纹理左上和右下角验证 RGBA。多显卡时核对该适配器与 CUDA 设备 0 一致。

## Windows 游戏相对鼠标

Windows `full` 被控端在已授权鼠标的 RTC 会话中通过签名的 `host_info.relative_mouse_version=1` 表示支持捕获。主控仅在验签通过且鼠标已授权时开放。两端均升级后可用，旧端继续使用桌面输入。真实桌面同机连接保持只读。

- 控制包仍为 48 字节。桌面、键盘和释放沿用 v1。相对鼠标用 v2，在原会话与尝试 ID 后按大端写入版本和类型（各 8 位）、事件序号（32 位）、捕获编号（16 位）、按键或滚轮值（16 位）、本轮累计 X/Y（各 24 位）。进入捕获走可靠通道，编号从 1 递增，每次累计值从零开始。退出沿用可靠的 `ReleaseAll`。
- 移动通过无序通道发送。按钮和滚轮通过可靠通道发送，携带发生时的累计位置和同一序列中的序号。接收端对较新的位置取模减法，单次有效差值范围为 −8388608 到 8388607。迟到的可靠按钮仍生效，已经应用的位移不重放。丢包后靠下一次位置更新补齐，末次移动丢失且没有后续更新时不保证补齐。
- 在本机 Windows 桌面保持解锁，运行 `ctest -R '^(m1-core|m1-video|m2-dxgi-preview(-session)?(-scale-150)?)$' -V`。窗口测试使用合成图和真实 RTC，短暂限制本地光标，在测试接收器检查相对移动、滚轮、右键、Esc、焦点转移和退出后的桌面点击。不会向系统注入远程按键。手工回环可用 `--test-picture` 检查圆点移动。

**双机实测（A3、A8）**

1. 完成桌面键鼠基线后，两台 Windows 真机从相同构建的正常入口连接。被控端以普通权限运行 Xonotic 0.8.6 的 `xonotic.exe`，进入离线机器人对局。记录地图、机器人数量、画面模式、分辨率、刷新率、灵敏度和键位。固定回放 `demos/the-big-keybench.dem` 可另测画面，操作验收须进入实际对局。
2. 主控先启用键盘和鼠标转发，再点击「游戏鼠标」。在 1080p60 检查连续同向转身多圈、反向微调、按住 W 同时转向、连击、右键和滚轮。对照本机操作，检查是否有边界停转、突然跳转或键鼠残留。仅授权鼠标时复测 Esc 退出。分别验证失焦、最小化、被控端撤销、断线和关窗，检查光标释放、旧输入丢弃和恢复后需手动重新开启。
3. 按设计稿 A3 另测 1080p120、10 分钟实机对局和输入反馈，按 A8 记录释放时间。H.265 Main 5.1 也要核对 1080p120 和 1440p120 的实际呈现。单机回环和 60 帧对局均不能计作 A3 通过。

## Windows 游戏档专项验证

1. 在新版 Windows `full` 包中执行 `bin/m1-h264-tests.exe --require-encoder`。检查 D3D11 红色纹理的 High 5.1 SPS、120/90/120 帧率配置和 NVDEC 输出。此项只验证配置和画面。
2. 在同次构建目录运行 `ctest -R '^(m1-video|m1-viewer(-scale-150)?)$' -V`。检查 `nativeH264BridgeLoopback(high51)` 实际执行，并核对错误级别拒绝和 120 → 60 切换。只有 `high42` 行意味着新版桥接尚未验证。菜单与握手回归使用媒体替身。
3. 同一提交的新版两端完成下节切档后，按 A3 单独记录物理显示、输入延迟和游戏场景。A7 弱网降档与恢复单独验收。

## M1 会话内画质切换

协议 v3 的签名 `host_info` 中 `quality_version=1` 表示支持基础三个档位。H.264 须有签名的 High 5.1 配置才允许请求游戏档（`tier=3`，1920×1080 / 120 fps / 16 Mbps）。仅在 WebRTC 画面就绪后请求切档。经当前 WSS 交换 `video_quality` 和 `video_quality_ack`，签名绑定会话、尝试、消息类型、递增的 `seq` 和 `tier`。同一时间只允许一个请求；答复返回实际应用的档位。发送端参数设置失败时尝试恢复原档，无法恢复或 5 秒未确认则结束会话。旧端没有协商能力时不发请求。切档不需要键鼠权限，也不授予任何权限。

1. 使用同一提交的原生包，先用 `--test-picture`，再用 Windows 主屏。首次连接确认省流 30 FPS（索引 0，720p，3 Mbps）。在画质面板分别选画质和帧率，点击「应用」，依次切到高清 30 FPS（索引 1，1080p，5 Mbps）、高清 60 FPS（索引 2，1080p，8 Mbps）、省流 30 FPS。以上码率为 v3 传输上限。另测高清 60 FPS 改选省流时保留 60 FPS 并禁用「应用」，按 Esc 取消后目标保持高清 60 FPS。在 High 5.1 会话中固定高清，依次切换 60 → 120 → 60 FPS，检查同分辨率跨档时重新发送 SPS/PPS 和 IDR。每档保持动态画面 10 秒，记录确认结果、实际尺寸、接收及呈现帧率、估算编码码率和上下行带宽。确认会话不重建、声音不中断。
2. 在主屏静止时升档，检查能够从上次采集的原始画面重新缩放。用小尺寸及非 16:9 屏幕复查不放大、等比留边及鼠标定位。窗口缩小时仍能打开菜单。按住按键时打开画质菜单应释放键鼠，切档后不自动恢复转发。
3. 断开重连，确认目标恢复省流 30 FPS 且旧统计已清空。JPEG 会话不显示画质入口。测试图和回环仅验证功能，Windows 双机实际呈现和输入反馈按 A2 单独验收。

## M1 站点目录

适用于管理员已授权、两端 IPv4 可双向路由且不经过地址转换的私网。站点目录是每端各一份本地静态文件，不需要额外服务。先运行一次同提交的 Windows `full`，不开启协助。通过可信渠道核对被控端的 9 位 ID、「本机指纹」和主控端下方的本机设备指纹（可选中复制），退出两端。不要交换设备密钥文件、验证码或整个配置目录。

在主控端 `%LOCALAPPDATA%\miniRemote-viewer\site-directory.json` 填入被控端信息，把示例 ID 和占位符全部换成实际值：

```json
{"version":1,"hosts":[{"device_id":"123456789","address":"192.168.10.20","fingerprint":"被控端的64位十六进制公钥指纹"}]}
```

在被控端 `%LOCALAPPDATA%\miniRemote-host\site-directory.json` 登记主控端的实际出站地址和指纹：

```json
{"version":1,"viewers":[{"address":"192.168.20.30","fingerprint":"主控端的64位十六进制公钥指纹"}]}
```

文件使用 UTF-8，最大 64 KiB，数组不能为空。每个被控 ID、每个主控来源地址分别只能登记一次。仅填写稳定的私网单播地址（不接受末段 255），本机联调可用 `127.0.0.1`。主控核对 ID 与指纹的派生关系，端口由被控端的认证发现响应提供。两端须保护配置文件写权限，修改或撤销登记前先关闭协助，退出后更新并重启。无文件即使用原同网段模式；文件不合法时禁止连接或监听。macOS 的对应目录在 `~/Library/Application Support/` 下。

1. 按 A1 断开 WAN，记录原网络配置，仅放行两端间必要的流量：被控端 UDP 47822、用户选择的 WSS TCP 端口和双向 WebRTC UDP。重启后确认两边均显示「站点目录」。被控选择已登记的本机地址并打开协助，主控仍只输入设备 ID 和当前验证码。
2. 在实际可路由的两个子网间跑 3 次连接及断开，包含改用非默认 TCP 端口和应用重启。检查画面持续更新、断开清屏，记录两端构建号、脱敏拓扑和网关证据，确认单播发现及本地 host 候选，没有外部信令、DNS、STUN 或 TURN。
3. 验证未登记 ID、错误验证码、指纹错配及未登记来源均不能建立会话，目录失效不应回退广播。测试完关闭协助，恢复原配置与规则。回环 CTest 不替代跨子网、键鼠或音视频验收。

## M1 验证码错误提示（A1、A8 分项）

1. 使用新版两端，在被控端开启协助。主控输入正确 ID 和格式合法的错误验证码，确认发现超时后显示「验证码错误」，不打开会话窗口、不采集、不授权键鼠。改用当前有效验证码应能连接。
2. 换成不存在的 ID 或关闭协助再试，应显示「未找到可连接的设备」。旧版被控端不会返回错码提示，旧版主控不请求该提示，正确验证码仍走原有发现流程。

协议 v3 的发现请求可选带 `report_code_error=true`。被控端仅向符合现有来源限制、ID 匹配但证明不匹配的请求返回限频的 `code_rejected`。签名绑定版本、类型、ID、随机数和本次查询证明。回复含设备公钥，不含验证码、证明、WSS 端点或证书指纹。可信网络内知道 ID 的请求方由此可确认设备在线并获知其公钥。主控验证公钥派生的 ID、签名及适用的站点指纹，仅在本次发现结束且未收到有效 `offer` 时使用该提示。拒绝消息不能建立连接或授予权限。

## M1 自定义监听端口（A1、A8 分项）

1. 两台 Windows 设备使用同一提交的发布构建，按 A1 断开 WAN。记录原端口和防火墙规则。仅在可信测试网放行被控端 UDP `47822` 和选定的非默认 TCP 端口（例如 `47831`）。
2. 被控端选择局域网 IPv4 地址。分别输入 `0`、`65536` 尝试开启协助，确认界面提示错误且开关回到关闭。再换成选定端口，开启后核对显示的地址与端口。主控端仅用 ID 和当前验证码连接，核对实际 WSS 目的端口并确认画面更新。
3. 关闭协助并退出两端。重启后确认 ID 与端口保留、开关关闭。重新选择局域网地址并开启，用当前验证码复连。留存构建号、两次连接的端点和结果，不记录验证码。
4. 在被控端关闭协助，使用测试用 TCP 监听器占用同一 IPv4 地址的另一个空闲端口，尝试改用该端口。确认报错且协助仍关闭，退出重启仍显示上一次成功的端口。停止测试监听器，恢复原端口和网络配置。

CTest 的 `m1-viewer` 和 `m1-viewer-scale-150` 使用 Qt 界面和本机回环验证端口选取、占用失败、重启及自动发现。`pairing` 覆盖配置损坏、保存失败后的资源释放和重试。本机结果不能替代双机离线验收。

## M1 双控制通道回环

在同一提交构建后执行 `ctest --preset windows-release -R '^m1-video$' --output-on-failure --no-tests=error`。Windows `full` 的认证回环使用原生 WebRTC，Windows `clients` 与 `macos-dev` 使用传输替身。两种路径都只向测试记录器交付事件，不触发系统输入，不计作 A8 真机通过。

- 只读会话保持原有视频配置。被控端按开启协助时的选择为每次通过验证的连接授权，默认勾选键鼠。以 H.264 High 4.2 硬件模式为例，仅授权鼠标使用 `rtc-h264-input-v1` 或 `rtc-h264-opus-input-v1`，同时授权键盘使用 `rtc-h264-keyboard-mouse-v1` 或 `rtc-h264-opus-keyboard-mouse-v1`。授权与视频描述签名均绑定配置。旧版不识别新增配置，测试键盘需同步升级两端。注册测试接收器不等于授权。
- 控制与媒体共用已认证的连接和同一组离线 ICE 候选。通道 0 可靠有序，传按键、按钮、滚轮、开始捕获及全部释放。通道 1 无序且不重传，传桌面绝对位置或游戏捕获中的累计相对位移。仅鼠标配置下两端都拒绝键盘事件。
- 会话中撤销时先在被控端停止交付、释放输入，再通过 WSS 发送绑定当前会话和尝试的签名消息 `input_revoked`。主控验证后停止发送。已协商的媒体配置不变，不接受会话内重新授权。断开时释放键鼠并清空输入状态。已撤销的授权在本轮协助中保持关闭。
- 每包固定 48 字节。相对鼠标见上文「Windows 游戏相对鼠标」。桌面 v1 按大端序依次为会话 ID 和尝试 ID（各 16 字节）、版本 1 和事件类型（各 1 字节）、从 1 递增的 64 位序号、16 位有符号事件值、水平和垂直归一化坐标（各 16 位）。两通道共用发送序号，分别拒收旧序号。点击、滚轮和全部释放还会淘汰更早的移动。可靠队列溢出或可靠发送失败则结束会话并释放。
- 检查 `inputPacketValidation` 拒收跨会话、跨尝试、错通道、重复及非法包；`authenticatedInputAndStop` 验证授权、双通道传递、撤销后丢弃在途事件且画面继续更新、断开释放、正常重连继续授权和撤销后只读重连；`authenticatedSystemAudioAndStop` 同时覆盖只读和带控制的音视频。故障用例 `reliableInputFailureStopsSession` 总是使用替身模拟发送失败。保留 CTest JUnit，记录所用构建和传输路径。

主控窗口自动测试：执行 `ctest --preset windows-release -R '^m1-viewer(-scale-150)?$' --output-on-failure --no-tests=error`。`mouseForwarding`、`keyboardNeedsFocusAndReleasesOnExit`、`testPictureReflectsAuthorizedMouse` 在所有构建上都使用传输替身。检查默认关闭、画面留边、双击、拖动、滚轮、键盘焦点、重复按键过滤、Esc、失焦、横竖画面切换、撤销和重新授权。坐标按实际绘制矩形映射到 0–65535，不重复乘屏幕缩放比例。

手动复核：同版本 Windows `full` 双端在本机回环，被控端以 `remote-host.exe --test-picture` 启动，选择 `127.0.0.1`、关闭共享声音。该模式只在被控端测试图绘制反馈，不向桌面注入输入，不计作 A8 真机通过。

1. 检查被控端默认勾选两项，再取消「允许鼠标」并开启协助，确认主控显示「只读预览」，无键鼠转发选项。断开、关闭协助，勾选「允许鼠标」、取消「允许键盘」，重新开启并连接。应只显示鼠标开关。
2. 确认主控显示「控制通道已授权」，勾选「转发鼠标」。在画面内移动，观察返回视频中的青色圆点；按住变黄，松开恢复青色。下方 `buttons` 为位掩码（左 1、右 2、中 4、后退 8、前进 16），`wheel` 为最近一次垂直滚轮增量。改变窗口比例，检查画面边角和中点，留边不能触发点击。
3. 拖到留边松手，确认圆点消失。按住鼠标切到主窗口或最小化，切回后确认转发已取消，须重新勾选。被控端点击「撤销授权」，主控应回到只读且画面帧号继续增加。断开后用当前验证码重连，仍应只读。

4. 关闭协助，勾选「允许键盘」，开启协助并重连。主控先不开转发，按键应无反馈。开启「转发键盘」后按住 Shift+W，测试图左上角应出现绿色方块和 `keys held: 2`，松开 W 变为 1，松开 Shift 后消失。两种转发同时开启时，按住 W 再按 Esc，两项均应取消勾选，指示消失，视频继续。重新勾选后分别验证失焦、最小化及被控端撤销。

## M1 Windows 桌面键鼠（A1、A8 分项）

只在授权的普通用户交互桌面测试。两台 Windows 机器用同一提交的 `full` 包，记录两端 `bin\miniremote-revision.txt`、主屏分辨率、缩放、屏幕布局和网络拓扑。关闭共享声音，使用无敏感内容的画图空白文档；被控端保留本地操作员。不提权，不用游戏、管理员窗口或安全桌面做首测。

1. 被控端正常运行 `bin\remote-host.exe`，不带 `--test-picture`，选择局域网 IPv4。检查「桌面控制」默认勾选鼠标和键盘，取消「允许鼠标」后开启协助。主控从另一台机器的 `bin\remote-viewer.exe` 连接，确认只读、不能转发。关闭协助后仅勾选「允许鼠标」，重新开启。使用本机回环或本机网卡地址自连时，即使授权键鼠也必须只读。
2. 异机连接后，主控在看到主屏前不能开启转发。勾选「转发鼠标」后验证移动、左右键、双击、画图拖线、垂直滚轮；在不同窗口比例和 150% 缩放下复测，检查主屏四角、中央和留边。通过实际操作结果判断，不以系统调用成功作为通过依据。
3. 被控端打开空白记事本，两端使用英文键盘布局。仅鼠标授权时，主控不应看到「转发键盘」，按键不影响记事本。关闭协助，勾选「允许键盘」，重新开启并连接。主控勾选「转发键盘」，确认普通字母、Shift+字母、方向键、退格和 Ctrl+A 在前台记事本生效。禁止输入敏感数据。
4. 按住 Shift 或鼠标按钮，分别测试主控会话窗口失焦、最小化、主控键盘转发时按 Esc、被控端按住 Esc、点击撤销和关闭协助。鼠标另测拖到留边松开。主控停止转发后须手动重新勾选；被控端撤销后应保持视频且不可再控制。关闭会话、退出、杀主控进程、断链分别记录释放时间；按 A8 从本地关闭或连续 2 秒无认证心跳起算，250 ms 内释放。保持协助开启，用当前验证码重连，确认按原设置授权且不重播旧输入。主动撤销后重连应为只读。缺少时间证据时该项记 `NOT_RUN`。
5. 被控端已按住目标键时远端再按同一键，或本机其他鼠标按钮按住时远端操作鼠标，或系统拒绝输入时，应停止控制。只释放本次成功按下的键和按钮，不移动指针。若提示释放失败，在被控端检查并手动恢复按键状态，重启应用。保留脱敏结果，不记录输入内容。

`m1-video` 的 `desktopKeyboardTracksOnlyAcceptedKeys`、`desktopMouseTracksOnlyAcceptedButtons`、`desktopMouseRetainsFailedReleases` 和 `desktopMouseLoopbackIsReadOnly` 用替身检查键鼠归属、释放重试及同机隔离；`m1-viewer` 的 `desktopControlDefaultsToBothOnLocalAssistance` 检查开启协助前无授权、默认键鼠、仅鼠标、只读和撤销。自动测试不调用系统输入，不替代上述真机步骤。

### 键鼠释放计时

控制通道就绪后，按住 Shift 和鼠标按钮，分别由被控端点击「本地结束」、关闭协助、撤销授权，或在授权的隔离网络中切断链路。每轮在被控端点击「释放记录 → 复制 JSON」，按 `run_id` 保存到 `artifacts/<build-id>/<run-id>/host.jsonl`（每条 JSON 压成一行）。记录仅保留最近一次，重新授权或退出会清除。主控单独关闭转发、切走窗口触发的 `ReleaseAll` 不会结束授权，不生成该记录。

- `event=input_release`，`role=host`。用 `session_id`、`attempt_id` 区分连接；`monotonic_us` 为被控端完成释放操作的单调时间，不与主控时钟直接相减。无设备指纹、验证码、地址、按键或坐标。
- `release_us` 为耗时（微秒，向上取整）。`assistance_off` 从被控端进入关闭协助操作起算，`local_end` 从被控端本地结束处理起算。`heartbeat_expired` 从上次有效心跳后 2 秒的截止时刻起算，包括定时器调度延迟，不从超时回调执行时重新计时。
- `control_revoked` 从被控端开始撤销起算。`session_end` 只记录本机处理其他断开至释放的时间，不含对端关闭到本机得知断开的延迟；不能据此判断主控关窗、退出或进程终止到实际释放的总耗时。
- 真机核对 `target=desktop`、`had_held_input=true`、`release_succeeded=true` 和对应起点的 `release_us ≤ 250000`。系统接受释放操作不等于目标应用已响应，仍须核对实际键鼠状态并保留时间证据。未按住键鼠、只有 `target=test_picture` 的通知、已退出无法复制或缺少同一计时起点证据时，不能据此判定 A8 通过。

`m1-video-tests heldInputReleasedOnStop` 通过真实本机 WSS 认证、媒体替身和模拟键鼠检查本地结束、关闭协助及心跳中断。心跳用例在收到有效心跳后停止向被控会话交付后续 WSS 文本，保留连接，检查超时后仅释放一次。JUnit 中 `observed_us` 从测试调用前或观察到心跳后起算，心跳场景包含等待的 2 秒。此测试不操作系统桌面。

## M1 Windows 系统声音采集

从带有 `remote-m1-audio-probe.exe` 的 Windows `clients` 或 `full` 包根目录运行。在默认播放设备上持续播放测试音，再执行以下 PowerShell 命令。探针在本机通过 WASAPI 回环读取系统播放声，只输出汇总数据，不打开麦克风，不保存或上传音频。

```powershell
Get-Content .\bin\miniremote-revision.txt
.\bin\remote-m1-audio-probe.exe --seconds 10 | Tee-Object -FilePath .\audio.json
$LASTEXITCODE
```

采样时长可选 1–120 秒。记录版本、默认播放设备、退出码和 `audio.json`。探针按 48 kHz、双声道、16 位 PCM 统计完整的 10 ms 音频块。退出码 0 表示检测到非零信号。对照实际时长检查 `blocks_10ms`、峰值 `peak_pcm16` 和数据中断次数 `discontinuities`。退出码 1 时，`silence` 表示完整块均为静音，`no_complete_block` 表示没有收到完整块，设备调用失败则查看 `operation` 和 `hresult`。参数不合法返回 2。

若某个完整音频块收到中断标记，报告中的 `first_discontinuity_block` 记录第一个带标记的块号（从 1 起）。1 表示首个完整块就有标记，不代表一定是设备初始化导致。`discontinuities` 仍统计所有中断包；若中断后没有形成完整块，可能有计数而没有块号。

### 默认播放设备自测

要同时验证 WASAPI 播放和回环采集，请先暂停其他声音，调低扬声器或耳机音量并保持默认播放设备未静音。在同一个包根目录执行以下命令。只有加上 `--test-tone` 才会主动播放声音。

```powershell
.\bin\remote-m1-audio-probe.exe --seconds 5 --test-tone | Tee-Object -FilePath .\audio-tone.json
$LASTEXITCODE
```

每秒依次播放 400 ms 的 600 Hz 和 400 ms 的 1000 Hz 正弦波，每段后留 100 ms 静音。峰值为 1024（PCM16），两声道相同。回环检测要求每个频率连续出现至少 5 个 10 ms 块，单块混合为单声道后 RMS 至少为 16，目标频率能量占比至少为 80%。数据中断会清空尚未匹配的序列。

5 秒示例应得到退出码 0、`generated_blocks_10ms=500`、`tone_pairs=5`、`tone_verified=true`。只检测到非零信号不足以通过。若出现 `tone_mismatch`，核对两个频率的块数、其他播放源和中断次数。超过请求时长 2 秒仍未完成播放会报告 `render_timeout`。设备错误查看 `stream`、`operation` 与 `hresult`。保留版本、设备、音量设置、退出码及 JSON。

CI 使用合成样本验证分帧和测试音识别，Windows 另检查探针帮助入口。真机自测覆盖本地播放和采集。WebRTC 音频传输、远端播放和 A9 音画同步需要分别验证。

### M1 Windows 双机 WebRTC 音频

两台不同的 Windows 真机使用同一提交的新版 `full`。关闭其他音源和通知，调低两端音量，主控端优先用耳机。仅共享授权的测试内容，保存版本、播放设备、连接状态、测试结果和退出码，不录制桌面声音。

1. 被控端运行 `bin\remote-host.exe --test-picture`，选择局域网 IPv4 地址，确认「共享系统声音」默认未选。开启协助并用主控端连接。在被控端运行上面的 `--seconds 5 --test-tone`，确认主控画面更新、没有远端测试音。
2. 被控端关闭协助，勾选「共享系统声音」后重新开启。主控端使用当前验证码重连，确认显示协商的视频编码和 Opus。先在主控端启动下面的接收检测，再在 5 秒内启动被控端的 5 秒双频自测。核对两端退出码和主控端实际听到的双频顺序。
3. 再次播放测试音，分别验证主控窗口关闭、被控端关闭协助后远端播放停止，重连时不重放旧声音。取消勾选后重连，确认只接收视频。
4. CTest `m1-video` 中的 `authenticatedSystemAudioAndStop` 要求同时收到画面和至少一组有序的 600/1000 Hz 合成音，检查设备失败结束会话、关闭声音复连不再传输音频。RTC 构建使用原生音轨，非 RTC 构建仅验证替身。真机播放和合成回环都不能替代 A9 音画差测量。

主控端（只监听默认播放设备，不播放测试音）：

```powershell
.\bin\remote-m1-audio-probe.exe --seconds 10 --expect-tone-pairs 5 | Tee-Object -FilePath .\received.json
$LASTEXITCODE
```

被控端（播放并验证本机回环）：

```powershell
.\bin\remote-m1-audio-probe.exe --seconds 5 --test-tone | Tee-Object -FilePath .\sent.json
$LASTEXITCODE
```

两端均应退出 0、`tone_pairs=5`、`tone_verified=true`。主控端报告 `case=m1_audio_receive`，在完整监听时段内恰好识别到指定对数才通过，多收、少收或只有其他声音均失败。`--expect-tone-pairs` 取值为 1 至监听秒数，与 `--test-tone` 互斥，参数错误返回 2。探针检查的是设备混音，无法区分同样的本地音源，须保留关闭共享的对照结果。

### M1 Windows 双机桌面音画同步（A9）

使用同一提交的 Windows `full`、Python 3.9 以上和能从命令行运行的 FFmpeg（本地验证版本 6.0，生成测试片需要 libx264 和 AAC）。脚本只生成文件或分析已有录像，不启动录音。测试片包含每秒一次的白色方块闪光和短音，播放前调低音量。

在包根目录生成 24 秒的 1080p60 测试片。第 2 秒起，每秒同步出现一次闪光和声音，100 ms 的 600 Hz 短音和 250 ms 的 1000 Hz 长音交替，共 20 次。

```powershell
python scripts/check-av-m1.py --generate sync.mp4
```

1. 通过 A1 正常连接两台 Windows 真机。被控端共享实际主屏，主动勾选「共享系统声音」。主控端选择「高清 · 1080p60」，确认收到 H.264 和 Opus。隔离被控端扬声器，避免相机同时录到两端声音。关闭其他音源和通知。
2. 在被控端全屏打开测试片，暂停在起始黑场，隐藏播放器控件。使用同一台已校准的相机同时拍摄主控屏幕、收录主控扬声器测试音。仅在授权的安静测试环境内录制，避免录到人员、会话凭据和其他内容。固定曝光并对准屏幕中央，保证录像中心宽高各 1/4 的区域完全落在白色方块内。建议使用正常速度的 60 fps 或更高帧率，开启同步录音。
3. 从黑场开始录制，按原速播放一次，最后一声结束后在黑场停录。保留原始录像和两轨时间戳，时长控制在 60 秒以内。禁止慢动作、补帧、分轨归零或事后校正偏移。另拍被控端本地播放作对照，记录播放器、相机、音频设备、采集误差与距离，远端读数不扣除本地偏差。
4. 将主控拍屏录像保存到本轮 `artifacts/<build-id>/<run-id>/capture/camera.mp4`。在包根目录执行下列命令，把示例目录换为本轮目录。保留原片、两端日志、授权会话与路径证据、设备信息、命令、退出码和测量结果。

```powershell
$run = 'artifacts\m1-local\a9-desktop-001'
python scripts/check-av-m1.py --analyze "$run\capture\camera.mp4" | Set-Content -Encoding utf8 "$run\metrics.json"
$LASTEXITCODE
```

脚本按原始显示时间戳读取每帧中心灰度，取首次达到 128 的帧作为闪光起点。声音按 48 kHz 单声道、10 ms 一块识别，取首次匹配频率的块起点。每组 `audio_minus_video_ms` 为正表示声音滞后，为负表示声音提前。保留每组起点（每秒 48000 刻度）、绝对偏差、最大视频帧间隔与音频步长。临界结果应结合采集精度复核。

`sync_status` 只判定这段录像的音画差。按最近秩取 20 个绝对偏差中升序第 19 个，`absolute_p95_ms` ≤80 ms 时为 `PASS`（退出 0），超标为 `FAIL`（退出 1）。缺轨、时间戳中断、标记缺失、重复或无法可靠配对时为 `NOT_RUN`（退出 2），查看 `reason` 并保留原始故障证据。直接分析测试片只用于自检。脚本无法核实双机环境，也不覆盖首帧和稳定性，整体 `A9` 保持 `NOT_RUN`。

## M1 macOS WebRTC 主控

### Windows → Mac 局域网声音复测

用同一提交的 Windows `full` 和 Mac `miniRemote-macos-x64-apps.zip`。彻底退出旧版主控，启动新版 `remote-viewer.app`。在 Mac 上选好默认耳机并调低音量。Windows 被控端使用 `--test-picture`，关闭无关音源和通知。每轮清空「首帧记录」，保存构建号、是否共享、连接状态、`first-swap.json` 和听音结果。

1. 不共享声音连接，运行上节 Windows 被控端的 5 秒双频自测。确认画面更新，耳机没有远端测试音。
2. 关闭协助，勾选「共享系统声音」并重新开启。Mac 用当前验证码重连，确认显示协商的视频编码和 Opus、画面更新。重跑双频自测，核对 Windows 的 `sent.json` 和 Mac 耳机是否听到 5 组先低后高的声音。
3. 播放中分别关闭主控会话窗口、关闭被控端协助，确认声音停止。等测试音结束再重连，确认无旧音重播。取消共享后重连，重复第 1 步。

Mac 不运行 Windows 接收探针，听音结果仅作功能验证，不替代 Windows 双机自动检测或 A9 音画同步验收。未出画时另记界面错误，不能仅凭 `null` 判断原因。

### 原生库与回环

优先使用同一提交、同一架构的原生库，按 README 的 `macos-rtc` 步骤运行。macOS 重构期间 Actions 工作流 `macOS WebRTC` 已暂停。恢复后会使用固定提交和 `third_party/webrtc-m0/args.mac.gn` 构建。若要在本机从源码构建，准备足够的独立磁盘空间、与固定提交兼容的 Xcode/SDK 和 PATH 中的 depot_tools。从仓库根目录执行，`checkout` 指向新建的空目录：

```sh
checkout="$PWD/out/webrtc-mac"
revision=$(sed -n 's/^libwebrtc=//p' third_party/versions.lock)
mkdir -p "$checkout"
pushd "$checkout"
gclient config --name src https://webrtc.googlesource.com/src.git
gclient sync --no-history --revision "src@$revision"
popd
python3 scripts/build-webrtc-m0.py "$checkout/src"
cmake --preset macos-rtc -DMINIREMOTE_M0_RTC_DIR="$checkout/src/out/miniremote-m1-mac"
cmake --build --preset macos-rtc --parallel 4
ctest --preset macos-rtc --output-on-failure
```

旧版 `macos-rtc` 仅提供 VideoToolbox 解码，缺少本机 RTC 编码器。依赖本机发送视频的回环用例无法完成，历史结果不能沿用。接收端联测使用 Windows `full` 被控端和 Mac 主控端，单独记录局域网结果。新版 macOS 按[原生客户端方案](自建低延迟远程控制_MVP设计与验收.md#macos-原生客户端)验收。

## Windows 构建与 H.264 参数探针

使用干净的 Windows x64 参考机以及 README 中的 Qt、OpenSSL、CMake 和 VS 2022 x64 工具链。在 `PATH` 中提供 Git、`depot_tools`、Python 3.9 或更高版本及 Ninja。同步会下载 WebRTC 和 Chromium 构建依赖。GN、Clang 和 WebRTC 构建用的 Ninja 版本由固定提交的 `DEPS` 指定。同步后查看 `src/build/vs_toolchain.py` 的 `SDK_VERSION`，安装对应 SDK 和 Debugging Tools for Windows，再在 VS x64 开发者终端运行构建。

在仓库根目录的 VS x64 开发者 PowerShell 中运行。`$webrtc` 指向本轮新建的独立源码目录，每步成功后再继续。

```powershell
$env:DEPOT_TOOLS_WIN_TOOLCHAIN = '0'
$revision = (Select-String '^libwebrtc=([0-9a-f]{40})$' third_party/versions.lock).Matches[0].Groups[1].Value
$webrtc = 'C:\src\webrtc-m0'
New-Item -ItemType Directory $webrtc
Push-Location $webrtc
gclient config --name src https://webrtc.googlesource.com/src.git
gclient sync --revision "src@$revision"
Pop-Location
Select-String '^SDK_VERSION\s*=' "$webrtc\src\build\vs_toolchain.py"
```

```powershell
python .\scripts\build-webrtc-m0.py "$webrtc\src"
$rtc = "$webrtc\src\out\miniremote-m0-win-x64"
cmake --preset windows-release "-DCMAKE_PREFIX_PATH=$env:QT_ROOT" "-DOPENSSL_ROOT_DIR=$env:OPENSSL_ROOT" "-DMINIREMOTE_M0_RTC_DIR=$rtc"
cmake --build --preset windows-release
$run = New-Item -ItemType Directory .\artifacts\m0-win-local\windows-link-001
ctest --preset windows-release -V --output-junit "$($run.FullName)\ctest.xml"
cmake --install out/build/windows-release --config Release --prefix out/stage-m0
```

GN 产出上游 `webrtc_lib_link_test.exe` 和供 CMake 导入的 H.264 探针 DLL。`m0-h264-profile-level` 检查 High 5.1、对称时降级、允许非对称时的应答级别，以及 profile 不匹配与非法参数。探针调用 WebRTC 的应答参数逻辑。参数测试和 `PeerConnection` 双端会话、RTP 媒体链路分别记录。

在 `PATH` 无构建树和 Qt 安装目录的普通终端运行 `out/stage-m0/bin/remote-m0-h264-probe.exe`，保存输出和退出码。同一暂存目录内从资源管理器启动主控端和被控端，按 README 的正常入口完成本机预览并结束连接，记录两端启动、画面与清屏。保存 `cl /Bv`、GN、Ninja、Clang 版本与 Windows SDK、VC 运行库实际版本。

### 双端启动和暂存包检查

M1 分支将带原生 WebRTC 的 Windows 构建从 `m0-rtc` 更名为 `full`。历史构建记录及已上传的压缩包沿用当时的名称。

CTest 的 `m0-host-startup` 和 `m0-viewer-startup` 分别运行构建目录中的应用并传入 `--smoke-test`。使用临时身份目录和 Qt Quick 软件渲染，macOS 另用离屏平台。检查正常 QML 主窗口可见、会话就绪且空闲、未开启监听、合成图 JPEG 编解码和首次 Qt 换帧。Windows 还要求 OpenSSL 后端。被控端只配置测试图，不采集桌面。未换帧就退出或等待换帧超过 10 秒均失败。

若启动用例达到 CTest 的 20 秒上限，从对应的 `tests-windows-x64-*` 产物查看 `LastTest.log`。仅在 `--smoke-test` 时输出 `startup role=… stage=… elapsed_ms=…`，时间从进入应用入口开始累计。对照 `main`、`gui_ready`、`creating_session`、`loading_qml`、`qml_loaded`、`waiting_for_frame`、`frame_swapped` 和 `event_loop_exited` 定位最后完成的步骤。出现 `frame_timeout` 表示等待首次换帧超时。已记录 `event_loop_exited` 但进程仍超时时，检查退出清理。

Windows Actions 的两个任务还从暂存包重复启动检查。使用 Python 直接启动程序，避免 CMake `execute_process` 在 Windows 上请求隐藏首个窗口，导致无法观察 Qt 换帧。用下面命令复测 `full` 包；仅含客户端的包改用 `--variant clients`。

```powershell
python -B tests/M0StageSmoke.py out/stage-m0/bin --variant full
if ($LASTEXITCODE -ne 0) { throw 'Staged startup failed' }
```

脚本只在子进程环境中保留 Windows 系统目录的 `PATH`，清除 Qt 插件和 QML 导入路径，使用 Windows 平台插件。每个程序最多运行 20 秒。`full` 还从包内运行 H.264 参数探针和 RTP 非法输入自检。查看测试归档的 `stage-smoke.log` 和 `ctest.xml`。这不替代干净真机的安装、双端连接、预览或 D3D11 验收。

## Windows 桌面自测（无游戏）

在 Windows 包根目录的 PowerShell 中运行，使用带 Tcl/Tk 的 Python 3.9+，每次使用新目录。旧包（如 `848e4d9`）可将仓库的 `scripts/run-desktop-m0.py` 与 `scripts/check-game-m0.py` 复制到包内的 `scripts` 目录。无需 FFmpeg。

```powershell
python -B .\scripts\run-desktop-m0.py .\artifacts\m0-win-local\desktop-001
```

在有授权的交互桌面使用英文键盘布局，保持窗口位于主屏。点击“同意并开始测试”后松开键鼠，将指针留在按钮原位的“鼠标停留区”，保持前台约 35 秒。Esc、关闭或失焦取消；不要强制结束。先在移动色条期间采集 10 秒主屏更新并检查无效显示器，再依次验证 Shift+W、错误标题、按住组合键后向探针进程组发中断并观察释放，最后检查右键向右拖动。鼠标测试前等待指针在停留区内连续停留 1 秒，30 秒内未就绪则取消。探针仅以本次窗口的随机标题为输入目标，错误标题用例预期拒绝。窗口按 Windows 虚拟键码识别 W，须实际收到按下和松开。远程桌面可能改变输入路由和显示适配器，另记连接方式。

保留整个目录。`manifest.json` 给出分项结果和采集统计，`*-window.json` 记录窗口收到的固定按键、释放与右拖位移。鼠标探针应发送十次移动，窗口检查按住期间向右移动且最终净位移为正，不以系统合并后的消息数推导移动次数。只核对系统接收记录可用下文 `check-game-m0.py`，两个参数均指向同一自测目录。桌面通过不代表真实游戏响应或实际呈现帧率，两项均保留 `NOT_RUN`。

## M0 验收进度（2026-12-21）

单机 Windows 11，RTX 4060 Laptop、驱动 621.47、Qt 6.8.2 D3D11，FFmpeg 8.0.1 Essentials。原始目录为 `artifacts/m0-win-rtx4060/`。以下记录区分探针功能与现场验收：

| 项目 | 状态与证据 |
| --- | --- |
| 1080p120 本机合成回环 | PASS：`848e4d9` 的 `nvidia-003/004/005`，75/240/60 Hz 各三项，120 帧哈希和 GPU 交接完整。240 Hz 的逐帧编码首秒 Qt 换帧 118 次，发送到换帧 p95 76.31 ms。 |
| 1080p60、720p30 编解码和 RTP 负载 | PASS：`tiers-001`，两档各 120 帧哈希相同；旧包没有验证对应档位的 PeerConnection 节奏与呈现。 |
| 桌面采集与输入 | PASS：`desktop-004`，`848e4d9` 探针加 V4 脚本，六项通过。10.003 秒内采集 941 次桌面更新，右拖 133 像素，中断无残留。 |
| 三档发送配置回读、新增两档完整实时回环 | NOT_RUN：2026-12-21 远程连接已断开，RTX 4060 笔记本已归还，未执行计划中的 `nvidia-006`。待重新具备 Windows NVIDIA 真机条件后，用新版 `full` 包按下方 `--all-tiers` 命令补测。 |
| 现场验收 | NOT_RUN：第二台 Windows 设备 GPU/Qt 互操作、真实游戏 DXGI 与游戏内键鼠响应、实际屏幕呈现帧率。仍需补齐两端环境、工具链及游戏场景记录。 |

## Windows M1 视频检查（06–08）

在 Windows 交互式桌面使用 Python 3.9 或更高版本，从新版 Windows `full` 包根目录或仓库根目录执行。两个模式各自保存 `artifacts/<build-id>/video-678-*/manifest.json`。退出码 `0` 表示三项通过，`1` 表示有失败，`2` 表示缺少证据。

- **双机联测**　使用同一提交的 Windows `full` 包，按正常流程授权并连接真实主屏，在被控端播放动态画面。在主控端运行 `python scripts/run-video-m1.py --session --build-id <提交短号>`，逐项输入 `y`、`n` 或 `s`。这份记录由操作者填写。对照会话信息中的采集方式、H.264 硬件编解码和「GPU · D3D11 纹理」，并在任务管理器中核对被控端 NVIDIA Video Encode 和主控端 Video Decode 活动。另行记录两端显卡和驱动，截图遮挡地址及设备信息。
- **单机自动探针**　新版 Windows `full` 包已随附两个探针。也可使用带测试的源码构建，并确保 Qt 运行库可用。在动态桌面下运行 `python scripts/run-video-m1.py --build-id <提交短号>`。源码构建默认从 `out/build/windows-release` 读取，解压包从 `bin` 读取。可用 `--bin` 指定目录。DXGI 默认采集 10 秒，保留探针原始输出。NVENC 使用编解码回环和码率切换验证，依赖本机 NVDEC。未执行回环时第 07 项为 `NOT_RUN`。新版探针额外检查 640×360 BGRA 缩至 320×180 NV12、NVENC/NVDEC 红色回环、码率变化和纹理池复用。清单顶层 `texture_input` 单独记录结果，旧探针缺少这项证据时记 `NOT_RUN`。纹理测试失败记第 07 项失败，尚未执行的第 08 项记 `NOT_RUN`。第 08 项检查硬解、分辨率切换、D3D11 纹理颜色和旧帧生命周期。

单机结果和双机人工观察分开记录。两者都不替代 A2 的帧率与端到端延迟测量。

## Windows DXGI 采集探针

Windows MSVC 构建会生成 `remote-m0-dxgi-probe.exe`，可独立于 libwebrtc 运行。`m0-dxgi-probe-help` 通过 CTest 检查程序可启动。真机测量在本地登录的桌面会话中执行。先让目标显示器播放连续动态画面，或在指定游戏中重复同一段操作，再运行安装后的探针。

```powershell
$run = New-Item -ItemType Directory .\artifacts\m0-win-local\windows-dxgi-001
$probe = '.\out\stage-m0\bin\remote-m0-dxgi-probe.exe'
& $probe --seconds 10 | Set-Content -Encoding utf8 "$($run.FullName)\dxgi-capture.json"
$LASTEXITCODE | Set-Content "$($run.FullName)\dxgi-exit-code.txt"
& $probe --seconds 1 --display '\\.\DISPLAY9999' | Set-Content -Encoding utf8 "$($run.FullName)\dxgi-invalid-display.json"
$LASTEXITCODE | Set-Content "$($run.FullName)\dxgi-invalid-display-exit-code.txt"
```

默认采集主屏，可用 `--display '\\.\DISPLAY2'` 指定另一块已连接的显示器。探针在采集期间只读取 D3D11 纹理描述与 DXGI 帧信息，退出时输出一次 JSON。`desktop_capture_fps` 按收到的桌面图像更新计数，鼠标指针更新单列，`additional_accumulated_updates` 记录 DXGI 在各次采集前合并的额外更新。另行记录 Windows 显示设置中的实际刷新率、GPU 驱动、游戏版本及重复场景。

`desktop_acquired_qpc_accumulated` 按顺序记录每次桌面图像更新的 [采集回调入口 QPC, DXGI AccumulatedFrames]，频率见 `qpc_frequency`。不记录像素或仅指针更新。最多保留 131072 条，超出时报告 `capture_timing_overflow`，不得以截断序列计算间隔。

动态场景应有 `desktop_frames > 0`、有效的纹理尺寸和退出码 `0`。无效显示器应报告 `find_display`、`0x887a0002` 和退出码 `1`。若切换显示模式或全屏状态后出现 `DXGI_ERROR_ACCESS_LOST`，保留 HRESULT 和退出码，待场景稳定后另开一轮测量。探针 `PASS` 只计入 DXGI 采集用例，端到端呈现帧率单独测量。

## Windows 游戏输入探针

从 Windows MSVC 暂存包运行 `remote-m0-sendinput-probe.exe`。它是本地验收工具，不监听网络、不改游戏配置、不尝试提升权限。仅在授权的本地离线测试场景中运行，确认当前账号与游戏使用普通权限，并记录游戏版本、画面模式和键位。键盘场景将左 Shift 与物理 W 键按住约 800 ms；鼠标场景在按住右键时发送十次向右的相对移动。选择能分别观察到这两种操作的游戏场景。

```powershell
$run = New-Item -ItemType Directory .\artifacts\m0-win-local\windows-sendinput-001
$probe = '.\out\stage-m0\bin\remote-m0-sendinput-probe.exe'
$title = '替换为游戏实际窗口标题'
$scenario = 'keyboard'
& $probe --scenario $scenario --window-title $title |
    Set-Content -Encoding utf8 "$($run.FullName)\$scenario.json"
$LASTEXITCODE | Set-Content "$($run.FullName)\$scenario-exit-code.txt"
```

键盘测完后将 `$scenario` 改为 `mouse`，再单独运行。每项启动后五秒内切到对应游戏窗口，松开本地键鼠。标题不符或已有相关键鼠按住时不注入。按 `Esc` 或切走窗口可中断；普通取消、失焦和部分发送失败均尝试释放探针已成功按下的键鼠。避免强制结束进程，强制结束不保证执行清理。

- 完整序列应分别收到 `accepted_events=4`（键盘）和 `accepted_events=12`（鼠标），`release_failures` 与 `unreleased_controls` 均为 `0`，退出码为 `0`。
- 用错误标题复跑应为 `foreground_title_mismatch`、`accepted_events=0`、退出码 `2`；在按住期间切走游戏窗口或按 `Esc`，应停止发送新的按下和移动，记录 `foreground_changed` 或 `cancelled`，且 `unreleased_controls=0`。用不同的文件名或证据目录保留各自的 JSON 和退出码。
- `SendInput` 返回成功仅说明事件被系统接收。单独在录像或人工记录中确认游戏内组合键动作、镜头转向及结束后无粘键或粘鼠标，填写实测结果；仅探针 `PASS` 不代表游戏响应通过。若 `SendInput` 返回失败，保留错误值，不能仅凭该值判定是否为权限隔离。

`m0-input-sequence` 用替身回归事件顺序、取消、部分失败和释放重试，不计入游戏输入验收。

### 离线核对游戏探针记录

使用同一构建、设备和游戏场景下的两组目录，保留上文的文件名。输入探针的 `accepted_sequence` 只记录探针自身被系统接收的固定动作，不记录本地键盘输入或窗口标题。负例分别保存为 `wrong-title.json`、`wrong-title-exit-code.txt` 和 `interrupted.json`、`interrupted-exit-code.txt`。中断测试必须在实际按下后、正常释放前取消或切走窗口；倒计时期间退出不能验证清理。运行预期非零退出码的负例时，确保终端不会在保存退出码之前中止。

```powershell
$capture = '.\artifacts\m0-win-local\windows-dxgi-001'
$inputRun = '.\artifacts\m0-win-local\windows-sendinput-001'
python -B .\scripts\check-game-m0.py $capture $inputRun |
    Set-Content -Encoding utf8 "$inputRun\game-probe-metrics.json"
$LASTEXITCODE | Set-Content "$inputRun\game-probe-check-exit-code.txt"
```

脚本只读取文件，不启动采集或发送输入。它复算桌面更新率、合并更新数、相邻采集间隔的最近秩 p95 和最大值（单帧时两项为 `null`），核对无效显示器、键鼠顺序、错误标题拒绝与中断释放。缺文件退出 `2`，报告不符退出 `1`；旧版探针缺少逐帧或动作记录时须用新构建重新采集，不补造记录。退出 `0` 仅表示 `probe_status=PASS`，不表示游戏帧率或 A3 达标。`game_response_status` 保持 `NOT_RUN`，实际游戏动作和无粘键结论仍需独立记录。

## 合成 H.264 基线

用带 `libx264` 和 `trace_headers` 的 FFmpeg，在本轮证据目录生成和检查一秒码流。

```sh
ffmpeg -hide_banner -f lavfi -i 'testsrc2=size=1920x1080:rate=120' -frames:v 120 -an -c:v libx264 -preset veryfast -tune zerolatency -profile:v high -level:v 5.1 -pix_fmt yuv420p -bf 0 -g 120 -b:v 12M -maxrate 12M -bufsize 12M high51-1080p120.mp4 >encode.log 2>&1
ffmpeg -hide_banner -i high51-1080p120.mp4 -map 0:v:0 -c copy -bsf:v trace_headers -f null - >trace-headers.log 2>&1
ffmpeg -hide_banner -threads 2 -i high51-1080p120.mp4 -vf showinfo -f null - >decode.log 2>&1
```

检查尺寸 `1920×1080`、帧率 `120`、SPS 的 `profile_idc=100` 和 `level_idc=51`，以及 120 帧中没有 `type:B`。逐帧向上取整得到 `120×68` 个宏块，每秒 `979200` 个宏块，接近 Level 5.1 的 `983040` 上限。软件基线只记录合成码流参数和解码结果。

## H.264 RTP 进程内回环

重新构建固定提交的 WebRTC DLL、Windows 客户端和暂存包。CTest 的 `m0-h264-rtp-invalid-input` 检查空输入、缺少访问单元分隔符（AUD）和没有视频切片的输入。安装后的探针可配合带 `libx264` 的 FFmpeg 运行 120 帧合成流测试。

```powershell
$run = '.\artifacts\m0-win-local\windows-h264-rtp-001'
python .\scripts\check-h264-rtp-m0.py .\out\stage-m0\bin\remote-m0-h264-rtp-probe.exe $run
$LASTEXITCODE | Set-Content "$run\exit-code.txt"
```

使用新的证据目录。脚本生成带 AUD 的 High 5.1 `1080p120` Annex B 码流。探针逐帧分包、解析 RTP 头并重组码流，检查序列号、90 kHz 时间戳和帧尾标记。`PASS` 要求实际经过 FU-A 分片和 STAP-A 聚合、最大 RTP 负载不超过 1200 字节，且回环前后的 120 帧软件解码 SHA-256 全部一致。保留 `rtp-stats.json`、两份 `framehash` 文件、编解码日志和退出码，随 `manifest.json` 记录构建版本和 FFmpeg 版本。该用例在单进程中运行，随后按 NVIDIA 真机用例验证 `PeerConnection`、硬件编解码和实际呈现帧率。

## H.264 PeerConnection 双端回环

Windows Actions 的 `full` 任务另用暂存包运行上节的进程内 RTP 正常码流测试和下方的单 IDR 回环。查看测试归档的 `rtp-roundtrip/`（120 帧、FU-A 与 STAP-A、负载上限和解码哈希）及 `peer-idr/`（协商、SRTP 套件及单帧解码哈希）。两者均使用软件编解码。

Windows Actions 的 `full` 任务在 CTest 之后使用固定 SHA-256 的 `imageio-ffmpeg==0.6.0` Windows x64 包做软件回环。测试专用的 Qt 管道探针启动暂存包里的 PeerConnection 探针，逐帧读取 `--live` 输出。可从仓库根目录用带 libx264 和 trace_headers 的 FFmpeg 复现：

```powershell
python -B scripts/check-h264-rtp-m0.py --peer-stream --pipe-probe out/build/windows-release/m0-live-pipe-probe.exe out/stage/bin/remote-m0-h264-peer-probe.exe artifacts/m0-win-local/live-pipe-001
```

除连续流原有检查外，管道中的 120 个访问单元必须逐帧与接收文件相同，时间戳与接收统计一致。Windows 还要求首帧读完早于 WebRTC 末帧接收。查看 `tests-windows-x64-full` 归档的 `live-pipe/peer-stats.json`、`peer-probe.log` 和 `metrics.json`。本项只验证软件回环及管道，不计为 NVDEC 或显示实测。

按前面的 Windows 步骤重建固定提交的 WebRTC 和暂存包。以下用例在同一进程内创建两个 `PeerConnection`，通过 `127.0.0.1` 上的 UDP 套接字建立 ICE 和 DTLS-SRTP 连接，无需信令服务器、STUN 或 TURN。

```powershell
$run = '.\artifacts\m0-win-local\windows-h264-peer-001'
python .\scripts\check-h264-rtp-m0.py --peer-connection .\out\stage-m0\bin\remote-m0-h264-peer-probe.exe $run
$LASTEXITCODE | Set-Content "$run\exit-code.txt"
```

探针检查 offer 和 answer 使用相同的 H.264 RTP 负载类型，以及 `profile-level-id=640033`、`packetization-mode=1` 和 `level-asymmetry-allowed=1`。两端的视频 DTLS 传输须已连接并协商出相同的 SRTP 密码套件。发送端回放一帧 `320×240` 的 High 5.1 合成码流，接收端保存经过解包重组的压缩帧。FFmpeg 软件解码前后的帧并比较 SHA-256。将 `peer-stats.json`、`peer-probe.log`、两份 `framehash` 和退出码与提交和工具版本一起记录。硬件编解码、`1080p120` 和 Qt 呈现需要下方的真机用例验证。

### 连续 120 帧回环

重建并安装带 `--stream` 的双端探针。先用软件编解码验证传输，再在 NVIDIA 参考机上使用下一节指定的 FFmpeg 复跑。每次使用新的证据目录。

```powershell
$probe = '.\out\stage-m0\bin\remote-m0-h264-peer-probe.exe'
$run = '.\artifacts\m0-win-local\windows-h264-peer-stream-001'
python .\scripts\check-h264-rtp-m0.py --peer-stream $probe $run
$LASTEXITCODE | Set-Content "$run\exit-code.txt"

$run = '.\artifacts\m0-win-local\windows-nvidia-peer-stream-001'
python .\scripts\check-h264-rtp-m0.py --peer-stream --nvidia $probe $run
$LASTEXITCODE | Set-Content "$run\exit-code.txt"
```

FFmpeg 预编码一秒 `1920×1080`、120 fps、12 Mbps 的 Annex B 合成流。探针按 AUD 分帧，要求首帧携带 SPS、PPS 和 IDR，后续 119 帧为非 IDR。仅在该回环用例中设置初始带宽 24 Mbps、上限 30 Mbps、单编码层、缩放因子 1 和保持分辨率与帧率，检查编码器初始化收到 `1920×1080` 和 120 fps 上限。`unexpected_encoder_format` 时查看 `peer-probe.log` 中的实际配置；媒体阶段 8 秒未收齐时记录收发帧数并失败。

`PASS` 只表示连续码流传输正确：沿用单帧协商及 DTLS-SRTP 检查，发送和接收各 120 个 RTP 时间戳，按 32 位回绕计算的逐帧增量均为正且两端相同。两端码流均须为 High 5.1、仅 I/P 切片，解码尺寸为 `1920×1080`，120 帧 SHA-256 按顺序逐一相同。保存 `peer-stats.json`、`metrics.json`、`peer-probe.log`、两份码流、`trace-headers.log`、`received-trace-headers.log`、编解码日志和两份 `framehash`。NVIDIA 模式另按下一节保存 FFmpeg、GPU 和驱动版本。

接收探针保存压缩帧，向 WebRTC 回送的黑帧只用于完成回调；实际解码与哈希比较在回环结束后由 FFmpeg 完成。`metrics.json` 的 `rtp_timestamp_fps` 来自首尾 RTP 时间戳与 90 kHz 时钟，不是实测硬解吞吐或屏幕呈现帧率。本项不能替代实时 NVDEC → CUDA/D3D11 → Qt 呈现测试。配置时找到 Python 3.9 或以上版本会注册 `m0-h264-peer-verifier`，仅回归统计与时间戳判定，不建立 RTC 连接。

### Windows 回环逐帧计时

同一构建重建 WebRTC 与 Qt 探针，按上文运行 `--peer-stream` 或下文运行 `--live --nvidia`。保留 `peer-stats.json`（实时纹理模式为 `nvdec-live.json` 的 `peer_stats`）和 `metrics.json`。每组 QPC 记录按帧号 0–119 排列，同机使用 `qpc_frequency` 换算。旧版 Windows 探针缺计时字段时需重新构建并采样。

| 模式 | 原始计时点 | `metrics.json` 中的 `peer_timing_ms` |
| --- | --- | --- |
| 连续回环 | `send_qpc` 在回放编码器选定该压缩帧时记录，`receive_qpc` 在接收解码回调保存完整压缩帧后记录。 | `send_interval`、`receive_interval` 为相邻帧间隔，`rtc_loopback` 为同帧回环耗时，包含发送调度、接收缓冲及回调，不是网络 RTT。 |
| 追加 `--pipe-probe` 或实时纹理 | `pipe_qpc` 在 Qt 解析完一批完整帧时记录；同批帧共用时间，不插值。 | `receive_to_pipe` 包含信令线程转发、管道读取和 Qt 调度。 |
| 实时纹理 | `nvdec-live.json` 顶层的 `decode_start_qpc`、`transfer_qpc`、`swap_frame_id_qpc` 分别记录开始解码、GPU 交接完成、Qt 换帧。 | `pipe_to_decode`、`decode_and_transfer`、`transfer_to_swap` 和逐帧计算的 `send_to_swap`。 |

各项保留最近秩 p50、p95 和最大值，间隔取全部 119 个差值，到 GPU 交接为止的阶段耗时取全部 120 帧。涉及换帧的两项按实际提交的源帧号配对，低刷兼容模式另记样本数 `swap_samples`。脚本核对时序、首尾重叠记录、GPU 交接累计耗时及末帧时间；缺少解码、交接、已提交画面的换帧记录或顺序矛盾时失败。即使使用 `--encode-live`，起点也在压缩帧就绪之后，终点不是实际屏幕显示。本项不计入输入到画面的延迟或 A2/A3 验收。

所有 1080p120 回环在编码前将 0–119 的帧号写入动态画面，位置和编码与下方 Qt 合成纹理一致。保留 `source-markers.gray` 和 `decoded-markers.gray`（各 120 行，每行 36 字节）。脚本额外用 FFmpeg 软件解码重组流并检查每一行的对比度、边界和编号，任一帧缺失、重复或错序都会失败。此处解码只核对夹具，独立于 GPU 回放计时。

## Windows Qt Quick 纹理交接与拍屏

从 Windows Release 暂存包或 Actions 的 `miniRemote-windows-x64-clients` 解压目录运行 `bin/remote-m0-texture-probe.exe`。它不需要 WebRTC 或 CUDA。先将主显示器设为 `1920×1080`、144 Hz 或以上，记录 GPU、驱动及实际刷新率。以下命令使用本地暂存包路径，在正常登录的桌面上运行，采样期间保持窗口可见。

```powershell
$run = New-Item -ItemType Directory .\artifacts\m0-win-local\windows-texture-001
& .\out\stage-m0\bin\remote-m0-texture-probe.exe --seconds 10 |
    Set-Content -Encoding utf8 "$run\texture.json"
$LASTEXITCODE | Set-Content "$run\texture-exit-code.txt"
```

全屏画面包含移动色条和黑白帧号。源帧号由 QPC 按 120 fps 生成；延迟时跳过过期帧，不补播。Qt 渲染线程从同一 D3D11 设备创建三张 RGBA 纹理并一次性包装，直接写入渲染目标，不做显式纹理拷贝或 CPU 回读。切换纹理时在旧纹理最后一次使用之后插入 GPU 事件，查询完成后才复用；没有可写纹理时保留当前画面。`pool_busy_updates` 是无可用纹理的更新次数，不是丢帧数。

仅当采样正常结束、发生纹理复用且采样期内至少记录一次换帧，探针才输出 `PASS` 并退出 `0`。检查 `adapter`、`backend` 和 `texture_reuses`，留存 `swap_frame_id_qpc`（每项为源帧号和首次 Qt 换帧的 QPC 值）。探针在采样结束后保留末帧约 500 毫秒，便于拍到完整片段。迟到的末帧仍记录帧号供拍屏核对，但不计入 `unique_qt_swaps` 和 `unique_qt_swap_fps`。这两项排除相同帧号的重绘，不证明已扫描到屏幕；`display_fps_status` 保持 `NOT_RUN`。按 Esc 提前取消、软件适配器、纹理创建或完成查询失败均不得记作通过；参数 `--seconds` 超出 1–120 范围应退出 `2`。

**实际显示测量**：使用固定机位、恒定采样率至少 240 fps 的高速相机，保留原始录像。以首个显示的夹具帧为起点，按探针请求时长截取完整片段，不插帧、不变帧率、不删冻结段。示例用 240 fps 拍摄 10 秒，`$first` 为原始录像中片段首帧的零基索引。将裁剪参数替换为相机画面中帧号条的实际宽、高、左、上坐标，横向完整覆盖 36 格，纵向取条带中间的窄行。示例坐标只适用于与源画面像素对齐的 1080p 画面。

```powershell
$first = 0
ffmpeg -v error -i "$run\camera.mp4" -vf "trim=start_frame=${first}:end_frame=$($first+2400),crop=1728:16:96:532,scale=36:1:flags=area,format=gray" -fps_mode passthrough -f rawvideo "$run\marker.gray"
if ($LASTEXITCODE -ne 0) { throw 'Camera extraction failed' }
python .\scripts\check-display-m0.py "$run\texture.json" "$run\marker.gray" --capture-fps 240 |
    Set-Content -Encoding utf8 "$run\metrics.json"
$LASTEXITCODE | Set-Content "$run\display-exit-code.txt"
```

脚本使用实际拍摄帧率而非慢动作播放帧率。每帧按黑白起始对、16 位高位在前的互补编码和白黑结束对解码。任一对灰度差低于 64、边界标记错误、帧号倒退、帧号不在探针记录中或样本长度不符时拒绝输出测量结果，保留原片排查拍摄条件。`display_fps` 为拍到的不同源帧数除以完整秒数，`interval_p95_ms` 为相邻新帧首次出现时间差的最近秩 p95，只有一帧时为 `null`。相机采样精度为 `1000 / capture_fps` 毫秒。该用例只测合成纹理，不能替代 NVDEC/CUDA 互操作、远程链路或 A2/A3 验收。

## NVIDIA 真机验收

### 一次运行三项硬件回环

从 Actions 下载并解压 `miniRemote-windows-x64-full`，不要用 `clients` 包。在可见的 Windows NVIDIA 桌面上打开 PowerShell，切到包含 `bin` 和 `scripts` 的解压目录。需要 Python 3.9+、`nvidia-smi` 和支持 `h264_nvenc`、CUDA 硬解、`h264_metadata`、`trace_headers`、`framehash` 的 FFmpeg，无需安装 Qt 或编译器。可用 `--ffmpeg C:\tools\ffmpeg.exe` 指定程序。建议使用主显示器 1080p、144 Hz 或以上，保持全屏窗口可见。

```powershell
python -B .\scripts\run-nvidia-m0.py .\artifacts\m0-win-local\nvidia-001
if ($LASTEXITCODE -ne 0) { throw 'Check manifest.json and the failing step log' }
```

第 18 次构建尚未附带脚本。可从当前源码根目录运行同一命令并追加 `--bin-dir C:\miniRemote\bin` 指向已解压的探针。旧包缺少版本文件时用纹理探针 SHA-256 作为构建标识，另记下载的构建号。每次使用新目录，不覆盖历史结果。

按顺序运行下列本机合成流检查，不采集桌面、不发送输入。按 Esc 中止当前全屏探针，失败后停止后续检查。缺少工具或探针时不启动测试；检查根目录的 `manifest.json`、`gpu-driver.txt`、`ffmpeg-version.txt` 和各项同名日志。每项子目录保留原始码流、解码哈希、帧号、探针报告和 `metrics.json`。

| 子目录 | 检查内容 |
| --- | --- |
| `rtp-replay` | NVENC → 进程内 RTP → NVDEC 文件回放与 Qt 纹理交接 |
| `live` | 预编码 → PeerConnection 实时接收 → NVDEC → Qt |
| `encode-live` | 逐帧 NVENC 编码，与 PeerConnection 接收和 GPU 交接重叠 |

`PASS` 仅表示功能检查通过。逐项核对 `adapter`、`decode_adapter`、`screen_hz`、独立解码吞吐 `decode_fps` 和首秒 Qt 换帧次数 `unique_qt_swaps`。这些值都不是实际显示帧率，`display_fps_status` 保持 `NOT_RUN`，需按拍屏步骤另测。多显卡时还需核对 FFmpeg 使用的设备 0。以下分项命令供单独复测。

### PeerConnection 实时收帧 → NVDEC → Qt

在可见的 Windows NVIDIA 桌面上使用同一版 `full` 安装包，确保纹理探针与 `remote-m0-h264-peer-probe.exe` 在同一目录。按下方 NVIDIA 回环要求准备 FFmpeg 和驱动记录。从仓库根目录运行，使用新目录：

```powershell
$run = '.\artifacts\m0-win-local\windows-nvidia-live-001'
python .\scripts\check-h264-rtp-m0.py --live --nvidia .\out\stage-m0\bin\remote-m0-texture-probe.exe $run
$result = $LASTEXITCODE
if (Test-Path $run) { $result | Set-Content "$run\exit-code.txt" }
if ($result -ne 0) { throw 'Live PeerConnection probe failed' }
```

发送端使用 NVENC 预编码的一秒合成流。纹理初始化后启动本机 PeerConnection 回环，接收回调记录压缩帧和 RTP 时间戳，信令线程逐帧通过子进程标准输出管道交接，Qt 按接收顺序送入 NVDEC，不等重组文件写完。Qt 待解码队列最多 8 帧，满时以 `live_queue_full` 失败；单帧至多 2 MiB，总码流至多 8 MiB。按 Esc 或超时退出会停止子进程。

**三档实时回环**：使用同时更新了原生 PeerConnection、Qt 探针和脚本的 Windows `full` 包，从解压根目录执行：

```powershell
python -B .\scripts\run-nvidia-m0.py .\artifacts\m0-win-local\nvidia-006 --all-tiers --ffmpeg D:\miniRemote\ffmpeg.exe
```

默认仍运行原三项。加 `--all-tiers` 后另跑 `encode-live-1080p60`、`encode-live-720p30`，每档独立建立连接。三个逐帧编码档位用 12/8/3 Mbps 合成源，均为 120 帧、High 5.1、无 B 帧，分别采样 1/2/4 秒。单档命令在 `--live --nvidia --encode-live` 后加 `--tier 720p30` 或 `--tier 1080p60`。Actions 另用 libx264 与 Qt 管道检查这两个档位，不计硬件验收。

检查每项 `metrics.json`：`sender` 包含编码器校验过的尺寸、发送端回读的帧率上限、缩放倍数 1 和保持帧率与分辨率策略。对照 `rtp_timestamp_fps` 实测节奏、`target_fps` 目标、`sample_seconds` 采样时长及 `unique_qt_swaps` 窗口内唯一换帧总数。Qt 报告 `unique_qt_swap_fps` 为该计数除以秒数。低刷判断以所选源帧率为准。各档仍要求解码哈希、帧号、交接、时序和提交关系完整。此项验证固定档位配置，不验证 A7 同一连接内弱网降档与恢复。

**低刷新率兼容性复测**：第 19 次构建在 RTX 4060 Laptop 的外屏（74.968 Hz，`nvidia-001`）交接 13 帧后队列满；同一构建在内屏（240.003 Hz，`nvidia-002`）三项通过，两个实时用例队列峰值均为 2。用新包分别在外屏和内屏重复三项测试，使用新目录 `nvidia-003`、`nvidia-004`。以报告的 `screen_hz` 确认选屏。

当实时探针报告的刷新率大于 0 且低于所选源帧率时，`presentation_mode=latest_per_render`。每次有可写纹理时，按顺序解码并写入当时排队的全部帧，只提交最后一帧给 Qt。`submitted_frame_ids` 记录每批末帧，最后必须是 119；`superseded_frames` 是被更新画面替代的帧数。每批大小不得超过实测队列峰值，120 帧哈希、解码及 GPU 拷贝仍须完整。换帧必须与提交帧号逐项一致；首秒之外的换帧不计入首秒统计。此模式只验证低刷兼容性，不作为 120 fps 显示验收。文件回放、刷新率未知或不低于源帧率的实时模式仍逐帧检查 120 次换帧。

保留 `nvdec-live.json`、`live-stderr.log`、`metrics.json`、码流、切片日志、帧号及哈希。检查 `case=m0_nvdec_live`、`peer_stats` 的协商和时间戳、`queue_peak` 和 120 帧交接。首帧 GPU 交接完成时间 `first_transfer_qpc` 必须早于 WebRTC 末帧接收时间 `peer_stats.last_receive_qpc`，后者不晚于 Qt 读完末帧的 `last_arrival_qpc`。Qt 首秒计数从首个完整压缩帧到达 Qt 起算。实际显示按下方拍屏步骤另测，将报告文件替换为 `nvdec-live.json`，结果应为 `m0_nvdec_live_display`。本项不测实时编码和跨机传输。

### 逐帧编码与 PeerConnection 回环

在上一节的 Windows NVIDIA 环境中追加 `--encode-live`，每次使用新目录。保留不带该选项的预编码基线。

```powershell
$run = '.\artifacts\m0-win-local\windows-nvidia-encode-live-001'
python -B .\scripts\check-h264-rtp-m0.py --live --nvidia --encode-live .\out\stage-m0\bin\remote-m0-texture-probe.exe $run
$result = $LASTEXITCODE
if (Test-Path $run) { $result | Set-Content "$run\exit-code.txt" }
if ($result -ne 0) { throw 'Incremental NVENC loopback failed' }
```

协商完成后，PeerConnection 探针创建 `encoded-frames` 目录，脚本才启动 FFmpeg。使用 `-re` 按源帧率读取合成画面，NVENC 输出经 `image2` 原子发布为 `0.h264` 至 `119.h264`。发送探针按序读取完整访问单元，不等整段码流写完。结束后按帧号拼回源文件，复用 High 5.1、I/P 切片、120 帧标记和解码哈希校验。保留逐帧文件、`encode.log` 和上一节的回环证据。

向 Qt 转发首个接收帧前，探针必须确认末帧文件尚未发布。检查 `nvdec-live.json` 中的 `peer_stats.first_receive_before_final_source=true`，且 `0 < first_source_read_us < first_forward_check_us < last_source_read_us`。三者从探针开始等帧起算，分别记录首帧读入并解析完成、首次转发前检查、末帧读入并解析完成的时刻。它们包含文件交接和发送调度，不能当作 NVENC 耗时或实际显示帧率。本项不验证 DXGI 直送编码器或跨机传输。

无显卡时，在上文的 `--peer-stream --pipe-probe` 命令中追加 `--encode-live` 并更换输出目录。Windows Actions 的 `full` 任务用 libx264 跑这一项，在 `encode-live/peer-stats.json` 顶层检查相同字段，另保留 `live-pipe/` 预编码回归结果。

### NVDEC → CUDA → D3D11 → Qt 文件回放

使用 `miniRemote-windows-x64-full` 包。只有 Actions 的 `full` 任务取 `FFmpeg/nv-codec-headers` 标签 `n12.2.72.0` 的头文件，通过 `MINIREMOTE_NV_HEADERS` 指向其 `include` 目录。编译不需要 CUDA Toolkit；运行时从系统目录加载 NVIDIA 驱动，Qt 必须使用同一块 NVIDIA 显卡。`clients` 包继续提供合成纹理模式。Windows CTest 检查帮助和非法输入，不需要显卡。

在可见的 Windows 桌面上，可给下方 NVIDIA RTP 回环或上文 `--peer-stream --nvidia` 命令追加 `--texture-probe .\out\stage-m0\bin\remote-m0-texture-probe.exe`。脚本在解码哈希一致、重组流通过 I/P 切片检查后启动回放，要求进程正常退出、120 次 RGBA 拷贝和交接、完整有序的帧号与递增的 QPC 时间戳。脚本按首秒窗口复核 Qt 换帧数，写入 `metrics.json` 的 `unique_qt_swaps`，保留 `nvdec-texture.json` 和 `nvdec-stderr.log`。

也可单独回放已验证为无 B 帧的 `reconstructed.h264`。从解压目录运行，`$run` 为该次回环的绝对路径：

```powershell
& .\bin\remote-m0-texture-probe.exe --h264 "$run\reconstructed.h264" 2> "$run\nvdec-stderr.log" |
    Set-Content -Encoding utf8 "$run\nvdec-texture.json"
$LASTEXITCODE | Set-Content "$run\nvdec-texture.exit-code.txt"
```

输入为 120 个 Annex B 访问单元，首帧 IDR，High 5.1、1080p、8 位 4:2:0，文件至多 16 MiB，单帧至多 2 MiB。发送源每帧都要有 AUD。WebRTC 重写关键帧时会移除 AUD，因此接收文件的首帧也可从文件开头的 SPS 开始，后续 119 帧仍须以 AUD 分隔。管道校验按原始字节逐帧比较。`--h264` 与 `--seconds` 互斥。逐帧按 120 fps 节奏提交，落后时顺序追赶，不能丢弃参考帧。渲染线程同步等待 NVDEC 映射并检查解码状态；CUDA 按合成源的 BT.601 限幅约定转换 NV12，显式执行一次设备内 RGBA 拷贝到预注册的 D3D11 纹理，再归还 Qt。没有视频像素 CPU 回读。`rgba_gpu_copies` 仅统计交接成功的显式拷贝，不含驱动内部操作。

检查 `case=m0_nvdec_texture`、退出码 `0`、`status=PASS`、`transferred_frames=120`，以及 `swap_frame_id_qpc` 的 0–119 顺序。`decode_and_transfer_ms` 累加解码、转换、拷贝与同步用时；`last_transfer_ms` 从采样开始计至最后一次交接，包含节拍等待。超过一秒的尾帧会保留记录但不计入首秒换帧数。功能通过不代表达到 120 fps。保留驱动、显卡、屏幕刷新率和日志。文件回放不验证实时 RTC 接收、颜色准确度或实际屏幕帧率，不能作为 A2/A3 证据。

### NVDEC 独立解码吞吐

`--live --nvidia` 和 `--texture-probe` 在显示测试与码流校验结束后，另起进程不按帧率限速地解码同一份 `reconstructed.h264`。单独复测时使用已通过 High 5.1、I/P 切片和帧号校验的文件，在解压目录运行：

```powershell
& .\bin\remote-m0-texture-probe.exe --h264 "$run\reconstructed.h264" --decode-only 2> "$run\decode-retest.log" |
    Set-Content -Encoding utf8 "$run\decode-retest.json"
$LASTEXITCODE | Set-Content "$run\decode-retest.exit-code.txt"
```

选择 DXGI 枚举的首块 NVIDIA 硬件适配器。多显卡时核对 `decode_adapter` 与显示报告的 `adapter`。计时从提交第一帧前到最后一帧解除映射后，包含首帧创建解码器、逐帧解析、NVDEC 解码、映射和状态检查；不含文件读取、CUDA 上下文和解析器初始化、RGBA 转换、纹理拷贝或 Qt 换帧。该串行测量仅代表本探针的 120 帧处理吞吐。

自动测试保留 `nvdec-decode-only.json` 和 `nvdec-decode-only.log`。用 121 个递增的 `decode_qpc` 计时点和 `qpc_frequency` 复算整段吞吐，在 `metrics.json` 中记录 `decode_fps`、`decode_elapsed_ms`、`decode_first_frame_ms` 和最近秩 `decode_p95_ms`。失败或缺帧不输出有效吞吐。功能通过与吞吐是否达到 120 fps 分开记录。

### NVDEC 文件回放拍屏

使用带帧号的新码流。按上文相机要求在回放开始前启动录像，从首次显示夹具画面起连续取一秒。示例为实际采样率 240 fps，`$first` 为原始录像起始帧索引，裁剪坐标须按相机画面校准。`$run` 指向同一轮验证目录，保留原始录像、裁剪参数和回放退出码。

```powershell
ffmpeg -v error -i "$run\camera.mp4" -vf "trim=start_frame=${first}:end_frame=$($first+240),crop=1728:16:96:532,scale=36:1:flags=area,format=gray" -fps_mode passthrough -f rawvideo "$run\camera-marker.gray"
if ($LASTEXITCODE -ne 0) { throw 'Camera extraction failed' }
python .\scripts\check-display-m0.py "$run\nvdec-texture.json" "$run\camera-marker.gray" --capture-fps 240 --decoded-markers "$run\decoded-markers.gray" |
    Set-Content -Encoding utf8 "$run\display-metrics.json"
$LASTEXITCODE | Set-Content "$run\display-exit-code.txt"
```

`m0_nvdec_replay_display` 要求回放报告通过交接、换帧次序和时钟检查，解码帧号完整。`display_fps` 仅按相机这一秒拍到的不同编号计算，保留冻结段，迟到的尾帧不能延长取样窗口。保留 `metrics.json` 以对照 Qt 换帧数。这是文件回放的实际显示测量，实时 RTC 呈现仍需另测。

### NVENC → RTP → NVDEC 回环

在 Windows NVIDIA 参考机上使用支持 `h264_nvenc`、CUDA 硬解、`trace_headers` 和 `framehash` 的 FFmpeg。测试使用设备索引 `0`。从仓库根目录运行以下命令，使用新的证据目录。

```powershell
$run = '.\artifacts\m0-win-local\windows-nvidia-rtp-001'
$ffmpeg = (Get-Command ffmpeg.exe).Source
python .\scripts\check-h264-rtp-m0.py --nvidia --ffmpeg $ffmpeg .\out\stage-m0\bin\remote-m0-h264-rtp-probe.exe $run
$result = $LASTEXITCODE
if (Test-Path $run) {
    $result | Set-Content "$run\exit-code.txt"
    & $ffmpeg -version | Set-Content "$run\ffmpeg-version.txt"
    nvidia-smi -L | Set-Content "$run\gpu-list.txt"
    nvidia-smi '--query-gpu=index,name,driver_version' --format=csv | Set-Content "$run\gpu-driver.txt"
}
```

`PASS` 要求 NVENC 产出 `1080p120` 合成码流，SPS 为 High 5.1，画面仅包含 I/P 切片。RTP 须实际执行分片和聚合，负载上限为 1200 字节。原始码流和重组码流分别交给 NVDEC，解码为 `1920×1080` CUDA 帧并回读为 NV12，比较 120 帧的 SHA-256。保留 `encode.log`、`trace-headers.log`、`rtp-stats.json`、两份解码日志和 `framehash`。该用例验证进程内 RTP 封包和 GPU 编解码的正确性。双端 RTC 传输、零 CPU 回读的 Qt 纹理交接及呈现帧率仍需单独实测。

| 用例 | 证据 |
| --- | --- |
| 回环 RTC | 保存双方 SDP 的 H.264 FMTP、实际发送方向的 profile/level、RTP 帧统计和收到的 SPS。确认 `1080p120` 下无 B 帧。 |
| 硬编、硬解与呈现 | 记录两端 GPU、驱动、显示器刷新率和 Qt 渲染后端。保存 NVENC、NVDEC、CUDA/D3D11 互操作、纹理交接及实际呈现帧率，并记录 GPU 拷贝。 |
| 游戏采集与输入 | 记录有授权的本机测试游戏、版本、全屏或窗口模式。保存 DXGI 采帧与游戏内 `SendInput` 响应结果，并验证本地结束后的输入清理。 |

2026-12-18 的 macOS 构建、CTest、双端探针对象编译、合成流分帧和进程内 RTP 软件回环为 `PASS`。连续双端校验脚本仅以替身验证，未链接运行完整 `PeerConnection`。双端探针记录见 `artifacts/m0-dev-63f3610/peer-stream-macos-20261218/manifest.json`，早期合成 H.264 基线见 `artifacts/m0-dev-9059bc8/h264-macos-20261214/manifest.json`。

同日，纹理轮换与换帧计数单测、拍屏分析单测、C++ 合成标记经 FFmpeg 缩放再由 Python 解码的交叉验证为 `PASS`，记录见 `artifacts/m0-dev-23b578e/texture-macos-20261218/manifest.json`。这些结果不含真实拍屏。Windows 构建与暂存包启动、双端 RTC、NVIDIA 编解码、Qt GPU 呈现、相机实测和游戏采集与输入均为 `NOT_RUN`。

Windows Release 第 18 次构建（`b05c3af`，Actions run `50735883867`）的 `clients` 和 `m0-rtc` 分别通过 12/12、16/16 项 CTest，两个暂存包均通过独立启动检查。`m0-rtc` 的进程内 RTP、预编码及逐帧编码的 PeerConnection 管道各有 120 帧解码哈希一致，单 IDR 回环 1 帧一致。该次为 Windows CI 软件回环，不包含 NVIDIA 真机或显示帧率验收。
