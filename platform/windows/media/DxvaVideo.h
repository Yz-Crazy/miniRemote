#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

namespace remote {

// The direct adapter entry point lets the hardware test exercise every GPU.
void *openDxvaDecoder(const VideoAdapter &adapter);
const RemoteH264 &dxvaVideo();
// v1 High 4.2 receive path. High 5.1 stays on the tested NVDEC path.
const RemoteH264 &windowsH264Receiver();

} // namespace remote
