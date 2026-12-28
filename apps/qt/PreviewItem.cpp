#include "PreviewItem.h"
#ifdef MINIREMOTE_NATIVE_DXGI
#include "windows/media/DxgiPreview.h"
#include "windows/input/RelativeMouse.h"
#endif
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include <QtQuick/qsgtexture_platform.h>
#endif
#ifdef Q_OS_MACOS
#include "apple/media/MetalVideo.h"
#endif
#include <QMouseEvent>
#include <QQuickWindow>
#include <limits>

using remote::InputEvent;

PreviewItem::PreviewItem(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents);
#ifdef MINIREMOTE_NATIVE_DXGI
    relative_ = std::make_unique<remote::RelativeMouse>();
    connect(relative_.get(), &remote::RelativeMouse::cancelled, this, &PreviewItem::releaseInput);
    connect(relative_.get(), &remote::RelativeMouse::moved, this, [this](int x, int y) {
        if (gameMouse() && hasActiveFocus() && mouseSession_ && dxgiActive_)
            mouseSession_->sendInput({InputEvent::Move, 0, x, y, true});
    });
    connect(this, &PreviewItem::overlaysChanged, this, &QQuickItem::polish);
    presentTimer_.setSingleShot(true);
    connect(&presentTimer_, &QTimer::timeout, this, &PreviewItem::presentDxgi);
#endif
}

PreviewItem::~PreviewItem()
{
    if (gameMouse())
        releaseInput();
}

bool PreviewItem::gameMouse() const
{
#ifdef MINIREMOTE_NATIVE_DXGI
    return relative_ && relative_->active();
#else
    return false;
#endif
}

bool PreviewItem::captureGameMouse()
{
#ifdef MINIREMOTE_NATIVE_DXGI
    if (!mouseSession_ || !dxgiActive_ || gameMouse() || !window() || !window()->isActive() ||
        !isVisible() || !frame_.isValid() || !menuArea_.isEmpty() || !panelArea_.isEmpty())
        return false;
    forceActiveFocus();
    releaseInput();
    if (!hasActiveFocus() || !mouseSession_ ||
        !relative_->start(reinterpret_cast<HWND>(window()->winId()), videoPixels().center()))
        return false;
    if (!mouseSession_->sendInput({InputEvent::BeginRelative, 0, 0, 0, true})) {
        relative_->stop();
        return false;
    }
    forwardedMouse_ = true;
    setCursor(Qt::BlankCursor);
    emit gameMouseChanged();
    return true;
#else
    return false;
#endif
}

bool PreviewItem::nativeVideo() const
{
#ifdef MINIREMOTE_NATIVE_DXGI
    return true;
#else
    return false;
#endif
}

bool PreviewItem::nativeRtcVideo() const
{
    return nativeVideo();
}

QString PreviewItem::decoderName() const
{
#ifdef MINIREMOTE_NATIVE_DXGI
    if (dxgiActive_ && dxgi_)
        return dxgi_->decoderName();
#endif
    return {};
}

#ifdef MINIREMOTE_NATIVE_DXGI
void PreviewItem::setDxgiError(const QString &error)
{
    if (error == dxgiError_)
        return;
    dxgiError_ = error;
    emit dxgiErrorChanged();
}

void PreviewItem::stopDxgi()
{
    presentTimer_.stop();
    frameLatencyNotifier_.reset();
    framePermit_ = false;
    dxgi_.reset();
    presentationClock_.invalidate();
    presentedFrames_ = swapSamples_ = 0;
    swapDelayNs_ = 0;
    if (gpuTexture_) {
        gpuTexture_ = false;
        emit gpuTextureChanged();
    }
    if (dxgiActive_) {
        dxgiActive_ = false;
        emit dxgiActiveChanged();
    }
}

void PreviewItem::itemChange(ItemChange change, const ItemChangeData &data)
{
    QQuickItem::itemChange(change, data);
    if (gameMouse() && (change == ItemSceneChange || change == ItemDevicePixelRatioHasChanged ||
                        (change == ItemVisibleHasChanged && !data.boolValue)))
        releaseInput();
    if (change == ItemSceneChange)
        stopDxgi();
    if (change == ItemVisibleHasChanged && !data.boolValue && dxgi_)
        dxgi_->hide();
    if (change == ItemSceneChange || change == ItemVisibleHasChanged || change == ItemDevicePixelRatioHasChanged)
        polish();
}

void PreviewItem::updatePolish()
{
    if (nativeRtcVideo() && dxgiError_.isEmpty() && frame_.isValid())
        schedulePresent();
}

void PreviewItem::schedulePresent(int delayMs)
{
    if (!presentTimer_.isActive() || delayMs == 0)
        presentTimer_.start(delayMs);
}

static QRect physicalRect(QRectF area, qreal scale)
{
    return QRectF(area.topLeft() * scale, area.size() * scale).toAlignedRect();
}

QRect PreviewItem::videoPixels() const
{
    return physicalRect(mapRectToScene(frameRect()), window()->effectiveDevicePixelRatio());
}

void PreviewItem::presentDxgi()
{
    if (!window() || !isVisible() || frameRect().isEmpty()) {
        if (dxgi_)
            dxgi_->hide();
        return;
    }
    if (!presentationClock_.isValid())
        presentationClock_.start();
    const auto scale = window()->effectiveDevicePixelRatio();
    if (!dxgi_)
        dxgi_ = std::make_unique<remote::DxgiPreview>();
    using Result = remote::DxgiPreview::Result;
    auto result = Result::Failed;
    if (dxgi_->position(reinterpret_cast<HWND>(window()->winId()), videoPixels(),
                        physicalRect(panelArea_, scale), physicalRect(menuArea_, scale))) {
        if (dxgiActive_ && lastPainted_ == revision_ && !dxgi_->needsPresent())
            return;
        if (!frameLatencyNotifier_) {
            if (!dxgi_->prepare(frame_)) {
                result = Result::Failed;
            } else {
                frameLatencyNotifier_ = std::make_unique<QWinEventNotifier>(dxgi_->frameLatencyWaitableObject(), this);
                connect(frameLatencyNotifier_.get(), &QWinEventNotifier::activated, this, [this] {
                    framePermit_ = true;
                    schedulePresent();
                });
                return;
            }
        } else if (!framePermit_) {
            return;
        } else {
            framePermit_ = false;
            result = dxgi_->present(frame_);
        }
    }
    if (result == Result::Busy) {
        // Keep the consumed frame slot available for one bounded retry.
        framePermit_ = true;
        schedulePresent(4);
        return;
    }
    if (result == Result::Failed) {
        releaseInput();
        stopDxgi();
        setDxgiError(tr("DXGI 视频呈现失败，请断开后重新连接。"));
        qWarning("DXGI video presentation failed");
        return;
    }
    if (!dxgiActive_) {
        dxgiActive_ = true;
        emit dxgiActiveChanged();
    }
    if (gpuTexture_ != bool(frame_.getNativeResource)) {
        gpuTexture_ = bool(frame_.getNativeResource);
        emit gpuTextureChanged();
    }
    if (lastPainted_ == revision_)
        return;
    lastPainted_ = revision_;
    if (frameSource_)
        frameSource_->framePresented();
    ++presentedFrames_;
    swapDelayNs_ += frameClock_.nsecsElapsed();
    ++swapSamples_;
    if (clickTimer_.isValid()) {
        firstSwapMs_ = clickTimer_.elapsed();
        clickTimer_.invalidate();
        emit firstSwapChanged();
    }
}
#endif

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
#ifdef MINIREMOTE_NATIVE_DXGI
    setFrame({});
#endif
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
#ifdef MINIREMOTE_NATIVE_DXGI
    if (nativeVideo() && !frame.isValid()) {
        releaseInput();
        stopDxgi();
        setDxgiError({});
    }
#endif
    frame_ = frame;
    frameClock_.start();
    ++revision_;
#ifdef MINIREMOTE_NATIVE_DXGI
    if (nativeRtcVideo()) {
        if (frame.isValid() && dxgiError_.isEmpty())
            schedulePresent();
        if (resized)
            emit frameChanged();
        return;
    }
#endif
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
    if (gameMouse() && event->key() == Qt::Key_Escape) {
        event->accept();
        if (down && !event->isAutoRepeat())
            releaseInput();
        return;
    }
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
    const bool captured = gameMouse();
#ifdef MINIREMOTE_NATIVE_DXGI
    if (captured) {
        relative_->stop();
        unsetCursor();
    }
#endif
    const bool grabbed = heldButtons_ && window() && window()->mouseGrabberItem() == this;
    heldButtons_ = {};
    if (grabbed)
        ungrabMouse();
    if (!captured && !forwardedMouse_ && heldKeys_.isEmpty())
        return;
    heldKeys_.clear();
    forwardedMouse_ = false;
    if (auto *session = mouseSession_ ? mouseSession_.data() : keyboardSession_.data())
        session->sendInput({InputEvent::ReleaseAll});
    if (captured) {
        emit gameMouseChanged();
        emit stopForwarding();
    }
}

bool PreviewItem::forwardMouse(QPointF position, InputEvent::Type type, qint16 value)
{
#ifdef MINIREMOTE_NATIVE_DXGI
    if (!window() || !dxgiActive_)
        return false;
    if (gameMouse())
        return type != InputEvent::Move && mouseSession_ && hasActiveFocus() &&
               mouseSession_->sendInput({type, value, 0, 0, true});
    // Match the physical edges of the native child, including fractional DPI rounding.
    const QRectF target(videoPixels());
    const auto scene = mapToScene(position);
    if (panelArea_.contains(scene) || menuArea_.contains(scene))
        return false;
    position = scene * window()->effectiveDevicePixelRatio();
#else
    const auto target = frameRect();
#endif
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

void PreviewItem::geometryChange(const QRectF &next, const QRectF &previous)
{
    QQuickItem::geometryChange(next, previous);
#ifdef MINIREMOTE_NATIVE_DXGI
    if (gameMouse() && next != previous)
        releaseInput();
    if (nativeRtcVideo())
        polish();
#endif
    if (next.size() != previous.size())
        update();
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

QSGNode *PreviewItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    std::unique_ptr<PreviewNode> node(static_cast<PreviewNode *>(old));
#ifdef MINIREMOTE_NATIVE_DXGI
    if (nativeRtcVideo() && frame_.isValid())
        return nullptr;
#endif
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
            if (frameSource_)
                frameSource_->framePresented();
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
