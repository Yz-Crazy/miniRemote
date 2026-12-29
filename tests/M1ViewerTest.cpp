#include "PreviewItem.h"
#include "SessionPresentation.h"
#include "TestPeer.h"
#include "media/PreviewSource.h"
#include "session/Session.h"
#ifdef Q_OS_MACOS
#include "media/HardwareVideo.h"
#include "M1H264Sample.h"
#include <atomic>
#endif

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

using namespace remote;

class ViewerTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setApplicationVersion("0.1.0");
#ifdef Q_OS_WIN
        QVERIFY(QSslSocket::setActiveBackend("openssl"));
#endif
        qmlRegisterUncreatableType<SessionPresentation>("MiniRemote.Session", 1, 0, "Session", "Owned by the application");
        qmlRegisterType<PreviewItem>("MiniRemote.Session", 1, 0, "PreviewItem");
        QQuickStyle::setStyle("Basic");
    }

#ifdef Q_OS_MACOS
    void metalPreview()
    {
        if (QGuiApplication::platformName() != "cocoa" || QQuickWindow::graphicsApi() != QSGRendererInterface::Metal)
            QSKIP("requires a Cocoa window and the Qt Metal backend");
        const auto &api = hardwareVideo();
        std::unique_ptr<void, void (*)(void *)> decoder(api.openDecoder(), api.closeDecoder);
        if (!decoder)
            QSKIP("no VideoToolbox hardware decoder");
        const auto key = test::redIdr320x180();
        RemoteSurface surface;
        QVERIFY(api.decode(decoder.get(), reinterpret_cast<const uint8_t *>(key.constData()), key.size(), &surface));
        std::unique_ptr<void, void (*)(void *)> lease(surface.handle, surface.release);
        QVERIFY(lease && surface.texture);
        decoder.reset();

        static std::atomic_int reads;
        reads = 0;
        const auto blue = [](void *, uint8_t *pixels) {
            ++reads;
            QImage(pixels, 320, 180, QImage::Format_RGB32).fill(Qt::blue);
            return true;
        };
        const auto frame = [&](bool native) {
            return PreviewFrame{{}, std::make_shared<RemoteFrame>(RemoteFrame{
                320, 180, lease.get(), nullptr, blue, native ? surface.texture : nullptr})}.videoFrame();
        };

        QQuickWindow window;
        window.setColor(Qt::black);
        window.resize(320, 180);
        PreviewItem preview(window.contentItem());
        preview.setSize(window.size());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        preview.beginAttempt();
        preview.setFrame(frame(true));
        QTRY_VERIFY(preview.clickToFirstSwapMs() >= 0);
        QVERIFY(preview.gpuTexture());
        const auto red = window.grabWindow();
        QVERIFY(!red.isNull());
        for (const auto p : {red.rect().topLeft(), red.rect().center(), red.rect().bottomRight()}) {
            const auto color = red.pixelColor(p);
            QVERIFY(color.red() > 200 && color.green() < 40 && color.blue() < 40);
        }
        QCOMPARE(reads.load(), 0);
        preview.setFrame(frame(false));
        QTRY_VERIFY(!preview.gpuTexture());
        QVERIFY(reads.load() > 0);
        QCOMPARE(window.grabWindow().pixelColor(50, 50), QColor(Qt::blue));
        preview.setFrame(frame(true));
        QTRY_VERIFY(preview.gpuTexture());
        preview.setFrame({});
        QVERIFY(!preview.gpuTexture());
        QCOMPARE(window.grabWindow().pixelColor(50, 50), QColor(Qt::black));
    }
#endif

    void hostPortSurvivesRestartAndDiscovery()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QTcpServer occupied;
        QVERIFY(occupied.listen(QHostAddress::LocalHost));
        const auto port = QString::number(occupied.serverPort());
        const auto endpoint = "127.0.0.1:" + port;
        QString deviceId;
        for (int launch = 0; launch < 2; ++launch) {
            Session host(Session::Host, data.filePath("host"));
            SessionPresentation presentation(host);
            QVERIFY2(host.ready(), qPrintable(host.status()));
            if (launch == 0) {
                host.setVideoFactory(test::TestPeer::factory);
                host.setAudioDriver([](VideoPeer &, const QHostAddress &, const auto &) { return QString{}; });
                host.enablePreview();
            }
            QQmlApplicationEngine engine;
            engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                         {"monospaceFamily", "Monospace"},
                                         {"previewDescription", QString{}}});
            engine.load(QUrl("qrc:/host/Main.qml"));
            QVERIFY(!engine.rootObjects().isEmpty());
            auto *window = engine.rootObjects().first();
            auto *field = window->findChild<QQuickItem *>("listenPortField");
            auto *toggle = window->findChild<QQuickItem *>("assistanceSwitch");
            auto *audio = window->findChild<QQuickItem *>("shareSystemAudio");
            auto *permission = window->findChild<QQuickItem *>("controlPermissionButton");
            auto *controlStatus = window->findChild<QQuickItem *>("hostControlStatus");
            QVERIFY(field && toggle && audio && permission && controlStatus);
            auto *allowMouse = window->findChild<QQuickItem *>("allowMouse");
            QVERIFY(allowMouse);
            QCOMPARE(allowMouse->isVisible(), launch == 0);
            QVERIFY(!permission->isVisible());
            QVERIFY(!host.controlAllowed());
            auto *fingerprintButton = window->findChild<QQuickItem *>("fingerprintButton");
            auto *dialog = window->findChild<QObject *>("fingerprintDialog");
            auto *fingerprint = window->findChild<QQuickItem *>("hostFingerprint");
            QVERIFY(fingerprintButton && dialog && fingerprint);
            QVERIFY(QMetaObject::invokeMethod(fingerprintButton, "click"));
            QTRY_VERIFY(fingerprint->isVisible());
            QCOMPARE(fingerprint->property("text").toString(), host.localId());
            QVERIFY(fingerprint->property("readOnly").toBool());
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            QTRY_VERIFY(!fingerprint->isVisible());
            QCOMPARE(audio->isVisible(), launch == 0);
            QVERIFY(!audio->property("checked").toBool());
            QVERIFY(!host.listening());
            QVERIFY(!toggle->property("checked").toBool());
            if (launch == 0) {
                QVERIFY(QMetaObject::invokeMethod(audio, "click"));
                QVERIFY(host.shareSystemAudio());
                deviceId = host.deviceId();
                QCOMPARE(field->property("text").toString(), QString("47821"));
                QVERIFY(field->setProperty("text", "0"));
                QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
                QVERIFY(!toggle->property("checked").toBool());
                QVERIFY(!host.listening());
                QVERIFY(host.status().contains("65535"));
                QVERIFY(field->setProperty("text", port));
                QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
                QVERIFY(!toggle->property("checked").toBool());
                QVERIFY(!host.listening());
                QVERIFY(host.status().contains(endpoint));
                QCOMPARE(host.listenPort(), QString("47821"));
                occupied.close();
            } else {
                QCOMPARE(host.deviceId(), deviceId);
                QCOMPARE(field->property("text").toString(), port);
                host.setControlAllowed(true);
                QVERIFY(!host.controlAllowed());
            }
            QVERIFY(!host.controlAllowed());
            QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
            QVERIFY2(host.listening(), qPrintable(host.status()));
            QVERIFY(toggle->property("checked").toBool());
            QVERIFY(!field->isVisible());
            QCOMPARE(host.endpoint(), endpoint);
            if (launch == 0) {
                QVERIFY(!audio->isEnabled());
                QVERIFY(host.controlAllowed() && host.keyboardAllowed());
                QVERIFY(permission->isVisible());
                QVERIFY(permission->isEnabled());
                QVERIFY(QMetaObject::invokeMethod(permission, "click"));
                QVERIFY(!host.controlAllowed());
                QVERIFY(!permission->isEnabled());
                QVERIFY(controlStatus->property("text").toString().contains(QStringLiteral("只读")));
                host.setControlAllowed(true);
                QVERIFY(!host.controlAllowed());
                QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
                QVERIFY(audio->isEnabled());
                QVERIFY(allowMouse->isVisible());
                QVERIFY(!host.listening());
                QVERIFY(field->isVisible());
            } else {
                Session viewer(Session::Viewer, data.filePath("viewer"));
                viewer.connectTo(deviceId, host.temporaryPassword());
                QTRY_COMPARE(viewer.state(), Session::Connected);
                QCOMPARE(viewer.endpoint(), endpoint);
                QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
                QTRY_COMPARE(viewer.state(), Session::Idle);
            }
        }
    }

    void desktopControlDefaultsToBothOnLocalAssistance()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        SessionPresentation presentation(host);
        host.setVideoFactory(test::TestPeer::factory);
        host.enablePreview();
        QVERIFY(host.setDesktopInput([](const InputEvent &, bool, unsigned) { return false; },
                                     [](qint16, bool) { return false; }));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                     {"monospaceFamily", "Monospace"},
                                     {"previewDescription", QStringLiteral("主屏幕")}});
        engine.load(QUrl("qrc:/host/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = engine.rootObjects().first();
        auto *permission = window->findChild<QQuickItem *>("controlPermissionButton");
        auto *toggle = window->findChild<QQuickItem *>("assistanceSwitch");
        auto *mouse = window->findChild<QQuickItem *>("allowMouse");
        auto *keyboard = window->findChild<QQuickItem *>("allowKeyboard");
        auto *port = window->findChild<QQuickItem *>("listenPortField");
        QVERIFY(permission && toggle && mouse && keyboard && port);
        QTcpServer freePort;
        QVERIFY(freePort.listen(QHostAddress::LocalHost));
        QVERIFY(port->setProperty("text", QString::number(freePort.serverPort())));
        freePort.close();
        QVERIFY(!host.controlAllowed() && !host.listening());
        QVERIFY(mouse->property("checked").toBool() && keyboard->property("checked").toBool());
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QVERIFY(host.listening() && host.controlAllowed() && host.keyboardAllowed());
        QVERIFY(QMetaObject::invokeMethod(permission, "click"));
        QVERIFY(!host.controlAllowed() && !host.keyboardAllowed());
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QVERIFY(QMetaObject::invokeMethod(keyboard, "click"));
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QVERIFY(host.listening() && host.controlAllowed() && !host.keyboardAllowed());
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QVERIFY(QMetaObject::invokeMethod(mouse, "click"));
        QVERIFY(!keyboard->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QVERIFY(host.listening() && !host.controlAllowed() && !host.keyboardAllowed());
    }

    void performanceReportFromSessionPanel()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        host.setVideoFactory(test::TestPeer::factory);
        viewer.setVideoFactory(test::TestPeer::factory);
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::blue);
            return frame;
        });
        QVERIFY(!viewer.startPerformance(30, true));
        QVERIFY(host.startListening(0));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                     {"monospaceFamily", "Monospace"}});
        engine.load(QUrl("qrc:/viewer/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = engine.rootObjects().first()->findChild<QQuickWindow *>("sessionWindow");
        QVERIFY(window);
        auto *info = window->findChild<QQuickItem *>("sessionInfoButton");
        auto *panel = window->findChild<QObject *>("sessionInfoPanel");
        QVERIFY(info && panel);
        auto *button = panel->findChild<QQuickItem *>("performanceButton");
        QVERIFY(button);
        const auto code = host.temporaryPassword();
        viewer.connectTo(host.deviceId(), code);
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QVERIFY(viewer.performanceSupported());
        QVERIFY(!host.startPerformance(600, true));
        QVERIFY(!viewer.startPerformance(601, true));
        QVERIFY(QMetaObject::invokeMethod(info, "click"));
        QTRY_VERIFY(button->isVisible() && button->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(button, "click"));
        QVERIFY(viewer.performance().active());
        QVERIFY(!viewer.startPerformance(30, false));
        QTRY_VERIFY(!panel->property("visible").toBool());
        QTRY_VERIFY(host.performance().active());
        QTRY_VERIFY(viewer.performance().remaining() <= 596);
        QVERIFY(QMetaObject::invokeMethod(info, "click"));
        QTRY_VERIFY(button->isVisible());
        QVERIFY(QMetaObject::invokeMethod(button, "click"));
        QVERIFY(!viewer.performance().active());
        const auto read = [](QString file) {
            QFile input(file);
            return input.open(QIODevice::ReadOnly) ? input.readAll() : QByteArray{};
        };
        const auto latest = [&] {
            auto path = viewer.performance().latest();
            return QJsonDocument::fromJson(read(path.chopped(5) + ".json")).object();
        };
        auto first = latest();
        QCOMPARE(first.value("reason").toString(), "stopped");
        QCOMPARE(first.value("requested_seconds").toInt(), 600);
        QVERIFY(!first.value("complete").toBool());
        QVERIFY(first.value("summary").toObject().contains("host_capture_fps"));
        QVERIFY(first.value("summary").toObject().contains("viewer_qt_fps"));
        QVERIFY(first.value("submission_interval_ms").toObject().contains("p95"));
        QCOMPARE(first.value("A3").toString(), "NOT_RUN");
        const auto output = read(viewer.performance().latest()) + QJsonDocument(first).toJson();
        QVERIFY(output.contains("<svg") && !output.contains("127.0.0.1"));
        QVERIFY(!output.contains(code.toUtf8()) && !output.contains(host.deviceId().toUtf8()));
        QVERIFY(viewer.startPerformance(5, false));
        QTRY_VERIFY_WITH_TIMEOUT(!viewer.performance().active(), 7000);
        const auto timed = latest();
        QCOMPARE(timed.value("reason").toString(), "completed");
        QVERIFY(timed.value("complete").toBool());
        QCOMPARE(timed.value("scene").toString(), "desktop");
        QVERIFY(first.value("run_id") != timed.value("run_id"));
        QCOMPARE(first.value("session_id"), timed.value("session_id"));
        QTRY_VERIFY(!host.performance().active());
        QVERIFY(viewer.startPerformance(30, true));
        QTRY_VERIFY(host.performance().active());
        host.disconnectPeer();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.performance().active());
        QVERIFY(!viewer.performanceSupported());
        QCOMPARE(latest().value("reason").toString(), "disconnected");
        QCOMPARE(QDir(viewer.performance().directory()).entryList({"*.json"}, QDir::Files).size(), 3);
    }

    void performanceReportFiltersAndEscapesPeerFields()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        PerformanceTest test(false, data.path());
        QVERIFY(test.start(30, false, "session", "attempt", true));
        const QJsonObject sample{{"elapsed_ms", 1}, {"capture_fps", 30}, {"password", "private"},
                                 {"backend", "private"}};
        QJsonObject message{{"run_id", "wrong"}, {"sample", sample},
                            {"machine", QJsonObject{{"gpu", "<script>alert(1)</script>"}, {"id", "private"}}}};
        test.receive(message, true);
        message.insert("run_id", test.heartbeat().value("run_id"));
        test.receive(message, true);
        test.receive(message, true);
        test.finish("stopped");
        QFile html(test.latest());
        QVERIFY(html.open(QIODevice::ReadOnly));
        const auto bytes = html.readAll();
        QVERIFY(!bytes.contains("<script>") && bytes.contains("&lt;script&gt;"));
        QFile json(test.latest().chopped(5) + ".json");
        QVERIFY(json.open(QIODevice::ReadOnly));
        const auto raw = json.readAll();
        QVERIFY(!raw.contains("private"));
        QCOMPARE(QJsonDocument::fromJson(raw).object().value("host_samples").toArray().size(), 1);
        QFile blocked(data.filePath("blocked"));
        QVERIFY(blocked.open(QIODevice::WriteOnly));
        PerformanceTest unwritable(false, blocked.fileName());
        QVERIFY(!unwritable.start(30, false, "session", "attempt", true));
        QVERIFY(!unwritable.active() && !unwritable.status().isEmpty());
    }

    void videoTraceIncludesBothLocalSamplesWithoutOpeningInfo()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const auto previous = qgetenv("MINIREMOTE_VIDEO_TRACE");
        const auto restore = qScopeGuard([previous] {
            if (previous.isNull())
                qunsetenv("MINIREMOTE_VIDEO_TRACE");
            else
                qputenv("MINIREMOTE_VIDEO_TRACE", previous);
        });
        qputenv("MINIREMOTE_VIDEO_TRACE", "1");
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        host.setVideoFactory(test::TestPeer::factory);
        viewer.setVideoFactory(test::TestPeer::factory);
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::blue);
            return frame;
        });
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                     {"monospaceFamily", "Monospace"}});
        engine.load(QUrl("qrc:/viewer/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        for (const auto &role : {QStringLiteral("host"), QStringLiteral("viewer")}) {
            const auto prefix = QStringLiteral("^video_trace=(?=.*\"role\":\"%1\")(?=.*\"session_id\":)"
                                               "(?=.*\"attempt_id\":)(?!.*127\\.0\\.0\\.1)").arg(role);
            QTest::ignoreMessage(QtInfoMsg, QRegularExpression(prefix + ".*\"event\":\"video_start\""));
            const auto fields = role == "host" ? "(?=.*\"submit_us\":)" : "(?=.*\"qt_fps\":)(?=.*\"swap_ms\":)";
            QTest::ignoreMessage(QtInfoMsg, QRegularExpression(prefix + fields + ".*\"event\":\"video_sample\""));
        }
        QSignalSpy frames(&presentation, &SessionPresentation::previewFrameChanged);
        QSignalSpy availability(&presentation, &SessionPresentation::hasPreviewFrameChanged);
        QSignalSpy stateChanges(&presentation, &SessionPresentation::changed);
        QSignalSpy sessionChanges(&viewer, &Session::changed);
        presentation.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QTRY_VERIFY(presentation.liveStats().contains("submitMs"));
        QVERIFY(frames.size() > 1);
        QCOMPARE(availability.size(), 1);
        QCOMPARE(stateChanges.size(), sessionChanges.size());
        presentation.disconnectPeer();
        QCOMPARE(availability.size(), 2);
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void mouseForwarding()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QList<InputEvent> reliable;
        QList<InputEvent> moves;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        host.setVideoFactory(test::TestPeer::factory);
        viewer.setVideoFactory(test::TestPeer::factory);
        QImage picture(640, 360, QImage::Format_RGB32);
        picture.fill(Qt::blue);
        PreviewSource source(host, [&] { return picture; });
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) {
            (event.type == InputEvent::Move ? moves : reliable).append(event);
        }));
        host.setControlAllowed(true);
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                     {"monospaceFamily", "Monospace"}});
        engine.load(QUrl("qrc:/viewer/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *mainWindow = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(mainWindow);
        auto *window = mainWindow->findChild<QQuickWindow *>("sessionWindow");
        QVERIFY(window);
        auto *preview = window->findChild<PreviewItem *>();
        auto *toggle = window->findChild<QQuickItem *>("forwardMouse");
        QVERIFY(preview && toggle);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        window->resize(640, 480);
        window->requestActivate();
        QTRY_VERIFY(window->isExposed() && window->isActive() && toggle->isEnabled());
        QVERIFY(!viewer.keyboardAllowed());
        QVERIFY(!viewer.sendInput({InputEvent::KeyDown, 65}));
        host.grantControl(true);
        QVERIFY(!host.keyboardAllowed());
        QTRY_COMPARE(preview->width(), 640.);
        const auto center = preview->mapToScene(preview->boundingRect().center()).toPoint();
        const auto bar = preview->mapToScene(QPointF(100, 5)).toPoint();
        QVERIFY(!preview->mouseSession());
        QTest::mouseClick(window, Qt::LeftButton, {}, center);
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QTRY_COMPARE(preview->mouseSession(), &presentation);
        QTest::mouseClick(window, Qt::LeftButton, {}, bar);
        QTest::mouseMove(window, center + QPoint(160, -90));
        QTRY_VERIFY(!moves.isEmpty());
        QVERIFY(qAbs(int(moves.last().horizontal) - 49152) < 500);
        QVERIFY(qAbs(int(moves.last().vertical) - 16384) < 500);
        QVERIFY(reliable.isEmpty());
        QTest::mousePress(window, Qt::LeftButton, {}, center);
        QTest::mouseMove(window, center + QPoint(-160, 90));
        QTRY_VERIFY(qAbs(int(moves.last().horizontal) - 16384) < 500);
        QTest::mouseRelease(window, Qt::LeftButton, {}, center + QPoint(-160, 90));
        QWheelEvent wheel(center, window->mapToGlobal(center), {}, QPoint(0, -120), {}, {}, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window, &wheel);
        QTRY_COMPARE(reliable.size(), 3);
        QCOMPARE(reliable[0].type, InputEvent::ButtonDown);
        QCOMPARE(reliable[0].value, 1);
        QVERIFY(qAbs(int(reliable[0].horizontal) - 32768) < 500);
        QVERIFY(qAbs(int(reliable[0].vertical) - 32768) < 500);
        QCOMPARE(reliable[1].type, InputEvent::ButtonUp);
        QVERIFY(qAbs(int(reliable[1].vertical) - 49152) < 500);
        QCOMPARE(reliable[2].type, InputEvent::Wheel);
        QCOMPARE(reliable[2].value, -120);
        QVERIFY(qAbs(int(reliable[2].horizontal) - 32768) < 500);

        reliable.clear();
        QTest::mouseDClick(window, Qt::LeftButton, {}, center);
        QTRY_COMPARE(reliable.size(), 4);
        QCOMPARE(reliable[0].type, InputEvent::ButtonDown);
        QCOMPARE(reliable[1].type, InputEvent::ButtonUp);
        QCOMPARE(reliable[2].type, InputEvent::ButtonDown);
        QCOMPARE(reliable[3].type, InputEvent::ButtonUp);

        reliable.clear();
        QTest::mousePress(window, Qt::RightButton, {}, center);
        QTest::mouseRelease(window, Qt::RightButton, {}, bar);
        QTRY_COMPARE(reliable.size(), 2);
        QCOMPARE(reliable[0].value, 2);
        QCOMPARE(reliable[1].type, InputEvent::ReleaseAll);
        reliable.clear();
        QTest::mousePress(window, Qt::MiddleButton, {}, center);
        QTRY_COMPARE(reliable.size(), 1);
        QCOMPARE(reliable.last().value, 3);
        mainWindow->requestActivate();
        QTRY_VERIFY(!window->isActive());
        QTRY_COMPARE(reliable.size(), 2);
        QCOMPARE(reliable.last().type, InputEvent::ReleaseAll);
        QVERIFY(!preview->mouseSession());
        QVERIFY(window->mouseGrabberItem() != preview);
        QTest::mouseRelease(window, Qt::MiddleButton, {}, center);
        window->requestActivate();
        QTRY_VERIFY(toggle->isEnabled());
        QVERIFY(!toggle->property("checked").toBool());
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        reliable.clear();
        QTest::mousePress(window, Qt::LeftButton, {}, center);
        QTRY_COMPARE(reliable.size(), 1);
        picture = QImage(200, 400, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QTRY_COMPARE(preview->frameSize(), picture.size());
        QTRY_COMPARE(reliable.size(), 2);
        QCOMPARE(reliable.last().type, InputEvent::ReleaseAll);
        QTest::mouseRelease(window, Qt::LeftButton, {}, center);
        reliable.clear();
        QTest::mouseClick(window, Qt::LeftButton, {}, center + QPoint(-200, 0));
        QTest::mousePress(window, Qt::LeftButton, {}, center);
        QTRY_COMPARE(reliable.size(), 1);
        host.setControlAllowed(false);
        QTRY_VERIFY(!viewer.controlAllowed() && !toggle->isVisible());
        QVERIFY(!preview->mouseSession());
        QTest::mouseRelease(window, Qt::LeftButton, {}, center);
        QCOMPARE(reliable.size(), 2);
        QCOMPARE(reliable.last().type, InputEvent::ReleaseAll);
        QCOMPARE(viewer.state(), Session::Connected);
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void gameTierRequiresBothHardwarePeers()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QScopedValueRollback<VideoCodecs> encoders(test::TestPeer::encoders, HardwareCodecs);
        QScopedValueRollback<VideoCodecs> decoders(test::TestPeer::decoders, HardwareCodecs);
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(test::TestPeer::factory);
        viewer.setVideoFactory(test::TestPeer::factory, Session::ViewerVideo::HardwareH264Only);
        QImage frame(320, 180, QImage::Format_RGB32);
        frame.fill(Qt::red);
        PreviewSource source(host, [&] { return frame; });
        QVERIFY(host.startListening(0));
        SessionPresentation presentation(viewer);
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)}, {"deviceId", host.deviceId()}});
        engine.load(QUrl("qrc:/viewer/SessionWindow.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        auto *menu = window->findChild<QObject *>("qualityMenu");
        auto *quality = window->findChild<QQuickItem *>("qualityButton");
        QVERIFY(menu && quality);
        for (const int legacy : {0, 1, 2}) {
            test::TestPeer::encoders = legacy == 1 ? VideoCodecs(VideoCodec::H264Hardware) : HardwareCodecs;
            test::TestPeer::decoders = legacy == 2 ? VideoCodecs(VideoCodec::H264Hardware) : HardwareCodecs;
            viewer.connectTo(host.deviceId(), host.temporaryPassword());
            QTRY_VERIFY(viewer.hasPreviewFrame());
            QVERIFY(viewer.details().hardwareVideo);
            QCOMPARE(viewer.details().gameSupported, legacy == 0);
            QCOMPARE(viewer.details().qualityIndex, 0);
            QVERIFY(!viewer.requestQuality(4));
            QVERIFY(!presentation.requestVideoTarget(int(VideoPresetId::DataSaver), 60));
            QVERIFY(!presentation.requestVideoTarget(int(VideoPresetId::HD), 144));
            QVERIFY(!presentation.requestVideoTarget(99, 30));
            const auto click = [window](QQuickItem *item) {
                item->parentItem()->ensurePolished();
                QTest::mouseClick(window, Qt::LeftButton, {}, item->mapToScene(item->boundingRect().center()).toPoint());
            };
            QTRY_VERIFY(window->isExposed() && quality->isEnabled());
            click(quality);
            QTRY_VERIFY(menu->property("opened").toBool());
            auto *apply = menu->findChild<QQuickItem *>("qualityApply");
            auto *presets = menu->findChild<QObject *>("qualityPresets");
            auto *rates = menu->findChild<QObject *>("qualityRates");
            QVERIFY(apply && !apply->isEnabled() && presets && rates);
            QCOMPARE(presets->property("count").toInt(), 4);
            QCOMPARE(rates->property("count").toInt(), 5);
            QQuickItem *hd = nullptr;
            QQuickItem *game = nullptr;
            QVERIFY(QMetaObject::invokeMethod(presets, "itemAt", Q_RETURN_ARG(QQuickItem *, hd), Q_ARG(int, 1)));
            QVERIFY(QMetaObject::invokeMethod(rates, "itemAt", Q_RETURN_ARG(QQuickItem *, game), Q_ARG(int, 1)));
            QVERIFY(hd && hd->objectName() == "qualityPreset1" && hd->isEnabled());
            QVERIFY(game && game->objectName() == "qualityFps120" && !game->isEnabled());
            click(hd);
            QTRY_VERIFY(apply->isEnabled());
            QCOMPARE(menu->property("fps").toInt(), 30);
            QCOMPARE(game->isEnabled(), legacy == 0);
            QCOMPARE(viewer.details().qualityIndex, 0);
            if (!legacy) {
                QTRY_VERIFY(game->width() > 0 && game->height() > 0);
                click(game);
                QCOMPARE(menu->property("fps").toInt(), 120);
                QCOMPARE(menu->property("preset").toInt(), int(VideoPresetId::HD));
                QCOMPARE(host.videoQuality().fps, 30);
                {
                    QScopedValueRollback<bool> reject(test::TestPeer::rejectHighFps, true);
                    click(apply);
                    QTRY_VERIFY(viewer.details().qualityRejected);
                    QCOMPARE(host.videoQuality().fps, 30);
                    QCOMPARE(viewer.details().qualityIndex, 0);
                    QTRY_VERIFY(!menu->property("visible").toBool());
                }
                click(quality);
                QTRY_VERIFY(menu->property("opened").toBool());
                QCOMPARE(menu->property("fps").toInt(), 30);
                QCOMPARE(menu->property("preset").toInt(), int(VideoPresetId::DataSaver));
                // The presentation snapshot is refreshed by the acknowledgement.
                QVERIFY(QMetaObject::invokeMethod(presets, "itemAt", Q_RETURN_ARG(QQuickItem *, hd), Q_ARG(int, 1)));
                QVERIFY(QMetaObject::invokeMethod(rates, "itemAt", Q_RETURN_ARG(QQuickItem *, game), Q_ARG(int, 1)));
                QVERIFY(hd && game);
                click(hd);
                QTRY_VERIFY(game->isEnabled() && game->isVisible() && game->window() == window);
                click(game);
                QSignalSpy triggered(apply, SIGNAL(clicked()));
                click(apply);
                QCOMPARE(triggered.count(), 1);
                QTRY_COMPARE(viewer.details().qualityIndex, GameTier);
                QCOMPARE(host.videoQuality().fps, 120);
                QCOMPARE(host.videoQuality().maxBitrate, 16'000'000);
                QVERIFY(presentation.sessionInfo().value("qualityLabel").toString().contains("120 FPS"));
                click(quality);
                QTRY_VERIFY(menu->property("opened").toBool());
                QQuickItem *saver = nullptr;
                QVERIFY(QMetaObject::invokeMethod(presets, "itemAt", Q_RETURN_ARG(QQuickItem *, saver), Q_ARG(int, 0)));
                QVERIFY(saver);
                click(saver);
                QCOMPARE(menu->property("fps").toInt(), 120);
                QVERIFY(!apply->isEnabled());
                QVERIFY(!presentation.requestVideoTarget(int(VideoPresetId::DataSaver), 120));
                QCOMPARE(viewer.details().qualityIndex, GameTier);
            } else {
                QVERIFY(!viewer.requestQuality(GameTier));
                QVERIFY(!presentation.requestVideoTarget(int(VideoPresetId::HD), 120));
            }
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!menu->property("visible").toBool());
            QVERIFY(presentation.requestVideoTarget(int(VideoPresetId::HD), 60));
            QVERIFY(!presentation.requestVideoTarget(int(VideoPresetId::HD), 30));
            QTRY_COMPARE(viewer.details().qualityIndex, 2);
            QCOMPARE(host.videoQuality().fps, 60);
            viewer.disconnectPeer();
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(!viewer.details().gameSupported);
            QTRY_COMPARE(presets->property("count").toInt(), 0);
        }
    }

    void keyboardNeedsFocusAndReleasesOnExit()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QList<InputEvent> events;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
        host.setVideoFactory(test::TestPeer::factory);
        viewer.setVideoFactory(test::TestPeer::factory);
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::blue);
            return frame;
        });
        // The software renderer can generate hover moves on each preview update.
        // Check the reliable stream independently, as in mouseForwarding().
        int moves = 0;
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) {
            if (event.type == InputEvent::Move)
                ++moves;
            else
                events.append(event);
        }));
        host.grantControl(true);
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                     {"monospaceFamily", "Monospace"}});
        engine.load(QUrl("qrc:/viewer/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *mainWindow = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(mainWindow);
        auto *window = mainWindow->findChild<QQuickWindow *>("sessionWindow");
        QVERIFY(window);
        auto *preview = window->findChild<PreviewItem *>();
        auto *toggle = window->findChild<QQuickItem *>("forwardKeyboard");
        QVERIFY(preview && toggle);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        window->requestActivate();
        QTRY_VERIFY(window->isActive() && toggle->isEnabled());
        QVERIFY(!preview->keyboardSession());
        QTest::keyClick(window, Qt::Key_A);
        const auto click = [window](QQuickItem *item) {
            QTest::mouseClick(window, Qt::LeftButton, {}, item->mapToScene(item->boundingRect().center()).toPoint());
        };
        auto *mouse = window->findChild<QQuickItem *>("forwardMouse");
        QVERIFY(mouse);
        click(toggle);
        QTRY_COMPARE(preview->keyboardSession(), &presentation);
        click(mouse);
        QTRY_COMPARE(preview->mouseSession(), &presentation);
        QCOMPARE(preview->keyboardSession(), &presentation);
        auto *infoButton = window->findChild<QQuickItem *>("sessionInfoButton");
        auto *panel = window->findChild<QObject *>("sessionInfoPanel");
        QVERIFY(infoButton && panel);
        QTest::keyPress(window, Qt::Key_A);
        QTRY_COMPARE(events.size(), 1);
        click(infoButton);
        QTRY_VERIFY(panel->property("visible").toBool());
        QVERIFY(preview->keyboardSession() && preview->mouseSession());
        QVERIFY(toggle->property("checked").toBool() && mouse->property("checked").toBool());
        QTest::keyRelease(window, Qt::Key_A);
        QTest::keyClick(window, Qt::Key_C);
        QTRY_COMPARE(events.size(), 4);
        const QList<InputEvent> keys{{InputEvent::KeyDown, 65}, {InputEvent::KeyUp, 65},
                                     {InputEvent::KeyDown, 67}, {InputEvent::KeyUp, 67}};
        QVERIFY(events == keys);
        const auto frameSize = QSizeF(preview->frameSize()).scaled(preview->size(), Qt::KeepAspectRatio);
        QRectF picture(QPointF(), frameSize);
        picture.moveCenter(preview->mapToScene(preview->boundingRect().center()));
        const auto panelLeft = panel->property("x").toReal();
        const auto visibleRight = qMin(panelLeft, picture.right());
        QVERIFY2(visibleRight > picture.left() + 2, "No exposed video beside the session information panel");
        const QPoint point(qRound((picture.left() + visibleRight) / 2), qRound(picture.center().y()));
        events.clear();
        QTest::mouseClick(window, Qt::LeftButton, {}, point);
        QTRY_VERIFY(std::count_if(events.cbegin(), events.cend(), [](const InputEvent &event) {
            return event.type == InputEvent::ButtonUp;
        }) == 1);
        QCOMPARE(events.size(), 2);
        QCOMPARE(events.first().type, InputEvent::ButtonDown);
        QCOMPARE(events.last().type, InputEvent::ButtonUp);
        QVERIFY(panel->property("visible").toBool());
        auto *closeInfo = panel->findChild<QQuickItem *>("closeSessionInfo");
        QVERIFY(closeInfo);
        events.clear();
        click(closeInfo);
        QTRY_VERIFY(!panel->property("visible").toBool());
        QVERIFY(toggle->property("checked").toBool() && mouse->property("checked").toBool());
        QTRY_VERIFY(preview->keyboardSession() && preview->mouseSession());
        QTest::keyClick(window, Qt::Key_B);
        QTRY_COMPARE(events.size(), 2);
        QCOMPARE(events.last().type, InputEvent::KeyUp);
        QCOMPARE(events.last().value, 66);
        click(infoButton);
        QTRY_VERIFY(panel->property("visible").toBool());
        mainWindow->requestActivate();
        QTRY_VERIFY(!window->isActive());
        QVERIFY(QMetaObject::invokeMethod(panel, "close"));
        window->requestActivate();
        QTRY_VERIFY(toggle->isEnabled() && !panel->property("visible").toBool());
        QVERIFY(!toggle->property("checked").toBool() && !mouse->property("checked").toBool());
        click(toggle);
        click(mouse);
        QTRY_VERIFY(preview->keyboardSession() && preview->mouseSession());
        auto *quality = window->findChild<QQuickItem *>("qualityButton");
        auto *menu = window->findChild<QObject *>("qualityMenu");
        QVERIFY(quality && menu && quality->isEnabled());
        click(quality);
        QTRY_VERIFY(menu->property("visible").toBool());
        QVERIFY(mouse->property("checked").toBool());
        QVERIFY(toggle->property("checked").toBool());
        QVERIFY(!preview->keyboardSession() && !preview->mouseSession());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_VERIFY(preview->hasActiveFocus() && preview->keyboardSession() && preview->mouseSession());
        click(quality);
        QTRY_VERIFY(menu->property("visible").toBool());
        auto *presets = menu->findChild<QObject *>("qualityPresets");
        auto *apply = menu->findChild<QQuickItem *>("qualityApply");
        QVERIFY(presets && apply);
        QQuickItem *standard = nullptr;
        QVERIFY(QMetaObject::invokeMethod(presets, "itemAt", Q_RETURN_ARG(QQuickItem *, standard), Q_ARG(int, 1)));
        QVERIFY(standard && standard->objectName() == "qualityPreset1");
        QTRY_VERIFY(standard->isVisible() && standard->width() > 0);
        click(standard);
        QTRY_VERIFY(apply->isEnabled());
        click(apply);
        QTRY_COMPARE(presentation.sessionInfo().value("qualityIndex").toInt(), 1);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_VERIFY(preview->keyboardSession() && preview->mouseSession());
        QCOMPARE(host.videoQuality().limit.width, 1920);
        QCOMPARE(host.videoQuality().limit.height, 1080);
        QCOMPARE(preview->frameSize(), QSize(320, 180));
        QVERIFY(toggle->property("checked").toBool() && mouse->property("checked").toBool());
        events.clear();
        QTRY_COMPARE(preview->keyboardSession(), &presentation);
        QTRY_COMPARE(preview->mouseSession(), &presentation);
        moves = 0;
        QTest::keyClick(window, Qt::Key_Semicolon);
        QTRY_COMPARE(events.size(), 2);
        qInfo() << "Post-quality keyboard events:" << events.size() << "mouse moves:" << moves;
        QCOMPARE(events.first(), (InputEvent{InputEvent::KeyDown, 0xba}));
        QCOMPARE(events.last(), (InputEvent{InputEvent::KeyUp, 0xba}));
        QTest::mouseClick(window, Qt::LeftButton, {}, point);
        QTRY_COMPARE(events.size(), 4);
        QCOMPARE(events.at(2).type, InputEvent::ButtonDown);
        QCOMPARE(events.at(3).type, InputEvent::ButtonUp);
        events.clear();
        QTest::keyPress(window, Qt::Key_Shift);
        QTest::keyPress(window, Qt::Key_W);
        QTRY_COMPARE(events.size(), 2);
        click(toggle);
        QTRY_VERIFY(!preview->keyboardSession());
        QTRY_COMPARE(events.size(), 3);
        QCOMPARE(events.last().type, InputEvent::ReleaseAll);
        QTest::keyRelease(window, Qt::Key_W);
        QTest::keyRelease(window, Qt::Key_Shift);
        events.clear();
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QTRY_COMPARE(preview->keyboardSession(), &presentation);
        QTest::keyClick(window, Qt::Key_Left);
        QTest::keyPress(window, Qt::Key_W);
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_W, {}, QString{}, true);
        QCoreApplication::sendEvent(window, &repeat);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(events.size(), 4);
        const QList<InputEvent> expected{{InputEvent::KeyDown, 37}, {InputEvent::KeyUp, 37},
                                        {InputEvent::KeyDown, 87}, {InputEvent::ReleaseAll}};
        QVERIFY(events == expected);
        QVERIFY(!preview->keyboardSession());
        QVERIFY(!preview->mouseSession());
        QTest::keyRelease(window, Qt::Key_W);
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QTRY_COMPARE(preview->keyboardSession(), &presentation);
        QTest::keyPress(window, Qt::Key_Shift);
        QTRY_COMPARE(events.size(), 5);
        QCOMPARE(events.last().value, 16);
        mainWindow->requestActivate();
        QTRY_VERIFY(!window->isActive());
        QTRY_COMPARE(events.size(), 6);
        QCOMPARE(events.last().type, InputEvent::ReleaseAll);
        QTest::keyRelease(mainWindow, Qt::Key_Shift);
        window->requestActivate();
        QTRY_VERIFY(toggle->isEnabled());
        QVERIFY(!toggle->property("checked").toBool());
        QVERIFY(QMetaObject::invokeMethod(toggle, "click"));
        QTRY_COMPARE(preview->keyboardSession(), &presentation);
        QTest::keyPress(window, Qt::Key_A);
        QTRY_COMPARE(events.size(), 7);
        host.setControlAllowed(false);
        QTRY_VERIFY(!viewer.keyboardAllowed() && !preview->keyboardSession());
        QTest::keyRelease(window, Qt::Key_A);
        QCOMPARE(events.size(), 8);
        QCOMPARE(events.last().type, InputEvent::ReleaseAll);
        QCOMPARE(viewer.state(), Session::Connected);
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void testPictureReflectsAuthorizedMouse()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(host);
        host.setVideoFactory(test::TestPeer::factory);
        viewer.setVideoFactory(test::TestPeer::factory);
        QString description;
        PreviewSource source(host, PreviewSource::forHost(host, true, description));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                     {"monospaceFamily", "Monospace"},
                                     {"previewDescription", description}});
        engine.load(QUrl("qrc:/host/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = engine.rootObjects().first();
        auto *button = window->findChild<QQuickItem *>("inputReleaseButton");
        auto *details = window->findChild<QQuickItem *>("inputReleaseReport");
        QVERIFY(button && details);
        QVERIFY(!button->isVisible());
        const auto marker = [&] { return viewer.previewFrame().pixelColor(640, 180); };
        for (int attempt = 0; attempt < 2; ++attempt) {
            host.grantControl(attempt == 1);
            QTRY_VERIFY(!button->isVisible());
            QVERIFY2(host.startListening(0), qPrintable(host.status()));
            viewer.connectTo(host.deviceId(), host.temporaryPassword());
            QTRY_VERIFY(viewer.hasPreviewFrame());
            QCOMPARE(QString::fromStdString(viewer.details().captureMethod), QStringLiteral("test"));
            const auto background = marker();
            QVERIFY(viewer.sendInput({InputEvent::Move, 0, 32768, 16384}));
            QTRY_COMPARE(marker(), QColor(Qt::cyan));
            if (attempt == 1) {
                auto *hostWindow = qobject_cast<QQuickWindow *>(window);
                QVERIFY(hostWindow);
                // Hold each state longer than the session's two-second heartbeat deadline.
                for (const auto state : {QWindow::Minimized, QWindow::Maximized, QWindow::Windowed}) {
                    hostWindow->setVisibility(state);
                    QTRY_COMPARE(hostWindow->visibility(), state);
                    QTest::qWait(2300);
                    QVERIFY2(host.state() == Session::Connected, qPrintable(host.status()));
                    QVERIFY2(viewer.state() == Session::Connected, qPrintable(viewer.status()));
                    QVERIFY(viewer.sendInput({InputEvent::Move, 0, 0, 0}));
                    QTRY_COMPARE(marker(), background);
                    QVERIFY(viewer.sendInput({InputEvent::Move, 0, 32768, 16384}));
                    QTRY_COMPARE(marker(), QColor(Qt::cyan));
                }
            }
            QVERIFY(viewer.sendInput({InputEvent::ButtonDown, 1, 32768, 16384}));
            QTRY_COMPARE(marker(), QColor(Qt::yellow));
            if (attempt == 1) {
                const auto indicator = [&] { return viewer.previewFrame().pixelColor(80, 196); };
                const auto original = indicator();
                QVERIFY(viewer.sendInput({InputEvent::KeyDown, 87}));
                QTRY_COMPARE(indicator(), QColor(Qt::green));
                QVERIFY(viewer.sendInput({InputEvent::KeyUp, 87}));
                QTRY_COMPARE(indicator(), original);
            }
            host.setControlAllowed(false);
            QTRY_COMPARE(marker(), background);
            QTRY_VERIFY(button->isVisible());
            QVERIFY(QMetaObject::invokeMethod(button, "click"));
            QTRY_VERIFY(details->isVisible());
            QVERIFY(details->property("readOnly").toBool());
            const auto text = details->property("text").toString();
            QCOMPARE(text, host.inputReleaseReport());
            const auto report = QJsonDocument::fromJson(text.toUtf8()).object();
            QCOMPARE(report.value("trigger").toString(), "control_revoked");
            QVERIFY(!text.contains(host.temporaryPassword()));
            QVERIFY(!text.contains(host.localId()));
            QVERIFY(!text.contains(host.endpoint()));
            QTest::keyClick(qobject_cast<QQuickWindow *>(window), Qt::Key_Escape);
            QTRY_VERIFY(!details->isVisible());
            host.stopListening();
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QCOMPARE(host.inputReleaseReport(), text);
        }
    }

    void sessionWindowLifecycle()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        SessionPresentation presentation(viewer);
#ifdef MINIREMOTE_WEBRTC_VIDEO
        host.setVideoFactory(nativeVideoFactory);
        viewer.setVideoFactory(nativeVideoFactory);
#endif
        bool blue = false;
        PreviewSource source(host, [&] {
            QImage picture(640, 360, QImage::Format_RGB32);
            picture.fill(blue ? Qt::blue : Qt::red);
            return picture;
        });
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"presentation", QVariant::fromValue(&presentation)},
                                     {"monospaceFamily", "Monospace"}});
        engine.load(QUrl("qrc:/viewer/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *mainWindow = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(mainWindow && mainWindow->isVisible());
        auto *fingerprint = mainWindow->findChild<QQuickItem *>("viewerFingerprint");
        QVERIFY(fingerprint && fingerprint->property("readOnly").toBool());
        QCOMPARE(fingerprint->property("text").toString(), viewer.localId());
        auto *sessionWindow = mainWindow->findChild<QQuickWindow *>("sessionWindow");
        QVERIFY(sessionWindow && !sessionWindow->isVisible());
        QVERIFY(!sessionWindow->transientParent());
        auto *preview = sessionWindow->findChild<PreviewItem *>();
        QVERIFY(preview && preview->frame().isNull());
        auto *device = mainWindow->findChild<QQuickItem *>("deviceIdField");
        auto *password = mainWindow->findChild<QQuickItem *>("passwordField");
        auto *request = mainWindow->findChild<QQuickItem *>("connectButton");
        auto *stop = sessionWindow->findChild<QQuickItem *>("endSessionButton");
        auto *infoButton = sessionWindow->findChild<QQuickItem *>("sessionInfoButton");
        auto *infoPanel = sessionWindow->findChild<QObject *>("sessionInfoPanel");
        QVERIFY(infoButton && infoPanel);
        auto *controlStatus = sessionWindow->findChild<QQuickItem *>("controlStatus");
        QVERIFY(controlStatus);
        auto *historyButton = mainWindow->findChild<QQuickItem *>("firstSwapHistoryButton");
        auto *history = mainWindow->findChild<QObject *>("firstSwapHistory");
        QVERIFY(history && historyButton && !historyButton->isEnabled());
        auto *details = mainWindow->findChild<QQuickItem *>("firstSwapReport");
        QVERIFY(details);
        auto report = [details] {
            return QJsonDocument::fromJson(details->property("text").toString().toUtf8()).object();
        };
        QVERIFY(device && password && request && stop);
        QVERIFY(device->setProperty("text", host.deviceId()));
        QSignalSpy visibility(sessionWindow, &QWindow::visibleChanged);
        auto wrong = host.temporaryPassword();
        QVERIFY(!wrong.isEmpty());
        wrong[0] = wrong[0] == u'A' ? u'B' : u'A';
        QSignalSpy firstSwaps(preview, &PreviewItem::firstSwapChanged);
        QVERIFY(password->setProperty("text", wrong));
        QVERIFY(QMetaObject::invokeMethod(request, "click"));
        QCOMPARE(viewer.state(), Session::Verifying);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        auto *connectionStatus = mainWindow->findChild<QQuickItem *>("connectionStatus");
        QVERIFY(connectionStatus && connectionStatus->isVisible());
        QTRY_VERIFY(connectionStatus->property("text").toString().contains("验证码错误"));
        QVERIFY(visibility.isEmpty());
        QVERIFY(presentation.sessionInfo().isEmpty());
        QVERIFY(presentation.liveStats().isEmpty());
        QVERIFY(firstSwaps.isEmpty());
        QCOMPARE(preview->clickToFirstSwapMs(), -1);
        QVERIFY(historyButton->isEnabled());
        QCOMPARE(report().value("no_frame_count").toInt(), 1);
        QVERIFY(report().value("p95_ms").isNull());
        QJsonArray expected{QJsonValue::Null};
        for (int attempt = 0; attempt < 4; ++attempt) {
            blue = attempt == 1;
            const bool grant = blue && host.controlSupported();
            if (grant) {
                host.stopListening();
                host.setControlAllowed(true);
                QVERIFY(host.startListening(0));
            }
            QVERIFY(password->setProperty("text", host.temporaryPassword()));
            QVERIFY(request->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(request, "click"));
            QVERIFY(password->property("text").toString().isEmpty());
            QTRY_VERIFY_WITH_TIMEOUT(sessionWindow->isVisible(), 5000);
            QTRY_VERIFY(sessionWindow->visibility() != QWindow::Minimized);
            QCOMPARE(viewer.state(), Session::Connected);
            QVERIFY(mainWindow->isVisible());
            QTRY_VERIFY_WITH_TIMEOUT(!preview->frame().isNull(), 15000);
            QCOMPARE(viewer.controlAllowed(), grant);
            if (grant) {
                QCOMPARE(controlStatus->property("text").toString(), QStringLiteral("控制通道已授权"));
                host.setControlAllowed(false);
                QTRY_VERIFY(!viewer.controlAllowed());
                QCOMPARE(viewer.state(), Session::Connected);
            }
            QCOMPARE(controlStatus->property("text").toString(), QStringLiteral("只读预览"));
            QCOMPARE(preview->frameSize(), QSize(640, 360));
            const auto color = preview->frame().pixelColor(50, 50);
            QVERIFY((blue ? color.blue() : color.red()) > 200);
            QTRY_VERIFY(sessionWindow->isExposed());
            QTRY_VERIFY(preview->clickToFirstSwapMs() >= 0);
            const auto firstSwap = preview->clickToFirstSwapMs();
            expected.append(firstSwap);
            QCOMPARE(report().value("click_to_first_swap_ms").toArray(), expected);
            QCOMPARE(firstSwaps.count(), 1);
            QTRY_VERIFY(sessionWindow->title().contains(QString::number(firstSwap) + " ms"));
            // At 150% this fits the Windows runner's 749 px client height and leaves bars around 16:9 video.
            constexpr QSize windowSize(640, 480);
            sessionWindow->resize(windowSize);
            QTRY_COMPARE(sessionWindow->size(), windowSize);
            QTRY_COMPARE(preview->width(), qreal(windowSize.width()));
            QTRY_VERIFY(preview->height() > 400);
            QSignalSpy swaps(sessionWindow, &QQuickWindow::frameSwapped);
            sessionWindow->update();
            QTRY_VERIFY(!swaps.isEmpty());
            const auto rendered = sessionWindow->grabWindow();
            QVERIFY(!rendered.isNull());
            QCOMPARE(rendered.size(), sessionWindow->size() * sessionWindow->devicePixelRatio());
            // The window includes the toolbar. Sample both bars in the preview's scene coordinates.
            const auto dpr = sessionWindow->devicePixelRatio();
            const auto area = preview->mapRectToScene(preview->boundingRect());
            const auto center = rendered.pixelColor(rendered.rect().center());
            QVERIFY((blue ? center.blue() : center.red()) > 200);
            const int x = rendered.width() / 2;
            const int topY = qRound(area.top() * dpr) + 10;
            const int bottomY = qRound(area.bottom() * dpr) - 10;
            QVERIFY(rendered.valid(x, topY) && rendered.valid(x, bottomY));
            for (const int y : {bottomY, topY}) {
                const auto pixel = rendered.pixelColor(x, y);
                const auto details = QStringLiteral("attempt=%1 dpr=%2 image=%3x%4 previewY=%5 height=%6 pixel(%7,%8)=%9")
                                         .arg(attempt).arg(dpr).arg(rendered.width()).arg(rendered.height())
                                         .arg(area.top()).arg(area.height()).arg(x).arg(y).arg(pixel.name());
                QVERIFY2(pixel.red() < 50 && pixel.green() < 50 && pixel.blue() < 50, qPrintable(details));
            }
            QCOMPARE(preview->clickToFirstSwapMs(), firstSwap);
            QCOMPARE(firstSwaps.count(), 1);
            if (attempt == 0) {
                QVERIFY(QMetaObject::invokeMethod(infoButton, "click"));
                QTRY_VERIFY(infoPanel->property("visible").toBool());
                const auto info = presentation.sessionInfo();
                QCOMPARE(info.value("viewerIp").toString(), QStringLiteral("127.0.0.1"));
                QCOMPARE(info.value("hostIp").toString(), QStringLiteral("127.0.0.1"));
                QCOMPARE(info.value("hostVersion").toString(), QCoreApplication::applicationVersion());
                QCOMPARE(info.value("viewerVersion").toString(), QCoreApplication::applicationVersion());
                QCOMPARE(info.value("hostSystem").toString(), QSysInfo::prettyProductName());
                QVERIFY(SessionPresentation(host).sessionInfo().isEmpty());
                QTRY_VERIFY(presentation.liveStats().value("fps").toDouble() > 0);
                QTRY_VERIFY(infoPanel->property("presentationFps").toDouble() > 0);
                QTRY_VERIFY(infoPanel->property("swapDelayMs").toDouble() >= 0);
                QCOMPARE(infoPanel->property("frameSize").toSize(), QSize(640, 360));
                auto *quality = sessionWindow->findChild<QQuickItem *>("qualityButton");
                QVERIFY(quality);
#ifdef MINIREMOTE_WEBRTC_VIDEO
                QVERIFY(quality->isVisible());
                QTRY_COMPARE(infoPanel->property("channel").toString(), QStringLiteral("UDP + 本机回环"));
#else
                QVERIFY(!quality->isVisible());
                QVERIFY(!viewer.requestQuality(1));
                QVERIFY(presentation.liveStats().contains("frameMs"));
                QVERIFY(presentation.liveStats().contains("rttMs"));
                QVERIFY(presentation.liveStats().value("downMbps").toDouble() > 0);
                QVERIFY(!presentation.liveStats().contains("lossPercent"));
                QCOMPARE(infoPanel->property("channel").toString(), QStringLiteral("TCP + 本机回环"));
#endif
                QVERIFY(infoPanel->property("height").toReal() < sessionWindow->height());
            }
            if (attempt == 0)
                QVERIFY(sessionWindow->close());
            else if (attempt == 1)
                QVERIFY(QMetaObject::invokeMethod(stop, "click"));
            else if (attempt == 2) {
                sessionWindow->showMinimized();
                QTRY_COMPARE(sessionWindow->visibility(), QWindow::Minimized);
                // The presentation uses the same notifier for state and other details.
                emit presentation.changed();
                QCOMPARE(sessionWindow->visibility(), QWindow::Minimized);
                QVERIFY(QMetaObject::invokeMethod(request, "click"));
            } else
                host.stopListening();
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(!sessionWindow->isVisible());
            QTRY_VERIFY(!infoPanel->property("visible").toBool());
            QVERIFY(presentation.sessionInfo().isEmpty());
            QCOMPARE(infoPanel->property("channel").toString(), QStringLiteral("—"));
            QVERIFY(presentation.liveStats().isEmpty());
            QCOMPARE(infoPanel->property("swapDelayMs").toDouble(), -1.0);
            QVERIFY(preview->frame().isNull());
            QCOMPARE(preview->clickToFirstSwapMs(), -1);
            QCOMPARE(firstSwaps.count(), 2);
            firstSwaps.clear();
            QVERIFY(!sessionWindow->title().contains(" ms"));
            QVERIFY(mainWindow->isVisible());
            QVERIFY(password->isEnabled());
            QCOMPARE(report().value("click_to_first_swap_ms").toArray(), expected);
        }
        QVERIFY(QMetaObject::invokeMethod(historyButton, "click"));
        QTRY_VERIFY(history->property("visible").toBool());
        auto *clear = mainWindow->findChild<QQuickItem *>("clearFirstSwapHistory");
        QVERIFY(clear && clear->isVisible());
        QVERIFY(QMetaObject::invokeMethod(clear, "click"));
        QTRY_VERIFY(!history->property("visible").toBool());
        QVERIFY(!historyButton->isEnabled());
        QVERIFY(report().value("click_to_first_swap_ms").toArray().isEmpty());

        for (double elapsed : {4500., 10., 0., 20., 100., -1., 6., 11., 40., 7., 1.})
            QVERIFY(QMetaObject::invokeMethod(history, "record", Q_ARG(double, elapsed)));
        const auto recent = report();
        QCOMPARE(recent.size(), 4);
        const QJsonArray samples{10, 0, 20, 100, QJsonValue::Null, 6, 11, 40, 7, 1};
        QCOMPARE(recent.value("click_to_first_swap_ms").toArray(), samples);
        QCOMPARE(recent.value("no_frame_count").toInt(), 1);
        QCOMPARE(recent.value("p50_ms").toInt(), 10);
        QCOMPARE(recent.value("p95_ms").toInt(), 100);
    }
};

QTEST_MAIN(ViewerTest)
#include "M1ViewerTest.moc"
