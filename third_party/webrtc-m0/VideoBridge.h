#pragma once

#include "VideoStats.h"

#include <array>
#include <cstdint>

#if !defined(_WIN32)
#define MINIREMOTE_VIDEO_API __attribute__((visibility("default")))
#elif defined(MINIREMOTE_M0_RTC_EXPORTS)
#define MINIREMOTE_VIDEO_API __declspec(dllexport)
#else
#define MINIREMOTE_VIDEO_API __declspec(dllimport)
#endif

struct RemoteVideo;
// Called from a WebRTC thread. Only enqueue work. The context must remain
// alive until remoteVideoDestroy returns.
using RemoteVideoWakeup = void (*)(void *);
struct RemoteH264;
struct RemoteVideoRoute;
struct RemoteTexture {
    int width; // Target encoder dimensions, after scaling.
    int height;
    void *bgra;
    void *handle;
    void (*release)(void *);
    void (*complete)(void *, const char *failure);
};
struct RemoteInputPacket {
    bool motion;
    std::array<uint8_t, 48> bytes;
};
// Release the frame after the last use of the borrowed texture. readArgb
// writes width * height * 4 bytes into a tightly packed destination.
struct RemoteFrame {
    int width;
    int height;
    void *handle;
    void (*release)(void *);
    bool (*readArgb)(void *, uint8_t *);
    void *(*texture)(void *, void *device);
};

extern "C" {
MINIREMOTE_VIDEO_API bool remoteVideoSupportsVp8(bool sending);
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateV6(bool sending, uint32_t localIp, uint32_t peerIp, bool audio,
                                                      bool input, const RemoteH264 *hardware);
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateHigh51(bool sending, uint32_t localIp, uint32_t peerIp, bool audio,
                                                         bool input, const RemoteH264 *hardware);
// Optional Windows export. HEVC Main, Main tier, level 4.1, single RTP stream.
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateHevcV1(bool sending, uint32_t localIp, uint32_t peerIp, bool audio,
                                                         bool input, const RemoteH264 *hardware);
// Optional Windows extensions for per-peer adapter selection and failure classification.
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateRoutedV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                                          bool audio, bool input, const RemoteVideoRoute *route);
// Same route ABI, explicitly opt into HEVC Main 5.1 on both peers.
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateHevc51V1(bool sending, uint32_t localIp, uint32_t peerIp,
                                                           bool audio, bool input, const RemoteVideoRoute *route);
// Optional Windows route for 90/144 fps and higher negotiated SDP levels.
// levelIdc is AVC 51/52 or HEVC 153/156/183. Route ABI remains unchanged.
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateHighRateV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                                            bool audio, bool input, const RemoteVideoRoute *route,
                                                            int levelIdc);
// Optional High 5.1/5.2 AVC route with dimensions up to 3840x2160.
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateAvcUhdV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                                          bool audio, bool input, const RemoteVideoRoute *route,
                                                          int levelIdc);
// OpenH264 sends at the configured 30/60 fps. FFmpeg receives at sender cadence.
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateSoftwareV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                                              bool audio, bool input, const RemoteH264 *api,
                                                              int levelIdc);
MINIREMOTE_VIDEO_API bool remoteVideoCodecFailed(const RemoteVideo *video);
MINIREMOTE_VIDEO_API bool remoteInputSend(RemoteVideo *video, const RemoteInputPacket *packet);
MINIREMOTE_VIDEO_API bool remoteInputRead(RemoteVideo *video, RemoteInputPacket *packet);
MINIREMOTE_VIDEO_API void remoteVideoSetWakeup(RemoteVideo *video, RemoteVideoWakeup wakeup, void *context);
// If busy, enqueue one wakeup when the hardware encoder finishes. Same lifetime as remoteVideoSetWakeup.
MINIREMOTE_VIDEO_API bool remoteVideoCanSubmit(RemoteVideo *video, RemoteVideoWakeup wakeup, void *context);
MINIREMOTE_VIDEO_API bool remoteAudioSend(RemoteVideo *video, const int16_t *samples, int count);
MINIREMOTE_VIDEO_API bool remoteAudioRead(RemoteVideo *video, int16_t *samples, int count);
MINIREMOTE_VIDEO_API void remoteVideoDestroy(RemoteVideo *video);
MINIREMOTE_VIDEO_API int remoteVideoPoll(RemoteVideo *video, const char **description);
MINIREMOTE_VIDEO_API bool remoteVideoSetQuality(RemoteVideo *video, int fps, int maxBitrate);
MINIREMOTE_VIDEO_API bool remoteVideoStatsV3(RemoteVideo *video, RemoteVideoStats *stats);
MINIREMOTE_VIDEO_API bool remoteVideoDescribe(RemoteVideo *video, const char *sdp);
// On success the bridge owns one lease, including when WebRTC drops the frame.
// complete runs on the encoder thread only for attempted encodes.
MINIREMOTE_VIDEO_API bool remoteVideoSendTexture(RemoteVideo *video, const RemoteTexture *texture);
MINIREMOTE_VIDEO_API bool remoteVideoSend(RemoteVideo *video, const uint8_t *pixels, int width, int height, int stride);
MINIREMOTE_VIDEO_API bool remoteVideoTakeFrame(RemoteVideo *video, RemoteFrame *out);
}
