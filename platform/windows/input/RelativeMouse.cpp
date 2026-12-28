#include "RelativeMouse.h"

#include <QCoreApplication>
#include <vector>

namespace remote {

RelativeMouse::~RelativeMouse()
{
    stop();
}

bool RelativeMouse::start(HWND window, QPoint center)
{
    if (target_ || !window || GetForegroundWindow() != window || !GetCursorPos(&previous_))
        return false;
    RECT current{};
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const RECT desktop{left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                       top + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    if (!GetClipCursor(&current) || !EqualRect(&current, &desktop))
        return false;
    POINT point{center.x(), center.y()};
    if (!ClientToScreen(window, &point) || GetAncestor(WindowFromPoint(point), GA_ROOT) != window)
        return false;

    // Raw mouse registration is process-wide. Never displace another consumer.
    UINT count = 0;
    if (GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE)) != 0)
        return false;
    std::vector<RAWINPUTDEVICE> devices(count);
    if (count && GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE)) != devices.size())
        return false;
    for (const auto &device : devices) {
        if (device.usUsagePage == 1 && device.usUsage == 2)
            return false;
    }
    const RAWINPUTDEVICE mouse{1, 2, 0, window};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
        return false;
    target_ = window;
    clip_ = {point.x, point.y, point.x + 1, point.y + 1};
    if (GetForegroundWindow() != window || !ClipCursor(&clip_)) {
        stop();
        return false;
    }
    QCoreApplication::instance()->installNativeEventFilter(this);
    return true;
}

void RelativeMouse::stop()
{
    if (!target_)
        return;
    const auto window = target_;
    target_ = nullptr;
    if (auto *app = QCoreApplication::instance())
        app->removeNativeEventFilter(this);
    const RAWINPUTDEVICE remove{1, 2, RIDEV_REMOVE, nullptr};
    if (!RegisterRawInputDevices(&remove, 1, sizeof(remove)))
        qWarning("Cannot remove raw mouse registration");
    RECT current{};
    if (!GetClipCursor(&current) || EqualRect(&current, &clip_)) {
        if (!ClipCursor(nullptr))
            qWarning("Cannot release mouse confinement");
        else if (GetForegroundWindow() == window)
            SetCursorPos(previous_.x, previous_.y);
    }
}

bool RelativeMouse::nativeEventFilter(const QByteArray &, void *message, qintptr *)
{
    const auto &msg = *static_cast<MSG *>(message);
    if (!target_ || msg.hwnd != target_)
        return false;
    if (msg.message == WM_KILLFOCUS || msg.message == WM_ENTERSIZEMOVE ||
        msg.message == WM_CANCELMODE || msg.message == WM_DESTROY) {
        emit cancelled();
    } else if (msg.message == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(msg.wParam) == RIM_INPUT) {
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        RECT current{};
        if (GetForegroundWindow() != target_ || !GetClipCursor(&current) || !EqualRect(&current, &clip_) ||
            GetRawInputData(reinterpret_cast<HRAWINPUT>(msg.lParam), RID_INPUT, &raw, &size,
                            sizeof(RAWINPUTHEADER)) == UINT(-1)) {
            emit cancelled();
        } else if (raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
            if (raw.data.mouse.lLastX || raw.data.mouse.lLastY)
                emit moved(raw.data.mouse.lLastX, raw.data.mouse.lLastY);
        }
    }
    // Let Qt dispatch WM_INPUT to DefWindowProc for foreground input cleanup.
    return false;
}

}
