#pragma once

#include <cstddef>
#include <cstdint>

namespace remote {

// Check the single-layer Annex B contract before passing hardware output to RTP.
// The first SPS byte is followed by general_profile_tier_level in the RBSP.
inline bool validHevcUnit(const uint8_t *data, size_t size, bool key)
{
    if (!data || size < 6 || size > 4 * 1024 * 1024)
        return false;
    bool vps = false, sps = false, pps = false, slice = false;
    for (size_t i = 3; i < size; ++i) {
        if (data[i - 3] || data[i - 2] || data[i - 1] != 1)
            continue;
        if (i + 2 >= size || (data[i] & 0x81) || data[i + 1] != 1)
            return false;
        const unsigned type = data[i] >> 1;
        if (type == 32) {
            vps = true;
        } else if (type == 33) {
            uint8_t header[13]{};
            size_t count = 0;
            int zeros = 0;
            for (size_t j = i + 2; count < sizeof(header) && j < size; ++j) {
                if (zeros == 2 && data[j] == 3) {
                    zeros = 0;
                    continue;
                }
                if (zeros >= 2 && data[j] <= 2)
                    return false;
                zeros = data[j] ? 0 : zeros + 1;
                header[count++] = data[j];
            }
            // Main profile, Main tier, level 4.1. No temporal sublayers.
            if (count != sizeof(header) || (header[0] & 14) || header[1] != 1 || header[12] != 123)
                return false;
            sps = true;
        } else if (type == 34) {
            pps = true;
        } else if (type < 32) {
            if (key ? ((type != 19 && type != 20) || !vps || !sps || !pps) : type > 1)
                return false;
            slice = true;
        }
    }
    return slice;
}

} // namespace remote
