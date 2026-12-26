#include "PreviewFrame.h"

#include <cstring>

namespace remote {
namespace {

bool fits(QSize size, std::span<std::uint8_t> destination, std::size_t stride)
{
    return !size.isEmpty() && stride / 4 >= std::size_t(size.width()) &&
           destination.size() / stride >= std::size_t(size.height());
}

bool copyRows(const QImage &image, std::span<std::uint8_t> destination, std::size_t stride)
{
    if (image.isNull())
        return false;
    const auto rowBytes = std::size_t(image.width()) * 4;
    for (int row = 0; row < image.height(); ++row)
        std::memcpy(destination.data() + stride * std::size_t(row), image.constScanLine(row), rowBytes);
    return true;
}

} // namespace

VideoFrame PreviewFrame::videoFrame() const
{
    if (size().isEmpty())
        return {};
    VideoFrame frame;
    frame.width = size().width();
    frame.height = size().height();
    if (native) {
        frame.lease = native;
        if (native->texture) {
            frame.getNativeResource = [](const void *context, void *device) {
                const auto &source = *static_cast<const RemoteFrame *>(context);
                return source.texture(source.handle, device);
            };
        }
        if (native->readArgb) {
            frame.copyArgb32 = [](const void *context, std::span<std::uint8_t> destination, std::size_t stride) {
                const auto &source = *static_cast<const RemoteFrame *>(context);
                const QSize size(source.width, source.height);
                if (!fits(size, destination, stride))
                    return false;
                if (stride == std::size_t(source.width) * 4)
                    return source.readArgb(source.handle, destination.data());
                QImage packed(size, QImage::Format_RGB32);
                return !packed.isNull() && source.readArgb(source.handle, packed.bits()) &&
                       copyRows(packed, destination, stride);
            };
        }
    } else {
        frame.lease = std::make_shared<QImage>(pixels);
        frame.copyArgb32 = [](const void *context, std::span<std::uint8_t> destination, std::size_t stride) {
            const auto &source = *static_cast<const QImage *>(context);
            if (!fits(source.size(), destination, stride))
                return false;
            if (source.format() == QImage::Format_RGB32 || source.format() == QImage::Format_ARGB32)
                return copyRows(source, destination, stride);
            return copyRows(source.convertToFormat(QImage::Format_ARGB32), destination, stride);
        };
    }
    frame.context = frame.lease.get();
    return frame;
}

} // namespace remote
