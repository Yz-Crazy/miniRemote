#pragma once

#include <cstdint>

namespace remote {

enum class SessionRole : std::uint8_t { Host, Viewer };
enum class SessionPhase : std::uint8_t { Idle, Verifying, Waiting, Connected };

/** Read-only session state for UI and platform adapters. */
struct SessionSnapshot {
    SessionRole role = SessionRole::Viewer;
    SessionPhase phase = SessionPhase::Idle;
    bool ready = false;
    bool listening = false;
    bool videoAvailable = false;
    bool inputAllowed = false;
    bool keyboardAllowed = false;
};

} // namespace remote
