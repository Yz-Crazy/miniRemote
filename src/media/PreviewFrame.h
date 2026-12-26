#pragma once

#include "api/VideoFrame.h"
#include "webrtc-m0/VideoBridge.h"

#include <QImage>
#include <memory>

namespace remote {

struct PreviewFrame {
    QImage pixels;
    std::shared_ptr<const RemoteFrame> native;

    QSize size() const { return native ? QSize(native->width, native->height) : pixels.size(); }
    bool isNull() const { return !native && pixels.isNull(); }

    QImage image() const
    {
        if (!native)
            return pixels;
        QImage result(size(), QImage::Format_RGB32);
        if (result.isNull() || !native->readArgb(native->handle, result.bits()))
            return {};
        return result;
    }

    VideoFrame videoFrame() const;
};

} // namespace remote
