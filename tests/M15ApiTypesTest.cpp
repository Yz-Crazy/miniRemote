#include "api/SessionApi.h"
#include "api/VideoQuality.h"

#include <cstdint>
#include <type_traits>

static_assert(std::is_abstract_v<remote::SessionApi>);
static_assert(std::has_virtual_destructor_v<remote::SessionApi>);
static_assert(std::is_standard_layout_v<remote::InputEvent>);
static_assert(std::is_trivially_copyable_v<remote::InputEvent>);
static_assert(std::is_same_v<std::underlying_type_t<remote::InputEvent::Type>, std::uint8_t>);
static_assert(std::is_standard_layout_v<remote::VideoSize>);
static_assert(std::is_trivially_copyable_v<remote::VideoQuality>);

int main()
{
    const remote::ConnectionRequest request{"123456789", "example"};
    const remote::ControlGrant grant;
    const remote::SessionSnapshot snapshot;
    remote::SessionStats stats;
    if (request.deviceId != "123456789" || request.verificationCode != "example" ||
        grant.mouse || grant.keyboard || snapshot.phase != remote::SessionPhase::Idle ||
        snapshot.inputAllowed || snapshot.keyboardAllowed || remote::SessionDetails{}.available ||
        remote::VideoFrame{}.isValid() || stats.hasValues())
        return 1;
    stats.captureReplaced = 0;
    if (!stats.hasValues())
        return 1;
    stats = {};
    stats.route = remote::SessionRoute::DirectUdp;
    if (!stats.hasValues())
        return 1;

    const remote::InputEvent key{remote::InputEvent::KeyDown, 65};
    const remote::InputEvent move{remote::InputEvent::Move};
    return key.isKey() && key == remote::InputEvent{remote::InputEvent::KeyDown, 65} &&
                   !move.isKey() && remote::VideoQualities[2].limit == remote::VideoSize{1920, 1080} &&
                   remote::VideoQualities[2].fps == 60
               ? 0
               : 1;
}
