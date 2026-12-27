#include "PreviewItem.h"
#include "SessionPresentation.h"
#include "media/PreviewCodec.h"
#include "media/PreviewSource.h"
#include "session/Session.h"

#if defined(Q_OS_WIN) && defined(MINIREMOTE_WEBRTC_VIDEO)
#include "windows/input/WindowsInput.h"
#include "windows/media/DxgiDesktop.h"
#include "windows/media/SystemAudio.h"
#elif defined(Q_OS_MACOS) && defined(MINIREMOTE_WEBRTC_VIDEO)
#include "apple/media/SystemAudio.h"
#endif

#include <QElapsedTimer>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

static void logStartup(const QElapsedTimer &clock, const char *stage)
{
    if (clock.isValid())
        qInfo("startup role=%s stage=%s elapsed_ms=%lld", REMOTE_ROLE, stage, clock.elapsed());
}

static int checkStartup(QGuiApplication &app, QQuickWindow *window, const remote::Session &session,
                        const QElapsedTimer &clock)
{
    if (!window || !window->isVisible() || !session.ready() || session.listening()
        || session.state() != remote::Session::Idle) {
        qCritical("Expected a visible window and an idle, ready session without a listener.");
        return EXIT_FAILURE;
    }
#ifdef Q_OS_WIN
    if (QSslSocket::activeBackend() != "openssl") {
        qCritical("Expected the OpenSSL TLS backend.");
        return EXIT_FAILURE;
    }
#elif defined(Q_OS_MACOS) && defined(MINIREMOTE_WEBRTC_VIDEO)
    if (session.audioSupported() != (std::string_view(REMOTE_ROLE) == "viewer")) {
        qCritical("Expected system audio playback on the macOS viewer only.");
        return EXIT_FAILURE;
    }
#endif
    QImage picture(64, 36, QImage::Format_RGB32);
    picture.fill(Qt::blue);
    if (remote::decodePreview(remote::encodePreview(picture)).size() != picture.size()) {
        qCritical("JPEG preview round trip failed.");
        return EXIT_FAILURE;
    }

    bool swapped = false;
    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setTimerType(Qt::PreciseTimer);
    // End the smoke-test event loop on the GUI thread even if a window rejects a close request.
    QObject::connect(&timeout, &QTimer::timeout, &app, [&] {
        logStartup(clock, "frame_timeout");
        app.exit(EXIT_FAILURE);
    });
    QObject::connect(window, &QQuickWindow::frameSwapped, &timeout, [&] {
        if (!timeout.isActive())
            return;
        timeout.stop();
        swapped = true;
        logStartup(clock, "frame_swapped");
        app.exit(EXIT_SUCCESS);
    }, Qt::QueuedConnection);
    logStartup(clock, "waiting_for_frame");
    timeout.start(10000);
    window->update();
    const int result = app.exec();
    logStartup(clock, "event_loop_exited");
    if (!swapped) {
        qCritical("No Qt Quick frame swap before exit.");
        return EXIT_FAILURE;
    }
    return result;
}

int main(int argc, char *argv[])
{
    const bool smoke = std::any_of(argv + 1, argv + argc, [](const char *arg) {
        return std::string_view(arg) == "--smoke-test";
    });
    QElapsedTimer startup;
    if (smoke) {
        startup.start();
        logStartup(startup, "main");
    }
    QGuiApplication app(argc, argv);
    logStartup(startup, "gui_ready");
#ifdef Q_OS_WIN
    if (!QSslSocket::setActiveBackend("openssl"))
        qWarning("The OpenSSL TLS backend could not be selected.");
#endif
    const QString role = QStringLiteral(REMOTE_ROLE);
    app.setApplicationName("miniRemote-" + role);
    app.setApplicationDisplayName("miniRemote");
    app.setApplicationVersion("0.1.0");
    if (QFontDatabase::hasFamily("Inter")) {
        auto font = app.font();
        font.setFamily("Inter");
        app.setFont(font);
    }
    const auto monospace = QFontDatabase::hasFamily("IBM Plex Mono")
                           ? QStringLiteral("IBM Plex Mono")
                           : QFontDatabase::systemFont(QFontDatabase::FixedFont).family();

    const auto mode = role == "host" ? remote::Session::Host : remote::Session::Viewer;
    std::optional<QTemporaryDir> profile;
    if (smoke && !profile.emplace().isValid()) {
        qCritical("Cannot create temporary startup test profile.");
        return EXIT_FAILURE;
    }
    logStartup(startup, "creating_session");
    remote::Session session(mode, smoke ? profile->path()
                                        : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    SessionPresentation presentation(session);
#ifdef MINIREMOTE_WEBRTC_VIDEO
#ifdef MINIREMOTE_NATIVE_DXGI
    session.setVideoFactory(remote::nativeVideoFactory, remote::Session::ViewerVideo::HardwareH264Only);
#else
    session.setVideoFactory(remote::nativeVideoFactory);
#endif
#ifdef Q_OS_WIN
    session.setAudioDriver(mode == remote::Session::Host ? remote::captureSystemAudio : remote::playSystemAudio);
#elif defined(Q_OS_MACOS)
    if (mode == remote::Session::Viewer)
        session.setAudioDriver(remote::playSystemAudio);
#endif
#endif
    remote::PreviewSource::OpenStream capture;
    QString previewDescription;
    if (mode == remote::Session::Host) {
        const bool testPicture = smoke || app.arguments().contains("--test-picture");
        remote::PreviewSource::OpenDesktop openDesktop;
#if defined(Q_OS_WIN) && defined(MINIREMOTE_WEBRTC_VIDEO)
        openDesktop = [](remote::PreviewSource::Ready ready, bool hardware) {
            return remote::openDxgiDesktop(std::move(ready), hardware);
        };
#endif
        capture = remote::PreviewSource::forHost(session, testPicture, previewDescription, std::move(openDesktop));
#if defined(Q_OS_WIN) && defined(MINIREMOTE_WEBRTC_VIDEO)
        if (capture && !testPicture)
            remote::installWindowsInput(session);
#endif
    }
    remote::PreviewSource previewSource(session, std::move(capture));
    qmlRegisterUncreatableType<SessionPresentation>("MiniRemote.Session", 1, 0, "Session",
                                                      "The application owns its session.");
    qmlRegisterType<PreviewItem>("MiniRemote.Session", 1, 0, "PreviewItem");
    QQuickStyle::setStyle("Basic");
    QQmlApplicationEngine engine;
    QVariantMap properties{{"presentation", QVariant::fromValue(&presentation)},
                           {"monospaceFamily", monospace}};
    if (mode == remote::Session::Host)
        properties.insert("previewDescription", previewDescription);
    engine.setInitialProperties(properties);
    logStartup(startup, "loading_qml");
    engine.loadFromModule(QStringLiteral(REMOTE_QML_MODULE), "Main");
    logStartup(startup, "qml_loaded");
    if (engine.rootObjects().isEmpty())
        return EXIT_FAILURE;
    if (smoke)
        return checkStartup(app, qobject_cast<QQuickWindow *>(engine.rootObjects().first()), session, startup);
    return app.exec();
}
