#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

namespace remote {

// The direct adapter entry point lets the hardware test exercise every GPU.
void *openDxvaDecoder(const VideoAdapter &adapter, bool verify = false);
const RemoteH264 &dxvaVideo();

} // namespace remote
