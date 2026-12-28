#include "core/InputStream.h"

#include "core/Protocol.h"

#include <QDataStream>
#include <QIODevice>
#include <algorithm>
#include <limits>

namespace remote {
namespace {

constexpr quint8 InputVersion = 1;
constexpr quint8 RelativeVersion = 2;

// Two 24-bit cumulative counters fit the existing 48-byte RTC packet.
// Subtract modulo 2^24 so lost motion and counter wrap do not reverse a turn.
constexpr quint32 Mask = 0xffffff;
qint32 difference(quint32 next, quint32 previous)
{
    return qint32((next - previous + 0x800000) & Mask) - 0x800000;
}

bool valid(const InputEvent &event)
{
    const bool noPosition = !event.horizontal && !event.vertical;
    if (event.relative) {
        if (event.isKey() || event.type == InputEvent::ReleaseAll ||
            event.horizontal < -0x800000 || event.horizontal > 0x7fffff ||
            event.vertical < -0x800000 || event.vertical > 0x7fffff)
            return false;
    } else if (quint32(event.horizontal) > 65535 || quint32(event.vertical) > 65535) {
        return false;
    }
    switch (event.type) {
    case InputEvent::BeginRelative:
        return event.relative && noPosition && !event.value;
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
    auto &capture = outgoing_;
    if (event.relative) {
        const bool begin = event.type == InputEvent::BeginRelative;
        if (sent_ >= std::numeric_limits<quint32>::max() || begin == capture.active ||
            (begin && capture.id == 65535))
            return {};
        if (begin)
            capture = {quint16(capture.id + 1), true};
        capture.x = (capture.x + quint32(event.horizontal)) & Mask;
        capture.y = (capture.y + quint32(event.vertical)) & Mask;
        stream << RelativeVersion << quint8(event.type) << quint32(++sent_) << capture.id << event.value
               << quint8(capture.x >> 16) << quint16(capture.x) << quint8(capture.y >> 16) << quint16(capture.y);
    } else {
        if (event.type == InputEvent::ReleaseAll)
            capture.active = false;
        else if (capture.active && !event.isKey())
            return {};
        stream << InputVersion << quint8(event.type) << ++sent_ << event.value
               << quint16(event.horizontal) << quint16(event.vertical);
    }
    return packet;
}

std::optional<InputEvent> InputStream::decode(const Transcript &session, const InputPacket &packet)
{
    if (packet.bytes.size() != InputPacket::Size || session.session.size() != IdBytes ||
        session.attempt.size() != IdBytes || !packet.bytes.startsWith(session.session + session.attempt))
        return {};
    QDataStream stream(packet.bytes);
    stream.skipRawData(2 * IdBytes);
    quint8 version = 0, type = 0;
    stream >> version >> type;
    InputEvent event{InputEvent::Type(type)};
    quint64 sequence = 0;
    auto capture = incoming_;
    quint16 x = 0, y = 0;
    if (version == RelativeVersion) {
        quint32 serial = 0;
        quint16 id = 0;
        quint8 highX = 0, highY = 0;
        stream >> serial >> id >> event.value >> highX >> x >> highY >> y;
        sequence = serial;
        event.relative = true;
        const quint32 totalX = (quint32(highX) << 16) | x;
        const quint32 totalY = (quint32(highY) << 16) | y;
        if (event.type == InputEvent::BeginRelative) {
            if (capture.active || id != capture.id + 1 || totalX || totalY)
                return {};
            capture = {id, true};
        } else if (!capture.active || id != capture.id) {
            return {};
        } else if (sequence > motion_) {
            // A reliable click can precede a lost move, or arrive after a newer move.
            event.horizontal = difference(totalX, capture.x);
            event.vertical = difference(totalY, capture.y);
            capture.x = totalX;
            capture.y = totalY;
        }
    } else if (version == InputVersion) {
        stream >> sequence >> event.value >> x >> y;
        event.horizontal = x;
        event.vertical = y;
        if (event.type == InputEvent::ReleaseAll)
            capture.active = false;
        else if (capture.active && !event.isKey())
            return {};
    } else {
        return {};
    }
    if (stream.status() != QDataStream::Ok || !stream.atEnd() ||
        packet.motion != (event.type == InputEvent::Move) || !valid(event))
        return {};
    auto &last = packet.motion ? motion_ : reliable_;
    if (sequence <= last)
        return {};
    last = sequence;
    incoming_ = capture;
    if (!event.isKey())
        motion_ = std::max(motion_, sequence);
    return event;
}

}
