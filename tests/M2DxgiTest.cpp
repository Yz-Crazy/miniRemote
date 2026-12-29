#include "PreviewItem.h"
#include "TestPeer.h"
#include "rtc/VideoRoute.h"
#include "media/PreviewSource.h"
#include "media/HardwareVideo.h"
#include "windows/media/DxvaVideo.h"
#include "windows/media/VideoAdapters.h"
#include <QLibrary>
#ifdef MINIREMOTE_HAS_AMF
#include "windows/media/AmdVideo.h"
#endif
#ifdef MINIREMOTE_SOFTWARE_H264
#include "windows/media/SoftwareVideo.h"
#endif
#ifdef MINIREMOTE_HAS_VPL
#include "windows/media/IntelVideo.h"
#endif
#include "M1H264Sample.h"
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <algorithm>
#include <array>
#include <d3d11.h>

using namespace remote;

// Keep the real PeerConnection and hardware callbacks. Inject a fatal codec
// result only after the first frame has reached the native window.
class FailingEncoder final : public VideoPeer {
public:
    explicit FailingEncoder(std::unique_ptr<VideoPeer> peer) : peer_(std::move(peer)) {}
    static inline bool fail = false;
    State poll(QByteArray &description) override
    {
        return std::exchange(fail, false) ? State::CodecFailed : peer_->poll(description);
    }
    bool setRemoteDescription(const QByteArray &sdp) override { return peer_->setRemoteDescription(sdp); }
    bool configure(const VideoQuality &quality) override { return peer_->configure(quality); }
    bool canSubmit() override { return peer_->canSubmit(); }
    bool submit(const QImage &image) override { return peer_->submit(image); }
    bool submitTexture(const CaptureFrame &frame) override { return peer_->submitTexture(frame); }
    void setWakeup(std::function<void()> ready, std::function<void()> resume) override
    {
        peer_->setWakeup(std::move(ready), std::move(resume));
    }
    PreviewFrame takeFrame() override { return peer_->takeFrame(); }
    std::optional<RemoteVideoStats> sampleStats() override { return peer_->sampleStats(); }
    bool sendAudio(const AudioFrames::Block &block) override { return peer_->sendAudio(block); }
    bool readAudio(AudioFrames::Block &block) override { return peer_->readAudio(block); }
    bool sendInput(const InputPacket &packet) override { return peer_->sendInput(packet); }
    bool readInput(InputPacket &packet) override { return peer_->readInput(packet); }

private:
    std::unique_ptr<VideoPeer> peer_;
};

class DxgiTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setApplicationVersion("0.1.0");
        QVERIFY(QSslSocket::setActiveBackend("openssl"));
        qmlRegisterUncreatableType<SessionPresentation>("MiniRemote.Session", 1, 0, "Session", "Owned by the application");
        qmlRegisterType<PreviewItem>("MiniRemote.Session", 1, 0, "PreviewItem");
        QQuickStyle::setStyle("Basic");
    }

    void sessionPreview_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("missing-h264-texture") << 0;
        QTest::newRow("missing-decoder-is-rejected") << 1;
        QTest::newRow("legacy-jpeg-is-rejected") << 2;
        QTest::newRow("missing-encoder-is-rejected") << 3;
    }

    void sessionPreview()
    {
        QFETCH(int, mode);
        const bool missingDecoder = mode == 1;
        const bool jpeg = mode == 2;
        const VideoCodecs h264 = VideoCodec::H264Hardware;
        QScopedValueRollback<VideoCodecs> encoders(test::TestPeer::encoders,
                                                   mode == 3 ? VideoCodecs{} : h264);
        QScopedValueRollback<VideoCodecs> decoders(test::TestPeer::decoders,
                                                   missingDecoder ? VideoCodecs{} : h264);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        viewer.setVideoFactory(test::TestPeer::factory, Session::ViewerVideo::HardwareH264Only);
        if (!jpeg)
            host.setVideoFactory(test::TestPeer::factory);
        PreviewSource source(host, [] {
            QImage picture(320, 180, QImage::Format_RGB32);
            picture.fill(Qt::blue);
            return picture;
        });
        if (!jpeg)
            QVERIFY(host.setInputReceiver([](const InputEvent &) {}));
        host.setControlAllowed(true);
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)}, {"deviceId", host.deviceId()}});
        engine.load(QUrl("qrc:/viewer/SessionWindow.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        auto *preview = window->findChild<PreviewItem *>();
        auto *status = window->findChild<QQuickItem *>("previewStatus");
        auto *toggle = window->findChild<QQuickItem *>("forwardMouse");
        auto *panel = window->findChild<QObject *>("sessionInfoPanel");
        QVERIFY(preview && status && toggle && panel && preview->nativeVideo());
        QVERIFY(preview->nativeRtcVideo());
        preview->beginAttempt();
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        if (mode != 0) {
            const auto reason = missingDecoder ? "H.264 硬件解码器" : jpeg ? "Windows full 主控" : "没有共同可用";
            QTRY_VERIFY(viewer.status().contains(reason));
            QVERIFY(!viewer.previewAvailable());
            QVERIFY(viewer.state() != Session::Connected);
            QVERIFY(preview->frame().isNull());
            QVERIFY(!preview->dxgiActive() && preview->dxgiError().isEmpty());
            return;
        }
        QTRY_VERIFY(viewer.hasPreviewFrame() && window->isExposed());
        QVERIFY(viewer.details().hardwareVideo);
        QTRY_VERIFY(!preview->dxgiError().isEmpty());
        QVERIFY(!preview->dxgiActive() && !toggle->isEnabled() && status->isVisible());
        const auto dxgiError = preview->dxgiError();
        QCOMPARE(status->property("text").toString(), dxgiError);
        QCOMPARE(panel->property("dxgiError").toString(), dxgiError);
        QCOMPARE(preview->clickToFirstSwapMs(), -1);
        QCOMPARE(preview->sampleSwapDelayMs(), -1.);
        viewer.disconnectPeer();
        QTRY_VERIFY(!preview->dxgiActive() && preview->dxgiError().isEmpty());
    }

    void unavailableSoftware_data()
    {
        QTest::addColumn<bool>("legacyHost");
        QTest::addColumn<bool>("decoderAvailable");
        QTest::newRow("old-host-no-software") << true << true;
        QTest::newRow("missing-decoder") << false << false;
        QTest::newRow("missing-encoder") << false << true;
    }

    void unavailableSoftware()
    {
        QFETCH(bool, legacyHost);
        QFETCH(bool, decoderAvailable);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        auto hostFactory = test::TestPeer::factory;
        auto viewerFactory = test::TestPeer::factory;
        // Neither side has hardware. Only the negotiated software probes may succeed.
        hostFactory.capabilities = viewerFactory.capabilities = [](bool) { return VideoCodecs{}; };
        if (!legacyHost)
            hostFactory.h264Fallback = [](bool) { return false; };
        viewerFactory.h264Fallback = decoderAvailable ? +[](bool) { return true; } : +[](bool) { return false; };
        host.setVideoFactory(hostFactory);
        viewer.setVideoFactory(viewerFactory, Session::ViewerVideo::NativeOnly);
        int captures = 0;
        PreviewSource source(host, [&] {
            ++captures;
            return QImage(320, 180, QImage::Format_RGB32);
        });
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        const auto error = legacyHost ? "新版客户端" : decoderAvailable ? "没有共同可用" : "解码器或显示设备";
        QTRY_VERIFY(viewer.status().contains(error));
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(viewer.state(), Session::Idle);
        QCOMPARE(captures, 0);
        QVERIFY(!viewer.hasPreviewFrame());
    }

    void nativePerformanceReport()
    {
        if (!nativeVideoFactory.canRecover() ||
            !nativeVideoFactory.capabilities(true).testFlag(VideoCodec::H264Hardware) ||
            !nativeVideoFactory.capabilities(false).testFlag(VideoCodec::H264Hardware))
            QSKIP("requires routed hardware video");
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        host.setVideoFactory(nativeVideoFactory);
        viewer.setVideoFactory(nativeVideoFactory, Session::ViewerVideo::NativeOnly);
        int frame = 0;
        PreviewSource source(host, [&] {
            QImage picture(640, 360, QImage::Format_RGB32);
            picture.fill(QColor::fromHsv(frame++ % 360, 170, 200));
            return picture;
        });
        QVERIFY(host.startListening(0));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)}, {"deviceId", host.deviceId()}});
        engine.load(QUrl("qrc:/viewer/SessionWindow.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *preview = engine.rootObjects().first()->findChild<PreviewItem *>();
        QVERIFY(preview);
        preview->beginAttempt();
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(preview->dxgiActive(), 10000);
        QVERIFY(viewer.startPerformance(6, false));
        QTRY_VERIFY_WITH_TIMEOUT(!viewer.performance().active(), 8000);
        const QString path = viewer.performance().latest();
        QFile json(path.chopped(5) + ".json");
        QVERIFY(json.open(QIODevice::ReadOnly));
        const auto result = QJsonDocument::fromJson(json.readAll()).object();
        QVERIFY(result.value("complete").toBool());
        const auto summary = result.value("summary").toObject();
        for (const auto key : {"viewer_dxgi_present_fps", "host_capture_fps", "viewer_receive_fps",
                               "host_encode_us", "viewer_decode_ms", "host_cpu_percent", "viewer_cpu_percent"})
            QVERIFY2(summary.contains(key), key);
        const auto output = qEnvironmentVariable("MINIREMOTE_TEST_REPORT_DIR");
        if (!output.isEmpty()) {
            QDir dest(output);
            QVERIFY(dest.mkpath("."));
            for (const auto &file : {path, json.fileName()})
                QVERIFY(QFile::copy(file, dest.filePath(QFileInfo(file).fileName())));
        }
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void nvidiaAvcLoopback_data()
    {
        QTest::addColumn<bool>("limit51");
        QTest::newRow("all") << false;
        QTest::newRow("receiver51") << true;
    }

    void nvidiaAvcLoopback()
    {
        QFETCH(bool, limit51);
        if (!nativeVideoFactory.canRecover())
            QSKIP("Requires routed native video");
        // Exclude the primary iGPU and HEVC through the normal recovery filter.
        std::vector<VideoPath> excluded;
        for (const auto &item : videoAdapters()) {
            const auto luid = item.desc.AdapterLuid;
            const auto id = (std::uint64_t(std::uint32_t(luid.HighPart)) << 32) | luid.LowPart;
            for (auto kind : {VideoPath::Vendor, VideoPath::Dxva}) {
                excluded.push_back({id, kind, true});
                if (item.desc.VendorId != 0x10de || kind == VideoPath::Dxva)
                    excluded.push_back({id, kind});
            }
        }
        QElapsedTimer timer;
        timer.start();
        const auto tx = nativeVideoFactory.probe(true, excluded, false);
        const auto txMs = timer.restart();
        auto rx = nativeVideoFactory.probe(false, excluded, false);
        qInfo() << "AVC probe ms" << txMs << timer.elapsed() << "masks" << tx.offer.avcTiers << rx.offer.avcTiers;
        if (!tx.offer.game || !rx.offer.game)
            QSKIP("Requires NVIDIA AVC High 5.1 encode and decode");
        if (limit51)
            rx.offer.avcTiers &= ~Avc52Tiers;
        const auto codec = selectNativeCodec(tx.offer, rx.offer);
        QVERIFY(highRateAvc(codec));
        if (limit51)
            QCOMPARE(codec, VideoCodec::H264High51);
        const int common = commonExtraTiers(codec, tx.offer, rx.offer);
        const bool uhd = QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCreateAvcUhdV1");
        if (!uhd)
            QCOMPARE((tx.offer.avcTiers | rx.offer.avcTiers) & AvcUhdTiers, 0);

        const QHostAddress ip(QHostAddress::LocalHost);
        bool missing = false;
        auto sender = nativeVideoFactory.createRouted(true, ip, ip, {codec}, tx.path(codec, true), missing);
        auto receiver = nativeVideoFactory.createRouted(false, ip, ip, {codec}, rx.path(codec, false), missing);
        QVERIFY(sender && receiver);
        sender->setWakeup([] {}, [] {});
        receiver->setWakeup([] {}, [] {});
        using State = VideoPeer::State;
        timer.restart();
        for (;;) {
            QByteArray offer, answer;
            const auto a = sender->poll(offer);
            const auto b = receiver->poll(answer);
            QVERIFY(a == State::Ready || a == State::Negotiating);
            QVERIFY(b == State::Ready || b == State::Negotiating);
            if (!offer.isEmpty()) {
                QVERIFY(offer.contains(codec == VideoCodec::H264High52 ? "640034" : "640033"));
                QVERIFY(receiver->setRemoteDescription(offer));
            }
            if (!answer.isEmpty())
                QVERIFY(sender->setRemoteDescription(answer));
            if (a == State::Ready && b == State::Ready)
                break;
            QVERIFY(timer.elapsed() < 8000);
            QTest::qWait(10);
        }

        // Alternate sizes so a frame queued before the change cannot pass.
        for (int tier : {GameTier, Qhd30Tier, Uhd30Tier, Qhd60Tier, Uhd60Tier, Qhd90Tier, Hd144Tier,
                         Qhd120Tier, Saver60Tier, Qhd144Tier, 1, Saver90Tier, 2, Saver120Tier,
                         Hd90Tier, Saver144Tier, 0}) {
            if (tier >= GameTier && !(common & (1 << tier)))
                continue;
            const auto &q = VideoQualities[tier];
            QVERIFY(sender->configure(q));
            QImage pixels(q.limit.width, q.limit.height, QImage::Format_RGB32);
            pixels.fill(Qt::red);
            PreviewFrame frame;
            timer.restart();
            while (timer.elapsed() < 4000) {
                QByteArray sdp;
                QCOMPARE(sender->poll(sdp), State::Ready);
                QCOMPARE(receiver->poll(sdp), State::Ready);
                if (sender->canSubmit())
                    QVERIFY(sender->submit(pixels));
                frame = receiver->takeFrame();
                if (frame.size() == pixels.size())
                    break;
                QTest::qWait(20);
            }
            QCOMPARE(frame.size(), pixels.size());
            QVERIFY(frame.image().pixelColor(10, 10).red() > 200);
            qInfo() << "AVC RTC decoded" << frame.size() << q.fps;
        }
        QImage uhdFrame(3840, 2160, QImage::Format_RGB32);
        uhdFrame.fill(Qt::red);
        if (limit51 && uhd) {
            QVERIFY(sender->configure(VideoQualities[Uhd60Tier]));
            QVERIFY(!sender->submit(uhdFrame));
        }
        QVERIFY(sender->configure(VideoQualities[GameTier]));
        QVERIFY(!sender->submit(uhdFrame));
    }

    void nativeSessionWindow_data()
    {
        QTest::addColumn<bool>("baseOnly");
        QTest::addColumn<bool>("disableHevc");
        QTest::newRow("default") << false << false;
        QTest::newRow("high42") << true << false;
        QTest::newRow("no-hevc-encoder") << false << true;
    }

    void nativeSessionWindow()
    {
        QFETCH(bool, baseOnly);
        QFETCH(bool, disableHevc);
        if (disableHevc && !nativeVideoFactory.nativeOffer)
            QSKIP("requires native video negotiation v3");
        if (!nativeVideoFactory.capabilities(true).testFlag(VideoCodec::H264Hardware) ||
            !nativeVideoFactory.capabilities(false).testFlag(VideoCodec::H264Hardware))
            QSKIP("requires hardware H.264 encoding and decoding");
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QList<InputEvent> clicks, gameInput;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        auto factory = nativeVideoFactory;
        if (baseOnly) {
            factory.nativeOffer = nullptr;
            factory.capabilities = [](bool sending) {
                return nativeVideoFactory.capabilities(sending) & VideoCodec::H264Hardware;
            };
        }
        // A second hardware probe can give a different result under transient load.
        // Read the same offers after the worker results reach the session.
        auto offers = std::make_shared<std::array<VideoOffer, 2>>();
        auto hits = std::make_shared<std::array<int, 2>>();
        if (factory.nativeOffer) {
            factory.nativeOffer = [offers, disableHevc](bool sending) {
                auto offer = nativeVideoFactory.nativeOffer(sending);
                if (sending && disableHevc) {
                    offer.hevc = -1;
                    offer.hevcTiers = 0;
                }
                (*offers)[sending] = offer;
                return offer;
            };
        }
        if (factory.canRecover()) {
            factory.probe = [offers, hits, disableHevc](bool sending, std::span<const VideoPath> excluded, bool initial) {
                auto plan = nativeVideoFactory.probe(sending, excluded, initial);
                if (sending && disableHevc) {
                    plan.offer.hevc = -1;
                    plan.offer.hevcTiers = 0;
                }
                if (initial) {
                    (*offers)[sending] = plan.offer;
                    (*hits)[sending] = plan.cacheHits;
                }
                return plan;
            };
            factory.createRouted = [](bool sending, const QHostAddress &local, const QHostAddress &peer,
                                      const VideoProfile &profile, VideoPath path, bool &missing) -> std::unique_ptr<VideoPeer> {
                auto rtc = nativeVideoFactory.createRouted(sending, local, peer, profile, path, missing);
                if (rtc && isHevc(profile.codec))
                    return std::make_unique<FailingEncoder>(std::move(rtc));
                return rtc;
            };
        }
        host.setVideoFactory(factory);
        auto receiver = nativeVideoFactory;
        if (factory.nativeOffer) {
            receiver.nativeOffer = factory.nativeOffer;
            receiver.probe = factory.probe;
        }
        viewer.setVideoFactory(receiver, Session::ViewerVideo::NativeOnly);
        QImage picture(320, 180, QImage::Format_RGB32);
        picture.fill(Qt::red);
        PreviewSource source(host, [&] { return picture; });
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) {
            if (event.relative || event.type == InputEvent::ReleaseAll)
                gameInput.append(event);
            else if (event.type == InputEvent::ButtonDown)
                clicks.append(event);
        }));
        host.setControlAllowed(true);
        QVERIFY(host.startListening(0));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)}, {"deviceId", host.deviceId()}});
        engine.load(QUrl("qrc:/viewer/SessionWindow.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        auto *preview = window->findChild<PreviewItem *>();
        auto *full = window->findChild<QQuickItem *>("fullScreenButton");
        auto *mouse = window->findChild<QQuickItem *>("forwardMouse");
        auto *info = window->findChild<QQuickItem *>("sessionInfoButton");
        auto *quality = window->findChild<QQuickItem *>("qualityButton");
        auto *menu = window->findChild<QObject *>("qualityMenu");
        QVERIFY(preview && full && mouse && info && quality && menu);
        window->resize(640, 480);
        preview->beginAttempt();
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(preview->dxgiActive() || viewer.state() == Session::Idle, 10000);
        QVERIFY2(preview->dxgiActive(), qPrintable(viewer.status() + " / " + host.status()));
        QVERIFY(viewer.details().hardwareVideo && preview->gpuTexture());
        if (factory.canRecover() && !disableHevc) {
            const auto &[rx, tx] = *offers;
            const auto cold = selectNativeCodec(tx, rx);
            QCOMPARE(viewer.details().videoCodec, std::string(isHevc(cold) ? "H.265" : "H.264"));
            viewer.disconnectPeer();
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(!preview->dxgiActive() && !viewer.hasPreviewFrame());
            hits->fill(0);
            preview->beginAttempt();
            viewer.connectTo(host.deviceId(), host.temporaryPassword());
            QTRY_VERIFY_WITH_TIMEOUT(preview->dxgiActive() || viewer.state() == Session::Idle, 10000);
            QVERIFY2(preview->dxgiActive(), qPrintable(viewer.status() + " / " + host.status()));
            QVERIFY(viewer.details().hardwareVideo && preview->gpuTexture());
            QVERIFY((*hits)[0] > 0 && (*hits)[1] > 0);
        }
        if (baseOnly)
            QVERIFY(!viewer.details().gameSupported);
        const auto &[decoders, encoders] = *offers;
        const auto expectedCodec = factory.nativeOffer ? selectNativeCodec(encoders, decoders) : VideoCodec::H264Hardware;
        QVERIFY(expectedCodec != VideoCodec::None);
        const bool hevc = isHevc(expectedCodec);
        const bool testRecovery = factory.canRecover() && hevc && encoders.avc == 0 && decoders.avc == 0;
        QCOMPARE(viewer.details().videoCodec, std::string(hevc ? "H.265" : "H.264"));
        if (hevc) {
            QCOMPARE(viewer.details().extraQualityTiers, encoders.hevcTiers & decoders.hevcTiers);
            if (!viewer.details().gameSupported)
                QVERIFY(!viewer.requestQuality(3));
        }
        qInfo() << "session codec" << QString::fromStdString(viewer.details().videoCodec)
                << "session decoder" << preview->decoderName();
        QVERIFY(!preview->decoderName().isEmpty());
        auto *panelInfo = window->findChild<QObject *>("sessionInfoPanel");
        QVERIFY(panelInfo);
        QTRY_COMPARE(panelInfo->property("decoderName").toString(), preview->decoderName());
        window->requestActivate();
        QTRY_VERIFY(window->isActive() && mouse->isEnabled());
        auto click = [window](QQuickItem *item) {
            // A newly visible toolbar button has no reliable hit rectangle until RowLayout runs.
            item->parentItem()->ensurePolished();
            QTest::mouseClick(window, Qt::LeftButton, {}, item->mapToScene(item->boundingRect().center()).toPoint());
        };
        const auto parent = reinterpret_cast<HWND>(window->winId());
        const auto child = FindWindowExW(parent, nullptr, L"STATIC", L"miniRemote.DXGI");
        QVERIFY(child);
        auto matchesWindow = [&] {
            RECT bounds{};
            if (!GetWindowRect(child, &bounds))
                return false;
            MapWindowPoints(nullptr, parent, reinterpret_cast<POINT *>(&bounds), 2);
            const auto dpr = window->effectiveDevicePixelRatio();
            QRectF target({}, QSizeF(320, 180).scaled(preview->size(), Qt::KeepAspectRatio));
            target.moveCenter(preview->mapToScene(preview->boundingRect().center()));
            return QRect(bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top)
                   == QRectF(target.topLeft() * dpr, target.size() * dpr).toAlignedRect();
        };
        QTRY_VERIFY(matchesWindow());
        auto *game = window->findChild<QQuickItem *>("gameMouseButton");
        QVERIFY(game && !game->isVisible());
        QVERIFY(viewer.details().relativeMouse && !viewer.keyboardAllowed());
        QVERIFY(!preview->captureGameMouse());
        click(mouse);
        QTRY_VERIFY(game->isVisible() && game->isEnabled());
        RECT original{}, current{};
        QVERIFY(GetClipCursor(&original));
        gameInput.clear();
        QSignalSpy gameClicks(game, SIGNAL(clicked()));
        click(game);
        QCOMPARE(gameClicks.size(), 1);
        QTRY_VERIFY(preview->gameMouse());
        QVERIFY(GetClipCursor(&current) && current.right == current.left + 1);
        QVERIFY(preview->hasActiveFocus());
        QTRY_VERIFY(!gameInput.isEmpty() && gameInput.last().type == InputEvent::BeginRelative);
        QVERIFY(viewer.sendInput({InputEvent::Move, 0, -23, 43, true}));
        QTRY_COMPARE(gameInput.last(), (InputEvent{InputEvent::Move, 0, -23, 43, true}));
        const auto middle = preview->mapToScene(preview->boundingRect().center()).toPoint();
        QWheelEvent wheel(middle, window->mapToGlobal(middle), {}, QPoint(0, -120), {}, {}, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window, &wheel);
        QTRY_COMPARE(gameInput.last(), (InputEvent{InputEvent::Wheel, -120, 0, 0, true}));
        QTest::mousePress(window, Qt::RightButton, {}, middle);
        QTRY_COMPARE(gameInput.last(), (InputEvent{InputEvent::ButtonDown, 2, 0, 0, true}));
        QTest::keyClick(window, Qt::Key_Escape);
        QTest::mouseRelease(window, Qt::RightButton, {}, middle);
        QTRY_VERIFY(!preview->gameMouse() && !preview->mouseSession());
        QVERIFY(GetClipCursor(&current) && EqualRect(&original, &current));
        QTRY_COMPARE(gameInput.last().type, InputEvent::ReleaseAll);
        QVERIFY(!viewer.sendInput({InputEvent::Move, 0, 23, 43, true}));
        click(mouse);
        click(game);
        QCOMPARE(gameClicks.size(), 2);
        QTRY_VERIFY(preview->gameMouse());
        QTRY_COMPARE(gameInput.last().type, InputEvent::BeginRelative);
        mouse->forceActiveFocus();
        QTRY_VERIFY(!preview->gameMouse() && !preview->mouseSession());
        QTRY_COMPARE(gameInput.last().type, InputEvent::ReleaseAll);
        QVERIFY(GetClipCursor(&current) && EqualRect(&original, &current));
        click(mouse);
        QTRY_VERIFY(preview->mouseSession());
        QTest::mouseClick(window, Qt::LeftButton, {}, preview->mapToScene({100, 4}).toPoint());
        click(full);
        QTRY_COMPARE(window->visibility(), QWindow::FullScreen);
        QTRY_VERIFY(matchesWindow());
        QTRY_VERIFY(preview->mouseSession());
        const auto size = QSizeF(320, 180).scaled(preview->size(), Qt::KeepAspectRatio);
        const auto center = preview->mapToScene(preview->boundingRect().center());
        const auto point = center + QPointF(size.width() / 4, -size.height() / 4);
        QTest::mouseClick(window, Qt::LeftButton, {}, point.toPoint());
        QTRY_COMPARE(clicks.size(), 1);
        QVERIFY(qAbs(int(clicks.front().horizontal) - 49152) < 500);
        QVERIFY(qAbs(int(clicks.front().vertical) - 16384) < 500);
        click(full);
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
        QTRY_COMPARE(window->size(), QSize(640, 480));
        QTRY_VERIFY(matchesWindow());
        click(info);
        QTRY_VERIFY(!preview->property("panelArea").toRectF().isEmpty());
        const auto panel = preview->property("panelArea").toRectF();
        click(quality);
        QTRY_VERIFY(menu->property("visible").toBool());
        auto *presets = menu->findChild<QObject *>("qualityPresets");
        auto *apply = menu->findChild<QQuickItem *>("qualityApply");
        QVERIFY(presets && apply);
        QQuickItem *standard = nullptr;
        QVERIFY(QMetaObject::invokeMethod(presets, "itemAt", Q_RETURN_ARG(QQuickItem *, standard), Q_ARG(int, 1)));
        QTRY_VERIFY(standard && standard->isVisible() && standard->width() > 0);
        const auto menuArea = preview->property("menuArea").toRectF();
        QVERIFY(!menuArea.isEmpty());
        const int tiers = viewer.details().extraQualityTiers;
        const auto options = presentation.sessionInfo().value("qualityPresets").toList();
        QCOMPARE(options.size(), 4);
        int count = 0;
        for (const auto &option : options)
            count += option.toMap().value("rates").toList().size();
        int expectedCount = 3;
        for (int index = GameTier; index <= LastTier; ++index) {
            const auto &target = VideoQualities[index];
            const auto preset = std::find_if(VideoPresets.begin(), VideoPresets.end(),
                                             [&](const auto &p) { return p.limit == target.limit; });
            QVERIFY(preset != VideoPresets.end());
            const auto rates = options[int(preset->id)].toMap().value("rates").toList();
            QCOMPARE(rates.contains(target.fps), bool(tiers & (1 << index)));
            if (!(tiers & (1 << index)))
                QVERIFY(!viewer.requestQuality(index));
            else
                ++expectedCount;
        }
        QCOMPARE(count, expectedCount);
        click(standard);
        QTRY_VERIFY(apply->isEnabled());
        click(apply);
        QTRY_COMPARE(viewer.details().qualityIndex, 1);
        QTRY_VERIFY(preview->property("menuArea").toRectF().isEmpty());
        if (!preview->property("panelArea").toRectF().isEmpty())
            click(info);
        QTRY_VERIFY(preview->property("panelArea").toRectF().isEmpty());
        QTRY_VERIFY(matchesWindow());
        QVERIFY(preview->dxgiActive() && preview->dxgiError().isEmpty());
        QCOMPARE(clicks.size(), 1);
        // The native child is composed outside Qt Quick. Sample only the test window.
        QRectF video({}, QSizeF(320, 180).scaled(preview->size(), Qt::KeepAspectRatio));
        video.moveCenter(preview->mapToScene(preview->boundingRect().center()));
        for (const auto &area : {panel, menuArea}) {
            const auto exposed = area.intersected(video);
            QVERIFY(!exposed.isEmpty());
            const auto pos = exposed.center() * window->effectiveDevicePixelRatio();
            QTRY_VERIFY(isRed(parent, qRound(pos.x()), qRound(pos.y())));
        }
        window->showMaximized();
        QTRY_COMPARE(window->visibility(), QWindow::Maximized);
        QTRY_VERIFY(matchesWindow());
        click(full);
        QTRY_COMPARE(window->visibility(), QWindow::FullScreen);
        QTRY_VERIFY(matchesWindow());
        click(full);
        QTRY_COMPARE(window->visibility(), QWindow::Maximized);
        QTRY_VERIFY(matchesWindow());
        if (tiers) {
            for (int step = GameTier; step <= LastTier + 1; ++step) {
                const int index = step <= LastTier ? step : 0;
                if (index && !(tiers & (1 << index)))
                    continue;
                const auto &q = VideoQualities[index];
                const QSize expected(q.limit.width, q.limit.height);
                qInfo() << (hevc ? "HEVC RTC target" : "AVC RTC target") << expected << q.fps << q.maxBitrate;
                QVERIFY(viewer.requestQuality(index));
                QTRY_COMPARE(viewer.details().qualityIndex, index);
                picture = QImage(expected, QImage::Format_RGB32);
                picture.fill(Qt::red);
                QTRY_COMPARE(preview->frameSize(), expected);
                QVERIFY(preview->gpuTexture() && preview->dxgiActive());
                QCOMPARE(viewer.details().videoCodec, std::string(hevc ? "H.265" : "H.264"));
                // Force another size before testing a same-resolution fps switch.
                picture = QImage(320, 180, QImage::Format_RGB32);
                picture.fill(Qt::red);
                QTRY_COMPARE(preview->frameSize(), picture.size());
            }
        }
        if (testRecovery) {
            if (!mouse->property("checked").toBool())
                click(mouse);
            QTRY_VERIFY(game->isEnabled());
            click(game);
            QTRY_VERIFY(preview->gameMouse());
            const auto id = viewer.peerId();
            const auto password = host.temporaryPassword();
            QScopedValueRollback<bool> failed(FailingEncoder::fail, true);
            QTRY_VERIFY(viewer.recoveringVideo() || viewer.state() == Session::Idle);
            QVERIFY2(viewer.recoveringVideo(), qPrintable(viewer.status() + " / " + host.status()));
            QVERIFY(!viewer.sendInput({InputEvent::ButtonDown, 1}));
            QTRY_VERIFY_WITH_TIMEOUT(!viewer.recoveringVideo(), 10000);
            QVERIFY2(viewer.state() == Session::Connected, qPrintable(viewer.status() + " / " + host.status()));
            QCOMPARE(viewer.peerId(), id);
            QCOMPARE(host.temporaryPassword(), password);
            QCOMPARE(viewer.details().videoCodec, std::string("H.264"));
            QCOMPARE(viewer.details().qualityIndex, 0);
            QVERIFY(preview->dxgiActive() && preview->gpuTexture());
            QVERIFY(host.inputReleaseReport().contains("video_recovery"));
            QVERIFY(!preview->gameMouse() && !preview->mouseSession());
            QVERIFY(GetClipCursor(&current) && EqualRect(&original, &current));
            QVERIFY(viewer.sendInput({InputEvent::ButtonDown, 1}));
            QTRY_COMPARE(clicks.size(), 2);
            QVERIFY(viewer.sendInput({InputEvent::ReleaseAll}));
            qInfo() << "Recovered H.265 -> H.264" << preview->decoderName();
        }
        viewer.disconnectPeer();
        QTRY_VERIFY(!IsWindow(child));
    }

#ifdef MINIREMOTE_SOFTWARE_H264
    void softwareQuality_data()
    {
        QTest::addColumn<bool>("softEncode");
        QTest::addColumn<bool>("softDecode");
        QTest::addColumn<int>("vendor");
        QTest::newRow("openh264-ffmpeg") << true << true << 0;
        QTest::newRow("openh264-nvdec") << true << false << 0x10de;
        QTest::newRow("nvenc-ffmpeg") << false << true << 0x10de;
#ifdef MINIREMOTE_HAS_VPL
        QTest::newRow("openh264-onevpl") << true << false << 0x8086;
        QTest::newRow("qsv-ffmpeg") << false << true << 0x8086;
#endif
    }

    void softwareQuality()
    {
        QFETCH(bool, softEncode);
        QFETCH(bool, softDecode);
        QFETCH(int, vendor);
        if (!nativeVideoFactory.canRecover() || !nativeVideoFactory.softwareQuality)
            QSKIP("Requires the software tier bridge");
        if ((softEncode && !supportsSoftwareH264(true)) || (softDecode && !supportsSoftwareH264(false)))
            QSKIP("Requires optional software runtime");
        auto factory = nativeVideoFactory;
        // Filter only the available devices. Keep the actual probes, signed
        // session, D3D11 surfaces, codec opening and SDP negotiation intact.
        std::vector<VideoPath> softwareOnly, vendorOnly;
        for (const auto &item : videoAdapters()) {
            const auto luid = item.desc.AdapterLuid;
            const auto id = (std::uint64_t(std::uint32_t(luid.HighPart)) << 32) | luid.LowPart;
            for (auto kind : {VideoPath::Vendor, VideoPath::Dxva}) {
                softwareOnly.push_back({id, kind, true});
                softwareOnly.push_back({id, kind});
                vendorOnly.push_back({id, kind, true});
                if (item.desc.VendorId != UINT(vendor) || kind == VideoPath::Dxva)
                    vendorOnly.push_back({id, kind});
            }
        }
        if (vendor && vendorOnly.size() == softwareOnly.size())
            QSKIP("Requires the selected adapter");
        auto offers = std::make_shared<std::array<VideoOffer, 2>>();
        factory.probe = [=](bool sending, std::span<const VideoPath> excluded, bool initial) {
            auto filter = (sending ? softEncode : softDecode) ? softwareOnly : vendorOnly;
            filter.insert(filter.end(), excluded.begin(), excluded.end());
            auto plan = nativeVideoFactory.probe(sending, filter, initial);
            if (initial)
                (*offers)[sending] = plan.offer;
            return plan;
        };
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(factory);
        viewer.setVideoFactory(factory, Session::ViewerVideo::NativeOnly);
        SessionPresentation presentation(viewer);
        QImage pixels;
        PreviewSource source(host, [&] {
            const auto size = host.videoQuality().limit;
            if (pixels.size() != QSize(size.width, size.height)) {
                pixels = QImage(size.width, size.height, QImage::Format_RGB32);
                pixels.fill(Qt::red);
            }
            return pixels;
        });
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() || viewer.state() == Session::Idle, 10000);
        QVERIFY2(viewer.hasPreviewFrame(), qPrintable(host.status() + " / " + viewer.status()));
        const auto &[rx, tx] = *offers;
        QVERIFY(tx.qualityV5 && rx.qualityV5);
        QCOMPARE(viewer.details().openH264Encoder, softEncode);
        QCOMPARE(viewer.details().ffmpegDecoder, softDecode);
        QCOMPARE(host.hardwareEncoding(), !softEncode);
        QVERIFY(viewer.details().qualitySupported);
        const auto presets = presentation.sessionInfo().value("qualityPresets").toList();
        QCOMPARE(presets.size(), 4);
        const auto codec = selectNativeCodec(tx, rx);
        const int mask = softwareRouteTiers(codec, tx, rx);
        qInfo() << "AVC negotiated level" << softwareRouteLevel(codec, tx, rx) << "tiers" << mask;
        if (softEncode && softDecode)
            QCOMPARE(mask, OpenH264Tiers);
        QCOMPARE(viewer.details().baseQualityTiers | viewer.details().extraQualityTiers, mask);
        for (int tier = 0; tier <= LastTier; ++tier) {
            const auto &q = VideoQualities[tier];
            const auto preset = std::find_if(VideoPresets.begin(), VideoPresets.end(),
                                             [&](auto p) { return p.limit == q.limit; });
            QVERIFY(preset != VideoPresets.end());
            const auto rates = presets[int(preset->id)].toMap().value("rates").toList();
            QCOMPARE(rates.contains(q.fps), bool(mask & (1 << tier)));
            if (softEncode && q.fps > 60)
                QVERIFY(!rates.contains(q.fps));
            if (!(mask & (1 << tier)))
                QVERIFY(!viewer.requestQuality(tier));
        }
        for (int tier : {1, Qhd30Tier, Uhd30Tier, Qhd60Tier, Uhd60Tier, Saver60Tier, 2, Qhd90Tier,
                         GameTier, Saver90Tier, Hd144Tier, Qhd144Tier, Saver120Tier, Hd90Tier,
                         Qhd120Tier, Saver144Tier, 0}) {
            if (!(mask & (1 << tier)))
                continue;
            const auto &q = VideoQualities[tier];
            QVERIFY(viewer.requestQuality(tier));
            QTRY_COMPARE(viewer.details().qualityIndex, tier);
            QCOMPARE(host.videoQuality().fps, q.fps);
            QTRY_COMPARE(viewer.videoFrame().width, q.limit.width);
            QCOMPARE(viewer.videoFrame().height, q.limit.height);
            QVERIFY(viewer.previewFrame().pixelColor(10, 10).red() > 200);
            qInfo() << "RTC tier" << tier << q.limit.width << q.limit.height << q.fps;
        }
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void softwareSession_data()
    {
        QTest::addColumn<bool>("softEncode");
        QTest::addColumn<bool>("softDecode");
        QTest::addColumn<bool>("native");
        QTest::newRow("openh264-ffmpeg") << true << true << false;
        QTest::newRow("openh264-hardware") << true << false << false;
        QTest::newRow("hardware-ffmpeg") << false << true << false;
        if (nativeVideoFactory.nativeOffer)
            QTest::newRow("native-openh264-ffmpeg") << true << true << true;
    }

    void softwareSession()
    {
        QFETCH(bool, softEncode);
        QFETCH(bool, softDecode);
        QFETCH(bool, native);
        if ((softEncode && !supportsSoftwareH264(true)) || (softDecode && !supportsSoftwareH264(false)))
            QSKIP("requires optional software runtime");
        if ((!softEncode && !nativeVideoFactory.capabilities(true).testFlag(VideoCodec::H264Hardware)) ||
            (!softDecode && !nativeVideoFactory.capabilities(false).testFlag(VideoCodec::H264Hardware)))
            QSKIP("requires matching hardware codec");
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        auto software = nativeVideoFactory;
        // Remove only hardware availability. Exercise the production runtime
        // probe, signed negotiation, RTC factories and presentation unchanged.
        software.softwareQuality = false; // Exercise the old signed v4 fallback.
        software.probe = [](bool sending, std::span<const VideoPath>, bool) {
            NativePlan plan;
            plan.offer.software = supportsSoftwareH264(sending);
            return plan;
        };
        software.nativeOffer = native ? +[](bool sending) {
            return VideoOffer{-1, -1, false, supportsSoftwareH264(sending)};
        } : nullptr;
        software.capabilities = [](bool) { return VideoCodecs{}; };
        host.setVideoFactory(softEncode ? software : nativeVideoFactory);
        viewer.setVideoFactory(softDecode ? software : nativeVideoFactory, Session::ViewerVideo::NativeOnly);
        SessionPresentation presentation(viewer);
        PreviewSource source(host, [] {
            QImage image(320, 180, QImage::Format_RGB32);
            image.fill(Qt::red);
            return image;
        });
        QVERIFY(host.startListening(0));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)}, {"deviceId", host.deviceId()}});
        engine.load(QUrl("qrc:/viewer/SessionWindow.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        auto *preview = window->findChild<PreviewItem *>();
        QVERIFY(preview);
        preview->beginAttempt();
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(preview->dxgiActive() || viewer.state() == Session::Idle, 10000);
        QVERIFY2(preview->dxgiActive(), qPrintable(viewer.status() + " / " + host.status()));
        QCOMPARE(viewer.details().openH264Encoder, softEncode);
        QCOMPARE(viewer.details().ffmpegDecoder, softDecode);
        QCOMPARE(host.hardwareEncoding(), !softEncode);
        QCOMPARE(preview->decoderName() == "FFmpeg", softDecode);
        QVERIFY(!viewer.details().qualitySupported && !viewer.requestQuality(1));
        QVERIFY(!viewer.details().gameSupported && !viewer.requestQuality(3));
        QCOMPARE(host.videoQuality().fps, 30);
        QTRY_VERIFY(viewer.previewFrame().pixelColor(10, 10).red() > 200);
        qInfo() << "session decoder" << preview->decoderName();
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
    }
#endif

    void dxgiPreview_data()
    {
        QTest::addColumn<QString>("backend");
        QTest::newRow("nvdec") << QStringLiteral("NVDEC");
        QTest::newRow("dxva") << QStringLiteral("DXVA");
#ifdef MINIREMOTE_HAS_AMF
        QTest::newRow("amf") << QStringLiteral("AMF");
#endif
#ifdef MINIREMOTE_HAS_VPL
        QTest::newRow("onevpl") << QStringLiteral("oneVPL");
#endif
    }

    void dxgiPreview()
    {
        if (QGuiApplication::platformName() != "windows")
            QSKIP("requires the Windows DXGI preview test environment");
        QFETCH(QString, backend);
        const auto &api =
#ifdef MINIREMOTE_HAS_VPL
            backend == "oneVPL" ? intelVideo() :
#endif
#ifdef MINIREMOTE_HAS_AMF
            backend == "AMF" ? amdVideo() :
#endif
            backend == "DXVA" ? dxvaVideo() : hardwareVideo();
        std::unique_ptr<void, void (*)(void *)> decoder(api.openDecoder(), api.closeDecoder);
        if (!decoder)
            QSKIP("requested hardware decoder unavailable");
        const auto key = test::redIdr320x180();
        auto decode = [&] {
            RemoteSurface surface{};
            if (!api.decode(decoder.get(), reinterpret_cast<const uint8_t *>(key.constData()), key.size(), &surface))
                return VideoFrame{};
            if (!surface.handle)
                return VideoFrame{};
            auto native = std::shared_ptr<RemoteFrame>(
                new RemoteFrame{surface.width, surface.height, surface.handle, surface.release, nullptr, surface.texture},
                [](RemoteFrame *frame) { frame->release(frame->handle); delete frame; });
            return PreviewFrame{{}, native}.videoFrame();
        };
        QQuickWindow window;
        // isRed reads the desktop at two client coordinates after unclipping.
        window.setFlag(Qt::WindowStaysOnTopHint);
        window.setColor(Qt::black);
        window.resize(400, 300);
        PreviewItem preview(window.contentItem());
        preview.setY(20);
        preview.setSize({400, 280});
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto parent = reinterpret_cast<HWND>(window.winId());
        auto child = [&] { return FindWindowExW(parent, nullptr, L"STATIC", L"miniRemote.DXGI"); };
        preview.beginAttempt();
        preview.setFrame(decode());
        QTRY_VERIFY(preview.dxgiActive());
        QVERIFY(preview.gpuTexture() && preview.clickToFirstSwapMs() >= 0);
        QCOMPARE(preview.decoderName(), backend);
        QVERIFY(child() && IsWindowVisible(child()) && !IsWindowEnabled(child()));
        auto rect = [&] {
            RECT bounds{};
            GetWindowRect(child(), &bounds);
            MapWindowPoints(nullptr, parent, reinterpret_cast<POINT *>(&bounds), 2);
            return QRect(bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top);
        };
        const auto dpr = window.effectiveDevicePixelRatio();
        QCOMPARE(rect(), QRectF(0, 47.5 * dpr, 400 * dpr, 225 * dpr).toAlignedRect());
        preview.setSize({320, 180});
        QTRY_COMPARE(rect(), QRectF(0, 20 * dpr, 320 * dpr, 180 * dpr).toAlignedRect());
        preview.setProperty("panelArea", QRectF(0, 20, 100, 60));
        preview.setProperty("menuArea", QRectF(200, 20, 100, 60));
        auto covered = [&](int x) {
            HRGN region = CreateRectRgn(0, 0, 0, 0);
            const bool visible = GetWindowRgn(child(), region) != ERROR &&
                                 PtInRegion(region, qRound(x * dpr), qRound(20 * dpr));
            DeleteObject(region);
            return visible;
        };
        QTRY_VERIFY(!covered(50) && covered(150) && !covered(250));
        preview.setProperty("panelArea", QRectF());
        QTRY_VERIFY(covered(50) && !covered(250));
        preview.setProperty("menuArea", QRectF());
        QTRY_VERIFY(covered(50) && covered(250));
        QTRY_VERIFY(isRed(child(), qRound(50 * dpr), qRound(20 * dpr)));
        QTRY_VERIFY(isRed(child(), qRound(250 * dpr), qRound(20 * dpr)));
        preview.setVisible(false);
        QVERIFY(child() && !IsWindowVisible(child()));
        preview.setVisible(true);
        QTRY_VERIFY(child() && IsWindowVisible(child()));
        preview.setFrame(decode());
        QVERIFY(preview.dxgiActive());
        QVERIFY(preview.samplePresentationFps() > 0);
        QVERIFY(preview.sampleSwapDelayMs() >= 0);

        QImage blue(320, 180, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        auto broken = PreviewFrame{blue, {}}.videoFrame();
        broken.getNativeResource = [](const void *, void *) -> void * { return nullptr; };
        preview.setFrame(broken);
        QTRY_VERIFY(!preview.dxgiActive() && !child() && !preview.gpuTexture());
        QVERIFY(!preview.dxgiError().isEmpty());
        QCOMPARE(window.grabWindow().pixelColor(50, 50), QColor(Qt::black));
        preview.setFrame(decode());
        QVERIFY(!preview.dxgiActive() && !child() && !preview.dxgiError().isEmpty());
        preview.setFrame({});
        QVERIFY(preview.dxgiError().isEmpty());
        decoder.reset();
        decoder.reset(api.openDecoder());
        QVERIFY(decoder);
        preview.beginAttempt();
        preview.setFrame(decode());
        QTRY_VERIFY(preview.dxgiActive() && child());
        preview.setFrame({});
        QVERIFY(!preview.dxgiActive() && !preview.gpuTexture() && !child());
        QVERIFY(preview.decoderName().isEmpty());
    }
private:
    static bool isRed(HWND window, int x, int y)
    {
        POINT point{x, y};
        if (!window || !ClientToScreen(window, &point))
            return false;
        const auto top = GetAncestor(window, GA_ROOT);
        // A covered test window and a wrong decoded pixel require different fixes.
        static bool reportedOcclusion = false;
        static bool reportedPixel = false;
        if (GetAncestor(WindowFromPoint(point), GA_ROOT) != top) {
            if (!reportedOcclusion) {
                qWarning() << "DXGI sample outside visible test window" << point.x << point.y;
                reportedOcclusion = true;
            }
            return false;
        }
        const auto dc = GetDC(nullptr);
        if (!dc)
            return false;
        const auto color = GetPixel(dc, point.x, point.y);
        ReleaseDC(nullptr, dc);
        const bool red = GetRValue(color) > 200 && GetGValue(color) < 50 && GetBValue(color) < 50;
        if (!red && !reportedPixel) {
            qWarning() << "DXGI sample unexpected COLORREF" << Qt::hex << color;
            reportedPixel = true;
        }
        return red;
    }
};

QTEST_MAIN(DxgiTest)
#include "M2DxgiTest.moc"
