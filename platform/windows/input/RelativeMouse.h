#pragma once

#include <QAbstractNativeEventFilter>
#include <QPoint>
#include <QObject>
#include <Windows.h>

namespace remote {

class RelativeMouse final : public QObject, private QAbstractNativeEventFilter {
    Q_OBJECT

public:
    ~RelativeMouse() override;
    bool start(HWND window, QPoint center);
    void stop();
    bool active() const { return target_ != nullptr; }

signals:
    void moved(int dx, int dy);
    void cancelled();

private:
    bool nativeEventFilter(const QByteArray &, void *message, qintptr *) override;
    HWND target_ = nullptr;
    POINT previous_{};
    RECT clip_{};
};

}
