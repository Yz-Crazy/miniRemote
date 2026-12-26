#include "PreviewItem.h"
#include "TestPeer.h"
#include "media/PreviewSource.h"
#include "media/HardwareVideo.h"
#include "M1H264Sample.h"
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <d3d11.h>

using namespace remote;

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
        QTest::newRow("vp8-is-rejected") << 1;
        QTest::newRow("legacy-jpeg-is-rejected") << 2;
    }

    void sessionPreview()
    {
        QFETCH(int, mode);
        const bool vp8 = mode == 1;
        const bool jpeg = mode == 2;
        test::TestPeer::encoders = test::TestPeer::decoders = vp8 ? VideoCodec::Vp8Libvpx : VideoCodec::H264Hardware;
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        if (!jpeg) {
            host.setVideoFactory(test::TestPeer::factory);
            viewer.setVideoFactory(test::TestPeer::factory);
        }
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
        if (vp8) {
            QTRY_VERIFY(viewer.status().contains("H.264 硬件解码器"));
            QVERIFY(!viewer.previewAvailable());
            QVERIFY(viewer.state() != Session::Connected);
            QVERIFY(preview->frame().isNull());
            QVERIFY(!preview->dxgiActive() && preview->dxgiError().isEmpty());
            return;
        }
        if (jpeg) {
            QTRY_VERIFY(viewer.status().contains("Windows full 主控"));
            QVERIFY(!viewer.previewAvailable());
            QVERIFY(viewer.state() != Session::Connected);
            QVERIFY(preview->frame().isNull());
            QVERIFY(!preview->dxgiActive() && preview->dxgiError().isEmpty());
            return;
        }
        QTRY_VERIFY(viewer.hasPreviewFrame() && window->isExposed());
        if (vp8) {
            QTRY_VERIFY(preview->dxgiActive());
            QVERIFY(!preview->gpuTexture() && preview->dxgiError().isEmpty());
            QVERIFY(preview->clickToFirstSwapMs() >= 0 && !status->isVisible());
        } else {
            QTRY_VERIFY(!preview->dxgiError().isEmpty());
            QVERIFY(!preview->dxgiActive() && !toggle->isEnabled() && status->isVisible());
            QCOMPARE(status->property("text").toString(), preview->dxgiError());
            QCOMPARE(panel->property("dxgiError").toString(), preview->dxgiError());
            QCOMPARE(preview->clickToFirstSwapMs(), -1);
            QCOMPARE(preview->sampleSwapDelayMs(), -1.);
        }
        viewer.disconnectPeer();
        QTRY_VERIFY(!preview->dxgiActive() && preview->dxgiError().isEmpty());
    }

    void dxgiPreview()
    {
        if (QGuiApplication::platformName() != "windows")
            QSKIP("requires the Windows DXGI preview test environment");
        const auto &api = hardwareVideo();
        std::unique_ptr<void, void (*)(void *)> decoder(api.openDecoder(), api.closeDecoder);
        if (!decoder)
            QSKIP("no NVDEC hardware decoder");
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
    }
};

QTEST_MAIN(DxgiTest)
#include "M2DxgiTest.moc"
