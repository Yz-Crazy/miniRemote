#include "core/Identity.h"
#include "core/InputAuthorization.h"
#include "core/InputStream.h"
#include "core/Protocol.h"
#include "core/SessionLifecycle.h"
#include "core/VideoQualityState.h"
#include "rtc/VideoRoute.h"

#include <QTemporaryDir>
#include <QtTest>

using namespace remote;

class CoreProtocolTest : public QObject {
    Q_OBJECT

private slots:
    void nativeNegotiationPrefersCurrentPairThenHevc()
    {
        const VideoOffer both{0, 0, true, false};
        const VideoOffer avc{0, -1};
        const VideoOffer laterHevc{0, 1};
        const VideoOffer laterAvc{1, 0};
        const VideoOffer software{-1, -1, false, true};
        QCOMPARE(selectNativeCodec(both, both), VideoCodec::H265Main41);
        QCOMPARE(selectNativeCodec(both, avc), VideoCodec::H264Hardware);
        QCOMPARE(selectNativeCodec(avc, both), VideoCodec::H264Hardware);
        QCOMPARE(selectNativeCodec(both, laterHevc), VideoCodec::H264Hardware);
        QCOMPARE(selectNativeCodec(laterAvc, laterHevc), VideoCodec::H265Main41);
        QCOMPARE(selectNativeCodec(laterHevc, laterAvc), VideoCodec::H264Hardware);
        QCOMPARE(selectNativeCodec(VideoOffer{0, -1, true}, both), VideoCodec::H264High51);
        QCOMPARE(selectNativeCodec(software, both), VideoCodec::H264SoftwareEncode);
        QCOMPARE(selectNativeCodec(both, software), VideoCodec::H264SoftwareDecode);
        QCOMPARE(selectNativeCodec(software, software), VideoCodec::H264Software);
        QCOMPARE(selectNativeCodec(VideoOffer{-1, 0}, software), VideoCodec::None);
    }

    void nativeNegotiationValidatesRanksAndBindsBothOffers()
    {
        const VideoOffer both{0, 0};
        const VideoOffer other{1, 0};
        QCOMPARE(readNativeOffer(nativeOfferFields(other)).avc, 1);
        for (const auto &bad : {QJsonArray{}, QJsonArray{0, 16, false, false}, QJsonArray{-1, 1, true, false},
                                QJsonArray{1.5, 0, false, true}, QJsonArray{1, 1, 0, 0},
                                QJsonArray{0, 0, false, false, 1}, QJsonArray{-1, -1, false, false}})
            QVERIFY(!readNativeOffer(bad).valid());
        const VideoProfile profile{VideoCodec::H265Main41, true, true, true};
        QCOMPARE(profile.name(), QByteArray("rtc-h265-main41-opus-keyboard-mouse-v3"));
        QCOMPARE(VideoProfile::parse(QString::fromLatin1(profile.name()), VideoCodec::H264Hardware).codec, VideoCodec::None);
        QVERIFY(!readVideoCodecs(int(profile.codec), true));
        QVERIFY(!readVideoCodecs(int(profile.codec), false));
        QVERIFY(nativeRequestPurpose(both) != nativeRequestPurpose(other));
        QVERIFY(nativeRequestPurpose(both, true) != nativeRequestPurpose(both));
        QVERIFY(nativeApprovalPurpose(profile, both, other, true) != nativeApprovalPurpose(profile, both, other));
        QVERIFY(nativeRequestPurpose(both) != requestPurpose(both.codecs(), true));
        QVERIFY(nativeApprovalPurpose(profile, both, other) != nativeApprovalPurpose(profile, other, both));
        QVERIFY(nativeApprovalPurpose(profile, both, other) != nativeApprovalPurpose(profile, both, both));
    }

    void hevcQualityRequiresCommonSignedHardwareTiers()
    {
        const VideoOffer legacy{0, 0};
        const VideoOffer all{0, 0, false, false, ExtendedHevcTiers};
        const VideoOffer uhd{0, 0, false, false, 1 << V3LastTier};
        const VideoOffer game{0, 0, false, false, 1 << GameTier};
        QCOMPARE(nativeOfferFields(legacy).size(), 4);
        QCOMPARE(readNativeOffer(nativeOfferFields(all)).hevcTiers, 0x1f8);
        QCOMPARE(selectNativeCodec(all, legacy), VideoCodec::H265Main41);
        QCOMPARE(selectNativeCodec(legacy, all), VideoCodec::H265Main41);
        QCOMPARE(selectNativeCodec(uhd, game), VideoCodec::H265Main41);
        QCOMPARE(selectNativeCodec(all, uhd), VideoCodec::H265Main51);
        QCOMPARE(selectNativeCodec(game, all), VideoCodec::H265Main51);
        const VideoProfile profile{VideoCodec::H265Main51};
        QCOMPARE(profile.name(), QByteArray("rtc-h265-main51-v3"));
        QVERIFY(nativeRequestPurpose(all, true) != nativeRequestPurpose(uhd, true));
        QVERIFY(nativeApprovalPurpose(profile, all, uhd, true) != nativeApprovalPurpose(profile, all, all, true));
        for (int bad : {-1, 0, 1, 7, 512})
            QVERIFY(!readNativeOffer(QJsonArray{0, 0, false, false, bad}).valid());
        QVERIFY(!readNativeOffer(QJsonArray{0, -1, false, true, 128}).valid());
        const VideoOption encoders[]{{VideoBackend::Qsv, 0, StreamProfile::HevcMain, 153, 511}};
        const VideoOption decoders[]{{VideoBackend::Dxva, 0, StreamProfile::HevcMain, 153, 257}};
        QCOMPARE(videoRoutes(encoders, decoders, V3LastTier).front().tier, V3LastTier);
        QCOMPARE(videoRoutes(encoders, decoders, V3LastTier - 1).front().tier, 0);
        QVERIFY(videoRoutes(encoders, decoders, V3LastTier + 1).empty());
    }

    void qualityV4BindsMasksAndPreservesV3()
    {
        const VideoOffer all{0, 0, true, false, V4ExtraTiers, AvcExtraTiers, true};
        const VideoOffer sparse{0, 0, true, false, 1 << LastTier, 1 << Saver60Tier, true};
        const auto parsed = readNativeOffer(nativeOfferFields(sparse));
        QVERIFY(parsed.valid() && parsed.qualityV4);
        QCOMPARE(selectNativeCodec(all, parsed), VideoCodec::H265Main61);
        QCOMPARE(commonExtraTiers(VideoCodec::H265Main61, all, parsed), 1 << LastTier);
        auto limited = parsed;
        limited.hevcTiers = 1 << Uhd120Tier;
        QCOMPARE(selectNativeCodec(all, limited), VideoCodec::H265Main52);
        limited.hevcTiers = 1 << Uhd90Tier;
        QCOMPARE(selectNativeCodec(limited, all), VideoCodec::H265Main52);
        limited.hevcTiers = 1 << Hd144Tier;
        QCOMPARE(selectNativeCodec(limited, all), VideoCodec::H265Main51);
        limited.hevcTiers = 0;
        limited.hevc = -1;
        for (const int tier : {Hd144Tier, Qhd90Tier, Qhd120Tier, Qhd144Tier, Uhd60Tier}) {
            limited.avcTiers = 1 << tier;
            QCOMPARE(selectNativeCodec(all, limited), VideoCodec::H264High52);
            QCOMPARE(selectNativeCodec(parsed, limited), VideoCodec::H264High51);
            QCOMPARE(commonExtraTiers(VideoCodec::H264High51, limited, all), 1 << GameTier);
            QCOMPARE(commonExtraTiers(VideoCodec::H264High52, limited, all), (1 << tier) | (1 << GameTier));
        }
        for (const int tier : {Qhd30Tier, Qhd60Tier, Uhd30Tier}) {
            limited.avcTiers = 1 << tier;
            QCOMPARE(selectNativeCodec(limited, all), VideoCodec::H264High51);
            QCOMPARE(commonExtraTiers(VideoCodec::H264High51, limited, all), (1 << tier) | (1 << GameTier));
        }
        for (const int tier : {Uhd90Tier, Uhd120Tier, Uhd144Tier}) {
            limited.avcTiers = 1 << tier;
            QVERIFY(!readNativeOffer(QJsonArray{0, -1, true, false, 0, limited.avcTiers}).valid());
            QCOMPARE(selectNativeCodec(limited, all), VideoCodec::None);
        }
        for (auto codec : {VideoCodec::H264High52, VideoCodec::H265Main52, VideoCodec::H265Main61}) {
            const VideoProfile profile{codec, true, true, true};
            QCOMPARE(VideoProfile::parse(QString::fromLatin1(profile.name()), codec).codec, codec);
            QCOMPARE(VideoProfile::parse(QString::fromLatin1(profile.name()), VideoCodec::H265Main51).codec,
                     VideoCodec::None);
        }
        QCOMPARE(commonExtraTiers(VideoCodec::H264High51, all, parsed), (1 << GameTier) | (1 << Saver60Tier));
        QCOMPARE(commonExtraTiers(VideoCodec::H264Hardware, all, all), 1 << Saver60Tier);
        QCOMPARE(commonExtraTiers(VideoCodec::H264SoftwareDecode, all, all), 0);
        auto legacy = all;
        legacy.setQualityVersion(false, true);
        QCOMPARE(nativeOfferFields(legacy), QJsonArray({0, 0, true, false, 504}));
        QCOMPARE(nativeRequestPurpose(legacy, true), QByteArray("request/native-v3/[0,0,true,false,504]/recovery-v1"));
        QCOMPARE(selectNativeCodec(all, legacy), VideoCodec::None);
        legacy.setQualityVersion(false, false);
        QCOMPARE(nativeOfferFields(legacy).size(), 4);
        auto modified = all;
        modified.avcTiers ^= 1 << Saver60Tier;
        QVERIFY(nativeRequestPurpose(all, true) != nativeRequestPurpose(modified, true));
        const VideoProfile profile{VideoCodec::H265Main51};
        QVERIFY(nativeApprovalPurpose(profile, all, all, true) != nativeApprovalPurpose(profile, all, modified, true));
        for (const auto &bad : {QJsonArray{0, 0, true, false, 1 << 20, 0},
                                QJsonArray{0, 0, true, false, 0, 1 << GameTier},
                                QJsonArray{-1, 0, false, false, 0, 512},
                                QJsonArray{0, -1, false, false, 512, 0},
                                QJsonArray{0, 0, false, false, 0, 1.5},
                                QJsonArray{0, 0, false, false, -1, 0}})
            QVERIFY(!readNativeOffer(bad).valid());
    }

    void softwareQualityBindsDirectionSizeAndLevel()
    {
        const VideoOffer swTx{-1, -1, false, true, 0, 0, true, OpenH264Tiers, true};
        const VideoOffer swRx{-1, -1, false, true, 0, 0, true, FFmpegSizes, true};
        const VideoOffer gpu{0, -1, true, false, 0, AvcExtraTiers, true, 0, true};
        const VideoOffer hd{0, -1, false, false, 0, 1 << Saver60Tier, true, 0, true};
        const auto request = nativeRequestPurpose(swRx, true);
        QVERIFY(request.startsWith("request/native-v5/"));
        QCOMPARE(nativeOfferFields(swTx).size(), 7);
        const auto parsed = readNativeOffer(nativeOfferFields(swTx));
        QVERIFY(parsed.qualityV5 && parsed.softwareTiers == OpenH264Tiers);
        const auto check = [](VideoOffer tx, VideoOffer rx, VideoCodec expected, int tiers, int level) {
            const auto codec = selectNativeCodec(tx, rx);
            QCOMPARE(codec, expected);
            QCOMPARE(softwareRouteTiers(codec, tx, rx), tiers);
            QCOMPARE(softwareRouteLevel(codec, tx, rx), level);
            const VideoProfile profile{codec, true, true, true, level};
            const QString name = QString::fromLatin1(profile.name());
            QCOMPARE(VideoProfile::parse(name, codec, level).softwareLevel, level);
            QCOMPARE(VideoProfile::parse(name, codec).codec, VideoCodec::None);
            QCOMPARE(VideoProfile::parse(name, codec, level == 52 ? 51 : 52).codec, VideoCodec::None);
        };
        check(swTx, swRx, VideoCodec::H264Software, OpenH264Tiers, 52);
        check(swTx, gpu, VideoCodec::H264SoftwareEncode, OpenH264Tiers, 52);
        check(gpu, swRx, VideoCodec::H264SoftwareDecode, BaseTiers | (1 << GameTier) | AvcExtraTiers, 52);
        check(swTx, hd, VideoCodec::H264SoftwareEncode, BaseTiers | (1 << Saver60Tier), 42);
        check(hd, swRx, VideoCodec::H264SoftwareDecode, BaseTiers | (1 << Saver60Tier), 42);
        auto sparse = swRx;
        sparse.softwareTiers = 1 | (1 << Qhd30Tier);
        check(swTx, sparse, VideoCodec::H264Software, 1 | (1 << Saver60Tier) | (1 << Qhd30Tier) | (1 << Qhd60Tier), 51);
        QVERIFY(nativeRequestPurpose(sparse, true) != request);
        QVERIFY(!VideoQualityState::available(2, 0, 1));
        auto invalid = swTx;
        invalid.softwareTiers |= 1 << Hd144Tier;
        QVERIFY(!readNativeOffer(nativeOfferFields(invalid)).valid());
        QCOMPARE(selectNativeCodec(gpu, swTx), VideoCodec::None);
        invalid = swRx;
        invalid.setQualityVersion(true, true);
        QVERIFY(!invalid.qualityV5 && !invalid.softwareTiers);
        QCOMPARE(nativeOfferFields(invalid).size(), 6);
        QCOMPARE(selectNativeCodec(swTx, invalid), VideoCodec::None);
        auto old = swTx;
        old.setQualityVersion(true, true);
        QCOMPARE(softwareRouteTiers(VideoCodec::H264Software, old, invalid), 1);
        QCOMPARE(softwareRouteLevel(VideoCodec::H264Software, old, invalid), 0);
    }

    void currentAdaptersBeforeOtherHevcDevices()
    {
        using B = VideoBackend;
        using P = StreamProfile;
        const VideoOption encoders[]{{B::Nvenc, 1, P::HevcMain, 120, 7},
                                     {B::Qsv, 0, P::AvcHigh, 42, 7},
                                     {B::Nvenc, 1, P::AvcHigh, 42, 7}};
        const VideoOption decoders[]{{B::Dxva, 1, P::HevcMain, 120, 7},
                                     {B::Amf, 0, P::HevcMain, 120, 7},
                                     {B::Amf, 0, P::AvcHigh, 42, 7},
                                     {B::OneVpl, 1, P::AvcHigh, 42, 7}};
        const auto routes = videoRoutes(encoders, decoders, 2);
        const std::vector<VideoRoute> expected{
            {encoders[1], decoders[2], 2}, {encoders[1], decoders[3], 2},
            {encoders[0], decoders[1], 2}, {encoders[2], decoders[2], 2},
            {encoders[0], decoders[0], 2}, {encoders[2], decoders[3], 2}};
        QVERIFY(routes == expected);
    }

    void vendorThenDxvaBeforeAvcUnlessGameRequested()
    {
        using B = VideoBackend;
        using P = StreamProfile;
        const VideoOption encoders[]{{B::Nvenc, 0, P::AvcHigh, 51, 15}, {B::Nvenc, 0, P::HevcMain, 120, 7}};
        const VideoOption decoders[]{{B::Dxva, 0, P::HevcMain, 150, 15}, {B::Amf, 0, P::HevcMain, 120, 7},
                                     {B::Amf, 0, P::AvcHigh, 51, 15}};
        const auto routes = videoRoutes(encoders, decoders, GameTier);
        QCOMPARE(routes.size(), 3u);
        QCOMPARE(routes[0].decoder.backend, B::Amf);
        QCOMPARE(routes[0].tier, 2);
        QCOMPARE(routes[1].decoder.backend, B::Dxva);
        QCOMPARE(routes[2].tier, GameTier);
        const auto game = videoRoutes(encoders, decoders, GameTier, true);
        QVERIFY(!game.empty() && game.front() == routes[2]);
        const auto limited = videoRoutes(encoders, decoders, 1);
        QVERIFY(!limited.empty() && limited.front().tier == 1);
    }

    void softwareFallbackPreservesWorkingHardware()
    {
        using B = VideoBackend;
        using P = StreamProfile;
        const VideoOption encoders[]{{B::OpenH264, -1, P::AvcConstrainedBaseline, 31, 1},
                                     {B::Amf, 2, P::AvcConstrainedBaseline, 31, 1}};
        const VideoOption decoders[]{{B::FFmpeg, -1, P::AvcConstrainedBaseline, 42, 7},
                                     {B::OneVpl, 1, P::AvcConstrainedBaseline, 42, 7}};
        const std::vector<VideoRoute> expected{
            {encoders[1], decoders[1], 0}, {encoders[1], decoders[0], 0},
            {encoders[0], decoders[1], 0}, {encoders[0], decoders[0], 0}};
        QVERIFY(videoRoutes(encoders, decoders, 2) == expected);
        const VideoOption repeated[]{encoders[0], encoders[1], encoders[0]};
        QVERIFY(videoRoutes(repeated, decoders, 2) == expected);
    }

    void ffmpegFollowsSenderRateWithinSupportedSizeAndLevel()
    {
        using B = VideoBackend;
        using P = StreamProfile;
        const VideoOption hardware[]{{B::Nvenc, 0, P::AvcHigh, 51, 15}};
        const VideoOption software[]{{B::OpenH264, -1, P::AvcHigh, 51, 15}};
        const VideoOption ffmpeg[]{{B::FFmpeg, -1, P::AvcHigh, 51, 3}};
        const VideoOption small[]{{B::FFmpeg, -1, P::AvcHigh, 51, 1}};
        const VideoOption lowerLevel[]{{B::FFmpeg, -1, P::AvcHigh, 42, 3}};
        const VideoOption fixed[]{{B::Nvdec, 0, P::AvcHigh, 51, 3}};
        const auto selected = [](const auto &tx, const auto &rx, int ceiling = GameTier) {
            const auto routes = videoRoutes(tx, rx, ceiling);
            return routes.empty() ? -1 : routes.front().tier;
        };
        QCOMPARE(selected(hardware, ffmpeg), GameTier);
        QCOMPARE(selected(hardware, ffmpeg, 2), 2);
        QCOMPARE(selected(software, ffmpeg), 2);
        QCOMPARE(selected(hardware, small), 0);
        QCOMPARE(selected(hardware, lowerLevel), -1);
        QCOMPARE(selected(hardware, fixed), 1);
        QCOMPARE(selected(ffmpeg, hardware), -1);
    }

    void rejectIncompatibleOrUnusableRoutes()
    {
        using B = VideoBackend;
        using P = StreamProfile;
        const VideoOption encoders[]{{B::Nvenc, 0, P::AvcHigh, 51, 15}, {B::Nvenc, 0, P::HevcMain, 120, 7},
                                     {B::Dxva, 0, P::AvcHigh, 42, 7}, {B::Nvenc, 0, P::AvcHigh, 42, 0},
                                     {B::OpenH264, -1, P::AvcConstrainedBaseline, 31, 1}};
        const VideoOption decoders[]{{B::FFmpeg, -1, P::HevcMain, 120, 7}, {B::Nvdec, 0, P::AvcHigh, 42, 7},
                                     {B::Nvenc, 0, P::AvcHigh, 51, 15}, {B::Dxva, 0, P::HevcMain, 120, 16}};
        QVERIFY(videoRoutes(encoders, decoders, 2).empty());
        QVERIFY(videoRoutes({}, decoders, 2).empty());
        QVERIFY(videoRoutes(encoders, {}, 2).empty());
        QVERIFY(videoRoutes(encoders, decoders, -1).empty());
        QVERIFY(videoRoutes(encoders, decoders, GameTier + 1).empty());
    }

    void messageRoundTripAndBounds()
    {
        const auto encoded = writeMessage({{"type", "hello"}, {"payload", "ok"}});
        const auto message = readMessage(encoded);
        QCOMPARE(message.value("type").toString(), QStringLiteral("hello"));
        QCOMPARE(message.value("payload").toString(), QStringLiteral("ok"));
        QVERIFY(readMessage(encoded, encoded.size() - 1).isEmpty());
        QVERIFY(readMessage(QStringLiteral("{}"), MaxMessageBytes).isEmpty());
    }

    void profileAndTranscriptBindCapabilities()
    {
        const VideoProfile profile{VideoCodec::H264Hardware, true, true, true};
        QCOMPARE(profile.name(), QByteArray("rtc-h264-opus-keyboard-mouse-v1"));
        QCOMPARE(VideoProfile::parse(QString::fromLatin1(profile.name()), profile.codec).name(), profile.name());
        QVERIFY(VideoProfile::parse(QStringLiteral("rtc-h264-keyboard-v1"), profile.codec).name().isEmpty());

        Transcript transcript;
        transcript.session = QByteArray(16, 's');
        transcript.attempt = QByteArray(16, 'a');
        const auto message = transcript.message(QStringLiteral("approve"));
        QVERIFY(transcript.matches(message));
        auto stale = message;
        stale.insert("attempt", encode(QByteArray(16, 'b')));
        QVERIFY(!transcript.matches(stale));
    }

    void high51RequiresBaseH264AndBindsProfile()
    {
        QVERIFY(!readVideoCodecs(4));
        QVERIFY(!readVideoCodecs(5));
        QVERIFY(!readVideoCodecs(8));
        QCOMPARE(readVideoCodecs(6), HardwareCodecs);
        for (int mask : {1, 3, 7}) {
            QVERIFY(!readVideoCodecs(mask));
            QVERIFY(!readVideoCodecs(mask, true));
        }
        const VideoProfile unknown{static_cast<VideoCodec>(1)};
        QVERIFY(unknown.name().isEmpty());
        QCOMPARE(selectVideoCodec(HardwareCodecs, HardwareCodecs), VideoCodec::H264High51);
        QCOMPARE(selectVideoCodec(HardwareCodecs, VideoCodec::H264Hardware), VideoCodec::H264Hardware);
        const VideoProfile game{VideoCodec::H264High51, true, true, true};
        const auto name = QString::fromLatin1(game.name());
        QCOMPARE(VideoProfile::parse(name, game.codec).name(), game.name());
        QCOMPARE(VideoProfile::parse(name, VideoCodec::H264Hardware).codec, VideoCodec::None);
        QVERIFY(requestPurpose(HardwareCodecs) != requestPurpose(VideoCodec::H264Hardware));
        QVERIFY(approvalPurpose(game, HardwareCodecs, HardwareCodecs) !=
                approvalPurpose(game, HardwareCodecs, VideoCodec::H264Hardware));
    }

    void softwareH264RequiresNegotiatedDirection()
    {
        const auto sw = VideoCodec::H264Software;
        const auto hw = VideoCodec::H264Hardware;
        QVERIFY(!readVideoCodecs(int(sw)));
        QVERIFY(!readVideoCodecs(int(VideoCodec::H264SoftwareEncode), true));
        QVERIFY(!readVideoCodecs(9, true));
        QVERIFY(!readVideoCodecs(12, true));
        QCOMPARE(readVideoCodecs(8, true), VideoCodecs(sw));
        QCOMPARE(selectVideoCodec(hw | sw, hw | sw), hw);
        QCOMPARE(selectVideoCodec(hw | sw, sw), VideoCodec::H264SoftwareDecode);
        QCOMPARE(selectVideoCodec(sw, hw | sw), VideoCodec::H264SoftwareEncode);
        QCOMPARE(selectVideoCodec(sw, sw), sw);
        QCOMPARE(selectVideoCodec(sw, {}), VideoCodec::None);
        const VideoProfile profile{VideoCodec::H264SoftwareEncode, true, true, true};
        const auto name = QString::fromLatin1(profile.name());
        QCOMPARE(VideoProfile::parse(name, profile.codec).name(), profile.name());
        QCOMPARE(VideoProfile::parse(name, hw).codec, VideoCodec::None);
        QCOMPARE(VideoProfile::parse(name, VideoCodec::H264SoftwareDecode).codec, VideoCodec::None);
        QVERIFY(requestPurpose(hw, true) != requestPurpose(hw));
        QVERIFY(approvalPurpose(profile, hw, sw, true) != approvalPurpose(profile, hw, sw));
        QVERIFY(approvalPurpose(profile, hw, sw, true) != approvalPurpose(profile, sw, hw, true));
    }

    void identitySignsAndVerifies()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto identity = Identity::load(directory.filePath("identity.pem"));
        QVERIFY(!identity.privateKey.isEmpty());
        QVERIFY(Identity::validPublicKey(identity.publicKey));
        const QByteArray message("core-contract");
        const auto signature = identity.sign(message);
        QVERIFY(!signature.isEmpty());
        QVERIFY(Identity::verify(identity.publicKey, message, signature));
        QVERIFY(!Identity::verify(identity.publicKey, QByteArray("other"), signature));
    }

    void inputPacketsBindSessionAndRejectReplay()
    {
        Transcript transcript;
        transcript.session = QByteArray(16, 's');
        transcript.attempt = QByteArray(16, 'a');
        Transcript other = transcript;
        other.attempt = QByteArray(16, 'b');

        InputStream sender;
        InputStream receiver;
        const auto down = sender.encode(transcript, {InputEvent::KeyDown, 65});
        QVERIFY(!down.bytes.isEmpty());
        QCOMPARE(receiver.decode(transcript, down).value(), (InputEvent{InputEvent::KeyDown, 65}));
        QVERIFY(!receiver.decode(transcript, down));
        QVERIFY(!receiver.decode(other, down));
        QVERIFY(sender.encode(transcript, {InputEvent::KeyDown, 0}).bytes.isEmpty());

        const auto release = sender.encode(transcript, {InputEvent::ReleaseAll});
        QVERIFY(receiver.decode(transcript, release).has_value());
    }

    void relativeMouseSurvivesLossReorderingAndRelease()
    {
        Transcript session;
        session.session = QByteArray(16, 's');
        session.attempt = QByteArray(16, 'a');
        InputStream tx, rx;
        const InputEvent begin{InputEvent::BeginRelative, 0, 0, 0, true};
        const InputEvent move{InputEvent::Move, 0, -451, 302, true};
        const InputEvent click{InputEvent::ButtonDown, 2, 0, 0, true};
        QVERIFY(tx.encode(session, move).bytes.isEmpty());
        QVERIFY(tx.encode(session, {InputEvent::Move, 0, -1, 2}).bytes.isEmpty());
        const auto start = tx.encode(session, begin);
        QCOMPARE(start.bytes.size(), InputPacket::Size);
        QVERIFY(!start.motion);
        QVERIFY(tx.encode(session, begin).bytes.isEmpty());
        QVERIFY(tx.encode(session, {InputEvent::Move}).bytes.isEmpty());
        const auto first = tx.encode(session, move);
        QVERIFY(first.motion && !rx.decode(session, first));
        QVERIFY(!rx.decode(session, {true, start.bytes}));
        auto malformed = start;
        malformed.bytes.back() = 1;
        QVERIFY(!rx.decode(session, malformed));
        QCOMPARE(rx.decode(session, start).value(), begin);
        QVERIFY(!rx.decode(session, start));
        const auto second = tx.encode(session, move);
        QCOMPARE(rx.decode(session, second).value(), (InputEvent{InputEvent::Move, 0, -902, 604, true}));
        QVERIFY(!rx.decode(session, first));
        const auto lost = tx.encode(session, move);
        const auto down = tx.encode(session, click);
        QVERIFY(!down.motion);
        QCOMPARE(rx.decode(session, down).value(), (InputEvent{InputEvent::ButtonDown, 2, -451, 302, true}));
        QVERIFY(!rx.decode(session, lost));
        const InputEvent wheel{InputEvent::Wheel, -120, 0, 0, true};
        const auto delayedWheel = tx.encode(session, wheel);
        QCOMPARE(rx.decode(session, tx.encode(session, move)).value(), move);
        QCOMPARE(rx.decode(session, delayedWheel).value(), wheel);
        const InputEvent key{InputEvent::KeyDown, 87};
        QCOMPARE(rx.decode(session, tx.encode(session, key)).value(), key);
        const auto late = tx.encode(session, move);
        QVERIFY(rx.decode(session, tx.encode(session, {InputEvent::ReleaseAll})));
        QVERIFY(!rx.decode(session, late));
        const InputEvent desktop{InputEvent::Move, 0, 65535, 12};
        QCOMPARE(rx.decode(session, tx.encode(session, desktop)).value(), desktop);
        QVERIFY(rx.decode(session, tx.encode(session, begin)));
        QVERIFY(!rx.decode(session, late));
        const InputEvent large{InputEvent::Move, 0, 6000000, -6000000, true};
        for (int i = 0; i < 5; ++i)
            QCOMPARE(rx.decode(session, tx.encode(session, large)).value(), large);
        QVERIFY(tx.encode(session, {InputEvent::Move, 0, 8388608, 0, true}).bytes.isEmpty());
        auto wrongCapture = tx.encode(session, move);
        wrongCapture.bytes[39] = 1;
        QVERIFY(!rx.decode(session, wrongCapture));
    }

    void inputAuthorizationKeepsLocalGrantAcrossSessions()
    {
        InputAuthorization authorization;
        QVERIFY(!authorization.sessionInputAllowed());

        authorization.grantLocal(true);
        QVERIFY(authorization.localInputAllowed());
        QVERIFY(authorization.sessionInputAllowed());
        QVERIFY(authorization.sessionKeyboardAllowed());

        authorization.setSession(false, false);
        QVERIFY(authorization.localInputAllowed());
        QVERIFY(!authorization.sessionInputAllowed());
        authorization.restoreLocal();
        QVERIFY(authorization.sessionInputAllowed());
        QVERIFY(authorization.sessionKeyboardAllowed());

        authorization.revokeLocal();
        QVERIFY(!authorization.localInputAllowed());
        QVERIFY(authorization.sessionInputAllowed());
        authorization.revokeSession();
        authorization.restoreLocal();
        QVERIFY(!authorization.sessionInputAllowed());
        QVERIFY(!authorization.sessionKeyboardAllowed());
    }

    void qualitySelectionRequiresExactNegotiatedPair()
    {
        using Id = VideoPresetId;
        using State = VideoQualityState;
        const int sparse = (1 << GameTier) | (1 << 5) | (1 << 7);
        QCOMPARE(State::tierFor(Id::DataSaver, 30, 0), 0);
        QCOMPARE(State::tierFor(Id::DataSaver, 60, sparse), -1);
        QCOMPARE(State::tierFor(Id::HD, 120, 0), -1);
        QCOMPARE(State::tierFor(Id::HD, 120, sparse), GameTier);
        QCOMPARE(State::tierFor(Id::QHD, 60, sparse), 5);
        QCOMPARE(State::tierFor(Id::QHD, 30, sparse), -1);
        QCOMPARE(State::tierFor(Id::Original, 30, sparse), 7);
        QCOMPARE(State::tierFor(Id::Original, 60, sparse), -1);
        QCOMPARE(State::tierFor(Id::Original, 120, sparse), -1);
        QCOMPARE(State::tierFor(Id::HD, 144, ExtendedHevcTiers), -1);
        QCOMPARE(State::tierFor(static_cast<Id>(99), 30, sparse), -1);
        QVERIFY(!State::available(-1, sparse));
        QVERIFY(!State::available(32, sparse));
        for (int tier = 0; tier <= LastTier; ++tier) {
            const auto &target = VideoQualities[tier];
            int matches = 0;
            for (const auto &preset : VideoPresets)
                matches += State::tierFor(preset.id, target.fps, V4ExtraTiers) == tier;
            QCOMPARE(matches, 1);
        }
    }

    void qualityNegotiationTracksRequestsAndAcknowledgements()
    {
        VideoQualityState viewer;
        QVERIFY(viewer.canRequest(1));
        QVERIFY(viewer.beginRequest(1));
        QCOMPARE(viewer.sequence(), 1);
        QCOMPARE(viewer.pendingTier(), 1);
        QVERIFY(!viewer.canRequest(2));
        QVERIFY(!viewer.acceptAcknowledgement(1, 2, true));
        QVERIFY(!viewer.acceptAcknowledgement(1, 1, false));
        QVERIFY(viewer.acceptAcknowledgement(1, 1, true));
        QCOMPARE(viewer.currentTier(), 1);
        QVERIFY(viewer.rejected() == false);

        QVERIFY(viewer.beginRequest(2));
        QVERIFY(viewer.acceptAcknowledgement(2, 1, true));
        QCOMPARE(viewer.currentTier(), 1);
        QVERIFY(viewer.rejected());

        VideoQualityState host;
        QVERIFY(host.acceptRemoteRequest(1, 2));
        QCOMPARE(host.sequence(), 1);
        host.setCurrentTier(2);
        QVERIFY(!host.acceptRemoteRequest(1, 1));
        QVERIFY(!host.acceptRemoteRequest(3, 1));
        host.reset();
        QCOMPARE(host.currentTier(), 0);
        QCOMPARE(host.sequence(), 0);
    }

    void sessionLifecycleAllowsOnlyValidPhases()
    {
        SessionLifecycle lifecycle;
        QCOMPARE(lifecycle.phase(), SessionLifecycle::Idle);
        QVERIFY(!lifecycle.transition(SessionLifecycle::Waiting));
        QVERIFY(lifecycle.transition(SessionLifecycle::Verifying));
        QVERIFY(!lifecycle.transition(static_cast<SessionLifecycle::Phase>(99)));
        QVERIFY(lifecycle.transition(SessionLifecycle::Waiting));
        QVERIFY(lifecycle.transition(SessionLifecycle::Connected));
        QVERIFY(lifecycle.transition(SessionLifecycle::Connected));
        QVERIFY(lifecycle.transition(SessionLifecycle::Idle));
        QCOMPARE(lifecycle.phase(), SessionLifecycle::Idle);
        QVERIFY(lifecycle.transition(SessionLifecycle::Verifying));
        QVERIFY(lifecycle.transition(SessionLifecycle::Connected));
        lifecycle.reset();
        QCOMPARE(lifecycle.phase(), SessionLifecycle::Idle);
    }
};

QTEST_MAIN(CoreProtocolTest)
#include "CoreProtocolTest.moc"
