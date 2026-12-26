#include "media/HardwareVideo.h"

#include <VideoToolbox/VideoToolbox.h>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace remote {
namespace {

using Bytes = std::span<const uint8_t>;

struct AccessUnit {
    Bytes sps;
    Bytes pps;
    std::vector<uint8_t> sample;

    bool parse(Bytes bytes)
    {
        constexpr std::array<uint8_t, 3> prefix{0, 0, 1};
        auto start = std::search(bytes.begin(), bytes.end(), prefix.begin(), prefix.end());
        if (start == bytes.end() || std::any_of(bytes.begin(), start, [](uint8_t byte) { return byte != 0; }))
            return false;
        sample.reserve(bytes.size());
        int slices = 0;
        int units = 0;
        while (start != bytes.end()) {
            if (++units > 1024)
                return false;
            const auto payload = start + prefix.size();
            start = std::search(payload, bytes.end(), prefix.begin(), prefix.end());
            auto end = start;
            while (end != payload && *(end - 1) == 0)
                --end;
            const Bytes nal(payload, end);
            if (nal.empty() || (nal.front() & 0x80))
                return false;
            const auto type = nal.front() & 31;
            if (type == 7 || type == 8) {
                auto &parameter = type == 7 ? sps : pps;
                if (!parameter.empty() || slices || nal.size() > 65535)
                    return false;
                parameter = nal;
            } else if (type == 1 || type == 5) {
                ++slices;
                const uint32_t length = CFSwapInt32HostToBig(uint32_t(nal.size()));
                const auto header = reinterpret_cast<const uint8_t *>(&length);
                sample.insert(sample.end(), header, header + sizeof(length));
                sample.insert(sample.end(), nal.begin(), nal.end());
            }
        }
        return slices && sps.empty() == pps.empty();
    }
};

bool readPixels(void *handle, void *context, WriteNv12 write)
{
    auto image = static_cast<CVPixelBufferRef>(handle);
    if (!write || CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
        return false;
    const bool delivered = write(context, int(CVPixelBufferGetWidth(image)), int(CVPixelBufferGetHeight(image)),
        static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(image, 0)),
        int(CVPixelBufferGetBytesPerRowOfPlane(image, 0)),
        static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(image, 1)),
        int(CVPixelBufferGetBytesPerRowOfPlane(image, 1)));
    return CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess && delivered;
}

void receive(void *, void *reference, OSStatus status, VTDecodeInfoFlags, CVImageBufferRef image, CMTime, CMTime)
{
    auto &output = *static_cast<RemoteSurface *>(reference);
    if (status != noErr || !image || output.handle || CVPixelBufferGetPlaneCount(image) != 2 ||
        CVPixelBufferGetPixelFormatType(image) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
        return;
    const int width = int(CVPixelBufferGetWidth(image));
    const int height = int(CVPixelBufferGetHeight(image));
    if (validH264Size(width, height))
        output = {width, height, CVPixelBufferRetain(image),
                  [](void *handle) { CVPixelBufferRelease(static_cast<CVPixelBufferRef>(handle)); }, readPixels,
                  [](void *handle, void *) { return handle; }};
}

class Decoder {
public:
    ~Decoder() { reset(); }

    bool open()
    {
        constexpr uint8_t sps1080p60[]{0x67, 0x64, 0x00, 0x2a, 0xac, 0xb2, 0x00, 0xf0, 0x04,
                                      0x4f, 0xcb, 0x80, 0x88, 0x00, 0x00, 0x03, 0x00, 0x08,
                                      0x00, 0x00, 0x03, 0x03, 0xc0, 0x78, 0xc1, 0x92, 0x40};
        constexpr uint8_t pps[]{0x68, 0xeb, 0xc3, 0xcb, 0x22, 0xc0};
        return VTIsHardwareDecodeSupported(kCMVideoCodecType_H264) && configure(sps1080p60, pps);
    }

    bool decode(Bytes bytes, RemoteSurface &output)
    {
        AccessUnit unit;
        if (!unit.parse(bytes) || (unit.sps.empty() && !hasStream_) ||
            (!unit.sps.empty() && !configure(unit.sps, unit.pps)) || !session_)
            return false;
        CMBlockBufferRef block = nullptr;
        if (CMBlockBufferCreateWithMemoryBlock(nullptr, unit.sample.data(), unit.sample.size(), kCFAllocatorNull,
                                               nullptr, 0, unit.sample.size(), 0, &block) != noErr)
            return false;
        CMSampleBufferRef sample = nullptr;
        const auto size = unit.sample.size();
        const auto created = CMSampleBufferCreateReady(nullptr, block, format_, 1, 0, nullptr, 1, &size, &sample);
        CFRelease(block);
        if (created != noErr)
            return false;
        const auto status = VTDecompressionSessionDecodeFrame(session_, sample, 0, &output, nullptr);
        CFRelease(sample);
        if (status != noErr || !output.handle) {
            if (output.handle) {
                output.release(output.handle);
                output = {};
            }
            reset();
            return false;
        }
        hasStream_ = true;
        return true;
    }

private:
    bool configure(Bytes sps, Bytes pps)
    {
        const uint8_t *parameters[]{sps.data(), pps.data()};
        const size_t sizes[]{sps.size(), pps.size()};
        CMVideoFormatDescriptionRef format = nullptr;
        if (CMVideoFormatDescriptionCreateFromH264ParameterSets(nullptr, 2, parameters, sizes, 4, &format) != noErr)
            return false;
        const auto dimensions = CMVideoFormatDescriptionGetDimensions(format);
        if (!validH264Size(dimensions.width, dimensions.height)) {
            CFRelease(format);
            return false;
        }
        if (format_ && CMFormatDescriptionEqual(format_, format)) {
            CFRelease(format);
            return true;
        }
        reset();
        format_ = format;
        const void *keys[]{kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder};
        const void *values[]{kCFBooleanTrue};
        const auto spec = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
        const int pixelType = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        const auto number = CFNumberCreate(nullptr, kCFNumberIntType, &pixelType);
        const void *pixelKeys[]{kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferMetalCompatibilityKey};
        const void *pixelValues[]{number, kCFBooleanTrue};
        VTDecompressionOutputCallbackRecord callback{receive, nullptr};
        // Keep hardware decode available when only the CPU can consume its output.
        const auto create = [&](CFIndex count) {
            const auto attributes = CFDictionaryCreate(nullptr, pixelKeys, pixelValues, count,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            const auto status = VTDecompressionSessionCreate(nullptr, format_, spec, attributes, &callback, &session_);
            CFRelease(attributes);
            return status == noErr;
        };
        const bool created = create(2) || create(1);
        CFRelease(number);
        CFRelease(spec);
        if (!created) {
            reset();
            return false;
        }
        VTSessionSetProperty(session_, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
        return true;
    }

    void reset()
    {
        hasStream_ = false;
        if (session_) {
            VTDecompressionSessionInvalidate(session_);
            CFRelease(std::exchange(session_, nullptr));
        }
        if (format_)
            CFRelease(std::exchange(format_, nullptr));
    }

    CMVideoFormatDescriptionRef format_ = nullptr;
    VTDecompressionSessionRef session_ = nullptr;
    bool hasStream_ = false;
};

}

const RemoteH264 &hardwareVideo()
{
    static const RemoteH264 api{
        nullptr, nullptr, nullptr,
        []() -> void * {
            auto decoder = std::make_unique<Decoder>();
            return decoder->open() ? decoder.release() : nullptr;
        },
        [](void *decoder) { delete static_cast<Decoder *>(decoder); },
        [](void *decoder, const uint8_t *data, size_t size, RemoteSurface *output) {
            return decoder && data && size && size <= MaxH264FrameBytes && output &&
                   static_cast<Decoder *>(decoder)->decode({data, size}, *output);
        }
    };
    return api;
}

}
