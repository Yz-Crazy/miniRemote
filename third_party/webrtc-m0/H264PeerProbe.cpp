#include "api/audio/create_audio_device_module.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_modular_peer_connection_factory.h"
#include "api/dtls_transport_interface.h"
#include "api/enable_media.h"
#include "api/environment/environment_factory.h"
#include "api/jsep.h"
#include "api/make_ref_counted.h"
#include "api/peer_connection_interface.h"
#include "api/rtp_parameters.h"
#include "api/rtp_receiver_interface.h"
#include "api/rtp_sender_interface.h"
#include "api/rtp_transceiver_interface.h"
#include "api/transport/bitrate_settings.h"
#include "api/video/encoded_image.h"
#include "api/video/i420_buffer.h"
#include "api/video/video_broadcaster.h"
#include "api/video/video_frame.h"
#include "api/video_codecs/video_decoder_factory.h"
#include "api/video_codecs/video_encoder_factory.h"
#include "common_video/h264/h264_common.h"
#include "common_video/h264/sps_parser.h"
#include "media/base/codec.h"
#include "modules/video_coding/codecs/interface/common_constants.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "pc/session_description.h"
#include "pc/video_track_source.h"
#include "rtc_base/fake_network.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/thread.h"
#include "rtc_base/time_utils.h"

#ifdef WEBRTC_WIN
#include "rtc_base/win32_socket_init.h"
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using webrtc::PeerConnectionInterface;
using webrtc::SessionDescriptionInterface;

struct Format {
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    size_t frames;
    size_t maxBytes;
};

constexpr Format singleIdr{320, 240, 10, 1, 128 * 1024};
constexpr Format stream{1920, 1080, 120, 120, 8 * 1024 * 1024};
constexpr size_t maxFrameBytes = 2 * 1024 * 1024;
const webrtc::CodecParameterMap fmtp{
    {"profile-level-id", "640033"}, {"packetization-mode", "1"}, {"level-asymmetry-allowed", "1"},
};

using Frames = std::vector<webrtc::scoped_refptr<webrtc::EncodedImageBuffer>>;

Frames parseFixture(std::span<const uint8_t> input, const Format &format,
                    std::optional<size_t> liveIndex = std::nullopt)
{
    const size_t expected = liveIndex ? 1 : format.frames;
    const auto nals = webrtc::H264::FindNaluIndices(input);
    if (nals.empty() || nals.front().start_offset != 0)
        return {};
    Frames frames;
    size_t start = 0;
    int slices = 0;
    bool hasSps = false;
    bool hasPps = false;
    auto finishFrame = [&](size_t end) {
        if (!slices || end - start > maxFrameBytes || (format.frames == 1 && slices != 1))
            return false;
        const auto frame = input.subspan(start, end - start);
        frames.push_back(webrtc::EncodedImageBuffer::Create(frame.data(), frame.size()));
        start = end;
        slices = 0;
        return true;
    };
    for (const auto &nal : nals) {
        const auto payload = input.subspan(nal.payload_start_offset, nal.payload_size);
        if (payload.empty())
            return {};
        const auto type = webrtc::H264::ParseNaluType(payload.front());
        if (nal.start_offset == 0 && type != webrtc::H264::kAud)
            return {};
        switch (type) {
        case webrtc::H264::kAud:
            if (nal.start_offset != 0 && (!finishFrame(nal.start_offset) || frames.size() >= expected))
                return {};
            break;
        case webrtc::H264::kSps: {
            const auto sps = webrtc::SpsParser::ParseSps(payload.subspan(1));
            if (!sps || payload.size() < 4 || payload[1] != 100 || payload[2] != 0 || payload[3] != 51
                || sps->width != format.width || sps->height != format.height)
                return {};
            hasSps = true;
            break;
        }
        case webrtc::H264::kPps:
            hasPps = true;
            break;
        case webrtc::H264::kIdr:
            if (liveIndex.value_or(frames.size()) != 0 || !hasSps || !hasPps)
                return {};
            ++slices;
            break;
        case webrtc::H264::kSlice:
            if (liveIndex.value_or(frames.size()) == 0)
                return {};
            ++slices;
            break;
        default:
            break;
        }
    }
    if (!finishFrame(input.size()) || frames.size() != expected)
        return {};
    return frames;
}

class Source : public webrtc::VideoTrackSource {
public:
    Source() : VideoTrackSource(false) {}

    void tick(const webrtc::scoped_refptr<webrtc::I420Buffer> &buffer)
    {
        broadcaster.OnFrame(webrtc::VideoFrame::Builder()
            .set_video_frame_buffer(buffer)
            .set_timestamp_us(webrtc::TimeMicros())
            .build());
    }

private:
    webrtc::VideoSourceInterface<webrtc::VideoFrame> *source() override { return &broadcaster; }
    webrtc::VideoBroadcaster broadcaster;
};

struct Replay {
    explicit Replay(Format settings) : format(settings) {}

    const Format format;
    Frames frames;
    std::filesystem::path sourceDirectory;
    long long firstSourceReadUs = 0;
    long long firstForwardCheckUs = 0;
    long long lastSourceReadUs = 0;
    std::mutex mutex;
    std::vector<uint32_t> sent;
    std::vector<uint32_t> received;
    std::vector<uint8_t> bytes;
    bool live = false;
    std::vector<size_t> ends;
#ifdef WEBRTC_WIN
    std::vector<long long> sendQpc;
    std::vector<long long> receiveQpc;
#endif
    const char *error = nullptr;
};

#ifdef WEBRTC_WIN
long long counter()
{
    LARGE_INTEGER ticks{};
    QueryPerformanceCounter(&ticks);
    return ticks.QuadPart;
}
#endif

class ReplayEncoder final : public webrtc::VideoEncoder {
public:
    explicit ReplayEncoder(Replay &state) : replay(state) {}

    int InitEncode(const webrtc::VideoCodec *codec, const Settings &) override
    {
        if (codec->width != replay.format.width || codec->height != replay.format.height
            || (replay.format.frames > 1 && codec->maxFramerate != replay.format.fps)) {
            std::fprintf(stderr, "encoder_format=%ux%u max_fps=%u\n", static_cast<unsigned>(codec->width),
                         static_cast<unsigned>(codec->height), codec->maxFramerate);
            const std::lock_guard lock(replay.mutex);
            replay.error = "unexpected_encoder_format";
            return WEBRTC_VIDEO_CODEC_ERROR;
        }
        return WEBRTC_VIDEO_CODEC_OK;
    }

    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback *registered) override
    {
        callback = registered;
        return WEBRTC_VIDEO_CODEC_OK;
    }

    int32_t Release() override
    {
        callback = nullptr;
        return WEBRTC_VIDEO_CODEC_OK;
    }

    void SetRates(const RateControlParameters &) override {}

    EncoderInfo GetEncoderInfo() const override
    {
        EncoderInfo info;
        info.implementation_name = "MiniRemoteFixtureReplay";
        return info;
    }

    int32_t Encode(const webrtc::VideoFrame &frame, const std::vector<webrtc::VideoFrameType> *) override
    {
        if (!callback)
            return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
        size_t index = 0;
        if (replay.format.frames > 1) {
            const std::lock_guard lock(replay.mutex);
            index = replay.sent.size();
            if (index >= replay.frames.size() || !replay.frames[index])
                return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
            replay.sent.push_back(frame.rtp_timestamp());
#ifdef WEBRTC_WIN
            replay.sendQpc.push_back(counter());
#endif
        }
        webrtc::EncodedImage image;
        image.SetEncodedData(replay.frames[index]);
        image._encodedWidth = replay.format.width;
        image._encodedHeight = replay.format.height;
        image.SetRtpTimestamp(frame.rtp_timestamp());
        image.capture_time_ms_ = frame.timestamp_us() / 1000;
        image.set_frame_type(index == 0 ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta);
        webrtc::CodecSpecificInfo codec;
        codec.codecType = webrtc::kVideoCodecH264;
        codec.codecSpecific.H264 = {webrtc::H264PacketizationMode::NonInterleaved, webrtc::kNoTemporalIdx, false, index == 0};
        if (callback->OnEncodedImage(image, &codec).error != webrtc::EncodedImageCallback::Result::OK) {
            const std::lock_guard lock(replay.mutex);
            replay.error = "send_encoded_frame";
            return WEBRTC_VIDEO_CODEC_ERROR;
        }
        return WEBRTC_VIDEO_CODEC_OK;
    }

private:
    Replay &replay;
    webrtc::EncodedImageCallback *callback = nullptr;
};

class CaptureDecoder final : public webrtc::VideoDecoder {
public:
    explicit CaptureDecoder(Replay &state) : replay(state),
        placeholder(webrtc::I420Buffer::Create(state.format.width, state.format.height))
    {
        webrtc::I420Buffer::SetBlack(placeholder.get());
    }

    bool Configure(const Settings &settings) override { return settings.codec_type() == webrtc::kVideoCodecH264; }
    int32_t RegisterDecodeCompleteCallback(webrtc::DecodedImageCallback *registered) override
    {
        callback = registered;
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t Release() override
    {
        callback = nullptr;
        return WEBRTC_VIDEO_CODEC_OK;
    }

    int32_t Decode(const webrtc::EncodedImage &image, int64_t) override
    {
        {
            const std::lock_guard lock(replay.mutex);
            if (replay.format.frames == 1 && !replay.received.empty())
                return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
            if (!callback || image.IsKey() != replay.received.empty() || !image.size() || image.size() > maxFrameBytes
                || image.size() > replay.format.maxBytes - replay.bytes.size()
                || replay.received.size() >= replay.format.frames) {
                replay.error = "unexpected_received_frame";
                return WEBRTC_VIDEO_CODEC_ERROR;
            }
            replay.received.push_back(image.RtpTimestamp());
            replay.bytes.insert(replay.bytes.end(), image.begin(), image.end());
#ifdef WEBRTC_WIN
            if (replay.format.frames > 1)
                replay.receiveQpc.push_back(counter());
#endif
            if (replay.live)
                replay.ends.push_back(replay.bytes.size());
        }
        auto timingFrame = webrtc::VideoFrame::Builder().set_video_frame_buffer(placeholder)
            .set_rtp_timestamp(image.RtpTimestamp()).build();
        return callback->Decoded(timingFrame);
    }

private:
    Replay &replay;
    webrtc::scoped_refptr<webrtc::I420Buffer> placeholder;
    webrtc::DecodedImageCallback *callback = nullptr;
};

class EncoderFactory final : public webrtc::VideoEncoderFactory {
public:
    explicit EncoderFactory(Replay &state) : replay(state) {}

    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return {{"H264", fmtp}}; }
    std::unique_ptr<webrtc::VideoEncoder> Create(const webrtc::Environment &, const webrtc::SdpVideoFormat &) override
    {
        return std::make_unique<ReplayEncoder>(replay);
    }

private:
    Replay &replay;
};

class DecoderFactory final : public webrtc::VideoDecoderFactory {
public:
    explicit DecoderFactory(Replay &state) : replay(state) {}

    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return {{"H264", fmtp}}; }
    std::unique_ptr<webrtc::VideoDecoder> Create(const webrtc::Environment &, const webrtc::SdpVideoFormat &) override
    {
        return std::make_unique<CaptureDecoder>(replay);
    }

private:
    Replay &replay;
};

struct PeerObserver final : webrtc::PeerConnectionObserver {
    void OnSignalingChange(PeerConnectionInterface::SignalingState) override {}
    void OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface>) override {}
    void OnIceGatheringChange(PeerConnectionInterface::IceGatheringState) override {}
    void OnIceCandidate(const webrtc::IceCandidate *candidate) override
    {
        const auto &value = candidate->candidate();
        ++candidates;
        allLoopbackUdp &= value.protocol() == "udp" && webrtc::IPIsLoopback(value.address().ipaddr());
    }

    int candidates = 0;
    bool allLoopbackUdp = true;
};

struct CreateDescription : webrtc::CreateSessionDescriptionObserver {
    void OnSuccess(SessionDescriptionInterface *value) override { description.reset(value); finished = true; }
    void OnFailure(webrtc::RTCError error) override { std::fprintf(stderr, "%s\n", error.message()); finished = true; }
    std::unique_ptr<SessionDescriptionInterface> description;
    bool finished = false;
};

struct SetDescription : webrtc::SetSessionDescriptionObserver {
    void OnSuccess() override { success = true; finished = true; }
    void OnFailure(webrtc::RTCError error) override { std::fprintf(stderr, "%s\n", error.message()); finished = true; }
    bool finished = false;
    bool success = false;
};

template <class Predicate>
bool waitFor(Predicate ready)
{
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (ready())
            return true;
        webrtc::Thread::Current()->ProcessMessages(10);
    }
    return ready();
}

int h264Payload(const SessionDescriptionInterface &description)
{
    for (const auto &content : description.description()->contents()) {
        const auto *video = content.media_description()->as_video();
        if (!video || content.rejected)
            continue;
        for (const auto &codec : video->codecs()) {
            if (codec.name != "H264" || codec.clockrate != 90000)
                continue;
            for (const auto &[key, value] : fmtp) {
                const auto parameter = codec.params.find(key);
                if (parameter == codec.params.end() || parameter->second != value)
                    return -1;
            }
            return codec.id.value();
        }
    }
    return -1;
}

bool exchangeDescription(PeerConnectionInterface &origin, PeerObserver &observer, PeerConnectionInterface &remote,
                         bool isOffer, int &payload)
{
    const auto created = webrtc::make_ref_counted<CreateDescription>();
    if (isOffer)
        origin.CreateOffer(created.get(), {});
    else
        origin.CreateAnswer(created.get(), {});
    if (!waitFor([&] { return created->finished; }) || !created->description)
        return false;

    const auto local = webrtc::make_ref_counted<SetDescription>();
    origin.SetLocalDescription(local.get(), created->description.release());
    if (!waitFor([&] { return local->finished; }) || !local->success
        || !waitFor([&] { return origin.ice_gathering_state() == PeerConnectionInterface::kIceGatheringComplete; })
        || !observer.candidates || !observer.allLoopbackUdp)
        return false;

    const auto *description = origin.local_description();
    if (!description)
        return false;
    auto parsed = webrtc::CreateSessionDescription(description->GetType(), description->ToString());
    if (!parsed || (payload = h264Payload(*parsed)) < 0)
        return false;
    const auto received = webrtc::make_ref_counted<SetDescription>();
    remote.SetRemoteDescription(received.get(), parsed.release());
    return waitFor([&] { return received->finished; }) && received->success;
}

const char *run(Replay &replay, int &payload, int &srtpCipherSuite)
{
    webrtc::Thread *signaling = webrtc::ThreadManager::Instance()->WrapCurrentThread();
    const auto wrapped = std::unique_ptr<webrtc::Thread, void (*)(webrtc::Thread *)>(signaling, [](webrtc::Thread *) {
        webrtc::ThreadManager::Instance()->UnwrapCurrentThread();
    });
    auto network = webrtc::Thread::CreateWithSocketServer();
    if (!network->Start())
        return "network_thread";
    auto interfaces = std::make_unique<webrtc::FakeNetworkManager>(network.get());
    interfaces->AddInterface(webrtc::SocketAddress("127.0.0.1", 0));

    webrtc::PeerConnectionFactoryDependencies dependencies;
    dependencies.signaling_thread = signaling;
    dependencies.network_thread = network.get();
    dependencies.socket_factory = network->socketserver();
    dependencies.network_manager = std::move(interfaces);
    dependencies.env = webrtc::CreateEnvironment();
    dependencies.adm = webrtc::CreateAudioDeviceModule(*dependencies.env, webrtc::AudioDeviceModule::kDummyAudio);
    if (!dependencies.adm)
        return "create_dummy_audio_device";
    dependencies.audio_encoder_factory = webrtc::CreateBuiltinAudioEncoderFactory();
    dependencies.audio_decoder_factory = webrtc::CreateBuiltinAudioDecoderFactory();
    dependencies.video_encoder_factory = std::make_unique<EncoderFactory>(replay);
    dependencies.video_decoder_factory = std::make_unique<DecoderFactory>(replay);
    webrtc::EnableMedia(dependencies);
    const auto factory = webrtc::CreateModularPeerConnectionFactory(std::move(dependencies));
    if (!factory)
        return "peer_connection_factory";

    PeerObserver senderObserver;
    PeerObserver receiverObserver;
    PeerConnectionInterface::RTCConfiguration config;
    config.tcp_candidate_policy = PeerConnectionInterface::kTcpCandidatePolicyDisabled;
    auto senderResult = factory->CreatePeerConnectionOrError(config, webrtc::PeerConnectionDependencies(&senderObserver));
    auto receiverResult = factory->CreatePeerConnectionOrError(config, webrtc::PeerConnectionDependencies(&receiverObserver));
    if (!senderResult.ok() || !receiverResult.ok())
        return "create_peers";
    const auto sender = senderResult.MoveValue();
    const auto receiver = receiverResult.MoveValue();

    const auto source = webrtc::make_ref_counted<Source>();
    const auto track = factory->CreateVideoTrack(source, "m0-h264-fixture");
    if (!track)
        return "video_track";
    webrtc::RtpTransceiverInit sendOnly;
    sendOnly.direction = webrtc::RtpTransceiverDirection::kSendOnly;
    auto transceiver = sender->AddTransceiver(track, sendOnly);
    if (!transceiver.ok())
        return "video_transceiver";

    int offerPayload = -1;
    if (!exchangeDescription(*sender, senderObserver, *receiver, true, offerPayload))
        return "offer_sdp_or_candidates";
    if (!exchangeDescription(*receiver, receiverObserver, *sender, false, payload) || payload != offerPayload)
        return "answer_sdp_or_candidates";

    if (!waitFor([&] {
        constexpr auto connected = PeerConnectionInterface::PeerConnectionState::kConnected;
        return sender->peer_connection_state() == connected && receiver->peer_connection_state() == connected;
    }))
        return "ice_dtls_connect_timeout";

    const auto receivers = receiver->GetReceivers();
    if (receivers.size() != 1)
        return "video_receiver";
    const auto sendTransport = transceiver.value()->sender()->dtls_transport();
    const auto receiveTransport = receivers.front()->dtls_transport();
    if (!sendTransport || !receiveTransport)
        return "video_dtls_transport";
    const auto sendDtls = sendTransport->Information();
    const auto receiveDtls = receiveTransport->Information();
    const auto sendCipherSuite = sendDtls.srtp_cipher_suite();
    if (sendDtls.state() != webrtc::DtlsTransportState::kConnected
        || receiveDtls.state() != webrtc::DtlsTransportState::kConnected
        || !sendCipherSuite || *sendCipherSuite <= 0 || sendCipherSuite != receiveDtls.srtp_cipher_suite())
        return "video_dtls_srtp_negotiation";
    srtpCipherSuite = *sendCipherSuite;

    const auto &format = replay.format;
    if (format.frames > 1) {
        webrtc::BitrateSettings bitrate;
        bitrate.start_bitrate_bps = 24000000;
        bitrate.max_bitrate_bps = 30000000;
        if (!sender->SetBitrate(bitrate).ok())
            return "set_loopback_bitrate";
        const auto videoSender = transceiver.value()->sender();
        auto parameters = videoSender->GetParameters();
        if (parameters.encodings.size() != 1)
            return "expected_single_encoding";
        parameters.degradation_preference = webrtc::DegradationPreference::MAINTAIN_FRAMERATE_AND_RESOLUTION;
        parameters.encodings.front().max_framerate = format.fps;
        parameters.encodings.front().max_bitrate_bps = bitrate.max_bitrate_bps;
        parameters.encodings.front().scale_resolution_down_by = 1.0;
        if (!videoSender->SetParameters(parameters).ok())
            return "set_video_parameters";
        const auto applied = videoSender->GetParameters();
        if (applied.encodings.size() != 1 || applied.degradation_preference != parameters.degradation_preference
            || applied.encodings.front().max_framerate != parameters.encodings.front().max_framerate
            || applied.encodings.front().scale_resolution_down_by != parameters.encodings.front().scale_resolution_down_by)
            return "unexpected_video_parameters";
    }
    const auto black = webrtc::I420Buffer::Create(format.width, format.height);
    webrtc::I420Buffer::SetBlack(black.get());
    const bool encoding = !replay.sourceDirectory.empty();
    std::error_code fileError;
    if (encoding && !std::filesystem::create_directory(replay.sourceDirectory, fileError))
        return "create_live_source_directory";
    size_t sourceBytes = 0;
    size_t loaded = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto elapsedUs = [start] {
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
    };
    const auto period = 1'000'000'000ns / format.fps;
    auto nextFrame = start;
    size_t forwarded = 0;
    while (std::chrono::steady_clock::now() < start + 8s) {
        size_t sent = 0;
        std::span<const uint8_t> pending;
        uint32_t timestamp = 0;
        {
            const std::lock_guard lock(replay.mutex);
            if (replay.error)
                break;
            if (forwarded < replay.ends.size()) {
                const size_t offset = forwarded ? replay.ends[forwarded - 1] : 0;
                pending = std::span<const uint8_t>(replay.bytes).subspan(offset, replay.ends[forwarded] - offset);
                timestamp = replay.received[forwarded];
            } else if (replay.received.size() == format.frames) {
                break;
            }
            sent = replay.sent.size();
        }
        if (!pending.empty()) {
            if (encoding && !forwarded) {
                const auto last = replay.sourceDirectory / (std::to_string(format.frames - 1) + ".h264");
                replay.firstForwardCheckUs = elapsedUs();
                if (std::filesystem::exists(last, fileError) || fileError)
                    return "live_encoding_did_not_overlap";
            }
            if (std::printf("%zu %u\n", pending.size(), timestamp) < 0
                || std::fwrite(pending.data(), 1, pending.size(), stdout) != pending.size()
                || std::fflush(stdout) != 0)
                return "write_live_frame";
            ++forwarded;
        }
        const auto now = std::chrono::steady_clock::now();
        if (encoding && sent == loaded && loaded < format.frames && now >= nextFrame) {
            const auto path = replay.sourceDirectory / (std::to_string(loaded) + ".h264");
            if (std::filesystem::exists(path, fileError)) {
                const auto size = std::filesystem::file_size(path, fileError);
                if (fileError || !size || size > maxFrameBytes || size > format.maxBytes - sourceBytes)
                    return "invalid_live_source_size";
                std::vector<uint8_t> bytes(static_cast<size_t>(size));
                std::ifstream file(path, std::ios::binary);
                if (!file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(size))
                    || file.peek() != std::ifstream::traits_type::eof() || file.bad())
                    return "read_live_source_frame";
                const auto unit = parseFixture(bytes, format, loaded);
                if (unit.empty())
                    return "invalid_live_source_frame";
                if (loaded == 0)
                    replay.firstSourceReadUs = elapsedUs();
                if (loaded + 1 == format.frames)
                    replay.lastSourceReadUs = elapsedUs();
                const std::lock_guard lock(replay.mutex);
                replay.frames[loaded++] = unit.front();
                sourceBytes += bytes.size();
            } else if (fileError) {
                return "find_live_source_frame";
            }
        }
        if (sent < (encoding ? loaded : format.frames) && now >= nextFrame) {
            source->tick(black);
            nextFrame += period;
            if (nextFrame <= now)
                nextFrame = now + period;
        }
        signaling->ProcessMessages(1);
    }

    sender->Close();
    receiver->Close();
    const std::lock_guard lock(replay.mutex);
    if (replay.error)
        return replay.error;
    if (replay.received.size() != format.frames || (replay.live && forwarded != format.frames)) {
        std::fprintf(stderr, "sent=%zu received=%zu expected=%zu\n", replay.sent.size(), replay.received.size(), format.frames);
        return "h264_receive_timeout";
    }
    return nullptr;
}

template <typename Timestamp>
void printTimestamps(const char *key, const std::vector<Timestamp> &timestamps)
{
    std::printf(",\"%s\":[", key);
    for (size_t index = 0; index < timestamps.size(); ++index)
        std::printf("%s%lld", index ? "," : "", static_cast<long long>(timestamps[index]));
    std::printf("]");
}

}

int main(int argc, char **argv)
{
    std::span<char *const> args(argv, static_cast<size_t>(argc));
    if (args.size() == 2 && std::string_view(args[1]) == "--help") {
        std::puts("remote-m0-h264-peer-probe <single-idr-320x240-high51.h264> <received.h264>");
        std::puts("Continuous modes accept --tier 1080p120|1080p60|720p30 before the mode flag.");
        std::puts("remote-m0-h264-peer-probe --stream <120-frames-high51.h264> <received.h264>");
        std::puts("remote-m0-h264-peer-probe --live <120-frames-high51.h264> <received.h264> (binary stdout)");
        std::puts("remote-m0-h264-peer-probe --encode-live <new-frame-directory> <received.h264> (binary stdout)");
        return 0;
    }
    Format selected = stream;
    if (args.size() >= 2 && std::string_view(args[1]) == "--tier") {
        if (args.size() != 6)
            return 2;
        const std::string_view tier(args[2]);
        if (tier == "720p30")
            selected = {1280, 720, 30, stream.frames, stream.maxBytes};
        else if (tier == "1080p60")
            selected.fps = 60;
        else if (tier != "1080p120")
            return 2;
        args = args.subspan(2);
    }
    const bool encoding = args.size() == 4 && std::string_view(args[1]) == "--encode-live";
    const bool live = encoding || (args.size() == 4 && std::string_view(args[1]) == "--live");
    const bool continuous = live || (args.size() == 4 && std::string_view(args[1]) == "--stream");
    if (!continuous && args.size() != 3) {
        std::fprintf(stderr, "Expected input and output file paths\n");
        return 2;
    }

    const Format format = continuous ? selected : singleIdr;
    Replay replay(format);
    if (encoding) {
        replay.sourceDirectory = args[2];
        if (replay.sourceDirectory.empty())
            return 2;
        replay.frames.resize(format.frames);
    } else {
        std::ifstream inputFile(args.last<2>().front(), std::ios::binary);
        std::vector<uint8_t> input(format.maxBytes + 1);
        inputFile.read(reinterpret_cast<char *>(input.data()), static_cast<std::streamsize>(input.size()));
        input.resize(static_cast<size_t>(inputFile.gcount()));
        replay.frames = parseFixture(input, format);
        if (!inputFile.eof() || inputFile.bad() || input.size() > format.maxBytes || replay.frames.empty()) {
            std::fprintf(stderr, "%s\n", continuous ? "expected_120_frames_at_selected_tier_high51" : "expected_single_idr_320x240_high51");
            return 1;
        }
    }
    if (live) {
        replay.live = true;
        replay.bytes.reserve(format.maxBytes);
    }
#ifdef WEBRTC_WIN
    LARGE_INTEGER frequency{};
    if (continuous) {
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
            std::fprintf(stderr, "query_performance_frequency\n");
            return 1;
        }
        replay.sendQpc.reserve(format.frames);
        replay.receiveQpc.reserve(format.frames);
    }
    if (live && _setmode(_fileno(stdout), _O_BINARY) == -1)
        return 1;
    webrtc::WinsockInitializer winsock;
    if (winsock.error()) {
        std::fprintf(stderr, "initialize_winsock: %d\n", winsock.error());
        return 1;
    }
#endif
    if (!webrtc::InitializeSSL()) {
        std::fprintf(stderr, "initialize_ssl\n");
        return 1;
    }
    int payload = -1;
    int srtpCipherSuite = 0;
    const char *error = run(replay, payload, srtpCipherSuite);
    webrtc::CleanupSSL();
    if (error) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    std::ofstream output(args.back(), std::ios::binary);
    output.write(reinterpret_cast<const char *>(replay.bytes.data()), static_cast<std::streamsize>(replay.bytes.size()));
    output.close();
    if (!output) {
        std::fprintf(stderr, "write_received_frame\n");
        return 1;
    }
    std::printf("{\"profile_level_id\":\"640033\",\"packetization_mode\":1,\"level_asymmetry_allowed\":1,"
                "\"payload_type\":%d,\"srtp_cipher_suite\":%d,\"received_bytes\":%zu",
                payload, srtpCipherSuite, replay.bytes.size());
    if (continuous) {
        std::printf(",\"sender_width\":%u,\"sender_height\":%u,\"sender_max_framerate\":%u,"
                    "\"scale_resolution_down_by\":1,\"degradation_preference\":\"maintain_framerate_and_resolution\"",
                    format.width, format.height, format.fps);
        printTimestamps("sent_rtp_timestamps", replay.sent);
        printTimestamps("received_rtp_timestamps", replay.received);
#ifdef WEBRTC_WIN
        std::printf(",\"qpc_frequency\":%lld", frequency.QuadPart);
        printTimestamps("send_qpc", replay.sendQpc);
        printTimestamps("receive_qpc", replay.receiveQpc);
        if (live)
            std::printf(",\"last_receive_qpc\":%lld", replay.receiveQpc.back());
#endif
    }
    if (encoding)
        std::printf(",\"first_receive_before_final_source\":true,\"first_source_read_us\":%lld,"
                    "\"first_forward_check_us\":%lld,\"last_source_read_us\":%lld",
                    replay.firstSourceReadUs, replay.firstForwardCheckUs, replay.lastSourceReadUs);
    std::puts("}");
    return 0;
}
