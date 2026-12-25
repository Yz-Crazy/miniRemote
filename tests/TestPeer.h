#pragma once

#include "rtc/VideoPeer.h"

#include <deque>
#include <mutex>
#include <utility>

namespace remote::test {

class TestPeer final : public VideoPeer {
public:
    explicit TestPeer(bool sender, VideoCodec selected) : sending(sender), codec(selected) {}
    ~TestPeer() override
    {
        (sending ? inputReady : frameReady) = {};
        latest = {};
        packets.clear();
    }

    State poll(QByteArray &description) override
    {
        if (!sent && (sending || received)) {
            description = QByteArray(6000, sending ? 'o' : 'a') + QByteArray::number(int(codec));
            sent = true;
        }
        return received && sent ? State::Ready : State::Negotiating;
    }

    bool setRemoteDescription(const QByteArray &description) override
    {
        received = description == QByteArray(6000, sending ? 'a' : 'o') + QByteArray::number(int(codec));
        return received;
    }

    bool configure(const VideoQuality &quality) override
    {
        return sending && received && (!rejectHighFps || quality.fps == 30);
    }

    bool submit(const QImage &frame) override
    {
        if (!sending || !received)
            return false;
        latest = frame;
        if (frameReady)
            frameReady();
        return true;
    }

    void setWakeup(std::function<void()> ready) override
    {
        (sending ? inputReady : frameReady) = std::move(ready);
    }

    PreviewFrame takeFrame() override { return {std::exchange(latest, QImage{}), {}}; }

    bool sendAudio(const AudioFrames::Block &block) override
    {
        const std::lock_guard lock(audioMutex);
        if (!sending || !audioEnabled)
            return false;
        latestAudio = block;
        return true;
    }

    bool readAudio(AudioFrames::Block &block) override
    {
        const std::lock_guard lock(audioMutex);
        if (sending || !audioEnabled)
            return false;
        block = latestAudio;
        return true;
    }

    bool sendInput(const InputPacket &packet) override
    {
        if (sending || !inputEnabled || !received || failInput)
            return false;
        packets.push_back(packet);
        if (inputReady)
            inputReady();
        return true;
    }

    bool readInput(InputPacket &packet) override
    {
        if (!sending || !inputEnabled || packets.empty())
            return false;
        packet = packets.front();
        packets.pop_front();
        return true;
    }

    static VideoCodecs capabilities(bool sending) { return sending ? encoders : decoders; }

    static std::unique_ptr<VideoPeer> create(bool sending, const QHostAddress &local, const QHostAddress &peer,
                                              bool audio, bool input, VideoCodec codec)
    {
        if (!local.isLoopback() || !peer.isLoopback() || codec == VideoCodec::None ||
            !capabilities(sending).testFlag(codec))
            return {};
        auto result = std::make_unique<TestPeer>(sending, codec);
        result->audioEnabled = audio;
        result->inputEnabled = input;
        if (sending) {
            const std::lock_guard lock(audioMutex);
            latestAudio = {};
        }
        return result;
    }

    inline static constexpr Factory factory{capabilities, create};
    inline static VideoCodecs encoders = VideoCodec::Vp8Libvpx;
    inline static VideoCodecs decoders = VideoCodec::Vp8Libvpx;
    inline static QImage latest;
    inline static bool failInput = false;
    inline static bool rejectHighFps = false;

private:
    const bool sending;
    const VideoCodec codec;
    bool audioEnabled = false;
    bool inputEnabled = false;
    inline static std::deque<InputPacket> packets;
    inline static std::function<void()> inputReady;
    inline static std::function<void()> frameReady;
    inline static std::mutex audioMutex;
    inline static AudioFrames::Block latestAudio{};
    bool received = false;
    bool sent = false;
};

}
