#pragma once

#include <d3d11_4.h>
#include <wrl/client.h>

#include <array>
#include <memory>

namespace remote {

class D3D11DesktopPool {
public:
    using Lease = std::shared_ptr<ID3D11Texture2D>;

    const char *copy(ID3D11Texture2D &source, Lease &desktop)
    {
        D3D11_TEXTURE2D_DESC desc{};
        source.GetDesc(&desc);
        if (!device_) {
            source.GetDevice(&device_);
            device_->GetImmediateContext(&context_);
            // The desktop worker and the NVENC worker share this immediate context.
            Microsoft::WRL::ComPtr<ID3D11Multithread> guard;
            if (FAILED(context_.As(&guard)))
                return "d3d11_multithread";
            guard->SetMultithreadProtected(TRUE);
            if (!guard->GetMultithreadProtected())
                return "d3d11_multithread";
            width_ = desc.Width;
            height_ = desc.Height;
        }
        if (desc.Width != width_ || desc.Height != height_)
            return "desktop_size";
        for (auto &slot : slots_) {
            // Only the capture worker creates new leases from the pool.
            if (slot && slot.use_count() != 1)
                continue;
            if (!slot) {
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = 0; // Copy destination and video processor input only.
                desc.CPUAccessFlags = 0;
                desc.MiscFlags = 0;
                ID3D11Texture2D *copy = nullptr;
                if (FAILED(device_->CreateTexture2D(&desc, nullptr, &copy)))
                    return "d3d11_texture";
                slot = Lease(copy, [](ID3D11Texture2D *texture) { texture->Release(); });
            }
            // Finish borrowing the duplication texture before ReleaseFrame.
            context_->CopyResource(slot.get(), &source);
            desktop = slot;
            return nullptr;
        }
        return "texture_pool_full";
    }

private:
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    UINT width_ = 0;
    UINT height_ = 0;
    std::array<Lease, 4> slots_;
};

} // namespace remote
