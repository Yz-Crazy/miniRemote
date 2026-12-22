#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace remote {

class AudioFrames final
{
public:
    static constexpr int sampleRate = 48000;
    static constexpr int channels = 2;
    static constexpr int framesPerBlock = sampleRate / 100;
    using Block = std::array<std::int16_t, framesPerBlock * channels>;

    template<typename Sink>
    bool append(std::span<const std::int16_t> samples, std::size_t frames, bool silent,
                bool discontinuity, Sink &&consume)
    {
        if (!silent && (samples.size() % channels || samples.size() / channels != frames))
            return false;
        if (discontinuity)
            filled_ = 0;
        while (frames) {
            const auto count = std::min(frames, framesPerBlock - filled_);
            auto output = block_.begin() + filled_ * channels;
            if (silent) {
                std::fill_n(output, count * channels, 0);
            } else {
                std::copy_n(samples.begin(), count * channels, output);
                samples = samples.subspan(count * channels);
            }
            frames -= count;
            filled_ += count;
            if (filled_ == framesPerBlock) {
                filled_ = 0;
                consume(block_);
            }
        }
        return true;
    }

private:
    Block block_{};
    std::size_t filled_ = 0;
};

}
