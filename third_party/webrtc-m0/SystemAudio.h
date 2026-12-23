#pragma once

#include "modules/audio_device/include/audio_device_default.h"

#include <cstdint>
#include <mutex>
#include <optional>

namespace miniremote {

class SystemAudio : public webrtc::webrtc_impl::AudioDeviceModuleDefault<webrtc::AudioDeviceModule> {
public:
    int32_t RegisterAudioCallback(webrtc::AudioTransport *callback) override
    {
        const std::lock_guard lock(mutex);
        transport = callback;
        return 0;
    }

    int32_t StartRecording() override { return setActive(recording, true); }
    int32_t StopRecording() override { return setActive(recording, false); }
    int32_t StartPlayout() override { return setActive(playing, true); }
    int32_t StopPlayout() override { return setActive(playing, false); }
    bool Recording() const override
    {
        const std::lock_guard lock(mutex);
        return recording;
    }
    bool Playing() const override
    {
        const std::lock_guard lock(mutex);
        return playing;
    }

    bool send(const int16_t *samples, int count)
    {
        const std::lock_guard lock(mutex);
        if (!transport || !recording || !samples || count != frames * channels)
            return false;
        uint32_t level = 0;
        return transport->RecordedDataIsAvailable(samples, frames, bytesPerFrame, channels,
            sampleRate, 0, 0, 0, false, level, std::nullopt) == 0;
    }

    bool read(int16_t *samples, int count)
    {
        const std::lock_guard lock(mutex);
        if (!transport || !samples || count != frames * channels || !playing)
            return false;
        size_t written = 0;
        int64_t elapsed = 0;
        int64_t ntp = 0;
        return transport->NeedMorePlayData(frames, bytesPerFrame, channels, sampleRate, samples, written,
                                           &elapsed, &ntp) == 0 && written == frames * channels;
    }

private:
    static constexpr int sampleRate = 48000;
    static constexpr int frames = sampleRate / 100;
    static constexpr int channels = 2;
    static constexpr int bytesPerFrame = channels * sizeof(int16_t);

    int32_t setActive(bool &active, bool enabled)
    {
        const std::lock_guard lock(mutex);
        active = enabled;
        return 0;
    }

    mutable std::mutex mutex;
    webrtc::AudioTransport *transport = nullptr;
    bool recording = false;
    bool playing = false;
};

}
