#pragma once

#include "Connection.h"
#include "InputEvent.h"
#include "SessionDetails.h"
#include "SessionState.h"
#include "SessionStats.h"
#include "VideoFrame.h"

namespace remote {

/** Call from the session owner's event loop. Connection progress is asynchronous.
 *  Only retained video frames may be passed directly to the render thread.
 */
class SessionApi {
public:
    virtual ~SessionApi() = default;
    virtual void connectTo(const ConnectionRequest &request) = 0;
    virtual void disconnectPeer() = 0;
    virtual void grantControl(const ControlGrant &grant) = 0;
    virtual void setControlAllowed(bool allowed) = 0;
    virtual bool sendInput(const InputEvent &event) = 0;
    virtual bool requestQuality(int index) = 0;
    virtual SessionSnapshot snapshot() const = 0;
    virtual SessionDetails details() const = 0;
    virtual SessionStats stats() const = 0;
    virtual VideoFrame videoFrame() const = 0;
};

} // namespace remote
