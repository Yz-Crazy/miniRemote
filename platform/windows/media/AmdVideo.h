#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

namespace remote {

bool validAmfPacket(const uint8_t *data, size_t size, bool key);
void *openAmdDecoder(const VideoAdapter &adapter);
void *openAmdEncoder(const VideoAdapter &adapter, int width, int height, int fps, uint32_t bitrate);
const RemoteH264 &amdVideo();

} // namespace remote
