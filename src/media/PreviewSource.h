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
    PreviewSource(Session &session, Capture capture);
    static Capture forHost(bool testPicture, QString &description);

private:
    QTimer timer_;
    Capture capture_;
};

} // namespace remote
