#pragma once
// What the parts of testingmodel share: how a report starts, how values are read and shown, and the latency of a drive.
#include "testingmodel.h"

#include "diagsources.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>

namespace healthtesting {

class Text { Q_DECLARE_TR_FUNCTIONS(HealthTesting) };

inline QString rd(const QString &root, const QString &path) { return diagsrc::read(root + path, 4096); }
inline QString shown(const QString &v) { return v.isEmpty() ? Text::tr("Unknown") : v; }

inline diag::Report report(const QString &code, const QString &title) {
    diag::Report out;
    out.code = QStringLiteral("testing-") + code;
    out.title = title;
    return out;
}

inline std::optional<double> number(const QJsonValue &v) {
    if (!v.isDouble() || !std::isfinite(v.toDouble())) return {};
    return v.toDouble();
}

/// The middle of the values, or the mean of the two middle ones; empty without values.
inline std::optional<double> median(QList<double> v) {
    if (v.isEmpty()) return {};
    std::sort(v.begin(), v.end());
    return (v.at(v.size() / 2) + v.at((v.size() - 1) / 2)) / 2;
}

/// How much a counter grew, with its `unit` ("%1 s") when there is one.
inline QString countDelta(const QJsonValue &before, const QJsonValue &after, const QString &unit = {}) {
    const auto a = number(before), b = number(after);
    if (!a || !b || *a < 0 || *b < *a) return Text::tr("Unknown");
    const QString grown = QString::number(*b - *a, 'f', 0);
    return unit.isEmpty() ? grown : unit.arg(grown);
}
/// The pauses before a read whose latency is kept apart.
inline const QString latencyGaps[] = {QStringLiteral("long"), QStringLiteral("short")};

struct Latency {
    double low = 0, median = 0, high = 0, p95 = 0; // low and high are the quartiles
    int count = 0;
    bool enough = false;
};

inline Latency latency(QList<double> times) {
    if (times.isEmpty()) return {};
    std::sort(times.begin(), times.end());
    const auto rank = [&](double q) { return times.at(qsizetype(std::ceil(q * double(times.size()))) - 1); };
    return {rank(0.25), rank(0.5), rank(0.75), rank(0.95), int(times.size()), times.size() >= 4};
}

/// µs
inline Latency latency(const QJsonObject &disk, const QString &gap) {
    QList<double> times;
    for (const auto &value : disk.value(gap).toArray()) times << value.toDouble();
    return latency(times);
}

inline QString duration(double us) {
    return us < 1000 ? Text::tr("%1 µs").arg(us, 0, 'f', 0) : Text::tr("%1 ms").arg(us / 1000, 0, 'f', 2);
}
/// Under 20 readings the 95th percentile is the largest of them.
inline QString fewReadings(const Latency &value) {
    return value.count < 20 ? QStringLiteral(" ") + Text::tr("(only %1 readings)").arg(value.count) : QString();
}
inline QString shownLatency(const Latency &value) {
    return value.enough ? QStringLiteral("%1 / %2").arg(duration(value.median), duration(value.p95)) + fewReadings(value) : Text::tr("Unknown");
}
/// -1 = B is sooner, 1 = B is slower. A and B differ only when their middle halves do not overlap.
inline int latencyChange(const Latency &a, const Latency &b) { return b.low > a.high ? 1 : b.high < a.low ? -1 : 0; }

/// The PCIe settings by name, and their values (testingmodel_pcie.cpp).
QString controlLabel(const QString &name);
QString shownSetting(const QString &v, const QString &name);
/// For a B that used less power: more PCIe errors than A in the same time belong in the same sentence.
void addErrorCost(const LinkRun &a, const LinkRun &b, diag::Report &out);
/// The device a row ID names, without what changes over a restart: nvme0 and nvme1 can swap (testingmodel_ab.cpp).
QString stableTarget(const QString &id, const QString &root);

}  // namespace healthtesting
