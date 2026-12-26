#pragma once

namespace remote {

class SessionLifecycle final {
public:
    enum Phase { Idle, Verifying, Waiting, Connected };

    Phase phase() const { return phase_; }

    bool transition(Phase next)
    {
        if (next == phase_ || next == Idle) {
            phase_ = next;
            return true;
        }

        const bool allowed =
            (phase_ == Idle && next == Verifying) ||
            (phase_ == Verifying && (next == Waiting || next == Connected)) ||
            (phase_ == Waiting && next == Connected);
        if (!allowed)
            return false;
        phase_ = next;
        return true;
    }

    void reset() { phase_ = Idle; }

private:
    Phase phase_ = Idle;
};

} // namespace remote
