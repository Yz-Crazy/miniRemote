#pragma once

#include "webrtc-m0/HardwareH264.h"

namespace remote {

// Probe each direction independently. The decoder also needs an RGBA display device.
bool supportsSoftwareH264(bool sending);
const RemoteH264 &softwareVideo();

} // namespace remote
