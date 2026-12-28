#include "WindowsInput.h"

#include "session/Session.h"

#include <Windows.h>
#include <array>

namespace remote {
namespace {

struct Button {
    int key;
    DWORD down;
    DWORD up;
    DWORD data;
};

constexpr std::array<Button, 5> Buttons{{
    {VK_LBUTTON, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0},
    {VK_RBUTTON, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0},
    {VK_MBUTTON, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0},
    {VK_XBUTTON1, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON1},
    {VK_XBUTTON2, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON2},
}};

bool pressed(int key)
{
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

bool sendKey(qint16 key, bool down)
{
    if (down && (pressed(VK_ESCAPE) || pressed(key) || pressed(VK_LWIN) || pressed(VK_RWIN) ||
                 pressed(VK_MENU)))
        return false;
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = WORD(key);
    if (!down)
        input.ki.dwFlags = KEYEVENTF_KEYUP;
    if ((key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT || key == VK_DELETE)
        input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    return SendInput(1, &input, int(sizeof(input))) == 1;
}

bool sendMouse(const InputEvent &event, bool position, unsigned held)
{
    INPUT input{};
    input.type = INPUT_MOUSE;
    auto &mouse = input.mi;
    if (position) {
        if (pressed(VK_ESCAPE))
            return false;
        for (size_t index = 0; index < Buttons.size(); ++index) {
            if (!(held & (1u << index)) && pressed(Buttons[index].key))
                return false;
        }
        if (!event.relative)
            mouse.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
        else if (event.horizontal || event.vertical)
            mouse.dwFlags = MOUSEEVENTF_MOVE;
        mouse.dx = event.horizontal;
        mouse.dy = event.vertical;
    }
    switch (event.type) {
    case InputEvent::ButtonDown:
    case InputEvent::ButtonUp: {
        const auto &button = Buttons.at(size_t(event.value - 1));
        mouse.dwFlags |= event.type == InputEvent::ButtonDown ? button.down : button.up;
        mouse.mouseData = button.data;
        break;
    }
    case InputEvent::Wheel:
        mouse.dwFlags |= MOUSEEVENTF_WHEEL;
        mouse.mouseData = static_cast<DWORD>(event.value);
        break;
    case InputEvent::Move:
        break;
    default:
        return false;
    }
    return SendInput(1, &input, int(sizeof(input))) == 1;
}

}

void installWindowsInput(Session &session)
{
    if (!session.setDesktopInput(sendMouse, sendKey))
        return;
    auto *cancel = new QTimer(&session);
    cancel->setInterval(20);
    QObject::connect(&session, &Session::changed, cancel, [&session, cancel] {
        if (session.controlAllowed() && session.previewRequested()) {
            if (!cancel->isActive())
                cancel->start();
        } else {
            cancel->stop();
        }
    });
    QObject::connect(cancel, &QTimer::timeout, &session, [&session] {
        if (pressed(VK_ESCAPE))
            session.setControlAllowed(false);
    });
}

}
