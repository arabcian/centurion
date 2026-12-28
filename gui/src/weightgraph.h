#pragma once
// What one setting, or a list of waiting changes, does to the six Autotune weights that an effect can have. A
// measurement of this computer and an estimate from the helper's table (describe's "effects") stay apart: on one axis
// there is never an estimate where a measurement can be compared. Load share, heat share and the CPU→GPU budget are no
// effects of a setting, so they have no axis here.
#include "effectwords.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace weightgraph {

inline constexpr std::size_t AXES = 6;
/// The helper's names (effects.rs, WEIGHTS), in the order of the weights window. The first four can be measured.
inline constexpr std::array<const char *, AXES> KEYS = {"latency", "throughput", "power", "footprint", "stability", "storage"};
static_assert(effectwords::OBJECTIVES.size() <= AXES);

/// Steps of -3..3, plus is always better. Between two steps after interpolation.
struct Estimate {
    bool known = false;  ///< false: nobody has said what this value does
    std::array<std::optional<double>, AXES> steps;  ///< 0: no effect; missing: no value of this setting is said to have one
};

/// A step in the unit of the measurements: Move::utility of the helper, straight lines between its steps.
inline double size(double step) {
    static constexpr double AT[] = {0, 0.03, 0.08, 0.15};
    const double x = std::min(std::abs(step), 3.0);
    const int i = std::min(int(x), 2);
    return std::copysign(AT[i] + (AT[i + 1] - AT[i]) * (x - i), step);
}

/// What `value` does against the kernel's default. `stock`: the default where the table leaves it to the machine; then
/// nothing but the listed values is known. A listed value has its listed effect. A number between the default and an
/// "up" or "down" one has a part of it, by its log2; past the last one the effect does not grow. Every other choice is
/// unknown, also a number near a "to" value: such a value can be a switch.
inline Estimate estimate(const QJsonObject &all, const QString &stock, const QString &value, bool number) {
    Estimate out;
    const QJsonArray moves = all.value(QLatin1String("moves")).toArray();
    const bool fixed = all.value(QLatin1String("stock")).isString();
    const QString base = fixed ? all.value(QLatin1String("stock")).toString() : stock;
    if (moves.isEmpty() || value.isEmpty()) return out;
    const auto step = [](const QJsonObject &move, std::size_t axis) {
        return std::clamp(move.value(QLatin1String("effects")).toObject().value(QLatin1String(KEYS[axis])).toDouble(), -3.0, 3.0);
    };
    std::array<bool, AXES> spoken{};
    for (const auto &m : moves) for (std::size_t i = 0; i < AXES; ++i) spoken[i] = spoken[i] || step(m.toObject(), i) != 0;
    const auto take = [&](const auto &at) { out.known = true; for (std::size_t i = 0; i < AXES; ++i) if (spoken[i]) out.steps[i] = at(i); };
    if (value == base) { take([](std::size_t) { return 0.0; }); return out; }
    for (const auto &m : moves)
        if (m.toObject().value(QLatin1String("to")).toString() == value) { take([&](std::size_t i) { return step(m.toObject(), i); }); return out; }
    bool isNumber = false, isBase = false;
    const double v = value.toLongLong(&isNumber), b = base.toLongLong(&isBase);
    if (!fixed || !number || !isNumber || !isBase || value == all.value(QLatin1String("off")).toObject().value(QLatin1String("value")).toString()) return out;

    struct Point { double at; QJsonObject move; };
    QList<Point> points;
    double least = b;
    const QLatin1String way(v > b ? "up" : "down");
    for (const auto &m : moves) {
        bool ok = false;
        const double to = m.toObject().value(QLatin1String("to")).toString().toLongLong(&ok);
        if (!ok) continue;
        least = std::min(least, to);
        if (m.toObject().value(QLatin1String("dir")).toString() == way && (v > b ? to > b : to < b)) points.append({to, m.toObject()});
    }
    // Zero and -1 often mean "no limit" or "automatic". Where the table does not go that low, nothing is said about them.
    if (points.isEmpty() || (v <= 0 && v < least)) return out;
    const bool plain = b > 0 && v > 0 && least > 0;
    const auto scale = [plain](double x) { return plain ? std::log2(x) : std::copysign(std::log2(1 + std::abs(x)), x); };
    std::sort(points.begin(), points.end(), [&](const Point &x, const Point &y) { return std::abs(scale(x.at) - scale(b)) < std::abs(scale(y.at) - scale(b)); });
    const double here = std::abs(scale(v) - scale(b));
    Point before{b, {}};
    for (const Point &p : std::as_const(points)) {
        const double from = std::abs(scale(before.at) - scale(b)), to = std::abs(scale(p.at) - scale(b));
        const double part = to > from ? std::clamp((here - from) / (to - from), 0.0, 1.0) : 1.0;
        take([&](std::size_t i) { const double a = step(before.move, i); return a + (step(p.move, i) - a) * part; });
        if (here <= to) break;
        before = p;
    }
    return out;
}

/// The change from one value to another, where both are known.
inline Estimate difference(const Estimate &from, const Estimate &to) {
    Estimate out;
    if (!from.known || !to.known) return out;
    out.known = true;
    for (std::size_t i = 0; i < AXES; ++i) if (from.steps[i] || to.steps[i]) out.steps[i] = to.steps[i].value_or(0) - from.steps[i].value_or(0);
    return out;
}

/// The effect against what is stock on this computer, which a distribution may have set itself. Where nobody has
/// described that one, it counts from the kernel's default.
inline Estimate against(const QJsonObject &all, const QString &stock, const QString &value, bool number) {
    const Estimate from = estimate(all, stock, stock, number), to = estimate(all, stock, value, number);
    return from.known ? difference(from, to) : to;
}

/// One end of a bar.
struct Mark {
    double worth = 0;   ///< in the unit of the measurements, before the weight
    double share = 0;   ///< -1..1 of half a bar
    effectwords::Verdict verdict;
    bool measured = false;
};
inline Mark measured(const effectwords::Effect &e, const effectwords::Limits &limits = effectwords::KNOB) {
    return {e.mean, effectwords::share(e, limits), effectwords::judge(e, limits), true};
}
inline Mark estimated(double step) {
    step = std::clamp(step, -3.0, 3.0);
    const double m = std::abs(step);
    const int arrows = m < 0.25 ? 0 : std::max(1, int(std::lround(m)));
    return {size(step), step / 3, {step < 0 ? -arrows : arrows, false}, false};
}

/// What is known of one value: its measurement here and the estimate.
struct Side {
    effectwords::Effects measured;
    Estimate estimate;
    bool stock = false;  ///< the stock value: its measured zero is no measurement of anything
};
struct Axis {
    std::optional<Mark> now, then;
    bool unknown = false;  ///< nothing can be said about the value that is shown (the waiting one, if there is one)
    bool alone = false;    ///< the waiting value is known, the running one is not: no change can be worked out
};
using Graph = std::array<Axis, AXES>;

inline Graph graph(const Side &now, const std::optional<Side> &then) {
    Graph out;
    const auto mark = [](const Side &s, std::size_t i) -> std::optional<Mark> {
        if (i < s.measured.size() && s.measured[i]) return measured(*s.measured[i]);
        if (s.estimate.steps[i]) return estimated(*s.estimate.steps[i]);
        return {};
    };
    for (std::size_t i = 0; i < AXES; ++i) {
        Axis &a = out[i];
        a.now = mark(now, i);
        if (then) a.then = mark(*then, i);
        // A measurement and a guess are not two points on one scale: the guess goes.
        if (a.now && a.then && a.now->measured != a.then->measured) {
            if (a.now->measured && !now.stock) { a.then.reset(); a.unknown = true; }
            else if (a.then->measured && !then->stock) { a.now.reset(); a.alone = true; }
        }
        if (a.then && !a.now && !now.estimate.known) a.alone = true;
        const Side &shown = then ? *then : now;
        if (!(then ? a.then : a.now) && !shown.estimate.known) a.unknown = true;
    }
    return out;
}

struct Total { double worth = 0; bool estimated = false, partly = false; };  ///< partly: an axis could not be compared
/// The weights times the effects: of the change that waits, or of the running value against stock. None: nothing is known.
/// `counts`: the part of an estimate Autotune counts, for an effect that shows seldom or that nobody measured.
inline std::optional<Total> total(const Graph &g, bool waiting, const QList<double> &weights, double counts = 1) {
    const auto worth = [counts](const Mark &m) { return m.measured ? m.worth : m.worth * counts; };
    Total t;
    bool any = false;
    for (std::size_t i = 0; i < AXES && qsizetype(i) < weights.size(); ++i) {
        const Axis &a = g[i];
        const auto &shown = waiting ? a.then : a.now;
        if (a.unknown || a.alone || !shown) { t.partly = t.partly || a.unknown || a.alone; continue; }
        any = true;
        t.worth += weights.at(qsizetype(i)) * (worth(*shown) - (waiting && a.now ? worth(*a.now) : 0));
        t.estimated = t.estimated || !shown->measured || (waiting && a.now && !a.now->measured);
    }
    return any ? std::optional(t) : std::nullopt;
}

/// Several changes at once. Their estimates are not added up: nobody knows how they act together. Each axis names the
/// strongest one in either direction.
struct Named { QString key; double step = 0; };
struct Extremes { std::optional<Named> good, bad; };
inline std::array<Extremes, AXES> strongest(const QList<std::pair<QString, Estimate>> &changes) {
    std::array<Extremes, AXES> out;
    for (const auto &[key, e] : changes)
        for (std::size_t i = 0; i < AXES; ++i) {
            const double step = e.steps[i].value_or(0);
            if (!estimated(step).verdict.arrows) continue;
            auto &slot = step > 0 ? out[i].good : out[i].bad;
            if (!slot || std::abs(step) > std::abs(slot->step)) slot = Named{key, step};
        }
    return out;
}

/// What the helper's forecast says about an axis when `measured` of the changes are known to the calibration. It answers
/// 0 ± 0 where it knows nothing, which is no measurement.
inline std::optional<effectwords::Effect> forecastOf(const effectwords::Effects &change, int measured, std::size_t axis) {
    if (measured <= 0 || axis >= change.size() || !change[axis] || (change[axis]->mean == 0 && change[axis]->sd == 0)) return {};
    return change[axis];
}

inline QString tr(const char *text) { return QCoreApplication::translate("WeightGraph", text); }

inline QString axis(std::size_t i) {
    if (i < 4) return effectwords::objective(int(i));
    return i == 4 ? tr(QT_TRANSLATE_NOOP("WeightGraph", "Stability")) : tr(QT_TRANSLATE_NOOP("WeightGraph", "Storage"));
}
inline QString meaning(std::size_t i) {
    if (i < 4) return effectwords::meaning(int(i));
    return i == 4 ? tr(QT_TRANSLATE_NOOP("WeightGraph", "Good: less risk of errors, stalls or lost data."))
                  : tr(QT_TRANSLATE_NOOP("WeightGraph", "Good: the drives answer sooner, do more or use less power."));
}
/// "good", "≈ good" for an estimate, "unknown", "–" where no effect is known of.
inline QString word(const Axis &a, bool waiting) {
    if (a.unknown) return tr(QT_TRANSLATE_NOOP("WeightGraph", "unknown"));
    const auto &shown = waiting ? a.then : a.now;
    if (!shown) return QStringLiteral("–");
    const QString said = effectwords::word(shown->verdict);
    return shown->measured || !shown->verdict.arrows ? said : QStringLiteral("≈ ") + said;
}

}  // namespace weightgraph
