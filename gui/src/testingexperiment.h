#pragma once
#include "testingmodel.h"
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <functional>

/// One automatic A-B-B-A battery comparison of a PCIe setting, with the latency of the NVMe drives behind it. A is the
/// running value, so the whole run needs one write (one password): A is measured, B is written as a trial, and ending
/// the trial brings A back. Root's timer does that even if this process is gone.
class TestingExperiment : public QObject {
    Q_OBJECT
public:
    struct Timing { int settleMs = 15000, blockMs = 30000, intervalMs = 1000; };
    /// The page's readers. Both answer later, on the GUI thread.
    struct Readers {
        std::function<void(std::function<void(healthtesting::PowerSample)>)> power;
        std::function<void(std::function<void(healthtesting::LinkRun)>)> link;
    };
    /// `write` is the dialog's testing_write request for B.
    TestingExperiment(const QJsonObject &write, const QString &valueA, const QString &valueB, Readers readers,
                      Timing timing, QObject *parent);
    void start();
    /// Puts A back when B is on; finished() follows.
    void stop(const QString &reason);

Q_SIGNALS:
    void progress(const QString &text);
    void finished(const healthtesting::AbRun &run);

private:
    void readLink(std::function<void(healthtesting::LinkRun)> next);
    void readLatency(QJsonArray &into, std::function<void()> next);
    void measure(int blocks, std::function<void()> next);
    void tick();
    void write();
    void revert();
    void conclude();
    QString step() const;

    QJsonObject write_;
    Readers readers_;
    Timing timing_;
    healthtesting::AbRun run_;
    healthtesting::PowerSample context_;
    QTimer timer_;
    QElapsedTimer clock_;
    std::function<void()> next_;
    qsizetype first_ = 0;    // block the current measurement starts with
    int count_ = 0;
    int epoch_ = 0;          // answers from before stop() are dropped
    bool sampling_ = false;
    bool helperBusy_ = false;
    bool done_ = false;
    QString trial_;
};
