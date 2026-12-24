#include "VideoPeer.h"

#include "VideoBridge.h"
#include "media/HardwareVideo.h"

#include <cstring>

namespace remote {
namespace {

class NativeVideoPeer final : public VideoPeer {
public:
    explicit NativeVideoPeer(RemoteVideo *peer) : peer_(peer) {}
    ~NativeVideoPeer() override { remoteVideoDestroy(peer_); }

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

    QImage takeFrame() override
    {
        QImage frame;
        remoteVideoRead(peer_, [](void *context, int width, int height) -> uint8_t * {
            auto &image = *static_cast<QImage *>(context);
            image = QImage(width, height, QImage::Format_RGB32);
            return image.bits();
        }, &frame);
        return frame;
    }

    std::optional<RemoteVideoStats> sampleStats() override
    {
        RemoteVideoStats sample;
        if (!remoteVideoStatsV2(peer_, &sample))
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
    RemoteVideo *peer_;
};

VideoCodecs videoCapabilities(bool sending)
{
    VideoCodecs codecs;
    if (remoteVideoSupportsVp8(sending))
        codecs |= VideoCodec::Vp8Libvpx;
#ifdef MINIREMOTE_HARDWARE_H264
    if (supportsHardwareVideo(sending))
        codecs |= VideoCodec::H264Hardware;
#endif
    return codecs;
}

std::unique_ptr<VideoPeer> createVideoPeer(bool sending, const QHostAddress &local, const QHostAddress &remote,
                                           bool audio, bool input, VideoCodec codec)
{
    if (local.protocol() != QAbstractSocket::IPv4Protocol || remote.protocol() != QAbstractSocket::IPv4Protocol)
        return {};
    const RemoteH264 *hardware = nullptr;
#ifdef MINIREMOTE_HARDWARE_H264
    if (codec == VideoCodec::H264Hardware)
        hardware = &hardwareVideo();
#endif
    if (!hardware && codec != VideoCodec::Vp8Libvpx)
        return {};
    auto *peer = remoteVideoCreateV4(sending, local.toIPv4Address(), remote.toIPv4Address(), audio, input, hardware);
    if (!peer)
        return {};
    return std::make_unique<NativeVideoPeer>(peer);
}

}

const VideoPeer::Factory nativeVideoFactory{videoCapabilities, createVideoPeer};

}
