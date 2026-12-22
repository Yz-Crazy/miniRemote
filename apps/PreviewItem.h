#pragma once

#include <QImage>
#include <QQuickPaintedItem>

class PreviewItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QImage frame READ frame WRITE setFrame NOTIFY frameChanged)
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY frameChanged)

public:
    using QQuickPaintedItem::QQuickPaintedItem;
    QImage frame() const { return frame_; }
    QSize frameSize() const { return frame_.size(); }
    void setFrame(const QImage &frame);
    void paint(QPainter *painter) override;

signals:
    void frameChanged();

private:
    QImage frame_;
};
