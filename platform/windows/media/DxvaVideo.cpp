#include "DxvaVideo.h"
#include "D3D11DecodedFrames.h"
#include "DxvaProbe.h"
#ifdef MINIREMOTE_HAS_VPL
#include "IntelVideo.h"
#endif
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
            if (!validH264Size(w, h) || FAILED(transform_->SetOutputType(0, type.Get(), 0)) ||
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
        return frames_.deliver(texture.Get(), index, width_, height_, out);
    }

public:
    bool open(const VideoAdapter &adapter)
    {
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
            FAILED(probeDxvaDecoder(*video.Get(), D3D11_DECODER_PROFILE_H264_VLD_NOFGT, VideoQualities[2].limit)))
            return false;
        threads->SetMultithreadProtected(TRUE);
        if (FAILED(mf_.manager(&token, &manager_)) || FAILED(manager_->ResetDevice(device_.Get(), token)) ||
            FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform_))) ||
            FAILED(transform_->GetAttributes(&attributes)) || !MFGetAttributeUINT32(attributes.Get(), MF_SA_D3D11_AWARE, 0) ||
            FAILED(attributes->SetUINT32(MF_LOW_LATENCY, TRUE)) ||
            FAILED(transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager_.Get()))) ||
            FAILED(mf_.type(&input)) || FAILED(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
            FAILED(input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264)) ||
            FAILED(input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) ||
            FAILED(MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, 1920, 1080)) ||
            FAILED(MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, 60, 1)) ||
            FAILED(transform_->SetInputType(0, input.Get(), 0)) || !configureOutput())
            return false;
        return SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
               SUCCEEDED(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    }

    bool verify()
    {
        RemoteSurface frame{};
        if (!decode(RedIdr320x180, sizeof(RedIdr320x180), &frame) || !frame.handle)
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

struct Receiver {
    const RemoteH264 &api;
    void *decoder;

    ~Receiver() { api.closeDecoder(decoder); }
};

} // namespace

void *openDxvaDecoder(const VideoAdapter &adapter)
{
    auto decoder = std::make_unique<Decoder>();
    return decoder->open(adapter) ? decoder.release() : nullptr;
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

void *openNvdec(const VideoAdapter &adapter);

const RemoteH264 &windowsH264Receiver()
{
    static const RemoteH264 api{
        nullptr, nullptr, nullptr,
        []() -> void * {
            for (const auto &adapter : videoAdapters()) {
                if (adapter.desc.VendorId == 0x10de) {
                    if (auto *decoder = openNvdec(adapter))
                        return new Receiver{hardwareVideo(), decoder};
                }
#ifdef MINIREMOTE_HAS_VPL
                if (adapter.desc.VendorId == 0x8086) {
                    if (auto *decoder = openIntelDecoder(adapter))
                        return new Receiver{intelVideo(), decoder};
                }
#endif
                auto decoder = std::make_unique<Decoder>();
                if (decoder->open(adapter) && decoder->verify())
                    return new Receiver{dxvaVideo(), decoder.release()};
            }
            return nullptr;
        },
        [](void *p) { delete static_cast<Receiver *>(p); },
        [](void *p, const uint8_t *data, size_t size, RemoteSurface *out) {
            const auto *receiver = static_cast<Receiver *>(p);
            return receiver && receiver->api.decode(receiver->decoder, data, size, out);
        }};
    return api;
}

} // namespace remote
