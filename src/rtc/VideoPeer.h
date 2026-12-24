#pragma once

#include "input/InputStream.h"
#include "media/AudioFrames.h"
#include "media/VideoQuality.h"
#include "webrtc-m0/VideoStats.h"

#include <QHostAddress>
#include <QImage>
#include <memory>
#include <optional>

namespace remote {

class VideoPeer {
public:
    enum class State { Negotiating, Ready, Failed };
    using Factory = std::unique_ptr<VideoPeer> (*)(bool sending, const QHostAddress &local,
                                                   const QHostAddress &remote, bool audio, bool input);

    virtual ~VideoPeer() = default;
    virtual State poll(QByteArray &localDescription) = 0;
    virtual bool setRemoteDescription(const QByteArray &description) = 0;
    virtual bool configure(const VideoQuality &quality) = 0;
    virtual bool submit(const QImage &image) = 0;
    virtual QImage takeFrame() = 0;
    virtual std::optional<RemoteVideoStats> sampleStats() { return {}; }
    virtual bool sendAudio(const AudioFrames::Block &block) = 0;
    virtual bool readAudio(AudioFrames::Block &block) = 0;
    virtual bool sendInput(const InputPacket &packet) = 0;
    virtual bool readInput(InputPacket &packet) = 0;
};

std::unique_ptr<VideoPeer> createVideoPeer(bool sending, const QHostAddress &local, const QHostAddress &remote,
                                           bool audio, bool input);

}
