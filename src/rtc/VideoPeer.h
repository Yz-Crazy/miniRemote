#pragma once

#include "core/InputStream.h"
#include "media/AudioFrames.h"
#include "media/CaptureFrame.h"
#include "media/PreviewFrame.h"
#include "api/VideoQuality.h"
#include "rtc/VideoCodec.h"
#include "webrtc-m0/VideoStats.h"

#include <QHostAddress>
#include <QImage>
#include <functional>
#include <memory>
#include <optional>

namespace remote {

class VideoPeer {
public:
    enum class State { Negotiating, Ready, Failed };
    struct Factory {
        VideoCodecs (*capabilities)(bool sending) = nullptr;
        std::unique_ptr<VideoPeer> (*create)(bool sending, const QHostAddress &local, const QHostAddress &remote,
                                             bool audio, bool input, VideoCodec codec) = nullptr;
        // Optional direction-specific probe for the signed 720p30 fallback.
        bool (*h264Fallback)(bool sending) = nullptr;
        // Available only with the optional HEVC factory. Older DLLs keep v1/v2.
        VideoOffer (*nativeOffer)(bool sending) = nullptr;
    };

    virtual ~VideoPeer() = default;
    virtual State poll(QByteArray &localDescription) = 0;
    virtual bool setRemoteDescription(const QByteArray &description) = 0;
    virtual bool configure(const VideoQuality &quality) = 0;
    // False leaves the latest capture in the producer slot until the next wakeup.
    virtual bool canSubmit() = 0;
    virtual bool submit(const QImage &image) = 0;
    virtual bool submitTexture(const CaptureFrame &frame) = 0;
    virtual void setWakeup(std::function<void()> ready, std::function<void()> resumeCapture) = 0;
    virtual PreviewFrame takeFrame() = 0;
    virtual std::optional<RemoteVideoStats> sampleStats() { return {}; }
    virtual bool sendAudio(const AudioFrames::Block &block) = 0;
    virtual bool readAudio(AudioFrames::Block &block) = 0;
    virtual bool sendInput(const InputPacket &packet) = 0;
    virtual bool readInput(InputPacket &packet) = 0;
};

extern const VideoPeer::Factory nativeVideoFactory;

}
