#include "DxgiCapture.h"

#include <cwchar>
#include <utility>

namespace remote {
namespace {

using Microsoft::WRL::ComPtr;

class FrameLease final
{
public:
    explicit FrameLease(const ComPtr<IDXGIOutputDuplication> &duplication) : duplication_(duplication) {}
    FrameLease(const FrameLease &) = delete;
    FrameLease &operator=(const FrameLease &) = delete;

    ~FrameLease()
    {
        if (duplication_)
            release();
    }

    HRESULT release()
    {
        auto duplication = std::move(duplication_);
        return duplication->ReleaseFrame();
    }

private:
    ComPtr<IDXGIOutputDuplication> duplication_;
};

}

DxgiCapture::Result DxgiCapture::open(const wchar_t *displayName)
{
    duplication_.Reset();
    device_.Reset();
    source_ = {};

    ComPtr<IDXGIFactory1> factory;
    HRESULT result = CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
    if (FAILED(result))
        return {result, "CreateDXGIFactory1"};

    const HMONITOR primaryMonitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    for (UINT adapterIndex = 0; ; ++adapterIndex) {
        ComPtr<IDXGIAdapter1> adapter;
        result = factory->EnumAdapters1(adapterIndex, adapter.GetAddressOf());
        if (result == DXGI_ERROR_NOT_FOUND)
            return {result, "find_display"};
        if (FAILED(result))
            return {result, "EnumAdapters1"};

        for (UINT outputIndex = 0; ; ++outputIndex) {
            ComPtr<IDXGIOutput> output;
            result = adapter->EnumOutputs(outputIndex, output.GetAddressOf());
            if (result == DXGI_ERROR_NOT_FOUND)
                break;
            if (FAILED(result))
                return {result, "EnumOutputs"};

            Source selected;
            result = output->GetDesc(&selected.output);
            if (FAILED(result))
                return {result, "IDXGIOutput::GetDesc"};
            if (!selected.output.AttachedToDesktop)
                continue;
            const bool matches = displayName ? std::wcscmp(displayName, selected.output.DeviceName) == 0
                                             : selected.output.Monitor == primaryMonitor;
            if (!matches)
                continue;

            result = adapter->GetDesc1(&selected.adapter);
            if (FAILED(result))
                return {result, "IDXGIAdapter1::GetDesc1"};
            ComPtr<IDXGIOutput1> output1;
            result = output.As(&output1);
            if (FAILED(result))
                return {result, "QueryInterface(IDXGIOutput1)"};
            ComPtr<ID3D11Device> device;
            result = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                       D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, nullptr);
            if (FAILED(result))
                return {result, "D3D11CreateDevice"};
            ComPtr<IDXGIOutputDuplication> duplication;
            result = output1->DuplicateOutput(device.Get(), duplication.GetAddressOf());
            if (FAILED(result))
                return {result, "DuplicateOutput"};

            duplication->GetDesc(&selected.duplication);
            device_ = std::move(device);
            duplication_ = std::move(duplication);
            source_ = selected;
            return {S_OK, nullptr};
        }
    }
}

DxgiCapture::Result DxgiCapture::withFrame(UINT timeoutMs, const FrameCallback &useBorrowedTexture)
{
    if (!duplication_ || !useBorrowedTexture)
        return {E_INVALIDARG, "withFrame"};

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    ComPtr<IDXGIResource> resource;
    HRESULT result = duplication_->AcquireNextFrame(timeoutMs, &frameInfo, resource.GetAddressOf());
    if (FAILED(result))
        return {result, "AcquireNextFrame"};

    FrameLease frameLease(duplication_);
    {
        ComPtr<IDXGIResource> acquired = std::move(resource);
        ComPtr<ID3D11Texture2D> texture;
        result = acquired.As(&texture);
        if (FAILED(result))
            return {result, "QueryInterface(ID3D11Texture2D)"};
        useBorrowedTexture(*texture.Get(), frameInfo);
    }
    result = frameLease.release();
    return {result, FAILED(result) ? "ReleaseFrame" : nullptr};
}

}
