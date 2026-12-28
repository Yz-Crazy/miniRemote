#include "DxvaVideo.h"
#include "HevcVideo.h"
#include "media/HevcProbeFrame.h"
#include "D3D11DecodedFrames.h"
#include "DxvaProbe.h"
#include "media/H264ProbeFrame.h"
#include "media/HardwareVideo.h"

#include <d3d10.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>

#include <cstring>
#include <memory>

namespace remote {
namespace {

using Microsoft::WRL::ComPtr;

// Media Foundation is optional on Windows N. Missing media components must
// leave the existing NVIDIA path and the rest of the application usable.
struct MediaFoundation {
    HMODULE library = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    template<class T> T load(const char *name) const
    {
        return library ? reinterpret_cast<T>(GetProcAddress(library, name)) : nullptr;
    }
    decltype(&MFStartup) startup = load<decltype(startup)>("MFStartup");
    decltype(&MFShutdown) shutdown = load<decltype(shutdown)>("MFShutdown");
    decltype(&MFCreateDXGIDeviceManager) manager = load<decltype(manager)>("MFCreateDXGIDeviceManager");
    decltype(&MFCreateMediaType) type = load<decltype(type)>("MFCreateMediaType");
    decltype(&MFCreateSample) sample = load<decltype(sample)>("MFCreateSample");
    decltype(&MFCreateMemoryBuffer) buffer = load<decltype(buffer)>("MFCreateMemoryBuffer");
    decltype(&MFTEnumEx) enumerate = load<decltype(enumerate)>("MFTEnumEx");
    CO_MTA_USAGE_COOKIE cookie{};
    bool started = false;

    bool open()
    {
        if (!startup || !shutdown || !manager || !type || !sample || !buffer ||
            FAILED(CoIncrementMTAUsage(&cookie)))
            return false;
        started = SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE));
        return started;
    }

    ~MediaFoundation()
    {
        if (started)
            shutdown();
        if (cookie)
            CoDecrementMTAUsage(cookie);
        if (library)
            FreeLibrary(library);
    }
};

class Decoder {
    MediaFoundation mf_;
    ComPtr<ID3D11Device> device_;
    D3D11DecodedFrames frames_;
    ComPtr<IMFDXGIDeviceManager> manager_;
    ComPtr<IMFTransform> transform_;
    bool hevc_ = false;
    UINT width_ = 0, height_ = 0;
    LONGLONG time_ = 0;

    bool configureOutput()
    {
        for (DWORD i = 0; i < 32; ++i) {
            ComPtr<IMFMediaType> type;
            if (FAILED(transform_->GetOutputAvailableType(0, i, &type)))
                return false;
            GUID subtype{};
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFVideoFormat_NV12)
                continue;
            UINT w = 0, h = 0;
            if (FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h)))
                return false;
            MFVideoArea area{};
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                         reinterpret_cast<UINT8 *>(&area), sizeof(area), nullptr))) {
                if (area.OffsetX.value || area.OffsetY.value || area.OffsetX.fract || area.OffsetY.fract ||
                    UINT(area.Area.cx) > w || UINT(area.Area.cy) > h)
                    return false;
                w = area.Area.cx;
                h = area.Area.cy;
            }
            MFT_OUTPUT_STREAM_INFO info{};
            if (!validVideoSize(w, h, hevc_) || FAILED(transform_->SetOutputType(0, type.Get(), 0)) ||
                FAILED(transform_->GetOutputStreamInfo(0, &info)) ||
                !(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)))
                return false;
            width_ = w;
            height_ = h;
            return true;
        }
        return false;
    }

    bool deliver(IMFSample *sample, RemoteSurface &out)
    {
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFDXGIBuffer> dxgi;
        ComPtr<ID3D11Texture2D> texture;
        UINT index = 0;
        if (FAILED(sample->GetBufferByIndex(0, &buffer)) || FAILED(buffer.As(&dxgi)) ||
            FAILED(dxgi->GetResource(IID_PPV_ARGS(&texture))) || FAILED(dxgi->GetSubresourceIndex(&index)))
            return false;
        return frames_.deliver(texture.Get(), index, width_, height_, out, hevc_);
    }

    bool createTransform(bool hevc)
    {
        if (!hevc)
            return SUCCEEDED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                                              IID_PPV_ARGS(&transform_)));
        // The optional HEVC extension registers a synchronous DXVA-capable
        // transform. A software-only output cannot pass the GPU sample check.
        MFT_REGISTER_TYPE_INFO input{MFMediaType_Video, MFVideoFormat_HEVC};
        IMFActivate **items = nullptr;
        UINT32 count = 0;
        if (!mf_.enumerate || FAILED(mf_.enumerate(MFT_CATEGORY_VIDEO_DECODER,
                MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &input, nullptr, &items, &count)))
            return false;
        for (UINT32 i = 0; i < count; ++i) {
            if (!transform_) {
                ComPtr<IMFTransform> candidate;
                ComPtr<IMFAttributes> attributes;
                if (SUCCEEDED(items[i]->ActivateObject(IID_PPV_ARGS(&candidate))) &&
                    SUCCEEDED(candidate->GetAttributes(&attributes)) &&
                    MFGetAttributeUINT32(attributes.Get(), MF_SA_D3D11_AWARE, 0))
                    transform_ = candidate;
            }
            items[i]->Release();
        }
        CoTaskMemFree(items);
        return bool(transform_);
    }

public:
    bool open(const VideoAdapter &adapter, bool hevc = false)
    {
        hevc_ = hevc;
        UINT token = 0;
        ComPtr<ID3D11VideoDevice> video;
        ComPtr<ID3D10Multithread> threads;
        ComPtr<IMFAttributes> attributes;
        ComPtr<IMFMediaType> input;
        if (!mf_.open() ||
            FAILED(D3D11CreateDevice(adapter.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                     &device_, nullptr, nullptr)) ||
            FAILED(device_.As(&video)) || !frames_.open(device_.Get()) || FAILED(device_.As(&threads)) ||
            FAILED(probeDxvaDecoder(*video.Get(), hevc ? D3D11_DECODER_PROFILE_HEVC_VLD_MAIN
                                                      : D3D11_DECODER_PROFILE_H264_VLD_NOFGT, VideoQualities[2].limit)))
            return false;
        threads->SetMultithreadProtected(TRUE);
        if (FAILED(mf_.manager(&token, &manager_)) || FAILED(manager_->ResetDevice(device_.Get(), token)) ||
            !createTransform(hevc) ||
            FAILED(transform_->GetAttributes(&attributes)) || !MFGetAttributeUINT32(attributes.Get(), MF_SA_D3D11_AWARE, 0) ||
            FAILED(attributes->SetUINT32(MF_LOW_LATENCY, TRUE)) ||
            FAILED(transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager_.Get()))) ||
            FAILED(mf_.type(&input)) || FAILED(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
            FAILED(input->SetGUID(MF_MT_SUBTYPE, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264)) ||
            FAILED(input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) ||
            FAILED(MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, 1920, 1080)) ||
            FAILED(MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, 60, 1)) ||
            FAILED(transform_->SetInputType(0, input.Get(), 0)) || !configureOutput())
            return false;
        return SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
               SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    }

    bool verify(bool hevc = false)
    {
        RemoteSurface frame{};
        const auto *sample = hevc ? HevcRedIdr : RedIdr320x180;
        if (!decode(sample, hevc ? sizeof(HevcRedIdr) : sizeof(RedIdr320x180), &frame) || !frame.handle)
            return false;
        const bool ok = frame.width == 320 && frame.height == 180 && frame.texture(frame.handle, nullptr);
        frame.release(frame.handle);
        // Start the peer stream with no queued probe samples or references.
        time_ = 0;
        return ok && SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0)) &&
               SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    }

    bool decode(const uint8_t *data, size_t size, RemoteSurface *out)
    {
        if (!out || !data || size < 5 || size > MaxH264FrameBytes)
            return false;
        *out = {};
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        BYTE *bytes = nullptr;
        if (FAILED(mf_.sample(&sample)) || FAILED(mf_.buffer(DWORD(size), &buffer)) ||
            FAILED(buffer->Lock(&bytes, nullptr, nullptr)))
            return false;
        std::memcpy(bytes, data, size);
        const LONGLONG duration = 10'000'000 / 60;
        if (FAILED(buffer->Unlock()) || FAILED(buffer->SetCurrentLength(DWORD(size))) ||
            FAILED(sample->AddBuffer(buffer.Get())) || FAILED(sample->SetSampleTime(time_)) ||
            FAILED(sample->SetSampleDuration(duration)) || FAILED(transform_->ProcessInput(0, sample.Get(), 0)))
            return false;
        time_ += duration;
        for (int i = 0; i < 3; ++i) {
            MFT_OUTPUT_DATA_BUFFER output{};
            DWORD flags = 0;
            const auto status = transform_->ProcessOutput(0, 1, &output, &flags);
            if (output.pEvents)
                output.pEvents->Release();
            ComPtr<IMFSample> decoded;
            decoded.Attach(output.pSample);
            if (status == MF_E_TRANSFORM_STREAM_CHANGE && configureOutput())
                continue;
            return SUCCEEDED(status) && decoded && deliver(decoded.Get(), *out);
        }
        return false;
    }
};

} // namespace

void *openDxvaHevcDecoder(const VideoAdapter &adapter)
{
    auto decoder = std::make_unique<Decoder>();
    return decoder->open(adapter, true) && decoder->verify(true) ? decoder.release() : nullptr;
}

void *openDxvaDecoder(const VideoAdapter &adapter, bool verify)
{
    auto decoder = std::make_unique<Decoder>();
    return decoder->open(adapter) && (!verify || decoder->verify()) ? decoder.release() : nullptr;
}

const RemoteH264 &dxvaVideo()
{
    static const RemoteH264 api{
        nullptr, nullptr, nullptr,
        []() -> void * {
            for (const auto &adapter : videoAdapters())
                if (auto *decoder = openDxvaDecoder(adapter))
                    return decoder;
            return nullptr;
        },
        [](void *p) { delete static_cast<Decoder *>(p); },
        [](void *p, const uint8_t *data, size_t size, RemoteSurface *out) {
            return p && static_cast<Decoder *>(p)->decode(data, size, out);
        }};
    return api;
}

} // namespace remote
