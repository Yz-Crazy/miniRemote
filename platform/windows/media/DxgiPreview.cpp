#include "DxgiPreview.h"
#include "VideoAdapters.h"

namespace remote {
using Microsoft::WRL::ComPtr;
namespace {
constexpr UINT SwapChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
}

DxgiPreview::~DxgiPreview()
{
    if (frameLatencyHandle_)
        CloseHandle(frameLatencyHandle_);
    latencyChain_.Reset();
    chain_.Reset();
    if (child_ && IsWindow(child_))
        DestroyWindow(child_);
}

void DxgiPreview::hide()
{
    if (child_)
        ShowWindow(child_, SW_HIDE);
}

bool DxgiPreview::open(HWND parent)
{
    child_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, L"STATIC", L"miniRemote.DXGI",
                            WS_CHILD | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, 1, 1, parent,
                            nullptr, GetModuleHandleW(nullptr), nullptr);
    return child_ != nullptr;
}

bool DxgiPreview::position(HWND parent, QRect target, QRect panel, QRect menu)
{
    if (!parent || target.isEmpty() || (!child_ && !open(parent)) || GetParent(child_) != parent)
        return false;
    if (target == target_ && panel == panel_ && menu == menu_)
        return true;
    if (target != target_ && !SetWindowPos(child_, HWND_TOP, target.x(), target.y(), target.width(),
                                           target.height(), SWP_NOACTIVATE))
        return false;

    // The child sits above the Qt scene graph. Cut out local popups in physical pixels.
    HRGN region = CreateRectRgn(0, 0, target.width(), target.height());
    if (!region)
        return false;
    for (auto area : {panel, menu}) {
        if (!area.intersects(target))
            continue;
        area.translate(-target.topLeft());
        HRGN hole = CreateRectRgn(area.x(), area.y(), area.right() + 1, area.bottom() + 1);
        const bool ok = hole && CombineRgn(region, region, hole, RGN_DIFF) != ERROR;
        if (hole)
            DeleteObject(hole);
        if (!ok) {
            DeleteObject(region);
            return false;
        }
    }
    if (!SetWindowRgn(child_, region, TRUE)) {
        DeleteObject(region);
        return false;
    }
    target_ = target;
    panel_ = panel;
    menu_ = menu;
    // Newly exposed pixels need a successful Present even when the video is paused.
    regionChanged_ = true;
    return true;
}

bool DxgiPreview::prepareBuffers(UINT width, UINT height)
{
    if (!chain_) {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(device_.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
            return false;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width;
        desc.Height = height;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.Flags = SwapChainFlags;
        if (FAILED(factory->CreateSwapChainForHwnd(device_.Get(), child_, &desc, nullptr, nullptr, &chain_)) ||
            FAILED(chain_.As(&latencyChain_)) || FAILED(latencyChain_->SetMaximumFrameLatency(1)))
            return false;
    } else if ((width != width_ || height != height_) &&
               FAILED(chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, SwapChainFlags))) {
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

bool DxgiPreview::copyTexture(const VideoFrame &frame, ID3D11Texture2D *buffer)
{
    auto *source = static_cast<ID3D11Texture2D *>(frame.getNativeResource(frame.context, device_.Get()));
    if (!source)
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    ComPtr<ID3D11Device> owner;
    source->GetDevice(&owner);
    if (owner.Get() != device_.Get() || desc.Width != width_ || desc.Height != height_ ||
        desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.MipLevels != 1 || desc.ArraySize != 1 ||
        desc.SampleDesc.Count != 1)
        return false;
    context_->CopyResource(buffer, source);
    return true;
}

bool DxgiPreview::prepare(const VideoFrame &frame)
{
    if (!frame.isValid() || !frame.getNativeResource || !child_)
        return false;
    if (!device_) {
        // Use the supplied multithread-protected device
        // directly so the RGBA blit and swap chain never cross adapters.
        if (auto *texture = static_cast<ID3D11Texture2D *>(frame.getNativeResource(frame.context, nullptr))) {
            texture->GetDevice(&device_);
            device_->GetImmediateContext(&context_);
            const auto marked = [texture](const GUID &id) {
                bool value = false;
                UINT bytes = sizeof(value);
                return SUCCEEDED(texture->GetPrivateData(id, &bytes, &value)) && value;
            };
            decoder_ = marked(FFmpegTextureId) ? QStringLiteral("FFmpeg")
                       : marked(AmfTextureId) ? QStringLiteral("AMF")
                       : marked(OneVplTextureId) ? QStringLiteral("oneVPL") : QStringLiteral("DXVA");
        }
    }
    if (!device_) {
        // Bind the swap chain to the adapter accepted by the actual decoder.
        const auto monitor = MonitorFromWindow(GetParent(child_), MONITOR_DEFAULTTOPRIMARY);
        for (const auto &adapter : videoAdapters(monitor)) {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            if (FAILED(D3D11CreateDevice(adapter.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                         D3D11_SDK_VERSION, &device, nullptr, &context)) ||
                !frame.getNativeResource(frame.context, device.Get()))
                continue;
            device_ = std::move(device);
            context_ = std::move(context);
            break;
        }
    }
    if (!device_ || !prepareBuffers(frame.width, frame.height))
        return false;
    if (!frameLatencyHandle_)
        frameLatencyHandle_ = latencyChain_->GetFrameLatencyWaitableObject();
    return frameLatencyHandle_ != nullptr;
}

HANDLE DxgiPreview::frameLatencyWaitableObject() const
{
    return frameLatencyHandle_;
}

DxgiPreview::Result DxgiPreview::present(const VideoFrame &frame)
{
    if (!device_ || !frame.isValid() || !frame.getNativeResource || !prepareBuffers(frame.width, frame.height))
        return Result::Failed;
    ComPtr<ID3D11Texture2D> buffer;
    if (FAILED(chain_->GetBuffer(0, IID_PPV_ARGS(&buffer))) || !copyTexture(frame, buffer.Get()))
        return Result::Failed;
    const auto result = chain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING || result == DXGI_STATUS_OCCLUDED)
        return Result::Busy;
    if (result != S_OK)
        return Result::Failed;
    regionChanged_ = false;
    if (!IsWindowVisible(child_))
        ShowWindow(child_, SW_SHOWNOACTIVATE);
    return Result::Presented;
}

} // namespace remote
