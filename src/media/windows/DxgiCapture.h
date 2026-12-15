#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <functional>

namespace remote {

class DxgiCapture final
{
public:
    struct Result {
        HRESULT code;
        const char *operation;
    };

    struct Source {
        DXGI_ADAPTER_DESC1 adapter{};
        DXGI_OUTPUT_DESC output{};
        DXGI_OUTDUPL_DESC duplication{};
    };

    using FrameCallback = std::function<void(ID3D11Texture2D &, const DXGI_OUTDUPL_FRAME_INFO &)>;

    DxgiCapture() = default;
    DxgiCapture(const DxgiCapture &) = delete;
    DxgiCapture &operator=(const DxgiCapture &) = delete;

    Result open(const wchar_t *displayName = nullptr);
    Result withFrame(UINT timeoutMs, const FrameCallback &useBorrowedTexture);
    const Source &source() const { return source_; }

private:
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    Source source_;
};

}
