#include "VideoPeer.h"

#include "VideoBridge.h"
#include "media/HardwareVideo.h"

#include <cstring>
#include <utility>
#if defined(Q_OS_WIN) && defined(MINIREMOTE_HARDWARE_H264)
#include "windows/media/DxvaVideo.h"
#ifdef MINIREMOTE_SOFTWARE_H264
#include "windows/media/SoftwareVideo.h"
#endif
#ifdef MINIREMOTE_HAS_VPL
#include "windows/media/IntelVideo.h"
#endif
#endif

namespace remote {
namespace {

class NativeVideoPeer final : public VideoPeer {
public:
    explicit NativeVideoPeer(RemoteVideo *peer) : peer_(peer) {}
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
#ifdef MINIREMOTE_HAS_VPL
    else if (sending) {
        const auto &api = intelVideo();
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
    if (codec == VideoCodec::H264Hardware || softwareH264(codec)) {
        if (sending ? softwareEncoder(codec) : softwareDecoder(codec)) {
#ifdef MINIREMOTE_SOFTWARE_H264
            backend = &softwareVideo();
#endif
        } else if (!sending) {
            backend = &windowsH264Receiver();
        } else {
#ifdef MINIREMOTE_HAS_VPL
            backend = &windowsH264Sender();
#else
            backend = &hardwareVideo();
#endif
        }
    }
#endif
#endif
    if (!backend && codec != VideoCodec::Vp8Libvpx)
        return {};
    const auto create = codec == VideoCodec::H264High51 ? high51Factory() : &remoteVideoCreateV6;
    if (!create)
        return {};
    auto *peer = create(sending, local.toIPv4Address(), remote.toIPv4Address(), audio, input, backend);
    if (!peer)
        return {};
    return std::make_unique<NativeVideoPeer>(peer);
}

}

const VideoPeer::Factory nativeVideoFactory{
    videoCapabilities, createVideoPeer,
#ifdef MINIREMOTE_SOFTWARE_H264
    supportsSoftwareH264
#endif
};

}
