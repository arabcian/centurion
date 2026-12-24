#pragma once
// The history of the settings as the page shows it: /var/lib/centurion/tune-history.jsonl, written by the helper with
// every operation (crates/centurion-helpers/src/tunehistory.rs), read here only.
#include "tuneplan.h"

#include <QDateTime>
#include <QFile>
#include <QJsonDocument>

namespace tunehistory {

inline const QString FILE = QStringLiteral("/var/lib/centurion/tune-history.jsonl");

struct Record {
    qint64 when = 0;  ///< seconds since the epoch
    QString boot, op, source, preset, trial, reason;
    bool ok = true;
    struct Entry { QString key; QJsonValue from, to; };
    QList<Entry> changes;
    QStringList refused;
};

/// Newest first. A damaged line is left out.
inline QList<Record> parse(const QByteArray &text) {
    QList<Record> out;
    for (const QByteArray &line : text.split('\n')) {
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        const qint64 when = o.value("t").toInteger();
        if (when <= 0 || !o.value("source").isString()) continue;
        Record r{when, o.value("boot").toString(), o.value("op").toString(), o.value("source").toString(), o.value("preset").toString(),
                 o.value("trial").toString(), o.value("reason").toString(), o.value("ok").toBool(), {}, {}};
        for (const auto &v : o.value("changes").toArray()) {
            const QJsonArray c = v.toArray();
            if (c.size() == 3 && c.at(0).isString()) r.changes.append({c.at(0).toString(), c.at(1), c.at(2)});
        }
        for (const auto &v : o.value("refused").toArray()) r.refused << v.toString();
        out.prepend(r);
    }
    return out;
}
inline QList<Record> load(const QString &path = FILE) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? parse(f.read(2 << 20)) : QList<Record>();
}

/// The values from before record `index` as a plan: of every setting changed by it or later in the same boot, the
/// value it had then. A record of an earlier boot gives only its own old values: what happened between is unknown.
inline tuneplan::Plan before(const QList<Record> &newestFirst, int index, const QString &boot) {
    tuneplan::Plan plan;
    if (index < 0 || index >= newestFirst.size()) return plan;
    const bool here = !boot.isEmpty() && newestFirst.at(index).boot == boot;
    QSet<QString> seen;
    for (int i = index; i >= (here ? 0 : index); --i) {
        const Record &r = newestFirst.at(i);
        if (here && r.boot != boot) continue;
        for (const auto &c : r.changes) {
            if (seen.contains(c.key)) continue;
            seen.insert(c.key);
            if (!c.from.isNull() && !c.from.isUndefined()) plan.targets.append({c.key, c.from});
        }
    }
    return plan;
}

/// The newest record "Undo last change" takes back: one of this boot that changed something. -1: none.
inline int last(const QList<Record> &newestFirst, const QString &boot) {
    for (int i = 0; i < newestFirst.size(); ++i) {
        const Record &r = newestFirst.at(i);
        if (r.boot != boot || boot.isEmpty()) return -1;
        if (r.changes.isEmpty()) continue;
        return i;
    }
    return -1;
}

/// The groups of the list at the left. A trial that ran out belongs to "the guard took it back".
enum class Who { All, You, Autotune, Scenes, Games, Boot, Guard };
inline Who who(const Record &r) {
    if (r.source == QLatin1String("autotune")) return Who::Autotune;
    if (r.source == QLatin1String("scene")) return Who::Scenes;
    if (r.source == QLatin1String("game")) return Who::Games;
    if (r.source == QLatin1String("boot")) return Who::Boot;
    if (r.source == QLatin1String("guard") || r.source == QLatin1String("trial")) return Who::Guard;
    return Who::You;
}

}  // namespace tunehistory
