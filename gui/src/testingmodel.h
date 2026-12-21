#pragma once
#include "diagreport.h"
#include <QJsonArray>
#include <QMap>
#include <QSet>
#include <optional>

namespace healthtesting {
struct PowerSample {
    QString boot, profile, supply;
    std::optional<double> watts;
};

/// Same boot, power source and profile, all of them known.
bool samePower(const PowerSample &a, const PowerSample &b);
PowerSample powerSample(const QString &root = {});

/// What Testing changed, from root's journal (centurion_helpers::testing_journal). Newest change first.
struct ChangeLog {
    QStringList active;    // can be restored now
    QStringList crashed;   // in effect when an earlier session ended unexpectedly
    QString crashedBoot;
};
ChangeLog changeLog(const QString &root = {});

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
/// `judgePower` false leaves out the battery finding, for a caller with its own.
diag::Report pcieComparison(const LinkRun &a, const LinkRun &b, bool judgePower = true);
/// One automatic A-B-B-A run (TestingExperiment).
struct AbRun {
    QString setting, valueA, valueB;
    QList<QList<PowerSample>> blocks;  // A, B, B, A
    LinkRun a, b;                      // link readings around the first A block and around both B blocks
    QJsonArray latencyA, latencyB;     // health-reader disk_latency; empty when no NVMe drive is behind the setting
    QString latencyError;
    QString error;                     // why it ended early; empty = complete
};
diag::Report abReport(const AbRun &run);

/// The experiment journal: one record per finished A/B run, in the user's data directory. `write` is the run's
/// testing_write request. Runs with the same setting, values and profile are repeats of each other.
QJsonObject abRecord(const AbRun &run, const QJsonObject &write, const QString &root = {});
/// Every saved run, oldest first. `readable` false = the file exists but cannot be used.
QJsonArray savedRuns(bool *readable = nullptr);
/// Adds the record to `runs` and saves them. Empty = saved, else the reason; `runs` holds the record either way.
QString saveRun(const QJsonObject &record, QJsonArray &runs);
/// What the repeats of `record` in `runs` say together.
diag::Finding repeatFinding(const QJsonArray &runs, const QJsonObject &record);
diag::Report runJournal(const QJsonArray &runs, bool readable = true);
diag::Report latencyReport(const QJsonArray &disks);
/// NvmeLoad runs of this visit, oldest first; the findings are about the last one.
diag::Report nvmeLoad(const QJsonArray &runs);
diag::Report nvmeThermal(const QJsonObject &before, const QJsonObject &now);
QJsonObject nvidiaSnapshot(const QString &root = {});
diag::Report nvidiaOptions(const QJsonObject &before, const QJsonObject &now);

struct LimitSample {
    PowerSample power;
    QMap<QString, QString> limits;
    QMap<QString, QString> actors;
    qint64 elapsedMs = -1;
};
LimitSample limitSample();
diag::Report firmwareLimits(const QList<LimitSample> &samples);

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
