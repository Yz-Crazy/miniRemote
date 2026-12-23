#include "VideoPeer.h"

#include "VideoBridge.h"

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

    bool submit(const QImage &image) override
    {
        constexpr QSize limit(1280, 720);
        auto frame = image;
        if (frame.width() > limit.width() || frame.height() > limit.height())
            frame = image.scaled(limit, Qt::KeepAspectRatio, Qt::FastTransformation);
        frame = frame.convertToFormat(QImage::Format_RGB32);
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

    bool sendAudio(const AudioFrames::Block &block) override
    {
        return remoteAudioSend(peer_, block.data(), int(block.size()));
    }

    bool readAudio(AudioFrames::Block &block) override
    {
        return remoteAudioRead(peer_, block.data(), int(block.size()));
    }

private:
    RemoteVideo *peer_;
};

}

std::unique_ptr<VideoPeer> createVideoPeer(bool sending, const QHostAddress &local, const QHostAddress &remote, bool audio)
{
    if (local.protocol() != QAbstractSocket::IPv4Protocol || remote.protocol() != QAbstractSocket::IPv4Protocol)
        return {};
    auto *peer = remoteVideoCreateV2(sending, local.toIPv4Address(), remote.toIPv4Address(), audio);
    if (!peer)
        return {};
    return std::make_unique<NativeVideoPeer>(peer);
}

}
