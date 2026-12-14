#include "PreviewItem.h"

#include <QPainter>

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
}
