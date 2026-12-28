#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

#include <span>

namespace remote {

// Opened handles are owned by the corresponding sender/receiver API below.
// High 4.2 uses the preferred adapter first. High 5.1 stays on NVIDIA.
void *openWindowsEncoder(std::span<const VideoAdapter> adapters, int w, int h, int fps, uint32_t rate);
void *openWindowsDecoder(std::span<const VideoAdapter> adapters);
const RemoteH264 &windowsH264Sender();
const RemoteH264 &windowsH264Receiver();

} // namespace remote
