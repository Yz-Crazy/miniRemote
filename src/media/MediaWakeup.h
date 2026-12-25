#pragma once

#include <QObject>

#include <atomic>
#include <functional>
#include <memory>
#include <utility>

namespace remote {

// The producer must stop before its Qt context is destroyed. Only the producer
// owns the pending flag, so queued work expires when the stream closes.
inline std::function<void()> mediaWakeup(QObject &context, std::function<void()> consume)
{
    return [&context, consume = std::move(consume), pending = std::make_shared<std::atomic_bool>(false)] {
        if (pending->exchange(true))
            return;
        QMetaObject::invokeMethod(&context, [weak = std::weak_ptr(pending), consume] {
            if (auto active = weak.lock()) {
                // Allow the next notification while the consumer drains the latest frame.
                active->store(false);
                consume();
            }
        }, Qt::QueuedConnection);
    };
}

}
