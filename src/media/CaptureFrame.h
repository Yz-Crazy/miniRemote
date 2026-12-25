#pragma once

#include <QImage>

#include <atomic>
#include <memory>
#include <utility>

namespace remote {

// Shared only by one capture stream and its outstanding encoder callbacks.
class TextureRoute {
public:
    bool enabled() const { return state_.load() != State::Cpu; }

    void encoded()
    {
        State expected = State::Pending;
        if (state_.compare_exchange_strong(expected, State::Gpu))
            qInfo("capture_path=d3d11_nv12_nvenc");
    }

    void fallback(const char *reason)
    {
        if (state_.exchange(State::Cpu) != State::Cpu)
            qInfo("capture_path=cpu_readback reason=%s", reason);
    }

private:
    enum class State { Pending, Gpu, Cpu };
    std::atomic<State> state_{State::Pending};
};

struct CaptureFrame {
    CaptureFrame() = default;
    CaptureFrame(QImage image) : pixels(std::move(image)) {}
    CaptureFrame(std::shared_ptr<void> bgra, QSize output, std::shared_ptr<TextureRoute> path)
        : texture(std::move(bgra)), target(output), route(std::move(path)) {}

    bool isNull() const { return !texture && pixels.isNull(); }

    QImage pixels;
    // The texture lease outlives the capture thread if WebRTC still owns a frame.
    std::shared_ptr<void> texture;
    QSize target;
    std::shared_ptr<TextureRoute> route;
};

} // namespace remote
