#pragma once

#include "core/InputStream.h"
#include "media/AudioFrames.h"
#include "media/CaptureFrame.h"
#include "media/PreviewFrame.h"
#include "api/VideoQuality.h"
#include "core/Protocol.h"
#include "webrtc-m0/VideoStats.h"

#include <QHostAddress>
#include <QImage>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace remote {

// Local only. Never send Windows device identifiers to the other endpoint.
struct VideoPath {
    std::uint64_t device = 0;
    enum Kind { Vendor, Dxva, Software } kind = Vendor;
    bool hevc = false;
    bool high51 = false;
    bool operator==(const VideoPath &) const = default;
};

struct NativePlan {
    VideoOffer offer;
    VideoPath avc;
    VideoPath hevc;
    int cacheHits = 0;

    VideoPath path(VideoCodec codec, bool sending, int softwareLevel = 0) const
    {
        if (sending ? softwareEncoder(codec) : softwareDecoder(codec))
            return {0, VideoPath::Software};
        auto selected = isHevc(codec) ? hevc : avc;
        selected.high51 = highRateAvc(codec) || softwareLevel >= 51;
        return selected;
    }
};

class VideoPeer {
public:
    enum class State { Negotiating, Ready, Failed, CodecFailed };
    struct Factory {
        VideoCodecs (*capabilities)(bool sending) = nullptr;
        std::unique_ptr<VideoPeer> (*create)(bool sending, const QHostAddress &local, const QHostAddress &remote,
                                             bool audio, bool input, VideoCodec codec) = nullptr;
        // Optional direction-specific probe for the signed 720p30 fallback.
        bool (*h264Fallback)(bool sending) = nullptr;
        // Available only with the optional HEVC factory. Older DLLs keep v1/v2.
        // Probes run on a worker and may outlive the originating connection.
        std::function<VideoOffer(bool sending)> nativeOffer;
        std::function<NativePlan(bool sending, std::span<const VideoPath> excluded, bool allowCache)> probe;
        std::unique_ptr<VideoPeer> (*createRouted)(bool sending, const QHostAddress &local, const QHostAddress &remote,
                                                   const VideoProfile &profile, VideoPath path,
                                                   bool &deviceMissing) = nullptr;
        bool softwareQuality = false;
        bool canRecover() const { return nativeOffer && probe && createRouted; }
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
