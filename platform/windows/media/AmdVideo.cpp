#include "AmdVideo.h"
#include "HevcVideo.h"
#include "media/HevcProbeFrame.h"
#include "media/HevcUnit.h"
#include <components/VideoEncoderHEVC.h>
#include "D3D11DecodedFrames.h"
#include "media/H264ProbeFrame.h"
#include "media/HardwareVideo.h"

#include <core/Factory.h>
#include <components/VideoDecoderUVD.h>
#include <components/VideoEncoderVCE.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace remote {
namespace {

using namespace amf;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

static_assert(AMF_FULL_VERSION == AMF_MAKE_FULL_VERSION(1, 4, 36, 0));

struct Session {
    bool hevc = false;
    HMODULE library{};
    ComPtr<ID3D11Device> device;
    AMFContextPtr context;
    AMFComponentPtr codec;
    amf_pts time = 0;
    UINT index = 0;
    const char *direction = nullptr;

    ~Session()
    {
        if (codec) {
            codec->Terminate();
            codec.Release();
        }
        if (context) {
            context->Terminate();
            context.Release();
        }
        if (library)
            FreeLibrary(library);
    }

    bool check(AMF_RESULT status, const char *stage) const
    {
        if (status != AMF_OK)
            std::fprintf(stderr, "AMF direction=%s adapter_index=%u stage=%s status=%d\n",
                         direction, index, stage, int(status));
        return status == AMF_OK;
    }

    bool create(const VideoAdapter &adapter, bool sending)
    {
        if (adapter.desc.VendorId != 0x1002 || !adapter.adapter)
            return false;
        direction = sending ? "encode" : "decode";
        index = adapter.dxgiIndex;
        library = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) {
            std::fprintf(stderr, "AMF direction=%s adapter_index=%u stage=load error=%lu\n",
                         direction, index, GetLastError());
            return false;
        }
        const auto init = reinterpret_cast<AMFInit_Fn>(GetProcAddress(library, AMF_INIT_FUNCTION_NAME));
        AMFFactory *factory = nullptr;
        ComPtr<ID3D10Multithread> threads;
        if (!init || !check(init(AMF_FULL_VERSION, &factory), "init") || !factory ||
            FAILED(D3D11CreateDevice(adapter.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                     &device, nullptr, nullptr)) || FAILED(device.As(&threads)))
            return false;
        threads->SetMultithreadProtected(TRUE);
        AMFCapsPtr caps;
        const auto *id = hevc ? (sending ? AMFVideoEncoder_HEVC : AMFVideoDecoderHW_H265_HEVC)
                              : (sending ? AMFVideoEncoderVCE_AVC : AMFVideoDecoderUVD_H264_AVC);
        return check(factory->CreateContext(&context), "context") && context &&
               check(context->InitDX11(device.Get()), "bind") && context->GetDX11Device() == device.Get() &&
               check(factory->CreateComponent(context, id, &codec), "component") && codec &&
               check(codec->GetCaps(&caps), "caps") && caps && caps->GetAccelerationType() == AMF_ACCEL_HARDWARE;
    }

    template<class T> bool set(const wchar_t *name, T value)
    {
        const auto status = codec->SetProperty(name, value);
        if (status != AMF_OK)
            std::fprintf(stderr, "AMF direction=%s adapter_index=%u property=%ls status=%d\n",
                         direction, index, name, int(status));
        return status == AMF_OK;
    }

    // The V6 bridge needs exactly one result for the current input. Never
    // resubmit a consumed picture or associate a late output with a new frame.
    bool process(AMFData *input, int fps, AMFDataPtr &output)
    {
        input->SetPts(time);
        input->SetDuration(AMF_SECOND / fps);
        time += input->GetDuration();
        const auto deadline = Clock::now() + std::chrono::milliseconds(500);
        bool submitted = false, resized = false;
        do {
            if (!submitted) {
                const auto status = codec->SubmitInput(input);
                if (status == AMF_RESOLUTION_CHANGED && !resized) {
                    // The input was not consumed. All previous pictures have
                    // already been delivered and copied out of the decoder.
                    AMFSize size{};
                    if (!check(codec->GetProperty(AMF_VIDEO_DECODER_CURRENT_SIZE, &size), "size") ||
                        !validVideoSize(size.width, size.height, hevc) ||
                        !check(codec->Flush(), "resize_flush") ||
                        !check(codec->ReInit(size.width, size.height), "resize"))
                        return false;
                    resized = true;
                    continue;
                }
                if (status == AMF_OK)
                    submitted = true;
                else if (status != AMF_INPUT_FULL && status != AMF_DECODER_NO_FREE_SURFACES)
                    return check(status, "submit");
            }
            if (submitted) {
                const auto status = codec->QueryOutput(&output);
                if (status != AMF_OK && status != AMF_REPEAT)
                    return check(status, "query");
                if (output)
                    return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (Clock::now() < deadline);
        std::fprintf(stderr, "AMF direction=%s adapter_index=%u stage=%s timeout_ms=500\n",
                     direction, index, submitted ? "query" : "submit");
        return false;
    }
};

bool validRate(int fps, uint32_t rate)
{
    return fps > 0 && fps <= 60 && rate && rate <= uint32_t(VideoQualities[2].maxBitrate);
}

class Encoder : private Session {
    int width_ = 0, height_ = 0, fps_ = 0;
    uint32_t rate_ = 0;
    bool first_ = true;

    bool setRate(int fps, uint32_t rate)
    {
        if (!set(hevc ? AMF_VIDEO_ENCODER_HEVC_FRAMERATE : AMF_VIDEO_ENCODER_FRAMERATE,
                 AMFConstructRate(fps, 1)) ||
            !set(hevc ? AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE : AMF_VIDEO_ENCODER_TARGET_BITRATE, amf_int64(rate)))
            return false;
        fps_ = fps;
        rate_ = rate;
        return true;
    }

public:
    explicit Encoder(bool main = false) { hevc = main; }

    bool open(const VideoAdapter &adapter, int width, int height, int fps, uint32_t rate)
    {
        if (!validVideoSize(width, height, hevc) ||
            !(hevc ? validHevcRate(width, height, fps, rate) : validRate(fps, rate)) || !create(adapter, true))
            return false;
        width_ = width;
        height_ = height;
        if (hevc) {
            if (!set(AMF_VIDEO_ENCODER_HEVC_USAGE, AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY) ||
                !set(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, AMFConstructSize(width, height)) ||
                !set(AMF_VIDEO_ENCODER_HEVC_PROFILE, AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN) ||
                !set(AMF_VIDEO_ENCODER_HEVC_TIER, AMF_VIDEO_ENCODER_HEVC_TIER_MAIN) ||
                !set(AMF_VIDEO_ENCODER_HEVC_PROFILE_LEVEL, hevcLevelIdc(width, height, fps)) ||
                !set(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD, AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CBR) ||
                !set(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_SKIP_FRAME_ENABLE, false) ||
                !set(AMF_VIDEO_ENCODER_HEVC_LOWLATENCY_MODE, true) ||
                !set(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE, AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED))
                return false;
        } else if (!set(AMF_VIDEO_ENCODER_USAGE, AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY) ||
            !set(AMF_VIDEO_ENCODER_FRAMESIZE, AMFConstructSize(width, height)) ||
            !set(AMF_VIDEO_ENCODER_PROFILE, AMF_VIDEO_ENCODER_PROFILE_HIGH) ||
            !set(AMF_VIDEO_ENCODER_PROFILE_LEVEL, AMF_H264_LEVEL__4_2) ||
            !set(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR) ||
            !set(AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false) ||
            !set(AMF_VIDEO_ENCODER_LOWLATENCY_MODE, true) ||
            !set(AMF_VIDEO_ENCODER_IDR_PERIOD, 0)) {
            return false;
        }
        if (!setRate(fps, rate) || !check(codec->Init(AMF_SURFACE_NV12, width, height), "encoder_init"))
            return false;
        // Ultra-low latency uses POC type 2. Drivers without B-picture
        // support may not expose the optional pattern property at all.
        amf_int64 bFrames = 0;
        if (!hevc && codec->GetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, &bFrames) == AMF_OK && bFrames != 0)
            return false;

        const auto fill = [](void *p, uint8_t *y, int pitch, uint8_t *uv, int uvPitch) {
            const auto &self = *static_cast<Encoder *>(p);
            for (int row = 0; row < self.height_; ++row)
                std::memset(y + row * pitch, 16, self.width_);
            for (int row = 0; row < self.height_ / 2; ++row)
                std::memset(uv + row * uvPitch, 128, self.width_);
            return true;
        };
        const auto probe = [](void *, const uint8_t *, size_t, bool key) { return key; };
        if (!encode(fps, rate, true, this, fill, probe))
            return false;
        first_ = true;
        return true;
    }

    bool encode(int fps, uint32_t rate, bool key, void *opaque, FillNv12 fill, WriteH264 write)
    {
        if (!(hevc ? validHevcRate(width_, height_, fps, rate) && (fps > 60) == (fps_ > 60) &&
                     hevcLevelIdc(width_, height_, fps) == hevcLevelIdc(width_, height_, fps_)
                   : validRate(fps, rate)) || !fill || !write)
            return false;
        if (fps != fps_ || rate != rate_) {
            if (!setRate(fps, rate))
                return false;
            key = true;
        }
        AMFSurfacePtr input;
        if (!check(context->AllocSurface(AMF_MEMORY_HOST, AMF_SURFACE_NV12, width_, height_, &input), "input") ||
            !input || input->GetPlanesCount() != 2)
            return false;
        auto *y = input->GetPlaneAt(0);
        auto *uv = input->GetPlaneAt(1);
        if (!y || !uv || !y->GetNative() || !uv->GetNative() ||
            y->GetHPitch() < width_ || uv->GetHPitch() < width_ ||
            !fill(opaque, static_cast<uint8_t *>(y->GetNative()), y->GetHPitch(),
                  static_cast<uint8_t *>(uv->GetNative()), uv->GetHPitch()) ||
            !check(input->Convert(AMF_MEMORY_DX11), "upload"))
            return false;
        key |= first_;
        if (key && hevc) {
            if (!check(input->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                                          AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR), "force_idr") ||
                !check(input->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true), "parameter_sets"))
                return false;
        } else if (key && (!check(input->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                                              AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR), "force_idr") ||
                    !check(input->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true), "sps") ||
                    !check(input->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true), "pps")))
            return false;
        AMFDataPtr output;
        if (!process(input, fps, output))
            return false;
        AMFBufferPtr packet(output);
        amf_int64 type = -1;
        static_assert(int(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR) == int(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR));
        static_assert(int(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_I) == int(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_I));
        static_assert(int(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_P) == int(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_P));
        const auto *property = hevc ? AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE : AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE;
        if (!packet || !check(packet->GetProperty(property, &type), "picture_type") ||
            (type != AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR && type != AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_I &&
             type != AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_P))
            return false;
        const auto *data = static_cast<const uint8_t *>(packet->GetNative());
        const auto size = packet->GetSize();
        const bool idr = type == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR;
        const bool valid = hevc ? validHevcUnit(data, size, idr, hevcLevelIdc(width_, height_, fps))
                                : validAmfPacket(data, size, idr);
        if ((key && !idr) || !valid || !write(opaque, data, size, idr))
            return false;
        first_ = false;
        return true;
    }
};

class Decoder : private Session {
    D3D11DecodedFrames frames_;

public:
    explicit Decoder(bool main = false) { hevc = main; }

    bool open(const VideoAdapter &adapter)
    {
        if (!create(adapter, false) || !frames_.open(device.Get(), &AmfTextureId) ||
            !set(AMF_VIDEO_DECODER_REORDER_MODE, AMF_VIDEO_DECODER_MODE_LOW_LATENCY) ||
            !set(AMF_VIDEO_DECODER_LOW_LATENCY, true) ||
            !check(codec->Init(AMF_SURFACE_NV12, 320, 180), "decoder_init"))
            return false;
        RemoteSurface probe{};
        const auto *sample = hevc ? HevcRedIdr : RedIdr320x180;
        if (!decode(sample, hevc ? sizeof(HevcRedIdr) : sizeof(RedIdr320x180), &probe) || !probe.handle)
            return false;
        const bool valid = probe.width == 320 && probe.height == 180 && probe.texture(probe.handle, device.Get());
        probe.release(probe.handle);
        time = 0;
        return valid && check(codec->Flush(), "flush");
    }

    bool decode(const uint8_t *data, size_t size, RemoteSurface *out)
    {
        if (!out || !data || size < 5 || size > MaxH264FrameBytes)
            return false;
        *out = {};
        AMFBufferPtr input;
        if (!check(context->AllocBuffer(AMF_MEMORY_HOST, size, &input), "buffer") || !input || !input->GetNative())
            return false;
        std::memcpy(input->GetNative(), data, size);
        AMFDataPtr output;
        if (!process(input, 60, output))
            return false;
        AMFSurfacePtr picture(output);
        if (!picture || picture->GetMemoryType() != AMF_MEMORY_DX11 || picture->GetFormat() != AMF_SURFACE_NV12 ||
            picture->GetFrameType() != AMF_FRAME_PROGRESSIVE)
            return false;
        auto *plane = picture->GetPlaneAt(0);
        if (!plane || plane->GetOffsetX() || plane->GetOffsetY() || !plane->GetNative())
            return false;
        auto *texture = static_cast<ID3D11Texture2D *>(plane->GetNative());
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        // Never guess an array slice when a driver doesn't expose a single picture.
        return desc.ArraySize == 1 && frames_.deliver(texture, 0, plane->GetWidth(), plane->GetHeight(), *out, hevc);
    }
};

} // namespace

bool validAmfPacket(const uint8_t *data, size_t size, bool key)
{
    if (!data || size < 5 || size > MaxH264FrameBytes)
        return false;
    bool sps = false, pps = false, slice = false;
    for (size_t i = 3; i < size; ++i) {
        if (data[i - 3] || data[i - 2] || data[i - 1] != 1)
            continue;
        const int type = data[i] & 31;
        if ((data[i] & 128) || i + 1 >= size)
            return false;
        if (type == 7) {
            if (i + 3 >= size || data[i + 1] != 100 || data[i + 2] || data[i + 3] != 42)
                return false;
            sps = true;
        } else if (type == 8) {
            pps = true;
        } else if (type == 5 || type == 1) {
            if (key != (type == 5) || (key && (!sps || !pps)))
                return false;
            slice = true;
        }
    }
    return slice;
}

void *openAmdHevcEncoder(const VideoAdapter &adapter, int width, int height, int fps, uint32_t bitrate)
{
    auto encoder = std::make_unique<Encoder>(true);
    return encoder->open(adapter, width, height, fps, bitrate) ? encoder.release() : nullptr;
}

void *openAmdHevcDecoder(const VideoAdapter &adapter)
{
    auto decoder = std::make_unique<Decoder>(true);
    return decoder->open(adapter) ? decoder.release() : nullptr;
}

void *openAmdEncoder(const VideoAdapter &adapter, int width, int height, int fps, uint32_t bitrate)
{
    auto encoder = std::make_unique<Encoder>();
    return encoder->open(adapter, width, height, fps, bitrate) ? encoder.release() : nullptr;
}

void *openAmdDecoder(const VideoAdapter &adapter)
{
    auto decoder = std::make_unique<Decoder>();
    return decoder->open(adapter) ? decoder.release() : nullptr;
}

const RemoteH264 &amdVideo()
{
    static const RemoteH264 api{
        [](int w, int h, int fps, uint32_t rate) -> void * {
            for (const auto &adapter : videoAdapters())
                if (auto *p = openAmdEncoder(adapter, w, h, fps, rate))
                    return p;
            return nullptr;
        },
        [](void *p) { delete static_cast<Encoder *>(p); },
        [](void *p, int fps, uint32_t rate, bool key, void *context, FillNv12 fill, WriteH264 write) {
            return p && static_cast<Encoder *>(p)->encode(fps, rate, key, context, fill, write);
        },
        []() -> void * {
            for (const auto &adapter : videoAdapters())
                if (auto *p = openAmdDecoder(adapter))
                    return p;
            return nullptr;
        },
        [](void *p) { delete static_cast<Decoder *>(p); },
        [](void *p, const uint8_t *data, size_t size, RemoteSurface *out) {
            return p && static_cast<Decoder *>(p)->decode(data, size, out);
        }};
    return api;
}

} // namespace remote
