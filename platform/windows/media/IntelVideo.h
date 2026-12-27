#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

namespace remote {

void *openIntelDecoder(const VideoAdapter &adapter);
void *openIntelEncoder(const VideoAdapter &adapter, int width, int height, int fps, uint32_t bitrate);
const RemoteH264 &intelVideo();
const RemoteH264 &windowsH264Sender();

} // namespace remote
