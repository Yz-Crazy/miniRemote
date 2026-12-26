#include "core/InputStream.h"

#include "core/Protocol.h"

#include <QDataStream>
#include <QIODevice>
#include <algorithm>
#include <limits>

namespace remote {
namespace {

constexpr quint8 InputVersion = 1;

bool valid(const InputEvent &event)
{
    const bool noPosition = !event.horizontal && !event.vertical;
    switch (event.type) {
    case InputEvent::KeyDown:
    case InputEvent::KeyUp:
        return noPosition && event.value > 0 && event.value <= 255;
    case InputEvent::ButtonDown:
    case InputEvent::ButtonUp:
        return event.value >= 1 && event.value <= 5;
    case InputEvent::Wheel:
        return event.value != 0;
    case InputEvent::ReleaseAll:
        return noPosition && !event.value;
    case InputEvent::Move:
        return !event.value;
    }
    return false;
}

}

InputPacket InputStream::encode(const Transcript &session, const InputEvent &event)
{
    if (session.session.size() != IdBytes || session.attempt.size() != IdBytes ||
        sent_ == std::numeric_limits<quint64>::max() || !valid(event))
        return {};
    InputPacket packet{event.type == InputEvent::Move, session.session + session.attempt};
    QDataStream stream(&packet.bytes, QIODevice::Append);
    stream << InputVersion << quint8(event.type) << ++sent_ << event.value << event.horizontal << event.vertical;
    return packet;
}

std::optional<InputEvent> InputStream::decode(const Transcript &session, const InputPacket &packet)
{
    if (packet.bytes.size() != InputPacket::Size || session.session.size() != IdBytes ||
        session.attempt.size() != IdBytes || !packet.bytes.startsWith(session.session + session.attempt))
        return {};
    QDataStream stream(packet.bytes);
    stream.skipRawData(2 * IdBytes);
    quint8 version = 0;
    quint8 type = 0;
    quint64 sequence = 0;
    InputEvent event{};
    stream >> version >> type >> sequence >> event.value >> event.horizontal >> event.vertical;
    event.type = InputEvent::Type(type);
    if (stream.status() != QDataStream::Ok || !stream.atEnd() || version != InputVersion ||
        packet.motion != (event.type == InputEvent::Move) || !valid(event))
        return {};
    auto &last = packet.motion ? motion_ : reliable_;
    if (sequence <= last)
        return {};
    last = sequence;
    if (event.type == InputEvent::ButtonDown || event.type == InputEvent::ButtonUp ||
        event.type == InputEvent::Wheel || event.type == InputEvent::ReleaseAll)
        motion_ = std::max(motion_, sequence);
    return event;
}

}
