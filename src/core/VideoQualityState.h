#pragma once

#include "api/VideoQuality.h"

#include <limits>

namespace remote {

class VideoQualityState final {
public:
    static bool validTier(int tier) { return tier >= 0 && tier < int(VideoQualities.size()); }

    static bool available(int tier, int extraTiers, int baseTiers = 7)
    {
        return validTier(tier) && ((tier < GameTier ? baseTiers : extraTiers) & (1 << tier));
    }

    // Preserve signed tier IDs, including sparse hardware offers. Never derive
    // a supported combination from separate resolution and frame-rate maxima.
    static int tierFor(VideoPresetId preset, int fps, int extraTiers, int baseTiers = 7)
    {
        for (const auto &item : VideoPresets) {
            if (item.id != preset)
                continue;
            for (int tier = 0; tier <= LastTier; ++tier) {
                const auto &q = VideoQualities[tier];
                if (q.limit == item.limit && q.fps == fps && available(tier, extraTiers, baseTiers))
                    return tier;
            }
        }
        return -1;
    }

    bool canRequest(int tier) const
    {
        return validTier(tier) && tier != current_ && pending_ < 0 && sequence_ < std::numeric_limits<int>::max();
    }

    bool beginRequest(int tier)
    {
        if (!canRequest(tier))
            return false;
        ++sequence_;
        pending_ = tier;
        rejected_ = false;
        return true;
    }

    bool acceptRemoteRequest(int sequence, int tier)
    {
        if (!validTier(tier) || sequence <= 0 || sequence - 1 != sequence_ || tier == current_)
            return false;
        sequence_ = sequence;
        return true;
    }

    void setCurrentTier(int tier)
    {
        if (validTier(tier))
            current_ = tier;
    }

    bool acceptAcknowledgement(int sequence, int tier, bool beforeDeadline)
    {
        if (pending_ < 0 || !beforeDeadline || sequence != sequence_ ||
            (tier != pending_ && tier != current_))
            return false;
        rejected_ = tier != pending_;
        current_ = tier;
        pending_ = -1;
        return true;
    }

    void reset()
    {
        current_ = 0;
        pending_ = -1;
        sequence_ = 0;
        rejected_ = false;
    }

    int currentTier() const { return current_; }
    int pendingTier() const { return pending_; }
    int sequence() const { return sequence_; }
    bool rejected() const { return rejected_; }

private:
    int current_ = 0;
    int pending_ = -1;
    int sequence_ = 0;
    bool rejected_ = false;
};

} // namespace remote
