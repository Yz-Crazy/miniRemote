#include "media/PreviewSource.h"
#include "media/LatestCapture.h"
#include "rtc/VideoMetrics.h"
#include "session/Session.h"
#include "M1AudioTone.h"
#include "TestPeer.h"

#ifdef MINIREMOTE_WEBRTC_VIDEO
#include "M1H264Sample.h"
#include "media/HevcProbeFrame.h"
#include "media/HevcUnit.h"
#include "webrtc-m0/HardwareH264.h"
#include "webrtc-m0/VideoBridge.h"
#endif

#ifdef Q_OS_MACOS
#include "apple/media/SystemAudio.h"
#endif

#include <QJsonDocument>
#include <QLibrary>
#include <QScopedValueRollback>
#include <QTemporaryDir>
#include <QThread>
#include <QWebSocket>
#include <QtTest>
#include <atomic>
#include <thread>
#include <utility>

using namespace remote;
using remote::test::TestPeer;

class VideoTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
#ifdef Q_OS_WIN
        QVERIFY(QSslSocket::setActiveBackend("openssl"));
#endif
    }

    void videoFrameRetainsPixelsAndChecksStride()
    {
        QImage pixels(3, 2, QImage::Format_RGB888);
        pixels.fill(Qt::red);
        pixels.setPixelColor(2, 1, Qt::blue);
        auto original = PreviewFrame{pixels, {}}.videoFrame();
        pixels.fill(Qt::green);
        auto frame = original;
        original = {};
        QVERIFY(frame.isValid() && frame.copyArgb32 && !frame.getNativeResource);
        std::array<std::uint8_t, 32> bytes{};
        QVERIFY(!frame.copyArgb32(frame.context, bytes, 0));
        QVERIFY(!frame.copyArgb32(frame.context, bytes, 11));
        QVERIFY(!frame.copyArgb32(frame.context, bytes, std::size_t(-1)));
        QVERIFY(!frame.copyArgb32(frame.context, std::span(bytes).first(31), 16));
        QVERIFY(frame.copyArgb32(frame.context, bytes, 16));
        QImage result(bytes.data(), 3, 2, 16, QImage::Format_ARGB32);
        QCOMPARE(result.pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(result.pixelColor(2, 1), QColor(Qt::blue));
        QCOMPARE(bytes[12], 0);
        QCOMPARE(bytes[31], 0);
    }

    void inputPacketValidation()
    {
        Transcript session;
        session.session = randomBytes(IdBytes);
        session.attempt = randomBytes(IdBytes);
        InputStream sender;
        InputStream receiver;
        const auto key = sender.encode(session, {InputEvent::KeyDown, 65});
        const auto first = sender.encode(session, {InputEvent::Move, 0, 12, 13});
        const auto last = sender.encode(session, {InputEvent::Move, 0, 14, 15});
        QCOMPARE(key.bytes.size(), InputPacket::Size);
        QVERIFY(!key.motion && first.motion && last.motion);
        QVERIFY(!receiver.decode({}, key));
        auto other = session;
        other.attempt = randomBytes(IdBytes);
        QVERIFY(!receiver.decode(other, key));
        other = session;
        other.session = randomBytes(IdBytes);
        QVERIFY(!receiver.decode(other, key));
        QVERIFY(!receiver.decode(session, {true, key.bytes}));
        QVERIFY(!receiver.decode(session, {false, first.bytes}));
        QVERIFY(!receiver.decode(session, {false, key.bytes.chopped(1)}));
        QVERIFY(!receiver.decode(session, {false, key.bytes + "x"}));
        for (const int index : {2 * IdBytes, 2 * IdBytes + 1, InputPacket::Size - 1}) {
            auto invalid = key;
            invalid.bytes[index] = char(0xff);
            QVERIFY(!receiver.decode(session, invalid));
        }
        QVERIFY(receiver.decode(session, last));
        QVERIFY(!receiver.decode(session, first));
        QVERIFY(!receiver.decode(session, last));
        QVERIFY(receiver.decode(session, key));
        QVERIFY(!receiver.decode(session, key));
        const auto lateMove = sender.encode(session, {InputEvent::Move, 0, 16, 17});
        QVERIFY(receiver.decode(session, sender.encode(session, {InputEvent::ButtonDown, 1, 18, 19})));
        QVERIFY(!receiver.decode(session, lateMove));
        const auto beforeRelease = sender.encode(session, {InputEvent::Move, 0, 20, 21});
        QVERIFY(receiver.decode(session, sender.encode(session, {InputEvent::ReleaseAll})));
        QVERIFY(!receiver.decode(session, beforeRelease));
        QVERIFY(sender.encode(session, {InputEvent::KeyDown, 0}).bytes.isEmpty());
        QVERIFY(sender.encode(session, {InputEvent::ButtonUp, 6}).bytes.isEmpty());
        QVERIFY(sender.encode(session, {InputEvent::Wheel, 0}).bytes.isEmpty());
    }

    void desktopMouseTracksOnlyAcceptedButtons()
    {
        QList<InputEvent> positioned;
        QList<int> released;
        QList<unsigned> masks;
        DesktopMouse mouse([&](const InputEvent &event, bool position, unsigned held) {
            masks.append(held);
            if (position) {
                positioned.append(event);
                return event.value != 4;
            }
            released.append(event.value);
            return event.type == InputEvent::ButtonUp && released.size() > 1;
        });
        QVERIFY(mouse.receive({InputEvent::KeyDown, 65}));
        QVERIFY(mouse.receive({InputEvent::KeyUp, 65}));
        QVERIFY(mouse.receive({InputEvent::ButtonUp, 1}));
        QVERIFY(!mouse.receive({InputEvent::ButtonDown, 6}));
        QVERIFY(positioned.isEmpty());
        const InputEvent down{InputEvent::ButtonDown, 1, 0, 65535};
        const InputEvent move{InputEvent::Move, 0, 32768, 0};
        const InputEvent wheel{InputEvent::Wheel, -120, 65535, 32768};
        const InputEvent up{InputEvent::ButtonUp, 1, 123, 456};
        QVERIFY(mouse.receive(down));
        QVERIFY(mouse.receive(down));
        QVERIFY(mouse.receive(move));
        QVERIFY(mouse.receive(wheel));
        QVERIFY(mouse.receive(up));
        QVERIFY(mouse.receive(up));
        QVERIFY(positioned == QList<InputEvent>({down, move, wheel, up}));
        QVERIFY(!mouse.hasHeldButtons());
        QVERIFY(mouse.receive({InputEvent::ButtonDown, 2}));
        QVERIFY(mouse.receive({InputEvent::ButtonDown, 5}));
        QVERIFY(!mouse.receive({InputEvent::ButtonDown, 4}));
        QVERIFY(mouse.hasHeldButtons());
        QVERIFY(mouse.receive({InputEvent::ReleaseAll}));
        QVERIFY(mouse.release());
        QVERIFY(!mouse.hasHeldButtons());
        QCOMPARE(released, QList<int>({5, 5, 2}));
        QCOMPARE(masks, QList<unsigned>({0, 1, 1, 1, 0, 2, 18, 18, 18, 2}));
    }

    void desktopMouseRetainsFailedReleases()
    {
        int retries = 0;
        bool blocked = true;
        {
            DesktopMouse mouse([&](const InputEvent &event, bool position, unsigned) {
                if (!position)
                    ++retries;
                return event.type == InputEvent::ButtonDown || !blocked;
            });
            QVERIFY(mouse.receive({InputEvent::ButtonDown, 3}));
            QVERIFY(!mouse.receive({InputEvent::ButtonUp, 3}));
            QVERIFY(!mouse.release());
            QCOMPARE(retries, 3);
            QVERIFY(mouse.hasHeldButtons());
            blocked = false;
        }
        QCOMPARE(retries, 4);
    }

    void desktopKeyboardTracksOnlyAcceptedKeys()
    {
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_W), 87);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Shift), 16);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Left), 37);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Escape), 0);
        QList<int> sent;
        bool blocked = true;
        {
            DesktopKeyboard keyboard([&](qint16 key, bool down) {
                sent.append(down ? key : -key);
                return key != 65 && (down || key != 87 || !blocked);
            });
            QVERIFY(!keyboard.receive({InputEvent::KeyDown, 27}));
            QVERIFY(!keyboard.receive({InputEvent::KeyDown, 0x5b}));
            QVERIFY(keyboard.receive({InputEvent::KeyUp, 87}));
            QVERIFY(sent.isEmpty());
            QVERIFY(keyboard.receive({InputEvent::KeyDown, 16}));
            QVERIFY(keyboard.receive({InputEvent::KeyDown, 87}));
            QVERIFY(keyboard.receive({InputEvent::KeyDown, 87}));
            QVERIFY(!keyboard.receive({InputEvent::KeyDown, 65}));
            QVERIFY(!keyboard.receive({InputEvent::ReleaseAll}));
            QCOMPARE(sent, QList<int>({16, 87, 65, -87, -87, -87, -16}));
            QVERIFY(keyboard.hasHeldKeys());
            blocked = false;
        }
        QCOMPARE(sent, QList<int>({16, 87, 65, -87, -87, -87, -16, -87}));
    }

    void desktopKeyboardMapsWindowsPunctuation()
    {
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Semicolon), 0xba);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Plus), 0xbb);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Comma), 0xbc);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Minus), 0xbd);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Period), 0xbe);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Slash), 0xbf);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_QuoteLeft), 0xc0);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_BracketLeft), 0xdb);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Backslash), 0xdc);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_BracketRight), 0xdd);
        QCOMPARE(DesktopKeyboard::virtualKey(Qt::Key_Apostrophe), 0xde);
        for (const qint16 key : {qint16(0xba), qint16(0xbb), qint16(0xbc), qint16(0xbd), qint16(0xbe),
                                 qint16(0xbf), qint16(0xc0), qint16(0xdb), qint16(0xdc), qint16(0xdd),
                                 qint16(0xde)})
            QVERIFY(DesktopKeyboard::supported(key));
    }

    void desktopMouseLoopbackIsReadOnly()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        int calls = 0;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        const auto send = [&](const InputEvent &, bool, unsigned) { ++calls; return true; };
        const auto key = [&](qint16, bool) { ++calls; return true; };
        QVERIFY(!host.setDesktopInput(send, key));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        QVERIFY(!viewer.setDesktopInput(send, key));
        QVERIFY(host.setDesktopInput(send, key));
        QVERIFY(!host.setDesktopInput(send, key));
        QVERIFY(!host.setInputReceiver([](const InputEvent &) {}));
        QVERIFY(!host.controlAllowed());
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::blue);
            return frame;
        });
        host.grantControl(true);
        QVERIFY(host.keyboardAllowed());
        QVERIFY(host.controlAllowed());
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QVERIFY(!host.controlAllowed());
        QVERIFY(!viewer.controlAllowed());
        QVERIFY(!viewer.details().relativeMouse);
        QVERIFY(!viewer.sendInput({InputEvent::BeginRelative, 0, 0, 0, true}));
        QVERIFY(!viewer.sendInput({InputEvent::ButtonDown, 1}));
        QVERIFY(!viewer.sendInput({InputEvent::KeyDown, 65}));
        host.stopListening();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QCOMPARE(calls, 0);
        QVERIFY(host.inputReleaseReport().isEmpty());
    }

    void heldInputReleasedOnStop_data()
    {
        QTest::addColumn<QString>("trigger");
        for (const auto *trigger : {"assistance_off", "local_end", "heartbeat_expired"})
            QTest::newRow(trigger) << QString::fromLatin1(trigger);
    }

    void heldInputReleasedOnStop()
    {
        QFETCH(QString, trigger);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        DesktopMouse mouse([](const InputEvent &, bool, unsigned) { return true; });
        DesktopKeyboard keyboard([](qint16, bool) { return true; });
        int releases = 0;
        qint64 releasedNs = 0;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::blue);
            return frame;
        });
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) {
            if (!event.isKey())
                QVERIFY(mouse.receive(event));
            if (event.isKey() || event.type == InputEvent::ReleaseAll)
                QVERIFY(keyboard.receive(event));
            if (event.type == InputEvent::ReleaseAll) {
                releasedNs = QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs();
                ++releases;
            }
        }));
        SessionApi &hostApi = host;
        SessionApi &viewerApi = viewer;
        hostApi.grantControl({true, true});
        QVERIFY(host.startListening(0));
        viewerApi.connectTo({host.deviceId().toStdString(), host.temporaryPassword().toStdString()});
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QVERIFY(viewerApi.sendInput({InputEvent::KeyDown, 16}));
        QVERIFY(viewerApi.sendInput({InputEvent::ButtonDown, 1, 123, 456}));
        QTRY_VERIFY(mouse.hasHeldButtons() && keyboard.hasHeldKeys());
        QVERIFY(host.inputReleaseReport().isEmpty());
        auto startedNs = QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs();
        const auto beforeHeartbeatNs = startedNs;
        if (trigger == "heartbeat_expired") {
            auto *socket = host.findChild<QWebSocket *>();
            QVERIFY(socket);
            QSignalSpy incoming(socket, &QWebSocket::textMessageReceived);
            QVERIFY(incoming.wait(1500));
            QCOMPARE(readMessage(incoming.first().first().toString()).value("type").toString(), "heartbeat");
            startedNs = QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs();
            QVERIFY(QObject::disconnect(socket, &QWebSocket::textMessageReceived, &host, nullptr));
        } else if (trigger == "local_end") {
            hostApi.disconnectPeer();
        } else {
            host.stopListening();
        }
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Idle, 3000);
        QCOMPARE(releases, 1);
        QVERIFY(!mouse.hasHeldButtons() && !keyboard.hasHeldKeys());
        QCOMPARE(host.controlAllowed(), trigger != "assistance_off");
        QCOMPARE(host.keyboardAllowed(), trigger != "assistance_off");
        const auto report = QJsonDocument::fromJson(host.inputReleaseReport().toUtf8()).object();
        QCOMPARE(report.value("trigger").toString(), trigger);
        QCOMPARE(report.value("target").toString(), "test_picture");
        QCOMPARE(report.value("event").toString(), "input_release");
        QVERIFY(!report.contains("release_succeeded"));
        QVERIFY(!report.value("run_id").toString().isEmpty());
        QCOMPARE(field(report, "session_id", IdBytes, IdBytes).size(), IdBytes);
        QCOMPARE(field(report, "attempt_id", IdBytes, IdBytes).size(), IdBytes);
        const auto releaseUs = report.value("release_us").toInteger(-1);
        const auto observedUs = (releasedNs - startedNs) / 1000;
        qInfo().nospace() << "release_us=" << releaseUs << " observed_us=" << observedUs;
        QVERIFY(releaseUs >= 0 && releaseUs <= 250000);
        QVERIFY(report.value("monotonic_us").toInteger() >= releasedNs / 1000);
        if (trigger == "heartbeat_expired") {
            QVERIFY(host.status().contains(QStringLiteral("心跳")));
            QVERIFY(releasedNs - beforeHeartbeatNs >= 2'000'000'000);
            QVERIFY(observedUs <= 2250000);
        } else {
            QVERIFY(observedUs <= 250000);
        }
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.inputReleaseReport().isEmpty());
        host.stopListening();
        QCOMPARE(releases, 1);
    }

    void authenticatedInputAndStop_data()
    {
        QTest::addColumn<bool>("revoke");
        QTest::newRow("disconnect") << false;
        QTest::newRow("revoke-while-streaming") << true;
    }

    void authenticatedInputAndStop()
    {
        QFETCH(bool, revoke);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QList<InputEvent> received;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
#ifdef MINIREMOTE_WEBRTC_VIDEO
        host.setVideoFactory(nativeVideoFactory);
        viewer.setVideoFactory(nativeVideoFactory);
#else
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
#endif
        bool blue = true;
        PreviewSource source(host, [&] {
            QImage image(320, 180, QImage::Format_RGB32);
            image.fill(blue ? Qt::blue : Qt::red);
            return image;
        });
        const InputEvent move{InputEvent::Move, 0, 65535, 321};
        const InputEvent down{InputEvent::KeyDown, 65};
        const auto record = [&](const InputEvent &event) { received.append(event); };
        QVERIFY(!viewer.setInputReceiver(record));
        QVERIFY(host.setInputReceiver(record));
        QVERIFY(!host.controlAllowed());
        SessionApi &hostApi = host;
        SessionApi &viewerApi = viewer;
        viewerApi.setControlAllowed(true);
        QVERIFY(!viewerApi.snapshot().inputAllowed);
        hostApi.grantControl({true, true});
        QVERIFY(host.controlAllowed());
        QVERIFY(host.startListening(0));
        QVERIFY(!host.setInputReceiver({}));
        QVERIFY(!viewerApi.sendInput(move));
        viewerApi.connectTo({host.deviceId().toStdString(), host.temporaryPassword().toStdString()});
        QVERIFY(!viewerApi.sendInput(down));
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() || viewer.state() == Session::Idle, 15000);
        QVERIFY2(viewer.hasPreviewFrame(), qPrintable(host.status() + " / " + viewer.status()));
        QCOMPARE(viewerApi.snapshot().phase, SessionPhase::Connected);
        QVERIFY(viewerApi.snapshot().videoAvailable);
        QVERIFY(viewerApi.details().available);
        {
            const auto frame = viewerApi.videoFrame();
            QVERIFY(frame.isValid() && frame.copyArgb32);
            QCOMPARE(QSize(frame.width, frame.height), QSize(320, 180));
            QImage image(frame.width, frame.height, QImage::Format_RGB32);
            QVERIFY(frame.copyArgb32(frame.context, {image.bits(), std::size_t(image.sizeInBytes())},
                                     std::size_t(image.bytesPerLine())));
            QVERIFY(image.pixelColor(50, 50).blue() > 200);
        }
        QVERIFY(viewerApi.snapshot().inputAllowed);
        QVERIFY(viewerApi.snapshot().keyboardAllowed);
        QVERIFY(!viewerApi.sendInput({InputEvent::KeyDown, 27}));
        QVERIFY(!host.sendInput(move));
        QVERIFY(viewerApi.sendInput(move));
        QTRY_COMPARE(received.size(), 1);
        QVERIFY(received.front() == move);
        QVERIFY(viewerApi.details().relativeMouse);
        const QList<InputEvent> events{{InputEvent::ButtonDown, 1, 1234, 4567},
                                       {InputEvent::ButtonUp, 1, 1234, 4567},
                                       {InputEvent::Wheel, -120, 1234, 4567},
                                       down, {InputEvent::KeyUp, 65}, {InputEvent::ReleaseAll}, down};
        for (const auto &event : events)
            QVERIFY(viewerApi.sendInput(event));
        QTRY_COMPARE(received.size(), events.size() + 1);
        QVERIFY(received.sliced(1) == events);
        if (revoke) {
            const InputEvent start{InputEvent::BeginRelative, 0, 0, 0, true};
            QVERIFY(viewerApi.sendInput(start));
            QTRY_COMPARE(received.last(), start);
            QVERIFY(viewerApi.sendInput({InputEvent::Move, 0, -42, 19, true}));
            hostApi.setControlAllowed(false);
            QVERIFY(!host.controlAllowed());
            QCOMPARE(received.size(), events.size() + 3);
            QCOMPARE(received.last().type, InputEvent::ReleaseAll);
            hostApi.setControlAllowed(true);
            QVERIFY(!host.controlAllowed());
            QTRY_VERIFY(!viewerApi.snapshot().inputAllowed);
            QVERIFY(!viewerApi.snapshot().keyboardAllowed);
            QCOMPARE(viewer.state(), Session::Connected);
            QVERIFY(!viewerApi.sendInput(down));
            blue = false;
            QTRY_VERIFY(viewer.hasPreviewFrame() && viewer.previewFrame().pixelColor(0, 0).red() > 200);
            QCOMPARE(received.size(), events.size() + 3);
            QVERIFY(!viewerApi.sendInput(start));
        }
        viewerApi.disconnectPeer();
        QVERIFY(!viewerApi.videoFrame().isValid());
        QVERIFY(!viewerApi.details().available);
        QVERIFY(!viewerApi.stats().hasValues());
        QVERIFY(!viewerApi.sendInput(move));
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(host.controlAllowed(), !revoke);
        QCOMPARE(host.keyboardAllowed(), !revoke);
        QVERIFY(!viewerApi.snapshot().inputAllowed);
        QCOMPARE(received.size(), events.size() + (revoke ? 3 : 2));
        QCOMPARE(received.last().type, InputEvent::ReleaseAll);

        viewerApi.connectTo({host.deviceId().toStdString(), host.temporaryPassword().toStdString()});
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame(), 15000);
        QCOMPARE(viewerApi.snapshot().inputAllowed, !revoke);
        QCOMPARE(viewerApi.snapshot().keyboardAllowed, !revoke);
        QCOMPARE(viewerApi.details().relativeMouse, !revoke);
        QCOMPARE(received.size(), events.size() + (revoke ? 3 : 2));
        QCOMPARE(viewerApi.sendInput(down), !revoke);
        if (!revoke) {
            QTRY_COMPARE(received.size(), events.size() + 3);
            QVERIFY(received.last() == down);
        }
        host.stopListening();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!host.controlAllowed() && !host.keyboardAllowed());
        QCOMPARE(received.size(), events.size() + (revoke ? 3 : 4));
        QCOMPARE(received.last().type, InputEvent::ReleaseAll);
    }

    void mouseOnlySurvivesReconnectAndRejectsKeyboard()
    {
        QTemporaryDir data;
        QList<InputEvent> received;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        PreviewSource source(host, [] { return QImage(32, 24, QImage::Format_RGB32); });
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) { received.append(event); }));
        host.grantControl(false);
        QVERIFY(host.startListening(0));
        for (int attempt = 0; attempt < 2; ++attempt) {
            viewer.connectTo(host.deviceId(), host.temporaryPassword());
            QTRY_VERIFY(viewer.hasPreviewFrame());
            QVERIFY(viewer.controlAllowed() && !viewer.keyboardAllowed());
            QVERIFY(!viewer.sendInput({InputEvent::KeyDown, 65}));
            QVERIFY(viewer.sendInput({InputEvent::ButtonDown, 1, 12, 34}));
            QTRY_COMPARE(received.size(), 1);
            QCOMPARE(received.first().type, InputEvent::ButtonDown);
            viewer.disconnectPeer();
            QTRY_COMPARE(host.state(), Session::Idle);
            QCOMPARE(received.size(), 2);
            QCOMPARE(received.last().type, InputEvent::ReleaseAll);
            received.clear();
        }
        host.stopListening();
        QVERIFY(!host.controlAllowed());
    }

    void reliableInputFailureStopsSession()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QList<InputEvent> received;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        host.enablePreview();
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) { received.append(event); }));
        host.grantControl(true);
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(host.previewRequested());
        QVERIFY(viewer.sendInput({InputEvent::KeyDown, 65}));
        QTRY_COMPARE(received.size(), 1);
        QScopedValueRollback<bool> failure(TestPeer::failInput, true);
        QVERIFY(!viewer.sendInput({InputEvent::Move, 0, 45, 50}));
        QCOMPARE(viewer.state(), Session::Connected);
        QVERIFY(!viewer.sendInput({InputEvent::KeyUp, 65}));
        QCOMPARE(viewer.state(), Session::Idle);
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(received.size(), 2);
        QCOMPARE(received.last().type, InputEvent::ReleaseAll);
    }

    void intervalMetricsUseVideoAndSelectedPairDeltas()
    {
        RemoteVideoStats previous;
        previous.timestampUs = 1'000'000;
        previous.route = RemoteVideoStats::DirectUdp;
        previous.videoSsrc = 12;
        previous.videoPayloadBytes = 5000;
        previous.bytesReceived = 100;
        previous.bytesSent = 50;
        previous.packetsReceived = 100;
        previous.packetsLost = 1;
        previous.framesDecoded = 10;
        previous.processingMs = 100;
        previous.framesEncoded = 10;
        previous.encodeMs = 12;
        previous.packetsSent = 100;
        previous.sendDelayMs = 15;
        previous.jitterFrames = 5;
        previous.jitterBufferMs = 50;
        previous.decodeMs = 25;
        previous.encoderInputs = 11;
        previous.encoderWaitMs = 12;
        previous.framesTaken = 9;
        previous.sinkWaitMs = 18;
        previous.sinkReplaced = 4;
        auto current = previous;
        current.timestampUs += 2'000'000;
        current.rttMs = 0;
        current.bytesReceived += 1'000'000;
        current.bytesSent += 250'000;
        current.videoPayloadBytes += 125'000;
        current.packetsReceived += 98;
        current.packetsLost += 2;
        current.framesDecoded += 50;
        current.processingMs += 200;
        current.framesEncoded += 40;
        current.encodeMs += 60;
        current.packetsSent += 200;
        current.sendDelayMs += 50;
        current.jitterFrames += 30;
        current.jitterBufferMs += 90;
        current.decodeMs += 25;
        current.encoderInputs += 10;
        current.encoderWaitMs += 15;
        current.framesTaken += 12;
        current.sinkWaitMs += 30;
        current.sinkReplaced += 2;
        const auto metrics = videoMetrics(previous, current);
        QVERIFY(metrics.route == SessionRoute::DirectUdp);
        QVERIFY(metrics.rttMs);
        QCOMPARE(metrics.rttMs.value_or(-1), 0.0);
        QCOMPARE(metrics.downMbps.value_or(-1), 4.0);
        QCOMPARE(metrics.upMbps.value_or(-1), 1.0);
        QCOMPARE(metrics.videoMbps.value_or(-1), 0.5);
        QVERIFY(!videoMetrics(current, previous).videoMbps);
        QCOMPARE(metrics.lossPercent.value_or(-1), 2.0);
        QCOMPARE(metrics.frameMs.value_or(-1), 4.0);
        QCOMPARE(metrics.encodeMs.value_or(-1), 1.5);
        QCOMPARE(metrics.sendDelayMs.value_or(-1), 0.25);
        QCOMPARE(metrics.jitterBufferMs.value_or(-1), 3.0);
        QCOMPARE(metrics.decodeMs.value_or(-1), 0.5);
        QCOMPARE(metrics.encoderWaitMs.value_or(-1), 1.5);
        QCOMPARE(metrics.sinkWaitMs.value_or(-1), 2.5);
        QCOMPARE(metrics.sinkReplaced.value_or(0), std::uint64_t(2));
        auto reset = current;
        reset.framesEncoded = previous.framesEncoded;
        reset.sendDelayMs = 0;
        reset.jitterFrames = -1;
        reset.decodeMs = -1;
        reset.encoderInputs = -1;
        reset.framesTaken = previous.framesTaken;
        reset.sinkReplaced = previous.sinkReplaced;
        const auto missing = videoMetrics(previous, reset);
        QVERIFY(!missing.encodeMs && !missing.sendDelayMs);
        QVERIFY(!missing.jitterBufferMs && !missing.decodeMs);
        QVERIFY(missing.frameMs);
        QVERIFY(!missing.encoderWaitMs && !missing.sinkWaitMs && !missing.sinkReplaced);
        QVERIFY(!videoMetrics({}, current).downMbps);
        QVERIFY(!videoMetrics(current, current).frameMs);
        current.packetsLost = -1;
        QCOMPARE(videoMetrics(previous, current).lossPercent.value_or(-1), 0.0);
        current.packetsReceived = previous.packetsReceived;
        QVERIFY(!videoMetrics(previous, current).lossPercent);
        current.bytesReceived = 0;
        QVERIFY(!videoMetrics(previous, current).downMbps);
        ++current.videoSsrc;
        QVERIFY(!videoMetrics(previous, current).encodeMs);
        QVERIFY(!videoMetrics(previous, current).decodeMs);
        QVERIFY(!videoMetrics(previous, current).videoMbps);
        QVERIFY(!videoMetrics(previous, current).frameMs);
        ++current.pairChanges;
        QVERIFY(!videoMetrics(previous, current).upMbps);
        current.route = RemoteVideoStats::Relay;
        QVERIFY(videoMetrics(previous, current).route == SessionRoute::Relay);
    }

    void codecNegotiationRechecksBothDirectionsOnReconnect()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const auto both = HardwareCodecs;
        QScopedValueRollback<VideoCodecs> encoders(TestPeer::encoders, both);
        QScopedValueRollback<VideoCodecs> decoders(TestPeer::decoders, both);
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        int captures = 0;
        PreviewSource source(host, [&] {
            ++captures;
            QImage image(320, 180, QImage::Format_RGB32);
            image.fill(Qt::blue);
            return image;
        });
        QVERIFY(host.startListening(0));
        for (const auto &capabilities : {both, VideoCodecs(VideoCodec::H264Hardware)}) {
            TestPeer::decoders = capabilities;
            viewer.connectTo(host.deviceId(), host.temporaryPassword());
            QTRY_VERIFY(viewer.hasPreviewFrame());
            QCOMPARE(QString::fromStdString(viewer.details().videoCodec), QStringLiteral("H.264"));
            QVERIFY(viewer.details().hardwareVideo);
            QCOMPARE(viewer.details().gameSupported, capabilities == both);
            viewer.disconnectPeer();
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(!viewer.details().available);
        }
        const int stopped = captures;
        TestPeer::encoders = {};
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.status().contains(QStringLiteral("没有共同可用")));
        QTRY_COMPARE(host.state(), Session::Idle);
        TestPeer::decoders = {};
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.status().contains(QStringLiteral("没有可用的视频解码器")));
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(captures, stopped);
        QVERIFY(!viewer.hasPreviewFrame());
    }

    void codecCapabilitiesAreBoundToTheHandshake()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const auto identity = Identity::load(data.filePath("codec.pem"));
        Transcript transcript;
        transcript.session = randomBytes(IdBytes);
        transcript.attempt = randomBytes(IdBytes);
        const VideoCodecs base = VideoCodec::H264Hardware;
        const auto both = HardwareCodecs;
        QVERIFY(readVideoCodecs(6) == both);
        for (const auto &invalid : {QJsonValue(0), QJsonValue(-1), QJsonValue(5), QJsonValue(1.5), QJsonValue("1")})
            QVERIFY(!readVideoCodecs(invalid));
        QCOMPARE(selectVideoCodec(base, both), VideoCodec::H264Hardware);
        QCOMPARE(selectVideoCodec({}, both), VideoCodec::None);
        const VideoProfile profile{VideoCodec::H264Hardware, true, true, true};
        QCOMPARE(requestPurpose({}), QByteArray("request"));
        QCOMPARE(approvalPurpose(profile, base, both), QByteArray("approve/rtc-h264-opus-keyboard-mouse-v1/codecs-v1/2/6"));
        QVERIFY(approvalPurpose(profile, {}, both).isEmpty());
        QCOMPARE(VideoProfile::parse("rtc-h264-v1", VideoCodec::H264High51).codec, VideoCodec::None);
        QCOMPARE(VideoProfile::parse("rtc-unknown-v1", VideoCodec::H264Hardware).codec, VideoCodec::None);
        const auto request = identity.sign(transcript.bytes(requestPurpose(both)));
        const auto approval = identity.sign(transcript.bytes(approvalPurpose(profile, base, both)));
        QVERIFY(Identity::verify(identity.publicKey, transcript.bytes(requestPurpose(both)), request));
        QVERIFY(Identity::verify(identity.publicKey, transcript.bytes(approvalPurpose(profile, base, both)), approval));
        for (const auto &changed : {requestPurpose(base), requestPurpose({})})
            QVERIFY(!Identity::verify(identity.publicKey, transcript.bytes(changed), request));
        for (const auto &changed : {approvalPurpose(profile, base, base), approvalPurpose(profile, both, both),
                                    approvalPurpose(profile, {}, both)})
            QVERIFY(!Identity::verify(identity.publicKey, transcript.bytes(changed), approval));
    }

    void qualitySwitchKeepsSessionAndRollsBackOnRejection()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        QImage desktop(2560, 1440, QImage::Format_RGB32);
        desktop.fill(Qt::blue);
        PreviewSource source(host, [&] { return desktop; });
        QVERIFY(!viewer.requestQuality(1));
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.previewFrame().size(), QSize(1280, 720));
        QVERIFY(!viewer.controlAllowed());
        QVERIFY(!host.requestQuality(1));
        QVERIFY(!viewer.requestQuality(-1));
        QVERIFY(!viewer.requestQuality(3));
        QVERIFY(!viewer.requestQuality(0));
        QVERIFY(viewer.requestQuality(1));
        QVERIFY(!viewer.requestQuality(2));
        QTRY_COMPARE(viewer.details().qualityIndex, 1);
        QTRY_COMPARE(viewer.previewFrame().size(), QSize(1920, 1080));
        QCOMPARE(host.videoQuality().fps, 30);
        {
            QScopedValueRollback<bool> reject(TestPeer::rejectHighFps, true);
            QVERIFY(viewer.requestQuality(2));
            QTRY_VERIFY(viewer.details().qualityRejected);
            QCOMPARE(viewer.details().qualityIndex, 1);
            QCOMPARE(host.videoQuality().fps, 30);
        }
        QVERIFY(viewer.requestQuality(2));
        QTRY_COMPARE(viewer.details().qualityIndex, 2);
        QVERIFY(!viewer.details().qualityRejected);
        QCOMPARE(host.videoQuality().fps, 60);
        desktop = QImage(1600, 1200, QImage::Format_RGB32);
        desktop.fill(Qt::red);
        QTRY_COMPARE(viewer.previewFrame().size(), QSize(1440, 1080));
        QVERIFY(viewer.requestQuality(0));
        QTRY_COMPARE(viewer.previewFrame().size(), QSize(960, 720));
        QVERIFY(!viewer.controlAllowed());
        QVERIFY(viewer.requestQuality(2));
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!viewer.details().available);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.previewFrame().size(), QSize(960, 720));
        QCOMPARE(viewer.details().qualityIndex, 0);
        QVERIFY(!viewer.details().qualityPending);
        QCOMPARE(host.videoQuality().fps, 30);
    }

#ifdef MINIREMOTE_WEBRTC_VIDEO
    void bridgeRequiresExplicitVideoBackend()
    {
        const auto loopback = QHostAddress(QHostAddress::LocalHost).toIPv4Address();
        for (bool sending : {false, true}) {
            std::unique_ptr<RemoteVideo, decltype(&remoteVideoDestroy)> peer(
                remoteVideoCreateV6(sending, loopback, loopback, false, false, nullptr), remoteVideoDestroy);
            QVERIFY(!peer);
        }
    }

    void nativeH264BridgeLoopback_data()
    {
        QTest::addColumn<bool>("game");
        QTest::newRow("high42") << false;
#ifdef Q_OS_WIN
        if (QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCreateHigh51"))
            QTest::newRow("high51") << true;
#endif
    }

    void nativeH264BridgeLoopback()
    {
        QFETCH(bool, game);
        bridgeLoopback<false>(game);
    }

#ifdef Q_OS_WIN
    void nativeHevcBridgeLoopback()
    {
        if (!QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCreateHevcV1"))
            QSKIP("RTC DLL has no optional HEVC factory");
        bridgeLoopback<true>(false);
    }

    void nativeHevc51BridgeLoopback()
    {
        if (!QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCreateHevc51V1"))
            QSKIP("RTC DLL has no optional HEVC Main 5.1 route");
        bridgeLoopback<true>(true, true);
    }

    void highRateBridge_data()
    {
        QTest::addColumn<int>("idc");
        for (int level : {51, 52, 153, 156, 183})
            QTest::newRow(qPrintable(QString::number(level))) << level;
    }

    void highRateBridge()
    {
        if (!QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCreateHighRateV1"))
            QSKIP("RTC DLL has no optional high-rate route");
        QFETCH(int, idc);
        if (idc >= 153)
            bridgeLoopback<true>(true, true, idc);
        else
            bridgeLoopback<false>(true, false, idc);
    }
#endif

private:
    template<bool Hevc>
    static QByteArray bridgeKey()
    {
        if constexpr (!Hevc)
            return test::redIdr320x180();
        // A filler-data NAL larger than the MTU forces RTP fragmentation.
        QByteArray key(reinterpret_cast<const char *>(HevcRedIdr), sizeof(HevcRedIdr));
        return key + QByteArray::fromHex("000000014c01") + QByteArray(4096, char(0xff)) + char(0x80);
    }

    template<bool Hevc>
    void bridgeLoopback(bool game, bool extended = false, int idc = 0)
    {
        struct Probe {
            std::atomic_int encoded{0};
            std::atomic_int fps{0};
            std::atomic_int released{0};
            std::atomic_bool reject{false};
            std::atomic_bool fallback{false};
        } probe;
        using Pixels = std::array<uint8_t, 320 * 180 * 3 / 2>;
        const auto close = [](void *handle) { delete static_cast<Pixels *>(handle); };
        const RemoteH264 fixture{
            [](int width, int height, int, uint32_t) -> void * {
                return width == 320 && height == 180 ? new Pixels{} : nullptr;
            },
            close,
            [](void *handle, int, uint32_t, bool, void *context, FillNv12 fill, WriteH264 write) {
                auto *luma = static_cast<Pixels *>(handle)->data();
                auto *uv = luma + 320 * 180;
                if (!fill(context, luma, 320, uv, 320) || luma[0] < 70 || luma[0] > 95 || uv[0] > 120 || uv[1] < 200)
                    return false;
                const auto key = bridgeKey<Hevc>();
                return write(context, reinterpret_cast<const uint8_t *>(key.constData()), size_t(key.size()), true);
            },
            []() -> void * { return new Pixels{}; },
            close,
            [](void *, const uint8_t *data, size_t size, RemoteSurface *surface) {
                const QByteArrayView bytes(reinterpret_cast<const char *>(data), qsizetype(size));
                const auto key = bridgeKey<Hevc>();
                if constexpr (Hevc) {
                    if (!validHevcUnit(data, size, true) ||
                        !bytes.contains(key.sliced(key.indexOf(QByteArray::fromHex("00000126")))))
                        return false;
                } else if (!bytes.contains(key.sliced(key.indexOf(QByteArray::fromHex("00000165"))))) {
                    return false;
                }
                auto &pixels = *new Pixels{};
                pixels.fill(81);
                for (size_t index = 320 * 180; index < pixels.size(); index += 2) {
                    pixels[index] = 90;
                    pixels[index + 1] = 240;
                }
                *surface = {320, 180, &pixels, [](void *p) { delete static_cast<Pixels *>(p); },
                            [](void *p, void *context, WriteNv12 write) {
                                const auto *y = static_cast<Pixels *>(p)->data();
                                return write(context, 320, 180, y, 320, y + 320 * 180, 320);
                            }};
                return true;
            },
            [](void *, int width, int height, int, uint32_t) -> void * {
                return width == 320 && height == 180 ? new Pixels{} : nullptr;
            },
            [](void *, void *texture, int fps, uint32_t, bool, void *context, WriteH264 write) {
                static_cast<Probe *>(texture)->fps = fps;
                if (static_cast<Probe *>(texture)->reject)
                    return false;
                const auto key = bridgeKey<Hevc>();
                return write(context, reinterpret_cast<const uint8_t *>(key.constData()), size_t(key.size()), true);
            }
        };
        using Peer = std::unique_ptr<RemoteVideo, decltype(&remoteVideoDestroy)>;
        const auto loopback = QHostAddress(QHostAddress::LocalHost).toIPv4Address();
        const auto create = (Hevc || game) ? reinterpret_cast<decltype(&remoteVideoCreateV6)>(
            QLibrary::resolve("miniremote_m0_rtc", Hevc ? "remoteVideoCreateHevcV1" : "remoteVideoCreateHigh51"))
            : &remoteVideoCreateV6;
        QVERIFY(create);
        RemoteVideoRoute route{};
        route.context = &probe;
        route.hevc = Hevc;
        route.high51 = !Hevc && game;
        route.api = fixture;
        route.openEncoder = [](void *, int w, int h, int, uint32_t) -> void * {
            return w == 320 && h == 180 ? new Pixels{} : nullptr;
        };
        route.openDecoder = [](void *) -> void * { return new Pixels{}; };
        const auto highRate = reinterpret_cast<decltype(&remoteVideoCreateHighRateV1)>(
            QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCreateHighRateV1"));
        if (idc) {
            QVERIFY(highRate);
            QVERIFY(!highRate(true, loopback, loopback, false, false, &route, Hevc ? 52 : 183));
        }
        const auto open = [&](bool sending) {
            if (idc)
                return highRate(sending, loopback, loopback, false, false, &route, idc);
            if (extended) {
                const auto routed = reinterpret_cast<decltype(&remoteVideoCreateHevc51V1)>(
                    QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCreateHevc51V1"));
                return routed(sending, loopback, loopback, false, false, &route);
            }
            return create(sending, loopback, loopback, false, false, &fixture);
        };
        Peer host(open(true), remoteVideoDestroy);
        Peer viewer(open(false), remoteVideoDestroy);
        QVERIFY(host && viewer);
        QVERIFY(!remoteVideoCanSubmit(host.get(), nullptr, nullptr));
        int leases = 0;
        RemoteTexture texture{320, 180, &probe, &probe,
            [](void *p) { ++static_cast<Probe *>(p)->released; },
            [](void *p, const char *failure) {
                auto &state = *static_cast<Probe *>(p);
                if (failure)
                    state.fallback = true;
                else
                    ++state.encoded;
            }};
        QVERIFY(!remoteVideoSendTexture(host.get(), &texture));
        QImage input(321, 181, QImage::Format_RGB32);
        input.fill(Qt::red);
        QImage output;
        constexpr auto playoutDelay = "http://www.webrtc.org/experiments/rtp-hdrext/playout-delay";
        const QByteArray level = Hevc ? "level-id=" + QByteArray::number(idc ? idc : extended ? 153 : 123)
                                       : "profile-level-id=6400" + QByteArray::number(idc ? idc : game ? 51 : 42, 16);
        const QByteArray wrongLevel = extended ? "level-id=123" : Hevc ? "level-id=120" : game ? "profile-level-id=64002a" : "profile-level-id=640033";
        bool configured = false;
        QElapsedTimer timer;
        timer.start();
        while (output.isNull() && timer.elapsed() < 10000) {
            const char *offer = nullptr;
            const char *answer = nullptr;
            const int sent = remoteVideoPoll(host.get(), &offer);
            const int received = remoteVideoPoll(viewer.get(), &answer);
            QVERIFY(sent >= 0 && received >= 0);
            if (offer) {
                QByteArray altered(offer);
                QVERIFY(altered.contains(level));
                QVERIFY(altered.contains(playoutDelay));
                altered.replace(level, wrongLevel);
                QVERIFY(!remoteVideoDescribe(viewer.get(), altered.constData()));
                if constexpr (Hevc) {
                    for (const auto *parameter : {"profile-id=1", "tier-flag=0", "tx-mode=SRST"}) {
                        altered = offer;
                        QVERIFY(altered.contains(parameter));
                        altered.replace(parameter, QByteArray(parameter).chopped(1) + '2');
                        QVERIFY(!remoteVideoDescribe(viewer.get(), altered.constData()));
                    }
                }
                QVERIFY(remoteVideoDescribe(viewer.get(), offer));
            }
            if (answer) {
                QVERIFY(QByteArrayView(answer).contains(level));
                QVERIFY(QByteArrayView(answer).contains(playoutDelay));
                QVERIFY(remoteVideoDescribe(host.get(), answer));
            }
            if (sent && received) {
                if (!configured) {
                    if (extended) {
                        QVERIFY(!remoteVideoSetQuality(host.get(), 120, 30'000'001));
                        QVERIFY(!remoteVideoSetQuality(host.get(), 60, 40'000'001));
                        for (const auto &q : VideoQualities) {
                            // The bridge setter receives only rate and cadence, never dimensions.
                            const bool supported = idc || q.fps == 30 || q.fps == 60 || q.fps == 120;
                            QCOMPARE(remoteVideoSetQuality(host.get(), q.fps, q.maxBitrate), supported);
                        }
                    } else {
                        QVERIFY(!remoteVideoSetQuality(host.get(), 120, 16'000'001));
                        QVERIFY(!remoteVideoSetQuality(host.get(), 60, 8'000'001));
                    }
                    QVERIFY(!remoteVideoSetQuality(host.get(), 145, 8'000'000));
                    QCOMPARE(remoteVideoSetQuality(host.get(), 90, 8'000'000), idc != 0);
                    QCOMPARE(remoteVideoSetQuality(host.get(), 144, 8'000'000), idc != 0);
                    QCOMPARE(remoteVideoSetQuality(host.get(), 120, 16'000'000), game);
                    if (!game)
                        QVERIFY(remoteVideoSetQuality(host.get(), 60, 8'000'000));
                    auto invalid = texture;
                    invalid.width = idc >= 156 ? 3842 : 3840;
                    invalid.height = 2160;
                    QVERIFY(!remoteVideoSendTexture(host.get(), &invalid));
                    configured = true;
                }
                QVERIFY(!remoteVideoCanSubmit(viewer.get(), nullptr, nullptr));
                if (remoteVideoCanSubmit(host.get(), nullptr, nullptr)) {
                    QVERIFY(remoteVideoSendTexture(host.get(), &texture));
                    ++leases;
                }
                RemoteFrame frame{};
                if (remoteVideoTakeFrame(viewer.get(), &frame)) {
                    std::unique_ptr<void, void (*)(void *)> lease(frame.handle, frame.release);
                    output = QImage(frame.width, frame.height, QImage::Format_RGB32);
                    QVERIFY(frame.readArgb(lease.get(), output.bits()));
                }
            }
            QTest::qWait(33);
        }
        QCOMPARE(output.size(), QSize(320, 180));
        QVERIFY(output.pixelColor(50, 50).red() > 200);
        QVERIFY(probe.encoded > 0);
        QCOMPARE(probe.fps.load(), game ? 120 : 60);
        if (idc) {
            for (int fps : {90, 144}) {
                QVERIFY(remoteVideoSetQuality(host.get(), fps, 8'000'000));
                timer.restart();
                while (probe.fps != fps && timer.elapsed() < 3000) {
                    if (remoteVideoCanSubmit(host.get(), nullptr, nullptr)) {
                        QVERIFY(remoteVideoSendTexture(host.get(), &texture));
                        ++leases;
                    }
                    QTest::qWait(10);
                }
                QCOMPARE(probe.fps.load(), fps);
            }
        }
        const int targetFps = game ? 60 : 30;
        QVERIFY(remoteVideoSetQuality(host.get(), targetFps, 8'000'000));
        timer.restart();
        while (probe.fps != targetFps && timer.elapsed() < 3000) {
            if (remoteVideoCanSubmit(host.get(), nullptr, nullptr)) {
                QVERIFY(remoteVideoSendTexture(host.get(), &texture));
                ++leases;
            }
            QTest::qWait(33);
        }
        QCOMPARE(probe.fps.load(), targetFps);
        QVERIFY(!probe.fallback);
        QVERIFY(!remoteVideoSendTexture(viewer.get(), &texture));
        texture.width = 321;
        QVERIFY(!remoteVideoSendTexture(host.get(), &texture));
        texture.width = 320;
        probe.reject = true;
        timer.restart();
        while (!probe.fallback && timer.elapsed() < 3000) {
            QVERIFY(remoteVideoSendTexture(host.get(), &texture));
            ++leases;
            QTest::qWait(33);
        }
        QVERIFY(probe.fallback);
        // Drain old texture frames before verifying the CPU route on this same peer.
        RemoteFrame decoded{};
        while (remoteVideoTakeFrame(viewer.get(), &decoded))
            decoded.release(decoded.handle);
        timer.restart();
        bool recovered = false;
        while (!recovered && timer.elapsed() < 3000) {
            QVERIFY(remoteVideoSend(host.get(), input.constBits(), input.width(), input.height(), int(input.bytesPerLine())));
            QTest::qWait(33);
            const char *description = nullptr;
            QCOMPARE(remoteVideoPoll(host.get(), &description), 1);
            if (remoteVideoTakeFrame(viewer.get(), &decoded)) {
                recovered = true;
                decoded.release(decoded.handle);
            }
        }
        QVERIFY(recovered);
        input.fill(Qt::blue);
        timer.restart();
        int status = 1;
        while (status == 1 && timer.elapsed() < 3000) {
            QVERIFY(remoteVideoSend(host.get(), input.constBits(), input.width(), input.height(), int(input.bytesPerLine())));
            QTest::qWait(33);
            const char *description = nullptr;
            status = remoteVideoPoll(host.get(), &description);
        }
        QCOMPARE(status, -1);
#ifdef Q_OS_WIN
        if (auto failed = reinterpret_cast<decltype(&remoteVideoCodecFailed)>(
                QLibrary::resolve("miniremote_m0_rtc", "remoteVideoCodecFailed"))) {
            QVERIFY(failed(host.get()));
            QVERIFY(!failed(viewer.get()));
        }
#endif
        QVERIFY(!remoteVideoCanSubmit(host.get(), nullptr, nullptr));
        host.reset();
        QCOMPARE(probe.released.load(), leases);
    }
#endif

private slots:
    void authenticatedVideoAndStop()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
#ifdef MINIREMOTE_WEBRTC_VIDEO
        const auto expected = selectVideoCodec(nativeVideoFactory.capabilities(true), nativeVideoFactory.capabilities(false));
        QVERIFY(isHardwareH264(expected));
        host.setVideoFactory(nativeVideoFactory);
        viewer.setVideoFactory(nativeVideoFactory);
#else
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
#endif
        int captures = 0;
        bool blue = false;
        QSize captureSize(640, 360);
        PreviewSource source(host, [&] {
            ++captures;
            QImage image(captureSize, QImage::Format_RGB32);
            image.fill(blue ? Qt::blue : Qt::red);
            return image;
        });
        QVERIFY(host.startListening(0));
        QCOMPARE(captures, 0);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() || viewer.state() == Session::Idle, 15000);
        QVERIFY2(viewer.hasPreviewFrame(), qPrintable(host.status() + " / " + viewer.status()));
        QVERIFY(host.previewRequested());
        QVERIFY(viewer.previewAvailable());
        QCOMPARE(viewer.previewFrame().size(), QSize(640, 360));
        QVERIFY(viewer.previewFrame().pixelColor(50, 50).red() > 200);
        QVERIFY(viewer.details().videoReady);
        QCOMPARE(QString::fromStdString(viewer.details().videoCodec), QStringLiteral("H.264"));
        QVERIFY(viewer.details().hardwareVideo);
        QTRY_VERIFY(viewer.stats().fps.value_or(0) > 0);
        QTRY_VERIFY(viewer.stats().submitMs.has_value());
        QVERIFY(!viewer.stats().acquireMs.has_value());
#ifdef MINIREMOTE_WEBRTC_VIDEO
        QTRY_COMPARE(viewer.stats().route, SessionRoute::DirectUdp);
        QTRY_VERIFY(viewer.stats().downMbps.value_or(0) > 0);
        QTRY_VERIFY(viewer.stats().frameMs.has_value() && viewer.stats().lossPercent.has_value());
        QTRY_VERIFY(viewer.stats().videoMbps.value_or(0) > 0);
        QTRY_VERIFY(viewer.stats().encodeMs.has_value() && viewer.stats().decodeMs.has_value());
        QTRY_VERIFY(viewer.stats().sinkWaitMs.has_value() && viewer.stats().sinkReplaced.has_value());
        QTRY_VERIFY(viewer.stats().encoderWaitMs.has_value());
#else
        QVERIFY(viewer.stats().route == SessionRoute::Unknown);
        QVERIFY(!viewer.stats().lossPercent.has_value());
#endif
        blue = true;
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() && viewer.previewFrame().pixelColor(50, 50).blue() > 200, 3000);
        QVERIFY(viewer.requestQuality(1));
        QTRY_COMPARE(viewer.details().qualityIndex, 1);
        QCOMPARE(viewer.previewFrame().size(), captureSize);
        captureSize = QSize(1920, 1080);
        QTRY_COMPARE(viewer.previewFrame().size(), captureSize);
        QVERIFY(viewer.requestQuality(2));
        QTRY_COMPARE(viewer.details().qualityIndex, 2);
        QCOMPARE(host.videoQuality().fps, 60);
        QVERIFY(viewer.requestQuality(0));
        QTRY_COMPARE(viewer.previewFrame().size(), QSize(1280, 720));
        captureSize = QSize(640, 360);
        host.stopListening();
        const int stopped = captures;
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
        QVERIFY(!viewer.previewAvailable());
        QVERIFY(!viewer.stats().hasValues());
        QVERIFY(!viewer.details().available);
        QTest::qWait(150);
        QCOMPARE(captures, stopped);
        QVERIFY(host.startListening(0));
        blue = false;
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame() || viewer.state() == Session::Idle, 15000);
        QVERIFY2(viewer.hasPreviewFrame(), qPrintable(host.status() + " / " + viewer.status()));
        QVERIFY(viewer.previewFrame().pixelColor(50, 50).red() > 200);
        viewer.disconnectPeer();
        QCOMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
        QVERIFY(!viewer.previewAvailable());
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!host.previewRequested());
    }

    void authenticatedSystemAudioAndStop_data()
    {
        QTest::addColumn<bool>("input");
        QTest::newRow("read-only") << false;
        QTest::newRow("with-input") << true;
    }

    void authenticatedSystemAudioAndStop()
    {
        QFETCH(bool, input);
        QList<InputEvent> events;
        QTemporaryDir data;
        QVERIFY(data.isValid());
        std::atomic_int sent{0};
        std::atomic_int received{0};
        std::atomic_int pairs{0};
        std::atomic_bool fail{false};
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
#ifdef MINIREMOTE_WEBRTC_VIDEO
        host.setVideoFactory(nativeVideoFactory);
        viewer.setVideoFactory(nativeVideoFactory);
#else
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
#endif
        PreviewSource source(host, [] {
            QImage frame(320, 180, QImage::Format_RGB32);
            frame.fill(Qt::blue);
            return frame;
        });
        host.setAudioDriver([&](VideoPeer &peer, const QHostAddress &, const auto &active) -> QString {
            while (active()) {
                if (fail || !peer.sendAudio(test::AudioTone::generate(sent++)))
                    return "capture_failed";
                QThread::msleep(10);
            }
            return {};
        });
        viewer.setAudioDriver([&](VideoPeer &peer, const QHostAddress &, const auto &active) -> QString {
            test::AudioTone tone;
            while (active()) {
                AudioFrames::Block block{};
                if (!peer.readAudio(block))
                    return "playback_failed";
                ++received;
                tone.observe(block);
                pairs = tone.pairs;
                QThread::msleep(10);
            }
            return {};
        });
        QVERIFY(!host.shareSystemAudio());
        host.setShareSystemAudio(true);
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) { events.append(event); }));
        if (input)
            host.grantControl(true);
        QVERIFY(host.startListening(0));
        host.setShareSystemAudio(false);
        QVERIFY(host.shareSystemAudio());
        QCOMPARE(sent.load(), 0);
        QCOMPARE(received.load(), 0);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT((viewer.hasPreviewFrame() && pairs.load() > 0) || viewer.state() == Session::Idle, 15000);
        QVERIFY2(viewer.hasPreviewFrame() && pairs.load() > 0, qPrintable(host.status() + " / " + viewer.status()));
        QVERIFY(sent.load() > 0 && received.load() > 0);
        QCOMPARE(viewer.sendInput({InputEvent::KeyDown, 65}), input);
        if (input)
            QTRY_COMPARE(events.size(), 1);
        fail = true;
        QTRY_COMPARE(host.state(), Session::Idle);
        if (input) {
            QCOMPARE(events.size(), 2);
            QCOMPARE(events.last().type, InputEvent::ReleaseAll);
        } else {
            QVERIFY(events.isEmpty());
        }
        QCOMPARE(host.status(), QStringLiteral("capture_failed"));
        QTRY_COMPARE(viewer.state(), Session::Idle);
        const int stoppedSend = sent.load();
        const int stoppedReceive = received.load();
        host.stopListening();
        host.setShareSystemAudio(false);
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY_WITH_TIMEOUT(viewer.hasPreviewFrame(), 15000);
        QCOMPARE(sent.load(), stoppedSend);
        QCOMPARE(received.load(), stoppedReceive);
        viewer.disconnectPeer();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

#ifdef Q_OS_MACOS
    void macPlaybackPreservesStereoAndStopsOnCancellation()
    {
        const auto format = MacAudioPlayback::format();
        QCOMPARE(format.mFormatID, UInt32(kAudioFormatLinearPCM));
        QCOMPARE(format.mSampleRate, 48000.0);
        QCOMPARE(format.mChannelsPerFrame, 2u);
        QCOMPARE(format.mBitsPerChannel, 16u);
        QCOMPARE(format.mBytesPerFrame, 4u);
        QCOMPARE(format.mBytesPerPacket, 4u);
        QCOMPARE(format.mFramesPerPacket, 1u);
        QCOMPARE(format.mFormatFlags, UInt32(kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked));

        const QHostAddress local(QHostAddress::LocalHost);
        auto host = TestPeer::create(true, local, local, true, false, VideoCodec::H264Hardware);
        auto viewer = TestPeer::create(false, local, local, true, false, VideoCodec::H264Hardware);
        AudioFrames::Block samples{};
        for (int frame = 0; frame < AudioFrames::framesPerBlock; ++frame) {
            samples[frame * 2] = std::int16_t(frame);
            samples[frame * 2 + 1] = std::int16_t(-frame);
        }
        QVERIFY(host->sendAudio(samples));
        AudioFrames::Block output{};
        AudioStreamPacketDescription packet{};
        AudioQueueBuffer buffer(output.data(), sizeof(output), &packet, 1);
        bool active = true;
        MacAudioPlayback playback{*viewer, [&] { return active; }};
        QVERIFY(playback.fill(buffer));
        QCOMPARE(buffer.mAudioDataByteSize, 1920u);
        QVERIFY(output == samples);
        QVERIFY(host->sendAudio({}));
        QVERIFY(playback.fill(buffer));
        QVERIFY(output == AudioFrames::Block{});
        active = false;
        QVERIFY(!playback.fill(buffer));
        QCOMPARE(buffer.mAudioDataByteSize, 0u);
        QVERIFY(playback.error.isEmpty());
        QVERIFY(playSystemAudio(*viewer, local, playback.active).isEmpty());
    }

    void macPlaybackDoesNotReplayOnError()
    {
        TestPeer unavailable(false, VideoCodec::H264Hardware);
        MacAudioPlayback playback{unavailable, [] { return true; }};
        AudioFrames::Block output{};
        AudioStreamPacketDescription packet{};
        AudioQueueBuffer buffer(output.data(), sizeof(output), &packet, 1);
        buffer.mAudioDataByteSize = sizeof(output);
        QVERIFY(!playback.fill(buffer));
        QCOMPARE(buffer.mAudioDataByteSize, 0u);
        QVERIFY(!playback.error.isEmpty());
    }
#endif

    void unsupportedAudioDoesNotCapture()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        std::atomic_bool opened{false};
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        host.enablePreview();
        host.setAudioDriver([&](VideoPeer &, const QHostAddress &, const auto &) {
            opened = true;
            return QString{};
        });
        host.setShareSystemAudio(true);
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.status().contains(QStringLiteral("不支持系统声音")));
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!opened.load());
    }

    void asyncDesktopDeliversLatestFrameAndStopsOnFailure()
    {
        QScopedValueRollback<VideoCodecs> encoders(TestPeer::encoders, VideoCodec::H264Hardware);
        QScopedValueRollback<VideoCodecs> decoders(TestPeer::decoders, VideoCodec::H264Hardware);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        int reads = 0;
        int fps = 0;
        int opened = 0;
        LatestCapture latest;
        const auto start = LatestCapture::Clock::now();
        bool failed = false;
        std::weak_ptr<PreviewSource::Ready> producer;
        PreviewSource source(host, [&](PreviewSource::Ready ready) -> PreviewSource::Stream {
            ++opened;
            auto notify = std::make_shared<PreviewSource::Ready>(std::move(ready));
            producer = notify;
            return {[&, notify](QString &error, const VideoQuality &, CaptureTiming &timing) {
                        ++reads;
                        if (failed)
                            error = "desktop_failed";
                        return latest.take(timing, start + std::chrono::microseconds(994500));
                    },
                    [&](const VideoQuality &quality) { fps = quality.fps; },
                    [&] { return failed ? QStringLiteral("desktop_failed") : QString{}; }};
        });
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(fps, 30);
        QVERIFY(!producer.expired());
        QTest::qWait(80);
        QCOMPARE(reads, 0);
        auto busy = std::make_unique<miniremote::EncoderAvailability::Encoding>(TestPeer::encoder);
        int notifications = 0;
        const auto publish = [&](int n) {
            QImage image(32, 24, QImage::Format_RGB32);
            image.fill(n == 99 ? Qt::blue : Qt::red);
            if (latest.publish(image, {1401 + n, 3101 + n}, start + std::chrono::milliseconds(10 * n))) {
                ++notifications;
                (*producer.lock())();
            }
        };
        publish(0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCOMPARE(reads, 0);
        QVERIFY(!viewer.hasPreviewFrame());
        std::thread worker([&] {
            for (int n = 1; n < 100; ++n)
                publish(n);
            busy.reset();
        });
        worker.join();
        QCOMPARE(notifications, 1);
        QCOMPARE(reads, 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCOMPARE(reads, 1);
        QCoreApplication::sendPostedEvents(&viewer, QEvent::MetaCall);
        QVERIFY(viewer.hasPreviewFrame());
        QCOMPARE(viewer.previewFrame().pixelColor(0, 0), QColor(Qt::blue));
        QVERIFY(viewer.requestQuality(2));
        QTRY_COMPARE(fps, 60);
        QCOMPARE(opened, 1);
        QCOMPARE(reads, 1);
        QTRY_VERIFY(viewer.stats().captureQueueMs.has_value());
        QCOMPARE(viewer.stats().acquireMs.value_or(0), 1.5);
        QCOMPARE(viewer.stats().readbackMs.value_or(0), 3.2);
        QCOMPARE(viewer.stats().captureQueueMs.value_or(0), 4.5);
        QCOMPARE(viewer.stats().captureReplaced.value_or(0), 99);
        QTRY_VERIFY(!viewer.stats().captureQueueMs.has_value());
        QCOMPARE(viewer.state(), Session::Connected);
        QCOMPARE(reads, 1);
        busy = std::make_unique<miniremote::EncoderAvailability::Encoding>(TestPeer::encoder);
        failed = true;
        (*producer.lock())();
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(host.status(), QStringLiteral("desktop_failed"));
        QCOMPARE(reads, 1);
        busy.reset();
        QVERIFY(producer.expired());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        failed = false;
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(opened, 2);
        QCOMPARE(fps, 30);
        (*producer.lock())();
        host.stopListening();
        QVERIFY(producer.expired());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCOMPARE(reads, 1);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
    }

    void textureCaptureFallsBackAndReleasesAcrossReconnect()
    {
        QScopedValueRollback<VideoCodecs> encoders(TestPeer::encoders, VideoCodec::H264Hardware);
        QScopedValueRollback<VideoCodecs> decoders(TestPeer::decoders, VideoCodec::H264Hardware);
        QScopedValueRollback<decltype(TestPeer::textureSink)> sink(TestPeer::textureSink);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        CaptureFrame held;
        int submitted = 0;
        TestPeer::textureSink = [&](const CaptureFrame &frame) {
            ++submitted;
            held = frame;
            return submitted != 2;
        };
        std::weak_ptr<PreviewSource::Ready> producer;
        std::shared_ptr<TextureRoute> path;
        std::weak_ptr<int> lease;
        PreviewSource source(host, [&](PreviewSource::Ready ready) -> PreviewSource::Stream {
            path = std::make_shared<TextureRoute>();
            auto notify = std::make_shared<PreviewSource::Ready>(std::move(ready));
            producer = notify;
            return {[&, notify](QString &, const VideoQuality &, CaptureTiming &) -> CaptureFrame {
                        if (path->enabled()) {
                            auto texture = std::make_shared<int>(42);
                            lease = texture;
                            return {texture, QSize(320, 180), path};
                        }
                        QImage fallback(320, 180, QImage::Format_RGB32);
                        fallback.fill(Qt::green);
                        return fallback;
                    }, [](const VideoQuality &) {}};
        });
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(!producer.expired());
        (*producer.lock())();
        QTRY_COMPARE(submitted, 1);
        QVERIFY(held.pixels.isNull());
        QCOMPARE(held.target, QSize(320, 180));
        QCOMPARE(held.texture.get(), static_cast<void *>(lease.lock().get()));
        host.disconnectPeer();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(producer.expired());
        QVERIFY(!lease.expired());
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(!producer.expired());
        held.route->fallback("late_failure");
        held = {};
        QVERIFY(lease.expired());
        QVERIFY(path->enabled());
        (*producer.lock())();
        QTRY_COMPARE(submitted, 2);
        QVERIFY(!path->enabled());
        path->encoded();
        QVERIFY(!path->enabled());
        (*producer.lock())();
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QCOMPARE(viewer.previewFrame().pixelColor(0, 0), QColor(Qt::green));
        QCOMPARE(submitted, 2);
        QCOMPARE(host.state(), Session::Connected);
        QVERIFY(host.hardwareEncoding());
    }

    void encoderWakeupDoesNotCrossSessions()
    {
        QScopedValueRollback<VideoCodecs> encoders(TestPeer::encoders, VideoCodec::H264Hardware);
        QScopedValueRollback<VideoCodecs> decoders(TestPeer::decoders, VideoCodec::H264Hardware);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        int reads = 0;
        int opened = 0;
        std::weak_ptr<PreviewSource::Ready> producer;
        PreviewSource source(host, [&](PreviewSource::Ready ready) -> PreviewSource::Stream {
            ++opened;
            auto notify = std::make_shared<PreviewSource::Ready>(std::move(ready));
            producer = notify;
            return {[&, notify](QString &, const VideoQuality &, CaptureTiming &) {
                        ++reads;
                        QImage image(32, 24, QImage::Format_RGB32);
                        image.fill(Qt::green);
                        return image;
                    }, [](const VideoQuality &) {}};
        });
        QVERIFY(host.startListening(0));
        QSignalSpy resumes(&host, &Session::resumeCapture);
        for (int round = 1; round <= 2; ++round) {
            viewer.connectTo(host.deviceId(), host.temporaryPassword());
            QTRY_COMPARE(opened, round);
            auto busy = std::make_unique<miniremote::EncoderAvailability::Encoding>(TestPeer::encoder);
            (*producer.lock())();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            QCOMPARE(reads, 0);
            if (round == 1)
                busy.reset(); // wakeup queued but not yet delivered
            host.disconnectPeer();
            busy.reset(); // second round finishes encoding after peer destruction
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QVERIFY(producer.expired());
            QCOMPARE(resumes.count(), 0);
            QCOMPARE(reads, 0);
        }
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(opened, 3);
        (*producer.lock())();
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QCOMPARE(reads, 1);
        QCOMPARE(viewer.previewFrame().pixelColor(0, 0), QColor(Qt::green));
    }

    void inputBurstDrainsWithoutTimerAndHonorsRevocation()
    {
        QTemporaryDir data;
        QList<InputEvent> events;
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        PreviewSource source(host, [] { return QImage(32, 24, QImage::Format_RGB32); });
        QVERIFY(host.setInputReceiver([&](const InputEvent &event) { events.append(event); }));
        host.grantControl(true);
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        for (quint16 i = 0; i < 64; ++i)
            QVERIFY(viewer.sendInput({InputEvent::Move, 0, i, 456}));
        QVERIFY(viewer.sendInput({InputEvent::ButtonDown, 1, 123, 456}));
        QVERIFY(viewer.sendInput({InputEvent::ButtonUp, 1, 123, 456}));
        QVERIFY(events.isEmpty());
        QCoreApplication::sendPostedEvents(&host, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(&host, QEvent::MetaCall);
        QCOMPARE(events.size(), 66);
        QCOMPARE(events.at(63).horizontal, 63);
        QCOMPARE(events.at(64).type, InputEvent::ButtonDown);
        QCOMPARE(events.at(65).type, InputEvent::ButtonUp);
        QVERIFY(viewer.sendInput({InputEvent::KeyDown, 65}));
        host.setControlAllowed(false);
        QCoreApplication::sendPostedEvents(&host, QEvent::MetaCall);
        QCOMPARE(events.size(), 67);
        QCOMPARE(events.last().type, InputEvent::ReleaseAll);
        host.stopListening();
    }

    void captureFailureReleasesSourceBeforeReconnect()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        host.setVideoFactory(TestPeer::factory);
        viewer.setVideoFactory(TestPeer::factory);
        int opened = 0;
        int reads = 0;
        bool fail = false;
        std::weak_ptr<int> active;
        PreviewSource source(host, [&](PreviewSource::Ready) -> PreviewSource::Stream {
            auto generation = std::make_shared<int>(++opened);
            active = generation;
            return {[&, generation](QString &error, const VideoQuality &, CaptureTiming &) {
                ++reads;
                if (fail) {
                    error = "capture_error";
                    return QImage{};
                }
                QImage frame(32, 24, QImage::Format_RGB32);
                frame.fill(*generation == 1 ? Qt::red : Qt::blue);
                return frame;
            }, {}};
        });
        QVERIFY(host.startListening(0));
        QCOMPARE(opened, 0);
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QCOMPARE(viewer.previewFrame().pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(opened, 1);
        QVERIFY(!active.expired());
        fail = true;
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(host.status(), QStringLiteral("capture_error"));
        QVERIFY(active.expired());
        const int stopped = reads;
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
        QTest::qWait(100);
        QCOMPARE(reads, stopped);
        fail = false;
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_VERIFY(viewer.hasPreviewFrame());
        QCOMPARE(opened, 2);
        QCOMPARE(viewer.previewFrame().pixelColor(0, 0), QColor(Qt::blue));
        host.stopListening();
        QVERIFY(active.expired());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.hasPreviewFrame());
    }

    void mismatchedTransportDoesNotCapture_data()
    {
        QTest::addColumn<bool>("rtcHost");
        QTest::newRow("legacy-viewer") << true;
        QTest::newRow("legacy-host") << false;
    }

    void mismatchedTransportDoesNotCapture()
    {
        QFETCH(bool, rtcHost);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
        (rtcHost ? host : viewer).setVideoFactory(TestPeer::factory);
        int captures = 0;
        PreviewSource source(host, [&] {
            ++captures;
            return QImage{};
        });
        QVERIFY(host.startListening(0));
        viewer.connectTo(host.deviceId(), host.temporaryPassword());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.status().contains(QStringLiteral("版本不匹配")));
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(captures, 0);
        QVERIFY(!viewer.hasPreviewFrame());
    }

    void signatureBindsVideoDescription()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const auto identity = Identity::load(data.filePath("video.pem"));
        Transcript transcript;
        transcript.session = randomBytes(IdBytes);
        transcript.attempt = randomBytes(IdBytes);
        const QByteArray sdp = "a=fingerprint:sha-256 test\r\na=candidate:1 1 udp 1 127.0.0.1 55000 typ host\r\n";
        const VideoProfile profile{VideoCodec::H264Hardware};
        const auto signature = identity.sign(transcript.videoBytes("offer", 1, sdp, profile));
        auto valid = [&](const QString &type, int sequence, const QByteArray &description) {
            return Identity::verify(identity.publicKey, transcript.videoBytes(type, sequence, description, profile), signature);
        };
        QVERIFY(valid("offer", 1, sdp));
        for (const auto &other : {VideoProfile{VideoCodec::H265Main41}, VideoProfile{VideoCodec::H264High51},
                                  VideoProfile{profile.codec, true}, VideoProfile{profile.codec, false, true}}) {
            QVERIFY(other.name() != profile.name());
            QVERIFY(!Identity::verify(identity.publicKey, transcript.videoBytes("offer", 1, sdp, other), signature));
        }
        for (const bool audio : {false, true}) {
            const auto mouseOnly = transcript.videoBytes("offer", 1, sdp, {profile.codec, audio, true});
            const auto keyboard = transcript.videoBytes("offer", 1, sdp, {profile.codec, audio, true, true});
            QVERIFY(!Identity::verify(identity.publicKey, keyboard, identity.sign(mouseOnly)));
        }
        QVERIFY(!valid("answer", 1, sdp));
        QVERIFY(!valid("offer", 2, sdp));
        QVERIFY(!valid("offer", 1, sdp + " "));
        transcript.attempt = randomBytes(IdBytes);
        QVERIFY(!valid("offer", 1, sdp));
    }
};

QTEST_GUILESS_MAIN(VideoTest)
#include "M1VideoTest.moc"
