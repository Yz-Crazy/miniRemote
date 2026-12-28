#include "IntelVideo.h"
#include "HevcVideo.h"
#include "media/HevcProbeFrame.h"
#include "media/HevcUnit.h"
#include "D3D11DecodedFrames.h"
#include "media/H264ProbeFrame.h"
#include "media/HardwareVideo.h"

#include <vpl/mfxvideo.h>

#include <cstdio>
#include <cstring>

namespace remote {
namespace {

using Microsoft::WRL::ComPtr;

static_assert(MFX_VERSION == 2013);

// The legacy session API also works with the Media SDK runtime on older iGPUs.
struct Dispatcher {
    HMODULE library = LoadLibraryExW(L"libvpl.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    ~Dispatcher() { if (library) FreeLibrary(library); }

    template<class T> T load(const char *name) const
    {
        return library ? reinterpret_cast<T>(GetProcAddress(library, name)) : nullptr;
    }

#define VPL_ENTRY(name, symbol) decltype(&symbol) name = load<decltype(name)>(#symbol)
    VPL_ENTRY(init, MFXInitEx);
    VPL_ENTRY(query, MFXQueryIMPL);
    VPL_ENTRY(bind, MFXVideoCORE_SetHandle);
    VPL_ENTRY(sync, MFXVideoCORE_SyncOperation);
    VPL_ENTRY(close, MFXClose);
    VPL_ENTRY(encodeInit, MFXVideoENCODE_Init);
    VPL_ENTRY(encodeParams, MFXVideoENCODE_GetVideoParam);
    VPL_ENTRY(encodeReset, MFXVideoENCODE_Reset);
    VPL_ENTRY(encode, MFXVideoENCODE_EncodeFrameAsync);
    VPL_ENTRY(encodeClose, MFXVideoENCODE_Close);
    VPL_ENTRY(setAllocator, MFXVideoCORE_SetFrameAllocator);
    VPL_ENTRY(header, MFXVideoDECODE_DecodeHeader);
    VPL_ENTRY(queryFrames, MFXVideoDECODE_QueryIOSurf);
    VPL_ENTRY(decodeInit, MFXVideoDECODE_Init);
    VPL_ENTRY(decode, MFXVideoDECODE_DecodeFrameAsync);
    VPL_ENTRY(decodeClose, MFXVideoDECODE_Close);
#undef VPL_ENTRY
};

bool accepted(mfxStatus status, const char *stage)
{
    if (status != MFX_ERR_NONE)
        std::fprintf(stderr, "oneVPL stage=%s status=%d\n", stage, int(status));
    return status == MFX_ERR_NONE;
}

struct HardwareSession {
    Dispatcher api;
    bool hevc = false;
    ComPtr<ID3D11Device> device;
    mfxSession session{};

    // Release SDK callbacks while the derived object's buffers still exist.
    void shutdown()
    {
        if (session)
            api.close(std::exchange(session, nullptr));
    }

    bool open(const VideoAdapter &adapter)
    {
        constexpr mfxIMPL devices[]{MFX_IMPL_HARDWARE, MFX_IMPL_HARDWARE2, MFX_IMPL_HARDWARE3, MFX_IMPL_HARDWARE4};
        if (adapter.desc.VendorId != 0x8086 || adapter.dxgiIndex >= std::size(devices) ||
            !api.init || !api.close || !api.bind || !api.sync || !api.query)
            return false;
        ComPtr<ID3D10Multithread> threads;
        if (FAILED(D3D11CreateDevice(adapter.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                     &device, nullptr, nullptr)) || FAILED(device.As(&threads)))
            return false;
        threads->SetMultithreadProtected(TRUE);
        mfxInitParam params{};
        params.Implementation = devices[adapter.dxgiIndex] | MFX_IMPL_VIA_D3D11;
        params.Version.Major = 1;
        params.Version.Minor = 25;
        mfxIMPL actual{};
        return accepted(api.init(params, &session), "init") && session &&
               accepted(api.bind(session, MFX_HANDLE_D3D11_DEVICE, device.Get()), "bind") &&
               api.query(session, &actual) == MFX_ERR_NONE && actual == params.Implementation;
    }

    bool wait(mfxSyncPoint point, const char *stage)
    {
        return point && accepted(api.sync(session, point, 500), stage);
    }
};

bool validRate(int fps, uint32_t bitrate)
{
    return fps >= 1 && fps <= 60 && bitrate && bitrate <= 65'535'000;
}

class Encoder : private HardwareSession {
    mfxVideoParam params_{};
    mfxFrameSurface1 surface_{};
    std::vector<mfxU8> pixels_, bytes_;
    bool ready_ = false;
    bool firstFrame_ = false;

    bool configured(mfxStatus status, const char *stage)
    {
        if (status != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM)
            return accepted(status, stage);
        // HD 630 clamps low 1080p60 CBR requests to a driver minimum.
        // Check the effective format and tier ceiling before continuing.
        mfxVideoParam active{};
        if (!api.encodeParams || api.encodeParams(session, &active) != MFX_ERR_NONE)
            return false;
        const auto &actual = active.mfx;
        const auto &wanted = params_.mfx;
        const auto &frame = actual.FrameInfo;
        const auto fps = wanted.FrameInfo.FrameRateExtN;
        const int tier = fps > 30 ? 2 : frame.CropW > 1280 || frame.CropH > 720 ? 1 : 0;
        const auto limit = hevc && wanted.CodecLevel >= MFX_LEVEL_HEVC_51
            ? std::max<unsigned>(wanted.TargetKbps, VideoQualities[tier].maxBitrate / 1000)
            : unsigned(VideoQualities[tier].maxBitrate / 1000);
        const unsigned multiplier = std::max<unsigned>(1, actual.BRCParamMultiplier);
        const unsigned kbps = multiplier * actual.TargetKbps;
        std::fprintf(stderr, "oneVPL stage=%s status=%d requested_kbps=%u actual_kbps=%u\n",
                     stage, int(status), unsigned(wanted.TargetKbps), kbps);
        return actual.CodecId == wanted.CodecId && actual.CodecProfile == wanted.CodecProfile &&
               actual.CodecLevel == wanted.CodecLevel && actual.GopRefDist == 1 && active.AsyncDepth == 1 &&
               actual.RateControlMethod == MFX_RATECONTROL_CBR && kbps && kbps <= limit &&
               multiplier * actual.MaxKbps <= limit && frame.FourCC == MFX_FOURCC_NV12 &&
               frame.PicStruct == MFX_PICSTRUCT_PROGRESSIVE && frame.CropW == wanted.FrameInfo.CropW &&
               frame.CropH == wanted.FrameInfo.CropH && frame.Width == wanted.FrameInfo.Width &&
               frame.Height == wanted.FrameInfo.Height && !frame.CropX && !frame.CropY &&
               frame.FrameRateExtN == fps && frame.FrameRateExtD == 1;
    }

public:
    explicit Encoder(bool main = false) { hevc = main; }

    ~Encoder()
    {
        if (ready_)
            api.encodeClose(session);
        shutdown();
    }

    bool open(const VideoAdapter &adapter, int width, int height, int fps, uint32_t bitrate)
    {
        if (!validVideoSize(width, height, hevc) ||
            !(hevc ? validHevcRate(width, height, fps, bitrate) : validRate(fps, bitrate)) || !api.encodeInit || !api.encodeReset ||
            !api.encode || !api.encodeClose || !HardwareSession::open(adapter))
            return false;
        params_.AsyncDepth = 1;
        params_.IOPattern = MFX_IOPATTERN_IN_SYSTEM_MEMORY;
        auto &codec = params_.mfx;
        codec.CodecId = hevc ? MFX_CODEC_HEVC : MFX_CODEC_AVC;
        codec.CodecProfile = hevc ? MFX_PROFILE_HEVC_MAIN : MFX_PROFILE_AVC_HIGH;
        codec.CodecLevel = hevc ? mfxU16(hevcLevelIdc(width, height, fps) / 3)
                                : MFX_LEVEL_AVC_42;
        codec.TargetUsage = MFX_TARGETUSAGE_BALANCED;
        codec.RateControlMethod = MFX_RATECONTROL_CBR;
        codec.TargetKbps = mfxU16((bitrate + 999) / 1000);
        codec.GopRefDist = 1;
        codec.NumRefFrame = 1;
        auto &info = codec.FrameInfo;
        info.FourCC = MFX_FOURCC_NV12;
        info.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
        info.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        info.FrameRateExtN = fps;
        info.FrameRateExtD = 1;
        info.CropW = mfxU16(width);
        info.CropH = mfxU16(height);
        info.Width = mfxU16((width + 15) & ~15);
        info.Height = mfxU16((height + 15) & ~15);
        const auto status = api.encodeInit(session, &params_);
        ready_ = status >= MFX_ERR_NONE;
        if (!configured(status, "encode_init"))
            return false;
        surface_.Info = info;
        pixels_.resize(info.Width * info.Height * 3 / 2, 128);
        surface_.Data.Y = pixels_.data();
        surface_.Data.UV = pixels_.data() + info.Width * info.Height;
        surface_.Data.Pitch = info.Width;
        // QSV checks the capacity against its VBV before writing even a tiny
        // IDR. The scratch space can exceed the access unit limit on the wire.
        bytes_.resize(hevc && codec.CodecLevel >= MFX_LEVEL_HEVC_51 ? 16 * 1024 * 1024 : MaxH264FrameBytes);
        // Verify the real first access unit before offering this adapter.
        firstFrame_ = encode(fps, bitrate, true, nullptr,
                             [](void *, uint8_t *, int, uint8_t *, int) { return true; },
                             [](void *, const uint8_t *, size_t, bool key) { return key; });
        return firstFrame_;
    }

    bool encode(int fps, uint32_t bitrate, bool key, void *context, FillNv12 fill, WriteH264 write)
    {
        if (!ready_ || !(hevc ? validHevcRate(surface_.Info.CropW, surface_.Info.CropH, fps, bitrate) &&
                                (fps > 60) == (surface_.Info.FrameRateExtN > 60) &&
                                hevcLevelIdc(surface_.Info.CropW, surface_.Info.CropH, fps) == params_.mfx.CodecLevel * 3
                              : validRate(fps, bitrate)) || !fill || !write || surface_.Data.Locked)
            return false;
        auto &codec = params_.mfx;
        const auto kbps = mfxU16((bitrate + 999) / 1000);
        if (codec.TargetKbps != kbps || codec.FrameInfo.FrameRateExtN != unsigned(fps)) {
            codec.TargetKbps = kbps;
            codec.FrameInfo.FrameRateExtN = fps;
            auto requested = params_;
            const auto status = api.encodeReset(session, &requested);
            if (status == MFX_ERR_INCOMPATIBLE_VIDEO_PARAM) {
                if (!accepted(api.encodeClose(session), "encode_close"))
                    return false;
                const auto reopened = api.encodeInit(session, &params_);
                ready_ = reopened >= MFX_ERR_NONE;
                if (!configured(reopened, "encode_reopen"))
                    return false;
            } else if (!configured(status, "encode_reset")) {
                return false;
            }
            surface_.Info = codec.FrameInfo;
            key = true;
        }
        auto &input = surface_.Data;
        if (!fill(context, input.Y, input.Pitch, input.UV, input.Pitch))
            return false;
        mfxBitstream output{};
        output.Data = bytes_.data();
        output.MaxLength = mfxU32(bytes_.size());
        mfxEncodeCtrl control{};
        // Never reference the synthetic capability probe from the peer stream.
        key |= firstFrame_;
        if (key)
            control.FrameType = MFX_FRAMETYPE_I | MFX_FRAMETYPE_REF | MFX_FRAMETYPE_IDR;
        mfxSyncPoint point{};
        const auto status = api.encode(session, &control, &surface_, &output, &point);
        if (!accepted(status, "encode") || !wait(point, "encode_sync")) {
            // A sync timeout leaves work in flight. Terminate it while the SDK
            // can still access the stack-owned bitstream and its backing store.
            api.encodeClose(session);
            ready_ = false;
            shutdown();
            return false;
        }
        if (!output.DataLength || output.DataLength > MaxH264FrameBytes || output.DataOffset > bytes_.size() ||
            output.DataLength > bytes_.size() - output.DataOffset)
            return false;
        const auto *data = output.Data + output.DataOffset;
        const bool idr = output.FrameType & MFX_FRAMETYPE_IDR;
        if (key && !idr)
            return false;
        if (hevc) {
            if (!validHevcUnit(data, output.DataLength, idr, codec.CodecLevel * 3))
                return false;
        } else if (idr) {
            bool high42 = false;
            for (size_t i = 3; i + 3 < output.DataLength; ++i) {
                if (!data[i - 3] && !data[i - 2] && data[i - 1] == 1 && (data[i] & 31) == 7) {
                    high42 = data[i + 1] == 100 && !data[i + 2] && data[i + 3] == 42;
                    break;
                }
            }
            if (!high42)
                return false;
        }
        if (!write(context, data, output.DataLength, idr))
            return false;
        firstFrame_ = false;
        return true;
    }
};

// The SDK and the application use the same NV12 array. Each MemId identifies
// one array slice. The decoder owns all slices until DECODE_Close returns.
class Decoder : private HardwareSession {
    mfxFrameAllocator allocator_{};
    ComPtr<ID3D11Texture2D> pictures_;
    std::vector<mfxFrameSurface1> surfaces_;
    std::vector<mfxMemId> ids_;
    std::vector<mfxHDLPair> handles_;
    D3D11DecodedFrames frames_;
    mfxU16 level_ = 0;
    bool ready_ = false;

    void clear()
    {
        if (ready_)
            api.decodeClose(session);
        ready_ = false;
        pictures_.Reset();
        surfaces_.clear();
        ids_.clear();
        handles_.clear();
    }

    bool configure(mfxBitstream input)
    {
        mfxVideoParam params{};
        params.mfx.CodecId = hevc ? MFX_CODEC_HEVC : MFX_CODEC_AVC;
        if (!accepted(api.header(session, &input, &params), "header"))
            return false;
        const auto &info = params.mfx.FrameInfo;
        // oneVPL can report different coding block alignment for the same
        // visible HEVC frame (e.g. QSV 720 rows, NVENC 736 rows).
        const auto aligned = [this](int coded, int visible) {
            return coded == ((visible + 15) & ~15) ||
                   (hevc && (coded == ((visible + 31) & ~31) || coded == ((visible + 63) & ~63)));
        };
        if (!validVideoSize(info.CropW, info.CropH, hevc) || info.CropX || info.CropY ||
            !aligned(info.Width, info.CropW) || !aligned(info.Height, info.CropH) ||
            info.FourCC != MFX_FOURCC_NV12 || info.ChromaFormat != MFX_CHROMAFORMAT_YUV420 ||
            info.PicStruct != MFX_PICSTRUCT_PROGRESSIVE)
            return false;
        // A 60 -> 120 fps transition can change the HEVC level even at the
        // same picture size. The old decoder then rejects the first IDR.
        if (ready_) {
            const auto &current = surfaces_.front().Info;
            const bool sameTiming = current.FrameRateExtN == info.FrameRateExtN &&
                                    current.FrameRateExtD == info.FrameRateExtD;
            if ((!hevc || (level_ == params.mfx.CodecLevel && sameTiming)) &&
                current.CropW == info.CropW && current.CropH == info.CropH &&
                current.Width == info.Width && current.Height == info.Height)
                return true;
        }
        clear();
        params.AsyncDepth = 1;
        params.IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
        params.mfx.DecodedOrder = 1;
        mfxFrameAllocRequest request{};
        if (!accepted(api.queryFrames(session, &params, &request), "query_frames") ||
            !request.NumFrameSuggested || request.NumFrameSuggested > 32)
            return false;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = info.Width;
        desc.Height = info.Height;
        desc.ArraySize = request.NumFrameSuggested;
        desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.BindFlags = D3D11_BIND_DECODER;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &pictures_)))
            return false;
        surfaces_.resize(desc.ArraySize);
        handles_.resize(desc.ArraySize);
        ids_.resize(desc.ArraySize);
        for (UINT i = 0; i < desc.ArraySize; ++i) {
            handles_[i] = {pictures_.Get(), reinterpret_cast<mfxHDL>(uintptr_t(i))};
            ids_[i] = &handles_[i];
            surfaces_[i].Info = info;
            surfaces_[i].Data.MemId = ids_[i];
        }
        level_ = params.mfx.CodecLevel;
        const auto status = api.decodeInit(session, &params);
        ready_ = status >= MFX_ERR_NONE;
        if (!accepted(status, "decode_init"))
            clear();
        return ready_;
    }

public:
    explicit Decoder(bool main = false) { hevc = main; }

    ~Decoder()
    {
        clear();
        shutdown();
    }

    bool open(const VideoAdapter &adapter)
    {
        if (!api.setAllocator || !api.header || !api.queryFrames || !api.decodeInit || !api.decode ||
            !api.decodeClose || !HardwareSession::open(adapter) || !frames_.open(device.Get(), &OneVplTextureId))
            return false;
        allocator_.pthis = this;
        allocator_.Alloc = [](mfxHDL self, mfxFrameAllocRequest *request, mfxFrameAllocResponse *response) {
            auto &decoder = *static_cast<Decoder *>(self);
            if (!(request->Type & MFX_MEMTYPE_VIDEO_MEMORY_DECODER_TARGET) ||
                request->NumFrameMin > decoder.ids_.size() || decoder.ids_.empty() ||
                request->Info.FourCC != MFX_FOURCC_NV12 ||
                request->Info.Width != decoder.surfaces_[0].Info.Width ||
                request->Info.Height != decoder.surfaces_[0].Info.Height)
                return MFX_ERR_UNSUPPORTED;
            response->mids = decoder.ids_.data();
            response->NumFrameActual = mfxU16(decoder.ids_.size());
            return MFX_ERR_NONE;
        };
        allocator_.Free = [](mfxHDL, mfxFrameAllocResponse *) { return MFX_ERR_NONE; };
        allocator_.Lock = [](mfxHDL, mfxMemId, mfxFrameData *) { return MFX_ERR_LOCK_MEMORY; };
        allocator_.Unlock = [](mfxHDL, mfxMemId, mfxFrameData *) { return MFX_ERR_NONE; };
        allocator_.GetHDL = [](mfxHDL, mfxMemId id, mfxHDL *out) {
            *reinterpret_cast<mfxHDLPair *>(out) = *static_cast<mfxHDLPair *>(id);
            return MFX_ERR_NONE;
        };
        if (!accepted(api.setAllocator(session, &allocator_), "allocator"))
            return false;
        RemoteSurface frame{};
        const auto *sample = hevc ? HevcRedIdr : RedIdr320x180;
        if (!decode(sample, hevc ? sizeof(HevcRedIdr) : sizeof(RedIdr320x180), &frame) || !frame.handle)
            return false;
        const bool valid = frame.width == 320 && frame.height == 180 && frame.texture(frame.handle, nullptr);
        frame.release(frame.handle);
        clear();
        return valid;
    }

    bool decode(const uint8_t *data, size_t size, RemoteSurface *out)
    {
        if (!session || !data || size < 5 || size > MaxH264FrameBytes || !out)
            return false;
        *out = {};
        mfxBitstream input{};
        input.Data = const_cast<mfxU8 *>(data);
        input.DataLength = input.MaxLength = mfxU32(size);
        input.DataFlag = MFX_BITSTREAM_COMPLETE_FRAME;
        for (size_t i = 3; i < size; ++i) {
            if (data[i - 3] || data[i - 2] || data[i - 1] != 1)
                continue;
            if (hevc) {
                const int type = (data[i] >> 1) & 63;
                if ((type == 32 || type == 33) && !configure(input))
                    return false;
                if (type <= 33)
                    break;
                continue;
            }
            const int type = data[i] & 31;
            if (type == 7 && !configure(input))
                return false;
            if (type == 7 || type == 1 || type == 5)
                break;
        }
        if (!ready_)
            return false;
        auto free = std::find_if(surfaces_.begin(), surfaces_.end(), [](auto &s) { return !s.Data.Locked; });
        if (free == surfaces_.end())
            return false;
        mfxFrameSurface1 *decoded = nullptr;
        mfxSyncPoint point{};
        auto status = api.decode(session, &input, &*free, &decoded, &point);
        // The legacy runtime can consume a repeated SPS and report a
        // parameter change before accepting the slice in the same access unit.
        if (status == MFX_WRN_VIDEO_PARAM_CHANGED && !point && input.DataLength)
            status = api.decode(session, &input, &*free, &decoded, &point);
        if (point && !wait(point, "decode_sync")) {
            // Retire pending work before returning the caller's access unit or
            // allowing the next keyframe to reuse the decoder's surfaces.
            clear();
            return false;
        }
        if ((status != MFX_WRN_VIDEO_PARAM_CHANGED && !accepted(status, "decode")) ||
            !decoded || !point || decoded->Data.Corrupted)
            return false;
        const auto found = std::find(ids_.begin(), ids_.end(), decoded->Data.MemId);
        const auto &info = decoded->Info;
        if (found == ids_.end() || info.CropX || info.CropY || info.PicStruct != MFX_PICSTRUCT_PROGRESSIVE ||
            info.FourCC != MFX_FOURCC_NV12)
            return false;
        return frames_.deliver(pictures_.Get(), UINT(found - ids_.begin()), info.CropW, info.CropH, *out, hevc);
    }
};

} // namespace

void *openIntelHevcDecoder(const VideoAdapter &adapter)
{
    auto decoder = std::make_unique<Decoder>(true);
    return decoder->open(adapter) ? decoder.release() : nullptr;
}

void *openIntelHevcEncoder(const VideoAdapter &adapter, int width, int height, int fps, uint32_t bitrate)
{
    auto encoder = std::make_unique<Encoder>(true);
    return encoder->open(adapter, width, height, fps, bitrate) ? encoder.release() : nullptr;
}

void *openIntelDecoder(const VideoAdapter &adapter)
{
    auto decoder = std::make_unique<Decoder>();
    return decoder->open(adapter) ? decoder.release() : nullptr;
}

void *openIntelEncoder(const VideoAdapter &adapter, int width, int height, int fps, uint32_t bitrate)
{
    auto encoder = std::make_unique<Encoder>();
    return encoder->open(adapter, width, height, fps, bitrate) ? encoder.release() : nullptr;
}

const RemoteH264 &intelVideo()
{
    static const RemoteH264 api{
        [](int w, int h, int fps, uint32_t rate) -> void * {
            for (const auto &adapter : videoAdapters()) {
                if (adapter.desc.VendorId != 0x8086)
                    continue;
                if (auto *p = openIntelEncoder(adapter, w, h, fps, rate))
                    return p;
            }
            return nullptr;
        },
        [](void *p) { delete static_cast<Encoder *>(p); },
        [](void *p, int fps, uint32_t rate, bool key, void *context, FillNv12 fill, WriteH264 write) {
            return p && static_cast<Encoder *>(p)->encode(fps, rate, key, context, fill, write);
        },
        []() -> void * {
            for (const auto &adapter : videoAdapters()) {
                if (adapter.desc.VendorId != 0x8086)
                    continue;
                if (auto *p = openIntelDecoder(adapter))
                    return p;
            }
            return nullptr;
        },
        [](void *p) { delete static_cast<Decoder *>(p); },
        [](void *p, const uint8_t *data, size_t size, RemoteSurface *out) {
            return p && static_cast<Decoder *>(p)->decode(data, size, out);
        }};
    return api;
}

} // namespace remote
