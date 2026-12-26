#pragma once
// What the calibration measured, in words and arrows. Numbers are model units (log ratio against the boot value,
// positive is better), never percent or FPS (docs/AUTOTUNE.md), so nothing here prints them.
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace effectwords {

/// The four objectives in the order every row, card and box shows them.
inline constexpr std::array<const char *, 4> OBJECTIVES = {"latency", "throughput", "power", "memory"};

struct Effect { double mean = 0, sd = 0; };
using Effects = std::array<std::optional<Effect>, 4>;

/// One setting alone, or the whole state of the machine. All limits stand here.
/// `floor`: smaller is not an effect; `two`, `three`: from here two and three arrows; `same`: an uncertain value
/// inside this margin is "no difference", outside it "unclear"; `full`: where a bar reaches its end.
/// 0.02 is JOINT_MARGIN of the solver (worth changing alone), 0.03 is MARGIN.
struct Limits { double floor, two, three, same, full; };
inline constexpr Limits KNOB{0.005, 0.02, 0.06, 0.02, 0.10}, STATE{0.01, 0.03, 0.10, 0.03, 0.15};

struct Verdict {
    int arrows = 0;        ///< -3..3, positive is better, 0 is "no difference seen"
    bool unclear = false;  ///< the measurements allow a difference that matters, in either direction
    bool operator==(const Verdict &) const = default;
};

inline Verdict judge(const Effect &e, const Limits &l) {
    const double m = std::abs(e.mean), z = 1.645 * e.sd;
    if (m > z && m >= l.floor) {
        const int n = m < l.two ? 1 : m < l.three ? 2 : 3;
        return {e.mean > 0 ? n : -n, false};
    }
    return {0, z > l.same};
}

/// -1..1 for a bar with zero in its middle.
inline double share(const Effect &e, const Limits &l) { return std::clamp(e.mean / l.full, -1.0, 1.0); }

inline QString tr(const char *text) { return QCoreApplication::translate("EffectWords", text); }

inline QString objective(int i) {
    static constexpr const char *NAMES[] = {QT_TRANSLATE_NOOP("EffectWords", "Latency"), QT_TRANSLATE_NOOP("EffectWords", "Throughput"),
                                            QT_TRANSLATE_NOOP("EffectWords", "Power"), QT_TRANSLATE_NOOP("EffectWords", "Memory")};
    return tr(NAMES[i]);
}
/// What "good" means for it.
inline QString meaning(int i) {
    static constexpr const char *TEXTS[] = {
        QT_TRANSLATE_NOOP("EffectWords", "Good: the computer answers sooner, with fewer long waits."),
        QT_TRANSLATE_NOOP("EffectWords", "Good: more work is finished in the same time."),
        QT_TRANSLATE_NOOP("EffectWords", "Good: less power is used, so less heat and a longer battery life."),
        QT_TRANSLATE_NOOP("EffectWords", "Good: less memory is used.")};
    return tr(TEXTS[i]);
}

inline QString word(const Verdict &v) {
    static constexpr const char *GOOD[] = {QT_TRANSLATE_NOOP("EffectWords", "slightly good"), QT_TRANSLATE_NOOP("EffectWords", "good"), QT_TRANSLATE_NOOP("EffectWords", "very good")};
    static constexpr const char *BAD[] = {QT_TRANSLATE_NOOP("EffectWords", "slightly bad"), QT_TRANSLATE_NOOP("EffectWords", "bad"), QT_TRANSLATE_NOOP("EffectWords", "very bad")};
    if (v.arrows > 0) return tr(GOOD[v.arrows - 1]);
    if (v.arrows < 0) return tr(BAD[-v.arrows - 1]);
    return v.unclear ? tr(QT_TRANSLATE_NOOP("EffectWords", "unclear")) : tr(QT_TRANSLATE_NOOP("EffectWords", "same"));
}

/// {"latency": [mean, sd], …} as the helper sends it. An objective that was not measured is missing or null.
inline Effects read(const QJsonObject &o) {
    Effects out;
    for (std::size_t i = 0; i < OBJECTIVES.size(); ++i) {
        const QJsonArray a = o.value(QLatin1String(OBJECTIVES[i])).toArray();
        if (a.size() != 2 || !a.at(0).isDouble() || !a.at(1).isDouble()) continue;
        const Effect e{a.at(0).toDouble(), a.at(1).toDouble()};
        if (std::isfinite(e.mean) && std::isfinite(e.sd) && e.sd >= 0) out[i] = e;
    }
    return out;
}
inline bool any(const Effects &e) { return std::any_of(e.begin(), e.end(), [](const auto &x) { return x.has_value(); }); }

/// The sum of independent effects: what a plan does, one setting after the other.
inline Effects sum(const Effects &a, const Effects &b) {
    Effects out = a;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (!b[i]) continue;
        out[i] = a[i] ? Effect{a[i]->mean + b[i]->mean, std::hypot(a[i]->sd, b[i]->sd)} : *b[i];
    }
    return out;
}

/// The two strongest changes as one sentence: "latency improves, power use rises a little". It says so when nothing
/// measurable is expected.
inline QString forecast(const Effects &change) {
    struct Said { double size; int objective, arrows; };
    QList<Said> said;
    for (int i = 0; i < 4; ++i)
        if (change[std::size_t(i)])
            if (const Verdict v = judge(*change[std::size_t(i)], STATE); v.arrows) said << Said{std::abs(change[std::size_t(i)]->mean), i, v.arrows};
    if (said.isEmpty()) return tr(QT_TRANSLATE_NOOP("EffectWords", "no measurable difference expected"));
    std::sort(said.begin(), said.end(), [](const Said &a, const Said &b) { return a.size > b.size; });
    static constexpr const char *BETTER[4][3] = {
        {QT_TRANSLATE_NOOP("EffectWords", "latency improves a little"), QT_TRANSLATE_NOOP("EffectWords", "latency improves"), QT_TRANSLATE_NOOP("EffectWords", "latency improves a lot")},
        {QT_TRANSLATE_NOOP("EffectWords", "throughput improves a little"), QT_TRANSLATE_NOOP("EffectWords", "throughput improves"), QT_TRANSLATE_NOOP("EffectWords", "throughput improves a lot")},
        {QT_TRANSLATE_NOOP("EffectWords", "power use falls a little"), QT_TRANSLATE_NOOP("EffectWords", "power use falls"), QT_TRANSLATE_NOOP("EffectWords", "power use falls a lot")},
        {QT_TRANSLATE_NOOP("EffectWords", "memory use falls a little"), QT_TRANSLATE_NOOP("EffectWords", "memory use falls"), QT_TRANSLATE_NOOP("EffectWords", "memory use falls a lot")}};
    static constexpr const char *WORSE[4][3] = {
        {QT_TRANSLATE_NOOP("EffectWords", "latency gets a little worse"), QT_TRANSLATE_NOOP("EffectWords", "latency gets worse"), QT_TRANSLATE_NOOP("EffectWords", "latency gets much worse")},
        {QT_TRANSLATE_NOOP("EffectWords", "throughput drops a little"), QT_TRANSLATE_NOOP("EffectWords", "throughput drops"), QT_TRANSLATE_NOOP("EffectWords", "throughput drops a lot")},
        {QT_TRANSLATE_NOOP("EffectWords", "power use rises a little"), QT_TRANSLATE_NOOP("EffectWords", "power use rises"), QT_TRANSLATE_NOOP("EffectWords", "power use rises a lot")},
        {QT_TRANSLATE_NOOP("EffectWords", "memory use rises a little"), QT_TRANSLATE_NOOP("EffectWords", "memory use rises"), QT_TRANSLATE_NOOP("EffectWords", "memory use rises a lot")}};
    QStringList parts;
    for (const Said &s : said.mid(0, 2)) parts << tr((s.arrows > 0 ? BETTER : WORSE)[s.objective][std::abs(s.arrows) - 1]);
    return parts.join(QStringLiteral(", "));
}

/// "Throughput good, power bad": how a whole result stands, its two strongest sides.
inline QString character(const Effects &state) {
    struct Said { double size; int objective; Verdict v; };
    QList<Said> said;
    for (int i = 0; i < 4; ++i)
        if (state[std::size_t(i)])
            if (const Verdict v = judge(*state[std::size_t(i)], STATE); v.arrows) said << Said{std::abs(state[std::size_t(i)]->mean), i, v};
    if (said.isEmpty()) return tr(QT_TRANSLATE_NOOP("EffectWords", "Close to stock"));
    std::sort(said.begin(), said.end(), [](const Said &a, const Said &b) { return a.size > b.size; });
    QStringList parts;
    for (const Said &s : said.mid(0, 2)) parts << tr(QT_TRANSLATE_NOOP("EffectWords", "%1 %2")).arg(objective(s.objective), word(s.v));
    return parts.join(QStringLiteral(", "));
}

}  // namespace effectwords
