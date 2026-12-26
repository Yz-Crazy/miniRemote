#pragma once

#include "CaptureFrame.h"
#include "CaptureTiming.h"
#include "core/VideoQuality.h"

#include <QChronoTimer>
#include <QImage>
#include <QString>

#include <functional>

namespace remote {

class Session;

class PreviewSource {
public:
    using Capture = std::function<QImage()>;
    using Ready = std::function<void()>;
    struct Stream {
        std::function<CaptureFrame(QString &error, const VideoQuality &quality, CaptureTiming &timing)> take;
        // Self-paced sources notify Ready and receive quality changes immediately.
        std::function<void(const VideoQuality &)> setQuality;
        // A terminal error must still reach the session when taking a frame is deferred.
        std::function<QString()> pendingError = {};
    };
    using OpenStream = std::function<Stream(Ready)>;
    PreviewSource(Session &session, Capture capture);
    PreviewSource(Session &session, OpenStream open);
    static OpenStream forHost(Session &session, bool testPicture, QString &description);

private:
    void deliver(Session &session);
    QChronoTimer timer_;
    Stream stream_;
};

} // namespace remote
