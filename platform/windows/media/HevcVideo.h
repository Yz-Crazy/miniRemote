#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

namespace remote {

// The callback layout is shared with AVC. Only pass these backends to the
// HEVC-specific RTC entry point, never to a V6 or High 5.1 peer.
const RemoteH264 &nvidiaHevc();
void *openNvencHevc(const VideoAdapter &, int, int, int, uint32_t);
void *openNvdecHevc(const VideoAdapter &);

#ifdef MINIREMOTE_HAS_VPL
void *openIntelHevcDecoder(const VideoAdapter &);
void *openIntelHevcEncoder(const VideoAdapter &, int, int, int, uint32_t);
#endif

#ifdef MINIREMOTE_HAS_AMF
void *openAmdHevcDecoder(const VideoAdapter &);
void *openAmdHevcEncoder(const VideoAdapter &, int, int, int, uint32_t);
#endif
void *openDxvaHevcDecoder(const VideoAdapter &);

} // namespace remote
