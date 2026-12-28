#pragma once
// The history of the settings as the page shows it: /var/lib/centurion/tune-history.jsonl, written by the helper with
// every operation (crates/centurion-helpers/src/tunehistory.rs), read here only.
#include "tuneplan.h"
#include "tunerefusal.h"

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
    QList<QJsonObject> failed;  ///< what was not written, with its code and value (tunerefusal.h)
    QString batch;         ///< written with the trial of this id, but not tried: it stays
    QJsonObject measured;  ///< a comparison of a preset with stock (source "verify"): the calibration's own record of it
};

/// What such a comparison found.
enum class Verdict { Unfinished, Better, Worse, Same };
inline Verdict verdict(const QJsonObject &v) {
    const QJsonArray ci = v.value("decision_ci").toArray();
    if (!v.value("complete").toBool() || ci.size() != 2 || !ci.at(0).isDouble() || !ci.at(1).isDouble()) return Verdict::Unfinished;
    if (v.value("passed").toBool() && ci.at(0).toDouble() > 0) return Verdict::Better;
    return ci.at(1).toDouble() < 0 ? Verdict::Worse : Verdict::Same;
}
inline bool isVerification(const Record &r) { return r.source == QLatin1String("verify"); }

/// Newest first. A damaged line is left out.
inline QList<Record> parse(const QByteArray &text) {
    QList<Record> out;
    for (const QByteArray &line : text.split('\n')) {
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        const qint64 when = o.value("t").toInteger();
        if (when <= 0 || !o.value("source").isString()) continue;
        Record r{when, o.value("boot").toString(), o.value("op").toString(), o.value("source").toString(), o.value("preset").toString(),
                 o.value("trial").toString(), o.value("reason").toString(), o.value("ok").toBool(), {}, {}, {}, o.value("batch").toString(), {}};
        for (const auto &v : o.value("changes").toArray()) {
            const QJsonArray c = v.toArray();
            if (c.size() == 3 && c.at(0).isString()) r.changes.append({c.at(0).toString(), c.at(1), c.at(2)});
        }
        for (const auto &v : o.value("refused").toArray()) r.refused << v.toString();
        for (const auto &v : o.value("failed").toArray()) r.failed << v.toObject();
        // Records of older versions name the settings only.
        if (r.failed.isEmpty()) for (const QString &key : std::as_const(r.refused)) r.failed << QJsonObject{{"key", key}, {"code", "refused"}};
        out.prepend(r);
    }
    return out;
}
inline QList<Record> load(const QString &path = FILE) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? parse(f.read(2 << 20)) : QList<Record>();
}

/// The comparisons with stock (`verify` of the calibration's signature file, the last 20) at their place in the
/// history. They changed nothing that stayed, so nothing can be taken back from them.
inline void addVerifications(QList<Record> &newestFirst, const QJsonArray &verify) {
    for (const auto &entry : verify) {
        const QJsonObject v = entry.toObject();
        const qint64 when = qint64(v.value("t").toDouble());
        if (when <= 0 || v.value("preset").toString().isEmpty()) continue;
        Record r;
        r.when = when;
        r.boot = v.value("boot_id").toString();
        r.op = r.source = QStringLiteral("verify");
        r.preset = v.value("preset").toString();
        r.measured = v;
        const auto at = std::find_if(newestFirst.cbegin(), newestFirst.cend(), [when](const Record &x) { return x.when <= when; });
        newestFirst.insert(at - newestFirst.cbegin(), r);
    }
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

/// Written by nobody's wish: a trial that went back and the guard's rescue. They end a change, they are none.
inline bool takenBack(const Record &r) { return r.source == QLatin1String("trial") || r.source == QLatin1String("guard"); }

/// A trial that went back leaves two records, one for each way. Both together changed nothing, unless settings that
/// needed no trial were written with it: those stayed.
inline bool failedTrial(const QList<Record> &newestFirst, int index) {
    const Record &r = newestFirst.at(index);
    if (r.trial.isEmpty()) return false;
    const auto end = std::find_if(newestFirst.cbegin(), newestFirst.cend(), [&r](const Record &x) { return x.source == QLatin1String("trial") && x.trial == r.trial; });
    return end != newestFirst.cend() && std::all_of(r.changes.cbegin(), r.changes.cend(), [end](const auto &c) {
        return std::any_of(end->changes.cbegin(), end->changes.cend(), [&c](const auto &x) { return x.key == c.key; });
    });
}

/// The newest record "Undo last change" takes back: one of this boot whose values still stand somewhere. Never a trial
/// that went back or what the guard took away: undoing the rescue would write the failed values again. -1: none.
inline int last(const QList<Record> &newestFirst, const QString &boot) {
    QHash<QString, QJsonValue> now;  // what later records of this boot left behind
    for (int i = 0; i < newestFirst.size(); ++i) {
        const Record &r = newestFirst.at(i);
        if (isVerification(r)) continue;
        if (r.boot != boot || boot.isEmpty()) return -1;
        for (const auto &c : r.changes) if (!now.contains(c.key)) now.insert(c.key, c.to);
        if (r.changes.isEmpty() || takenBack(r) || failedTrial(newestFirst, i)) continue;
        // Everything it wrote was taken away again, by the guard for example.
        if (std::all_of(r.changes.cbegin(), r.changes.cend(), [&now](const auto &c) { return !c.from.isNull() && !c.from.isUndefined() && tuneplan::same(now.value(c.key), c.from); })) continue;
        // An apply with risky settings leaves two records; both were one press.
        return !r.trial.isEmpty() && i + 1 < newestFirst.size() && newestFirst.at(i + 1).batch == r.trial && !newestFirst.at(i + 1).changes.isEmpty() ? i + 1 : i;
    }
    return -1;
}

/// The preset that was in place before record `index`, as far as the same boot tells. Empty: none, or unknown.
inline QString presetBefore(const QList<Record> &newestFirst, int index, const QString &boot) {
    for (int i = index + 1; i < newestFirst.size(); ++i) {
        const Record &r = newestFirst.at(i);
        // A trial names the preset it tried, also in the record of its end.
        if (isVerification(r) || takenBack(r) || (r.boot == boot && failedTrial(newestFirst, i))) continue;
        return r.boot == boot ? r.preset : QString();
    }
    return {};
}

/// The value a setting was last given before record `index` in the same boot. Undefined: nobody set it.
inline QJsonValue givenBefore(const QList<Record> &newestFirst, int index, const QString &boot, const QString &key) {
    for (int i = index + 1; i < newestFirst.size(); ++i) {
        const Record &r = newestFirst.at(i);
        if (isVerification(r)) continue;
        if (r.boot != boot) break;
        for (const auto &c : r.changes) if (c.key == key) return c.to;
    }
    return QJsonValue(QJsonValue::Undefined);
}

/// A trial ended by the user's own "Take back now", not by its deadline.
inline bool declined(const Record &r) { return r.source == QLatin1String("trial") && r.op == QLatin1String("tune_revert"); }

/// The computer went down while these values were being tried.
inline bool crashed(const Record &r) { return r.op == QLatin1String("crash"); }

/// What happened without anybody at this page, newer than `since` and worth a message: newest first.
struct Notice {
    enum Kind { Expired, Guard, Skipped, Crash } kind;
    int record;
    QStringList keys;
};
/// `told`: what was skipped before for the same reason. A scene that leaves a setting out at every change says it once.
inline QList<Notice> notices(const QList<Record> &newestFirst, qint64 since, QSet<QString> &told) {
    QList<Notice> out;
    for (int i = 0; i < newestFirst.size() && newestFirst.at(i).when > since; ++i) {
        const Record &r = newestFirst.at(i);
        QStringList keys;
        if (crashed(r)) {
            for (const auto &f : r.failed) keys << f.value("key").toString();
            for (const auto &c : r.changes) if (!keys.contains(c.key)) keys << c.key;
            out.append({Notice::Crash, i, keys});
        } else if (takenBack(r)) {
            if (declined(r)) continue;
            for (const auto &c : r.changes) keys << c.key;
            out.append({r.source == QLatin1String("guard") ? Notice::Guard : Notice::Expired, i, keys});
        } else if (r.source == QLatin1String("scene") || r.source == QLatin1String("boot") || r.source == QLatin1String("game")) {
            for (const auto &f : r.failed) {
                const QString key = f.value("key").toString(), code = tunerefusal::code(f), print = key + QLatin1Char(' ') + code;
                if (tunerefusal::harmless(code) || told.contains(print)) continue;
                told.insert(print);
                keys << key;
            }
            if (!keys.isEmpty()) out.append({Notice::Skipped, i, keys});
        }
    }
    return out;
}

/// The groups of the list at the left. A trial that ran out belongs to "the guard took it back".
enum class Who { All, You, Autotune, Scenes, Games, Boot, Guard };
inline Who who(const Record &r) {
    if (r.source == QLatin1String("autotune")) return Who::Autotune;
    if (r.source == QLatin1String("scene")) return Who::Scenes;
    if (r.source == QLatin1String("game")) return Who::Games;
    if (r.source == QLatin1String("boot")) return Who::Boot;
    if (declined(r)) return Who::You;
    if (r.source == QLatin1String("guard") || r.source == QLatin1String("trial")) return Who::Guard;
    return Who::You;
}

}  // namespace tunehistory
