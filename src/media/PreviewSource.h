#pragma once

#include <QImage>
#include <QString>
#include <QTimer>

#include <functional>

namespace remote {

class Session;

class PreviewSource {
public:
    using Capture = std::function<QImage()>;
    using Stream = std::function<QImage(QString &error)>;
    using OpenStream = std::function<Stream()>;
    PreviewSource(Session &session, Capture capture);
    PreviewSource(Session &session, OpenStream open);
    static OpenStream forHost(Session &session, bool testPicture, QString &description);

private:
    QTimer timer_;
    Stream stream_;
};

} // namespace remote
