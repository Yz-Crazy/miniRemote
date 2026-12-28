#pragma once

#include <QJsonObject>
#include <memory>

namespace remote {

// Called serially on the thread pool, never on the capture or input thread.
class PerformanceProbe {
public:
    PerformanceProbe();
    ~PerformanceProbe();
    QJsonObject sample(quint64 device, bool sending);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace remote
