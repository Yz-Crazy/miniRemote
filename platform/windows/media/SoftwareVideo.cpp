#include "SoftwareVideo.h"
#include "VideoAdapters.h"
#include "media/H264ProbeFrame.h"
#include "api/VideoQuality.h"

#include <d3d11.h>
#include <d3d10.h>
#include <wels/codec_api.h>
#include <wels/codec_ver.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

#include <array>
#include <cstring>
#include <memory>
#include <vector>

namespace remote {
namespace {

using Microsoft::WRL::ComPtr;
constexpr auto Base = VideoQualities[0];
static_assert(OPENH264_MAJOR == 2 && OPENH264_MINOR == 6 && OPENH264_REVISION == 0);

bool validSize(int w, int h, int level)
{
    if (!level)
        return validH264Size(w, h) && w <= Base.limit.width && h <= Base.limit.height;
    return validVideoSize(w, h, level >= 51);
}

// Never resolve optional codecs from the working directory or PATH.
struct Module {
    explicit Module(const wchar_t *name)
        : handle(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
    Module(const Module &) = delete;
    ~Module() { if (handle) FreeLibrary(handle); }
    template<class T> T load(const char *name) const
    {
        return handle ? reinterpret_cast<T>(GetProcAddress(handle, name)) : nullptr;
    }
    HMODULE handle;
};

class Encoder {
    Module module_{L"openh264-2.6.0-win64.dll"};
    decltype(&WelsDestroySVCEncoder) destroy_ = module_.load<decltype(destroy_)>("WelsDestroySVCEncoder");
    ISVCEncoder *encoder_ = nullptr;
    SSourcePicture picture_{};
    int fps_ = 0, level_ = 42, maxFps_ = 30;
    uint32_t maxBitrate_ = Base.maxBitrate;
    uint32_t bitrate_ = 0;
    std::vector<uint8_t> planes_, packet_;

    bool collect(const SFrameBSInfo &bits, bool key)
    {
        if (bits.iLayerNum < 1 || bits.iLayerNum > MAX_LAYER_NUM_OF_FRAME ||
            bits.iFrameSizeInBytes < 1 || size_t(bits.iFrameSizeInBytes) > MaxH264FrameBytes)
            return false;
        packet_.clear();
        bool sps = false, pps = false, idr = false;
        for (int n = 0; n < bits.iLayerNum; ++n) {
            const auto &layer = bits.sLayerInfo[n];
            if (!layer.pBsBuf || !layer.pNalLengthInByte || layer.iNalCount < 1 ||
                layer.iNalCount > MAX_NAL_UNITS_IN_LAYER)
                return false;
            const auto *nal = layer.pBsBuf;
            for (int i = 0; i < layer.iNalCount; ++i) {
                const int len = layer.pNalLengthInByte[i];
                if (len < 5 || size_t(len) > size_t(bits.iFrameSizeInBytes) - packet_.size() ||
                    nal[0] || nal[1] || nal[2] || nal[3] != 1)
                    return false;
                const int type = nal[4] & 31;
                if (type == 7) {
                    // Check the emitted Constrained High SPS, not just the requested level.
                    if (len < 8 || nal[5] != 100 || nal[6] != 0x0c || nal[7] != level_)
                        return false;
                    sps = true;
                }
                pps |= type == 8;
                idr |= type == 5;
                packet_.insert(packet_.end(), nal, nal + len);
                nal += len;
            }
        }
        return packet_.size() == size_t(bits.iFrameSizeInBytes) && key == idr && (!key || (sps && pps));
    }

public:
    ~Encoder()
    {
        if (encoder_) {
            if (fps_)
                encoder_->Uninitialize();
            destroy_(encoder_);
        }
    }

    bool open(int w, int h, int fps, uint32_t rate, int level = 0)
    {
        if (level) {
            if (fps != 30 && fps != 60)
                return false;
            level_ = avcLevelIdc(w, h, fps);
            if (!level_ || level_ > level)
                return false;
            maxFps_ = fps;
            maxBitrate_ = validH264Size(w, h) ? 8'000'000u : 40'000'000u;
        }
        const auto version = module_.load<decltype(&WelsGetCodecVersion)>("WelsGetCodecVersion");
        if (!version)
            return false;
        const auto loaded = version();
        if (loaded.uMajor != OPENH264_MAJOR || loaded.uMinor != OPENH264_MINOR ||
            loaded.uRevision != OPENH264_REVISION)
            return false;
        auto create = module_.load<decltype(&WelsCreateSVCEncoder)>("WelsCreateSVCEncoder");
        if (!validSize(w, h, level) || fps < 1 || fps > maxFps_ || !rate || rate > maxBitrate_ ||
            !create || !destroy_ || create(&encoder_) || !encoder_)
            return false;
        SEncParamExt opts{};
        if (encoder_->GetDefaultParams(&opts))
            return false;
        opts.iUsageType = CAMERA_VIDEO_REAL_TIME;
        opts.iPicWidth = w;
        opts.iPicHeight = h;
        opts.iTargetBitrate = int(rate);
        opts.iMaxBitrate = int(maxBitrate_);
        opts.fMaxFrameRate = float(fps);
        opts.iRCMode = RC_BITRATE_MODE;
        // The V6 bridge requires a complete access unit for each accepted input.
        opts.bEnableFrameSkip = false;
        opts.bFixRCOverShoot = true;
        opts.iSpatialLayerNum = opts.iTemporalLayerNum = 1;
        opts.iMultipleThreadIdc = 1;
        opts.iEntropyCodingModeFlag = 1;
        auto &layer = opts.sSpatialLayers[0];
        layer.iVideoWidth = w;
        layer.iVideoHeight = h;
        layer.iSpatialBitrate = int(rate);
        layer.iMaxSpatialBitrate = int(maxBitrate_);
        layer.fFrameRate = float(fps);
        layer.uiProfileIdc = PRO_HIGH;
        layer.uiLevelIdc = static_cast<ELevelIdc>(level_);
        if (encoder_->InitializeExt(&opts))
            return false;
        fps_ = fps;
        SEncParamExt actual{};
        if (encoder_->GetOption(ENCODER_OPTION_SVC_ENCODE_PARAM_EXT, &actual) ||
            actual.iPicWidth != w || actual.iPicHeight != h || actual.fMaxFrameRate != float(fps) ||
            actual.sSpatialLayers[0].fFrameRate != float(fps) || actual.sSpatialLayers[0].uiLevelIdc != level_)
            return false;
        bitrate_ = rate;
        const int area = w * h;
        // FillNv12 writes Y directly into the I420 input. Only chroma needs splitting.
        planes_.resize(area * 2, 128);
        picture_.iColorFormat = videoFormatI420;
        picture_.iPicWidth = w;
        picture_.iPicHeight = h;
        picture_.iStride[0] = w;
        picture_.iStride[1] = picture_.iStride[2] = w / 2;
        picture_.pData[0] = planes_.data();
        picture_.pData[1] = planes_.data() + area;
        picture_.pData[2] = picture_.pData[1] + area / 4;
        return true;
    }

    bool encode(int fps, uint32_t rate, bool key, void *ctx, FillNv12 fill, WriteH264 write)
    {
        // WebRTC reports measured input cadence here (occasionally 32 for a
        // 30 fps stream). This is not a request to raise the negotiated tier.
        if (!fill || !write || fps < 1 || fps > 60 || !rate || rate > maxBitrate_)
            return false;
        fps = std::min(fps, maxFps_);
        if (fps != fps_) {
            float value = float(fps);
            if (encoder_->SetOption(ENCODER_OPTION_FRAME_RATE, &value))
                return false;
            fps_ = fps;
        }
        if (rate != bitrate_) {
            SBitrateInfo value{SPATIAL_LAYER_ALL, int(rate)};
            if (encoder_->SetOption(ENCODER_OPTION_BITRATE, &value))
                return false;
            bitrate_ = rate;
        }
        const int w = picture_.iPicWidth, samples = w * picture_.iPicHeight / 4;
        auto *uv = picture_.pData[2] + samples;
        if (!fill(ctx, picture_.pData[0], w, uv, w))
            return false;
        for (int i = 0; i < samples; ++i) {
            picture_.pData[1][i] = uv[2 * i];
            picture_.pData[2][i] = uv[2 * i + 1];
        }
        if (key && encoder_->ForceIntraFrame(true))
            return false;
        SFrameBSInfo bits{};
        picture_.uiTimeStamp += 1000 / fps;
        if (encoder_->EncodeFrame(&picture_, &bits))
            return false;
        const bool idr = bits.eFrameType == videoFrameTypeIDR;
        return (!key || idr) && collect(bits, idr) && write(ctx, packet_.data(), packet_.size(), idr);
    }
};

struct Surface {
    ComPtr<ID3D11Texture2D> texture;
    std::vector<uint8_t> nv12;
    int width = 0, height = 0;
};

using Lease = std::shared_ptr<Surface>;

static_assert(LIBAVCODEC_VERSION_MAJOR == 62 && LIBAVUTIL_VERSION_MAJOR == 60 && LIBSWSCALE_VERSION_MAJOR == 9);

class Decoder {
    Module util_{L"avutil-60.dll"}, codec_{L"avcodec-62.dll"}, scale_{L"swscale-9.dll"};
#define ENTRY(lib, symbol) decltype(&::symbol) symbol = lib.load<decltype(&::symbol)>(#symbol)
    ENTRY(codec_, avcodec_find_decoder);
    ENTRY(codec_, avcodec_alloc_context3);
    ENTRY(codec_, avcodec_open2);
    ENTRY(codec_, avcodec_free_context);
    ENTRY(codec_, avcodec_send_packet);
    ENTRY(codec_, avcodec_receive_frame);
    ENTRY(codec_, avcodec_flush_buffers);
    ENTRY(codec_, av_packet_alloc);
    ENTRY(codec_, av_new_packet);
    ENTRY(codec_, av_packet_unref);
    ENTRY(codec_, av_packet_free);
    ENTRY(util_, av_frame_alloc);
    ENTRY(util_, av_frame_free);
    ENTRY(scale_, sws_getCachedContext);
    ENTRY(scale_, sws_freeContext);
    ENTRY(scale_, sws_setColorspaceDetails);
    ENTRY(scale_, sws_getCoefficients);
    ENTRY(scale_, sws_scale);
#undef ENTRY
    int level_ = 0;
    AVCodecContext *context_ = nullptr;
    AVPacket *packet_ = nullptr;
    AVFrame *frame_ = nullptr;
    SwsContext *converter_ = nullptr;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> immediate_;
    std::array<Lease, 5> pool_;
    std::vector<uint8_t> rgba_;

    bool display()
    {
        for (const auto &adapter : videoAdapters()) {
            ComPtr<ID3D10Multithread> threads;
            if (FAILED(D3D11CreateDevice(adapter.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                         nullptr, 0, D3D11_SDK_VERSION, device_.ReleaseAndGetAddressOf(), nullptr,
                                         immediate_.ReleaseAndGetAddressOf())) || FAILED(device_.As(&threads)))
                continue;
            threads->SetMultithreadProtected(TRUE);
            return true;
        }
        return false;
    }

    bool upload(Surface &slot)
    {
        const int w = frame_->width, h = frame_->height;
        if (!slot.texture || slot.width != w || slot.height != h) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = w;
            desc.Height = h;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            constexpr bool software = true;
            ComPtr<ID3D11Texture2D> texture;
            if (FAILED(device_->CreateTexture2D(&desc, nullptr, &texture)) ||
                FAILED(texture->SetPrivateData(FFmpegTextureId, sizeof(software), &software)))
                return false;
            slot.texture = std::move(texture);
            slot.width = w;
            slot.height = h;
            slot.nv12.resize(w * h * 3 / 2);
        }
        converter_ = sws_getCachedContext(converter_, w, h, AV_PIX_FMT_YUV420P, w, h, AV_PIX_FMT_RGBA,
                                          SWS_BILINEAR, nullptr, nullptr, nullptr);
        const int *matrix = sws_getCoefficients(frame_->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_ITU601);
        const bool full = frame_->color_range == AVCOL_RANGE_JPEG || frame_->format == AV_PIX_FMT_YUVJ420P;
        if (!converter_ || !matrix || sws_setColorspaceDetails(converter_, matrix, full, matrix, 1, 0, 1 << 16, 1 << 16) < 0)
            return false;
        rgba_.resize(w * h * 4 + AV_INPUT_BUFFER_PADDING_SIZE);
        uint8_t *output[4]{rgba_.data()};
        const int stride[4]{w * 4};
        if (sws_scale(converter_, frame_->data, frame_->linesize, 0, h, output, stride) != h)
            return false;
        immediate_->UpdateSubresource(slot.texture.Get(), 0, nullptr, rgba_.data(), w * 4, 0);
        for (int y = 0; y < h; ++y)
            std::memcpy(slot.nv12.data() + w * y, frame_->data[0] + y * frame_->linesize[0], w);
        for (int y = 0; y < h / 2; ++y) {
            auto *uv = slot.nv12.data() + (h + y) * w;
            for (int x = 0; x < w / 2; ++x) {
                uv[2 * x] = frame_->data[1][y * frame_->linesize[1] + x];
                uv[2 * x + 1] = frame_->data[2][y * frame_->linesize[2] + x];
            }
        }
        return true;
    }

public:
    ~Decoder()
    {
        if (converter_) sws_freeContext(converter_);
        if (frame_) av_frame_free(&frame_);
        if (packet_) av_packet_free(&packet_);
        if (context_) avcodec_free_context(&context_);
    }

    bool open(int level = 0)
    {
        level_ = level;
        if (!avcodec_find_decoder || !avcodec_alloc_context3 || !avcodec_open2 || !avcodec_free_context ||
            !avcodec_send_packet || !avcodec_receive_frame || !avcodec_flush_buffers || !av_packet_alloc ||
            !av_new_packet || !av_packet_unref || !av_packet_free || !av_frame_alloc || !av_frame_free ||
            !sws_getCachedContext || !sws_freeContext || !sws_setColorspaceDetails || !sws_getCoefficients || !sws_scale)
            return false;
        const auto codecVersion = codec_.load<decltype(&::avcodec_version)>("avcodec_version");
        const auto utilVersion = util_.load<decltype(&::avutil_version)>("avutil_version");
        const auto scaleVersion = scale_.load<decltype(&::swscale_version)>("swscale_version");
        if (!codecVersion || !utilVersion || !scaleVersion || codecVersion() != LIBAVCODEC_VERSION_INT ||
            utilVersion() != LIBAVUTIL_VERSION_INT || scaleVersion() != LIBSWSCALE_VERSION_INT)
            return false;
        const auto *decoder = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (!decoder || !(context_ = avcodec_alloc_context3(decoder)) || !(packet_ = av_packet_alloc()) ||
            !(frame_ = av_frame_alloc()) || !display())
            return false;
        context_->thread_count = 1;
        const auto limit = level >= 51 ? VideoQualities[Uhd30Tier].limit : level ? VideoQualities[2].limit : Base.limit;
        context_->max_pixels = limit.width * (limit.height + 32);
        context_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        context_->err_recognition = AV_EF_EXPLODE;
        if (avcodec_open2(context_, decoder, nullptr) < 0)
            return false;
        RemoteSurface probe{};
        if (!decode(RedIdr320x180, sizeof(RedIdr320x180), &probe) || !probe.handle)
            return false;
        const bool valid = probe.width == 320 && probe.height == 180 && probe.texture(probe.handle, nullptr);
        probe.release(probe.handle);
        avcodec_flush_buffers(context_);
        return valid;
    }

    int probeSizes()
    {
        int sizes = 0;
        for (int tier = 0; tier <= LastTier; ++tier) {
            const auto &q = VideoQualities[tier];
            if (q.fps != 30)
                continue;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = q.limit.width;
            desc.Height = q.limit.height;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> texture;
            if (SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &texture)))
                sizes |= 1 << tier;
        }
        return sizes;
    }

    bool decode(const uint8_t *data, size_t size, RemoteSurface *out)
    {
        if (!out || !data || size < 5 || size > MaxH264FrameBytes)
            return false;
        *out = {};
        // av_new_packet also supplies the required zero padding after the access unit.
        if (av_new_packet(packet_, int(size)) < 0)
            return false;
        std::memcpy(packet_->data, data, size);
        const int sent = avcodec_send_packet(context_, packet_);
        av_packet_unref(packet_);
        if (sent < 0 || avcodec_receive_frame(context_, frame_) < 0 || !validSize(frame_->width, frame_->height, level_) ||
            (level_ && (context_->profile != AV_PROFILE_H264_HIGH || context_->level <= 0 || context_->level > level_)) ||
            (frame_->format != AV_PIX_FMT_YUV420P && frame_->format != AV_PIX_FMT_YUVJ420P) ||
            (frame_->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_INTERLACED)) || frame_->decode_error_flags)
            return false;
        for (auto &slot : pool_) {
            if (slot && slot.use_count() != 1)
                continue;
            if (!slot)
                slot = std::make_shared<Surface>();
            if (!upload(*slot))
                return false;
            out->width = slot->width;
            out->height = slot->height;
            out->handle = new Lease(slot);
            out->release = [](void *p) { delete static_cast<Lease *>(p); };
            out->read = [](void *p, void *context, WriteNv12 write) {
                const auto &s = **static_cast<Lease *>(p);
                return write && write(context, s.width, s.height, s.nv12.data(), s.width,
                                      s.nv12.data() + s.width * s.height, s.width);
            };
            out->texture = [](void *p, void *device) -> void * {
                auto *texture = (*static_cast<Lease *>(p))->texture.Get();
                ComPtr<ID3D11Device> owner;
                texture->GetDevice(&owner);
                return !device || device == owner.Get() ? texture : nullptr;
            };
            break;
        }
        return true;
    }
};

} // namespace

template<int Level>
static const RemoteH264 &softwareApi()
{
    static const RemoteH264 api{
        [](int w, int h, int fps, uint32_t rate) -> void * {
            auto encoder = std::make_unique<Encoder>();
            return encoder->open(w, h, fps, rate, Level) ? encoder.release() : nullptr;
        },
        [](void *p) { delete static_cast<Encoder *>(p); },
        [](void *p, int fps, uint32_t rate, bool key, void *context, FillNv12 fill, WriteH264 write) {
            return p && static_cast<Encoder *>(p)->encode(fps, rate, key, context, fill, write);
        },
        []() -> void * {
            auto decoder = std::make_unique<Decoder>();
            return decoder->open(Level) ? decoder.release() : nullptr;
        },
        [](void *p) { delete static_cast<Decoder *>(p); },
        [](void *p, const uint8_t *data, size_t size, RemoteSurface *out) {
            return p && static_cast<Decoder *>(p)->decode(data, size, out);
        }};
    return api;
}

const RemoteH264 &softwareVideo(int level)
{
    switch (level) {
    case 52: return softwareApi<52>();
    case 51: return softwareApi<51>();
    case 42: return softwareApi<42>();
    default: return softwareApi<0>();
    }
}

int probeSoftwareTiers(bool sending)
{
    int tiers = 0;
    if (!sending) {
        Decoder decoder;
        return decoder.open(52) ? decoder.probeSizes() : 0;
    }
    for (int tier = 0; tier <= LastTier; ++tier) {
        const auto &q = VideoQualities[tier];
        if (q.fps > 60)
            continue;
        Encoder encoder;
        if (encoder.open(q.limit.width, q.limit.height, q.fps, q.maxBitrate, 52) &&
            encoder.encode(q.fps, q.maxBitrate, true, nullptr,
                           [](void *, uint8_t *, int, uint8_t *, int) { return true; },
                           [](void *, const uint8_t *, size_t, bool key) { return key; }))
            tiers |= 1 << tier;
        if (!(tiers & 1))
            break;
    }
    return tiers;
}

bool supportsSoftwareH264(bool sending)
{
    if (!sending) {
        Decoder decoder;
        return decoder.open();
    }
    Encoder encoder;
    return encoder.open(Base.limit.width, Base.limit.height, Base.fps, Base.maxBitrate) &&
           encoder.encode(Base.fps, Base.maxBitrate, true, nullptr,
                          [](void *, uint8_t *, int, uint8_t *, int) { return true; },
                          [](void *, const uint8_t *, size_t, bool key) { return key; });
}

} // namespace remote
