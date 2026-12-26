#pragma once
// What the undervolt planner knows besides the curve itself: goals, what earlier curves proved, and the next step.
// Pure functions; the planner (undervoltdialog.cpp) shows them, tests/uvplan_test.cpp checks them.
//
// Evidence is compared point by point on today's base curve. A curve that asks for at least as much clock at every
// voltage as one that failed is expected to fail too; one that asks for no more than a curve that passed is covered
// by that pass. Between the two nothing is known.
#include "vfshape.h"

#include <QJsonObject>
#include <QStringList>
#include <optional>
#include <tuple>

namespace uvplan {

/// What happens above the clock to hold.
enum class Top {
    Stop,   ///< flat: the GPU never goes above it
    Boost,  ///< the stock curve goes on where it is higher
};

/// The curve of one step, for either shape.
inline QVector<QPointF> planned(const QVector<QPointF> &base, int start, const vfshape::UndervoltStep &step, int clock, Top top) {
    auto out = vfshape::undervolted(base, start, step, clock);
    if (top == Top::Boost)
        for (int i = step.point; i < out.size(); ++i) out[i].setY(std::max(out[i].y(), base[i].y()));
    return out;
}

enum class Goal { Speed, Balanced, Quiet };
/// The clock a goal holds: the top of the stock curve, or the highest clock of the curve 7 % or 18 % under it. Each is
/// the clock of a real point, never below the first point that is shifted.
inline int goalClock(const QVector<QPointF> &base, int start, Goal goal) {
    if (start < 0 || start >= base.size()) return 0;
    double top = 0;
    for (int i = start; i < base.size(); ++i) top = std::max(top, base[i].y());
    const double wanted = top * (goal == Goal::Speed ? 1.0 : goal == Goal::Balanced ? 0.93 : 0.82);
    double best = base[start].y();
    for (int i = start; i < base.size(); ++i) if (base[i].y() <= wanted) best = std::max(best, base[i].y());
    return int(best);
}

/// Core power at `clock` and `uv` as a share of another clock and voltage: f·V².
inline double corePower(double clock, double uv, double refClock, double refUv) {
    return refClock > 0 && refUv > 0 ? clock / refClock * (uv / refUv) * (uv / refUv) : 1;
}

/// The highest clock `curve` reaches with the core power of `refClock` at `refMv`: what a GPU at its power limit gains.
inline int clockAtPower(const QVector<QPointF> &curve, double refClock, double refMv) {
    const double budget = refClock * refMv * refMv;
    double best = 0;
    for (const QPointF &p : curve) if (p.y() * p.x() * p.x() <= budget * 1.0001) best = std::max(best, p.y());
    return int(best);
}

/// The voltage (mV) at which a curve first reaches a clock; 0 when it never does.
inline double voltageFor(const QVector<QPointF> &curve, double clock) {
    for (const QPointF &p : curve) if (p.y() >= clock) return p.x();
    return 0;
}

/// A recorded curve (the values of a journal line, a test result or a profile) on today's base. Nothing when it names
/// points this GPU does not have, or holds something that is not a number.
inline std::optional<QVector<QPointF>> curveOf(const QJsonObject &values, const QVector<QPointF> &base, const QVector<int> &ids) {
    if (base.isEmpty() || base.size() != ids.size()) return std::nullopt;
    auto out = base;
    const auto deltas = values.value(QStringLiteral("curve_deltas")).toObject();
    for (auto it = deltas.begin(); it != deltas.end(); ++it) {
        bool key = false, number = true;
        const int row = int(ids.indexOf(it.key().toInt(&key)));
        const double khz = it.value().isString() ? it.value().toString().toDouble(&number) : it.value().toDouble();
        if (!key || !number || !(it.value().isString() || it.value().isDouble()) || !std::isfinite(khz)) return std::nullopt;
        if (row < 0) { if (khz == 0) continue; return std::nullopt; }
        out[row].setY(std::max(0.0, base[row].y() + khz / 1000));
    }
    // The helper sets a pending flatten against the base it reads at that moment: the clock counts, not the offsets.
    if (const int mhz = values.value(QStringLiteral("flatten_mhz")).toInt(); mhz > 0) {
        const int from = int(ids.indexOf(values.value(QStringLiteral("flatten_from")).toInt(-1)));
        if (from < 0) return std::nullopt;
        for (int i = from; i < out.size(); ++i) out[i].setY(mhz);
    }
    if (const int cap = values.value(QStringLiteral("gpu_clock_cap_mhz")).toInt(); cap >= 210) {
        const double most = cap + std::max(0, values.value(QStringLiteral("gpu_clock_comp_mhz")).toInt());
        for (QPointF &p : out) p.setY(std::min(p.y(), most));
    }
    return out;
}

/// `a` asks for at least the clock of `b` at every voltage from `start` up. A few MHz are the driver's rounding and the
/// base moving with temperature, not another curve.
inline constexpr double TOLERANCE = 8;
inline bool covers(const QVector<QPointF> &a, const QVector<QPointF> &b, int start) {
    if (a.size() != b.size() || start < 0 || start >= a.size()) return false;
    for (int i = 0; i < a.size(); ++i) if (a[i].x()!=b[i].x() || a[i].y() + TOLERANCE < b[i].y()) return false;
    return true;
}

/// One finished test of a curve, or the GPU errors logged while it was in use.
struct Evidence {
    enum class Kind { Pass, Fail, Crash, Use };
    QVector<QPointF> curve;
    Kind kind = Kind::Pass;
    bool weak = false;      ///< Pass: insufficient verified duration, coverage or observation
    bool timeout = false;   ///< Fail: only because work did not finish in time, which the driver or another program can cause
    bool stock = false;     ///< no offsets were in effect
    qint64 t = 0;
    int seconds = 0;        ///< of the test
    double classicSeconds = 0, gpuSeconds = 0; ///< measured completed work, never host wait
    double hours = 0;       ///< Use: in effect
    int errors = 0;
    double mhz = 0, watts = 0, celsius = 0;  ///< averages under the test's load, 0 = not measured
    bool powerLimited = false;
};

struct Verdict {
    enum class State { Unknown, Passed, Failed };
    State state = State::Unknown;
    int evidence = -1;  ///< which one decided
};
/// A verified failure outweighs any pass. Weak passes may be displayed but never drive advice.
/// Within positive evidence select classic exposure, total GPU exposure, duration, then recency.
inline Verdict judge(const QVector<QPointF> &curve, const QVector<Evidence> &all, int start, bool includeWeak = false) {
    Verdict out;
    for (int i = 0; i < all.size(); ++i) {
        const Evidence &e = all[i];
        if (e.stock || e.timeout || (e.kind==Evidence::Kind::Pass && e.weak && !includeWeak)) continue;  // a fault at stock is not the undervolt's, and a pass there proves nothing about one
        const bool bad = e.kind != Evidence::Kind::Pass;
        if (bad ? !covers(curve, e.curve, start) : !covers(e.curve, curve, start)) continue;
        const auto state = bad ? Verdict::State::Failed : Verdict::State::Passed;
        const auto rank = [](Verdict::State s, const Evidence &by) { return int(s) * 2 - (s == Verdict::State::Passed && by.weak); };
        const int now = rank(state, e), before = out.evidence < 0 ? 0 : rank(out.state, all[out.evidence]);
        bool better = now > before;
        if (now == before && out.evidence >= 0) {
            const auto &old = all[out.evidence];
            if (!bad) {
                const auto exposure = [](const Evidence &x) { return std::tuple(x.classicSeconds, x.gpuSeconds, x.seconds, x.t); };
                better = exposure(e) >= exposure(old);
            } else better = e.t >= old.t;
        }
        if (better) out = {state, i};
    }
    return out;
}

/// The next voltage to try, from what is known about each step.
struct Advice {
    enum class Kind {
        None,     ///< there are no steps
        Start,    ///< nothing tested yet
        Deeper,   ///< passed, nothing failed: go on
        Between,  ///< between the last pass and the first failure
        Safer,    ///< failed and nothing passed: go back
        Done,     ///< the limit is known: a little above it for every day
        End,      ///< the lowest step passed
    };
    Kind kind = Kind::None;
    int row = 0;                    ///< the step to choose
    int passed = -1, failed = -1;   ///< the lowest voltage that passed, the highest that failed
};
inline constexpr qint64 FIRST_UV = 50000, STEP_UV = 25000, MARGIN_UV = 10000;
inline Advice advise(const QVector<vfshape::UndervoltStep> &steps, const QVector<Verdict> &verdicts) {
    Advice out;
    const int n = int(steps.size());
    if (!n || verdicts.size() != n) return out;
    for (int i = 1; i < n && out.failed < 0; ++i) if (verdicts[i].state == Verdict::State::Failed) out.failed = i;
    for (int i = 1; i < (out.failed < 0 ? n : out.failed); ++i) if (verdicts[i].state == Verdict::State::Passed) out.passed = i;
    // The deepest step that saves no more than `uv`.
    const auto within = [&](qint64 uv) { int at = 0; for (int i = 0; i < n; ++i) if (steps[i].savedUv <= uv) at = i; return at; };
    const int low = std::max(0, out.passed);
    if (out.failed < 0) {
        if (out.passed < 0) { out.kind = Advice::Kind::Start; out.row = within(FIRST_UV); }
        else if (low == n - 1) { out.kind = Advice::Kind::End; out.row = low; }
        else { out.kind = Advice::Kind::Deeper; out.row = std::max(low + 1, within(steps[low].savedUv + STEP_UV)); }
        return out;
    }
    if (out.passed < 0) {
        out.kind = Advice::Kind::Safer;
        out.row = std::min(out.failed - 1, within(std::max<qint64>(0, steps[out.failed].savedUv - STEP_UV)));
    } else if (out.failed - low <= 1 || steps[out.failed].savedUv - steps[low].savedUv <= MARGIN_UV) {
        out.kind = Advice::Kind::Done;
        out.row = within(std::max<qint64>(0, steps[low].savedUv - MARGIN_UV));
    } else {
        out.kind = Advice::Kind::Between;
        out.row = std::clamp(within((steps[low].savedUv + steps[out.failed].savedUv) / 2), low + 1, out.failed - 1);
    }
    return out;
}

/// "2400 MHz @ 850 mV" for a curve with a flat top that is below stock voltage: a name for its profile. Empty otherwise.
inline QString profileName(const QVector<QPointF> &curve, const QVector<QPointF> &base, int flatFrom, int flatMhz) {
    if (flatFrom < 0 || flatFrom >= curve.size() || flatMhz <= 0) return {};
    const double stock = voltageFor(base, flatMhz);
    if (stock > 0 && stock <= curve[flatFrom].x()) return {};
    return QStringLiteral("%1 MHz %2 mV").arg(flatMhz).arg(int(std::lround(curve[flatFrom].x())));
}

}  // namespace uvplan
