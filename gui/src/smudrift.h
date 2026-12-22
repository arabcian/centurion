#pragma once
// Drift detector: which SMU limits of a CPU profile are watched, and under which names (no widgets).
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

namespace smudrift {

/// "smu:<PM table name>:<mode>" → limit, for the profile's advanced settings allowed in this power mode.
/// `table`: pmtable::sample()'s list. A snapshot takes only limits that read back as written.
inline QHash<QString, QString> limits(const QString &mode, const QJsonObject &targets, const QJsonArray &table, bool snapshot) {
    // Profile key → PM table name, as in smu/advanced.rs ("fast" is the table's PPT on Dragon Range).
    static const QHash<QString, QStringList> NAMES{{"ppt", {"PPT"}}, {"fast", {"PPT fast", "PPT"}}, {"slow", {"PPT slow"}},
                                                   {"stapm", {"STAPM"}}, {"tdc", {"TDC"}}, {"edc", {"EDC"}}, {"tctl", {"THM"}}};
    QHash<QString, QString> out;
    for (auto t = targets.begin(); t != targets.end(); ++t) {
        if (!t.value().isDouble()) continue;
        for (const QJsonValue &v : table) {
            const QString name = v.toObject().value("name").toString();
            if (!NAMES.value(t.key()).contains(name)) continue;
            // The firmware keeps these as floats: half a unit is not a change.
            const double now = v.toObject().value("limit").toDouble();
            const bool match = qAbs(now - t.value().toDouble()) <= 0.5;
            // A reference holds only what Centurion's write is seen in; a skipped or refused target is not drift.
            if (match || !snapshot) out.insert(QStringLiteral("smu:%1:%2").arg(name, mode), QString::number(match ? t.value().toDouble() : now));
        }
    }
    return out;
}

} // namespace smudrift
