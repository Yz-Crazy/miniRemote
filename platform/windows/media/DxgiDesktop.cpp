#include "DxgiDesktop.h"

#include "D3D11DesktopPool.h"
#include "DxgiCapture.h"
#include "media/LatestCapture.h"

#include <QCoreApplication>
#include <QTransform>

#include <chrono>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace remote {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

class Desktop final {
public:
    Desktop(PreviewSource::Ready ready, bool hardware) : ready_(std::move(ready)), hardware_(hardware) {}

    void setQuality(const VideoQuality &quality)
    {
        const std::lock_guard lock(mutex_);
        quality_ = quality;
    }

    CaptureFrame take(QString &error, CaptureTiming &timing)
    {
        const std::lock_guard lock(mutex_);
        error = error_;
        return latest_.take(timing);
    }

    QString pendingError()
    {
        const std::lock_guard lock(mutex_);
        return error_;
    }

private:
    bool reopenCapture(DxgiCapture &capture)
    {
        cached_.reset();
        pool_ = {};
        staging_.Reset();
        context_.Reset();
        rotation_ = 0;
        const auto result = capture.open();
        if (FAILED(result.code))
            return false;
        switch (capture.source().duplication.Rotation) {
        case DXGI_MODE_ROTATION_ROTATE90: rotation_ = 90; break;
        case DXGI_MODE_ROTATION_ROTATE180: rotation_ = 180; break;
        case DXGI_MODE_ROTATION_ROTATE270: rotation_ = 270; break;
        default: break;
        }
        return true;
    }

    void fail(DxgiCapture::Result result)
    {
        {
            const std::lock_guard lock(mutex_);
            latest_ = {};
            error_ = QCoreApplication::translate("DxgiDesktop", "主屏幕采集失败：%1（0x%2）。请检查显示器后重新连接。")
                         .arg(QString::fromLatin1(result.operation))
                         .arg(quint32(result.code), 8, 16, QLatin1Char('0'));
        }
        ready_();
    }

    DxgiCapture::Result copyTexture(ID3D11Texture2D &texture, bool allowGpu = true)
    {
        D3D11_TEXTURE2D_DESC desc{};
        texture.GetDesc(&desc);
        if (!desc.Width || !desc.Height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
            desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1)
            return {E_INVALIDARG, "desktop_format"};

        if (allowGpu && route_->enabled()) {
            const auto *reason = pool_.copy(texture, cached_);
            if (!reason)
                return {S_OK, nullptr};
            route_->fallback(reason);
        }

        if (!staging_) {
            ComPtr<ID3D11Device> device;
            texture.GetDevice(device.GetAddressOf());
            device->GetImmediateContext(context_.GetAddressOf());
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.MiscFlags = 0;
            const auto created = device->CreateTexture2D(&desc, nullptr, staging_.GetAddressOf());
            if (FAILED(created))
                return {created, "CreateTexture2D"};
        }
        D3D11_TEXTURE2D_DESC target{};
        staging_->GetDesc(&target);
        if (target.Width != desc.Width || target.Height != desc.Height)
            return {DXGI_ERROR_ACCESS_LOST, "desktop_size"};
        context_->CopyResource(staging_.Get(), &texture);
        cached_.reset();
        pool_ = {};
        return {S_OK, nullptr};
    }

    DxgiCapture::Result readTexture(QImage &image, QSize limit)
    {
        D3D11_TEXTURE2D_DESC desc{};
        staging_->GetDesc(&desc);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const auto result = context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(result))
            return {result, "Map"};
        {
            const QImage view(static_cast<const uchar *>(mapped.pData), int(desc.Width), int(desc.Height),
                              mapped.RowPitch, QImage::Format_RGB32);
            if (rotation_ == 90 || rotation_ == 270)
                limit.transpose();
            image = view.width() > limit.width() || view.height() > limit.height()
                ? view.scaled(limit, Qt::KeepAspectRatio, Qt::FastTransformation) : view.copy();
        }
        context_->Unmap(staging_.Get(), 0);
        if (rotation_)
            image = image.transformed(QTransform().rotate(rotation_));
        if (image.isNull())
            return {E_OUTOFMEMORY, "desktop_image"};
        return {S_OK, nullptr};
    }

    void run(std::stop_token stop)
    {
        DxgiCapture capture;
        auto result = capture.open();
        if (FAILED(result.code)) {
            fail(result);
            return;
        }
        switch (capture.source().duplication.Rotation) {
        case DXGI_MODE_ROTATION_ROTATE90: rotation_ = 90; break;
        case DXGI_MODE_ROTATION_ROTATE180: rotation_ = 180; break;
        case DXGI_MODE_ROTATION_ROTATE270: rotation_ = 270; break;
        default: break;
        }
        if (!hardware_)
            route_->fallback("software_codec");
        else if (qEnvironmentVariableIntValue("MINIREMOTE_FORCE_CPU_CAPTURE") == 1)
            route_->fallback("forced");
        else if (rotation_)
            route_->fallback("rotation");
        else if (capture.source().adapter.VendorId != 0x10de)
            route_->fallback("non_nvidia_display");
        CaptureFrame desktop;
        QSize lastLimit;
        const auto deadline = Clock::now() + 4s;
        auto lastFrame = Clock::now();
        while (!stop.stop_requested()) {
            VideoQuality quality;
            {
                const std::lock_guard lock(mutex_);
                quality = quality_;
            }
            const auto started = Clock::now();
            Clock::time_point acquired;
            bool updated = false;
            DxgiCapture::Result read{S_OK, nullptr};
            result = capture.withFrame(16, [&](ID3D11Texture2D &texture, const DXGI_OUTDUPL_FRAME_INFO &info) {
                if (info.LastPresentTime.QuadPart != 0 || desktop.isNull()) {
                    acquired = Clock::now();
                    read = copyTexture(texture);
                    updated = true;
                }
            });
            if (FAILED(result.code) && result.code != DXGI_ERROR_WAIT_TIMEOUT) {
                // Desktop duplication is invalidated by display mode changes and
                // some top-level window state transitions. Recreate the capture
                // session while keeping the WebRTC session alive.
                if (result.code == DXGI_ERROR_ACCESS_LOST || result.code == DXGI_ERROR_SESSION_DISCONNECTED ||
                    result.code == DXGI_ERROR_INVALID_CALL) {
                    if (reopenCapture(capture))
                        continue;
                }
                fail(result);
                return;
            }
            const bool fresh = updated;
            const QSize limit(quality.limit.width, quality.limit.height);
            if (SUCCEEDED(read.code) && (cached_ || staging_) &&
                (updated || lastLimit != limit || (cached_ && !route_->enabled()))) {
                if (!fresh)
                    acquired = Clock::now();
                if (cached_) {
                    D3D11_TEXTURE2D_DESC desc{};
                    cached_->GetDesc(&desc);
                    QSize size(int(desc.Width), int(desc.Height));
                    if (size.width() > limit.width() || size.height() > limit.height())
                        size.scale(limit, Qt::KeepAspectRatio);
                    size = QSize(size.width() & ~1, size.height() & ~1);
                    if (size.isEmpty())
                        route_->fallback("invalid_target");
                    if (route_->enabled()) {
                        desktop = CaptureFrame(cached_, size, route_);
                    } else {
                        // An asynchronous GPU failure can arrive on an idle desktop.
                        // Reuse the last owned BGRA copy even if DXGI times out.
                        read = copyTexture(*cached_, false);
                    }
                }
                if (SUCCEEDED(read.code) && staging_) {
                    QImage image;
                    read = readTexture(image, limit);
                    desktop = std::move(image);
                }
                lastLimit = limit;
                updated = true;
            }
            if (FAILED(read.code)) {
                fail(read);
                return;
            }
            const auto now = Clock::now();
            if (desktop.isNull() && now >= deadline) {
                fail({DXGI_ERROR_WAIT_TIMEOUT, "first_frame"});
                return;
            }
            if (updated || (!desktop.isNull() && now - lastFrame >= 500ms)) {
                using std::chrono::duration_cast;
                using std::chrono::microseconds;
                CaptureTiming timing;
                if (fresh)
                    timing.acquireUs = duration_cast<microseconds>(acquired - started).count();
                if (updated && !desktop.texture)
                    timing.readbackUs = duration_cast<microseconds>(now - acquired).count();
                bool notify;
                {
                    const std::lock_guard lock(mutex_);
                    notify = latest_.publish(desktop, timing, now);
                }
                if (notify)
                    ready_();
                lastFrame = now;
                std::this_thread::sleep_until(started + quality.interval());
            }
        }
    }

    const PreviewSource::Ready ready_;
    const bool hardware_;
    const std::shared_ptr<TextureRoute> route_ = std::make_shared<TextureRoute>();
    D3D11DesktopPool pool_;
    D3D11DesktopPool::Lease cached_;
    std::mutex mutex_;
    VideoQuality quality_ = VideoQualities.front();
    QString error_;
    LatestCapture latest_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Texture2D> staging_;
    int rotation_ = 0;
    std::jthread worker_{[this](std::stop_token stop) { run(stop); }};
};

}

PreviewSource::Stream openDxgiDesktop(PreviewSource::Ready ready, bool hardware)
{
    try {
        const auto desktop = std::make_shared<Desktop>(std::move(ready), hardware);
        return {[desktop](QString &error, const VideoQuality &, CaptureTiming &timing) { return desktop->take(error, timing); },
                [desktop](const VideoQuality &quality) { desktop->setQuality(quality); },
                [desktop] { return desktop->pendingError(); }};
    } catch (const std::system_error &) {
        return {};
    }
}

}
