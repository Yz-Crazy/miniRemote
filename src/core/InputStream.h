#pragma once

#include "api/InputEvent.h"

#include <QByteArray>
#include <optional>

namespace remote {

struct Transcript;

struct InputPacket {
    static constexpr int Size = 48;
    bool motion = false;
    QByteArray bytes;
};

class InputStream {
public:
    InputPacket encode(const Transcript &session, const InputEvent &event);
    std::optional<InputEvent> decode(const Transcript &session, const InputPacket &packet);

private:
    struct Capture {
        quint16 id = 0;
        bool active = false;
        quint32 x = 0;
        quint32 y = 0;
    };
    Capture outgoing_, incoming_;
    quint64 sent_ = 0;
    quint64 reliable_ = 0;
    quint64 motion_ = 0;
};

}
