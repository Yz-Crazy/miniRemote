#pragma once

#include "core/InputStream.h"

#include <functional>

namespace remote {

class DesktopMouse final {
public:
    using Send = std::function<bool(const InputEvent &, bool position, unsigned heldButtons)>;

    explicit DesktopMouse(Send send);
    ~DesktopMouse();
    DesktopMouse(const DesktopMouse &) = delete;
    DesktopMouse &operator=(const DesktopMouse &) = delete;

    bool receive(const InputEvent &event);
    bool release();
    bool hasHeldButtons() const { return held_ != 0; }

private:
    Send send_;
    unsigned held_ = 0;
};

}
