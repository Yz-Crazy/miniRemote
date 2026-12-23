#include "PreviewItem.h"

#include <QPainter>
#include <QQuickWindow>

void PreviewItem::beginAttempt()
{
    resetAttempt();
    clickTimer_.start();
}

void PreviewItem::resetAttempt()
{
    ++attempt_;
    clickTimer_.invalidate();
    if (firstSwapMs_ >= 0) {
        firstSwapMs_ = -1;
        emit firstSwapChanged();
    }
}

void PreviewItem::setFrame(const QImage &frame)
{
    if (frame.cacheKey() == frame_.cacheKey())
        return;
    frame_ = frame;
    update();
    emit frameChanged();
}

void PreviewItem::paint(QPainter *painter)
{
    if (frame_.isNull())
        return;
    const auto area = boundingRect();
    const auto size = QSizeF(frame_.size()).scaled(area.size(), Qt::KeepAspectRatio);
    QRectF target(QPointF{}, size);
    target.moveCenter(area.center());
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(target, frame_);
    if (!clickTimer_.isValid() || target.isEmpty() || !window())
        return;

    connect(window(), &QQuickWindow::frameSwapped, this, [this, timer = clickTimer_, attempt = attempt_] {
        const auto elapsed = timer.elapsed();
        QMetaObject::invokeMethod(this, [this, attempt, elapsed] {
            if (attempt != attempt_)
                return;
            firstSwapMs_ = elapsed;
            emit firstSwapChanged();
        }, Qt::QueuedConnection);
    }, Qt::ConnectionType(Qt::DirectConnection | Qt::SingleShotConnection));
    clickTimer_.invalidate();
}
