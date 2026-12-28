#include "VideoPeer.h"

#include "VideoBridge.h"
#include "media/HardwareVideo.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <utility>
#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
#include "windows/media/WindowsH264.h"
#include "windows/media/DxvaProbe.h"
#ifdef MINIREMOTE_SOFTWARE_H264
#include "windows/media/SoftwareVideo.h"
#endif
#endif

namespace remote {
namespace {

#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
const auto routedFactory = reinterpret_cast<decltype(&remoteVideoCreateRoutedV1)>(
    GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCreateRoutedV1"));
const auto hevc51Factory = reinterpret_cast<decltype(&remoteVideoCreateHevc51V1)>(
    GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCreateHevc51V1"));
const auto highRateFactory = reinterpret_cast<decltype(&remoteVideoCreateHighRateV1)>(
    GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCreateHighRateV1"));
const auto avcUhdFactory = reinterpret_cast<decltype(&remoteVideoCreateAvcUhdV1)>(
    GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCreateAvcUhdV1"));
const auto softwareFactory = reinterpret_cast<decltype(&remoteVideoCreateSoftwareV1)>(
    GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCreateSoftwareV1"));
const auto codecFailed = reinterpret_cast<decltype(&remoteVideoCodecFailed)>(
    GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCodecFailed"));

// Keep only successful device paths, never driver sessions, desktop frames or
// failed probes. A fresh enumeration still decides the order on each connection.
struct ProbeCache {
    std::mutex mutex;
    std::uint64_t generation = 0;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    HMONITOR primary = nullptr;
    std::chrono::steady_clock::time_point expires;
    NativePlan plan;
};

ProbeCache probeCaches[2];

void invalidateProbes()
{
    for (auto &cache : probeCaches) {
        const std::lock_guard lock(cache.mutex);
        ++cache.generation;
        cache.factory.Reset();
    }
}

struct AdapterRoute {
    VideoAdapter adapter;
    VideoPath path;
};

std::uint64_t deviceId(const VideoAdapter &adapter)
{
    const auto id = adapter.desc.AdapterLuid;
    return (std::uint64_t(std::uint32_t(id.HighPart)) << 32) | id.LowPart;
}
#endif

class NativeVideoPeer final : public VideoPeer {
public:
    explicit NativeVideoPeer(RemoteVideo *peer, std::shared_ptr<void> route = {})
        : peer_(peer), route_(std::move(route)) {}
    ~NativeVideoPeer() override { remoteVideoDestroy(peer_); }

    void setWakeup(std::function<void()> ready, std::function<void()> resumeCapture) override
    {
        ready_ = std::move(ready);
        resumeCapture_ = std::move(resumeCapture);
        remoteVideoSetWakeup(peer_, wakeup, &ready_);
    }

    bool canSubmit() override { return remoteVideoCanSubmit(peer_, wakeup, &resumeCapture_); }

    State poll(QByteArray &localDescription) override
    {
        const char *description = nullptr;
        const int result = remoteVideoPoll(peer_, &description);
        if (description)
            localDescription = QByteArray(description);
#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
        if (result < 0 && codecFailed && codecFailed(peer_)) {
            invalidateProbes();
            return State::CodecFailed;
        }
#endif
        if (result < 0)
            return State::Failed;
        return result == 1 ? State::Ready : State::Negotiating;
    }

    bool setRemoteDescription(const QByteArray &description) override
    {
        return !description.contains('\0') && remoteVideoDescribe(peer_, description.constData());
    }

    bool configure(const VideoQuality &quality) override
    {
        return remoteVideoSetQuality(peer_, quality.fps, quality.maxBitrate);
    }

    bool submit(const QImage &image) override
    {
        const auto frame = image.convertToFormat(QImage::Format_RGB32);
        return !frame.isNull() && remoteVideoSend(peer_, frame.constBits(), frame.width(), frame.height(),
                                                  int(frame.bytesPerLine()));
    }

    bool submitTexture(const CaptureFrame &frame) override
    {
        auto *lease = new CaptureFrame(frame);
        const RemoteTexture input{
            frame.target.width(), frame.target.height(), frame.texture.get(), lease,
            [](void *p) { delete static_cast<CaptureFrame *>(p); },
            [](void *p, const char *failure) {
                const auto &route = static_cast<CaptureFrame *>(p)->route;
                if (failure)
                    route->fallback(failure);
                else
                    route->encoded();
            }};
        if (remoteVideoSendTexture(peer_, &input))
            return true;
        delete lease;
        return false;
    }

    PreviewFrame takeFrame() override
    {
        RemoteFrame frame{};
        if (!remoteVideoTakeFrame(peer_, &frame))
            return {};
        return {{}, std::shared_ptr<const RemoteFrame>(new RemoteFrame(frame), [](const RemoteFrame *held) {
            held->release(held->handle);
            delete held;
        })};
    }

    std::optional<RemoteVideoStats> sampleStats() override
    {
        RemoteVideoStats sample;
        if (!remoteVideoStatsV3(peer_, &sample))
            return {};
        return sample;
    }

    bool sendAudio(const AudioFrames::Block &block) override
    {
        return remoteAudioSend(peer_, block.data(), int(block.size()));
    }

    bool readAudio(AudioFrames::Block &block) override
    {
        return remoteAudioRead(peer_, block.data(), int(block.size()));
    }

    bool sendInput(const InputPacket &packet) override
    {
        RemoteInputPacket wire{packet.motion, {}};
        static_assert(InputPacket::Size == wire.bytes.size());
        if (packet.bytes.size() != InputPacket::Size)
            return false;
        std::memcpy(wire.bytes.data(), packet.bytes.constData(), wire.bytes.size());
        return remoteInputSend(peer_, &wire);
    }

    bool readInput(InputPacket &packet) override
    {
        RemoteInputPacket wire{};
        if (!remoteInputRead(peer_, &wire))
            return false;
        packet = {wire.motion, QByteArray(reinterpret_cast<const char *>(wire.bytes.data()), InputPacket::Size)};
        return true;
    }

private:
    static void wakeup(void *context) { (*static_cast<std::function<void()> *>(context))(); }

    RemoteVideo *peer_;
    std::shared_ptr<void> route_; // Retain the callback context through DLL shutdown.
    std::function<void()> ready_;
    std::function<void()> resumeCapture_;
};

// Older full packages only export V6 and must keep the original three tiers.
auto high51Factory() -> decltype(&remoteVideoCreateHigh51)
{
#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
    static const auto create = reinterpret_cast<decltype(&remoteVideoCreateHigh51)>(
        GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCreateHigh51"));
    return create;
#else
    return nullptr;
#endif
}

auto hevcFactory() -> decltype(&remoteVideoCreateHevcV1)
{
#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
    static const auto create = reinterpret_cast<decltype(&remoteVideoCreateHevcV1)>(
        GetProcAddress(GetModuleHandleW(L"miniremote_m0_rtc.dll"), "remoteVideoCreateHevcV1"));
    return create;
#else
    return nullptr;
#endif
}

#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
bool probeEncoder(const VideoAdapter &adapter, const VideoQuality &q, bool hevc)
{
    const std::span single(&adapter, 1);
    auto *encoder = openWindowsEncoder(single, q.limit.width, q.limit.height, q.fps, q.maxBitrate, hevc);
    if (!encoder)
        return false;
    const auto &api = windowsH264Sender(hevc);
    // NVIDIA opens without a sample. Verify an actual IDR before advertising.
    const auto fill = [](void *context, uint8_t *y, int pitch, uint8_t *uv, int uvPitch) {
        const auto size = *static_cast<VideoSize *>(context);
        for (int row = 0; row < size.height; ++row)
            std::memset(y + row * pitch, 16, size.width);
        for (int row = 0; row < size.height / 2; ++row)
            std::memset(uv + row * uvPitch, 128, size.width);
        return true;
    };
    auto size = q.limit;
    const bool ok = adapter.desc.VendorId != 0x10de ||
        api.encode(encoder, q.fps, q.maxBitrate, true, &size, fill,
                   [](void *, const uint8_t *, size_t size, bool idr) { return size && idr; });
    api.closeEncoder(encoder);
    return ok;
}

int probeHardwareTiers(const VideoAdapter &adapter, bool sending, bool hevc, int candidates)
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video;
    if (!sending && (FAILED(D3D11CreateDevice(adapter.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                              D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                              &device, nullptr, nullptr)) || FAILED(device.As(&video))))
        return 0;
    const auto &profile = hevc ? D3D11_DECODER_PROFILE_HEVC_VLD_MAIN : D3D11_DECODER_PROFILE_H264_VLD_NOFGT;
    int tiers = 0;
    for (int tier = GameTier; tier <= LastTier; ++tier) {
        if (!(candidates & (1 << tier)))
            continue;
        const auto &quality = VideoQualities[tier];
        // Check NV12 allocation on the selected adapter at
        // each target size separately. Sustained frame rate needs a live run.
        if (sending ? probeEncoder(adapter, quality, hevc)
                    : SUCCEEDED(probeDxvaDecoder(*video.Get(), profile, quality.limit)))
            tiers |= 1 << tier;
    }
    return tiers;
}

NativePlan probeNative(bool sending, std::span<const VideoPath> excluded, bool allowCache)
{
    NativePlan plan, cached;
    auto &cache = probeCaches[sending];
    const auto primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    std::uint64_t generation = 0;
    if (allowCache && excluded.empty()) {
        const std::lock_guard lock(cache.mutex);
        generation = ++cache.generation;
        if (cache.primary == primary && std::chrono::steady_clock::now() < cache.expires &&
            cache.factory && cache.factory->IsCurrent())
            cached = cache.plan;
    } else if (!excluded.empty()) {
        invalidateProbes();
    }
    const auto hit = [&](VideoPath path) {
        const bool known = path.high51 ? cached.offer.game : path.hevc ? cached.offer.hevc >= 0 : cached.offer.avc >= 0;
        if (!known)
            return false;
        auto previous = path.hevc ? cached.hevc : cached.avc;
        previous.high51 = path.high51;
        if (previous != path)
            return false;
        ++plan.cacheHits;
        return true;
    };
    auto &offer = plan.offer;
    offer.qualityV4 = true;
    offer.qualityV5 = softwareFactory != nullptr;
    const auto skip = [excluded](VideoPath path) {
        return std::find(excluded.begin(), excluded.end(), path) != excluded.end();
    };
    const auto devices = videoAdapters(primary);
    const auto &q = VideoQualities[2];
    for (int i = 0; i < 16 && i < int(devices.size()); ++i) {
        const std::span single(&devices[i], 1);
        int nvdecAvcTiers = 0;
        const auto available = [&](bool hevc) {
            auto &path = hevc ? plan.hevc : plan.avc;
            path = {deviceId(devices[i]), VideoPath::Vendor, hevc};
            if (!sending) {
                for (auto mode : {DecoderMode::Vendor, DecoderMode::Dxva}) {
                    path.kind = mode == DecoderMode::Vendor ? VideoPath::Vendor : VideoPath::Dxva;
                    if (skip(path))
                        continue;
                    if (hit(path))
                        return true;
                    if (auto *decoder = openWindowsDecoder(single, hevc, mode, &nvdecAvcTiers)) {
                        windowsH264Receiver(hevc).closeDecoder(decoder);
                        return true;
                    }
                }
                return false;
            }
            if (skip(path))
                return false;
            if (hit(path))
                return true;
            return probeEncoder(devices[i], q, hevc);
        };
        const int previousHits = plan.cacheHits;
        if (offer.hevc < 0 && available(true)) {
            offer.hevc = i;
            if (hevc51Factory) {
                constexpr int legacy = ExtendedHevcTiers | (1 << Saver60Tier) | (1 << Saver120Tier);
                const int candidates = highRateFactory ? V4ExtraTiers : legacy;
                offer.hevcTiers = previousHits != plan.cacheHits ? cached.offer.hevcTiers
                    : probeHardwareTiers(devices[i], sending, true, candidates);
            }
        }
        const int beforeAvc = plan.cacheHits;
        if (offer.avc < 0 && available(false)) {
            offer.avc = i;
            if (plan.avc.kind == VideoPath::Vendor && devices[i].desc.VendorId == 0x10de && high51Factory() &&
                !skip(plan.path(VideoCodec::H264High51, sending))) {
                // The selected NVDEC is already open-tested. Check 120 fps on this exact NVENC.
                if (!sending || hit(plan.path(VideoCodec::H264High51, sending))) {
                    offer.game = true;
                } else {
                    offer.game = probeEncoder(devices[i], VideoQualities[GameTier], false);
                }
            }
            int candidates = (1 << Saver60Tier) | (offer.game ? 1 << Saver120Tier : 0);
            if (highRateFactory && offer.game)
                candidates = avcUhdFactory ? AvcExtraTiers : AvcExtraTiers & ~AvcUhdTiers;
            if (!sending && offer.game && beforeAvc == plan.cacheHits)
                candidates &= nvdecAvcTiers;
            offer.avcTiers = beforeAvc != plan.cacheHits ? cached.offer.avcTiers & candidates
                : probeHardwareTiers(devices[i], sending, false, candidates);
        }
        if (offer.hevc >= 0 && offer.avc >= 0)
            break;
    }
#ifdef MINIREMOTE_SOFTWARE_H264
    if (offer.avc < 0 && !skip({0, VideoPath::Software})) {
        if (offer.qualityV5) {
            offer.softwareTiers = probeSoftwareTiers(sending);
            offer.software = offer.softwareTiers & 1;
            if (!offer.software)
                offer.softwareTiers = 0;
        } else {
            offer.software = supportsSoftwareH264(sending);
        }
    }
#endif
    // Never extend a cached success by replaying it. A fault invalidates
    // even a probe that began before the failure and finished afterwards.
    if (generation && !plan.cacheHits && (offer.hevc >= 0 || offer.avc >= 0)) {
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(devices.front().adapter->GetParent(IID_PPV_ARGS(&factory))) && factory->IsCurrent()) {
            const std::lock_guard lock(cache.mutex);
            if (generation == cache.generation) {
                cache.factory = std::move(factory);
                cache.primary = primary;
                cache.expires = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                cache.plan = plan;
            }
        }
    }
    return plan;
}

VideoOffer nativeOffer(bool sending)
{
    auto offer = probeNative(sending, {}, false).offer;
    offer.setQualityVersion(false, false); // Non-routed peers only have the Main 4.1 factory.
    return offer;
}
#endif

VideoCodecs videoCapabilities(bool sending)
{
    VideoCodecs codecs;
    if (remoteVideoSupportsVp8(sending))
        codecs |= VideoCodec::Vp8Libvpx;
#ifdef MINIREMOTE_HARDWARE_H264
#ifdef Q_OS_WIN
    if (!sending) {
        // NVDEC alone can advertise both profiles. Only probe the fallback
        // here when necessary. The negotiated High 4.2 factory picks the GPU.
        if (supportsHardwareVideo(false)) {
            codecs |= VideoCodec::H264Hardware;
            if (high51Factory())
                codecs |= VideoCodec::H264High51;
        } else {
            const auto &api = windowsH264Receiver();
            if (auto *decoder = api.openDecoder()) {
                api.closeDecoder(decoder);
                codecs |= VideoCodec::H264Hardware;
            }
        }
        return codecs;
    }
#endif
    if (supportsHardwareVideo(sending)) {
        codecs |= VideoCodec::H264Hardware;
        if (high51Factory() && (!sending || supportsHardwareVideo(true, VideoQualities[GameTier])))
            codecs |= VideoCodec::H264High51;
    }
#if defined(MINIREMOTE_HAS_VPL) || defined(MINIREMOTE_HAS_AMF)
    else if (sending) {
        const auto &api = windowsH264Sender();
        const auto &q = VideoQualities[2];
        if (auto *encoder = api.openEncoder(q.limit.width, q.limit.height, q.fps, q.maxBitrate)) {
            api.closeEncoder(encoder);
            codecs |= VideoCodec::H264Hardware;
        }
    }
#endif
#endif
    return codecs;
}

std::unique_ptr<VideoPeer> createVideoPeer(bool sending, const QHostAddress &local, const QHostAddress &remote,
                                           bool audio, bool input, VideoCodec codec)
{
    if (local.protocol() != QAbstractSocket::IPv4Protocol || remote.protocol() != QAbstractSocket::IPv4Protocol)
        return {};
    const RemoteH264 *backend = nullptr;
#ifdef MINIREMOTE_HARDWARE_H264
    if (isHardwareH264(codec))
        backend = &hardwareVideo();
#ifdef Q_OS_WIN
    if (codec == VideoCodec::H265Main41)
        backend = sending ? &windowsH264Sender(true) : &windowsH264Receiver(true);
    if (codec == VideoCodec::H264Hardware || softwareH264(codec)) {
        if (sending ? softwareEncoder(codec) : softwareDecoder(codec)) {
#ifdef MINIREMOTE_SOFTWARE_H264
            backend = &softwareVideo();
#endif
        } else if (!sending) {
            backend = &windowsH264Receiver();
        } else {
            backend = &windowsH264Sender();
        }
    }
#endif
#endif
    if (!backend && codec != VideoCodec::Vp8Libvpx)
        return {};
    const auto create = codec == VideoCodec::H265Main41 ? hevcFactory()
                      : codec == VideoCodec::H264High51 ? high51Factory() : &remoteVideoCreateV6;
    if (!create)
        return {};
    auto *peer = create(sending, local.toIPv4Address(), remote.toIPv4Address(), audio, input, backend);
    if (!peer)
        return {};
    return std::make_unique<NativeVideoPeer>(peer);
}

#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
std::unique_ptr<VideoPeer> createRouted(bool sending, const QHostAddress &local, const QHostAddress &remote,
                                       const VideoProfile &profile, VideoPath path, bool &deviceMissing)
{
    deviceMissing = false;
    const auto &[codec, audio, input, keyboard, softwareLevel] = profile;
    if (local.protocol() != QAbstractSocket::IPv4Protocol || remote.protocol() != QAbstractSocket::IPv4Protocol)
        return {};
    if (sending ? softwareEncoder(codec) : softwareDecoder(codec)) {
        if (!softwareLevel)
            return createVideoPeer(sending, local, remote, audio, input, codec);
#ifdef MINIREMOTE_SOFTWARE_H264
        if (softwareFactory && path.kind == VideoPath::Software) {
            auto *peer = softwareFactory(sending, local.toIPv4Address(), remote.toIPv4Address(), audio, input,
                                         &softwareVideo(softwareLevel), softwareLevel);
            if (peer)
                return std::make_unique<NativeVideoPeer>(peer);
        }
#endif
        return {};
    }
    const auto create = codec == VideoCodec::H265Main51 ? hevc51Factory : routedFactory;
    const int level = codec == VideoCodec::H265Main61 ? 183 : codec == VideoCodec::H265Main52 ? 156
                    : codec == VideoCodec::H265Main51 ? 153 : codec == VideoCodec::H264High52 ? 52
                    : codec == VideoCodec::H264High51 ? 51 : softwareLevel >= 51 ? softwareLevel : 0;
    const bool requireNewBridge = level == 183 || level == 156 || level == 52;
    if (!create || (requireNewBridge && !highRateFactory) || path.kind == VideoPath::Software ||
        path.hevc != isHevc(codec))
        return {};
    const auto devices = videoAdapters();
    for (const auto &adapter : devices) {
        if (deviceId(adapter) != path.device)
            continue;
        auto context = std::make_shared<AdapterRoute>(AdapterRoute{adapter, path});
        RemoteVideoRoute route{};
        route.api = sending ? windowsH264Sender(path.hevc) : windowsH264Receiver(path.hevc);
        route.hevc = path.hevc;
        route.high51 = highRateAvc(codec) || softwareLevel >= 51;
        route.context = context.get();
        // A texture belongs to the capture device. A different adapter needs CPU staging.
        if (adapter.desc.VendorId != 0x10de || &adapter != &devices.front()) {
            route.api.openTextureEncoder = nullptr;
            route.api.encodeTexture = nullptr;
        }
        route.openEncoder = [](void *p, int w, int h, int fps, uint32_t rate) {
            auto &r = *static_cast<AdapterRoute *>(p);
            return openWindowsEncoder(std::span(&r.adapter, 1), w, h, fps, rate, r.path.hevc);
        };
        route.openDecoder = [](void *p) {
            auto &r = *static_cast<AdapterRoute *>(p);
            return openWindowsDecoder(std::span(&r.adapter, 1), r.path.hevc,
                r.path.kind == VideoPath::Dxva ? DecoderMode::Dxva : DecoderMode::Vendor);
        };
        const auto highRate = route.high51 && avcUhdFactory ? avcUhdFactory : highRateFactory;
        auto *peer = highRate && level
            ? highRate(sending, local.toIPv4Address(), remote.toIPv4Address(), audio, input, &route, level)
            : create(sending, local.toIPv4Address(), remote.toIPv4Address(), audio, input, &route);
        if (peer)
            return std::make_unique<NativeVideoPeer>(peer, std::move(context));
        return {};
    }
    invalidateProbes();
    deviceMissing = true;
    return {};
}
#endif

}

const VideoPeer::Factory nativeVideoFactory{
    videoCapabilities, createVideoPeer,
#ifdef MINIREMOTE_SOFTWARE_H264
    supportsSoftwareH264,
#else
    nullptr,
#endif
#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
    hevcFactory() ? nativeOffer : nullptr,
    routedFactory && codecFailed ? probeNative : nullptr, createRouted, softwareFactory != nullptr
#endif
};

}
