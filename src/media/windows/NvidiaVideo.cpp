#include "media/HardwareVideo.h"

#ifdef _WIN32
#include <d3d11.h>
#define FFNV_LOAD_FUNC(path) LoadLibraryExA(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
#define FFNV_SYM_FUNC(lib, sym) GetProcAddress(lib, sym)
#define FFNV_FREE_FUNC(lib) FreeLibrary(lib)
#endif
#include <ffnvcodec/dynlink_loader.h>

#include <memory>
#include <vector>

namespace remote {
namespace {

struct Cuda {
    CudaFunctions *api = nullptr;
    CUcontext context = nullptr;

    ~Cuda()
    {
        if (context)
            api->cuCtxDestroy(context);
        cuda_free_functions(&api);
    }

    bool open()
    {
        CUdevice device{};
        CUcontext popped = nullptr;
        return !cuda_load_functions(&api, nullptr) && api->cuInit(0) == CUDA_SUCCESS &&
               api->cuDeviceGet(&device, 0) == CUDA_SUCCESS && api->cuCtxCreate(&context, 0, device) == CUDA_SUCCESS &&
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
            if (input_)
                api_.nvEncDestroyInputBuffer(session_, input_);
            if (output_)
                api_.nvEncDestroyBitstreamBuffer(session_, output_);
            api_.nvEncDestroyEncoder(session_);
        }
        nvenc_free_functions(&library_);
    }

    bool open(int width, int height, int fps, uint32_t bitrate)
    {
        if (!validH264Size(width, height) || fps < 1 || fps > 60 || !bitrate || !cuda_.open() ||
            nvenc_load_functions(&library_, nullptr))
            return false;
        api_.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
        open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        open.apiVersion = NVENCAPI_VERSION;
        open.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
        open.device = cuda_.context;
        if (library_->NvEncodeAPICreateInstance(&api_) != NV_ENC_SUCCESS ||
            api_.nvEncOpenEncodeSessionEx(&open, &session_) != NV_ENC_SUCCESS)
            return false;
        params_.version = NV_ENC_INITIALIZE_PARAMS_VER;
        params_.encodeGUID = NV_ENC_CODEC_H264_GUID;
        params_.presetGUID = NV_ENC_PRESET_P3_GUID;
        params_.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        params_.encodeWidth = params_.darWidth = width;
        params_.encodeHeight = params_.darHeight = height;
        params_.frameRateNum = fps;
        params_.frameRateDen = 1;
        params_.enablePTD = 1;
        NV_ENC_PRESET_CONFIG preset{};
        preset.version = NV_ENC_PRESET_CONFIG_VER;
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        if (api_.nvEncGetEncodePresetConfigEx(session_, params_.encodeGUID, params_.presetGUID,
                                              params_.tuningInfo, &preset) != NV_ENC_SUCCESS)
            return false;
        config_ = preset.presetCfg;
        config_.version = NV_ENC_CONFIG_VER;
        config_.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        config_.gopLength = NVENC_INFINITE_GOPLENGTH;
        config_.frameIntervalP = 1;
        auto &h264 = config_.encodeCodecConfig.h264Config;
        h264.level = NV_ENC_LEVEL_H264_42;
        h264.chromaFormatIDC = 1;
        h264.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        h264.repeatSPSPPS = 1;
        h264.disableSPSPPS = 0;
        config_.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        config_.rcParams.enableLookahead = 0;
        config_.rcParams.lookaheadDepth = 0;
        config_.rcParams.zeroReorderDelay = 1;
        config_.rcParams.averageBitRate = config_.rcParams.maxBitRate = bitrate;
        params_.encodeConfig = &config_;
        if (api_.nvEncInitializeEncoder(session_, &params_) != NV_ENC_SUCCESS)
            return false;
        NV_ENC_CREATE_INPUT_BUFFER source{};
        source.version = NV_ENC_CREATE_INPUT_BUFFER_VER;
        source.width = width;
        source.height = height;
        source.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
        if (api_.nvEncCreateInputBuffer(session_, &source) != NV_ENC_SUCCESS)
            return false;
        input_ = source.inputBuffer;
        NV_ENC_CREATE_BITSTREAM_BUFFER target{};
        target.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (api_.nvEncCreateBitstreamBuffer(session_, &target) != NV_ENC_SUCCESS)
            return false;
        output_ = target.bitstreamBuffer;
        return true;
    }

    bool encode(int fps, uint32_t bitrate, bool key, void *context, FillNv12 fill, WriteH264 write)
    {
        if (fps < 1 || fps > 60 || !bitrate || !fill || !write)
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
        NV_ENC_PIC_PARAMS picture{};
        picture.version = NV_ENC_PIC_PARAMS_VER;
        picture.inputBuffer = input_;
        picture.inputWidth = params_.encodeWidth;
        picture.inputHeight = params_.encodeHeight;
        picture.inputPitch = source.pitch;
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
            write(context, static_cast<const uint8_t *>(packet.bitstreamBufferPtr), packet.bitstreamSizeInBytes,
                  packet.pictureType == NV_ENC_PIC_TYPE_IDR);
        return api_.nvEncUnlockBitstream(session_, output_) == NV_ENC_SUCCESS && copied;
    }

private:
    Cuda cuda_;
    NvencFunctions *library_ = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api_{};
    NV_ENC_INITIALIZE_PARAMS params_{};
    NV_ENC_CONFIG config_{};
    void *session_ = nullptr;
    NV_ENC_INPUT_PTR input_ = nullptr;
    NV_ENC_OUTPUT_PTR output_ = nullptr;
    uint32_t index_ = 0;
};

class Decoder {
public:
    ~Decoder()
    {
        CurrentContext current(cuda_);
        if (parser_)
            api_->cuvidDestroyVideoParser(parser_);
        if (decoder_)
            api_->cuvidDestroyDecoder(decoder_);
        cuvid_free_functions(&api_);
    }

    bool open()
    {
        if (!cuda_.open() || cuvid_load_functions(&api_, nullptr) || !api_->cuvidGetDecoderCaps)
            return false;
        CurrentContext current(cuda_);
        CUVIDDECODECAPS caps{};
        caps.eCodecType = cudaVideoCodec_H264;
        caps.eChromaFormat = cudaVideoChromaFormat_420;
        if (!current.active || api_->cuvidGetDecoderCaps(&caps) != CUDA_SUCCESS || !caps.bIsSupported ||
            !(caps.nOutputFormatMask & (1u << cudaVideoSurfaceFormat_NV12)) ||
            caps.nMaxWidth < 1920 || caps.nMaxHeight < 1088 || caps.nMaxMBCount < 120 * 68)
            return false;
        CUVIDPARSERPARAMS params{};
        params.CodecType = cudaVideoCodec_H264;
        params.ulMaxNumDecodeSurfaces = 1;
        params.pUserData = this;
        params.pfnSequenceCallback = configure;
        params.pfnDecodePicture = picture;
        return api_->cuvidCreateVideoParser(&parser_, &params) == CUDA_SUCCESS;
    }

    bool decode(const uint8_t *data, size_t size, void *context, WriteNv12 write)
    {
        if (!data || !size || size > MaxH264FrameBytes || !write)
            return false;
        CurrentContext current(cuda_);
        index_ = -1;
        CUVIDSOURCEDATAPACKET packet{};
        packet.flags = CUVID_PKT_ENDOFPICTURE;
        packet.payload = data;
        packet.payload_size = static_cast<unsigned long>(size);
        if (!current.active || api_->cuvidParseVideoData(parser_, &packet) != CUDA_SUCCESS || index_ < 0)
            return false;
        pixels_.resize(size_t(width_) * height_ * 3 / 2);
        CUVIDPROCPARAMS processing{};
        processing.progressive_frame = 1;
        unsigned long long nv12 = 0;
        unsigned pitch = 0;
        if (api_->cuvidMapVideoFrame(decoder_, index_, &nv12, &pitch, &processing) != CUDA_SUCCESS)
            return false;
        CUDA_MEMCPY2D copy{};
        copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = nv12;
        copy.srcPitch = pitch;
        copy.dstMemoryType = CU_MEMORYTYPE_HOST;
        copy.dstHost = pixels_.data();
        copy.dstPitch = copy.WidthInBytes = width_;
        copy.Height = height_ * 3 / 2;
        CUVIDGETDECODESTATUS status{};
        const bool copied = api_->cuvidGetDecodeStatus(decoder_, index_, &status) == CUDA_SUCCESS &&
                            status.decodeStatus == cuvidDecodeStatus_Success &&
                            cuda_.api->cuMemcpy2D(&copy) == CUDA_SUCCESS;
        return api_->cuvidUnmapVideoFrame(decoder_, nv12) == CUDA_SUCCESS && copied &&
               write(context, width_, height_, pixels_.data(), width_, pixels_.data() + width_ * height_, width_);
    }

private:
    static int CUDAAPI configure(void *context, CUVIDEOFORMAT *format)
    {
        auto &self = *static_cast<Decoder *>(context);
        const auto &area = format->display_area;
        if (format->codec != cudaVideoCodec_H264 || !format->progressive_sequence ||
            format->chroma_format != cudaVideoChromaFormat_420 || format->bit_depth_luma_minus8 ||
            format->bit_depth_chroma_minus8 || area.left || area.top || !validH264Size(area.right, area.bottom) ||
            format->coded_width != unsigned((area.right + 15) / 16 * 16) ||
            format->coded_height != unsigned((area.bottom + 15) / 16 * 16) ||
            !format->min_num_decode_surfaces || format->min_num_decode_surfaces > 32)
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
        info.ulNumDecodeSurfaces = format->min_num_decode_surfaces;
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

    Cuda cuda_;
    CuvidFunctions *api_ = nullptr;
    CUvideoparser parser_ = nullptr;
    CUvideodecoder decoder_ = nullptr;
    int index_ = -1;
    int width_ = 0;
    int height_ = 0;
    std::vector<uint8_t> pixels_;
};

}

const RemoteH264 &hardwareVideo()
{
    static const RemoteH264 api{
        [](int width, int height, int fps, uint32_t bitrate) -> void * {
            auto encoder = std::make_unique<Encoder>();
            return encoder->open(width, height, fps, bitrate) ? encoder.release() : nullptr;
        },
        [](void *encoder) { delete static_cast<Encoder *>(encoder); },
        [](void *encoder, int fps, uint32_t bitrate, bool key, void *context, FillNv12 fill, WriteH264 write) {
            return encoder && static_cast<Encoder *>(encoder)->encode(fps, bitrate, key, context, fill, write);
        },
        []() -> void * {
            auto decoder = std::make_unique<Decoder>();
            return decoder->open() ? decoder.release() : nullptr;
        },
        [](void *decoder) { delete static_cast<Decoder *>(decoder); },
        [](void *decoder, const uint8_t *data, size_t size, void *context, WriteNv12 write) {
            return decoder && static_cast<Decoder *>(decoder)->decode(data, size, context, write);
        }
    };
    return api;
}

}
