#pragma once

#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace remote {

// Mark the source on the texture without extending the RTC DLL's frame ABI.
inline constexpr GUID FFmpegTextureId{0x9b740ebd, 0x96da, 0x41bb, {0xa4, 0xe9, 0xf3, 0xe7, 0xd9, 0x18, 0xd6, 0x11}};
inline constexpr GUID AmfTextureId{0xb0df04d7, 0x9577, 0x4678, {0xa8, 0xde, 0xf3, 0x2b, 0xb5, 0xee, 0xda, 0xb8}};
inline constexpr GUID OneVplTextureId{0x4855d2ad, 0x62c4, 0x486f, {0xb4, 0x5c, 0x97, 0x72, 0xb2, 0x68, 0xa6, 0xee}};

struct VideoAdapter {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    UINT dxgiIndex = 0;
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

        item.dxgiIndex = index;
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
