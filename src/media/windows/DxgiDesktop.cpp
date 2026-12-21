#include "DxgiDesktop.h"

#include "DxgiCapture.h"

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
    QImage take(QString &error)
    {
        const std::lock_guard lock(mutex_);
        error = error_;
        return std::exchange(latest_, QImage{});
    }

private:
    void fail(DxgiCapture::Result result)
    {
        const std::lock_guard lock(mutex_);
        latest_ = {};
        error_ = QCoreApplication::translate("DxgiDesktop", "主屏幕采集失败：%1（0x%2）。请检查显示器后重新连接。")
                     .arg(QString::fromLatin1(result.operation))
                     .arg(quint32(result.code), 8, 16, QLatin1Char('0'));
    }

    DxgiCapture::Result readTexture(ID3D11Texture2D &texture, QImage &image)
    {
        D3D11_TEXTURE2D_DESC desc{};
        texture.GetDesc(&desc);
        if (!desc.Width || !desc.Height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
            desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1)
            return {E_INVALIDARG, "desktop_format"};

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
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const auto result = context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(result))
            return {result, "Map"};
        {
            const QImage view(static_cast<const uchar *>(mapped.pData), int(desc.Width), int(desc.Height),
                              mapped.RowPitch, QImage::Format_RGB32);
            const QSize limit = rotation_ == 90 || rotation_ == 270 ? QSize(720, 1280) : QSize(1280, 720);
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
        QImage desktop;
        const auto deadline = Clock::now() + 4s;
        auto lastFrame = Clock::now();
        while (!stop.stop_requested()) {
            const auto next = Clock::now() + 34ms;
            bool updated = false;
            DxgiCapture::Result read{S_OK, nullptr};
            result = capture.withFrame(16, [&](ID3D11Texture2D &texture, const DXGI_OUTDUPL_FRAME_INFO &info) {
                if (info.LastPresentTime.QuadPart != 0 || desktop.isNull()) {
                    read = readTexture(texture, desktop);
                    updated = true;
                }
            });
            if (FAILED(result.code) && result.code != DXGI_ERROR_WAIT_TIMEOUT) {
                fail(result);
                return;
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
                const std::lock_guard lock(mutex_);
                latest_ = desktop;
                lastFrame = now;
            }
            std::this_thread::sleep_until(next);
        }
    }

    std::mutex mutex_;
    QString error_;
    QImage latest_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Texture2D> staging_;
    int rotation_ = 0;
    std::jthread worker_{[this](std::stop_token stop) { run(stop); }};
};

}

PreviewSource::Stream openDxgiDesktop()
{
    try {
        return [desktop = std::make_shared<Desktop>()](QString &error) { return desktop->take(error); };
    } catch (const std::system_error &) {
        return {};
    }
}

}
