#pragma once
// What `centurion-calibrate --list --json [--need]` says about the groups of settings, and the options of a
// calibration request (tune-helper calibrate_now / calibrate_on_boot). Core only: tested without a window.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QStringList>
#include <algorithm>

namespace calibrationplan {

/// The groups a calibration can be limited to, in the order they are shown (centurion_helpers::calib::GROUPS).
inline const QStringList &ids() {
    static const QStringList list{QStringLiteral("cpu"), QStringLiteral("idle"), QStringLiteral("sched"), QStringLiteral("balance"), QStringLiteral("bore"),
                                  QStringLiteral("memory"), QStringLiteral("thp"), QStringLiteral("storage"), QStringLiteral("devices")};
    return list;
}

struct Key {
    QString key, label;
    double coverage = 0;
    bool open = false;
};

struct Group {
    QString id;
    int knobs = 0, open = 0;
    double coverage = 0;  ///< 0..1: how much of the first look at every value is done
    double need = 0;      ///< 0..1: how much new runs would help, the neediest group is 1
    double minutes = 0;   ///< what the first look still takes
    QList<Key> keys;
};

struct Plan {
    bool valid = false, modelled = false, battery = false;
    QList<Group> groups;  ///< only groups with something to measure on this machine
    double written = -1, perRun = 0;  ///< GiB the storage tests wrote today and one of their runs writes; -1: unknown
    const Group *find(const QString &id) const {
        const auto at = std::find_if(groups.cbegin(), groups.cend(), [&](const Group &g) { return g.id == id; });
        return at == groups.cend() ? nullptr : &*at;
    }
};

/// How much a group lacks data.
enum class Lack { Everything, Most, Some, Little };

inline Lack lack(const Group &g) {
    if (g.coverage < 0.02) return Lack::Everything;
    if (g.open == 0 || g.need < 0.1) return g.coverage >= 0.9 ? Lack::Little : Lack::Some;
    return g.need >= 0.6 ? Lack::Most : Lack::Some;
}

inline Plan parse(const QByteArray &json) {
    Plan plan;
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    if (o.value(QLatin1String("schema")).toInt() != 1 || o.value(QLatin1String("kind")).toString() != QLatin1String("calibration_plan")
        || !o.value(QLatin1String("groups")).isArray()) return plan;
    plan.valid = true;
    plan.modelled = o.value(QLatin1String("groups_by")).toString() == QLatin1String("model");
    plan.battery = o.value(QLatin1String("power")).toString() == QLatin1String("battery");
    const QJsonObject storage = o.value(QLatin1String("storage")).toObject();
    if (const double run = storage.value(QLatin1String("run_bytes")).toDouble(), GIB = 1024.0 * 1024 * 1024; run > 0 && storage.value(QLatin1String("written_today")).isDouble()) {
        plan.written = std::max(0.0, storage.value(QLatin1String("written_today")).toDouble()) / GIB;
        plan.perRun = run / GIB;
    }
    const auto share = [](const QJsonValue &v) { return std::clamp(v.toDouble(), 0.0, 1.0); };
    for (const auto &value : o.value(QLatin1String("groups")).toArray()) {
        const QJsonObject g = value.toObject();
        Group group;
        group.id = g.value(QLatin1String("id")).toString();
        if (!ids().contains(group.id) || plan.find(group.id)) continue;
        group.knobs = std::max(0, g.value(QLatin1String("knobs")).toInt());
        group.open = std::clamp(g.value(QLatin1String("open")).toInt(), 0, group.knobs);
        group.coverage = share(g.value(QLatin1String("coverage")));
        group.need = share(g.value(QLatin1String("need")));
        group.minutes = std::max(0.0, g.value(QLatin1String("minutes_to_cover")).toDouble());
        for (const auto &k : g.value(QLatin1String("keys")).toArray())
            group.keys << Key{k[QLatin1String("key")].toString(), k[QLatin1String("label")].toString(), share(k[QLatin1String("coverage")]), k[QLatin1String("open")].toBool()};
        if (group.knobs > 0) plan.groups << group;
    }
    return plan;
}

/// The groups a user should measure next: those without data or with the most to gain; never none while one is left.
inline QStringList neediest(const Plan &plan) {
    QStringList out;
    const Group *top = nullptr;
    for (const Group &g : plan.groups) {
        const Lack l = lack(g);
        if (l == Lack::Everything || l == Lack::Most) out << g.id;
        if (!top || g.need > top->need) top = &g;
    }
    if (out.isEmpty() && top) out << top->id;
    return out;
}

/// Minutes the first look at the chosen groups still takes; empty = all of them.
inline double minutesLeft(const Plan &plan, const QStringList &chosen) {
    double sum = 0;
    for (const Group &g : plan.groups) if (chosen.isEmpty() || chosen.contains(g.id)) sum += g.minutes;
    return sum;
}

constexpr int WRITE_LIMIT = 20;  ///< GiB per day the storage tests may write (centurion-calibrate's IO_BUDGET_GIB)

struct Options {
    QStringList groups;  ///< empty: automatic, all of them
    QStringList phases;  ///< empty: all
    QString depth = QStringLiteral("auto"), heat = QStringLiteral("auto");
    bool fanMax = false, strict = false, thorough = false, confirm = true;
    int ioBudget = WRITE_LIMIT;
};

/// Today's write limit leaves no room for a storage phase (five runs, centurion-calibrate's IO_MIN_RUNS).
inline bool writesUsedUp(const Plan &plan, const Options &o) {
    return plan.written >= 0 && o.ioBudget - plan.written < 5 * plan.perRun * (o.thorough ? 2 : 1);
}

/// Nothing but storage is to be measured.
inline bool onlyStorage(const Options &o) {
    return o.groups == QStringList{QStringLiteral("storage")} || o.phases == QStringList{QStringLiteral("io")};
}

/// What an interrupted calibration left unmeasured (/var/lib/centurion/calibrate-resume.json, caljob::note_rest).
struct Rest {
    QString id;
    int minutes = 0;
    QJsonObject request;  ///< sessions, budget and what was chosen for the first start
    bool valid() const { return minutes > 0; }
};

inline Rest parseRest(const QJsonObject &o) {
    Rest rest;
    const QJsonObject req = o.value(QLatin1String("request")).toObject();
    const int minutes = o.value(QLatin1String("minutes")).toInt(), sessions = req.value(QLatin1String("sessions")).toInt(), budget = req.value(QLatin1String("budget")).toInt();
    rest.id = o.value(QLatin1String("id")).toString();
    if (o.value(QLatin1String("version")).toInt() != 1 || rest.id.isEmpty() || minutes < 5 || sessions < 1 || sessions > 12 || budget < 5 || budget > 60) return {};
    rest.minutes = minutes;
    for (const char *key : {"sessions", "budget", "scene", "own", "options"})
        if (const QJsonValue v = req.value(QLatin1String(key)); !v.isNull() && !v.isUndefined()) rest.request.insert(QLatin1String(key), v);
    return rest;
}

/// Only what differs from the automatic choice.
inline QJsonObject toJson(const Options &o) {
    QJsonObject out;
    if (!o.groups.isEmpty()) out.insert(QStringLiteral("groups"), QJsonArray::fromStringList(o.groups));
    if (!o.phases.isEmpty()) out.insert(QStringLiteral("phases"), QJsonArray::fromStringList(o.phases));
    if (o.depth != QLatin1String("auto")) out.insert(QStringLiteral("depth"), o.depth);
    if (o.heat != QLatin1String("auto")) out.insert(QStringLiteral("heat"), o.heat);
    if (o.fanMax) out.insert(QStringLiteral("fan_max"), true);
    if (o.strict) out.insert(QStringLiteral("strict"), true);
    if (o.thorough) out.insert(QStringLiteral("thorough"), true);
    if (!o.confirm) out.insert(QStringLiteral("confirm"), false);
    if (o.ioBudget != WRITE_LIMIT) out.insert(QStringLiteral("io_budget"), o.ioBudget);
    return out;
}

}  // namespace calibrationplan
