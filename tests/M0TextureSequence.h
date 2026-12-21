#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace remote::m0 {

constexpr int fixtureFps = 120;
constexpr int replayFrameCount = 120;
constexpr int textureCount = 3;
constexpr int markerCells = 36;

constexpr bool whiteCell(int frameId, int cell)
{
    const int pair = cell / 2;
    const bool bit = pair == markerCells / 2 - 1 || (pair > 0 && pair <= 16 && ((frameId >> (16 - pair)) & 1));
    return bit != bool(cell % 2);
}

struct TextureSequence {
    struct Swap {
        int frameId;
        std::int64_t ticks;
    };

    TextureSequence(std::int64_t frequency, int seconds, int fps = fixtureFps)
        : ticksPerSecond(frequency), durationTicks(seconds * frequency), targetFps(fps)
    {
        swaps.reserve(seconds * targetFps);
    }

    int frameAt(std::int64_t elapsed) const
    {
        if (elapsed < 0 || elapsed >= durationTicks)
            return -1;
        return static_cast<int>(elapsed * targetFps / ticksPerSecond);
    }

    template <typename Ready>
    int availableTexture(Ready ready) const
    {
        for (int step = 1; step <= textureCount; ++step) {
            const int index = (currentTexture + step) % textureCount;
            if (index != currentTexture && (!retired[index] || ready(index)))
                return index;
        }
        return -1;
    }

    void select(int index, int frameId)
    {
        if (currentTexture >= 0)
            retired[currentTexture] = true;
        if (retired[index])
            ++reuses;
        currentTexture = index;
        currentFrame = frameId;
    }

    void recordSwap(std::int64_t ticks, std::int64_t start)
    {
        if (currentFrame < 0 || (!swaps.empty() && currentFrame <= swaps.back().frameId))
            return;
        swaps.push_back({currentFrame, ticks});
        if (ticks - start < durationTicks)
            ++inWindowSwaps;
    }

    const std::int64_t ticksPerSecond;
    const std::int64_t durationTicks;
    const int targetFps;
    int currentTexture = -1;
    int currentFrame = -1;
    int reuses = 0;
    int inWindowSwaps = 0;
    std::array<bool, textureCount> retired{};
    std::vector<Swap> swaps;
};

}
