#include "DxvaVideo.h"
#include "DxvaProbe.h"
#include "media/H264ProbeFrame.h"
#include "media/HardwareVideo.h"

#include <d3d10.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>

#include <array>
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

struct Surface {
    ComPtr<ID3D11Texture2D> nv12, rgba;
    ComPtr<ID3D11VideoProcessorInputView> input;
    ComPtr<ID3D11VideoProcessorOutputView> output;

    bool read(void *context, WriteNv12 write) const
    {
        if (!write)
            return false;
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> immediate;
        nv12->GetDevice(&device);
        device->GetImmediateContext(&immediate);
        D3D11_TEXTURE2D_DESC desc{};
        nv12->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
            return false;
        immediate->CopyResource(staging.Get(), nv12.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(immediate->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return false;
        const auto *y = static_cast<const uint8_t *>(mapped.pData);
        const bool ok = write(context, desc.Width, desc.Height, y, mapped.RowPitch,
                              y + desc.Height * mapped.RowPitch, mapped.RowPitch);
        immediate->Unmap(staging.Get(), 0);
        return ok;
    }
};

using Lease = std::shared_ptr<Surface>;

class Decoder {
    MediaFoundation mf_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> immediate_;
    ComPtr<ID3D11VideoDevice> video_;
    ComPtr<ID3D11VideoContext> context_;
    ComPtr<IMFDXGIDeviceManager> manager_;
    ComPtr<IMFTransform> transform_;
    ComPtr<ID3D11VideoProcessorEnumerator> formats_;
    ComPtr<ID3D11VideoProcessor> processor_;
    std::array<Lease, 5> pool_;
    UINT width_ = 0, height_ = 0, frame_ = 0;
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
            processor_.Reset();
            formats_.Reset();
            return true;
        }
        return false;
    }

    bool prepareProcessor()
    {
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
        desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        desc.InputWidth = desc.OutputWidth = width_;
        desc.InputHeight = desc.OutputHeight = height_;
        desc.InputFrameRate = desc.OutputFrameRate = {60, 1};
        desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        if (FAILED(video_->CreateVideoProcessorEnumerator(&desc, formats_.ReleaseAndGetAddressOf())) ||
            FAILED(video_->CreateVideoProcessor(formats_.Get(), 0, &processor_)))
            return false;
        auto *p = processor_.Get();
        const RECT rect{0, 0, LONG(width_), LONG(height_)};
        context_->VideoProcessorSetStreamFrameFormat(p, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        context_->VideoProcessorSetStreamAutoProcessingMode(p, 0, FALSE);
        context_->VideoProcessorSetStreamSourceRect(p, 0, TRUE, &rect);
        context_->VideoProcessorSetStreamDestRect(p, 0, TRUE, &rect);
        context_->VideoProcessorSetOutputTargetRect(p, TRUE, &rect);
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE yuv{}, rgb{};
        yuv.Nominal_Range = 1;
        rgb.Nominal_Range = 2;
        context_->VideoProcessorSetStreamColorSpace(p, 0, &yuv);
        context_->VideoProcessorSetOutputColorSpace(p, &rgb);
        return true;
    }

    Lease createSurface()
    {
        auto slot = std::make_shared<Surface>();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width_;
        desc.Height = height_;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input{};
        input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &slot->nv12)) ||
            FAILED(video_->CreateVideoProcessorInputView(slot->nv12.Get(), formats_.Get(), &input, &slot->input)))
            return {};
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output{};
        output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &slot->rgba)) ||
            FAILED(video_->CreateVideoProcessorOutputView(slot->rgba.Get(), formats_.Get(), &output, &slot->output)))
            return {};
        return slot;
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
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        ComPtr<ID3D11Device> owner;
        texture->GetDevice(&owner);
        if (owner.Get() != device_.Get() || desc.Format != DXGI_FORMAT_NV12 || !(desc.BindFlags & D3D11_BIND_DECODER) ||
            desc.Width < width_ || desc.Height < height_ || desc.MipLevels != 1 || index >= desc.ArraySize)
            return false;
        if (!processor_ && !prepareProcessor())
            return false;

        // Release the MFT sample immediately. Retained frames only hold our
        // own textures and never pin the decoder's reference picture pool.
        for (auto &slot : pool_) {
            if (slot && slot.use_count() != 1)
                continue;
            if (slot) {
                D3D11_TEXTURE2D_DESC current{};
                slot->nv12->GetDesc(&current);
                if (current.Width != width_ || current.Height != height_)
                    slot.reset();
            }
            if (!slot && !(slot = createSurface()))
                return false;
            const D3D11_BOX box{0, 0, 0, width_, height_, 1};
            immediate_->CopySubresourceRegion(slot->nv12.Get(), 0, 0, 0, 0, texture.Get(), index, &box);
            D3D11_VIDEO_PROCESSOR_STREAM stream{};
            stream.Enable = TRUE;
            stream.pInputSurface = slot->input.Get();
            if (FAILED(context_->VideoProcessorBlt(processor_.Get(), slot->output.Get(), frame_++, 1, &stream)))
                return false;
            out.width = width_;
            out.height = height_;
            out.handle = new Lease(slot);
            out.release = [](void *p) { delete static_cast<Lease *>(p); };
            out.read = [](void *p, void *context, WriteNv12 write) {
                return (*static_cast<Lease *>(p))->read(context, write);
            };
            out.texture = [](void *p, void *device) -> void * {
                const auto &rgba = (*static_cast<Lease *>(p))->rgba;
                ComPtr<ID3D11Device> owner;
                rgba->GetDevice(&owner);
                return !device || device == owner.Get() ? rgba.Get() : nullptr;
            };
            break;
        }
        return true;
    }

public:
    bool open(const VideoAdapter &adapter)
    {
        UINT token = 0;
        ComPtr<ID3D10Multithread> threads;
        ComPtr<IMFAttributes> attributes;
        ComPtr<IMFMediaType> input;
        if (!mf_.open() ||
            FAILED(D3D11CreateDevice(adapter.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                     &device_, nullptr, &immediate_)) ||
            FAILED(device_.As(&video_)) || FAILED(immediate_.As(&context_)) || FAILED(device_.As(&threads)) ||
            FAILED(probeDxvaDecoder(*video_.Get(), D3D11_DECODER_PROFILE_H264_VLD_NOFGT, VideoQualities[2].limit)))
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
