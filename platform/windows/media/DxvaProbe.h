#pragma once

#include "VideoAdapters.h"
#include "api/VideoQuality.h"

#include <d3d11.h>

namespace remote {

// Resource probe only. A successful allocation does not prove that the
// bitstream, frame rate or output path is usable for a negotiated stream.
inline HRESULT probeDxvaDecoder(ID3D11VideoDevice &video, const GUID &profile, VideoSize size)
{
    if (size.width <= 0 || size.height <= 0 || ((size.width | size.height) & 1))
        return E_INVALIDARG;
    const D3D11_VIDEO_DECODER_DESC desc{profile, UINT(size.width), UINT(size.height), DXGI_FORMAT_NV12};
    BOOL supported = FALSE;
    HRESULT result = video.CheckVideoDecoderFormat(&profile, desc.OutputFormat, &supported);
    if (FAILED(result))
        return result;
    if (!supported)
        return DXGI_ERROR_UNSUPPORTED;

    UINT count = 0;
    result = video.GetVideoDecoderConfigCount(&desc, &count);
    if (FAILED(result))
        return result;
    result = DXGI_ERROR_UNSUPPORTED;
    for (UINT index = 0; index < count; ++index) {
        D3D11_VIDEO_DECODER_CONFIG config{};
        const HRESULT status = video.GetVideoDecoderConfig(&desc, index, &config);
        if (FAILED(status)) {
            result = status;
            continue;
        }
        if (!config.ConfigBitstreamRaw)
            continue;
        Microsoft::WRL::ComPtr<ID3D11VideoDecoder> decoder;
        result = video.CreateVideoDecoder(&desc, &config, &decoder);
        if (SUCCEEDED(result) && decoder)
            return S_OK;
        if (SUCCEEDED(result))
            result = E_FAIL;
    }
    return result;
}

} // namespace remote
