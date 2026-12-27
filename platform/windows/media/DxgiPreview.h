#pragma once

#include "api/VideoFrame.h"

#include <QRect>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

namespace remote {

// Owned by the viewer GUI thread. The child never takes focus or captures input.
class DxgiPreview final {
public:
    enum class Result { Presented, Busy, Failed };
    DxgiPreview() = default;
    DxgiPreview(const DxgiPreview &) = delete;
    DxgiPreview &operator=(const DxgiPreview &) = delete;
    ~DxgiPreview();

    bool position(HWND parent, QRect target, QRect panel, QRect menu);
    bool prepare(const VideoFrame &frame);
    HANDLE frameLatencyWaitableObject() const;
    void hide();
    QString decoderName() const { return decoder_; }
    bool needsPresent() const { return regionChanged_ || !IsWindowVisible(child_); }
    Result present(const VideoFrame &frame);

private:
    bool open(HWND parent);
    bool prepareBuffers(UINT width, UINT height);

    bool copyTexture(const VideoFrame &frame, ID3D11Texture2D *buffer);

    HWND child_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> chain_;
    Microsoft::WRL::ComPtr<IDXGISwapChain2> latencyChain_;
    HANDLE frameLatencyHandle_ = nullptr;
    QRect target_, panel_, menu_;
    bool regionChanged_ = false;
    QString decoder_ = QStringLiteral("NVDEC");
    UINT width_ = 0, height_ = 0;
};

} // namespace remote
