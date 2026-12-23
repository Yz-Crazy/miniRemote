#pragma once

#include "media/AudioFrames.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace remote::test {

class AudioTone final
{
public:
    static constexpr int blocksPerSecond = AudioFrames::sampleRate / AudioFrames::framesPerBlock;

    static AudioFrames::Block generate(int index)
    {
        AudioFrames::Block block{};
        const int position = index % blocksPerSecond;
        if (position % 50 >= 40)
            return block;
        const int frequency = position < 50 ? firstHz : secondHz;
        for (int frame = 0; frame < AudioFrames::framesPerBlock; ++frame) {
            const auto sample = static_cast<std::int16_t>(std::lround(1024 * std::sin(phase(frequency, frame))));
            block[2 * frame] = sample;
            block[2 * frame + 1] = sample;
        }
        return block;
    }

    void resetSequence()
    {
        firstRun_ = secondRun_ = 0;
        waitingForSecond_ = false;
    }

    void observe(const AudioFrames::Block &block)
    {
        if (matches(block, firstHz)) {
            ++firstBlocks;
            ++firstRun_;
            secondRun_ = 0;
            if (firstRun_ >= 5)
                waitingForSecond_ = true;
        } else if (matches(block, secondHz)) {
            ++secondBlocks;
            ++secondRun_;
            firstRun_ = 0;
            if (waitingForSecond_ && secondRun_ >= 5) {
                ++pairs;
                waitingForSecond_ = false;
            }
        } else {
            firstRun_ = secondRun_ = 0;
        }
    }

    int firstBlocks = 0;
    int secondBlocks = 0;
    int pairs = 0;

private:
    static constexpr int firstHz = 600;
    static constexpr int secondHz = 1000;

    static double phase(int frequency, int frame)
    {
        return 2 * std::numbers::pi * frequency * frame / AudioFrames::sampleRate;
    }

    static bool matches(const AudioFrames::Block &block, int frequency)
    {
        double cosine = 0;
        double sine = 0;
        double energy = 0;
        for (int frame = 0; frame < AudioFrames::framesPerBlock; ++frame) {
            const double sample = (block[2 * frame] + block[2 * frame + 1]) * 0.5;
            const double angle = phase(frequency, frame);
            cosine += sample * std::cos(angle);
            sine += sample * std::sin(angle);
            energy += sample * sample;
        }
        constexpr int count = AudioFrames::framesPerBlock;
        return energy >= 16 * 16 * count && 2 * (cosine * cosine + sine * sine) >= 0.8 * count * energy;
    }

    int firstRun_ = 0;
    int secondRun_ = 0;
    bool waitingForSecond_ = false;
};

struct AudioMeasurement {
    AudioTone tone;
    int blocks = 0;
    int peak = 0;
    int firstGapBlock = 0;

    void observe(const AudioFrames::Block &block, bool discontinuity, bool checkTone)
    {
        ++blocks;
        if (discontinuity) {
            if (!firstGapBlock)
                firstGapBlock = blocks;
            tone.resetSequence();
        }
        if (checkTone)
            tone.observe(block);
        for (const auto sample : block)
            peak = std::max(peak, std::abs(int(sample)));
    }

    bool matchesExpectedPairs(int expected) const
    {
        return expected == 0 || tone.pairs == expected;
    }
};

}
