#pragma once
#include "diagreport.h"
#include "diagsources.h"
#include <QJsonArray>
#include <QMap>
#include <QSet>
#include <optional>

namespace healthtesting {
struct PowerSample {
    QString boot, profile, supply;
    std::optional<double> watts;
};

PowerSample powerSample(const QString &root = {});

struct LinkRun {
    quint64 captureOrder = 0;
    QList<PowerSample> power;
    std::optional<PowerSample> closingPower;
    diag::Report report;
    QJsonObject start;
    QJsonObject snapshot;
    QString targetsError;
    std::optional<double> latencyMs;
    qint64 windowMs = 0;
};

diag::Report pcieState(const LinkRun &run);
diag::Report pcieComparison(const LinkRun &a, const LinkRun &b);
diag::Report nvmeThermal(const QJsonObject &before, const QJsonObject &now);
QJsonObject nvidiaSnapshot(const QString &root = {});
/// Driver option changes saved in the Testing editor, by "NVreg_…" name, kept across restarts:
/// {before: the running value then, old / saved: Centurion's override ("" = none), boot, version}.
/// Returns `records` with this save added; a save that returns to the old override before it was loaded drops it.
QJsonObject nvidiaTrack(QJsonObject records, const QString &name, const QString &old, const QString &saved, const QJsonObject &snapshot);
/// `config`: tune-helper "nvreg_describe" (every modprobe.d and kernel command line source); empty = not read.
diag::Report nvidiaOptions(const QJsonObject &before, const QJsonObject &now, const QJsonObject &config = {}, const QJsonObject &records = {});

/// What is known about past sleeps, for the trials the user marked.
struct SleepEvidence {
    QList<QJsonObject> sleeps, died;   // sleep.log and sleep-failed.log, oldest first
    QString inflight, boot;            // "<boot> <time> <kind>" of a sleep without a resume; the current boot
    QList<diagsrc::LogLine> events;    // saved Xid and GSP events
    bool eventsRead = false;           // false: no saved event log, so "none" would be a guess
    struct Difference { qint64 before, after; QStringList text; };
    QList<Difference> differences;     // HC13
};
/// Sleep trials, oldest first: {t, boot, driver, kernel, gpu_mode, options, vram_mib, fail} when marked; then `state`
/// ("" waiting, "resumed", "refused", "lost", "unrecorded") with the matched sleep, its events and the user's `display`
/// answer ("ok" / "problem"). A trial takes the first sleep of its own boot after the mark; a result once found is kept.
QJsonArray sleepResolve(const QJsonArray &trials, const SleepEvidence &evidence);
void sleepTrials(const QJsonArray &trials, diag::Report &out);

/// One reading of the Power Limit Drift observation. A source that did not read stays empty, never zero.
struct LimitSample {
    PowerSample power;
    QMap<QString, QString> limits;      // "<firmware device>/<attribute>" → W, or °C for the two temperature targets
    QMap<QString, QString> actors;
    qint64 elapsedMs = -1;              // monotonic, when the read began
    qint64 suspendNs = -1;              // CLOCK_BOOTTIME - CLOCK_MONOTONIC: a jump means the machine slept
    QMap<QString, QString> conditions;  // scene, scene_state, games, x3d, epp, governor, boost, charge_type, battery_status
    std::optional<double> cpuWatts, cpuCelsius;
    QString cpuSource;
    struct Gpu {
        QString address, runtime;       // the NVIDIA display controller and its runtime PM state (reading it wakes nothing)
        std::optional<double> watts, limitWatts, celsius, usage;
        std::optional<QString> reasons; // empty text = nothing limits the clocks
    } gpu;
    bool adapterOnline = false;         // confirmed, not inferred from the battery status
    int batteryPct = -1;
    double batteryWh = -1;
};
/// CPU package power from zenpower's RAPL channel, or nothing.
std::optional<double> zenpowerPackage(const QString &root = {});
/// scaling_governor, EPP, boost and the X3D mode; policies that differ are all named.
QMap<QString, QString> cpuConditions(const QString &root = {});
QMap<QString, QString> powerActors();

struct LimitChange {
    enum Kind { Confirmed, Spike, Unconfirmed };
    QString key;
    Kind kind = Unconfirmed;
    qsizetype sample = 0;         // the first sample that showed the new value
    double from = 0, to = 0;
    qint64 heldMs = 0;            // observed at the new value without a gap
    qint64 returnedMs = -1;       // when the old value was confirmed again
    bool sameContext = false;     // profile, power source, scene and CPU policy did not change around it
};
QList<LimitChange> limitChanges(const QList<LimitSample> &samples);

struct LimitRun {
    enum End { Completed, Stopped, Interrupted };
    struct Mark { qint64 ms; bool loadStarted; };
    QList<LimitSample> samples;
    QList<Mark> marks;
    End end = Completed;
    QString id;
    // health-reader "limit_sources" at both ends of the run.
    struct Sources { QJsonObject reply; QString error; qint64 ms = -1; } first, last;
};
diag::Report firmwareLimits(const LimitRun &run);

struct WmiEvent {
    QString deviceClass, busId;
    uint type = 0;
    bool operator<(const WmiEvent &other) const;
};
struct WmiWindow {
    QMap<WmiEvent, int> counts;
    bool complete = false;
    int gaps = 0;
    QMap<WmiEvent, qint64> firstMs;
    qint64 elapsedMs = -1;
    PowerSample before, after;
};
QMap<uint, QStringList> wmiInventory(const QString &root = {});
diag::Report wmiReport(const QMap<uint, QStringList> &inventory, const WmiWindow &idle,
                       const QList<WmiWindow> &actions, const QString &action);
}
