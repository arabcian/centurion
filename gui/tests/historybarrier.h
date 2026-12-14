#pragma once
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QThread>
#include <QTimer>
#include <functional>
#include <memory>

namespace historytest {
inline std::function<void()> beforeWrite;

inline bool probe(bool block, const std::function<void()> &save) {
    struct Gate { QSemaphore event, done; bool passed = false; };
    auto gate = std::make_shared<Gate>();
    beforeWrite = [gate, block] {
        QTimer::singleShot(0, QCoreApplication::instance(), [gate] { gate->event.release(); });
        gate->passed = !block || gate->event.tryAcquire(1, 1500);
        gate->done.release();
    };
    save();
    QElapsedTimer timer;
    timer.start();
    while (!gate->done.tryAcquire(1, 1)) {
        QCoreApplication::processEvents();
        if (timer.elapsed() > 4000) qFatal("history writer did not start");
    }
    beforeWrite = {};
    return gate->passed;
}

// Hold a real write while the owner changes its data, without processing
// queued completions. A later write must never overtake the first one.
inline void duringWrite(const std::function<void()> &save, const std::function<void()> &change) {
    struct Gate { QSemaphore entered, resume; };
    auto gate = std::make_shared<Gate>();
    beforeWrite = [gate] {
        gate->entered.release();
        if (!gate->resume.tryAcquire(1, 4000)) qFatal("history writer stalled");
    };
    save();
    if (!gate->entered.tryAcquire(1, 4000)) qFatal("history writer did not start");
    beforeWrite = {};
    change();
    gate->resume.release();
}
} // namespace historytest
