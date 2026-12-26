#include "api/InputEvent.h"
#include "api/VideoQuality.h"

#include <cstdint>
#include <type_traits>

static_assert(std::is_standard_layout_v<remote::InputEvent>);
static_assert(std::is_trivially_copyable_v<remote::InputEvent>);
static_assert(std::is_same_v<std::underlying_type_t<remote::InputEvent::Type>, std::uint8_t>);
static_assert(std::is_standard_layout_v<remote::VideoSize>);
static_assert(std::is_trivially_copyable_v<remote::VideoQuality>);

int main()
{
    const remote::InputEvent key{remote::InputEvent::KeyDown, 65};
    const remote::InputEvent move{remote::InputEvent::Move};
    return key.isKey() && key == remote::InputEvent{remote::InputEvent::KeyDown, 65} &&
                   !move.isKey() && remote::VideoQualities[2].limit == remote::VideoSize{1920, 1080} &&
                   remote::VideoQualities[2].fps == 60
               ? 0
               : 1;
}
