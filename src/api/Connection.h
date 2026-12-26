#pragma once

#include <string>

namespace remote {

/** Credentials supplied by a viewer when starting a connection attempt. */
struct ConnectionRequest {
    std::string deviceId;
    std::string verificationCode;
};

/** Input permissions requested by the host for an authenticated session. */
struct ControlGrant {
    bool mouse = false;
    bool keyboard = false;
};

} // namespace remote
