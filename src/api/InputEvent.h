#pragma once

#include <cstdint>

namespace remote {

struct InputEvent {
    enum Type : std::uint8_t { KeyDown = 1, KeyUp, ButtonDown, ButtonUp, Wheel, ReleaseAll, Move };
    Type type = ReleaseAll;
    std::int16_t value = 0;
    std::uint16_t horizontal = 0;
    std::uint16_t vertical = 0;

    bool isKey() const { return type == KeyDown || type == KeyUp; }
    bool operator==(const InputEvent &) const = default;
};

} // namespace remote
