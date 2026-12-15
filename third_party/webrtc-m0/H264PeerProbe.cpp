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
#include "api/rtp_receiver_interface.h"
#include "api/rtp_sender_interface.h"
#include "api/rtp_transceiver_interface.h"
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
#endif

#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using webrtc::PeerConnectionInterface;
using webrtc::SessionDescriptionInterface;

constexpr int width = 320;
constexpr int height = 240;
constexpr size_t maxFrameBytes = 128 * 1024;
const webrtc::CodecParameterMap fmtp{
    {"profile-level-id", "640033"}, {"packetization-mode", "1"}, {"level-asymmetry-allowed", "1"},
};

bool isFixture(std::span<const uint8_t> input)
{
    const auto nals = webrtc::H264::FindNaluIndices(input);
    if (nals.empty() || nals.front().start_offset != 0)
        return false;
    int auds = 0;
    int slices = 0;
    bool hasSps = false;
    bool hasPps = false;
    for (const auto &nal : nals) {
        const auto payload = input.subspan(nal.payload_start_offset, nal.payload_size);
        if (payload.empty())
            return false;
        switch (webrtc::H264::ParseNaluType(payload.front())) {
        case webrtc::H264::kAud:
            if (nal.start_offset != 0)
                return false;
            ++auds;
            break;
        case webrtc::H264::kSps: {
            const auto sps = webrtc::SpsParser::ParseSps(payload.subspan(1));
            if (!sps || payload.size() < 4 || payload[1] != 100 || payload[2] != 0 || payload[3] != 51
                || sps->width != width || sps->height != height)
                return false;
            hasSps = true;
            break;
        }
        case webrtc::H264::kPps:
            hasPps = true;
            break;
        case webrtc::H264::kIdr:
            if (!hasSps || !hasPps)
                return false;
            ++slices;
            break;
        case webrtc::H264::kSlice:
            return false;
        default:
            break;
        }
    }
    return auds == 1 && slices == 1;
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

class ReplayEncoder final : public webrtc::VideoEncoder {
public:
    explicit ReplayEncoder(webrtc::scoped_refptr<webrtc::EncodedImageBuffer> frame) : fixture(frame) {}

    int InitEncode(const webrtc::VideoCodec *, const Settings &) override { return WEBRTC_VIDEO_CODEC_OK; }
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
        webrtc::EncodedImage image;
        image.SetEncodedData(fixture);
        image._encodedWidth = width;
        image._encodedHeight = height;
        image.SetRtpTimestamp(frame.rtp_timestamp());
        image.capture_time_ms_ = frame.timestamp_us() / 1000;
        image.set_frame_type(webrtc::VideoFrameType::kVideoFrameKey);
        webrtc::CodecSpecificInfo codec;
        codec.codecType = webrtc::kVideoCodecH264;
        codec.codecSpecific.H264 = {webrtc::H264PacketizationMode::NonInterleaved, webrtc::kNoTemporalIdx, false, true};
        return callback->OnEncodedImage(image, &codec).error == webrtc::EncodedImageCallback::Result::OK
            ? WEBRTC_VIDEO_CODEC_OK : WEBRTC_VIDEO_CODEC_ERROR;
    }

private:
    const webrtc::scoped_refptr<webrtc::EncodedImageBuffer> fixture;
    webrtc::EncodedImageCallback *callback = nullptr;
};

struct ReceivedFrame {
    std::mutex mutex;
    std::vector<uint8_t> bytes;
};

class CaptureDecoder final : public webrtc::VideoDecoder {
public:
    explicit CaptureDecoder(ReceivedFrame &frame) : received(frame) {}

    bool Configure(const Settings &settings) override { return settings.codec_type() == webrtc::kVideoCodecH264; }
    int32_t RegisterDecodeCompleteCallback(webrtc::DecodedImageCallback *) override { return WEBRTC_VIDEO_CODEC_OK; }
    int32_t Release() override { return WEBRTC_VIDEO_CODEC_OK; }

    int32_t Decode(const webrtc::EncodedImage &image, int64_t) override
    {
        if (!image.IsKey() || !image.size() || image.size() > maxFrameBytes)
            return WEBRTC_VIDEO_CODEC_ERROR;
        const std::lock_guard lock(received.mutex);
        if (received.bytes.empty())
            received.bytes.assign(image.data(), image.data() + image.size());
        return WEBRTC_VIDEO_CODEC_NO_OUTPUT;
    }

private:
    ReceivedFrame &received;
};

class EncoderFactory final : public webrtc::VideoEncoderFactory {
public:
    explicit EncoderFactory(std::span<const uint8_t> input)
        : fixture(webrtc::EncodedImageBuffer::Create(input.data(), input.size())) {}

    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return {{"H264", fmtp}}; }
    std::unique_ptr<webrtc::VideoEncoder> Create(const webrtc::Environment &, const webrtc::SdpVideoFormat &) override
    {
        return std::make_unique<ReplayEncoder>(fixture);
    }

private:
    webrtc::scoped_refptr<webrtc::EncodedImageBuffer> fixture;
};

class DecoderFactory final : public webrtc::VideoDecoderFactory {
public:
    explicit DecoderFactory(ReceivedFrame &frame) : received(frame) {}

    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return {{"H264", fmtp}}; }
    std::unique_ptr<webrtc::VideoDecoder> Create(const webrtc::Environment &, const webrtc::SdpVideoFormat &) override
    {
        return std::make_unique<CaptureDecoder>(received);
    }

private:
    ReceivedFrame &received;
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

const char *run(std::span<const uint8_t> input, ReceivedFrame &received, int &payload, int &srtpCipherSuite)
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
    dependencies.video_encoder_factory = std::make_unique<EncoderFactory>(input);
    dependencies.video_decoder_factory = std::make_unique<DecoderFactory>(received);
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

    const auto black = webrtc::I420Buffer::Create(width, height);
    webrtc::I420Buffer::SetBlack(black.get());
    auto nextFrame = std::chrono::steady_clock::time_point::min();
    if (!waitFor([&] {
        {
            const std::lock_guard lock(received.mutex);
            if (!received.bytes.empty())
                return true;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextFrame) {
            source->tick(black);
            nextFrame = now + 100ms;
        }
        return false;
    }))
        return "h264_receive_timeout";

    sender->Close();
    receiver->Close();
    return nullptr;
}

}

int main(int argc, char **argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::puts("remote-m0-h264-peer-probe <single-idr-320x240-high51.h264> <received.h264>");
        return 0;
    }
    if (argc != 3) {
        std::fprintf(stderr, "Expected input and output file paths\n");
        return 2;
    }

    std::ifstream inputFile(argv[1], std::ios::binary);
    std::vector<uint8_t> input(maxFrameBytes + 1);
    inputFile.read(reinterpret_cast<char *>(input.data()), static_cast<std::streamsize>(input.size()));
    input.resize(static_cast<size_t>(inputFile.gcount()));
    if (!inputFile.eof() || inputFile.bad() || input.empty() || input.size() > maxFrameBytes || !isFixture(input)) {
        std::fprintf(stderr, "expected_single_idr_320x240_high51\n");
        return 1;
    }
    inputFile.close();
#ifdef WEBRTC_WIN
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
    ReceivedFrame received;
    int payload = -1;
    int srtpCipherSuite = 0;
    const char *error = run(input, received, payload, srtpCipherSuite);
    webrtc::CleanupSSL();
    if (error) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    std::ofstream output(argv[2], std::ios::binary);
    output.write(reinterpret_cast<const char *>(received.bytes.data()), static_cast<std::streamsize>(received.bytes.size()));
    output.close();
    if (!output) {
        std::fprintf(stderr, "write_received_frame\n");
        return 1;
    }
    std::printf("{\"profile_level_id\":\"640033\",\"packetization_mode\":1,\"level_asymmetry_allowed\":1,"
                "\"payload_type\":%d,\"srtp_cipher_suite\":%d,\"received_bytes\":%zu}\n",
                payload, srtpCipherSuite, received.bytes.size());
    return 0;
}
