#pragma once
#include "helperstream.h"
#include "testingmodel.h"
#include <QElapsedTimer>
#include <QTimer>
#include <functional>

/// Watches the power limits for up to an hour and records what else happened around each change. Reads only, so it goes on
/// while its page is hidden or locked.
class LimitWatch : public QObject {
    Q_OBJECT
public:
    /// Reads the firmware limits and the power context, off the GUI thread.
    using Sampler = std::function<void(std::function<void(healthtesting::LimitSample)>)>;
    LimitWatch(Sampler sampler, int lengthMs, int intervalMs, QObject *parent);
    /// `launcher` starts the helper for the CPU's effective limits; empty = firmware limits only.
    void start(const QString &launcher);
    void stop(bool complete = false);
    const healthtesting::LimitLog &log() const { return log_; }
    healthtesting::LimitLog &log() { return log_; }
    qint64 elapsedMs() const { return clock_.elapsed(); }

Q_SIGNALS:
    void sampled();
    void finished();

private:
    void tick();
    void readEffective(const QJsonObject &line);
    Sampler sampler_;
    healthtesting::LimitLog log_;
    HelperStream stream_;
    QMap<QString, double> effective_;
    const QMap<uint, QStringList> wmi_ = healthtesting::wmiInventory();
    QTimer timer_;
    QElapsedTimer clock_;
    int lengthMs_;
    qint64 effectiveMs_ = 0, lastMs_ = 0;
    QDateTime lastTime_;
    bool sampling_ = false;
};
