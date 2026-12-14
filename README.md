# miniRemote

当前是局域网只读预览开发版。`remote-host` 和 `remote-viewer` 是独立的 Qt Quick 应用。被控端开启监听后生成 9 位设备 ID 和临时密码，主控端用这两项在本机或同一 IPv4 子网发现被控端并发起 WSS 连接。有效临时密码即为本次连接授权，无需被控端再次批准；一个实例同时只接受一个会话。默认监听选项是 `127.0.0.1`，监听需手动开启。

正式里程碑见 [MVP 设计与验收](docs/自建低延迟远程控制_MVP设计与验收.md)。预览使用 WSS 上的 JPEG，不是最终的 WebRTC 媒体链路。Windows 主屏采集已接入源码，尚未在 Windows 上验证；系统声、键鼠控制和 Windows 安装包不在本阶段。

## 构建与运行

需要 CMake 3.24 或以上、Qt 6.8.2（Quick、Quick Controls 2、WebSockets、Test）、OpenSSL 3.6.0 或以上、支持 C++20 的 Xcode 工具链。实际验证环境见 [third_party/versions.lock](third_party/versions.lock)。如果 Qt 或 OpenSSL 安装在自定义位置，配置时分别传入 `-DCMAKE_PREFIX_PATH=/path/to/qt` 和 `-DOPENSSL_ROOT_DIR=/path/to/openssl`。

```sh
cmake --preset macos-dev
cmake --build --preset macos-dev --parallel
ctest --preset macos-dev --output-on-failure
open out/build/macos-dev/remote-host.app --args --test-picture
open out/build/macos-dev/remote-viewer.app
```

macOS 被控端加 `--test-picture` 时共享带帧号的动态测试图。默认仅建立连接，macOS 桌面采集尚未接入。应用应从已退出的状态按上述方式启动，避免复用原来的进程。

### Windows 原生构建（待实机验证）

在 VS 2022 的 x64 开发者终端中使用 Ninja、Qt 6.8.2 的 MSVC x64 版及匹配架构的 OpenSSL 3.6.0 开发库。`PATH` 需要包含 Qt 和 OpenSSL 的运行库目录，Qt 安装需提供 OpenSSL TLS 后端和 JPEG 插件。`QT_ROOT` 与 `OPENSSL_ROOT` 指向各自的安装根目录。

```powershell
cmake --preset windows-release "-DCMAKE_PREFIX_PATH=$env:QT_ROOT" "-DOPENSSL_ROOT_DIR=$env:OPENSSL_ROOT"
cmake --build --preset windows-release
ctest --preset windows-release --output-on-failure
```

输出是 `out/build/windows-release/remote-host.exe` 和 `remote-viewer.exe`，不是可分发安装包。开发版 Windows 身份仍使用当前用户应用数据目录内的 PEM 文件，安全性依赖该用户目录的 ACL；正式 CNG 存储尚未接入。

### 本机和局域网连接

两端均需使用支持设备 ID 的版本。两台电脑联测时将它们接入同一 IPv4 子网，且网络须允许设备间的 UDP 广播及通信。若防火墙拦截，仅在被控端为可信本地网络放行入站 UDP `47822`（设备发现）和 TCP `47821`（WSS）。

1. 在被控端选择局域网 IPv4 地址并点击「开启监听」。同机测试请选择 `127.0.0.1`。界面自动显示 9 位设备 ID 和 16 字符临时密码。
2. 在主控端填入设备 ID 和当前临时密码，然后点击「请求连接」。
3. 有效临时密码验证通过后会自动连接并共享预览，无需再在被控端批准。Windows 默认共享当前用户桌面的主屏幕。画面大小上限为 960×540，采集频率上限为 8 次/秒，每次只允许一帧在途。
4. 在被控端点击「本地结束」，主控随即清屏。再次连接时使用被控端新显示的临时密码即可。

## 临时凭据与测试

- 设备 ID 在同一被控端进程内有效。临时密码使用 96 位随机数据，有效期 5 分钟，可手动刷新。成功验证密码即授权本次会话并消耗该密码，会话结束后自动生成下一次连接用的密码。
- UDP 发现和 WSS 请求以 HMAC-SHA-256 证明持有密码。发现响应绑定查询随机数、IPv4 端点、TLS 证书和设备公钥指纹。主控端核验证书指纹与有效期，两端以 P-256/SHA-256 签名核验当前会话。设备发现范围是本机和本地子网。
- macOS 开发版的私钥存放在各自用户的 `~/Library/Application Support/miniRemote-host/` 和 `~/Library/Application Support/miniRemote-viewer/`。设备密钥由当前用户目录保管，历史配对记录不参与会话授权。正式 Windows 密钥存储按设计使用 CNG。
- 两端连接后每 500 ms 发送心跳，连续 2 秒未收到当前会话的心跳即结束连接。CTest 覆盖回环与本机非回环接口的自动连接、错误、过期或已使用的凭据、旧会话签名、TLS 证书及设备身份验证、预览帧门控和断线清屏。没有非回环 IPv4 时跳过对应的单机接口测试。
