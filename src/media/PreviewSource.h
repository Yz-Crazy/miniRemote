#pragma once

#include "VideoQuality.h"

#include <QChronoTimer>
#include <QImage>
#include <QString>

#include <functional>

namespace remote {

class Session;

class PreviewSource {
public:
    using Capture = std::function<QImage()>;
    using Stream = std::function<QImage(QString &error, const VideoQuality &quality)>;
    using OpenStream = std::function<Stream()>;
    PreviewSource(Session &session, Capture capture);
    PreviewSource(Session &session, OpenStream open);
    static OpenStream forHost(Session &session, bool testPicture, QString &description);

private:
    QChronoTimer timer_;
    Stream stream_;
};

} // namespace remote
