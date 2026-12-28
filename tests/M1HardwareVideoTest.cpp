#include "media/HardwareVideo.h"
#include "M1H264Sample.h"

#ifdef __APPLE__
#include <VideoToolbox/VideoToolbox.h>
#elif defined(_WIN32)
#include "windows/media/D3D11DesktopPool.h"
#include "windows/media/DxvaProbe.h"
#include "windows/media/DxvaVideo.h"
#include "windows/media/HevcVideo.h"
#include "windows/media/WindowsH264.h"
#include "media/HevcProbeFrame.h"
#include "media/HevcUnit.h"
#ifdef MINIREMOTE_HAS_AMF
#include "windows/media/AmdVideo.h"
#endif
#ifdef MINIREMOTE_SOFTWARE_H264
#include "windows/media/SoftwareVideo.h"
#endif
#ifdef MINIREMOTE_HAS_VPL
#include "windows/media/IntelVideo.h"
#endif
#include <d3d11.h>
#include <array>
#include <vector>
#include <wrl/client.h>
#endif
#include <QByteArray>
#ifdef MINIREMOTE_SOFTWARE_H264
#include <QCoreApplication>
#include <QFileInfo>
#endif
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
        encoder.reset();
        Handle fast(api.openTextureEncoder(held.get(), 1920, 1080, 144, 8'000'000), api.closeEncoder);
        if (!fast) {
            qInfo() << "1080p144 High 5.2 unavailable";
            return true;
        }
        if (api.encodeTexture(fast.get(), held.get(), 145, 8'000'000, true, &packet, saveKey) ||
            !api.encodeTexture(fast.get(), held.get(), 144, 8'000'000, true, &packet, saveKey) ||
            !packet.contains(QByteArray::fromHex("00000167640034")) || !decode(packet, QSize(1920, 1080)))
            return false;
        qInfo() << "PASS: 1080p144 High 5.2 SPS and NVDEC";
        fast.reset();
        if (avcLevelIdc(2562, 1440, 144) || avcLevelIdc(3840, 2160, 90) ||
            avcLevelIdc(3840, 2160, 120) || avcLevelIdc(3840, 2160, 144))
            return false;
        for (const auto &q : remote::VideoQualities) {
            const auto [w, h] = q.limit;
            if (w <= 1920 || (w == 3840 && q.fps > 60))
                continue;
            const bool high52 = w == 3840 ? q.fps == 60 : q.fps > 60;
            if (avcLevelIdc(w, h, q.fps) != (high52 ? 52 : 51))
                return false;
            Handle large(api.openTextureEncoder(held.get(), w, h, q.fps, q.maxBitrate), api.closeEncoder);
            if (!large) {
                qInfo() << "AVC texture unavailable" << QSize(w, h) << q.fps;
                continue;
            }
            if ((w == 3840 && api.encodeTexture(large.get(), held.get(), q.fps == 30 ? 60 : 30,
                                                8'000'000, true, &packet, saveKey)) ||
                !api.encodeTexture(large.get(), held.get(), q.fps, q.maxBitrate, true, &packet, saveKey) ||
                !packet.contains(QByteArray::fromHex(high52 ? "00000167640034" : "00000167640033")) ||
                !decode(packet, QSize(w, h)))
                return false;
            qInfo() << "PASS: NVENC texture SPS and NVDEC" << QSize(w, h) << q.fps << (high52 ? 52 : 51);
        }
        return true;
    }
    Handle encoder(api.openTextureEncoder(held.get(), 320, 180, 30, 500000), api.closeEncoder);
    return encoder && api.encodeTexture(encoder.get(), held.get(), 30, 500000, true, &packet, saveKey) &&
           decode(packet) && api.encodeTexture(encoder.get(), held.get(), 60, 800000, true, &packet, saveKey) &&
           decode(packet);
}

bool checkD3D11(const RemoteSurface &surface, const LUID *dxvaAdapter = nullptr,
                ID3D11Device *renderDevice = nullptr)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    if (!surface.texture)
        return false;
    ID3D11Texture2D *texture = nullptr;
    if (renderDevice) {
        device = renderDevice;
        texture = static_cast<ID3D11Texture2D *>(surface.texture(surface.handle, device.Get()));
    } else if (dxvaAdapter) {
        texture = static_cast<ID3D11Texture2D *>(surface.texture(surface.handle, nullptr));
        if (!texture)
            return false;
        texture->GetDevice(&device);
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
            FAILED(adapter->GetDesc(&desc)) || !remote::sameAdapter(*dxvaAdapter, desc.AdapterLuid) ||
            texture != surface.texture(surface.handle, device.Get()))
            return false;
    } else {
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

QByteArray largerKey()
{
    return QByteArray::fromHex("000000010910000000016764002aacb201405ff2e0220000030002000003"
        "00f11e3064900000000168ebc3cb22c000000165888404bffee8c9fccb2b"
        "2fe3d437b34629b349a71cc23d1d30eaf51ca3e4368c45e5110c00000300"
        "000300000300c003a02c69759100dd780000064800d784b426a1d41701a8"
        "1de2823a853080100000030000030000030000030000030016f1");
}

QByteArray deltaFrame()
{
    return QByteArray::fromHex("000000010930000001419a3b109ffdf100009780");
}

bool checkRed(void *context, int width, int height, const uint8_t *luma, int stride, const uint8_t *uv, int uvStride)
{
    return QSize(width, height) == *static_cast<QSize *>(context) && luma && uv && stride >= width && uvStride >= width &&
           luma[0] > 65 && luma[0] < 100 && uv[0] < 120 && uv[1] > 200;
}

bool fillSize(QSize size, uint8_t *luma, int stride, uint8_t *uv, int uvStride)
{
    for (int row = 0; row < size.height(); ++row)
        std::memset(luma + row * stride, 81, size.width());
    for (int row = 0; row < size.height() / 2; ++row) {
        for (int col = 0; col < size.width(); col += 2) {
            uv[row * uvStride + col] = 90;
            uv[row * uvStride + col + 1] = 240;
        }
    }
    return true;
}

bool fillRed(void *, uint8_t *luma, int stride, uint8_t *uv, int uvStride)
{
    return fillSize({320, 180}, luma, stride, uv, uvStride);
}

bool saveKey(void *context, const uint8_t *data, size_t size, bool key)
{
    if (!key || !size || size > MaxH264FrameBytes)
        return false;
    *static_cast<QByteArray *>(context) = QByteArray(reinterpret_cast<const char *>(data), qsizetype(size));
    return true;
}

}

#ifdef _WIN32
#ifdef MINIREMOTE_HAS_AMF
int amfChecks()
{
    using namespace remote;
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    const auto idr = test::redIdr320x180();
    const auto valid = [](const QByteArray &bytes, bool key) {
        return validAmfPacket(reinterpret_cast<const uint8_t *>(bytes.constData()), bytes.size(), key);
    };
    auto wrongLevel = idr;
    wrongLevel.replace(QByteArray::fromHex("6764002a"), QByteArray::fromHex("67640033"));
    auto noPps = idr;
    noPps.replace(QByteArray::fromHex("00000168"), QByteArray::fromHex("00000106"));
    if (!valid(idr, true) || !valid(deltaFrame(), false) || valid(wrongLevel, true) ||
        valid(noPps, true) || valid(idr, false) || valid(deltaFrame(), true) || valid(idr.left(13), true) ||
        validAmfPacket(nullptr, 10, false) || validAmfPacket(RedIdr320x180, MaxH264FrameBytes + 1, true))
        return 1;
    qInfo("PASS AMF High 4.2 packet checks");
    const auto adapters = videoAdapters();
    const auto &amd = amdVideo();
    for (const auto &item : adapters) {
        if (item.desc.VendorId == 0x1002)
            continue;
        Handle encoder(openAmdEncoder(item, 1280, 720, 30, 3'000'000), amd.closeEncoder);
        Handle decoder(openAmdDecoder(item), amd.closeDecoder);
        if (encoder || decoder)
            return 1;
    }

    // Exercise a missing driver with a synthetic vendor ID, retaining real
    // D3D devices for DXVA and a second, unmodified encoder candidate.
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return 1;
    const auto dll = QString::fromWCharArray(system) + QStringLiteral("/amfrt64.dll");
    if (GetFileAttributesW(reinterpret_cast<LPCWSTR>(dll.utf16())) != INVALID_FILE_ATTRIBUTES)
        return 0;
    const auto &receiver = windowsH264Receiver();
    const auto &sender = windowsH264Sender();
    for (auto item : adapters) {
        Handle dxva(openDxvaDecoder(item, true), dxvaVideo().closeDecoder);
        if (!dxva)
            continue;
        dxva.reset();
        item.desc.VendorId = 0x1002;
        const std::array single{item};
        Handle decoder(openWindowsDecoder(single), receiver.closeDecoder);
        RemoteSurface surface{};
        if (!decoder || !receiver.decode(decoder.get(), reinterpret_cast<const uint8_t *>(idr.constData()),
                                         idr.size(), &surface) || !surface.handle)
            return 1;
        Handle lease(surface.handle, surface.release);
        QSize expected(320, 180);
        if (!surface.read(surface.handle, &expected, checkRed) || !checkD3D11(surface, &item.desc.AdapterLuid))
            return 1;
        qInfo() << "PASS missing AMF -> same adapter DXVA" << item.dxgiIndex;
        Handle exhausted(openWindowsEncoder(single, 1280, 720, 30, 3'000'000), sender.closeEncoder);
        if (exhausted)
            return 1;
        for (const auto &other : adapters) {
            if (sameAdapter(item.desc.AdapterLuid, other.desc.AdapterLuid))
                continue;
            Handle available(openWindowsEncoder(std::array{other}, 1280, 720, 30, 3'000'000), sender.closeEncoder);
            if (!available)
                continue;
            available.reset();
            Handle encoder(openWindowsEncoder(std::array{item, other}, 1280, 720, 30, 3'000'000), sender.closeEncoder);
            if (!encoder)
                return 1;
            qInfo() << "PASS missing AMF -> next encoder" << other.dxgiIndex;
        }
    }
    return 0;
}
#endif

enum class HevcCases { All, Legacy, HighRate };

int hevcLoopback(HevcCases cases)
{
    using namespace remote;
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    const auto &tx = windowsH264Sender(true);
    const auto &rx = windowsH264Receiver(true);
    auto sample = QByteArray(reinterpret_cast<const char *>(HevcRedIdr), sizeof(HevcRedIdr));
    const auto valid = [](const QByteArray &unit, bool key, int level = 123) {
        return validHevcUnit(reinterpret_cast<const uint8_t *>(unit.constData()), size_t(unit.size()), key, level);
    };
    if (hevcLevelIdc(3840, 2160, 90) != 156 || hevcLevelIdc(3840, 2160, 120) != 156 ||
        hevcLevelIdc(3840, 2160, 144) != 183 || hevcLevelIdc(2560, 1440, 144) != 153 ||
        !validHevcRate(3840, 2160, 144, 30'000'000) || validHevcRate(3840, 2160, 145, 30'000'000) ||
        validHevcRate(3840, 2160, 120, 30'000'001) || validHevcRate(3840, 2160, 60, 40'000'001) ||
        validVideoSize(3842, 2160, true) || validVideoSize(3840, 2162, true) || validH264Size(3840, 2160) ||
        valid(sample, true, 153) || !valid(sample, true) || valid(sample, false) || valid(sample.first(40), true) ||
        valid(test::redIdr320x180(), true) || valid(sample.sliced(sample.indexOf(QByteArray::fromHex("00000126"))), true))
        return 1;
    sample.replace(QByteArray::fromHex("42010101"), QByteArray::fromHex("42010102"));
    if (valid(sample, true))
        return 1;
    const auto devices = videoAdapters();
    for (const auto &item : devices) {
        Handle dxva(openDxvaHevcDecoder(item), dxvaVideo().closeDecoder);
        qInfo() << "DXVA HEVC sample" << item.dxgiIndex << QString::fromWCharArray(item.desc.Description) << bool(dxva);
    }
    int pairs = 0;
    for (const auto &sender : devices) {
        const std::span single(&sender, 1);
        Handle probe(openWindowsEncoder(single, 1920, 1080, 60, 8'000'000, true), tx.closeEncoder);
        if (!probe) {
            qInfo() << "HEVC encoder unavailable" << sender.dxgiIndex;
            continue;
        }
        probe.reset();
        for (const auto &receiver : devices) {
            Handle decoder(openWindowsDecoder(std::span(&receiver, 1), true), rx.closeDecoder);
            if (!decoder) {
                qInfo() << "HEVC decoder unavailable" << receiver.dxgiIndex;
                continue;
            }
            // NVDEC reuses registered textures bound to the viewer's D3D11 device.
            Microsoft::WRL::ComPtr<ID3D11Device> renderDevice;
            const auto decode = [&](const QByteArray &bytes, QSize expected = QSize(320, 180)) {
                RemoteSurface frame{};
                if (!rx.decode(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()), bytes.size(), &frame) ||
                    !frame.handle) {
                    qWarning() << "HEVC decode failed" << expected << bytes.size();
                    return false;
                }
                Handle lease(frame.handle, frame.release);
                const bool d3d = frame.texture && frame.texture(frame.handle, nullptr);
                if (!d3d && !renderDevice &&
                    FAILED(D3D11CreateDevice(receiver.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                             D3D11_SDK_VERSION, &renderDevice, nullptr, nullptr)))
                    return false;
                const bool pixelsOk = frame.read(frame.handle, &expected, checkRed);
                const bool textureOk = checkD3D11(frame, &receiver.desc.AdapterLuid, renderDevice.Get());
                if (!pixelsOk || !textureOk)
                    qWarning() << "HEVC output" << frame.width << frame.height << "NV12" << pixelsOk << "RGBA" << textureOk;
                return pixelsOk && textureOk;
            };
            qInfo() << "HEVC" << sender.dxgiIndex << "->" << receiver.dxgiIndex;
            for (const auto &quality : VideoQualities) {
                const auto [w, h] = quality.limit;
                const bool highRate = quality.fps == 90 || quality.fps == 144 || (quality.fps == 120 && h > 1440);
                if (cases != HevcCases::All && (cases == HevcCases::HighRate) != highRate)
                    continue;
                const int fps = quality.fps > 60 ? quality.fps : 30;
                const int level = hevcLevelIdc(w, h, fps);
                qInfo() << "HEVC tier" << w << h << quality.fps << quality.maxBitrate;
                Handle encoder(openWindowsEncoder(single, w, h, fps, 2'000'000, true), tx.closeEncoder);
                if (!encoder && level >= 153) {
                    encoder.reset(openWindowsEncoder(single, w, h, quality.fps, quality.maxBitrate, true));
                    if (encoder) {
                        qWarning() << "HEVC failed to start at low rate" << w << h << fps;
                        return 1;
                    }
                    qInfo() << "HEVC tier unavailable" << sender.dxgiIndex;
                    continue;
                }
                if (!encoder)
                    return 1;
                struct Job { QSize size; QByteArray bytes; bool key; } job{{w, h}, {}, false};
                const auto fill = [](void *p, uint8_t *y, int pitch, uint8_t *uv, int stride) {
                    return fillSize(static_cast<Job *>(p)->size, y, pitch, uv, stride);
                };
                const auto write = [](void *p, const uint8_t *data, size_t size, bool key) {
                    auto &job = *static_cast<Job *>(p);
                    job.key = key;
                    job.bytes = QByteArray(reinterpret_cast<const char *>(data), qsizetype(size));
                    return true;
                };
                if (tx.encode(encoder.get(), fps > 60 ? 60 : 120, 16'000'000, true, &job, fill, write))
                    return 1;
                // Drop a delta, then recover with a requested IDR and new rate.
                for (int i = 0; i < 5; ++i) {
                    job.bytes.clear();
                    const bool key = i == 0 || i == 3;
                    if (!tx.encode(encoder.get(), i < 3 ? fps : quality.fps, i < 3 ? 2'000'000 : quality.maxBitrate,
                                   key, &job, fill, write) || job.key != key || !valid(job.bytes, key, level) ||
                        (i != 2 && !decode(job.bytes, job.size))) {
                        qWarning() << "HEVC failure" << w << h << i << job.key << job.bytes.size();
                        return 1;
                    }
                }
            }
            if (sender.desc.VendorId == 0x10de && !checkTextureEncoder(tx, decode))
                return 1;
            ++pairs;
            qInfo() << "PASS HEVC Main supported tiers" << sender.dxgiIndex << "->" << receiver.dxgiIndex;
        }
    }
    return pairs ? 0 : 77;
}

using OpenEncoder = void *(*)(const remote::VideoAdapter &, int, int, int, uint32_t);
using OpenDecoder = void *(*)(const remote::VideoAdapter &);

bool checkVendorEncoder(const remote::VideoAdapter &item, const RemoteH264 &api, OpenEncoder openEncoder,
                        const char *name, void *decoder)
{
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    const auto &dxva = remote::dxvaVideo();
    Handle other(remote::openDxvaDecoder(item), dxva.closeDecoder);
    for (const auto &quality : {remote::VideoQualities[0], remote::VideoQualities[2]}) {
        const auto [w, h] = quality.limit;
        Handle encoder(openEncoder(item, w, h, 30, 1'500'000), api.closeEncoder);
        if (!encoder) {
            qWarning() << name << "open failed" << w << h;
            return false;
        }
        struct Frame { QSize size; QByteArray bytes; bool key; } job{{w, h}, {}, false};
        const auto fill = [](void *p, uint8_t *y, int stride, uint8_t *uv, int uvStride) {
            return fillSize(static_cast<Frame *>(p)->size, y, stride, uv, uvStride);
        };
        const auto write = [](void *p, const uint8_t *data, size_t size, bool key) {
            auto &frame = *static_cast<Frame *>(p);
            frame.key = key;
            frame.bytes = QByteArray(reinterpret_cast<const char *>(data), qsizetype(size));
            return true;
        };
        if (api.encode(encoder.get(), 120, quality.maxBitrate, true, &job, fill, write))
            return false;
        // HD 630 can reject an in-place 6 -> 2 Mbps reset at 1080p60.
        for (int i = 0; i < 10; ++i) {
            const bool key = i == 2;
            const int fps = i < 3 ? 30 : quality.fps;
            const int peak = (std::min)(6'000'000, quality.maxBitrate);
            const int rate = i < 3 ? 1'500'000 : i < 5 ? peak : i < 7 ? 2'000'000 : quality.maxBitrate;
            job.bytes.clear();
            if (!api.encode(encoder.get(), fps, rate, key, &job, fill, write) || job.bytes.isEmpty() ||
                ((i == 0 || i == 5 || key) && !job.key) || (i == 1 && job.key) ||
                (job.key && !job.bytes.contains(QByteArray::fromHex("0000012764002a")) &&
                 !job.bytes.contains(QByteArray::fromHex("0000014764002a")) &&
                 !job.bytes.contains(QByteArray::fromHex("0000016764002a")))) {
                qWarning() << name << "frame failed" << i;
                return false;
            }
            const auto verify = [&](const RemoteH264 &backend, void *handle) {
                RemoteSurface output{};
                if (!backend.decode(handle, reinterpret_cast<const uint8_t *>(job.bytes.constData()),
                                    job.bytes.size(), &output) || !output.handle)
                    return false;
                Handle lease(output.handle, output.release);
                return output.read(output.handle, &job.size, checkRed) && checkD3D11(output, &item.desc.AdapterLuid);
            };
            if (!verify(api, decoder) || (other && !verify(dxva, other.get()))) {
                qWarning() << name << "decode failed" << i;
                return false;
            }
        }
        qInfo() << "PASS" << name << job.size << quality.fps << "also DXVA" << bool(other);
    }
    return true;
}

#ifdef MINIREMOTE_SOFTWARE_H264
int softwareLoopback()
{
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    const auto &api = remote::softwareVideo();
    // A missing optional deployment is a skip. A broken installed codec is a failure.
    const auto directory = QCoreApplication::applicationDirPath() + '/';
    for (const auto *name : {"openh264-2.6.0-win64.dll", "avcodec-62.dll", "avutil-60.dll", "swscale-9.dll"}) {
        if (!QFileInfo::exists(directory + name)) {
            qInfo() << "Missing" << name;
            return 77;
        }
    }
    if (!remote::supportsSoftwareH264(true) || !remote::supportsSoftwareH264(false))
        return 1;
    Handle encoder(api.openEncoder(320, 180, 30, 500000), api.closeEncoder);
    Handle decoder(api.openDecoder(), api.closeDecoder);
    Handle oversized(api.openEncoder(1920, 1080, 30, 500000), api.closeEncoder);
    if (!encoder || !decoder || oversized)
        return 1;
    RemoteSurface frame{};
    QByteArray packet;
    Handle highRate(api.openEncoder(320, 180, 31, 500000), api.closeEncoder);
    if (highRate || api.decode(decoder.get(), nullptr, 0, &frame) ||
        api.encode(encoder.get(), 120, 500000, true, &packet, fillRed, saveKey))
        return 1;
    QSize size(320, 180);
    const auto decode = [&](const QByteArray &bytes) {
        return api.decode(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()), bytes.size(), &frame);
    };
    const auto adapters = remote::videoAdapters();
    if (adapters.empty())
        return 1;
    const auto check = [&] {
        return frame.read(frame.handle, &size, checkRed) &&
               std::any_of(adapters.begin(), adapters.end(), [&](const auto &adapter) {
                   return checkD3D11(frame, &adapter.desc.AdapterLuid);
               });
    };
    std::vector<Handle> retained;
    for (int i = 0; i < 8; ++i) {
        const bool key = i == 0 || i == 6;
        const auto write = [](void *p, const uint8_t *data, size_t size, bool idr) {
            if (idr || !data || !size || size > MaxH264FrameBytes)
                return false;
            *static_cast<QByteArray *>(p) = QByteArray(reinterpret_cast<const char *>(data), qsizetype(size));
            return true;
        };
        if (!api.encode(encoder.get(), i == 2 ? 32 : i < 4 ? 30 : 24, i < 4 ? 500000 : 750000, key, &packet,
                        fillRed, key ? saveKey : +write) ||
            (key && !packet.contains(QByteArray::fromHex("00000167640c2a"))) || !decode(packet))
            return 1;
        if (i == 5) {
            if (frame.handle)
                return 1;
            retained.clear();
            continue;
        }
        if (!frame.handle)
            return 1;
        retained.emplace_back(frame.handle, frame.release);
        if (!check())
            return 1;
    }
    size = QSize(1280, 720);
    encoder.reset(api.openEncoder(size.width(), size.height(), 30, 3'000'000));
    const auto fill = [](void *, uint8_t *y, int stride, uint8_t *uv, int uvStride) {
        return fillSize({1280, 720}, y, stride, uv, uvStride);
    };
    if (!encoder || !api.encode(encoder.get(), 30, 3'000'000, true, &packet, fill, saveKey) ||
        !decode(packet) || !frame.handle)
        return 1;
    retained.emplace_back(frame.handle, frame.release);
    decoder.reset();
    if (!check())
        return 1;
    const int tx = remote::probeSoftwareTiers(true), rx = remote::probeSoftwareTiers(false);
    qInfo() << "Software masks" << tx << rx;
    const auto &extended = remote::softwareVideo(52);
    decoder.reset(extended.openDecoder());
    if (!decoder)
        return 1;
    for (int tier = 0; tier <= remote::LastTier; ++tier) {
        const auto &q = remote::VideoQualities[tier];
        const auto [w, h] = q.limit;
        Handle large(extended.openEncoder(w, h, q.fps, q.maxBitrate), extended.closeEncoder);
        if (q.fps > 60) {
            if (large || (tx & (1 << tier)))
                return 1;
            continue;
        }
        size = {w, h};
        struct Sample { QSize size; QByteArray packet; } sample{size};
        if (!large || !(tx & (1 << tier)) || (q.fps == 30 && !(rx & (1 << tier))) ||
            !extended.encode(large.get(), q.fps, q.maxBitrate, true, &sample,
                [](void *ctx, uint8_t *y, int sy, uint8_t *uv, int suv) {
                    return fillSize(static_cast<Sample *>(ctx)->size, y, sy, uv, suv);
                }, [](void *ctx, const uint8_t *data, size_t len, bool key) {
                    return saveKey(&static_cast<Sample *>(ctx)->packet, data, len, key);
                }) || !decode(sample.packet) || !frame.handle) {
            qCritical() << "Software tier failed" << tier << size << q.fps;
            return 1;
        }
        Handle lease(frame.handle, frame.release);
        if (!check())
            return 1;
        qInfo() << "PASS software tier" << tier << size << q.fps << avcLevelIdc(w, h, q.fps);
    }
    qInfo() << "PASS OpenH264 constrained High 4.2 -> FFmpeg, IDR, P, rate, texture pool and retained frame";
    return 0;
}
#endif

int decodeAdapters(UINT vendor, const char *name, const RemoteH264 &api, OpenDecoder openDecoder,
                   OpenEncoder openEncoder = nullptr)
{
    using Handle = std::unique_ptr<void, void (*)(void *)>;
    const auto &nv = remote::hardwareVideo();
    std::vector<std::pair<QSize, QByteArray>> encoded;
    if (remote::supportsHardwareVideo(true)) {
        for (const auto &quality : {remote::VideoQualities[0], remote::VideoQualities[2]}) {
            const auto [w, h] = quality.limit;
            Handle encoder(nv.openEncoder(w, h, quality.fps, quality.maxBitrate), nv.closeEncoder);
            struct Job { QSize size; QByteArray bytes; } job{{w, h}, {}};
            const auto fill = [](void *p, uint8_t *y, int stride, uint8_t *uv, int uvStride) {
                return fillSize(static_cast<Job *>(p)->size, y, stride, uv, uvStride);
            };
            const auto write = [](void *p, const uint8_t *data, size_t size, bool key) {
                return saveKey(&static_cast<Job *>(p)->bytes, data, size, key);
            };
            if (!encoder || !nv.encode(encoder.get(), quality.fps, quality.maxBitrate, true, &job, fill, write))
                return 1;
            encoded.emplace_back(job.size, job.bytes);
        }
    }
    int tested = 0, failures = 0;
    for (const auto &item : remote::videoAdapters()) {
        if (vendor && item.desc.VendorId != vendor)
            continue;
        qInfo() << name << item.dxgiIndex << QString::fromWCharArray(item.desc.Description);
        Handle decoder(openDecoder(item), api.closeDecoder);
        if (!decoder) {
            qInfo() << "No H.264 decoder opened";
            if (vendor == 0x1002)
                ++failures;
            continue;
        }
        ++tested;
        if (openEncoder && !checkVendorEncoder(item, api, openEncoder, name, decoder.get()))
            ++failures;
        const auto check = [&](const QByteArray &bytes, QSize expected) {
            RemoteSurface frame{};
            if (!api.decode(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()),
                            size_t(bytes.size()), &frame) || !frame.handle) {
                qWarning() << "decode failed";
                return false;
            }
            Handle lease(frame.handle, frame.release);
            qInfo() << "frame" << frame.width << frame.height;
            return QSize(frame.width, frame.height) == expected && frame.read(frame.handle, &expected, checkRed) &&
                   checkD3D11(frame, &item.desc.AdapterLuid);
        };
        const auto idr = remote::test::redIdr320x180();
        const auto *data = reinterpret_cast<const uint8_t *>(idr.constData());
        RemoteSurface held{};
        if (api.decode(decoder.get(), data, MaxH264FrameBytes + 1, &held) ||
            api.decode(decoder.get(), nullptr, 0, &held) ||
            !api.decode(decoder.get(), data, idr.size(), &held) || !held.handle) {
            ++failures;
            qCritical() << "FAIL: invalid input or initial frame";
            continue;
        }
        Handle lease(held.handle, held.release);
        if (!check(deltaFrame(), {320, 180}) || !check(largerKey(), {640, 360}) ||
            !check(idr, {320, 180}) || !check(deltaFrame(), {320, 180})) {
            ++failures;
            qCritical() << "FAIL: bitstream or GPU readback";
        }
        for (const auto &[size, bytes] : encoded) {
            if (!check(bytes, size)) {
                qCritical() << "FAIL: NVENC to hardware decoder" << size;
                ++failures;
            }
        }
        // One old lease and four new ones fill the pool. Releasing a slot
        // should let the next frame through without reopening the decoder.
        std::vector<Handle> leases;
        bool bounded = true;
        for (int i = 0; i < 5; ++i) {
            RemoteSurface output{};
            const bool ok = api.decode(decoder.get(), data, idr.size(), &output);
            if (output.handle)
                leases.emplace_back(output.handle, output.release);
            bounded &= ok && bool(output.handle) == (i < 4);
        }
        leases.clear();
        if (!bounded || !check(idr, {320, 180})) {
            qCritical() << "FAIL: surface pool exhaustion or recovery";
            ++failures;
        }
        decoder.reset();
        QSize expected(320, 180);
        if (!held.read(held.handle, &expected, checkRed) || !checkD3D11(held, &item.desc.AdapterLuid)) {
            ++failures;
            qCritical() << "FAIL: retained decoder surface";
        }
    }
    return failures ? 1 : tested ? 0 : 77;
}
#endif

int main(int argc, char **argv)
{
#ifdef _WIN32
#ifdef MINIREMOTE_SOFTWARE_H264
    if (argc == 2 && std::strcmp(argv[1], "--software") == 0) {
        QCoreApplication app(argc, argv);
        return softwareLoopback();
    }
#endif
    if (argc == 2 && std::strcmp(argv[1], "--hevc") == 0)
        return hevcLoopback(HevcCases::All);
    if (argc == 2 && std::strcmp(argv[1], "--hevc-legacy") == 0)
        return hevcLoopback(HevcCases::Legacy);
    if (argc == 2 && std::strcmp(argv[1], "--hevc-high-rate") == 0)
        return hevcLoopback(HevcCases::HighRate);
    if (argc == 2 && std::strcmp(argv[1], "--decode-dxva") == 0)
        return decodeAdapters(0, "DXVA", remote::dxvaVideo(),
                              [](const remote::VideoAdapter &item) { return remote::openDxvaDecoder(item); });
#ifdef MINIREMOTE_HAS_VPL
    if (argc == 2 && std::strcmp(argv[1], "--intel") == 0)
        return decodeAdapters(0x8086, "QSV -> oneVPL", remote::intelVideo(), remote::openIntelDecoder,
                              remote::openIntelEncoder);
#endif
#ifdef MINIREMOTE_HAS_AMF
    if (argc == 2 && std::strcmp(argv[1], "--amf") == 0)
        return decodeAdapters(0x1002, "AMF -> AMF", remote::amdVideo(), remote::openAmdDecoder,
                              remote::openAmdEncoder);
    if (argc == 2 && std::strcmp(argv[1], "--amf-checks") == 0)
        return amfChecks();
#endif
    if (argc == 2 && std::strcmp(argv[1], "--probe-dxva") == 0)
        return probeVideoAdapters();
#endif
    if (argc == 2 && std::strcmp(argv[1], "--help") == 0) {
        qInfo("Run without arguments to check hardware H.264. Exit 77 if no decoder is available. "
              "Use --require-encoder to require both hardware encoding and decoding.");
#ifdef _WIN32
#ifdef MINIREMOTE_HAS_VPL
        qInfo("Use --intel to exercise QSV and oneVPL on Intel adapters.");
#endif
#ifdef MINIREMOTE_SOFTWARE_H264
        qInfo("Use --software for OpenH264 and FFmpeg loopback.");
#endif
#ifdef MINIREMOTE_HAS_AMF
        qInfo("Use --amf for AMD hardware loopback or --amf-checks for packet and fallback checks.");
#endif
        qInfo("Use --hevc for all HEVC Main loopbacks, or --hevc-legacy / --hevc-high-rate for one group.");
        qInfo("Use --probe-dxva to check H.265/H.264 decoder creation on each Windows adapter.");
        qInfo("Use --decode-dxva to test H.264 decoding, resizing and texture leases on each adapter.");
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
    const auto larger = largerKey();
    const auto delta = deltaFrame();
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
