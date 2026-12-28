#pragma once

#include <cstdint>

namespace remote {

struct InputEvent {
    enum Type : std::uint8_t { KeyDown = 1, KeyUp, ButtonDown, ButtonUp, Wheel, ReleaseAll, Move, BeginRelative };
    Type type = ReleaseAll;
    std::int16_t value = 0;
    // Normalized desktop coordinates, or signed mouse counts during capture.
    std::int32_t horizontal = 0;
    std::int32_t vertical = 0;
    bool relative = false;

    bool isKey() const { return type == KeyDown || type == KeyUp; }
    bool operator==(const InputEvent &) const = default;
};

} // namespace remote
