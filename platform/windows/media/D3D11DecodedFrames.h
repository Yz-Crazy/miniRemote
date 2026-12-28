#pragma once

#include "VideoAdapters.h"
#include "webrtc-m0/HardwareH264.h"

#include <d3d11.h>
#include <d3d10.h>
#include <array>
#include <memory>

namespace remote {

class D3D11DecodedFrames {
    template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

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

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> immediate_;
    ComPtr<ID3D11VideoDevice> video_;
    ComPtr<ID3D11VideoContext> context_;
    ComPtr<ID3D11VideoProcessorEnumerator> formats_;
    ComPtr<ID3D11VideoProcessor> processor_;
    std::array<Lease, 5> pool_;
    UINT width_ = 0, height_ = 0, frame_ = 0;
    const GUID *marker_ = nullptr;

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
        const bool marked = true;
        if (marker_ && FAILED(slot->rgba->SetPrivateData(*marker_, sizeof(marked), &marked)))
            return {};
        return slot;
    }

public:
    bool open(ID3D11Device *device, const GUID *marker = nullptr)
    {
        marker_ = marker;
        device_ = device;
        device_->GetImmediateContext(&immediate_);
        return SUCCEEDED(device_.As(&video_)) && SUCCEEDED(immediate_.As(&context_));
    }

    bool deliver(ID3D11Texture2D *texture, UINT index, UINT width, UINT height, RemoteSurface &out, bool hevc)
    {
        if (!validVideoSize(width, height, hevc))
            return false;
        if (width != width_ || height != height_) {
            width_ = width;
            height_ = height;
            processor_.Reset();
            formats_.Reset();
        }
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        ComPtr<ID3D11Device> owner;
        texture->GetDevice(&owner);
        if (owner.Get() != device_.Get() || desc.Format != DXGI_FORMAT_NV12 || !(desc.BindFlags & D3D11_BIND_DECODER) ||
            desc.Width < width_ || desc.Height < height_ || desc.MipLevels != 1 || index >= desc.ArraySize)
            return false;
        if (!processor_ && !prepareProcessor())
            return false;

        // Retained frames must never pin the decoder reference picture pool.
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
            immediate_->CopySubresourceRegion(slot->nv12.Get(), 0, 0, 0, 0, texture, index, &box);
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
};

} // namespace remote
