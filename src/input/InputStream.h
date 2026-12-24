#pragma once

#include <QByteArray>
#include <optional>

namespace remote {

struct Transcript;

struct InputEvent {
    enum Type : quint8 { KeyDown = 1, KeyUp, ButtonDown, ButtonUp, Wheel, ReleaseAll, Move };
    Type type;
    qint16 value = 0;
    quint16 horizontal = 0;
    quint16 vertical = 0;
    bool isKey() const { return type == KeyDown || type == KeyUp; }
    bool operator==(const InputEvent &) const = default;
};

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
    quint64 sent_ = 0;
    quint64 reliable_ = 0;
    quint64 motion_ = 0;
};

}
