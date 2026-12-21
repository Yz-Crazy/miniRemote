#include "M0InputSequence.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <thread>
#include <vector>

namespace {

using namespace remote::m0;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

std::atomic_bool cancelled{false};

BOOL WINAPI onConsoleControl(DWORD controlType)
{
    if (controlType != CTRL_C_EVENT && controlType != CTRL_BREAK_EVENT)
        return FALSE;
    cancelled.store(true, std::memory_order_relaxed);
    return TRUE;
}

bool pressed(int virtualKey)
{
    return (GetAsyncKeyState(virtualKey) & 0x8000) != 0;
}

bool waitWhile(std::chrono::milliseconds duration, const auto& allowed)
{
    const auto deadline = Clock::now() + duration;
    for (;;) {
        if (!allowed())
            return false;
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
        if (remaining <= 0ms)
            return true;
        std::this_thread::sleep_for(std::min(remaining, 10ms));
    }
}

constexpr WORD forwardScanCode = 0x11;

const char *eventName(InputEvent event)
{
    switch (event) {
    case InputEvent::ShiftDown: return "shift_down";
    case InputEvent::ShiftUp: return "shift_up";
    case InputEvent::ForwardDown: return "forward_down";
    case InputEvent::ForwardUp: return "forward_up";
    case InputEvent::RightDown: return "right_down";
    case InputEvent::RightUp: return "right_up";
    case InputEvent::MoveRight: return "move_right";
    }
    return "unknown";
}

INPUT nativeEvent(InputEvent event)
{
    INPUT input{};
    switch (event) {
    case InputEvent::ShiftDown:
    case InputEvent::ShiftUp:
    case InputEvent::ForwardDown:
    case InputEvent::ForwardUp: {
        const bool shift = event == InputEvent::ShiftDown || event == InputEvent::ShiftUp;
        const bool release = event == InputEvent::ShiftUp || event == InputEvent::ForwardUp;
        input.type = INPUT_KEYBOARD;
        input.ki.wScan = shift ? 0x2a : forwardScanCode;
        input.ki.dwFlags = KEYEVENTF_SCANCODE | (release ? KEYEVENTF_KEYUP : 0);
        break;
    }
    case InputEvent::RightDown:
    case InputEvent::RightUp:
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = event == InputEvent::RightDown ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        break;
    case InputEvent::MoveRight:
        input.type = INPUT_MOUSE;
        input.mi.dx = 12;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        break;
    }
    return input;
}

int reportResult(QJsonObject report, int exitCode, const char* reason)
{
    report.insert("status", exitCode == 0 ? "PASS" : exitCode == 1 ? "FAIL" : "NOT_RUN");
    report.insert("reason", reason);
    report.insert("game_response_status", "NOT_RUN");
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact);
    return exitCode;
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Locally test Shift+W or right-button + relative mouse on an authorized foreground game. "
                                     "After launching, switch to the specified window within five seconds. Escape aborts.");
    parser.addHelpOption();
    const QCommandLineOption windowOption("window-title", "Exact title of the authorized game window.", "title");
    const QCommandLineOption scenarioOption("scenario", "Input sequence: keyboard or mouse.", "name");
    parser.addOptions({windowOption, scenarioOption});
    parser.process(app);
    const auto title = parser.value(windowOption);
    const auto scenario = parser.value(scenarioOption);
    QJsonObject report{{"scope", "sendinput_sequence"}, {"scenario", scenario}, {"accepted_events", 0},
                       {"accepted_sequence", QJsonArray{}}};
    if (title.isEmpty() || title.size() >= 1024 || !parser.positionalArguments().isEmpty()
        || (scenario != "keyboard" && scenario != "mouse"))
        return reportResult(report, 2, "invalid_arguments");

    if (!SetConsoleCtrlHandler(onConsoleControl, TRUE)) {
        report.insert("win32_error", qint64(GetLastError()));
        return reportResult(report, 1, "console_handler_failed");
    }
    const auto notCancelled = [] { return !cancelled.load(std::memory_order_relaxed) && !pressed(VK_ESCAPE); };
    QTextStream(stderr) << "Switch to the authorized game window now. Input starts in five seconds.\n";
    if (!waitWhile(5s, notCancelled))
        return reportResult(report, 2, "cancelled");

    const HWND target = GetForegroundWindow();
    DWORD targetProcess = 0;
    const DWORD targetThread = target ? GetWindowThreadProcessId(target, &targetProcess) : 0;
    wchar_t currentTitle[1024]{};
    const int titleSize = target ? GetWindowTextW(target, currentTitle, int(std::size(currentTitle))) : 0;
    if (!targetThread || !titleSize || titleSize == int(std::size(currentTitle)) - 1
        || QString::fromWCharArray(currentTitle, titleSize) != title)
        return reportResult(report, 2, "foreground_title_mismatch");

    const auto forwardKey = MapVirtualKeyExW(forwardScanCode, MAPVK_VSC_TO_VK_EX, GetKeyboardLayout(targetThread));
    if (forwardKey == 0)
        return reportResult(report, 2, "forward_key_unmapped");
    if (pressed(int(forwardKey)) || pressed(VK_SHIFT) || pressed(VK_CONTROL) || pressed(VK_MENU)
        || pressed(VK_LWIN) || pressed(VK_RWIN) || pressed(VK_RBUTTON) || pressed(VK_LBUTTON))
        return reportResult(report, 2, "local_input_already_held");

    const char* stopReason = "cancelled";
    const auto allowed = [&] {
        if (!notCancelled())
            return false;
        DWORD process = 0;
        if (GetForegroundWindow() == target && GetWindowThreadProcessId(target, &process) == targetThread
            && process == targetProcess)
            return true;
        stopReason = "foreground_changed";
        return false;
    };
    std::vector<InputEvent> accepted;
    accepted.reserve(12);
    int rejected = 0;
    DWORD firstError = 0;
    const auto send = [&](InputEvent event) {
        INPUT input = nativeEvent(event);
        SetLastError(ERROR_SUCCESS);
        if (SendInput(1, &input, int(sizeof(input))) == 1) {
            accepted.push_back(event);
            return true;
        }
        if (rejected++ == 0)
            firstError = GetLastError();
        return false;
    };
    const auto start = Clock::now();
    const auto result = runInputSequence(scenario == "keyboard" ? InputScenario::Keyboard : InputScenario::Mouse,
                                         send, [&](auto duration) { return waitWhile(duration, allowed); });
    report.insert("elapsed_ms", qint64(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()));
    QJsonArray sequence;
    for (const auto event : accepted)
        sequence.append(QString::fromLatin1(eventName(event)));
    report.insert("accepted_events", qint64(accepted.size()));
    report.insert("accepted_sequence", sequence);
    report.insert("rejected_events", rejected);
    report.insert("release_failures", result.releaseFailures);
    report.insert("unreleased_controls", result.unreleasedControls);
    if (rejected > 0)
        report.insert("first_win32_error", qint64(firstError));
    if (result.releaseFailures > 0)
        return reportResult(report, 1, result.unreleasedControls ? "input_not_released" : "release_retried");
    if (result.outcome == InputOutcome::SendFailed)
        return reportResult(report, 1, "sendinput_rejected");
    if (result.outcome == InputOutcome::Stopped)
        return reportResult(report, 2, stopReason);
    return reportResult(report, 0, "sequence_accepted");
}
