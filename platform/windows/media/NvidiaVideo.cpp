#include "media/HardwareVideo.h"

#ifdef _WIN32
#include "D3D11Nv12.h"
#include "Nv12Rgba.h"
#include "VideoAdapters.h"
#include "HevcVideo.h"
#include "media/HevcUnit.h"
#include <d3d11.h>
#include <wrl/client.h>
#define FFNV_LOAD_FUNC(path) LoadLibraryExA(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
#define FFNV_SYM_FUNC(lib, sym) GetProcAddress(lib, sym)
#define FFNV_FREE_FUNC(lib) FreeLibrary(lib)
#endif
#include <cstdio>
#include <cstdlib>
// The two SDK revisions define different layouts under the same type names.
namespace {
#include <ffnvcodec/dynlink_loader.h>
}

#include <array>
#include <memory>
#include <vector>

namespace remote {
namespace {

#ifdef MINIREMOTE_NV81
static_assert(NVENCAPI_MAJOR_VERSION == 8 && NVENCAPI_MINOR_VERSION == 1);
// The old parser has no sequence-provided DPB size. Allow 16 H.264
// reference pictures plus four working surfaces in both parser and decoder.
constexpr unsigned DecodeSurfaces = 20;
#endif

struct Cuda {
    CudaFunctions *api = nullptr;
    CUcontext context = nullptr;
    LUID adapterId{};

    ~Cuda()
    {
        if (context)
            api->cuCtxDestroy(context);
        cuda_free_functions(&api);
    }

    bool open(const VideoAdapter &adapter)
    {
        adapterId = adapter.desc.AdapterLuid;
        CUdevice device{};
        CUcontext popped = nullptr;
        return !cuda_load_functions(&api, nullptr) && api->cuInit(0) == CUDA_SUCCESS &&
               api->cuD3D11GetDevice(&device, adapter.adapter.Get()) == CUDA_SUCCESS &&
               api->cuCtxCreate(&context, 0, device) == CUDA_SUCCESS &&
               api->cuCtxPopCurrent(&popped) == CUDA_SUCCESS;
    }
};

class CurrentContext {
    Cuda &cuda_;

public:
    explicit CurrentContext(Cuda &cuda) : cuda_(cuda),
        active(cuda.context && cuda.api->cuCtxPushCurrent(cuda.context) == CUDA_SUCCESS) {}
    ~CurrentContext()
    {
        CUcontext popped = nullptr;
        if (active)
            cuda_.api->cuCtxPopCurrent(&popped);
    }

    const bool active;
};

class Encoder {
public:
    ~Encoder()
    {
        if (session_) {
            if (registered_)
                api_.nvEncUnregisterResource(session_, registered_);
            if (input_)
                api_.nvEncDestroyInputBuffer(session_, input_);
            if (output_)
                api_.nvEncDestroyBitstreamBuffer(session_, output_);
            api_.nvEncDestroyEncoder(session_);
        }
        nvenc_free_functions(&library_);
    }

    static bool validAvcRate(int width, int height, int fps, uint32_t bitrate)
    {
        const bool hd = width <= 1920 && height <= 1080;
        const uint32_t limit = fps > 60 ? (hd ? 16'000'000 : 30'000'000) : (hd ? 8'000'000 : 40'000'000);
        return bitrate && bitrate <= limit && avcLevelIdc(width, height, fps);
    }

    static bool matchesAvcSps(const uint8_t *data, size_t size, unsigned level)
    {
        for (size_t i = 0; i + 7 <= size; ++i) {
            if (!data[i] && !data[i + 1] && data[i + 2] == 1 && (data[i + 3] & 31) == 7)
                return data[i + 4] == 100 && data[i + 5] == 0 && data[i + 6] == level;
        }
        return false;
    }

    bool open(int width, int height, int fps, uint32_t bitrate, void *texture, const VideoAdapter *adapter, bool hevc)
    {
        if (!validVideoSize(width, height, true) ||
            !(hevc ? validHevcRate(width, height, fps, bitrate) : validAvcRate(width, height, fps, bitrate)) ||
            nvenc_load_functions(&library_, nullptr))
            return false;
        api_.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
        open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        open.apiVersion = NVENCAPI_VERSION;
#ifdef _WIN32
        if (texture) {
            if (!converter_.open(static_cast<ID3D11Texture2D *>(texture), width, height, fps))
                return false;
            open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
            open.device = converter_.device();
        } else
#endif
        {
            if (!adapter || !cuda_.open(*adapter))
                return false;
            open.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
            open.device = cuda_.context;
        }
        if (library_->NvEncodeAPICreateInstance(&api_) != NV_ENC_SUCCESS ||
            api_.nvEncOpenEncodeSessionEx(&open, &session_) != NV_ENC_SUCCESS)
            return false;
        params_.version = NV_ENC_INITIALIZE_PARAMS_VER;
        hevc_ = hevc;
        params_.encodeGUID = hevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
#ifdef MINIREMOTE_NV81
        params_.presetGUID = NV_ENC_PRESET_LOW_LATENCY_DEFAULT_GUID;
#else
        params_.presetGUID = NV_ENC_PRESET_P3_GUID;
        params_.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
#endif
        params_.encodeWidth = params_.darWidth = width;
        params_.encodeHeight = params_.darHeight = height;
        params_.frameRateNum = fps;
        params_.frameRateDen = 1;
        params_.enablePTD = 1;
        NV_ENC_PRESET_CONFIG preset{};
        preset.version = NV_ENC_PRESET_CONFIG_VER;
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
#ifdef MINIREMOTE_NV81
        if (api_.nvEncGetEncodePresetConfig(session_, params_.encodeGUID, params_.presetGUID, &preset) != NV_ENC_SUCCESS)
#else
        if (api_.nvEncGetEncodePresetConfigEx(session_, params_.encodeGUID, params_.presetGUID,
                                              params_.tuningInfo, &preset) != NV_ENC_SUCCESS)
#endif
            return false;
        config_ = preset.presetCfg;
        config_.version = NV_ENC_CONFIG_VER;
        config_.profileGUID = hevc ? NV_ENC_HEVC_PROFILE_MAIN_GUID : NV_ENC_H264_PROFILE_HIGH_GUID;
        config_.gopLength = NVENC_INFINITE_GOPLENGTH;
        config_.frameIntervalP = 1;
        if (hevc) {
            auto &main = config_.encodeCodecConfig.hevcConfig;
            main.level = hevcLevelIdc(width, height, fps);
            main.tier = NV_ENC_TIER_HEVC_MAIN;
            main.chromaFormatIDC = 1;
            main.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            main.repeatSPSPPS = 1;
            main.disableSPSPPS = 0;
        } else {
            auto &h264 = config_.encodeCodecConfig.h264Config;
            h264.level = avcLevelIdc(width, height, fps);
            h264.chromaFormatIDC = 1;
            h264.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            h264.repeatSPSPPS = 1;
            h264.disableSPSPPS = 0;
        }
        config_.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        config_.rcParams.enableLookahead = 0;
        config_.rcParams.lookaheadDepth = 0;
        config_.rcParams.zeroReorderDelay = 1;
        config_.rcParams.averageBitRate = config_.rcParams.maxBitRate = bitrate;
        params_.encodeConfig = &config_;
        if (api_.nvEncInitializeEncoder(session_, &params_) != NV_ENC_SUCCESS)
            return false;
#ifdef _WIN32
        if (texture) {
            NV_ENC_REGISTER_RESOURCE resource{};
            resource.version = NV_ENC_REGISTER_RESOURCE_VER;
            resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
            resource.resourceToRegister = converter_.output();
            resource.width = width;
            resource.height = height;
            resource.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
#ifndef MINIREMOTE_NV81
            resource.bufferUsage = NV_ENC_INPUT_IMAGE;
#endif
            if (api_.nvEncRegisterResource(session_, &resource) != NV_ENC_SUCCESS)
                return false;
            registered_ = resource.registeredResource;
        } else
#endif
        {
            NV_ENC_CREATE_INPUT_BUFFER source{};
            source.version = NV_ENC_CREATE_INPUT_BUFFER_VER;
            source.width = width;
            source.height = height;
            source.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
            if (api_.nvEncCreateInputBuffer(session_, &source) != NV_ENC_SUCCESS)
                return false;
            input_ = source.inputBuffer;
        }
        NV_ENC_CREATE_BITSTREAM_BUFFER target{};
        target.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (api_.nvEncCreateBitstreamBuffer(session_, &target) != NV_ENC_SUCCESS)
            return false;
        output_ = target.bitstreamBuffer;
        return true;
    }

    bool encode(int fps, uint32_t bitrate, bool key, void *context, FillNv12 fill, WriteH264 write, void *texture = nullptr)
    {
        // Crossing the level boundary requires reopening the encoder with a fresh SPS.
        if (fps < 1 || fps > 144 || (fps > 60) != (params_.frameRateNum > 60) ||
            (hevc_ && (!validHevcRate(params_.encodeWidth, params_.encodeHeight, fps, bitrate) ||
                       hevcLevelIdc(params_.encodeWidth, params_.encodeHeight, fps) != int(config_.encodeCodecConfig.hevcConfig.level))) ||
            (!hevc_ && (!validAvcRate(params_.encodeWidth, params_.encodeHeight, fps, bitrate) ||
                        avcLevelIdc(params_.encodeWidth, params_.encodeHeight, fps) != int(config_.encodeCodecConfig.h264Config.level))) ||
            !bitrate || !write || (texture ? !registered_ : (!input_ || !fill)))
            return false;
        if (params_.frameRateNum != uint32_t(fps) || config_.rcParams.averageBitRate != bitrate) {
            config_.rcParams.averageBitRate = config_.rcParams.maxBitRate = bitrate;
            params_.frameRateNum = fps;
            NV_ENC_RECONFIGURE_PARAMS change{};
            change.version = NV_ENC_RECONFIGURE_PARAMS_VER;
            change.reInitEncodeParams = params_;
            if (api_.nvEncReconfigureEncoder(session_, &change) != NV_ENC_SUCCESS)
                return false;
        }
#ifdef _WIN32
        if (texture) {
            if (!converter_.convert(static_cast<ID3D11Texture2D *>(texture)))
                return false;
            NV_ENC_MAP_INPUT_RESOURCE mapped{};
            mapped.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
            mapped.registeredResource = registered_;
            if (api_.nvEncMapInputResource(session_, &mapped) != NV_ENC_SUCCESS)
                return false;
            // Keep the NV12 output mapped until synchronous bitstream retrieval completes.
            const bool ok = mapped.mappedBufferFmt == NV_ENC_BUFFER_FORMAT_NV12 &&
                encodePicture(mapped.mappedResource, params_.encodeWidth, key, context, write);
            return api_.nvEncUnmapInputResource(session_, mapped.mappedResource) == NV_ENC_SUCCESS && ok;
        }
#endif
        NV_ENC_LOCK_INPUT_BUFFER source{};
        source.version = NV_ENC_LOCK_INPUT_BUFFER_VER;
        source.inputBuffer = input_;
        if (api_.nvEncLockInputBuffer(session_, &source) != NV_ENC_SUCCESS)
            return false;
        auto *pixels = static_cast<uint8_t *>(source.bufferDataPtr);
        const bool filled = pixels && source.pitch >= params_.encodeWidth &&
            fill(context, pixels, int(source.pitch), pixels + size_t(source.pitch) * params_.encodeHeight, int(source.pitch));
        if (api_.nvEncUnlockInputBuffer(session_, input_) != NV_ENC_SUCCESS || !filled)
            return false;
        return encodePicture(input_, source.pitch, key, context, write);
    }

private:
    bool encodePicture(NV_ENC_INPUT_PTR input, uint32_t pitch, bool key, void *context, WriteH264 write)
    {
        NV_ENC_PIC_PARAMS picture{};
        picture.version = NV_ENC_PIC_PARAMS_VER;
        picture.inputBuffer = input;
        picture.inputWidth = params_.encodeWidth;
        picture.inputHeight = params_.encodeHeight;
        picture.inputPitch = pitch;
        picture.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
        picture.outputBitstream = output_;
        picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        picture.frameIdx = index_++;
        if (key)
            picture.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        if (api_.nvEncEncodePicture(session_, &picture) != NV_ENC_SUCCESS)
            return false;
        NV_ENC_LOCK_BITSTREAM packet{};
        packet.version = NV_ENC_LOCK_BITSTREAM_VER;
        packet.outputBitstream = output_;
        if (api_.nvEncLockBitstream(session_, &packet) != NV_ENC_SUCCESS)
            return false;
        const bool copied = packet.bitstreamBufferPtr && packet.bitstreamSizeInBytes &&
            packet.bitstreamSizeInBytes <= MaxH264FrameBytes && packet.pictureType != NV_ENC_PIC_TYPE_B &&
            (!hevc_ || validHevcUnit(static_cast<const uint8_t *>(packet.bitstreamBufferPtr),
                                    packet.bitstreamSizeInBytes, packet.pictureType == NV_ENC_PIC_TYPE_IDR,
                                    config_.encodeCodecConfig.hevcConfig.level)) &&
            (hevc_ || packet.pictureType != NV_ENC_PIC_TYPE_IDR ||
             matchesAvcSps(static_cast<const uint8_t *>(packet.bitstreamBufferPtr), packet.bitstreamSizeInBytes,
                           config_.encodeCodecConfig.h264Config.level)) &&
            write(context, static_cast<const uint8_t *>(packet.bitstreamBufferPtr), packet.bitstreamSizeInBytes,
                  packet.pictureType == NV_ENC_PIC_TYPE_IDR);
        return api_.nvEncUnlockBitstream(session_, output_) == NV_ENC_SUCCESS && copied;
    }

#ifdef _WIN32
    D3D11Nv12 converter_;
#endif
    NV_ENC_REGISTERED_PTR registered_ = nullptr;
    Cuda cuda_;
    NvencFunctions *library_ = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api_{};
    NV_ENC_INITIALIZE_PARAMS params_{};
    NV_ENC_CONFIG config_{};
    bool hevc_ = false;
    void *session_ = nullptr;
    NV_ENC_INPUT_PTR input_ = nullptr;
    NV_ENC_OUTPUT_PTR output_ = nullptr;
    uint32_t index_ = 0;
};

// NVDEC output mappings belong to the decoder and cannot survive a resize.
// A bounded pool keeps NV12 on the device until Qt selects a frame to display.
struct Surface {
    std::shared_ptr<Cuda> cuda;
    int width;
    int height;
    CUdeviceptr nv12{};
    size_t pitch{};
#ifdef _WIN32
    Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
    CUgraphicsResource resource{};
    CUmodule module{};
    CUfunction kernel{};
    CUdeviceptr rgba{};
    size_t stride{};
    bool unavailable = false;
#endif

    Surface(std::shared_ptr<Cuda> owner, int w, int h) : cuda(std::move(owner)), width(w), height(h) {}

    ~Surface()
    {
        CurrentContext current(*cuda);
        if (!current.active)
            return;
#ifdef _WIN32
        if (resource)
            cuda->api->cuGraphicsUnregisterResource(resource);
        if (rgba)
            cuda->api->cuMemFree(rgba);
        if (module)
            cuda->api->cuModuleUnload(module);
#endif
        if (nv12)
            cuda->api->cuMemFree(nv12);
    }

    bool store(CUdeviceptr source, unsigned sourcePitch)
    {
        if (!nv12 && cuda->api->cuMemAllocPitch(&nv12, &pitch, width, height * 3 / 2, 4) != CUDA_SUCCESS)
            return false;
        CUDA_MEMCPY2D copy{};
        copy.srcMemoryType = copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = source;
        copy.srcPitch = sourcePitch;
        copy.dstDevice = nv12;
        copy.dstPitch = pitch;
        copy.WidthInBytes = width;
        copy.Height = height * 3 / 2;
        return cuda->api->cuMemcpy2D(&copy) == CUDA_SUCCESS &&
               cuda->api->cuStreamSynchronize(nullptr) == CUDA_SUCCESS;
    }

    bool read(void *context, WriteNv12 write) const
    {
        CurrentContext current(*cuda);
        if (!current.active || !write)
            return false;
        std::vector<uint8_t> pixels(size_t(width) * height * 3 / 2);
        CUDA_MEMCPY2D copy{};
        copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = nv12;
        copy.srcPitch = pitch;
        copy.dstMemoryType = CU_MEMORYTYPE_HOST;
        copy.dstHost = pixels.data();
        copy.dstPitch = copy.WidthInBytes = width;
        copy.Height = height * 3 / 2;
        return cuda->api->cuMemcpy2D(&copy) == CUDA_SUCCESS &&
               write(context, width, height, pixels.data(), width, pixels.data() + width * height, width);
    }

#ifdef _WIN32
    bool initialize(ID3D11Device *device)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        auto *api = cuda->api;
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image)) &&
               api->cuGraphicsD3D11RegisterResource(&resource, image.Get(), 0) == CUDA_SUCCESS &&
               api->cuModuleLoadData(&module, Nv12RgbaKernel) == CUDA_SUCCESS &&
               api->cuModuleGetFunction(&kernel, module, "nv12_rgba") == CUDA_SUCCESS &&
               api->cuMemAllocPitch(&rgba, &stride, width * 4, height, 4) == CUDA_SUCCESS;
    }

    ID3D11Texture2D *texture(ID3D11Device *device)
    {
        if (!device || unavailable)
            return nullptr;
        CurrentContext current(*cuda);
        if (!current.active)
            return nullptr;
        if (image) {
            Microsoft::WRL::ComPtr<ID3D11Device> owner;
            image->GetDevice(&owner);
            if (owner.Get() != device)
                return nullptr;
        } else {
            // The viewer can try multiple D3D devices on its first frame. A
            // different adapter must not poison this surface for the right one.
            Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
            Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC desc{};
            if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
                FAILED(adapter->GetDesc(&desc)) || !sameAdapter(desc.AdapterLuid, cuda->adapterId))
                return nullptr;
            if (!initialize(device)) {
                unavailable = true;
                return nullptr;
            }
        }
        auto *api = cuda->api;
        // Mapping waits for prior D3D use. Unmapping orders Qt sampling after
        // the kernel and the device-to-array copy on the same CUDA stream.
        if (api->cuGraphicsMapResources(1, &resource, nullptr) != CUDA_SUCCESS) {
            unavailable = true;
            return nullptr;
        }
        CUDA_MEMCPY2D copy{};
        copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = rgba;
        copy.srcPitch = stride;
        copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
        copy.WidthInBytes = width * 4;
        copy.Height = height;
        unsigned inputPitch = unsigned(pitch);
        unsigned outputPitch = unsigned(stride);
        void *args[]{&nv12, &inputPitch, &rgba, &outputPitch, &height, &width};
        const bool converted = api->cuGraphicsSubResourceGetMappedArray(&copy.dstArray, resource, 0, 0) == CUDA_SUCCESS &&
            api->cuLaunchKernel(kernel, (width + 31) / 32, (height + 7) / 8, 1, 32, 8, 1, 0, nullptr, args, nullptr) == CUDA_SUCCESS &&
            api->cuMemcpy2D(&copy) == CUDA_SUCCESS;
        unavailable = api->cuGraphicsUnmapResources(1, &resource, nullptr) != CUDA_SUCCESS || !converted;
        return unavailable ? nullptr : image.Get();
    }
#endif
};

class Decoder {
public:
    ~Decoder()
    {
        CurrentContext current(*cuda_);
        if (parser_)
            api_->cuvidDestroyVideoParser(parser_);
        if (decoder_)
            api_->cuvidDestroyDecoder(decoder_);
        cuvid_free_functions(&api_);
    }

    bool open(const VideoAdapter &adapter, bool hevc, int *avcTiers)
    {
        codec_ = hevc ? cudaVideoCodec_HEVC : cudaVideoCodec_H264;
        if (!cuda_->open(adapter) || cuvid_load_functions(&api_, nullptr) || !api_->cuvidGetDecoderCaps)
            return false;
        CurrentContext current(*cuda_);
        CUVIDDECODECAPS caps{};
        caps.eCodecType = codec_;
        caps.eChromaFormat = cudaVideoChromaFormat_420;
        if (!current.active || api_->cuvidGetDecoderCaps(&caps) != CUDA_SUCCESS || !caps.bIsSupported ||
#ifndef MINIREMOTE_NV81
            !(caps.nOutputFormatMask & (1u << cudaVideoSurfaceFormat_NV12)) ||
#endif
            caps.nMaxWidth < 1920 || caps.nMaxHeight < 1088 || caps.nMaxMBCount < 120 * 68)
            return false;
        if (avcTiers) {
            *avcTiers = 0;
            for (int tier = GameTier; tier <= LastTier; ++tier) {
                const auto &q = VideoQualities[tier];
                const unsigned w = (q.limit.width + 15) & ~15u;
                const unsigned h = (q.limit.height + 15) & ~15u;
                if (w <= caps.nMaxWidth && h <= caps.nMaxHeight && w * h / 256 <= caps.nMaxMBCount &&
                    avcLevelIdc(q.limit.width, q.limit.height, q.fps))
                    *avcTiers |= 1 << tier;
            }
        }
        CUVIDPARSERPARAMS params{};
        params.CodecType = codec_;
#ifdef MINIREMOTE_NV81
        params.ulMaxNumDecodeSurfaces = DecodeSurfaces;
#else
        params.ulMaxNumDecodeSurfaces = 1;
#endif
        params.pUserData = this;
        params.pfnSequenceCallback = configure;
        params.pfnDecodePicture = picture;
        return api_->cuvidCreateVideoParser(&parser_, &params) == CUDA_SUCCESS;
    }

    bool decode(const uint8_t *data, size_t size, RemoteSurface *output)
    {
        if (!data || !size || size > MaxH264FrameBytes || !output)
            return false;
        CurrentContext current(*cuda_);
        index_ = -1;
        CUVIDSOURCEDATAPACKET packet{};
        packet.flags = CUVID_PKT_ENDOFPICTURE;
        packet.payload = data;
        packet.payload_size = static_cast<unsigned long>(size);
        if (!current.active || api_->cuvidParseVideoData(parser_, &packet) != CUDA_SUCCESS || index_ < 0)
            return false;
        using Lease = std::shared_ptr<Surface>;
        Lease slot;
        for (auto &candidate : surfaces_) {
            if (candidate && candidate.use_count() != 1)
                continue;
            if (!candidate || candidate->width != width_ || candidate->height != height_)
                candidate = std::make_shared<Surface>(cuda_, width_, height_);
            slot = candidate;
            break;
        }
        if (!slot)
            return true; // References decoded, no free presentation slot.
        CUVIDPROCPARAMS processing{};
        processing.progressive_frame = 1;
        unsigned long long nv12 = 0;
        unsigned pitch = 0;
        if (api_->cuvidMapVideoFrame(decoder_, index_, &nv12, &pitch, &processing) != CUDA_SUCCESS)
            return false;
#ifdef MINIREMOTE_NV81
        // SDK 8.1 reports completion via the blocking map call.
        const bool copied = nv12 && pitch >= unsigned(width_) && slot->store(nv12, pitch);
#else
        CUVIDGETDECODESTATUS status{};
        const bool copied = api_->cuvidGetDecodeStatus(decoder_, index_, &status) == CUDA_SUCCESS &&
                            status.decodeStatus == cuvidDecodeStatus_Success && slot->store(nv12, pitch);
#endif
        if (api_->cuvidUnmapVideoFrame(decoder_, nv12) != CUDA_SUCCESS || !copied)
            return false;
        *output = {width_, height_, new Lease(std::move(slot)),
                   [](void *handle) { delete static_cast<Lease *>(handle); },
                   [](void *handle, void *context, WriteNv12 write) {
                       return (*static_cast<Lease *>(handle))->read(context, write);
                   }};
#ifdef _WIN32
        output->texture = [](void *handle, void *device) -> void * {
            return (*static_cast<Lease *>(handle))->texture(static_cast<ID3D11Device *>(device));
        };
#endif
        return true;
    }

private:
    bool validExtent(unsigned visible, unsigned coded) const
    {
        // HEVC permits an 8-pixel coding block and a cropped conformance window.
        if (codec_ == cudaVideoCodec_HEVC)
            return coded >= visible && coded <= ((visible + 63) & ~63u) && coded % 8 == 0;
        return coded == ((visible + 15) & ~15u);
    }

    static int CUDAAPI configure(void *context, CUVIDEOFORMAT *format)
    {
        auto &self = *static_cast<Decoder *>(context);
        const auto &area = format->display_area;
#ifdef MINIREMOTE_NV81
        const auto surfaces = DecodeSurfaces;
#else
        const auto surfaces = format->min_num_decode_surfaces;
#endif
        if (format->codec != self.codec_ || !format->progressive_sequence ||
            format->chroma_format != cudaVideoChromaFormat_420 || format->bit_depth_luma_minus8 ||
            format->bit_depth_chroma_minus8 || area.left || area.top || !validVideoSize(area.right, area.bottom, true) ||
            !self.validExtent(area.right, format->coded_width) || !self.validExtent(area.bottom, format->coded_height) ||
            !surfaces || surfaces > 32)
            return 0;
        if (self.decoder_) {
            if (self.api_->cuvidDestroyDecoder(self.decoder_) != CUDA_SUCCESS)
                return 0;
            self.decoder_ = nullptr;
        }
        self.width_ = area.right;
        self.height_ = area.bottom;
        CUVIDDECODECREATEINFO info{};
        info.CodecType = format->codec;
        info.ChromaFormat = format->chroma_format;
        info.ulWidth = format->coded_width;
        info.ulHeight = format->coded_height;
        info.ulTargetWidth = info.display_area.right = static_cast<short>(self.width_);
        info.ulTargetHeight = info.display_area.bottom = static_cast<short>(self.height_);
        info.ulNumDecodeSurfaces = surfaces;
        info.ulNumOutputSurfaces = 1;
        info.OutputFormat = cudaVideoSurfaceFormat_NV12;
        info.ulCreationFlags = cudaVideoCreate_PreferCUVID;
        return self.api_->cuvidCreateDecoder(&self.decoder_, &info) == CUDA_SUCCESS ? int(info.ulNumDecodeSurfaces) : 0;
    }

    static int CUDAAPI picture(void *context, CUVIDPICPARAMS *params)
    {
        auto &self = *static_cast<Decoder *>(context);
        if (!self.decoder_ || self.index_ >= 0 || params->field_pic_flag ||
            self.api_->cuvidDecodePicture(self.decoder_, params) != CUDA_SUCCESS)
            return 0;
        self.index_ = params->CurrPicIdx;
        return 1;
    }

    std::shared_ptr<Cuda> cuda_ = std::make_shared<Cuda>();
    CuvidFunctions *api_ = nullptr;
    cudaVideoCodec codec_ = cudaVideoCodec_H264;
    CUvideoparser parser_ = nullptr;
    CUvideodecoder decoder_ = nullptr;
    int index_ = -1;
    int width_ = 0;
    int height_ = 0;
    std::array<std::shared_ptr<Surface>, 5> surfaces_;
};

void *createNvenc(const VideoAdapter &adapter, int w, int h, int fps, uint32_t rate, bool hevc = false)
{
    auto encoder = std::make_unique<Encoder>();
    return encoder->open(w, h, fps, rate, nullptr, &adapter, hevc) ? encoder.release() : nullptr;
}

void *createNvdec(const VideoAdapter &adapter, bool hevc = false, int *avcTiers = nullptr)
{
    auto decoder = std::make_unique<Decoder>();
    return decoder->open(adapter, hevc, avcTiers) ? decoder.release() : nullptr;
}

}

#ifdef MINIREMOTE_HAS_NV81
const RemoteH264 &hardwareVideo81();
const RemoteH264 &nvidiaHevc81();
void *openNvencHevc81(const VideoAdapter &, int, int, int, uint32_t);
void *openNvdecHevc81(const VideoAdapter &);
void *openNvdec81(const VideoAdapter &adapter, int *avcTiers);
void *openNvenc81(const VideoAdapter &, int, int, int, uint32_t);

// GetMaxSupportedVersion packs major and minor into nibbles, unlike
// NVENCAPI_VERSION used when opening a session.
static constexpr bool needsNv81(uint32_t version)
{
    return version >= 0x81 && version < ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION);
}
static_assert(!needsNv81(0x80) && needsNv81(0x81) && needsNv81(0xc1) && !needsNv81(0xc2));

static bool useLegacyBackend()
{
    NvencFunctions *library = nullptr;
    if (nvenc_load_functions(&library, nullptr))
        return false;
    uint32_t version = 0;
    const auto result = library->NvEncodeAPIGetMaxSupportedVersion(&version);
    nvenc_free_functions(&library);
    return result == NV_ENC_SUCCESS && needsNv81(version);
}
#endif

#ifdef MINIREMOTE_NV81
void *openNvenc81(const VideoAdapter &adapter, int w, int h, int fps, uint32_t rate)
#else
void *openNvenc(const VideoAdapter &adapter, int w, int h, int fps, uint32_t rate)
#endif
{
#ifdef MINIREMOTE_HAS_NV81
    if (&hardwareVideo() == &hardwareVideo81())
        return openNvenc81(adapter, w, h, fps, rate);
#endif
    return createNvenc(adapter, w, h, fps, rate);
}

#ifdef MINIREMOTE_NV81
void *openNvdec81(const VideoAdapter &adapter, int *avcTiers)
#else
void *openNvdec(const VideoAdapter &adapter, int *avcTiers)
#endif
{
#ifdef MINIREMOTE_HAS_NV81
    if (&hardwareVideo() == &hardwareVideo81())
        return openNvdec81(adapter, avcTiers);
#endif
    return createNvdec(adapter, false, avcTiers);
}

template<bool Hevc>
static const RemoteH264 &nvidiaApi()
{
    static const RemoteH264 api{
        [](int width, int height, int fps, uint32_t bitrate) -> void * {
            for (const auto &adapter : videoAdapters()) {
                if (adapter.desc.VendorId != 0x10de)
                    continue;
                if (auto *encoder = createNvenc(adapter, width, height, fps, bitrate, Hevc))
                    return encoder;
            }
            return nullptr;
        },
        [](void *encoder) { delete static_cast<Encoder *>(encoder); },
        [](void *encoder, int fps, uint32_t bitrate, bool key, void *context, FillNv12 fill, WriteH264 write) {
            return encoder && static_cast<Encoder *>(encoder)->encode(fps, bitrate, key, context, fill, write);
        },
        []() -> void * {
            for (const auto &adapter : videoAdapters()) {
                if (adapter.desc.VendorId != 0x10de)
                    continue;
                if (auto *decoder = createNvdec(adapter, Hevc))
                    return decoder;
            }
            return nullptr;
        },
        [](void *decoder) { delete static_cast<Decoder *>(decoder); },
        [](void *decoder, const uint8_t *data, size_t size, RemoteSurface *output) {
            return decoder && static_cast<Decoder *>(decoder)->decode(data, size, output);
        },
#ifdef _WIN32
        [](void *texture, int width, int height, int fps, uint32_t bitrate) -> void * {
            auto encoder = std::make_unique<Encoder>();
            return texture && encoder->open(width, height, fps, bitrate, texture, nullptr, Hevc) ? encoder.release() : nullptr;
        },
        [](void *encoder, void *texture, int fps, uint32_t bitrate, bool key, void *context, WriteH264 write) {
            return encoder && texture &&
                static_cast<Encoder *>(encoder)->encode(fps, bitrate, key, context, nullptr, write, texture);
        },
#endif
    };
    return api;
}

#ifdef MINIREMOTE_NV81
const RemoteH264 &hardwareVideo81() { return nvidiaApi<false>(); }
const RemoteH264 &nvidiaHevc81() { return nvidiaApi<true>(); }
#else
const RemoteH264 &hardwareVideo()
{
#ifdef MINIREMOTE_HAS_NV81
    static const bool legacy = useLegacyBackend();
    if (legacy)
        return hardwareVideo81();
#endif
    return nvidiaApi<false>();
}

const RemoteH264 &nvidiaHevc()
{
#ifdef MINIREMOTE_HAS_NV81
    if (&hardwareVideo() == &hardwareVideo81())
        return nvidiaHevc81();
#endif
    return nvidiaApi<true>();
}
#endif

#ifdef MINIREMOTE_NV81
void *openNvencHevc81(const VideoAdapter &adapter, int w, int h, int fps, uint32_t rate)
#else
void *openNvencHevc(const VideoAdapter &adapter, int w, int h, int fps, uint32_t rate)
#endif
{
#ifdef MINIREMOTE_HAS_NV81
    if (&hardwareVideo() == &hardwareVideo81())
        return openNvencHevc81(adapter, w, h, fps, rate);
#endif
    return createNvenc(adapter, w, h, fps, rate, true);
}

#ifdef MINIREMOTE_NV81
void *openNvdecHevc81(const VideoAdapter &adapter)
#else
void *openNvdecHevc(const VideoAdapter &adapter)
#endif
{
#ifdef MINIREMOTE_HAS_NV81
    if (&hardwareVideo() == &hardwareVideo81())
        return openNvdecHevc81(adapter);
#endif
    return createNvdec(adapter, true);
}

} // namespace remote
