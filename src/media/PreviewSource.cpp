#include "PreviewSource.h"

#include "MediaWakeup.h"
#include "PreviewCodec.h"
#include "session/Session.h"

#include <QGuiApplication>
#include <QPainter>
#include <QScreen>
#include <QSet>

#include <memory>
#include <utility>

namespace remote {

namespace {

struct TestPointer {
    QPoint position;
    bool visible = false;
    int buttons = 0;
    int wheel = 0;
    QSet<qint16> heldKeys;

    void receive(const InputEvent &event)
    {
        switch (event.type) {
        case InputEvent::BeginRelative:
            buttons = wheel = 0;
            position = {32768, 32768};
            visible = true;
            return;
        case InputEvent::ReleaseAll:
            *this = {};
            return;
        case InputEvent::KeyDown: heldKeys.insert(event.value); return;
        case InputEvent::KeyUp: heldKeys.remove(event.value); return;
        case InputEvent::ButtonDown: buttons |= 1 << (event.value - 1); break;
        case InputEvent::ButtonUp: buttons &= ~(1 << (event.value - 1)); break;
        case InputEvent::Wheel: wheel = event.value; break;
        case InputEvent::Move: break;
        default: return;
        }
        visible = true;
        if (event.relative) {
            position = {qBound(0, position.x() + event.horizontal, 65535),
                        qBound(0, position.y() + event.vertical, 65535)};
        } else {
            position = {event.horizontal, event.vertical};
        }
    }

    void draw(QPainter &painter, const QRect &area) const
    {
        if (!heldKeys.isEmpty()) {
            painter.fillRect(32, 90, 16, 16, Qt::green);
            painter.drawText(60, 106, QString("keys held: %1").arg(heldKeys.size()));
        }
        if (!visible)
            return;
        const QPoint center(qRound(position.x() * (area.width() - 1) / 65535.),
                            qRound(position.y() * (area.height() - 1) / 65535.));
        painter.drawText(area.adjusted(32, 32, -32, -32), Qt::AlignBottom,
                         QString("buttons: %1   wheel: %2").arg(buttons).arg(wheel));
        painter.setBrush(buttons ? Qt::yellow : Qt::cyan);
        painter.drawEllipse(center, 10, 10);
    }
};

}

PreviewSource::OpenStream PreviewSource::forHost(Session &session, bool testPicture, QString &description,
                                                 OpenDesktop openDesktop [[maybe_unused]])
{
    if (testPicture) {
        session.setCaptureMethod("test");
        description = QCoreApplication::translate("PreviewSource", "测试画面");
        const auto pointer = std::make_shared<TestPointer>();
        QObject::connect(&session, &Session::changed, &session, [&session, pointer] {
            if (session.controlAllowed() && !session.listening())
                session.setInputReceiver([pointer](const InputEvent &event) { pointer->receive(event); });
        });
        auto picture = [pointer, rtc = session.usesVideo(), frameNumber = 0u]
                       (QString &, const VideoQuality &quality, CaptureTiming &) mutable {
            ++frameNumber;
            const QRect canvas(0, 0, 640, 360);
            const QSize size(quality.limit.width, quality.limit.height);
            QImage image(rtc ? size : canvas.size(), QImage::Format_RGB32);
            image.fill(QColor("#15202b"));
            QPainter painter(&image);
            painter.scale(double(image.width()) / canvas.width(), double(image.height()) / canvas.height());
            painter.fillRect(int(frameNumber % 35) * 16, 148, 80, 80, QColor("#40d8ad"));
            painter.setPen(Qt::white);
            painter.setFont(QFont(QFont().family(), 20));
            painter.drawText(canvas.adjusted(32, 32, -32, -32), Qt::AlignTop,
                             QString("miniRemote test picture: %1").arg(frameNumber));
            pointer->draw(painter, canvas);
            return image;
        };
        return [picture](Ready) { return Stream{picture, {}}; };
    }
#if defined(Q_OS_WIN)
    if (openDesktop) {
        session.setCaptureMethod("dxgi");
        description = QCoreApplication::translate("PreviewSource", "主屏幕（DXGI）");
        return [&session, openDesktop = std::move(openDesktop)](Ready ready) {
            return openDesktop(std::move(ready), session.hardwareEncoding());
        };
    }
    session.setCaptureMethod("qscreen");
    description = QCoreApplication::translate("PreviewSource", "主屏幕");
    auto desktop = [](QString &, const VideoQuality &, CaptureTiming &) {
        auto *const screen = QGuiApplication::primaryScreen();
        return screen ? screen->grabWindow(0).toImage() : QImage{};
    };
    return [desktop](Ready) { return Stream{desktop, {}}; };
#else
    description.clear();
    return {};
#endif
}

PreviewSource::PreviewSource(Session &session, Capture capture)
    : PreviewSource(session, capture ? OpenStream([capture = std::move(capture)](Ready) {
          return Stream{[capture](QString &, const VideoQuality &, CaptureTiming &) { return capture(); }, {}};
      }) : OpenStream{})
{
}

PreviewSource::PreviewSource(Session &session, OpenStream open)
{
    if (!open)
        return;
    session.enablePreview();
    timer_.setInterval(std::chrono::milliseconds(PreviewIntervalMs));
    timer_.setTimerType(Qt::PreciseTimer);
    QObject::connect(&session, &Session::stopCapture, &timer_, [this] {
        timer_.stop();
        stream_ = {};
    });
    QObject::connect(&session, &Session::resumeCapture, &timer_, [this, &session] { deliver(session); });
    QObject::connect(&session, &Session::changed, &timer_, [this, &session, open = std::move(open)] {
        if (!session.previewRequested())
            return;
        if (!stream_.take) {
            stream_ = open(mediaWakeup(timer_, [this, &session] { deliver(session); }));
            if (!stream_.take) {
                session.captureFailed(QCoreApplication::translate("PreviewSource", "无法打开画面来源。"));
                return;
            }
        }
        if (stream_.setQuality) {
            stream_.setQuality(session.videoQuality());
            return;
        }
        if (session.usesVideo() && timer_.interval() != session.videoQuality().interval())
            timer_.setInterval(session.videoQuality().interval());
        if (!timer_.isActive())
            timer_.start();
    });
    QObject::connect(&timer_, &QChronoTimer::timeout, &session, [this, &session] { deliver(session); });
}

void PreviewSource::deliver(Session &session)
{
    if (!stream_.take)
        return;
    if (!session.canTakeCapture()) {
        if (stream_.pendingError) {
            const auto error = stream_.pendingError();
            if (!error.isEmpty())
                session.captureFailed(error);
        }
        return;
    }
    QString error;
    CaptureTiming timing;
    const auto frame = stream_.take(error, session.videoQuality(), timing);
    if (!error.isEmpty())
        session.captureFailed(error);
    else if (session.usesVideo())
        session.submitVideo(frame, timing);
    else
        session.sendPreview(encodePreview(frame.pixels));
}

} // namespace remote
