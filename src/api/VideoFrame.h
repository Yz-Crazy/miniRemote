#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace remote {

/**
 * A retained decoded frame that can be copied or handed to a native renderer.
 * Copies keep the backing frame alive. Callbacks run on the caller's thread.
 * Native resources are borrowed and must not outlive the lease. Drop all frame
 * leases before stopping the decoder or destroying its graphics device.
 */
struct VideoFrame {
    using CopyArgb32 = bool (*)(const void *context, std::span<std::uint8_t> destination, std::size_t stride);
    using GetNativeResource = void *(*)(const void *context, void *device);

    int width = 0;
    int height = 0;
    // context is valid for the lifetime of lease, including while callbacks run.
    std::shared_ptr<const void> lease;
    const void *context = nullptr;
    CopyArgb32 copyArgb32 = nullptr;
    GetNativeResource getNativeResource = nullptr;

    bool isValid() const
    {
        return width > 0 && height > 0 && lease && context && (copyArgb32 || getNativeResource);
    }
};

} // namespace remote
