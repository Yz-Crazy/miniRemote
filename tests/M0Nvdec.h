#pragma once

#include "M0TextureSequence.h"

#include <QByteArrayView>
#include <QSize>
#include <QString>
#include <d3d11.h>

#define FFNV_LOAD_FUNC(path) LoadLibraryExA(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
#define FFNV_SYM_FUNC(lib, sym) GetProcAddress(lib, sym)
#define FFNV_FREE_FUNC(lib) FreeLibrary(lib)
#include <ffnvcodec/dynlink_loader.h>

namespace remote::m0 {

class NvdecReplay final {
public:
    explicit NvdecReplay(QSize size) : width(size.width()), height(size.height()) {}
    NvdecReplay(const NvdecReplay &) = delete;
    NvdecReplay &operator=(const NvdecReplay &) = delete;

    ~NvdecReplay()
    {
        if (parser)
            video->cuvidDestroyVideoParser(parser);
        if (decoder)
            video->cuvidDestroyDecoder(decoder);
        for (auto resource : resources) {
            if (resource)
                cuda->cuGraphicsUnregisterResource(resource);
        }
        if (rgba)
            cuda->cuMemFree(rgba);
        if (module)
            cuda->cuModuleUnload(module);
        if (context)
            cuda->cuCtxDestroy(context);
        cuvid_free_functions(&video);
        cuda_free_functions(&cuda);
    }

    bool initialize(IDXGIAdapter *adapter, const std::array<ID3D11Texture2D *, textureCount> &textures)
    {
        if (!initializeDecoder(adapter))
            return false;
        if (!check(cuda->cuModuleLoadData(&module, conversion), "cuModuleLoadData")
            || !check(cuda->cuModuleGetFunction(&kernel, module, "nv12_rgba"), "cuModuleGetFunction")
            || !check(cuda->cuMemAllocPitch(&rgba, &stride, width * 4, height, 4), "cuMemAllocPitch"))
            return false;
        for (int index = 0; index < textureCount; ++index) {
            if (!check(cuda->cuGraphicsD3D11RegisterResource(&resources[index], textures[index], 0),
                       "cuGraphicsD3D11RegisterResource"))
                return false;
        }
        return true;
    }

    bool initializeDecoder(IDXGIAdapter *adapter)
    {
        if (cuda_load_functions(&cuda, nullptr) || cuvid_load_functions(&video, nullptr))
            return fail("load_nvidia_driver");
        CUdevice device{};
        if (!check(cuda->cuInit(0), "cuInit")
            || !check(cuda->cuD3D11GetDevice(&device, adapter), "cuD3D11GetDevice")
            || !check(cuda->cuCtxCreate(&context, 0, device), "cuCtxCreate"))
            return false;
        CUVIDPARSERPARAMS params{};
        params.CodecType = cudaVideoCodec_H264;
        params.ulMaxNumDecodeSurfaces = 1;
        params.pUserData = this;
        params.pfnSequenceCallback = configure;
        params.pfnDecodePicture = decode;
        return check(video->cuvidCreateVideoParser(&parser, &params), "cuvidCreateVideoParser");
    }

    bool write(QByteArrayView bytes, int slot)
    {
        return process(bytes, resources[slot]);
    }

    bool decodeOnly(QByteArrayView bytes)
    {
        return process(bytes, nullptr);
    }

    QString error;

private:
    bool process(QByteArrayView bytes, CUgraphicsResource resource)
    {
        picture = -1;
        CUVIDSOURCEDATAPACKET packet{};
        packet.flags = CUVID_PKT_ENDOFPICTURE;
        packet.payload = reinterpret_cast<const unsigned char *>(bytes.data());
        packet.payload_size = static_cast<unsigned long>(bytes.size());
        if (!check(video->cuvidParseVideoData(parser, &packet), "cuvidParseVideoData") || !error.isEmpty())
            return false;
        if (picture < 0)
            return fail("missing_decoded_picture");
        CUVIDPROCPARAMS processing{};
        processing.progressive_frame = 1;
        unsigned long long nv12 = 0;
        unsigned int pitch = 0;
        if (!check(video->cuvidMapVideoFrame(decoder, picture, &nv12, &pitch, &processing), "cuvidMapVideoFrame"))
            return false;
        CUVIDGETDECODESTATUS status{};
        if (check(video->cuvidGetDecodeStatus(decoder, picture, &status), "cuvidGetDecodeStatus")) {
            if (status.decodeStatus != cuvidDecodeStatus_Success)
                fail("invalid_decode_status", int(status.decodeStatus));
            else if (resource && check(cuda->cuGraphicsMapResources(1, &resource, nullptr), "cuGraphicsMapResources")) {
                convert(nv12, pitch, resource);
                check(cuda->cuGraphicsUnmapResources(1, &resource, nullptr), "cuGraphicsUnmapResources");
            }
        }
        check(video->cuvidUnmapVideoFrame(decoder, nv12), "cuvidUnmapVideoFrame");
        return error.isEmpty();
    }

    bool fail(const char *operation, int code = 0)
    {
        if (error.isEmpty()) {
            error = QString::fromLatin1(operation);
            if (code)
                error += QStringLiteral(":%1").arg(code);
        }
        return false;
    }

    bool check(CUresult result, const char *operation)
    {
        return result == CUDA_SUCCESS || fail(operation, int(result));
    }

    static int CUDAAPI configure(void *data, CUVIDEOFORMAT *format)
    {
        auto &self = *static_cast<NvdecReplay *>(data);
        const auto &area = format->display_area;
        if (self.decoder || format->codec != cudaVideoCodec_H264 || !format->progressive_sequence
            || format->chroma_format != cudaVideoChromaFormat_420 || format->bit_depth_luma_minus8
            || format->bit_depth_chroma_minus8 || format->coded_width != unsigned(self.width)
            || format->coded_height != unsigned((self.height + 15) / 16 * 16)
            || area.left || area.top || area.right != self.width || area.bottom != self.height)
            return self.fail("unsupported_video_format");
        CUVIDDECODECREATEINFO info{};
        info.CodecType = format->codec;
        info.ChromaFormat = format->chroma_format;
        info.ulWidth = format->coded_width;
        info.ulHeight = format->coded_height;
        info.ulTargetWidth = info.display_area.right = static_cast<short>(self.width);
        info.ulTargetHeight = info.display_area.bottom = static_cast<short>(self.height);
        info.ulNumDecodeSurfaces = format->min_num_decode_surfaces;
        info.ulNumOutputSurfaces = 1;
        info.OutputFormat = cudaVideoSurfaceFormat_NV12;
        info.ulCreationFlags = cudaVideoCreate_PreferCUVID;
        if (!self.check(self.video->cuvidCreateDecoder(&self.decoder, &info), "cuvidCreateDecoder"))
            return 0;
        return int(info.ulNumDecodeSurfaces);
    }

    static int CUDAAPI decode(void *data, CUVIDPICPARAMS *params)
    {
        auto &self = *static_cast<NvdecReplay *>(data);
        if (!self.decoder || self.picture >= 0 || params->field_pic_flag)
            return self.fail("unexpected_picture");
        self.picture = params->CurrPicIdx;
        return self.check(self.video->cuvidDecodePicture(self.decoder, params), "cuvidDecodePicture");
    }

    void convert(unsigned long long nv12, unsigned pitch, CUgraphicsResource resource)
    {
        CUDA_MEMCPY2D copy{};
        copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = rgba;
        copy.srcPitch = stride;
        copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
        copy.WidthInBytes = width * 4;
        copy.Height = height;
        if (!check(cuda->cuGraphicsSubResourceGetMappedArray(&copy.dstArray, resource, 0, 0), "cuGraphicsSubResourceGetMappedArray"))
            return;
        unsigned outputPitch = static_cast<unsigned>(stride);
        void *args[]{&nv12, &pitch, &rgba, &outputPitch, &height};
        if (check(cuda->cuLaunchKernel(kernel, width / 32, height / 8, 1, 32, 8, 1, 0, nullptr, args, nullptr), "cuLaunchKernel")) {
            check(cuda->cuMemcpy2D(&copy), "cuMemcpy2D");
            check(cuda->cuStreamSynchronize(nullptr), "cuStreamSynchronize");
        }
    }

    int width;
    int height;
    CudaFunctions *cuda = nullptr;
    CuvidFunctions *video = nullptr;
    CUcontext context{};
    CUmodule module{};
    CUfunction kernel{};
    CUdeviceptr rgba{};
    size_t stride = 0;
    CUvideoparser parser{};
    CUvideodecoder decoder{};
    int picture = -1;
    std::array<CUgraphicsResource, textureCount> resources{};

    static constexpr char conversion[] = R"ptx(
.version 6.0
.target sm_52
.address_size 64
.visible .entry nv12_rgba(.param .u64 inputPtr, .param .u32 pitch, .param .u64 outputPtr, .param .u32 stride, .param .u32 rows)
{
    .reg .u64 src, dst, addr;
    .reg .u32 col, row, step, offset, temp;
    .reg .s32 luma, chromaU, chromaV, channelR, channelG, channelB;
    ld.param.u64 src, [inputPtr];
    ld.param.u64 dst, [outputPtr];
    ld.param.u32 step, [pitch];
    mov.u32 col, %ctaid.x;
    mov.u32 temp, %tid.x;
    mad.lo.u32 col, col, 32, temp;
    mov.u32 row, %ctaid.y;
    mov.u32 temp, %tid.y;
    mad.lo.u32 row, row, 8, temp;
    mad.lo.u32 offset, row, step, col;
    cvt.u64.u32 addr, offset;
    add.u64 addr, src, addr;
    ld.global.u8 luma, [addr];
    shr.u32 offset, row, 1;
    ld.param.u32 temp, [rows];
    add.u32 offset, offset, temp;
    and.b32 temp, col, 0xfffffffe;
    mad.lo.u32 offset, offset, step, temp;
    cvt.u64.u32 addr, offset;
    add.u64 addr, src, addr;
    ld.global.u8 chromaU, [addr];
    ld.global.u8 chromaV, [addr+1];
    sub.s32 chromaU, chromaU, 128;
    sub.s32 chromaV, chromaV, 128;
    mad.lo.s32 luma, luma, 298, -4640;
    mad.lo.s32 channelR, chromaV, 409, luma;
    mad.lo.s32 channelG, chromaU, -100, luma;
    mad.lo.s32 channelG, chromaV, -208, channelG;
    mad.lo.s32 channelB, chromaU, 516, luma;
    shr.s32 channelR, channelR, 8;
    shr.s32 channelG, channelG, 8;
    shr.s32 channelB, channelB, 8;
    cvt.sat.u8.s32 channelR, channelR;
    cvt.sat.u8.s32 channelG, channelG;
    cvt.sat.u8.s32 channelB, channelB;
    ld.param.u32 step, [stride];
    shl.b32 temp, col, 2;
    mad.lo.u32 offset, row, step, temp;
    cvt.u64.u32 addr, offset;
    add.u64 addr, dst, addr;
    mov.u32 temp, 255;
    st.global.v4.u8 [addr], {channelR, channelG, channelB, temp};
    ret;
}
)ptx";
};

}
