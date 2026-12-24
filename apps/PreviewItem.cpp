#include "PreviewItem.h"

#include <QMouseEvent>
#include <QPainter>
#include <QQuickWindow>
#include <limits>

using remote::InputEvent;

static qint16 buttonCode(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton: return 1;
    case Qt::RightButton: return 2;
    case Qt::MiddleButton: return 3;
    case Qt::BackButton: return 4;
    case Qt::ForwardButton: return 5;
    default: return 0;
    }
}

void PreviewItem::beginAttempt()
{
    resetAttempt();
    clickTimer_.start();
}

void PreviewItem::resetAttempt()
{
    ++attempt_;
    clickTimer_.invalidate();
    presentationClock_.invalidate();
    presentedFrames_ = 0;
    lastPaintedKey_ = 0;
    if (firstSwapMs_ >= 0) {
        firstSwapMs_ = -1;
        emit firstSwapChanged();
    }
}

double PreviewItem::samplePresentationFps()
{
    if (!presentationClock_.isValid() || !presentationClock_.elapsed())
        return -1;
    const auto elapsed = presentationClock_.restart();
    const auto count = presentedFrames_;
    presentedFrames_ = 0;
    return 1000.0 * count / elapsed;
}

void PreviewItem::setFrame(const QImage &frame)
{
    if (frame.cacheKey() == frame_.cacheKey())
        return;
    if (frame.size() != frame_.size())
        releaseInput();
    frame_ = frame;
    if (!frame.isNull() && !presentationClock_.isValid())
        presentationClock_.start();
    update();
    emit frameChanged();
}

QRectF PreviewItem::frameRect() const
{
    if (frame_.isNull())
        return {};
    const auto area = boundingRect();
    const auto size = QSizeF(frame_.size()).scaled(area.size(), Qt::KeepAspectRatio);
    QRectF target(QPointF{}, size);
    target.moveCenter(area.center());
    return target;
}

void PreviewItem::setMouseSession(remote::Session *session)
{
    if (session == mouseSession_)
        return;
    if (mouseSession_)
        releaseInput();
    mouseSession_ = session;
    setAcceptHoverEvents(session != nullptr);
    setAcceptedMouseButtons(session ? Qt::LeftButton | Qt::RightButton | Qt::MiddleButton |
                                      Qt::BackButton | Qt::ForwardButton : Qt::NoButton);
    emit mouseSessionChanged();
}

void PreviewItem::setKeyboardSession(remote::Session *session)
{
    if (session == keyboardSession_)
        return;
    if (keyboardSession_)
        releaseInput();
    keyboardSession_ = session;
    emit keyboardSessionChanged();
}

void PreviewItem::forwardKey(QKeyEvent *event, bool down)
{
    if (!keyboardSession_ || !hasActiveFocus() || frame_.isNull()) {
        event->ignore();
        return;
    }
    event->accept();
    if (event->isAutoRepeat())
        return;
    if (event->key() == Qt::Key_Escape) {
        if (down)
            emit stopForwarding();
        return;
    }
    auto key = remote::DesktopKeyboard::virtualKey(event->key());
#ifdef Q_OS_WIN
    const auto native = event->nativeVirtualKey();
    if (native <= 255 && remote::DesktopKeyboard::supported(qint16(native)))
        key = qint16(native);
#endif
    if (!key || heldKeys_.contains(key) == down)
        return;
    if (down && (event->modifiers() & (Qt::AltModifier | Qt::MetaModifier)))
        return;
    if (!keyboardSession_->sendInput({down ? InputEvent::KeyDown : InputEvent::KeyUp, key}))
        return;
    if (down)
        heldKeys_.insert(key);
    else
        heldKeys_.remove(key);
}

void PreviewItem::keyPressEvent(QKeyEvent *event)
{
    forwardKey(event, true);
}

void PreviewItem::keyReleaseEvent(QKeyEvent *event)
{
    forwardKey(event, false);
}

void PreviewItem::releaseInput()
{
    const bool grabbed = heldButtons_ && window() && window()->mouseGrabberItem() == this;
    heldButtons_ = {};
    if (grabbed)
        ungrabMouse();
    if (!forwardedMouse_ && heldKeys_.isEmpty())
        return;
    heldKeys_.clear();
    forwardedMouse_ = false;
    if (auto *session = mouseSession_ ? mouseSession_.data() : keyboardSession_.data())
        session->sendInput({InputEvent::ReleaseAll});
}

bool PreviewItem::forwardMouse(QPointF position, InputEvent::Type type, qint16 value)
{
    const auto target = frameRect();
    if (!mouseSession_ || target.isEmpty() || !target.contains(position) ||
        position.x() >= target.right() || position.y() >= target.bottom())
        return false;
    const auto normalized = [](qreal offset, qreal extent) {
        return quint16(qRound(qBound(0., offset / qMax(1., extent - 1.), 1.) * 65535.));
    };
    if (!mouseSession_->sendInput({type, value, normalized(position.x() - target.left(), target.width()),
                                  normalized(position.y() - target.top(), target.height())}))
        return false;
    forwardedMouse_ = true;
    return true;
}

void PreviewItem::hoverMoveEvent(QHoverEvent *event)
{
    if (!heldButtons_)
        forwardMouse(event->position(), InputEvent::Move);
}

void PreviewItem::mouseMoveEvent(QMouseEvent *event)
{
    if (heldButtons_)
        forwardMouse(event->position(), InputEvent::Move);
}

void PreviewItem::mousePressEvent(QMouseEvent *event)
{
    const auto code = buttonCode(event->button());
    if (code && !heldButtons_.testFlag(event->button()) &&
        forwardMouse(event->position(), InputEvent::ButtonDown, code))
        heldButtons_ |= event->button();
    event->setAccepted(heldButtons_.testFlag(event->button()));
}

void PreviewItem::mouseDoubleClickEvent(QMouseEvent *event)
{
    mousePressEvent(event);
}

void PreviewItem::mouseReleaseEvent(QMouseEvent *event)
{
    if (!heldButtons_.testFlag(event->button()))
        return;
    heldButtons_.setFlag(event->button(), false);
    if (!forwardMouse(event->position(), InputEvent::ButtonUp, buttonCode(event->button())))
        releaseInput();
}

void PreviewItem::mouseUngrabEvent()
{
    if (heldButtons_)
        releaseInput();
}

void PreviewItem::wheelEvent(QWheelEvent *event)
{
    const int delta = event->angleDelta().y();
    event->setAccepted(delta && delta >= std::numeric_limits<qint16>::min() &&
                       delta <= std::numeric_limits<qint16>::max() &&
                       forwardMouse(event->position(), InputEvent::Wheel, qint16(delta)));
}

void PreviewItem::paint(QPainter *painter)
{
    const auto target = frameRect();
    if (target.isEmpty())
        return;
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(target, frame_);
    if (!window() || lastPaintedKey_ == frame_.cacheKey())
        return;
    lastPaintedKey_ = frame_.cacheKey();

    connect(window(), &QQuickWindow::frameSwapped, this, [this, timer = clickTimer_, attempt = attempt_] {
        const auto elapsed = timer.isValid() ? timer.elapsed() : -1;
        QMetaObject::invokeMethod(this, [this, attempt, elapsed] {
            if (attempt != attempt_)
                return;
            ++presentedFrames_;
            if (elapsed < 0)
                return;
            firstSwapMs_ = elapsed;
            emit firstSwapChanged();
        }, Qt::QueuedConnection);
    }, Qt::ConnectionType(Qt::DirectConnection | Qt::SingleShotConnection));
    clickTimer_.invalidate();
}
