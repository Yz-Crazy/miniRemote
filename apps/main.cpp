#include "PreviewItem.h"
#include "media/PreviewSource.h"
#include "session/Session.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QSslSocket>
#include <QStandardPaths>

#include <utility>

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
    remote::Session session(mode, QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    remote::PreviewSource::Capture capture;
    QString previewDescription;
    if (mode == remote::Session::Host)
        capture = remote::PreviewSource::forHost(app.arguments().contains("--test-picture"), previewDescription);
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
    return app.exec();
}
