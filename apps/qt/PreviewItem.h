#pragma once

#include "SessionPresentation.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QSet>
#include <QString>
#ifdef MINIREMOTE_NATIVE_DXGI
#include <QTimer>
#include <QWinEventNotifier>
#endif

#ifdef MINIREMOTE_NATIVE_DXGI
namespace remote { class DxgiPreview; class RelativeMouse; }
#endif

class PreviewItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(SessionPresentation *frameSource READ frameSource WRITE setFrameSource NOTIFY frameSourceChanged)
    Q_PROPERTY(bool gameMouse READ gameMouse NOTIFY gameMouseChanged)
    Q_PROPERTY(bool gpuTexture READ gpuTexture NOTIFY gpuTextureChanged)
    Q_PROPERTY(bool nativeVideo READ nativeVideo CONSTANT)
    Q_PROPERTY(bool nativeRtcVideo READ nativeRtcVideo CONSTANT)
    Q_PROPERTY(bool dxgiActive READ dxgiActive NOTIFY dxgiActiveChanged)
    Q_PROPERTY(QString decoderName READ decoderName NOTIFY dxgiActiveChanged)
    Q_PROPERTY(QString dxgiError READ dxgiError NOTIFY dxgiErrorChanged)
    Q_PROPERTY(QRectF panelArea MEMBER panelArea_ NOTIFY overlaysChanged)
    Q_PROPERTY(QRectF menuArea MEMBER menuArea_ NOTIFY overlaysChanged)
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY frameChanged)
    Q_PROPERTY(SessionPresentation *mouseSession READ mouseSession WRITE setMouseSession NOTIFY mouseSessionChanged)
    Q_PROPERTY(SessionPresentation *keyboardSession READ keyboardSession WRITE setKeyboardSession NOTIFY keyboardSessionChanged)
    Q_PROPERTY(qint64 clickToFirstSwapMs READ clickToFirstSwapMs NOTIFY firstSwapChanged)

public:
    explicit PreviewItem(QQuickItem *parent = nullptr);
    ~PreviewItem() override;
    bool gameMouse() const;
    Q_INVOKABLE bool captureGameMouse();
    bool nativeVideo() const;
    bool nativeRtcVideo() const;
    bool dxgiActive() const { return dxgiActive_; }
    QString decoderName() const;
    QString dxgiError() const { return dxgiError_; }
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
    void dxgiActiveChanged();
    void dxgiErrorChanged();
    void overlaysChanged();
    void firstSwapChanged();
    void mouseSessionChanged();
    void keyboardSessionChanged();
    void gameMouseChanged();
    void stopForwarding();

protected:
    void geometryChange(const QRectF &next, const QRectF &previous) override;
#ifdef MINIREMOTE_NATIVE_DXGI
    void updatePolish() override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;
#endif
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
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
#ifdef MINIREMOTE_NATIVE_DXGI
    std::unique_ptr<remote::RelativeMouse> relative_;
    void stopDxgi();
    void schedulePresent(int delayMs = 0);
    void presentDxgi();
    void setDxgiError(const QString &error);
    std::unique_ptr<remote::DxgiPreview> dxgi_;
    std::unique_ptr<QWinEventNotifier> frameLatencyNotifier_;
    bool framePermit_ = false;
    QRect videoPixels() const;
    QTimer presentTimer_;
#endif
    QString dxgiError_;
    QRectF panelArea_, menuArea_;
    bool dxgiActive_ = false;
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
