#pragma once

#include <QByteArray>
#include <QImage>

namespace remote {

inline constexpr int PreviewVersion = 1;
inline constexpr int PreviewMaxBytes = 256 * 1024;
inline constexpr QSize PreviewMaxSize{960, 540};
inline constexpr int PreviewIntervalMs = 125;

QByteArray encodePreview(const QImage &frame);
QImage decodePreview(const QByteArray &jpeg);

} // namespace remote
