#include "VideoBridge.h"

#include "H264VideoCodec.h"
#include "InputChannel.h"
#include "SystemAudio.h"
#include "VideoSource.h"
#include "api/audio_codecs/opus_audio_decoder_factory.h"
#include "api/audio_codecs/opus_audio_encoder_factory.h"
#include "api/create_modular_peer_connection_factory.h"
#include "api/dtls_transport_interface.h"
#include "api/enable_media.h"
#include "api/environment/environment_factory.h"
#include "api/make_ref_counted.h"
#include "api/media_stream_interface.h"
#include "api/peer_connection_interface.h"
#include "api/rtp_parameters.h"
#include "api/rtp_receiver_interface.h"
#include "api/rtp_sender_interface.h"
#include "api/rtp_transceiver_interface.h"
#include "api/stats/rtc_stats_collector_callback.h"
#include "api/stats/rtcstats_objects.h"
#include "api/video_codecs/video_decoder_factory_template.h"
#include "api/video_codecs/video_decoder_factory_template_libvpx_vp8_adapter.h"
#include "api/video_codecs/video_encoder_factory_template.h"
#include "api/video_codecs/video_encoder_factory_template_libvpx_vp8_adapter.h"
#include "pc/session_description.h"
#include "rtc_base/network.h"
#include "rtc_base/ip_address.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/thread.h"
#ifdef WEBRTC_WIN
#include "rtc_base/win32_socket_init.h"
#endif
#include "third_party/libyuv/include/libyuv.h"

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using webrtc::PeerConnectionInterface;
using webrtc::scoped_refptr;
using EncoderFactory = webrtc::VideoEncoderFactoryTemplate<webrtc::LibvpxVp8EncoderTemplateAdapter>;
using DecoderFactory = webrtc::VideoDecoderFactoryTemplate<webrtc::LibvpxVp8DecoderTemplateAdapter>;

template <typename Factory>
bool supportsVp8()
{
    Factory factory;
    for (const auto &format : factory.GetSupportedFormats()) {
        if (format.name == "VP8" && factory.Create(webrtc::CreateEnvironment(), format))
            return true;
    }
    return false;
}

class SelectedNetwork final : public webrtc::NetworkManagerBase {
public:
    explicit SelectedNetwork(const webrtc::IPAddress &ip) : address(ip) {}

    void StartUpdating() override
    {
        auto network = CreateNetwork("lan", "lan", address, 32, webrtc::ADAPTER_TYPE_UNKNOWN);
        network->set_default_local_address_provider(this);
        network->AddIP(address);
        std::vector<std::unique_ptr<webrtc::Network>> networks;
        networks.push_back(std::move(network));
        bool changed = false;
        MergeNetworkList(std::move(networks), &changed);
        NotifyNetworksChanged();
    }

    void StopUpdating() override {}

private:
    const webrtc::IPAddress address;
};

bool allowed(const webrtc::SessionDescriptionInterface &description, const webrtc::IPAddress &address,
             bool audio, bool input, const miniremote::H264Backend *hardware)
{
    const auto &contents = description.description()->contents();
    if (contents.size() != 1u + unsigned(audio) + unsigned(input) || contents.front().rejected)
        return false;
    const auto *video = contents.front().media_description()->as_video();
    const auto direction = description.GetType() == webrtc::SdpType::kOffer
        ? webrtc::RtpTransceiverDirection::kSendOnly : webrtc::RtpTransceiverDirection::kRecvOnly;
    if (!video || video->direction() != direction)
        return false;
    bool hasVideo = false;
    for (const auto &codec : video->codecs()) {
        if (!codec.IsMediaCodec())
            continue;
        const char *expected = !hardware ? "VP8" : hardware->hevc ? "H265" : "H264";
        if (codec.clockrate != 90000 || codec.name != expected ||
            (hardware && !miniremote::matchesHardwareFormat(codec.params, hardware->avcLevel, hardware->hevc, hardware->hevcLevel)))
            return false;
        hasVideo = true;
    }
    if (!hasVideo)
        return false;
    if (audio || input) {
        const auto *bundle = description.description()->GetGroupByName("BUNDLE");
        if (!video->rtcp_mux() || !bundle || bundle->content_names().size() != contents.size())
            return false;
        for (size_t index = 0; index < contents.size(); ++index) {
            if (contents[index].rejected || bundle->content_names()[index] != contents[index].mid())
                return false;
            const auto *extra = description.candidates(index);
            if (index && (!extra || extra->count() != 0))
                return false;
        }
    }
    if (audio) {
        const auto *sound = contents[1].media_description()->as_audio();
        if (!sound || sound->direction() != direction || !sound->rtcp_mux())
            return false;
    }
    if (input) {
        const auto *data = contents.back().media_description()->as_sctp();
        if (!data || data->protocol() != "UDP/DTLS/SCTP" || data->port() <= 0 || data->port() > 65535)
            return false;
    }
    const auto *candidates = description.candidates(0);
    if (!candidates || candidates->count() != 1)
        return false;
    const auto &candidate = candidates->at(0)->candidate();
    return candidate.is_local() && candidate.protocol() == "udp" && candidate.address().ipaddr() == address
        && candidate.address().port() > 0 && candidate.component() == 1;
}

struct Observer final : webrtc::PeerConnectionObserver {
    bool unexpectedChannel = false;
    void OnSignalingChange(PeerConnectionInterface::SignalingState) override {}
    void OnDataChannel(scoped_refptr<webrtc::DataChannelInterface>) override { unexpectedChannel = true; }
    void OnIceGatheringChange(PeerConnectionInterface::IceGatheringState) override {}
    void OnIceCandidate(const webrtc::IceCandidate *) override {}
};

struct StatsCollector : webrtc::RTCStatsCollectorCallback {
    bool pending = false;
    std::optional<RemoteVideoStats> latest;

    void OnStatsDelivered(const scoped_refptr<const webrtc::RTCStatsReport> &report) override
    {
        pending = false;
        auto &sample = latest.emplace();
        sample.timestampUs = report->timestamp().us();
        for (const auto *transport : report->GetStatsOfType<webrtc::RTCTransportStats>()) {
            if (!transport->selected_candidate_pair_id)
                continue;
            const auto *pair = report->GetAs<webrtc::RTCIceCandidatePairStats>(*transport->selected_candidate_pair_id);
            if (!pair)
                continue;
            sample.pairChanges = transport->selected_candidate_pair_changes.value_or(0);
            if (pair->current_round_trip_time)
                sample.rttMs = *pair->current_round_trip_time * 1000;
            if (pair->bytes_received)
                sample.bytesReceived = static_cast<int64_t>(*pair->bytes_received);
            if (pair->bytes_sent)
                sample.bytesSent = static_cast<int64_t>(*pair->bytes_sent);
            const auto *local = report->GetAs<webrtc::RTCLocalIceCandidateStats>(pair->local_candidate_id.value_or(""));
            const auto *remote = report->GetAs<webrtc::RTCRemoteIceCandidateStats>(pair->remote_candidate_id.value_or(""));
            if (local && remote) {
                if (local->candidate_type == "relay" || remote->candidate_type == "relay")
                    sample.route = RemoteVideoStats::Relay;
                else if (local->candidate_type == "host" && remote->candidate_type == "host" &&
                         local->protocol == "udp" && remote->protocol == "udp")
                    sample.route = RemoteVideoStats::DirectUdp;
            }
            break;
        }
        for (const auto *stream : report->GetStatsOfType<webrtc::RTCOutboundRtpStreamStats>()) {
            if (stream->kind != "video" || !stream->ssrc)
                continue;
            sample.videoSsrc = *stream->ssrc;
            if (stream->bytes_sent && stream->retransmitted_bytes_sent &&
                *stream->retransmitted_bytes_sent <= *stream->bytes_sent)
                sample.videoPayloadBytes = static_cast<int64_t>(*stream->bytes_sent - *stream->retransmitted_bytes_sent);
            if (stream->frames_encoded && stream->total_encode_time) {
                sample.framesEncoded = *stream->frames_encoded;
                sample.encodeMs = *stream->total_encode_time * 1000;
            }
            if (stream->packets_sent && stream->total_packet_send_delay) {
                sample.packetsSent = static_cast<int64_t>(*stream->packets_sent);
                sample.sendDelayMs = *stream->total_packet_send_delay * 1000;
            }
            break;
        }
        for (const auto *stream : report->GetStatsOfType<webrtc::RTCInboundRtpStreamStats>()) {
            if (stream->kind != "video" || !stream->ssrc)
                continue;
            sample.videoSsrc = *stream->ssrc;
            if (stream->packets_received && stream->packets_lost) {
                sample.packetsReceived = *stream->packets_received;
                sample.packetsLost = *stream->packets_lost;
            }
            if (stream->frames_decoded)
                sample.framesDecoded = *stream->frames_decoded;
            if (stream->total_processing_delay)
                sample.processingMs = *stream->total_processing_delay * 1000;
            if (stream->total_decode_time)
                sample.decodeMs = *stream->total_decode_time * 1000;
            if (stream->jitter_buffer_emitted_count && stream->jitter_buffer_delay) {
                sample.jitterFrames = static_cast<int64_t>(*stream->jitter_buffer_emitted_count);
                sample.jitterBufferMs = *stream->jitter_buffer_delay * 1000;
            }
            break;
        }
    }
};

class Sink final : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
public:
    void setWakeup(RemoteVideoWakeup callback, void *context)
    {
        const std::lock_guard lock(mutex);
        wakeup = callback;
        wakeupContext = context;
    }

    void OnFrame(const webrtc::VideoFrame &frame) override
    {
        const std::lock_guard lock(mutex);
        const bool wasEmpty = !latest;
        if (!wasEmpty)
            ++replaced;
        queuedUs = webrtc::TimeMicros();
        latest = frame.video_frame_buffer();
        if (wasEmpty && wakeup)
            wakeup(wakeupContext);
    }

    scoped_refptr<webrtc::VideoFrameBuffer> take()
    {
        const std::lock_guard lock(mutex);
        if (latest) {
            ++taken;
            waitUs += webrtc::TimeMicros() - queuedUs;
        }
        return std::move(latest);
    }

    void sampleTiming(RemoteVideoStats &sample)
    {
        const std::lock_guard lock(mutex);
        sample.framesTaken = taken;
        sample.sinkWaitMs = waitUs / 1000.0;
        sample.sinkReplaced = replaced;
    }

private:
    std::mutex mutex;
    int64_t queuedUs = 0;
    int64_t taken = 0;
    int64_t waitUs = 0;
    int64_t replaced = 0;
    RemoteVideoWakeup wakeup = nullptr;
    void *wakeupContext = nullptr;
    scoped_refptr<webrtc::VideoFrameBuffer> latest;
};

}

struct RemoteVideo {
    RemoteVideo(bool host, uint32_t local, uint32_t remote, bool audio, bool input)
        : sending(host), localIp(local), peerIp(remote), withAudio(audio), withInput(input) {}

    bool initialize()
    {
        webrtc::PeerConnectionFactoryDependencies dependencies;
        dependencies.signaling_thread = signaling.get();
        dependencies.network_thread = network.get();
        dependencies.socket_factory = network->socketserver();
        dependencies.network_manager = std::make_unique<SelectedNetwork>(localIp);
        dependencies.env = webrtc::CreateEnvironment();
        dependencies.adm = device;
        dependencies.audio_encoder_factory = webrtc::CreateOpusAudioEncoderFactory();
        dependencies.audio_decoder_factory = webrtc::CreateOpusAudioDecoderFactory();
        if (hardware) {
            dependencies.video_encoder_factory = std::make_unique<miniremote::H264EncoderFactory>(
                sending ? hardware : nullptr, hardware->avcLevel, hardware->hevc, hardware->hevcLevel);
            dependencies.video_decoder_factory = std::make_unique<miniremote::H264DecoderFactory>(
                sending ? nullptr : hardware, hardware->avcLevel, hardware->hevc, hardware->hevcLevel);
        } else {
            dependencies.video_encoder_factory = std::make_unique<EncoderFactory>();
            dependencies.video_decoder_factory = std::make_unique<DecoderFactory>();
        }
        webrtc::EnableMedia(dependencies);
        factory = webrtc::CreateModularPeerConnectionFactory(std::move(dependencies));
        if (!factory)
            return false;
        PeerConnectionInterface::RTCConfiguration config;
        config.bundle_policy = PeerConnectionInterface::kBundlePolicyMaxBundle;
        config.tcp_candidate_policy = PeerConnectionInterface::kTcpCandidatePolicyDisabled;
        auto result = factory->CreatePeerConnectionOrError(config, webrtc::PeerConnectionDependencies(&observer));
        if (!result.ok())
            return false;
        peer = result.MoveValue();
        if (withInput && (!control.open(*peer, sending) || !motion.open(*peer, sending)))
            return false;
        if (sending) {
            source = webrtc::make_ref_counted<miniremote::Source>();
            const auto track = factory->CreateVideoTrack(source, "desktop");
            webrtc::RtpTransceiverInit init;
            init.direction = webrtc::RtpTransceiverDirection::kSendOnly;
            init.stream_ids = {"desktop-stream"};
            if (!track || !peer->AddTransceiver(track, init).ok())
                return false;
            if (withAudio) {
                const auto sound = factory->CreateAudioTrack("system-audio", nullptr);
                if (!sound || !peer->AddTransceiver(sound, init).ok())
                    return false;
            }
            created = webrtc::make_ref_counted<miniremote::CreateDescription>();
            peer->CreateOffer(created.get(), {});
        }
        return true;
    }

    void close()
    {
        if (hardware)
            hardware->availability.cancel();
        control.close();
        motion.close();
        if (incoming)
            incoming->RemoveSink(&sink);
        incoming = nullptr;
        if (peer)
            peer->Close();
        peer = nullptr;
        source = nullptr;
        created = nullptr;
        localSet = nullptr;
        remoteSet = nullptr;
        factory = nullptr;
    }

    bool describe(const char *sdp)
    {
        if (remoteSet || sending != !localSdp.empty())
            return false;
        auto description = webrtc::CreateSessionDescription(
            sending ? webrtc::SdpType::kAnswer : webrtc::SdpType::kOffer, sdp);
        if (!description || !allowed(*description, peerIp, withAudio, withInput, hardware.get()))
            return false;
        remoteSet = webrtc::make_ref_counted<miniremote::SetDescription>();
        peer->SetRemoteDescription(remoteSet.get(), description.release());
        return true;
    }

    int poll(const char **description)
    {
        using State = PeerConnectionInterface::PeerConnectionState;
        if (hardware && hardware->failed)
            return -1;
        const auto state = peer->peer_connection_state();
        if (observer.unexpectedChannel || state == State::kFailed || state == State::kClosed || state == State::kDisconnected)
            return -1;
        if (remoteSet && remoteSet->finished) {
            if (!remoteSet->success)
                return -1;
            if (!sending && !created) {
                const auto receivers = peer->GetReceivers();
                if (receivers.size() != (withAudio ? 2u : 1u))
                    return -1;
                for (const auto &receiver : receivers) {
                    auto track = receiver->track();
                    if (!track)
                        return -1;
                    if (track->kind() == webrtc::MediaStreamTrackInterface::kVideoKind && !incoming)
                        incoming = static_cast<webrtc::VideoTrackInterface *>(track.get());
                    else if (!withAudio || track->kind() != webrtc::MediaStreamTrackInterface::kAudioKind)
                        return -1;
                }
                if (!incoming)
                    return -1;
                incoming->AddOrUpdateSink(&sink, {});
                created = webrtc::make_ref_counted<miniremote::CreateDescription>();
                peer->CreateAnswer(created.get(), {});
            }
        }
        if (!created || !created->finished)
            return 0;
        if (!localSet) {
            if (!created->description)
                return -1;
            localSet = webrtc::make_ref_counted<miniremote::SetDescription>();
            peer->SetLocalDescription(localSet.get(), created->description.release());
            return 0;
        }
        if (!localSet->finished)
            return 0;
        if (!localSet->success)
            return -1;
        if (localSdp.empty()) {
            if (peer->ice_gathering_state() != PeerConnectionInterface::kIceGatheringComplete)
                return 0;
            const auto *local = peer->local_description();
            if (!local || !allowed(*local, localIp, withAudio, withInput, hardware.get()))
                return -1;
            localSdp = local->ToString();
            *description = localSdp.c_str();
        }
        if (state != State::kConnected || !remoteSet || !remoteSet->success)
            return 0;
        if (withInput) {
            const int channels = std::min(control.status(), motion.status());
            if (channels != 1)
                return channels;
        }
        if (!ready) {
            const auto tracks = peer->GetTransceivers();
            if (tracks.size() != (withAudio ? 2u : 1u))
                return -1;
            for (const auto &track : tracks) {
                const auto transport = sending ? track->sender()->dtls_transport()
                                               : track->receiver()->dtls_transport();
                if (!transport)
                    return -1;
                const auto info = transport->Information();
                if (info.state() != webrtc::DtlsTransportState::kConnected || info.srtp_cipher_suite().value_or(0) <= 0)
                    return -1;
            }
            if (withAudio && !(sending ? device->Recording() : device->Playing()))
                return 0;
            ready = true;
        }
        return 1;
    }

    const bool sending;
    const webrtc::IPAddress localIp;
    const webrtc::IPAddress peerIp;
    const bool withAudio;
    const bool withInput;
    std::shared_ptr<miniremote::H264Backend> hardware;
#ifdef WEBRTC_WIN
    webrtc::WinsockInitializer winsock;
#endif
    std::unique_ptr<webrtc::Thread> signaling = webrtc::Thread::Create();
    std::unique_ptr<webrtc::Thread> network = webrtc::Thread::CreateWithSocketServer();
    Observer observer;
    scoped_refptr<StatsCollector> stats = webrtc::make_ref_counted<StatsCollector>();
    miniremote::InputChannel control{false};
    miniremote::InputChannel motion{true};
    Sink sink;
    scoped_refptr<miniremote::SystemAudio> device = webrtc::make_ref_counted<miniremote::SystemAudio>();
    scoped_refptr<webrtc::PeerConnectionFactoryInterface> factory;
    scoped_refptr<PeerConnectionInterface> peer;
    scoped_refptr<miniremote::Source> source;
    scoped_refptr<webrtc::VideoTrackInterface> incoming;
    scoped_refptr<miniremote::CreateDescription> created;
    scoped_refptr<miniremote::SetDescription> localSet;
    scoped_refptr<miniremote::SetDescription> remoteSet;
    std::string localSdp;
    bool ready = false;
};

bool remoteVideoSupportsVp8(bool sending)
{
    return sending ? supportsVp8<EncoderFactory>() : supportsVp8<DecoderFactory>();
}

static RemoteVideo *createVideo(bool sending, uint32_t localIp, uint32_t peerIp, bool audio, bool input,
                                const RemoteH264 *hardware, bool high51, bool hevc = false,
                                const RemoteVideoRoute *route = nullptr, int hevcLevel = 123, int highRateLevel = 0,
                                bool avcUhd = false, bool software = false)
{
    auto video = std::make_unique<RemoteVideo>(sending, localIp, peerIp, audio, input);
    if (hardware) {
        if (sending ? (!hardware->openEncoder || !hardware->closeEncoder || !hardware->encode)
                    : (!hardware->openDecoder || !hardware->closeDecoder || !hardware->decode))
            return nullptr;
        video->hardware = std::make_shared<miniremote::H264Backend>();
        video->hardware->api = *hardware;
        if (route)
            video->hardware->route = *route;
        video->hardware->avcLevel = high51 ? (highRateLevel == 52 ? 52 : 51) : 42;
        video->hardware->hevc = hevc;
        video->hardware->hevcLevel = hevcLevel;
        video->hardware->highRate = highRateLevel != 0;
        video->hardware->avcUhd = avcUhd;
        video->hardware->software = software;
    }
#ifdef WEBRTC_WIN
    if (video->winsock.error())
        return nullptr;
#endif
    if (!video->network->Start() || !video->signaling->Start() || !webrtc::InitializeSSL())
        return nullptr;
    if (!video->signaling->BlockingCall([&] { return video->initialize(); })) {
        remoteVideoDestroy(video.release());
        return nullptr;
    }
    return video.release();
}

RemoteVideo *remoteVideoCreateV6(bool sending, uint32_t localIp, uint32_t peerIp, bool audio, bool input,
                                 const RemoteH264 *hardware)
{
    return createVideo(sending, localIp, peerIp, audio, input, hardware, false);
}

RemoteVideo *remoteVideoCreateHigh51(bool sending, uint32_t localIp, uint32_t peerIp, bool audio, bool input,
                                     const RemoteH264 *hardware)
{
    return hardware ? createVideo(sending, localIp, peerIp, audio, input, hardware, true) : nullptr;
}

#if defined(WEBRTC_WIN) && defined(RTC_ENABLE_H265)
RemoteVideo *remoteVideoCreateHevcV1(bool sending, uint32_t localIp, uint32_t peerIp, bool audio, bool input,
                                     const RemoteH264 *hardware)
{
    return hardware ? createVideo(sending, localIp, peerIp, audio, input, hardware, false, true) : nullptr;
}

RemoteVideo *remoteVideoCreateRoutedV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                       bool audio, bool input, const RemoteVideoRoute *route)
{
    if (!route || !route->context || (route->hevc && route->high51) ||
        (sending ? !route->openEncoder : !route->openDecoder))
        return nullptr;
    return createVideo(sending, localIp, peerIp, audio, input, &route->api, route->high51, route->hevc, route);
}

RemoteVideo *remoteVideoCreateHevc51V1(bool sending, uint32_t localIp, uint32_t peerIp,
                                       bool audio, bool input, const RemoteVideoRoute *route)
{
    if (!route || !route->context || !route->hevc || route->high51 ||
        (sending ? !route->openEncoder : !route->openDecoder))
        return nullptr;
    return createVideo(sending, localIp, peerIp, audio, input, &route->api, false, true, route, 153);
}

RemoteVideo *remoteVideoCreateHighRateV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                         bool audio, bool input, const RemoteVideoRoute *route, int levelIdc)
{
    if (!route || !route->context || route->hevc == route->high51 ||
        (sending ? !route->openEncoder : !route->openDecoder))
        return nullptr;
    if (route->hevc ? (levelIdc != 153 && levelIdc != 156 && levelIdc != 183)
                    : (levelIdc != 51 && levelIdc != 52))
        return nullptr;
    return createVideo(sending, localIp, peerIp, audio, input, &route->api, route->high51, route->hevc,
                       route, route->hevc ? levelIdc : 123, levelIdc);
}

RemoteVideo *remoteVideoCreateAvcUhdV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                       bool audio, bool input, const RemoteVideoRoute *route, int levelIdc)
{
    if (!route || !route->context || route->hevc || !route->high51 ||
        (sending ? !route->openEncoder : !route->openDecoder) || (levelIdc != 51 && levelIdc != 52))
        return nullptr;
    return createVideo(sending, localIp, peerIp, audio, input, &route->api, true, false, route, 123, levelIdc, true);
}

RemoteVideo *remoteVideoCreateSoftwareV1(bool sending, uint32_t localIp, uint32_t peerIp,
                                          bool audio, bool input, const RemoteH264 *api, int levelIdc)
{
    if (!api || api->openTextureEncoder || api->encodeTexture ||
        (levelIdc != 42 && levelIdc != 51 && levelIdc != 52))
        return nullptr;
    return createVideo(sending, localIp, peerIp, audio, input, api, levelIdc >= 51, false, nullptr,
                       123, levelIdc, levelIdc >= 51, true);
}

bool remoteVideoCodecFailed(const RemoteVideo *video)
{
    return video && video->hardware && video->hardware->failed.load();
}
#endif

void remoteVideoSetWakeup(RemoteVideo *video, RemoteVideoWakeup wakeup, void *context)
{
    if (!video->sending) {
        video->sink.setWakeup(wakeup, context);
    } else if (video->withInput) {
        video->signaling->BlockingCall([&] {
            video->control.setWakeup(wakeup, context);
            video->motion.setWakeup(wakeup, context);
        });
    }
}

bool remoteVideoCanSubmit(RemoteVideo *video, RemoteVideoWakeup wakeup, void *context)
{
    return video->sending && video->ready && (!video->hardware ||
        (!video->hardware->failed && video->hardware->availability.ready(wakeup, context)));
}

bool remoteInputSend(RemoteVideo *video, const RemoteInputPacket *packet)
{
    return video->withInput && !video->sending && video->ready && packet && video->signaling->BlockingCall([&] {
        return (packet->motion ? video->motion : video->control).send(*packet);
    });
}

bool remoteInputRead(RemoteVideo *video, RemoteInputPacket *packet)
{
    return video->withInput && video->sending && video->ready && packet && video->signaling->BlockingCall([&] {
        return video->peer->peer_connection_state() == PeerConnectionInterface::PeerConnectionState::kConnected &&
               video->control.status() == 1 && video->motion.status() == 1 &&
               (video->control.read(*packet) || video->motion.read(*packet));
    });
}

bool remoteAudioSend(RemoteVideo *video, const int16_t *samples, int count)
{
    return video->withAudio && video->sending && video->ready && video->device->send(samples, count);
}

bool remoteAudioRead(RemoteVideo *video, int16_t *samples, int count)
{
    return video->withAudio && !video->sending && video->ready && video->device->read(samples, count);
}

void remoteVideoDestroy(RemoteVideo *video)
{
    video->signaling->BlockingCall([&] { video->close(); });
    delete video;
    webrtc::CleanupSSL();
}

int remoteVideoPoll(RemoteVideo *video, const char **description)
{
    return video->signaling->BlockingCall([&] { return video->poll(description); });
}

bool remoteVideoSetQuality(RemoteVideo *video, int fps, int maxBitrate)
{
    const bool extended = video->hardware && video->hardware->extended();
    const bool game = video->hardware && !video->hardware->software && (extended || video->hardware->avcLevel >= 51) &&
                      (fps == 120 || (video->hardware->highRate && (fps == 90 || fps == 144)));
    if (!video->sending || !video->ready || (fps != 30 && fps != 60 && !game) ||
        maxBitrate <= 0 || maxBitrate > (extended ? (game ? 30'000'000 : fps == 30 ? 20'000'000 : 40'000'000) : game ? 16'000'000 : 8'000'000))
        return false;
    return video->signaling->BlockingCall([&] {
        const auto tracks = video->peer->GetTransceivers();
        if (tracks.empty() || tracks.front()->media_type() != webrtc::MediaType::VIDEO)
            return false;
        const auto sender = tracks.front()->sender();
        auto parameters = sender->GetParameters();
        if (parameters.encodings.size() != 1)
            return false;
        parameters.degradation_preference = webrtc::DegradationPreference::MAINTAIN_FRAMERATE_AND_RESOLUTION;
        auto &encoding = parameters.encodings.front();
        encoding.max_framerate = fps;
        encoding.max_bitrate_bps = maxBitrate;
        encoding.scale_resolution_down_by = 1.0;
        if (!sender->SetParameters(parameters).ok())
            return false;
        const auto applied = sender->GetParameters();
        if (applied.encodings.size() != 1 || applied.encodings.front().max_framerate != fps ||
            applied.encodings.front().max_bitrate_bps != maxBitrate ||
            applied.encodings.front().scale_resolution_down_by != 1.0 ||
            applied.degradation_preference != parameters.degradation_preference)
            return false;
        if (video->hardware)
            video->hardware->targetFps = (extended || game || video->hardware->software) ? fps : 0;
        return true;
    });
}

bool remoteVideoStatsV3(RemoteVideo *video, RemoteVideoStats *stats)
{
    return stats && video->ready && video->signaling->BlockingCall([&] {
        auto &collector = *video->stats;
        const auto sample = std::exchange(collector.latest, std::nullopt);
        if (!collector.pending) {
            collector.pending = true;
            video->peer->GetStats(&collector);
        }
        if (!sample)
            return false;
        *stats = *sample;
        // These counters are sampled at read time, independently of the async RTC report.
        if (!video->sending) {
            video->sink.sampleTiming(*stats);
        } else if (video->hardware) {
            const auto &hardware = *video->hardware;
            const std::lock_guard lock(video->hardware->timingMutex);
            stats->encoderInputs = hardware.encoderInputs;
            stats->encoderWaitMs = hardware.encoderWaitUs / 1000.0;
        }
        return true;
    });
}

bool remoteVideoDescribe(RemoteVideo *video, const char *sdp)
{
    return video->signaling->BlockingCall([&] { return video->describe(sdp); });
}

bool remoteVideoSendTexture(RemoteVideo *video, const RemoteTexture *texture)
{
    if (!video || !video->sending || !video->ready || !video->hardware || !video->hardware->api.openTextureEncoder ||
        !video->hardware->api.encodeTexture || !texture || !texture->bgra || !texture->handle ||
        !texture->release || !texture->complete ||
        !video->hardware->permitsRate(texture->width, texture->height, video->hardware->targetFps) ||
        !video->hardware->validSize(texture->width, texture->height))
        return false;
    video->source->tick(webrtc::make_ref_counted<miniremote::TextureBuffer>(*texture));
    return true;
}

bool remoteVideoSend(RemoteVideo *video, const uint8_t *pixels, int width, int height, int stride)
{
    const bool extended = video->hardware && video->hardware->extended();
    if (!video->sending || !video->ready || !pixels || width <= 0 || width > (extended ? 3840 : 1920)
        || height <= 0 || height > (extended ? 2160 : 1080)
        || stride < width * 4)
        return false;
    if (video->hardware) {
        width -= width % 2;
        height -= height % 2;
        if (!video->hardware->validSize(width, height) ||
            !video->hardware->permitsRate(width, height, video->hardware->targetFps))
            return false;
    }
    const auto buffer = webrtc::I420Buffer::Create(width, height);
    if (libyuv::ARGBToI420(pixels, stride, buffer->MutableDataY(), buffer->StrideY(),
                           buffer->MutableDataU(), buffer->StrideU(), buffer->MutableDataV(), buffer->StrideV(),
                           width, height) != 0)
        return false;
    video->source->tick(buffer);
    return true;
}

bool remoteVideoTakeFrame(RemoteVideo *video, RemoteFrame *out)
{
    if (!video || !out)
        return false;
    auto frame = video->sink.take();
    const bool extended = video->hardware && video->hardware->extended();
    if (!frame || frame->width() <= 0 || frame->width() > (extended ? 3840 : 1920) ||
        frame->height() <= 0 || frame->height() > (extended ? 2160 : 1080))
        return false;
    using Buffer = webrtc::VideoFrameBuffer;
    *out = {frame->width(), frame->height(), frame.get(),
            [](void *handle) { static_cast<Buffer *>(handle)->Release(); }, nullptr, nullptr};
    // The only native producer in this peer is our hardware decoder.
    if (video->hardware && frame->type() == Buffer::Type::kNative) {
        const auto &surface = static_cast<miniremote::SurfaceBuffer *>(frame.get())->surface();
        if (surface.texture) {
            out->texture = [](void *handle, void *device) {
                const auto &input = static_cast<miniremote::SurfaceBuffer *>(static_cast<Buffer *>(handle))->surface();
                return input.texture(input.handle, device);
            };
        }
        out->readArgb = [](void *handle, uint8_t *pixels) {
            const auto &input = static_cast<miniremote::SurfaceBuffer *>(static_cast<Buffer *>(handle))->surface();
            struct Target { const RemoteSurface &source; uint8_t *pixels; } target{input, pixels};
            return input.read(input.handle, &target, [](void *context, int w, int h, const uint8_t *y, int stride,
                                                       const uint8_t *uv, int uvStride) {
                const auto &dst = *static_cast<Target *>(context);
                return w == dst.source.width && h == dst.source.height && y && uv && stride >= w && uvStride >= w &&
                       libyuv::NV12ToARGB(y, stride, uv, uvStride, dst.pixels, w * 4, w, h) == 0;
            });
        };
    } else {
        out->readArgb = [](void *handle, uint8_t *pixels) {
            const auto buffer = static_cast<Buffer *>(handle)->ToI420();
            return buffer && libyuv::I420ToARGB(buffer->DataY(), buffer->StrideY(), buffer->DataU(), buffer->StrideU(),
                                                buffer->DataV(), buffer->StrideV(), pixels, buffer->width() * 4,
                                                buffer->width(), buffer->height()) == 0;
        };
    }
    frame.release();
    return true;
}
