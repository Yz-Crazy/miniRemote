#pragma once

#include <array>
#include <chrono>

namespace remote::m0 {

enum class InputScenario { Keyboard, Mouse };
enum class InputEvent { ShiftDown, ForwardDown, RightDown, MoveRight, ShiftUp, ForwardUp, RightUp };
enum class InputOutcome { Completed, Stopped, SendFailed };

struct InputSequenceResult {
    InputOutcome outcome = InputOutcome::Completed;
    int releaseFailures = 0;
    int unreleasedControls = 0;
};

template <typename Send, typename Wait>
InputSequenceResult runInputSequence(InputScenario scenario, Send send, Wait wait)
{
    using namespace std::chrono_literals;
    InputSequenceResult result;
    std::array<InputEvent, 2> releases{};
    int heldCount = 0;
    const auto keepGoing = [&](std::chrono::milliseconds duration) {
        if (wait(duration))
            return true;
        result.outcome = InputOutcome::Stopped;
        return false;
    };
    const auto emitEvent = [&](InputEvent event) {
        if (!keepGoing(0ms))
            return false;
        if (send(event))
            return true;
        result.outcome = InputOutcome::SendFailed;
        return false;
    };
    const auto press = [&](InputEvent down, InputEvent up) {
        if (!emitEvent(down))
            return false;
        releases[heldCount++] = up;
        return true;
    };

    if (scenario == InputScenario::Keyboard) {
        if (press(InputEvent::ShiftDown, InputEvent::ShiftUp)
            && press(InputEvent::ForwardDown, InputEvent::ForwardUp))
            keepGoing(800ms);
    } else if (press(InputEvent::RightDown, InputEvent::RightUp)) {
        for (int step = 0; step < 10; ++step) {
            if (!keepGoing(50ms) || !emitEvent(InputEvent::MoveRight))
                break;
        }
    }

    while (heldCount > 0) {
        const auto release = releases[--heldCount];
        bool released = false;
        for (int attempt = 0; attempt < 3 && !released; ++attempt) {
            released = send(release);
            if (!released)
                ++result.releaseFailures;
        }
        if (!released)
            ++result.unreleasedControls;
    }
    return result;
}

}
