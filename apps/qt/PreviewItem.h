#pragma once

#include "SessionPresentation.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QSet>

class PreviewItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(SessionPresentation *frameSource READ frameSource WRITE setFrameSource NOTIFY frameSourceChanged)
    Q_PROPERTY(bool gpuTexture READ gpuTexture NOTIFY gpuTextureChanged)
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY frameChanged)
    Q_PROPERTY(SessionPresentation *mouseSession READ mouseSession WRITE setMouseSession NOTIFY mouseSessionChanged)
    Q_PROPERTY(SessionPresentation *keyboardSession READ keyboardSession WRITE setKeyboardSession NOTIFY keyboardSessionChanged)
    Q_PROPERTY(qint64 clickToFirstSwapMs READ clickToFirstSwapMs NOTIFY firstSwapChanged)

public:
    explicit PreviewItem(QQuickItem *parent = nullptr) : QQuickItem(parent) { setFlag(ItemHasContents); }
    SessionPresentation *frameSource() const { return frameSource_; }
    void setFrameSource(SessionPresentation *source);
    bool gpuTexture() const { return gpuTexture_; }
    QImage frame() const;
    QSize frameSize() const { return {frame_.width, frame_.height}; }
    qint64 clickToFirstSwapMs() const { return firstSwapMs_; }
    Q_INVOKABLE void beginAttempt();
    Q_INVOKABLE void resetAttempt();
    Q_INVOKABLE double samplePresentationFps();
    Q_INVOKABLE double sampleSwapDelayMs();
    void setFrame(const remote::VideoFrame &frame);
    SessionPresentation *mouseSession() const { return mouseSession_; }
    void setMouseSession(SessionPresentation *session);
    SessionPresentation *keyboardSession() const { return keyboardSession_; }
    void setKeyboardSession(SessionPresentation *session);

signals:
    void frameSourceChanged();
    void frameChanged();
    void gpuTextureChanged();
    void firstSwapChanged();
    void mouseSessionChanged();
    void keyboardSessionChanged();
    void stopForwarding();

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void geometryChange(const QRectF &next, const QRectF &previous) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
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
    void releaseInput();
    void forwardKey(QKeyEvent *event, bool down);
    QPointer<SessionPresentation> keyboardSession_;
    QSet<qint16> heldKeys_;
    QPointer<SessionPresentation> mouseSession_;
    Qt::MouseButtons heldButtons_;
    bool forwardedMouse_ = false;
    QPointer<SessionPresentation> frameSource_;
    remote::VideoFrame frame_;
    bool gpuTexture_ = false;
    QElapsedTimer clickTimer_;
    QElapsedTimer presentationClock_;
    QElapsedTimer frameClock_;
    qint64 swapDelayNs_ = 0;
    int swapSamples_ = 0;
    quint64 revision_ = 0;
    quint64 lastPainted_ = 0;
    int presentedFrames_ = 0;
    quint64 attempt_ = 0;
    qint64 firstSwapMs_ = -1;
};
