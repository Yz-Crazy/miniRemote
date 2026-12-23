#pragma once

#include <cstdint>

#if !defined(_WIN32)
#define MINIREMOTE_VIDEO_API __attribute__((visibility("default")))
#elif defined(MINIREMOTE_M0_RTC_EXPORTS)
#define MINIREMOTE_VIDEO_API __declspec(dllexport)
#else
#define MINIREMOTE_VIDEO_API __declspec(dllimport)
#endif

struct RemoteVideo;
using VideoPixels = uint8_t *(*)(void *context, int width, int height);

extern "C" {
MINIREMOTE_VIDEO_API RemoteVideo *remoteVideoCreateV2(bool sending, uint32_t localIp, uint32_t peerIp, bool audio);
MINIREMOTE_VIDEO_API bool remoteAudioSend(RemoteVideo *video, const int16_t *samples, int count);
MINIREMOTE_VIDEO_API bool remoteAudioRead(RemoteVideo *video, int16_t *samples, int count);
MINIREMOTE_VIDEO_API void remoteVideoDestroy(RemoteVideo *video);
MINIREMOTE_VIDEO_API int remoteVideoPoll(RemoteVideo *video, const char **description);
MINIREMOTE_VIDEO_API bool remoteVideoDescribe(RemoteVideo *video, const char *sdp);
MINIREMOTE_VIDEO_API bool remoteVideoSend(RemoteVideo *video, const uint8_t *pixels, int width, int height, int stride);
MINIREMOTE_VIDEO_API void remoteVideoRead(RemoteVideo *video, VideoPixels allocate, void *context);
}
