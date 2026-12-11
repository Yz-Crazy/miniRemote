# miniRemote

当前是配对开发版。`remote-host` 和 `remote-viewer` 是独立的 Qt Quick 应用，两端通过本机或局域网 IPv4 上的 WSS 验证设备身份、首次配对和逐次会话批准。一个实例保存一个对端的信任记录，并且同时只接受一个会话。默认监听选项是 `127.0.0.1`，启动应用不会自动开启监听。

正式里程碑见 [MVP 设计与验收](docs/自建低延迟远程控制_MVP设计与验收.md)。Windows 发布版、原生 libwebrtc、桌面画面、系统声和键鼠控制待接入。当前开发版的连接状态表示身份和批准已就绪。

## 构建与运行

需要 CMake 3.24 或以上、Qt 6.8.2（Quick、Quick Controls 2、WebSockets、Test）、OpenSSL 3.6.0 或以上、支持 C++20 的 Xcode 工具链。实际验证环境见 [third_party/versions.lock](third_party/versions.lock)。如果 Qt 或 OpenSSL 安装在自定义位置，配置时分别传入 `-DCMAKE_PREFIX_PATH=/path/to/qt` 和 `-DOPENSSL_ROOT_DIR=/path/to/openssl`。

```sh
cmake --preset macos-dev
cmake --build --preset macos-dev --parallel
ctest --preset macos-dev --output-on-failure
open out/build/macos-dev/remote-host.app out/build/macos-dev/remote-viewer.app
```

### 本机和局域网配对

两台电脑联测需要两端都使用含局域网功能的源码构建；旧本机版不能用于两机配对。第一次测试建议使用同一可信局域网，不用端口映射。若防火墙拦截，仅在被控端为可信本地网络放行应用的入站 TCP `47821`，不需要关闭防火墙。

1. 在被控端选择本机的局域网 IPv4 地址，点击「开启监听」。同机测试则选择 `127.0.0.1`。点击「生成邀请」并复制，邀请有效期为 5 分钟，只发给要配对的主控端。
2. 在主控端输入被控端显示的 `IPv4:端口`，粘贴邀请并请求连接。地址必须与邀请一致。两台电脑联测时不要输入 `127.0.0.1`。
3. 在被控端核对请求设备指纹与主控端的本机指纹，点击「批准连接」。两端显示会话已获批准。
4. 在被控端点击「本地结束」。重启两端并重新开启监听后，主控端可直接请求连接，被控端仍需批准。被控端地址变化时输入新地址即可；证书和设备身份不变就无需重新配对。
5. 要重新配对，在两端分别撤销旧配对，再由被控端生成新邀请。

## 配对与测试

- 邀请包含被控端证书和设备公钥各自的 SHA-256 指纹、所选 IPv4 端点及 192 位随机令牌。主控端在发送令牌前核对 TLS 证书、有效期和设备签名，已配对时使用保存的证书指纹和公钥。只有端点证书指纹匹配且证书仍在有效期内，才允许当前连接的自签名或 IP 名称差异例外。连接不使用系统代理、DNS 或公网信令服务。
- 两端以 P-256/SHA-256 签名验证会话。签名为 ASN.1 DER，公钥为 DER SubjectPublicKeyInfo。挑战、双方公钥、证书指纹、会话 ID 和尝试 ID 按协议用途写入固定字段序列。批准后消耗首次配对邀请。重复尝试必须使用新挑战并再次取得本地批准。
- macOS 开发版的私钥和信任记录存放在各自用户的 `~/Library/Application Support/miniRemote-host/` 和 `~/Library/Application Support/miniRemote-viewer/`。这些目录和生成的私钥文件限制为当前用户访问。正式 Windows 密钥存储按设计使用 CNG。
- 两端连接后每 500 ms 发送心跳。2 秒收不到当前会话的心跳就结束连接。CTest 覆盖回环 WSS 和本机非回环接口上的 WSS；后者在没有非回环 IPv4 时跳过，不能替代两机验收。套件覆盖非法端点、监听地址约束、证书与设备认证、批准与拒绝、持久化复连、切换地址复连、信任写入失败后的重试、撤销、旧邀请与签名重放、心跳超时及数据目录互斥。
