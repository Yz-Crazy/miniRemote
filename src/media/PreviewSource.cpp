#include "PreviewSource.h"

#include "PreviewCodec.h"
#include "session/Session.h"

#include <QGuiApplication>
#include <QPainter>
#include <QScreen>

#include <utility>

namespace remote {

PreviewSource::Capture PreviewSource::forHost(bool testPicture, QString &description)
{
    if (testPicture) {
        description = QCoreApplication::translate("PreviewSource", "测试画面");
        return [frameNumber = 0u]() mutable {
            ++frameNumber;
            QImage image(640, 360, QImage::Format_RGB32);
            image.fill(QColor("#15202b"));
            QPainter painter(&image);
            painter.fillRect(int(frameNumber % 35) * 16, 148, 80, 80, QColor("#40d8ad"));
            painter.setPen(Qt::white);
            painter.setFont(QFont(QFont().family(), 20));
            painter.drawText(image.rect().adjusted(32, 32, -32, -32), Qt::AlignTop,
                             QString("miniRemote test picture: %1").arg(frameNumber));
            return image;
        };
    }
#ifdef Q_OS_WIN
    description = QCoreApplication::translate("PreviewSource", "主屏幕");
    return [] {
        auto *const screen = QGuiApplication::primaryScreen();
        return screen ? screen->grabWindow(0).toImage() : QImage{};
    };
#else
    description.clear();
    return {};
#endif
}

PreviewSource::PreviewSource(Session &session, Capture capture) : capture_(std::move(capture))
{
    if (!capture_)
        return;
    session.enablePreview();
    timer_.setInterval(session.usesVideo() ? 34 : PreviewIntervalMs);
    timer_.setTimerType(Qt::PreciseTimer);
    QObject::connect(&session, &Session::changed, &timer_, [this, &session] {
        if (!session.previewRequested())
            timer_.stop();
        else if (!timer_.isActive())
            timer_.start();
    });
    QObject::connect(&timer_, &QTimer::timeout, &session, [this, &session] {
        if (!session.canSendPreview())
            return;
        if (session.usesVideo())
            session.submitVideo(capture_());
        else
            session.sendPreview(encodePreview(capture_()));
    });
}

} // namespace remote
