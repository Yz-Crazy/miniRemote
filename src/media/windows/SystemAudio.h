#pragma once

#include <QHostAddress>
#include <functional>

namespace remote {

class VideoPeer;

QString captureSystemAudio(VideoPeer &peer, const QHostAddress &address, const std::function<bool()> &active);
QString playSystemAudio(VideoPeer &peer, const QHostAddress &address, const std::function<bool()> &active);

}
