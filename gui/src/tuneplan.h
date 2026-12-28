#pragma once
// A set of wanted values, how it differs from the running system, and the request that writes the difference.
// Every "N changes" of the Optimize page is the size of changes(), so a value that already stands is never counted.
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <algorithm>

namespace tuneplan {

/// What the worst likely outcome of a setting is: a change of speed, a stutter or a short break, a freeze or a lost
/// device, lost data. From High on a value is tried for 20 seconds first; Critical is confirmed one by one.
enum Risk { Low, Medium, High, Critical };

/// A number or a switch equals its text form: 60 and "60", true and "1".
inline bool same(const QJsonValue &x, const QJsonValue &y) {
    if (x == y) return true;
    const auto text = [](const QJsonValue &b) { return QString::fromLatin1(b.toBool() ? "1" : "0"); };
    if (x.isBool() && y.isString()) return y.toString() == text(x);
    if (y.isBool() && x.isString()) return x.toString() == text(y);
    if (x.isBool() && y.isDouble()) return y.toDouble() == int(x.toBool());
    if (y.isBool() && x.isDouble()) return x.toDouble() == int(y.toBool());
    const QJsonValue number = x.isDouble() ? x : y, str = x.isDouble() ? y : x;
    if (!number.isDouble() || !str.isString()) return false;
    bool ok = false;
    const auto integer = str.toString().toLongLong(&ok);
    return ok && QJsonValue(integer) == number;
}

/// tune::summary_word of the helper: what it says about a setting whose devices differ or hold no value of the list. It
/// describes the computer and cannot be written; in a preset it leaves the setting to the narrower ones.
inline bool summary(const QString &v) {
    static const QSet<QString> words{QStringLiteral("mixed"), QStringLiteral("custom"), QStringLiteral("stock (per driver)")};
    const QString w = v.trimmed();
    if (words.contains(w)) return true;
    if (w.startsWith(QLatin1String("offline "))) return w.size() > 8 && w.at(8).isDigit();
    if (!w.endsWith(QLatin1String(" kHz")) || w.size() < 5) return false;
    return std::all_of(w.cbegin(), w.cend() - 4, [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); });
}
inline QJsonObject withoutSummaries(QJsonObject values) {
    for (auto it = values.begin(); it != values.end();) it = it.value().isString() && summary(it.value().toString()) ? values.erase(it) : std::next(it);
    return values;
}

struct Target { QString key; QJsonValue value; bool toStock = false; };

struct Plan {
    /// Partial: the listed settings only. Replace: a whole state; what Centurion changed and the plan leaves out
    /// goes back to stock.
    enum Kind { Partial, Replace };
    enum Origin { User, Autotune, Undo };
    QString preset;  ///< empty: by hand
    Kind kind = Partial;
    Origin origin = User;
    QList<Target> targets;
    bool isEmpty() const { return targets.isEmpty() && kind == Partial; }
};

/// What is known about one setting now. A null value is unknown (debugfs rows, a machine without a boot snapshot).
struct Live {
    QJsonValue now, stock;
    bool changed = false;     ///< Centurion holds its original value (state.keys)
    bool available = true;
    int risk = 0;             ///< Risk of the setting, the highest any of its values has
    bool fixed = false;       ///< never changed by a plan that did not name it: radios, unverified drives, System tools rows
    bool shadowed = false;    ///< another setting of the plan decides over it
    bool loose = false;       ///< `now` describes several devices or lies outside the list: nothing that can be stored
    QJsonObject riskWhen;     ///< the values that risk is for; empty: every one
};
using System = QHash<QString, Live>;

struct Change {
    QString key;
    QJsonValue from, to;
    bool toStock = false;
    int risk = 0;
    bool unknown = false;     ///< the running value cannot be read; it is written
    bool risky() const { return risk >= High; }
};

/// tune::SHADOWS of the helper: while a request holds `global` (with `when`: at that value), it skips `keys`.
/// tune::REFINES (`refines`): `keys` set a part of what `global` sets and are written after it, nothing is skipped.
struct Shadow { QString global; QJsonValue when; QStringList keys; bool refines = false; };

inline QList<Shadow> shadows(const QJsonArray &table) {
    QList<Shadow> out;
    for (const auto &v : table) {
        Shadow s{v[QLatin1String("global")].toString(), v[QLatin1String("when")], {}};
        for (const auto &k : v[QLatin1String("keys")].toArray()) s.keys << k.toString();
        out << s;
    }
    return out;
}
/// Both tables: every setting that narrower ones set in parts.
inline QList<Shadow> families(const QJsonArray &covers, const QJsonArray &refines) {
    QList<Shadow> out = shadows(covers);
    for (Shadow s : shadows(refines)) { s.refines = true; out << s; }
    return out;
}

/// Marks what the settings of `plan` decide over, the way the helper does when it gets the request of this plan: a
/// Replace plan is sent whole, of a Partial one only what differs and is not released.
inline void cover(const Plan &plan, System &system, const QList<Shadow> &shadows) {
    for (const Shadow &s : shadows) {
        if (s.refines) continue;
        const auto t = std::find_if(plan.targets.cbegin(), plan.targets.cend(), [&s](const Target &x) { return x.key == s.global; });
        if (t == plan.targets.cend()) continue;
        const Live live = system.value(s.global);
        const QJsonValue to = t->toStock ? live.stock : t->value;
        if ((s.when.isString() && !same(to, s.when)) || (to.isString() && summary(to.toString()))) continue;
        if (plan.kind == Plan::Partial) {
            const bool known = !live.stock.isNull() && !live.stock.isUndefined();
            if (!live.available || same(live.now, to) || (live.changed && (t->toStock || (known && same(live.stock, to))))) continue;
        }
        for (const QString &key : s.keys) if (const auto it = system.find(key); it != system.end()) it->shadowed = true;
    }
}

/// The level of a setting as the helper describes it. One that does not say it yet gets the careful answer.
inline int risk(const QJsonObject &row) {
    if (const QJsonValue level = row.value(QLatin1String("risk")); level.isDouble()) return std::clamp(level.toInt(), int(Low), int(Critical));
    static const QSet<QString> drastic{QStringLiteral("clock.source"), QStringLiteral("sched.ext"), QStringLiteral("cpu.ccd_park"), QStringLiteral("cpu.smt")};
    const QString key = row.value(QLatin1String("key")).toString();
    return row.value(QLatin1String("caution")).toBool() || row.value(QLatin1String("hotplug")).toBool() || drastic.contains(key) || key.startsWith(QLatin1String("cpu.max_freq")) ? High : Low;
}
/// The level of one value of it. `when`: {"values": [..]} or {"above": N}; every other value is no more than Medium.
/// A value nobody knows counts as risky.
inline int riskOf(int level, const QJsonObject &when, const QJsonValue &value) {
    if (level < High || when.isEmpty() || value.isNull() || value.isUndefined()) return level;
    const QJsonArray values = when.value(QLatin1String("values")).toArray();
    bool number = false;
    const bool there = std::any_of(values.begin(), values.end(), [&value](const QJsonValue &v) { return same(v, value); })
        || (when.contains(QLatin1String("above")) && (value.toVariant().toLongLong(&number) > when.value(QLatin1String("above")).toInteger() || !number));
    return there ? level : Medium;
}

/// Only real differences, in the order of the plan; settings a Replace plan puts back follow in alphabetical order.
/// `missing`: named by the plan and not on this machine.
inline QList<Change> changes(const Plan &plan, const System &system, QStringList *missing = nullptr) {
    QList<Change> out;
    QSet<QString> named;
    for (const Target &t : plan.targets) {
        named.insert(t.key);
        const auto it = system.constFind(t.key);
        if (it == system.cend() || !it->available) { if (missing) missing->append(t.key); continue; }
        if (it->shadowed) continue;
        const QJsonValue to = t.toStock ? it->stock : t.value;
        if (t.toStock && !it->changed && (to.isNull() || to.isUndefined())) continue;
        const bool unknown = it->now.isNull() || it->now.isUndefined();
        if (!unknown && !to.isNull() && !to.isUndefined() && same(it->now, to)) continue;
        out << Change{t.key, it->now, to, t.toStock || (!it->stock.isNull() && !it->stock.isUndefined() && same(it->stock, to)), 0, unknown};
        // The value the system started with is written back without asking, as "Back to stock" does.
        if (!out.last().toStock || !it->changed) out.last().risk = riskOf(it->risk, it->riskWhen, to);
    }
    if (plan.kind != Plan::Replace) return out;
    QStringList back;
    for (auto it = system.cbegin(); it != system.cend(); ++it)
        if (it->changed && it->available && !it->fixed && !it->shadowed && !named.contains(it.key())) back << it.key();
    back.sort();
    for (const QString &key : std::as_const(back)) {
        const Live &l = system[key];
        const bool known = !l.stock.isNull() && !l.stock.isUndefined() && !l.now.isNull() && !l.now.isUndefined();
        // Listed as changed and yet at its stock value: nothing to see, the helper only forgets its original.
        if (known && same(l.stock, l.now)) continue;
        out << Change{key, l.now, l.stock, true, 0, l.now.isNull() || l.now.isUndefined()};
    }
    return out;
}

/// The risky ones are written for 20 seconds first, and kept only when the user says so. The others just stay.
inline bool needsTrial(const QList<Change> &changes) {
    return std::any_of(changes.begin(), changes.end(), [](const Change &c) { return c.risky(); });
}

/// The helper request for exactly these changes. A changed setting going back to its stock value is released (its
/// saved original is written and forgotten); a value another program changed is written like any other.
/// `families`: a released setting takes the devices of its narrower ones along, so what the plan wants there is written
/// again even if it stands now.
inline QJsonObject request(const Plan &plan, const QList<Change> &changes, const System &system, int trialMs, const QJsonObject &storage = {},
                           const QList<Shadow> &families = {}) {
    QJsonObject values, instances;
    QJsonArray release;
    for (const Change &c : changes) {
        if (c.toStock && system.value(c.key).changed) { release.append(c.key); continue; }
        values.insert(c.key, c.to);
        if (storage.contains(c.key)) instances.insert(c.key, storage.value(c.key));
    }
    for (const Shadow &s : families) {
        if (!release.contains(s.global)) continue;
        for (const Target &t : plan.targets) {
            const Live live = system.value(t.key);
            if (s.keys.contains(t.key) && !t.toStock && live.available && !live.shadowed && !live.fixed && !release.contains(t.key)) {
                values.insert(t.key, t.value);
                if (storage.contains(t.key)) instances.insert(t.key, storage.value(t.key));
            }
        }
    }
    QJsonObject req{{"op", "apply"}, {"mode", "manual"}, {"values", values}, {"storage_instances", instances}};
    if (!release.isEmpty()) req["release"] = release;
    if (!plan.preset.isEmpty()) req["preset"] = plan.preset;
    if (trialMs > 0) req["trial_ms"] = trialMs;
    if (plan.origin != Plan::User) req["origin"] = plan.origin == Plan::Autotune ? QStringLiteral("autotune") : QStringLiteral("undo");
    return req;
}

/// What a preset made of the state after these changes holds: the values away from stock and the settings `keep`
/// names (those of the preset being edited). Unknown stock values count as away from stock.
/// Where the devices of a setting differ, its narrower settings carry the values (`families`); a preset with both would
/// lose the narrower ones. `lost`: changed settings whose state no value can describe.
inline QJsonObject saved(const QList<Change> &changes, const System &system, const QSet<QString> &keep, const QList<Shadow> &families = {}, QStringList *lost = nullptr) {
    QHash<QString, QJsonValue> to;
    for (const Change &c : changes) to.insert(c.key, c.to);
    QJsonObject out;
    QStringList open;
    const auto standing = [&](const QString &key) {
        const auto it = system.constFind(key);
        if (it == system.cend() || !it->available || it->shadowed) return QJsonValue(QJsonValue::Undefined);
        return to.contains(key) ? to.value(key) : it->loose ? QJsonValue(QJsonValue::Undefined) : it->now;
    };
    const auto nothing = [](const QJsonValue &v) { return v.isNull() || v.isUndefined() || (v.isString() && summary(v.toString())); };
    for (auto it = system.cbegin(); it != system.cend(); ++it) {
        if (!it->available || it->shadowed) continue;  // the helper would skip it in this preset
        const bool planned = to.contains(it.key());
        const QJsonValue v = standing(it.key());
        if (!planned && it->loose && it->changed && !it->fixed) open << it.key();
        if (nothing(v)) continue;
        const bool stockKnown = !it->stock.isNull() && !it->stock.isUndefined();
        const bool away = stockKnown ? !same(v, it->stock) : planned || it->changed;
        if (keep.contains(it.key()) || planned || (away && !it->fixed)) out.insert(it.key(), v);
    }
    for (const Shadow &s : families) {
        if (s.when.isString() || to.contains(s.global)) continue;
        const Live global = system.value(s.global);
        const bool parted = std::any_of(s.keys.cbegin(), s.keys.cend(), [&to](const QString &k) { return to.contains(k); });
        if (!s.refines && out.contains(s.global) && !parted) {  // one value for all of them
            for (const QString &k : s.keys) out.remove(k);
            continue;
        }
        if (!global.loose && !(parted && !s.refines && out.contains(s.global))) continue;
        out.remove(s.global);
        // What it wrote on their devices is not theirs in the books, so it does not count as changed there.
        bool carried = false;
        for (const QString &k : s.keys) {
            const QJsonValue v = standing(k);
            if ((global.changed || parted) && !nothing(v) && !system.value(k).fixed) out.insert(k, v);
            carried |= out.contains(k);
        }
        if (carried) open.removeAll(s.global);
    }
    if (lost) { open.sort(); *lost = open; }
    return out;
}

}  // namespace tuneplan
