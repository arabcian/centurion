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
diag::Report pcieComparison(const LinkRun &a, const LinkRun &b);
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
