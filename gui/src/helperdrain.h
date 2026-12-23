#pragma once
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QProcess>

/// Lets the root helpers end before the application object deletes their QProcess. The sensor streams belong to the
/// application and end at stdin EOF; deleting one that still runs kills pkexec and prints "QProcess: Destroyed while
/// process is still running". Declare it right after the application: it then runs once the windows are gone.
class HelperDrain {
public:
    explicit HelperDrain(QCoreApplication &app, int timeoutMs = 1000) : app_(app), timeoutMs_(timeoutMs) {}
    ~HelperDrain() {
        const auto processes = app_.findChildren<QProcess *>(Qt::FindDirectChildrenOnly);
        // All of them first, so that they end side by side and share one time limit.
        for (QProcess *p : processes) p->closeWriteChannel();
        const QDeadlineTimer deadline(timeoutMs_);
        for (QProcess *p : processes)
            if (p->state() != QProcess::NotRunning) p->waitForFinished(int(deadline.remainingTime()));
    }
    Q_DISABLE_COPY_MOVE(HelperDrain)

private:
    QCoreApplication &app_;
    const int timeoutMs_;
};
