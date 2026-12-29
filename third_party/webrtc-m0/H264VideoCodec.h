#pragma once

#include "EncoderAvailability.h"
#include "HardwareH264.h"
#include "VideoBridge.h"
#include "api/make_ref_counted.h"
#include "api/video/encoded_image.h"
#include "api/video/i420_buffer.h"
#include "api/video/video_timing.h"
#include "api/video_codecs/video_decoder_factory.h"
#include "api/video_codecs/video_encoder_factory.h"
#include "modules/video_coding/codecs/interface/common_constants.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "rtc_base/time_utils.h"
#include "third_party/libyuv/include/libyuv.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace miniremote {

inline webrtc::CodecParameterMap h264Parameters(int avcLevel)
{
    return {{"profile-level-id", avcLevel == 52 ? "640034" : avcLevel == 51 ? "640033" : "64002a"},
            {"packetization-mode", "1"}, {"level-asymmetry-allowed", "1"}};
}

inline bool matchesH264(const webrtc::CodecParameterMap &parameters, int avcLevel)
{
    for (const auto &[key, value] : h264Parameters(avcLevel)) {
        const auto found = parameters.find(key);
        if (found == parameters.end() || found->second != value)
            return false;
    }
    return true;
}

inline webrtc::CodecParameterMap hevcParameters(int hevcLevel)
{
    return {{"profile-id", "1"}, {"tier-flag", "0"}, {"level-id", std::to_string(hevcLevel)}, {"tx-mode", "SRST"}};
}

inline bool matchesHardwareFormat(const webrtc::CodecParameterMap &parameters, int avcLevel, bool hevc, int hevcLevel)
{
    return hevc ? parameters == hevcParameters(hevcLevel) : matchesH264(parameters, avcLevel);
}

// V6 and HEVC use the same frame callbacks, but distinct codec factories and SDP.
struct H264Backend {
    RemoteH264 api;
    RemoteVideoRoute route{};
    int avcLevel = 42;
    bool hevc = false;
    int hevcLevel = 123;
    bool highRate = false;
    bool avcUhd = false;
    bool software = false;
    bool extended() const { return avcUhd || (hevc && hevcLevel >= 153); }
    uint32_t maxKbps() const { return extended() ? 40000 : avcLevel >= 51 ? 16000 : 8000; }
    bool validSize(int w, int h) const { return validVideoSize(w, h, extended()); }
    bool permitsRate(int w, int h, int fps) const
    {
        if (software && fps > 60)
            return false;
        if (avcUhd) {
            const int required = avcLevelIdc(w, h, fps ? fps : 60);
            return required && required <= avcLevel;
        }
        if (fps <= 60)
            return true;
        if (!hevc)
            return avcLevel >= 52 || (avcLevel == 51 && (fps <= 120 || (w <= 1280 && h <= 720)));
        return hevcLevel >= 183 || (hevcLevel >= 156 && fps <= 120) ||
               (hevcLevel >= 153 && w <= 2560 && h <= 1440);
    }
    webrtc::VideoCodecType codecType() const
    {
        return hevc ? webrtc::kVideoCodecH265 : webrtc::kVideoCodecH264;
    }

    std::atomic_int targetFps{0};
    EncoderAvailability availability;
    std::atomic_bool failed{false};
    std::atomic_int badKeys{0};
    std::atomic_bool textureFailed{false};
    std::mutex timingMutex;
    int64_t encoderInputs = 0;
    int64_t encoderWaitUs = 0;
};

class TextureBuffer : public webrtc::VideoFrameBuffer {
public:
    explicit TextureBuffer(RemoteTexture input) : input_(input) {}
    ~TextureBuffer() override { input_.release(input_.handle); }
    Type type() const override { return Type::kNative; }
    int width() const override { return input_.width; }
    int height() const override { return input_.height; }
    webrtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override { return nullptr; }
    const RemoteTexture &input() const { return input_; }

private:
    RemoteTexture input_;
};

class H264Encoder final : public webrtc::VideoEncoder {
public:
    explicit H264Encoder(std::shared_ptr<H264Backend> backend) : backend_(std::move(backend)) {}
    ~H264Encoder() override { Release(); }

    int InitEncode(const webrtc::VideoCodec *codec, const Settings &) override
    {
        Release();
        if (!codec || codec->codecType != backend_->codecType() || !backend_->validSize(codec->width, codec->height))
            return fail();
        fps_ = std::clamp<int>(codec->maxFramerate, 1, 60);
        bitrate_ = std::clamp<uint32_t>(codec->startBitrate, 1, backend_->maxKbps()) * 1000;
        width_ = codec->width;
        height_ = codec->height;
        // The first input determines the D3D11 device or the CPU upload path.
        needKey_ = true;
        return WEBRTC_VIDEO_CODEC_OK;
    }

    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback *callback) override
    {
        callback_ = callback;
        return WEBRTC_VIDEO_CODEC_OK;
    }

    int32_t Release() override
    {
        closeEncoder();
        width_ = height_ = 0;
        return WEBRTC_VIDEO_CODEC_OK;
    }

    void SetRates(const RateControlParameters &rates) override
    {
        if (rates.framerate_fps > 0)
            fps_ = int(std::clamp(rates.framerate_fps, 1.0, 60.0) + 0.5);
        bitrate_ = std::min<uint32_t>(rates.bitrate.get_sum_bps(), backend_->maxKbps() * 1000);
        if (!bitrate_)
            needKey_ = true;
    }

    EncoderInfo GetEncoderInfo() const override
    {
        EncoderInfo info;
        info.implementation_name = backend_->software ? "OpenH264" : "NVENC";
        info.is_hardware_accelerated = !backend_->software;
        info.supports_native_handle = backend_->api.openTextureEncoder && backend_->api.encodeTexture;
        info.requested_resolution_alignment = 2;
        return info;
    }

    int32_t Encode(const webrtc::VideoFrame &frame, const std::vector<webrtc::VideoFrameType> *types) override
    {
        if (!width_ || !callback_)
            return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
        if (!bitrate_)
            return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
        const EncoderAvailability::Encoding encoding(backend_->availability);
        // Source::tick timestamps both CPU and native frames on this monotonic clock.
        const auto now = webrtc::TimeMicros();
        if (frame.timestamp_us() > 0 && frame.timestamp_us() <= now) {
            const std::lock_guard lock(backend_->timingMutex);
            ++backend_->encoderInputs;
            backend_->encoderWaitUs += now - frame.timestamp_us();
        }
        if (types && !types->empty() && types->front() == webrtc::VideoFrameType::kVideoFrameKey)
            needKey_ = true;
        const auto buffer = frame.video_frame_buffer();
        if (!buffer || buffer->width() != width_ || buffer->height() != height_)
            return fail();
        struct Job {
            webrtc::scoped_refptr<webrtc::I420BufferInterface> pixels;
            webrtc::EncodedImage image;
        } job;
        const auto fill = [](void *context, uint8_t *luma, int stride, uint8_t *uv, int uvStride) {
            const auto &source = *static_cast<Job *>(context)->pixels;
            return libyuv::I420ToNV12(source.DataY(), source.StrideY(), source.DataU(), source.StrideU(),
                                      source.DataV(), source.StrideV(), luma, stride, uv, uvStride,
                                      source.width(), source.height()) == 0;
        };
        const auto write = [](void *context, const uint8_t *data, size_t size, bool key) {
            if (!data || !size || size > MaxH264FrameBytes)
                return false;
            auto &image = static_cast<Job *>(context)->image;
            image.SetEncodedData(webrtc::EncodedImageBuffer::Create(data, size));
            image.set_frame_type(key ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta);
            return true;
        };
        const auto &api = backend_->api;
        // A measured input rate can cross 60 repeatedly. Only a negotiated tier
        // change should reopen NVENC and emit a new SPS/IDR at the same resolution.
        const int target = backend_->targetFps.load();
        // A queued frame may predate a switch to a faster, smaller tier.
        if (!backend_->permitsRate(width_, height_, target ? target : fps_))
            return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
        if (target != encoderTarget_) {
            closeEncoder();
            encoderTarget_ = target;
        }
        const int fps = target ? target : fps_;
        // Smaller desktops may use a lower level. Bound the previous rate
        // allocation during switches.
        uint32_t bitrate = bitrate_;
        if (backend_->extended()) {
            const bool hd = width_ <= 1920 && height_ <= 1080;
            const uint32_t limit = fps > 60 ? (hd ? 16'000'000 : 30'000'000)
                                           : (hd ? 8'000'000 : 40'000'000);
            bitrate = std::min(bitrate, limit);
        }
        if (buffer->type() == webrtc::VideoFrameBuffer::Type::kNative) {
            // remoteVideoSendTexture is the only native producer on this sender.
            const auto &input = static_cast<TextureBuffer *>(buffer.get())->input();
            if (backend_->textureFailed)
                return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
            if (!encoder_) {
                encoder_ = api.openTextureEncoder(input.bgra, width_, height_, fps, bitrate);
                textureEncoder_ = encoder_ != nullptr;
            }
            if (!textureEncoder_ || !api.encodeTexture(encoder_, input.bgra, fps, bitrate, needKey_, &job, write) ||
                !job.image.size() || (needKey_ && !job.image.IsKey())) {
                backend_->textureFailed = true;
                const char *reason = encoder_ ? "nvenc_texture_encode" : "nvenc_texture_open";
                closeEncoder();
                input.complete(input.handle, reason);
                return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
            }
            input.complete(input.handle, nullptr);
        } else {
            if (textureEncoder_)
                closeEncoder();
            if (!encoder_) {
                const auto &route = backend_->route;
                encoder_ = route.openEncoder ? route.openEncoder(route.context, width_, height_, fps, bitrate)
                                             : api.openEncoder(width_, height_, fps, bitrate);
            }
            job.pixels = buffer->ToI420();
            if (!encoder_ || !job.pixels || job.pixels->width() != width_ || job.pixels->height() != height_ ||
                !api.encode(encoder_, fps, bitrate, needKey_, &job, fill, write) || !job.image.size())
                return fail();
        }
        auto &image = job.image;
        image._encodedWidth = width_;
        image._encodedHeight = height_;
        image.SetRtpTimestamp(frame.rtp_timestamp());
        // Request immediate playout when the peer negotiated the RTP extension.
        image.SetPlayoutDelay(webrtc::VideoPlayoutDelay::Minimal());
        image.capture_time_ms_ = frame.timestamp_us() / 1000;
        const bool key = image.IsKey();
        if (needKey_ && !key)
            return fail();
        webrtc::CodecSpecificInfo codec;
        codec.codecType = backend_->codecType();
        if (!backend_->hevc)
            codec.codecSpecific.H264 = {webrtc::H264PacketizationMode::NonInterleaved, webrtc::kNoTemporalIdx, false, key};
        needKey_ = callback_->OnEncodedImage(image, &codec).error != webrtc::EncodedImageCallback::Result::OK;
        return needKey_ ? WEBRTC_VIDEO_CODEC_ERROR : WEBRTC_VIDEO_CODEC_OK;
    }

private:
    int fail()
    {
        backend_->failed = true;
        return WEBRTC_VIDEO_CODEC_ERROR;
    }

    void closeEncoder()
    {
        if (encoder_)
            backend_->api.closeEncoder(std::exchange(encoder_, nullptr));
        textureEncoder_ = false;
        needKey_ = true;
    }

    std::shared_ptr<H264Backend> backend_;
    bool textureEncoder_ = false;
    int encoderTarget_ = 0;
    void *encoder_ = nullptr;
    webrtc::EncodedImageCallback *callback_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    int fps_ = 0;
    uint32_t bitrate_ = 0;
    bool needKey_ = true;
};

class SurfaceBuffer : public webrtc::VideoFrameBuffer {
public:
    explicit SurfaceBuffer(RemoteSurface surface) : surface_(surface) {}
    ~SurfaceBuffer() override { surface_.release(surface_.handle); }
    Type type() const override { return Type::kNative; }
    int width() const override { return surface_.width; }
    int height() const override { return surface_.height; }
    const RemoteSurface &surface() const { return surface_; }

    webrtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override
    {
        auto pixels = webrtc::I420Buffer::Create(width(), height());
        const auto write = [](void *context, int w, int h, const uint8_t *y, int stride,
                              const uint8_t *uv, int uvStride) {
            auto &out = *static_cast<webrtc::I420Buffer *>(context);
            return w == out.width() && h == out.height() && y && uv && stride >= w && uvStride >= w &&
                   libyuv::NV12ToI420(y, stride, uv, uvStride, out.MutableDataY(), out.StrideY(),
                                      out.MutableDataU(), out.StrideU(), out.MutableDataV(), out.StrideV(), w, h) == 0;
        };
        if (!surface_.read(surface_.handle, pixels.get(), write))
            return nullptr;
        return pixels;
    }

private:
    RemoteSurface surface_;
};

class H264Decoder final : public webrtc::VideoDecoder {
public:
    explicit H264Decoder(std::shared_ptr<H264Backend> backend) : backend_(std::move(backend)) {}
    ~H264Decoder() override { Release(); }

    bool Configure(const Settings &settings) override
    {
        Release();
        if (settings.codec_type() != backend_->codecType())
            return false;
        const auto &route = backend_->route;
        decoder_ = route.openDecoder ? route.openDecoder(route.context) : backend_->api.openDecoder();
        if (!decoder_)
            backend_->failed = true;
        return decoder_ != nullptr;
    }

    int32_t RegisterDecodeCompleteCallback(webrtc::DecodedImageCallback *callback) override
    {
        callback_ = callback;
        return WEBRTC_VIDEO_CODEC_OK;
    }

    int32_t Release() override
    {
        if (decoder_)
            backend_->api.closeDecoder(std::exchange(decoder_, nullptr));
        return WEBRTC_VIDEO_CODEC_OK;
    }

    DecoderInfo GetDecoderInfo() const override
    {
#ifdef WEBRTC_WIN
        if (backend_->software)
            return {"FFmpeg", false};
        return {"NVDEC", true};
#else
        return {"VideoToolbox", true};
#endif
    }

    int32_t Decode(const webrtc::EncodedImage &image, int64_t) override
    {
        if (!decoder_ || !callback_)
            return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
        RemoteSurface surface;
        const bool decoded = image.size() && image.size() <= MaxH264FrameBytes &&
                             backend_->api.decode(decoder_, image.data(), image.size(), &surface);
        if (decoded && !surface.handle)
            return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
        if (!decoded || !backend_->validSize(surface.width, surface.height) || !surface.handle || !surface.release || !surface.read) {
            if (surface.handle && surface.release)
                surface.release(surface.handle);
            if (image.IsKey() && ++backend_->badKeys >= 3)
                backend_->failed = true;
            return WEBRTC_VIDEO_CODEC_ERROR;
        }
        backend_->badKeys = 0;
        auto pixels = webrtc::make_ref_counted<SurfaceBuffer>(surface);
        auto frame = webrtc::VideoFrame::Builder().set_video_frame_buffer(pixels)
                         .set_rtp_timestamp(image.RtpTimestamp()).build();
        return callback_->Decoded(frame);
    }

private:
    std::shared_ptr<H264Backend> backend_;
    void *decoder_ = nullptr;
    webrtc::DecodedImageCallback *callback_ = nullptr;
};

template <class Factory, class Interface, class Implementation>
class H264Factory final : public Factory {
public:
    H264Factory(std::shared_ptr<H264Backend> backend, int avcLevel, bool hevc, int hevcLevel)
        : backend_(std::move(backend)), avcLevel_(avcLevel), hevc_(hevc), hevcLevel_(hevcLevel) {}

    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override
    {
        if (hevc_)
            return {{"H265", hevcParameters(hevcLevel_)}};
        return {{"H264", h264Parameters(avcLevel_)}};
    }

    std::unique_ptr<Interface> Create(const webrtc::Environment &, const webrtc::SdpVideoFormat &format) override
    {
        if (!backend_ || format.name != (hevc_ ? "H265" : "H264") ||
            !matchesHardwareFormat(format.parameters, avcLevel_, hevc_, hevcLevel_))
            return {};
        return std::make_unique<Implementation>(backend_);
    }

private:
    std::shared_ptr<H264Backend> backend_;
    const int avcLevel_;
    const bool hevc_;
    const int hevcLevel_;
};

using H264EncoderFactory = H264Factory<webrtc::VideoEncoderFactory, webrtc::VideoEncoder, H264Encoder>;
using H264DecoderFactory = H264Factory<webrtc::VideoDecoderFactory, webrtc::VideoDecoder, H264Decoder>;

}
