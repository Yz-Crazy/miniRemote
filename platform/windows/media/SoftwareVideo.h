#pragma once

#include "webrtc-m0/HardwareH264.h"

namespace remote {

// Probe each direction independently. The decoder also needs an RGBA display device.
bool supportsSoftwareH264(bool sending);
// Sender bits are exact quality IDs. Receiver bits identify sizes by their 30 fps ID.
int probeSoftwareTiers(bool sending);
const RemoteH264 &softwareVideo(int level = 0);

} // namespace remote
