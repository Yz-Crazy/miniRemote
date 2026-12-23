#include "PreviewItem.h"
#include "media/PreviewCodec.h"
#include "media/PreviewSource.h"
#include "session/Session.h"

#if defined(Q_OS_WIN) && defined(MINIREMOTE_WEBRTC_VIDEO)
#include "media/windows/SystemAudio.h"
#endif

#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <optional>
#include <utility>

static int checkStartup(QGuiApplication &app, QQuickWindow *window, const remote::Session &session)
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
    QObject::connect(&timeout, &QTimer::timeout, &app, &QCoreApplication::quit);
    QObject::connect(window, &QQuickWindow::frameSwapped, &timeout, [&] {
        swapped = true;
        app.quit();
    }, Qt::QueuedConnection);
    timeout.start(10000);
    window->update();
    const int result = app.exec();
    if (!swapped) {
        qCritical("No Qt Quick frame swap before exit.");
        return EXIT_FAILURE;
    }
    return result;
}

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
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
    const bool smoke = app.arguments().contains("--smoke-test");
    std::optional<QTemporaryDir> profile;
    if (smoke && !profile.emplace().isValid()) {
        qCritical("Cannot create temporary startup test profile.");
        return EXIT_FAILURE;
    }
    remote::Session session(mode, smoke ? profile->path()
                                        : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
#ifdef MINIREMOTE_WEBRTC_VIDEO
    session.setVideoFactory(remote::createVideoPeer);
#ifdef Q_OS_WIN
    session.setAudioDriver(mode == remote::Session::Host ? remote::captureSystemAudio : remote::playSystemAudio);
#endif
#endif
    remote::PreviewSource::OpenStream capture;
    QString previewDescription;
    if (mode == remote::Session::Host)
        capture = remote::PreviewSource::forHost(smoke || app.arguments().contains("--test-picture"), previewDescription);
    remote::PreviewSource previewSource(session, std::move(capture));
    qmlRegisterUncreatableType<remote::Session>("MiniRemote.Session", 1, 0, "Session",
                                               "The application owns its session.");
    qmlRegisterType<PreviewItem>("MiniRemote.Session", 1, 0, "PreviewItem");
    QQuickStyle::setStyle("Basic");
    QQmlApplicationEngine engine;
    QVariantMap properties{{"session", QVariant::fromValue(&session)}, {"monospaceFamily", monospace}};
    if (mode == remote::Session::Host)
        properties.insert("previewDescription", previewDescription);
    engine.setInitialProperties(properties);
    engine.loadFromModule(QStringLiteral(REMOTE_QML_MODULE), "Main");
    if (engine.rootObjects().isEmpty())
        return EXIT_FAILURE;
    if (smoke)
        return checkStartup(app, qobject_cast<QQuickWindow *>(engine.rootObjects().first()), session);
    return app.exec();
}
