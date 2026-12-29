#include "DesktopKeyboard.h"

#include <Qt>
#include <utility>

namespace remote {
namespace {

struct Key {
    int qtKey;
    qint16 code;
};

constexpr Key SpecialKeys[] = {
    {Qt::Key_Backspace, 0x08}, {Qt::Key_Tab, 0x09}, {Qt::Key_Backtab, 0x09},
    {Qt::Key_Return, 0x0d}, {Qt::Key_Enter, 0x0d}, {Qt::Key_Shift, 0x10},
    {Qt::Key_Control, 0x11}, {Qt::Key_Space, 0x20}, {Qt::Key_PageUp, 0x21},
    {Qt::Key_PageDown, 0x22}, {Qt::Key_End, 0x23}, {Qt::Key_Home, 0x24},
    {Qt::Key_Left, 0x25}, {Qt::Key_Up, 0x26}, {Qt::Key_Right, 0x27},
    {Qt::Key_Down, 0x28}, {Qt::Key_Insert, 0x2d}, {Qt::Key_Delete, 0x2e},
    // Windows OEM virtual keys. The actual key event supplies these through
    // nativeVirtualKey on Windows, while the Qt mapping keeps the test path
    // deterministic on every platform.
    {Qt::Key_Semicolon, 0xba}, {Qt::Key_Plus, 0xbb}, {Qt::Key_Comma, 0xbc},
    {Qt::Key_Minus, 0xbd}, {Qt::Key_Period, 0xbe}, {Qt::Key_Slash, 0xbf},
    {Qt::Key_QuoteLeft, 0xc0}, {Qt::Key_BracketLeft, 0xdb},
    {Qt::Key_Backslash, 0xdc}, {Qt::Key_BracketRight, 0xdd},
    {Qt::Key_Apostrophe, 0xde},
};

bool alphanumeric(int key)
{
    return (key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9');
}

}

DesktopKeyboard::DesktopKeyboard(Send send) : send_(std::move(send)) {}

DesktopKeyboard::~DesktopKeyboard()
{
    release();
}

qint16 DesktopKeyboard::virtualKey(int qtKey)
{
    if (alphanumeric(qtKey))
        return qint16(qtKey);
    for (const auto &key : SpecialKeys) {
        if (key.qtKey == qtKey)
            return key.code;
    }
    return 0;
}

bool DesktopKeyboard::supported(qint16 key)
{
    for (const auto &entry : SpecialKeys) {
        if (entry.code == key)
            return true;
    }
    return alphanumeric(key);
}

bool DesktopKeyboard::receive(const InputEvent &event)
{
    if (event.type == InputEvent::ReleaseAll)
        return release();
    const bool down = event.type == InputEvent::KeyDown;
    if ((!down && event.type != InputEvent::KeyUp) || !supported(event.value))
        return false;
    if (held_.contains(event.value) == down)
        return true;
    if (!send_(event.value, down))
        return false;
    if (down)
        held_.append(event.value);
    else
        held_.removeOne(event.value);
    return true;
}

bool DesktopKeyboard::release()
{
    for (auto index = held_.size(); index > 0; --index) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (send_(held_.at(index - 1), false)) {
                held_.removeAt(index - 1);
                break;
            }
        }
    }
    return held_.isEmpty();
}

}
