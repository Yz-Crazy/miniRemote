#pragma once

#include "session/Session.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QQuickPaintedItem>

class PreviewItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QImage frame READ frame WRITE setFrame NOTIFY frameChanged)
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY frameChanged)
    Q_PROPERTY(remote::Session *mouseSession READ mouseSession WRITE setMouseSession NOTIFY mouseSessionChanged)
    Q_PROPERTY(qint64 clickToFirstSwapMs READ clickToFirstSwapMs NOTIFY firstSwapChanged)

public:
    using QQuickPaintedItem::QQuickPaintedItem;
    QImage frame() const { return frame_; }
    QSize frameSize() const { return frame_.size(); }
    qint64 clickToFirstSwapMs() const { return firstSwapMs_; }
    Q_INVOKABLE void beginAttempt();
    Q_INVOKABLE void resetAttempt();
    void setFrame(const QImage &frame);
    remote::Session *mouseSession() const { return mouseSession_; }
    void setMouseSession(remote::Session *session);
    void paint(QPainter *painter) override;

signals:
    void frameChanged();
    void firstSwapChanged();
    void mouseSessionChanged();

protected:
    void hoverMoveEvent(QHoverEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override;
    void wheelEvent(QWheelEvent *event) override;

private:
    QRectF frameRect() const;
    bool forwardMouse(QPointF position, remote::InputEvent::Type type, qint16 value = 0);
    void releaseMouseInput();
    QPointer<remote::Session> mouseSession_;
    Qt::MouseButtons heldButtons_;
    bool forwardedMouse_ = false;
    QImage frame_;
    QElapsedTimer clickTimer_;
    quint64 attempt_ = 0;
    qint64 firstSwapMs_ = -1;
};
