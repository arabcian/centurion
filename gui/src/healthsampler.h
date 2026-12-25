#pragma once
// Health Center samplers (features 10, 13, 20, 22, 23, 26, 27, 35, 39, 41, 4): one 10-second timer for the whole
// app. Every tick reads PSI, memory, swap, zram, reclaim and interrupt totals into a one-hour ring (saved every
// ten minutes, and at once on a critical event). Every ten minutes it notes the largest processes and the power
// limits; every hour the file systems, the AER counters, the driver bindings of this boot, the thermal trend from
// the flight recorder and the stable reference. Around a system sleep it notes both sides for the sleep diff.
// The reads run on a worker, one at a time; none touches the dGPU (no NVML, no link reads of a suspended
// device). Nothing here changes a setting.
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

class QTimer;

class HealthSampler : public QObject {
    Q_OBJECT
public:
    explicit HealthSampler(QObject *parent = nullptr);
    /// Saves the pressure ring now (a critical event: the minutes before it must survive a crash).
    void persistNow();

private Q_SLOTS:
    void prepareForSleep(bool sleeping);

private:
    void tick(int step);
    QTimer *timer_;
    qint64 ticks_ = -1;          // ten-second units since the start; -1 = nothing ran yet
    int step_ = 1;
    bool busy_ = false;
    bool persistPending_ = false;
    QJsonArray ring_;            // pressureSample()s, oldest first
    QJsonObject sleepBefore_;    // sleepSide() before the current sleep, read on a worker
    quint64 sleepSession_ = 0;   // one per PrepareForSleep(true): pairs a "before" with its own wake
};
