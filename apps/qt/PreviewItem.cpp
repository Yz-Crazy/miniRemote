#include "PreviewItem.h"

#include <QMouseEvent>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include <QtQuick/qsgtexture_platform.h>
#endif
#ifdef Q_OS_MACOS
#include "apple/media/MetalVideo.h"
#endif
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
    frameClock_.invalidate();
    swapDelayNs_ = swapSamples_ = 0;
    presentedFrames_ = 0;
    lastPainted_ = 0;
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

double PreviewItem::sampleSwapDelayMs()
{
    const auto samples = swapSamples_;
    const auto delay = swapDelayNs_;
    swapDelayNs_ = swapSamples_ = 0;
    return samples ? delay / 1e6 / samples : -1;
}

void PreviewItem::setFrameSource(SessionPresentation *source)
{
    if (source == frameSource_)
        return;
    if (frameSource_)
        disconnect(frameSource_, nullptr, this, nullptr);
    frameSource_ = source;
    if (source) {
        connect(source, &SessionPresentation::previewFrameChanged, this, [this] {
            setFrame(frameSource_->videoFrame());
        });
        connect(source, &QObject::destroyed, this, [this] {
            setFrame({});
            emit frameSourceChanged();
        });
    }
    setFrame(source ? source->videoFrame() : remote::VideoFrame{});
    emit frameSourceChanged();
}

QImage PreviewItem::frame() const
{
    if (!frame_.isValid() || !frame_.copyArgb32)
        return {};
    QImage image(frameSize(), QImage::Format_RGB32);
    if (image.isNull() || !frame_.copyArgb32(frame_.context, {image.bits(), std::size_t(image.sizeInBytes())},
                                            std::size_t(image.bytesPerLine())))
        return {};
    return image;
}

void PreviewItem::setFrame(const remote::VideoFrame &frame)
{
    const bool resized = QSize(frame.width, frame.height) != frameSize();
    if (resized)
        releaseInput();
    frame_ = frame;
    frameClock_.start();
    ++revision_;
    if (!frame.isValid() && gpuTexture_) {
        gpuTexture_ = false;
        emit gpuTextureChanged();
    }
    if (frame.isValid() && !presentationClock_.isValid())
        presentationClock_.start();
    update();
    if (resized)
        emit frameChanged();
}

QRectF PreviewItem::frameRect() const
{
    if (!frame_.isValid())
        return {};
    const auto area = boundingRect();
    const auto size = QSizeF(frameSize()).scaled(area.size(), Qt::KeepAspectRatio);
    QRectF target(QPointF{}, size);
    target.moveCenter(area.center());
    return target;
}

void PreviewItem::setMouseSession(SessionPresentation *session)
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

void PreviewItem::setKeyboardSession(SessionPresentation *session)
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
    if (!keyboardSession_ || !hasActiveFocus() || !frame_.isValid()) {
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
    event->setAccepted(delta && delta >= (std::numeric_limits<qint16>::min)() &&
                       delta <= (std::numeric_limits<qint16>::max)() &&
                       forwardMouse(event->position(), InputEvent::Wheel, qint16(delta)));
}

namespace {

// Destroy the scene graph wrapper before returning its surface to the decoder.
struct PreviewNode final : QSGNode {
    remote::VideoFrame frame;
#ifdef Q_OS_MACOS
    std::unique_ptr<remote::MetalVideo> metal;
#endif
    std::unique_ptr<QSGTexture> texture;
    QSGSimpleTextureNode quad;
    quint64 revision = 0;
    bool gpu = false;

    PreviewNode()
    {
        quad.setFlag(QSGNode::OwnedByParent, false);
        quad.setFiltering(QSGTexture::Linear);
        appendChildNode(&quad);
    }
};

}

void PreviewItem::geometryChange(const QRectF &next, const QRectF &previous)
{
    QQuickItem::geometryChange(next, previous);
    if (next.size() != previous.size())
        update();
}

QSGNode *PreviewItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    std::unique_ptr<PreviewNode> node(static_cast<PreviewNode *>(old));
    const auto target = frameRect();
    if (target.isEmpty() || !window())
        return nullptr;
    if (!node)
        node = std::make_unique<PreviewNode>();
    if (node->revision != revision_) {
        std::unique_ptr<QSGTexture> texture;
#ifdef Q_OS_WIN
        auto *renderer = window()->rendererInterface();
        if (frame_.getNativeResource && renderer->graphicsApi() == QSGRendererInterface::Direct3D11) {
            auto *device = renderer->getResource(window(), QSGRendererInterface::DeviceResource);
            if (auto *image = frame_.getNativeResource(frame_.context, device))
                texture.reset(QNativeInterface::QSGD3D11Texture::fromNative(image, window(), frameSize()));
        }
#elif defined(Q_OS_MACOS)
        auto *renderer = window()->rendererInterface();
        if (frame_.getNativeResource && renderer->graphicsApi() == QSGRendererInterface::Metal) {
            if (auto *queue = renderer->getResource(window(), QSGRendererInterface::CommandQueueResource)) {
                if (!node->metal)
                    node->metal = std::make_unique<remote::MetalVideo>(queue);
                auto pixel = static_cast<CVPixelBufferRef>(frame_.getNativeResource(frame_.context, nullptr));
                const auto size = frameSize();
                if (auto *image = node->metal->convert(pixel, size.width(), size.height()))
                    texture.reset(QNativeInterface::QSGMetalTexture::fromNative((id<MTLTexture>)image, window(), size));
            }
        }
#endif
        node->gpu = bool(texture);
        if (!texture) {
            const auto image = frame();
            if (image.isNull())
                return nullptr;
            texture.reset(window()->createTextureFromImage(image));
        }
        if (!texture)
            return nullptr;
        node->quad.setTexture(texture.get());
        node->texture = std::move(texture);
        node->frame = frame_;
        node->revision = revision_;
    }
    node->quad.setRect(target);
    if (lastPainted_ == revision_)
        return node.release();
    lastPainted_ = revision_;

    connect(window(), &QQuickWindow::frameSwapped, this,
            [this, timer = clickTimer_, frameTimer = frameClock_, attempt = attempt_, gpu = node->gpu] {
        const auto elapsed = timer.isValid() ? timer.elapsed() : -1;
        const auto delay = frameTimer.isValid() ? frameTimer.nsecsElapsed() : -1;
        QMetaObject::invokeMethod(this, [this, attempt, elapsed, gpu, delay] {
            if (attempt != attempt_)
                return;
            if (frame_.isValid() && gpuTexture_ != gpu) {
                gpuTexture_ = gpu;
                emit gpuTextureChanged();
            }
            ++presentedFrames_;
            if (delay >= 0) {
                swapDelayNs_ += delay;
                ++swapSamples_;
            }
            if (elapsed < 0)
                return;
            firstSwapMs_ = elapsed;
            emit firstSwapChanged();
        }, Qt::QueuedConnection);
    }, Qt::ConnectionType(Qt::DirectConnection | Qt::SingleShotConnection));
    clickTimer_.invalidate();
    return node.release();
}
