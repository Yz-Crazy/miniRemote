#pragma once

#include <d3d11.h>
#include <wrl/client.h>

namespace remote {

// Lives on the encoder thread. One output is sufficient because NVENC is
// synchronous and the previous bitstream is drained before the next blit.
class D3D11Nv12 {
public:
    bool open(ID3D11Texture2D *source, UINT width, UINT height, UINT fps)
    {
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        if (!desc.Width || !desc.Height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
            desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1)
            return false;
        source->GetDevice(&device_);
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate;
        device_->GetImmediateContext(&immediate);
        if (FAILED(device_.As(&video_)) || FAILED(immediate.As(&context_)))
            return false;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputWidth = desc.Width;
        content.InputHeight = desc.Height;
        content.OutputWidth = width;
        content.OutputHeight = height;
        content.InputFrameRate = content.OutputFrameRate = {fps, 1};
        content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        UINT input = 0, output = 0;
        if (FAILED(video_->CreateVideoProcessorEnumerator(&content, &formats_)) ||
            FAILED(formats_->CheckVideoProcessorFormat(desc.Format, &input)) ||
            !(input & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
            FAILED(formats_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &output)) ||
            !(output & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) ||
            FAILED(video_->CreateVideoProcessor(formats_.Get(), 0, &processor_)))
            return false;

        D3D11_TEXTURE2D_DESC target{};
        target.Width = width;
        target.Height = height;
        target.MipLevels = target.ArraySize = target.SampleDesc.Count = 1;
        target.Format = DXGI_FORMAT_NV12;
        target.BindFlags = D3D11_BIND_RENDER_TARGET;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view{};
        view.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(device_->CreateTexture2D(&target, nullptr, &nv12_)) ||
            FAILED(video_->CreateVideoProcessorOutputView(nv12_.Get(), formats_.Get(), &view, &output_)))
            return false;
        const RECT src{0, 0, LONG(desc.Width), LONG(desc.Height)};
        const RECT dst{0, 0, LONG(width), LONG(height)};
        auto *processor = processor_.Get();
        context_->VideoProcessorSetStreamFrameFormat(processor, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        context_->VideoProcessorSetStreamAutoProcessingMode(processor, 0, FALSE);
        context_->VideoProcessorSetStreamSourceRect(processor, 0, TRUE, &src);
        context_->VideoProcessorSetStreamDestRect(processor, 0, TRUE, &dst);
        context_->VideoProcessorSetOutputTargetRect(processor, TRUE, &dst);
        // Match libyuv ARGBToI420: full-range RGB to limited-range BT.601.
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{}, yuv{};
        rgb.Nominal_Range = 2;
        yuv.Nominal_Range = 1;
        context_->VideoProcessorSetStreamColorSpace(processor, 0, &rgb);
        context_->VideoProcessorSetOutputColorSpace(processor, &yuv);
        return true;
    }

    bool convert(ID3D11Texture2D *source)
    {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC view{};
        view.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> input;
        if (FAILED(video_->CreateVideoProcessorInputView(source, formats_.Get(), &view, &input)))
            return false;
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = input.Get();
        return SUCCEEDED(context_->VideoProcessorBlt(processor_.Get(), output_.Get(), index_++, 1, &stream));
    }

    ID3D11Device *device() const { return device_.Get(); }
    ID3D11Texture2D *output() const { return nv12_.Get(); }

private:
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> context_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> formats_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> output_;
    UINT index_ = 0;
};

} // namespace remote
