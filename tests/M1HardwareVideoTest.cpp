#include "media/HardwareVideo.h"
#include "M1H264Sample.h"

#ifdef __APPLE__
#include <VideoToolbox/VideoToolbox.h>
#elif defined(_WIN32)
#include "windows/media/D3D11DesktopPool.h"
#include "windows/media/DxvaProbe.h"
#include <d3d11.h>
#include <array>
#include <vector>
#include <wrl/client.h>
#endif
#include <QByteArray>
#include <QDebug>
#include <QSize>
#include <cstring>
#include <memory>

namespace {

#ifdef _WIN32
int probeVideoAdapters()
{
    using Microsoft::WRL::ComPtr;
    const auto adapters = remote::videoAdapters();
    bool opened = false;
    for (size_t rank = 0; rank < adapters.size(); ++rank) {
        const auto &item = adapters[rank];
        const auto name = QStringLiteral("adapter %1: %2").arg(rank).arg(QString::fromWCharArray(item.desc.Description));
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11VideoDevice> video;
        auto status = D3D11CreateDevice(item.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                        &device, nullptr, nullptr);
        if (SUCCEEDED(status))
            status = device.As(&video);
        if (FAILED(status)) {
            qInfo() << name << "D3D11 video device failed" << Qt::hex << UINT(status);
            continue;
        }
        for (auto size : {remote::VideoQualities[0].limit, remote::VideoQualities[2].limit}) {
            const auto avc = remote::probeDxvaDecoder(*video.Get(), D3D11_DECODER_PROFILE_H264_VLD_NOFGT, size);
            const auto hevc = remote::probeDxvaDecoder(*video.Get(), D3D11_DECODER_PROFILE_HEVC_VLD_MAIN, size);
            qInfo() << name << QSize(size.width, size.height) << "DXVA NV12 decoder creation HRESULT"
                    << "H.265" << Qt::hex << UINT(hevc) << "H.264" << UINT(avc);
            opened |= SUCCEEDED(hevc) || SUCCEEDED(avc);
        }
    }
    return opened ? 0 : 77;
}

bool openNvidiaDevice(Microsoft::WRL::ComPtr<ID3D11Device> &device)
{
    for (const auto &item : remote::videoAdapters()) {
        if (item.desc.VendorId == 0x10de &&
            SUCCEEDED(D3D11CreateDevice(item.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                        &device, nullptr, nullptr)))
            return true;
    }
    return false;
}

bool saveKey(void *context, const uint8_t *data, size_t size, bool key);

template <typename Decode>
bool checkTextureEncoder(const RemoteH264 &api, Decode decode, bool game = false)
{
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if (!openNvidiaDevice(device) || !api.openTextureEncoder || !api.encodeTexture)
        return false;
    remote::D3D11DesktopPool::Lease held;
    {
        remote::D3D11DesktopPool pool;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = game ? 1920 : 640;
        desc.Height = game ? 1080 : 360;
        desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        const std::vector<uint32_t> red(desc.Width * desc.Height, 0xffff0000u);
        const D3D11_SUBRESOURCE_DATA data{red.data(), desc.Width * 4, 0};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> input;
        if (FAILED(device->CreateTexture2D(&desc, &data, &input)))
            return false;
        std::array<remote::D3D11DesktopPool::Lease, 4> frames;
        for (auto &frame : frames) {
            if (pool.copy(*input.Get(), frame))
                return false;
        }
        if (!pool.copy(*input.Get(), held) || held)
            return false;
        auto *slot = frames[0].get();
        frames[0].reset();
        if (pool.copy(*input.Get(), held) || held.get() != slot)
            return false;
    }
    QByteArray packet;
    if (game) {
        Handle encoder(api.openTextureEncoder(held.get(), 1920, 1080, 120, 16'000'000), api.closeEncoder);
        if (!encoder || api.encodeTexture(encoder.get(), held.get(), 121, 16'000'000, true, &packet, saveKey))
            return false;
        for (const int fps : {120, 90, 120}) {
            if (!api.encodeTexture(encoder.get(), held.get(), fps, 16'000'000, true, &packet, saveKey) ||
                !packet.contains(QByteArray::fromHex("00000167640033")) || !decode(packet, QSize(1920, 1080)))
                return false;
        }
        return true;
    }
    Handle encoder(api.openTextureEncoder(held.get(), 320, 180, 30, 500000), api.closeEncoder);
    return encoder && api.encodeTexture(encoder.get(), held.get(), 30, 500000, true, &packet, saveKey) &&
           decode(packet) && api.encodeTexture(encoder.get(), held.get(), 60, 800000, true, &packet, saveKey) &&
           decode(packet);
}

bool checkD3D11(const RemoteSurface &surface)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    if (!surface.texture)
        return false;
    ID3D11Texture2D *texture = nullptr;
    auto adapters = remote::videoAdapters();
    // Try other vendors first. Rejection must leave this frame usable on its owning GPU.
    std::stable_partition(adapters.begin(), adapters.end(), [](const auto &a) { return a.desc.VendorId != 0x10de; });
    for (const auto &item : adapters) {
        device.Reset();
        if (FAILED(D3D11CreateDevice(item.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &device, nullptr, nullptr)))
            continue;
        texture = static_cast<ID3D11Texture2D *>(surface.texture(surface.handle, device.Get()));
        qInfo() << "NVDEC texture adapter" << QString::fromWCharArray(item.desc.Description) << bool(texture);
        if (texture && item.desc.VendorId != 0x10de)
            return false;
        if (texture)
            break;
    }
    if (!texture)
        return false;
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Width != UINT(surface.width) || desc.Height != UINT(surface.height) ||
        desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
        return false;
    // Test-only readback checks the final partial thread block as well as the origin.
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
        return false;
    context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    const auto red = [](const uint8_t *p) { return p[0] > 200 && p[1] < 40 && p[2] < 40 && p[3] == 255; };
    const auto *pixels = static_cast<const uint8_t *>(mapped.pData);
    const bool valid = red(pixels) && red(pixels + (desc.Height - 1) * mapped.RowPitch + (desc.Width - 1) * 4);
    context->Unmap(staging.Get(), 0);
    return valid;
}
#endif

bool checkRed(void *context, int width, int height, const uint8_t *luma, int stride, const uint8_t *uv, int uvStride)
{
    return QSize(width, height) == *static_cast<QSize *>(context) && luma && uv && stride >= width && uvStride >= width &&
           luma[0] > 65 && luma[0] < 100 && uv[0] < 120 && uv[1] > 200;
}

bool fillRed(void *, uint8_t *luma, int stride, uint8_t *uv, int uvStride)
{
    for (int row = 0; row < 180; ++row)
        std::memset(luma + row * stride, 81, 320);
    for (int row = 0; row < 90; ++row) {
        for (int col = 0; col < 320; col += 2) {
            uv[row * uvStride + col] = 90;
            uv[row * uvStride + col + 1] = 240;
        }
    }
    return true;
}

bool saveKey(void *context, const uint8_t *data, size_t size, bool key)
{
    if (!key || !size || size > MaxH264FrameBytes)
        return false;
    *static_cast<QByteArray *>(context) = QByteArray(reinterpret_cast<const char *>(data), qsizetype(size));
    return true;
}

}

int main(int argc, char **argv)
{
#ifdef _WIN32
    if (argc == 2 && std::strcmp(argv[1], "--probe-dxva") == 0)
        return probeVideoAdapters();
#endif
    if (argc == 2 && std::strcmp(argv[1], "--help") == 0) {
        qInfo("Run without arguments to check hardware H.264. Exit 77 if no decoder is available. "
              "Use --require-encoder to require both hardware encoding and decoding.");
#ifdef _WIN32
        qInfo("Use --probe-dxva to check H.265/H.264 decoder creation on each Windows adapter.");
#endif
        return 0;
    }
    const bool requireEncoder = argc == 2 && std::strcmp(argv[1], "--require-encoder") == 0;
    if (argc != 1 && !requireEncoder)
        return 1;
    const auto &api = remote::hardwareVideo();
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    Handle decoder(api.openDecoder(), api.closeDecoder);
    if (!decoder) {
        if (requireEncoder) {
            qCritical() << "FAIL: required H.264 hardware decoder unavailable";
            return 1;
        }
#ifdef __APPLE__
        if (VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)) {
            qCritical() << "FAIL: VideoToolbox reports H.264 support but cannot open High 4.2 hardware session";
            return 1;
        }
#endif
        qInfo() << "NOT_RUN: no H.264 hardware decoder";
        return 77;
    }
    const auto decode = [&](const QByteArray &bytes, QSize expected = QSize(320, 180)) {
        RemoteSurface surface;
        if (!api.decode(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()),
                        size_t(bytes.size()), &surface))
            return false;
        Handle lease(surface.handle, surface.release);
        return lease && QSize(surface.width, surface.height) == expected &&
               surface.read(lease.get(), &expected, checkRed);
    };
    const auto key = remote::test::redIdr320x180();
    const auto larger = QByteArray::fromHex("000000010910000000016764002aacb201405ff2e0220000030002000003"
        "00f11e3064900000000168ebc3cb22c000000165888404bffee8c9fccb2b"
        "2fe3d437b34629b349a71cc23d1d30eaf51ca3e4368c45e5110c00000300"
        "000300000300c003a02c69759100dd780000064800d784b426a1d41701a8"
        "1de2823a853080100000030000030000030000030000030016f1");
    const auto delta = QByteArray::fromHex("000000010930000001419a3b109ffdf100009780");
    if (decode({}) || decode(QByteArray::fromHex("000001")) || !decode(key) || !decode(delta) || !decode(key)) {
        qCritical() << "FAIL: H.264 High 4.2 IDR/P/IDR decode or invalid input handling";
        return 1;
    }
    qInfo() << "PASS: H.264 High 4.2 320x180 red IDR/P/IDR";
    RemoteSurface first;
    if (!api.decode(decoder.get(), reinterpret_cast<const uint8_t *>(key.constData()), size_t(key.size()), &first))
        return 1;
    Handle lease(first.handle, first.release);
    if (!decode(larger, QSize(640, 360)) || !decode(key) || !decode(delta)) {
        qCritical() << "FAIL: hardware decoder resolution change";
        return 1;
    }
    qInfo() << "PASS: hardware decoder 320x180 -> 640x360 -> 320x180";
    if (api.openEncoder && remote::supportsHardwareVideo(true)) {
        Handle encoder(api.openEncoder(320, 180, 30, 500000), api.closeEncoder);
        QByteArray packet;
        if (!encoder || !api.encode(encoder.get(), 30, 500000, true, &packet, fillRed, saveKey) ||
            !decode(packet) || !api.encode(encoder.get(), 60, 800000, true, &packet, fillRed, saveKey) ||
            !decode(packet)) {
            qCritical() << "FAIL: NVENC/NVDEC loopback";
            return 1;
        }
        qInfo() << "PASS: NVENC/NVDEC loopback and rate update";
#ifdef _WIN32
        encoder.reset();
        if (!checkTextureEncoder(api, decode)) {
            qCritical() << "FAIL: D3D11 BGRA -> scaled NV12 -> NVENC/NVDEC";
            return 1;
        }
        qInfo() << "PASS: D3D11 BGRA -> scaled NV12 -> NVENC/NVDEC, texture lease and rate update";
        if (!checkTextureEncoder(api, decode, true)) {
            qCritical() << "FAIL: D3D11 1080p120 High 5.1 NVENC/NVDEC";
            return 1;
        }
        qInfo() << "PASS: D3D11 1080p High 5.1 SPS, 120/90/120 fps configuration and NVDEC";
#endif
    } else if (requireEncoder) {
        qCritical() << "FAIL: required H.264 hardware encoder unavailable";
        return 1;
    }
    decoder.reset();
#ifdef _WIN32
    if (!checkD3D11(first)) {
        qCritical() << "FAIL: CUDA to D3D11 RGBA texture";
        return 1;
    }
    qInfo() << "PASS: CUDA to D3D11 RGBA texture";
#elif defined(__APPLE__)
    auto *pixel = first.texture ? static_cast<CVPixelBufferRef>(first.texture(first.handle, nullptr)) : nullptr;
    if (!pixel || CVPixelBufferGetWidth(pixel) != 320 || CVPixelBufferGetHeight(pixel) != 180 ||
        CVPixelBufferGetPixelFormatType(pixel) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) {
        qCritical() << "FAIL: borrowed VideoToolbox frame after resize and decoder shutdown";
        return 1;
    }
    qInfo() << "PASS: retained VideoToolbox NV12 frame";
#endif
    QSize original(320, 180);
    if (!first.read(lease.get(), &original, checkRed)) {
        qCritical() << "FAIL: retained surface lost after resize and decoder shutdown";
        return 1;
    }
    qInfo() << "PASS: retained surface after resize and decoder shutdown";
    return 0;
}
