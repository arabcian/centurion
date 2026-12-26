#pragma once
// Which GPU / CPU curve was in effect when, and the kernel errors logged meanwhile. Read by Health → Curve stability
// and by the undervolt planner. The sources are named in curvepage.h; nothing here is measured or written.
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QString>
#include <QByteArray>
#include <optional>

namespace curvehistory {

struct Sources {
    QString journal = QStringLiteral("/var/lib/centurion/oc-journal.jsonl");
    QString exposure = QStringLiteral("/var/lib/centurion/exposure.json");
    QString logDir;  ///< of health.log; empty: $XDG_STATE_HOME/centurion
};

QString bootId();
/// Digest of all GPU events in the journal, to see whether one was added; nullopt when it cannot be read.
/// complete: false for a missing journal or a possibly in-flight trailing record; digest compatibility is unchanged.
std::optional<QByteArray> gpuJournalToken(const Sources &from = {}, bool *complete = nullptr);

/// The last curve write this boot for "gpu" / "cpu": {"state", "kind"?, "fp"?, "values"?} ({"state": "stock"} without one).
QJsonObject current(const QString &group, const Sources &from = {});

/// One curve over all recorded boots.
struct Stat {
    double hours = 0;
    int errors = 0;
    QString last;       ///< the newest error: time and title
    qint64 lastT = 0;
    QString state, fp, kind;
    QJsonValue values;
    double rate() const { return hours > 0 ? errors / hours * 10 : 0; }  ///< errors in 10 hours
};
/// Keyed "group|state|fp": the same name with other values is another curve. `unmatched`: errors outside the recorded history.
QMap<QString, Stat> stats(int *unmatched = nullptr, const Sources &from = {});

/// Worse than stock of the same group by a clear margin.
bool suspect(const Stat &curve, const Stat &stock);

} // namespace curvehistory
