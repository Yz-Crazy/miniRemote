#pragma once

#include <AudioToolbox/AudioQueue.h>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <functional>

namespace remote {

class VideoPeer;

struct MacAudioPlayback {
    VideoPeer &peer;
    std::function<bool()> active;
    QString error{};
    QDeadlineTimer deadline{};

    static AudioStreamBasicDescription format();
    bool fill(AudioQueueBuffer &buffer);
};

QString playSystemAudio(VideoPeer &peer, const QHostAddress &address, const std::function<bool()> &active);

}
