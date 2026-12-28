#include "DesktopMouse.h"

#include <utility>

namespace remote {

DesktopMouse::DesktopMouse(Send send) : send_(std::move(send)) {}

DesktopMouse::~DesktopMouse()
{
    release();
}

bool DesktopMouse::receive(const InputEvent &event)
{
    switch (event.type) {
    case InputEvent::BeginRelative:
    case InputEvent::ReleaseAll:
        return release();
    case InputEvent::Move:
    case InputEvent::Wheel:
        return send_(event, true, held_);
    case InputEvent::ButtonDown:
    case InputEvent::ButtonUp: {
        if (event.value < 1 || event.value > 5)
            return false;
        const unsigned mask = 1u << (event.value - 1);
        const bool down = event.type == InputEvent::ButtonDown;
        if (bool(held_ & mask) == down)
            return true;
        if (!send_(event, true, held_))
            return false;
        held_ ^= mask;
        return true;
    }
    default:
        return true;
    }
}

bool DesktopMouse::release()
{
    for (qint16 button = 5; button >= 1; --button) {
        const unsigned mask = 1u << (button - 1);
        for (int attempt = 0; attempt < 3 && (held_ & mask); ++attempt) {
            if (send_({InputEvent::ButtonUp, button}, false, held_))
                held_ &= ~mask;
        }
    }
    return !held_;
}

}
