#pragma once
// Descriptive measurement coverage, NOT the calibration model's validity decision.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <QSet>
#include <algorithm>
#include <array>
#include <cmath>

namespace calibrationcoverage {
// The read-only viewer supports these two on-disk formats. Version 11 changes
// power-objective semantics, not the row layout. Version 10 remains historical
// raw evidence; do not interpret its power counts as current solver coverage.
inline constexpr int firstSignatureVersion = 10;
inline constexpr int latestSignatureVersion = 11;
inline bool supportedSignature(const QJsonObject &sig) {
    const auto version = sig.value("version");
    return version.isDouble() &&
        (version.toDouble() == firstSignatureVersion || version.toDouble() == latestSignatureVersion) &&
        sig.value("rows").isArray() && sig.value("fingerprint").isObject();
}
struct Group {
    QStringList fields;
    qsizetype rows = 0;
    std::array<qsizetype, 4> measured{};
    qsizetype unknownWeight = 0;
    qint64 latest = 0; // Unix seconds; 0 = unavailable
    QSet<int> benchmarkVersions;
    qsizetype unknownBenchmark = 0;
};
inline QList<Group> summarize(const QJsonArray &rows) {
    QMap<QString, Group> groups;
    for (const auto &v : rows) {
        if (!v.isObject()) continue;
        const auto row = v.toObject();
        const auto phase = row.value("ph");
        const int p = phase.toInt(-1);
        const auto context = row.value("cx").toString();
        const QStringList fields{p >= 0 && p <= 3 ? QString::number(p) : QString(),
            row.value("k").toString(), context, row.value("ps").toString()};
        auto &g = groups[QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(fields)).toJson(QJsonDocument::Compact))];
        g.fields = fields; ++g.rows;
        const auto y = row.value("y").toArray();
        for (int i = 0; i < 4 && i < y.size(); ++i)
            if (y.at(i).isDouble() && std::isfinite(y.at(i).toDouble())) ++g.measured[i];
        const auto t = row.value("t");
        const double seconds = t.toDouble(-1);
        if (t.isDouble() && seconds > 0 && seconds <= 253402300799. && std::trunc(seconds)==seconds)
            g.latest=std::max(g.latest,static_cast<qint64>(seconds));
        const int bv=row.value("bv").toInt(-1);
        if(bv>=1 && bv<=255) g.benchmarkVersions.insert(bv); else ++g.unknownBenchmark;
        const auto w = row.value("w");
        if (!w.isDouble() || !std::isfinite(w.toDouble()) || w.toDouble() <= 0) ++g.unknownWeight;
    }
    return groups.values();
}
/// How many of the runs of a session and phase that are still in the file count less by the rules of today.
struct Weak { qsizetype kept = 0, now = 0; };
/// By (session, phase name). The same rules as `Calibration::run_weight` in calib.rs: on AC the display
/// costs a run nothing, and neither does a full power budget that is kept with the row. Both are checked
/// against crates/centurion-helpers/tests/fixtures/weak-now.json.
inline QMap<QPair<qint64, QString>, Weak> weakNow(const QJsonObject &sig) {
    QMap<QPair<qint64, QString>, Weak> out;
    const auto causes = sig.value("row_why").toObject();
    const QString legacySource = sig.value("on_battery").toBool() ? "battery" : "rapl";
    for (const auto &v : sig.value("rows").toArray()) {
        const auto row = v.toObject();
        if (row.value("fd").toBool()) continue;
        const auto session = row.value("s").toInteger();
        const int phase = row.value("ph").toInt(1);
        const auto why = causes.constFind(QStringLiteral("%1.%2").arg(session).arg(row.value("t").toInteger()));
        const auto factor = [&](const char *cause) {
            const double f = why == causes.constEnd() ? 1 : why->toObject().value(QLatin1String(cause)).toDouble(1);
            return f > 0 && f < 1 ? f : 1;
        };
        double w = row.value("w").toDouble(1);
        if (row.value("ps").toString(legacySource) == "rapl") {
            // From before the causes were kept: no other rule ever gave exactly 0.2.
            if (why != causes.constEnd()) w /= factor("display");
            else if (std::abs(w - 0.2) < 1e-9) w = 1;
        }
        if (row.value("budget").isDouble()) w /= factor("power-budget");
        auto &weak = out[{session, phase == 0 ? "idle" : phase == 2 ? "io" : phase == 3 ? "dev" : "load"}];
        ++weak.kept;
        if (w < 0.999) ++weak.now;
    }
    return out;
}
} // namespace calibrationcoverage
