#pragma once

#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace remote {

struct VideoAdapter {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
};

inline bool sameAdapter(LUID a, LUID b)
{
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

inline std::vector<VideoAdapter> videoAdapters(HMONITOR preferred = nullptr)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    std::vector<VideoAdapter> result;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return result;
    if (!preferred)
        preferred = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    for (UINT index = 0; ; ++index) {
        VideoAdapter item;
        if (FAILED(factory->EnumAdapters1(index, &item.adapter)))
            break;
        if (FAILED(item.adapter->GetDesc1(&item.desc)) || (item.desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
            std::any_of(result.begin(), result.end(), [&](const auto &other) {
                return sameAdapter(item.desc.AdapterLuid, other.desc.AdapterLuid);
            }))
            continue;

        bool ownsDisplay = false;
        for (UINT n = 0; ; ++n) {
            ComPtr<IDXGIOutput> output;
            if (FAILED(item.adapter->EnumOutputs(n, &output)))
                break;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop && desc.Monitor == preferred) {
                ownsDisplay = true;
                break;
            }
        }
        result.insert(ownsDisplay ? result.begin() : result.end(), std::move(item));
    }
    return result;
}

} // namespace remote
