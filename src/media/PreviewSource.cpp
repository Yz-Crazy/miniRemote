#include "PreviewSource.h"

#include "PreviewCodec.h"
#include "session/Session.h"

#if defined(Q_OS_WIN) && defined(MINIREMOTE_WEBRTC_VIDEO)
#include "windows/DxgiDesktop.h"
#endif

#include <QGuiApplication>
#include <QPainter>
#include <QScreen>

#include <utility>

namespace remote {

PreviewSource::OpenStream PreviewSource::forHost(bool testPicture, QString &description)
{
    if (testPicture) {
        description = QCoreApplication::translate("PreviewSource", "测试画面");
        auto picture = [frameNumber = 0u](QString &) mutable {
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
        return [picture] { return picture; };
    }
#if defined(Q_OS_WIN) && defined(MINIREMOTE_WEBRTC_VIDEO)
    description = QCoreApplication::translate("PreviewSource", "主屏幕（DXGI）");
    return openDxgiDesktop;
#elif defined(Q_OS_WIN)
    description = QCoreApplication::translate("PreviewSource", "主屏幕");
    auto desktop = [](QString &) {
        auto *const screen = QGuiApplication::primaryScreen();
        return screen ? screen->grabWindow(0).toImage() : QImage{};
    };
    return [desktop] { return desktop; };
#else
    description.clear();
    return {};
#endif
}

PreviewSource::PreviewSource(Session &session, Capture capture)
    : PreviewSource(session, capture ? OpenStream([capture = std::move(capture)] {
          return [capture](QString &) { return capture(); };
      }) : OpenStream{})
{
}

PreviewSource::PreviewSource(Session &session, OpenStream open)
{
    if (!open)
        return;
    session.enablePreview();
    timer_.setInterval(session.usesVideo() ? 34 : PreviewIntervalMs);
    timer_.setTimerType(Qt::PreciseTimer);
    QObject::connect(&session, &Session::stopCapture, &timer_, [this] {
        timer_.stop();
        stream_ = {};
    });
    QObject::connect(&session, &Session::changed, &timer_, [this, &session, open = std::move(open)] {
        if (session.previewRequested() && !timer_.isActive()) {
            stream_ = open();
            if (!stream_) {
                session.captureFailed(QCoreApplication::translate("PreviewSource", "无法打开画面来源。"));
                return;
            }
            timer_.start();
        }
    });
    QObject::connect(&timer_, &QTimer::timeout, &session, [this, &session] {
        if (!session.canSendPreview())
            return;
        QString error;
        const auto frame = stream_(error);
        if (!error.isEmpty())
            session.captureFailed(error);
        else if (session.usesVideo())
            session.submitVideo(frame);
        else
            session.sendPreview(encodePreview(frame));
    });
}

} // namespace remote
