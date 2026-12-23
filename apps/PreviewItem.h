#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QQuickPaintedItem>

class PreviewItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QImage frame READ frame WRITE setFrame NOTIFY frameChanged)
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY frameChanged)
    Q_PROPERTY(qint64 clickToFirstSwapMs READ clickToFirstSwapMs NOTIFY firstSwapChanged)

public:
    using QQuickPaintedItem::QQuickPaintedItem;
    QImage frame() const { return frame_; }
    QSize frameSize() const { return frame_.size(); }
    qint64 clickToFirstSwapMs() const { return firstSwapMs_; }
    Q_INVOKABLE void beginAttempt();
    Q_INVOKABLE void resetAttempt();
    void setFrame(const QImage &frame);
    void paint(QPainter *painter) override;

signals:
    void frameChanged();
    void firstSwapChanged();

private:
    QImage frame_;
    QElapsedTimer clickTimer_;
    quint64 attempt_ = 0;
    qint64 firstSwapMs_ = -1;
};
