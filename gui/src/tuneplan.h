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

/// A number or a switch equals its text form: 60 and "60", true and "1".
inline bool same(const QJsonValue &x, const QJsonValue &y) {
    if (x == y) return true;
    const auto text = [](const QJsonValue &b) { return QString::fromLatin1(b.toBool() ? "1" : "0"); };
    if (x.isBool() && y.isString()) return y.toString() == text(x);
    if (y.isBool() && x.isString()) return x.toString() == text(y);
    const QJsonValue number = x.isDouble() ? x : y, str = x.isDouble() ? y : x;
    if (!number.isDouble() || !str.isString()) return false;
    bool ok = false;
    const auto integer = str.toString().toLongLong(&ok);
    return ok && QJsonValue(integer) == number;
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
    bool risky = false;       ///< caution or hot-plug
    bool fixed = false;       ///< never changed by a plan that did not name it: radios, unverified drives, System tools rows
    bool shadowed = false;    ///< another setting of the plan decides over it
};
using System = QHash<QString, Live>;

struct Change {
    QString key;
    QJsonValue from, to;
    bool toStock = false, risky = false, unknown = false;  ///< unknown: the running value cannot be read; it is written
};

/// tune::SHADOWS of the helper: while a request holds `global` (with `when`: at that value), it skips `keys`.
struct Shadow { QString global; QJsonValue when; QStringList keys; };

inline QList<Shadow> shadows(const QJsonArray &table) {
    QList<Shadow> out;
    for (const auto &v : table) {
        Shadow s{v[QLatin1String("global")].toString(), v[QLatin1String("when")], {}};
        for (const auto &k : v[QLatin1String("keys")].toArray()) s.keys << k.toString();
        out << s;
    }
    return out;
}

/// Marks what the settings of `plan` decide over, the way the helper does when it gets the request of this plan: a
/// Replace plan is sent whole, of a Partial one only what differs and is not released.
inline void cover(const Plan &plan, System &system, const QList<Shadow> &shadows) {
    for (const Shadow &s : shadows) {
        const auto t = std::find_if(plan.targets.cbegin(), plan.targets.cend(), [&s](const Target &x) { return x.key == s.global; });
        if (t == plan.targets.cend()) continue;
        const Live live = system.value(s.global);
        const QJsonValue to = t->toStock ? live.stock : t->value;
        if (s.when.isString() && !same(to, s.when)) continue;
        if (plan.kind == Plan::Partial) {
            const bool known = !live.stock.isNull() && !live.stock.isUndefined();
            if (!live.available || same(live.now, to) || (live.changed && (t->toStock || (known && same(live.stock, to))))) continue;
        }
        for (const QString &key : s.keys) if (const auto it = system.find(key); it != system.end()) it->shadowed = true;
    }
}

/// Settings that can cost the picture, the input or the running session, whatever their table entry says.
inline bool drastic(const QString &key) {
    static const QSet<QString> keys{QStringLiteral("clock.source"), QStringLiteral("sched.ext"), QStringLiteral("cpu.ccd_park"), QStringLiteral("cpu.smt")};
    return keys.contains(key) || key.startsWith(QLatin1String("cpu.max_freq"));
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
        out << Change{t.key, it->now, to, t.toStock || (!it->stock.isNull() && !it->stock.isUndefined() && same(it->stock, to)), it->risky || drastic(t.key), unknown};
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
        out << Change{key, l.now, l.stock, true, l.risky || drastic(key), l.now.isNull() || l.now.isUndefined()};
    }
    return out;
}

/// Written for 20 seconds first, and kept only when the user says so.
inline bool needsTrial(const Plan &plan, const QList<Change> &changes) {
    if (changes.isEmpty()) return false;
    return plan.origin == Plan::Autotune || std::any_of(changes.begin(), changes.end(), [](const Change &c) { return c.risky; });
}

/// The helper request for exactly these changes. A changed setting going back to its stock value is released (its
/// saved original is written and forgotten); a value another program changed is written like any other.
inline QJsonObject request(const Plan &plan, const QList<Change> &changes, const System &system, int trialMs, const QJsonObject &storage = {}) {
    QJsonObject values, instances;
    QJsonArray release;
    for (const Change &c : changes) {
        if (c.toStock && system.value(c.key).changed) { release.append(c.key); continue; }
        values.insert(c.key, c.to);
        if (storage.contains(c.key)) instances.insert(c.key, storage.value(c.key));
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
inline QJsonObject saved(const QList<Change> &changes, const System &system, const QSet<QString> &keep) {
    QHash<QString, QJsonValue> to;
    for (const Change &c : changes) to.insert(c.key, c.to);
    QJsonObject out;
    for (auto it = system.cbegin(); it != system.cend(); ++it) {
        if (!it->available || it->shadowed) continue;  // the helper would skip it in this preset
        const bool planned = to.contains(it.key());
        const QJsonValue v = planned ? to.value(it.key()) : it->now;
        if (v.isNull() || v.isUndefined()) continue;
        const bool stockKnown = !it->stock.isNull() && !it->stock.isUndefined();
        const bool away = stockKnown ? !same(v, it->stock) : planned || it->changed;
        if (keep.contains(it.key()) || planned || (away && !it->fixed)) out.insert(it.key(), v);
    }
    return out;
}

}  // namespace tuneplan
