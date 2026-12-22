#pragma once
// What a CPU test "pass" covered: which CPUs, which load, the temperature range seen and for how long.
// A short scan (CO Search probes, a few minutes) is labelled apart from a long verification, so the
// history does not let a quick pass read like an hour of evidence. Absent fields stay "unknown".
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <algorithm>

namespace stresscoverage {

constexpr qint64 LONG_SECONDS = 20 * 60;  // a run at least this long (all cycles) counts as a verification

enum class Kind { ShortScan, LongVerification, Unknown };

/// A per-core run that ended: `seconds` is the elapsed time of the whole test, shared by its CPUs, cycles included.
/// Until then (a crash leaves it so) it is the time planned for each core in one cycle. Only an ended run has "chunks".
inline bool sharedTotal(const QJsonObject &r) {
    return r.value("mode").toString() == QLatin1String("percore") && r.contains("chunks");
}

inline Kind kind(const QJsonObject &r) {
    const qint64 s = r.value("seconds").toInteger(-1), cycles = std::max<qint64>(1, r.value("cycles").toInteger(1));
    if (s <= 0) return Kind::Unknown;
    qint64 perCpu = s;
    if (sharedTotal(r)) {
        const qsizetype cpus = r.value("cpus").toArray().size();
        if (cpus == 0 && s >= LONG_SECONDS) return Kind::Unknown;  // one core got at most `s`
        perCpu = s / std::max<qsizetype>(1, cpus);
    } else if (r.value("mode").toString() == QLatin1String("percore")) perCpu = s * cycles;
    return perCpu >= LONG_SECONDS ? Kind::LongVerification : Kind::ShortScan;
}

/// "0-3,8" style list of CPU numbers.
inline QString cpuRanges(QList<int> cpus) {
    std::sort(cpus.begin(), cpus.end());
    cpus.erase(std::unique(cpus.begin(), cpus.end()), cpus.end());
    QStringList out;
    for (int i = 0; i < cpus.size();) {
        int j = i;
        while (j + 1 < cpus.size() && cpus[j + 1] == cpus[j] + 1) ++j;
        out << (i == j ? QString::number(cpus[i]) : QStringLiteral("%1-%2").arg(cpus[i]).arg(cpus[j]));
        i = j + 1;
    }
    return out.join(QLatin1Char(','));
}

inline QString describe(const QJsonObject &r) {
    QList<int> cpus;
    for (const auto &c : r.value("cpus").toArray()) cpus << c.toInt();
    QStringList p;
    p << (cpus.isEmpty() ? QStringLiteral("CPUs: unknown") : QStringLiteral("CPUs %1 (%2)").arg(cpuRanges(cpus)).arg(cpus.size()));
    p << QStringLiteral("load %1").arg(r.value("load").toString().toUpper());
    if (r.value("temp_min").isDouble() && r.value("temp_max").isDouble())
        p << QStringLiteral("%1–%2 °C").arg(r.value("temp_min").toDouble(), 0, 'f', 0).arg(r.value("temp_max").toDouble(), 0, 'f', 0);
    else p << QStringLiteral("temperature: unknown");
    const qint64 s = r.value("seconds").toInteger(-1);
    if (s > 0 && sharedTotal(r))
        p << (cpus.isEmpty() ? QStringLiteral("%1 s in total").arg(s) : QStringLiteral("%1 s per CPU, %2 s in total").arg(s / cpus.size()).arg(s));
    else p << (s > 0 ? QStringLiteral("%1 s × %2 cycle(s)").arg(s).arg(std::max<qint64>(1, r.value("cycles").toInteger(1))) : QStringLiteral("duration unknown"));
    const Kind k = kind(r);
    p << (k == Kind::LongVerification ? QStringLiteral("long verification") : k == Kind::ShortScan ? QStringLiteral("short scan") : QStringLiteral("length unknown"));
    return p.join(QStringLiteral(" · "));
}

} // namespace stresscoverage
