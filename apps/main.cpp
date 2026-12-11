#include "session/Session.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QStandardPaths>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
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
    qmlRegisterUncreatableType<remote::Session>("MiniRemote.Session", 1, 0, "Session",
                                               "The application owns its session.");
    QQuickStyle::setStyle("Basic");
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{"session", QVariant::fromValue(&session)},
                                 {"monospaceFamily", monospace}});
    engine.loadFromModule(QStringLiteral(REMOTE_QML_MODULE), "Main");
    if (engine.rootObjects().isEmpty())
        return EXIT_FAILURE;
    return app.exec();
}
