#pragma once

#include <cstddef>
#include <cstdint>

using FillNv12 = bool (*)(void *, uint8_t *, int, uint8_t *, int);
using WriteH264 = bool (*)(void *, const uint8_t *, size_t, bool);
using WriteNv12 = bool (*)(void *, int, int, const uint8_t *, int, const uint8_t *, int);

struct RemoteH264 {
    void *(*openEncoder)(int width, int height, int fps, uint32_t bitrate);
    void (*closeEncoder)(void *);
    bool (*encode)(void *, int fps, uint32_t bitrate, bool keyFrame, void *, FillNv12, WriteH264);
    void *(*openDecoder)();
    void (*closeDecoder)(void *);
    bool (*decode)(void *, const uint8_t *, size_t, void *, WriteNv12);
};

inline constexpr size_t MaxH264FrameBytes = 4 * 1024 * 1024;

inline bool validH264Size(int width, int height)
{
    return width >= 2 && height >= 2 && width <= 1920 && height <= 1080 && !(width % 2) && !(height % 2);
}
