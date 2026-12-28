#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

#include <span>

namespace remote {

// Opened handles are owned by the corresponding sender/receiver API below.
// AVC High 4.2 and HEVC Main use the preferred adapter first. AVC High 5.1/5.2 stays on NVIDIA.
void *openWindowsEncoder(std::span<const VideoAdapter> adapters, int w, int h, int fps, uint32_t rate, bool hevc = false);
enum class DecoderMode { Auto, Vendor, Dxva };
// When probing NVIDIA AVC, return the sizes allowed by CUVID in the optional mask.
void *openWindowsDecoder(std::span<const VideoAdapter> adapters, bool hevc = false,
                         DecoderMode mode = DecoderMode::Auto, int *nvdecAvcTiers = nullptr);
const RemoteH264 &windowsH264Sender(bool hevc = false);
const RemoteH264 &windowsH264Receiver(bool hevc = false);

} // namespace remote
