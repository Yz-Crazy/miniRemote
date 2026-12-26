#pragma once

#include "core/InputStream.h"

#include <QList>
#include <functional>

namespace remote {

class DesktopKeyboard final {
public:
    using Send = std::function<bool(qint16 key, bool down)>;

    explicit DesktopKeyboard(Send send);
    ~DesktopKeyboard();
    DesktopKeyboard(const DesktopKeyboard &) = delete;
    DesktopKeyboard &operator=(const DesktopKeyboard &) = delete;

    static qint16 virtualKey(int qtKey);
    static bool supported(qint16 key);
    bool receive(const InputEvent &event);
    bool release();
    bool hasHeldKeys() const { return !held_.isEmpty(); }

private:
    Send send_;
    QList<qint16> held_;
};

}
