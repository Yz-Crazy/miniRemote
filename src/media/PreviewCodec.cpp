#include "PreviewCodec.h"

#include <QBuffer>
#include <QImageReader>

namespace remote {
namespace {

bool fitsPreview(const QSize &size)
{
    return !size.isEmpty() && size.width() <= PreviewMaxSize.width() &&
           size.height() <= PreviewMaxSize.height();
}

} // namespace

QByteArray encodePreview(const QImage &frame)
{
    if (frame.isNull())
        return {};
    const auto scaled = fitsPreview(frame.size()) ? frame
        : frame.scaled(PreviewMaxSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray data;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly) || !scaled.save(&buffer, "JPEG", 65) ||
        data.size() > PreviewMaxBytes)
        return {};
    return data;
}

QImage decodePreview(const QByteArray &jpeg)
{
    if (!jpeg.startsWith("\xff\xd8\xff") || jpeg.size() > PreviewMaxBytes)
        return {};
    QBuffer buffer;
    buffer.setData(jpeg);
    if (!buffer.open(QIODevice::ReadOnly))
        return {};
    QImageReader reader(&buffer, "jpeg");
    reader.setAutoDetectImageFormat(false);
    const auto size = reader.size();
    if (!fitsPreview(size))
        return {};
    const auto frame = reader.read();
    return frame.size() == size ? frame : QImage{};
}

} // namespace remote
