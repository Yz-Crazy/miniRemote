#pragma once

#include <cstddef>
#include <cstdint>

using FillNv12 = bool (*)(void *, uint8_t *, int, uint8_t *, int);
using WriteH264 = bool (*)(void *, const uint8_t *, size_t, bool);
using WriteNv12 = bool (*)(void *, int, int, const uint8_t *, int, const uint8_t *, int);

// The decoder transfers one reference. A surface can outlive both the decoder
// and the peer. texture borrows a D3D11 texture for the given device on
// Windows, or the decoded CVPixelBuffer on macOS (device is ignored). With
// a null Windows device, only decoders offering their own render device
// return a texture. The renderer then uses that texture's owning device.
struct RemoteSurface {
    int width = 0;
    int height = 0;
    void *handle = nullptr;
    void (*release)(void *) = nullptr;
    bool (*read)(void *, void *, WriteNv12) = nullptr;
    void *(*texture)(void *, void *device) = nullptr;
};

struct RemoteH264 {
    void *(*openEncoder)(int width, int height, int fps, uint32_t bitrate);
    void (*closeEncoder)(void *);
    bool (*encode)(void *, int fps, uint32_t bitrate, bool keyFrame, void *, FillNv12, WriteH264);
    void *(*openDecoder)();
    void (*closeDecoder)(void *);
    // Success with an empty output means the decoded frame missed a free display slot.
    bool (*decode)(void *, const uint8_t *, size_t, RemoteSurface *);
    // Both entry points borrow a D3D11 BGRA texture for the duration of the call.
    void *(*openTextureEncoder)(void *, int width, int height, int fps, uint32_t bitrate) = nullptr;
    bool (*encodeTexture)(void *, void *, int fps, uint32_t bitrate, bool keyFrame, void *, WriteH264) = nullptr;
};

// Optional routed factory. The application owns context through remoteVideoDestroy.
// Open callbacks must return handles compatible with api's encode/decode and close.
struct RemoteVideoRoute {
    RemoteH264 api;
    void *context;
    void *(*openEncoder)(void *, int, int, int, uint32_t);
    void *(*openDecoder)(void *);
    bool hevc;
    bool high51;
};

inline constexpr size_t MaxH264FrameBytes = 4 * 1024 * 1024;

inline bool validVideoSize(int width, int height, bool extended)
{
    return width >= 2 && height >= 2 && width <= (extended ? 3840 : 1920) &&
           height <= (extended ? 2160 : 1080) && !(width % 2) && !(height % 2);
}

// Use the negotiated AVC levels only. Progressive pictures occupy whole
// 16x16 macroblocks, including the cropped last row of a 1080p frame.
inline int avcLevelIdc(int width, int height, int fps)
{
    if (!validVideoSize(width, height, true) || fps < 1 || fps > 144)
        return 0;
    if (width <= 1920 && height <= 1080 && fps <= 60)
        return 42;
    const int blocks = ((width + 15) / 16) * ((height + 15) / 16);
    const int rate = blocks * fps;
    return rate <= 983040 ? 51 : rate <= 2073600 ? 52 : 0;
}

inline bool validH264Size(int width, int height)
{
    return validVideoSize(width, height, false);
}
