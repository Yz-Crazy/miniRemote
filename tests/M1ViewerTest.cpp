#include "PreviewItem.h"
#include "media/PreviewSource.h"
#include "session/Session.h"

#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QtTest>

using namespace remote;

class ViewerTest : public QObject {
    Q_OBJECT

private slots:
    void sessionWindowLifecycle()
    {
#ifdef Q_OS_WIN
        QVERIFY(QSslSocket::setActiveBackend("openssl"));
#endif
        QTemporaryDir data;
        QVERIFY(data.isValid());
        Session host(Session::Host, data.filePath("host"));
        Session viewer(Session::Viewer, data.filePath("viewer"));
#ifdef MINIREMOTE_WEBRTC_VIDEO
        host.setVideoFactory(createVideoPeer);
        viewer.setVideoFactory(createVideoPeer);
#endif
        bool blue = false;
        PreviewSource source(host, [&] {
            QImage picture(640, 360, QImage::Format_RGB32);
            picture.fill(blue ? Qt::blue : Qt::red);
            return picture;
        });
        QVERIFY2(host.startListening(0), qPrintable(host.status()));
        qmlRegisterUncreatableType<Session>("MiniRemote.Session", 1, 0, "Session", "Owned by the application");
        qmlRegisterType<PreviewItem>("MiniRemote.Session", 1, 0, "PreviewItem");
        QQuickStyle::setStyle("Basic");
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"session", QVariant::fromValue(&viewer)}, {"monospaceFamily", "Monospace"}});
        engine.load(QUrl("qrc:/viewer/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *mainWindow = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(mainWindow && mainWindow->isVisible());
        auto *sessionWindow = mainWindow->findChild<QQuickWindow *>("sessionWindow");
        QVERIFY(sessionWindow && !sessionWindow->isVisible());
        QVERIFY(!sessionWindow->transientParent());
        auto *preview = sessionWindow->findChild<PreviewItem *>();
        QVERIFY(preview && preview->frame().isNull());
        auto *device = mainWindow->findChild<QQuickItem *>("deviceIdField");
        auto *password = mainWindow->findChild<QQuickItem *>("passwordField");
        auto *request = mainWindow->findChild<QQuickItem *>("connectButton");
        auto *stop = sessionWindow->findChild<QQuickItem *>("endSessionButton");
        QVERIFY(device && password && request && stop);
        QVERIFY(device->setProperty("text", host.deviceId()));
        QSignalSpy visibility(sessionWindow, &QWindow::visibleChanged);
        auto wrong = host.temporaryPassword();
        QVERIFY(!wrong.isEmpty());
        wrong[0] = wrong[0] == u'A' ? u'B' : u'A';
        viewer.connectTo(host.deviceId(), wrong);
        QCOMPARE(viewer.state(), Session::Verifying);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(visibility.isEmpty());
        for (int attempt = 0; attempt < 3; ++attempt) {
            blue = attempt == 1;
            QVERIFY(password->setProperty("text", host.temporaryPassword()));
            QVERIFY(request->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(request, "click"));
            QVERIFY(password->property("text").toString().isEmpty());
            QTRY_VERIFY_WITH_TIMEOUT(sessionWindow->isVisible(), 5000);
            QCOMPARE(viewer.state(), Session::Connected);
            QVERIFY(mainWindow->isVisible());
            QTRY_VERIFY_WITH_TIMEOUT(!preview->frame().isNull(), 15000);
            QCOMPARE(preview->frameSize(), QSize(640, 360));
            const auto color = preview->frame().pixelColor(50, 50);
            QVERIFY((blue ? color.blue() : color.red()) > 200);
            QTRY_VERIFY(sessionWindow->isExposed());
            sessionWindow->resize(640, 540);
            QTRY_COMPARE(sessionWindow->size(), QSize(640, 540));
            QTRY_VERIFY(preview->height() > 400);
            const auto rendered = sessionWindow->grabWindow();
            QVERIFY(!rendered.isNull());
            const auto center = rendered.pixelColor(rendered.rect().center());
            QVERIFY((blue ? center.blue() : center.red()) > 200);
            const auto bottom = rendered.pixelColor(rendered.width() / 2, rendered.height() - 10);
            QVERIFY(bottom.red() < 50 && bottom.blue() < 50);
            if (attempt == 0)
                QVERIFY(sessionWindow->close());
            else if (attempt == 1)
                QVERIFY(QMetaObject::invokeMethod(stop, "click"));
            else
                host.stopListening();
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(!sessionWindow->isVisible());
            QVERIFY(preview->frame().isNull());
            QVERIFY(mainWindow->isVisible());
            QVERIFY(password->isEnabled());
        }
    }
};

QTEST_MAIN(ViewerTest)
#include "M1ViewerTest.moc"
