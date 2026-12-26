#pragma once
// Automatic process rules: which scene the current observations select. First matching rule wins.
// A rule whose observation is missing makes the whole decision unknown: a lower-priority rule must not
// match in its place, and "no match" (back to the baseline) must not be concluded either.
#include <QSet>
#include <QString>
#include <QStringList>
#include <optional>

namespace scenerules {

struct Decision {
    bool known = false;
    bool blockedByGame = false;  // unknown because the GameMode sample is missing (else the process sample)
    QString scene;               // empty + known = no rule matches
};

template <typename Rules>
Decision decide(const Rules &rules, const std::optional<QSet<QString>> &processes, const std::optional<QSet<QString>> &games) {
    for (const auto &r : rules) {
        const auto &sample = r.gameMode ? games : processes;
        if (!sample) return {false, r.gameMode, {}};
        if ((r.gameMode && r.process.isEmpty()) ? !sample->isEmpty() : sample->contains(r.process)) return {true, false, r.scene};
    }
    return {true, false, {}};
}

// What a rule does with the machine. The scene that was active before the rule (`base`) is applied again as a whole
// when the rule ends: the hardware values before it cannot all be read back, a saved scene is known and approved.

/// Why no rule acts right now. None: nothing holds it back.
enum class Hold { None, Off, Paused, Battery, PowerUnknown, Busy, Startup, Calibration, GameLaunch,
                  CrashGuard, Cooling, Workload, NoScene, ByHand, Unusable, Failed };

struct Owner {
    QString scene, base;  // the scene a rule applied, and the one to return to
    bool held() const { return !scene.isEmpty(); }
};
enum class Do { Nothing, Apply, Return, Forget };
struct Move {
    Do what = Do::Nothing;
    QString scene, base;
    Hold why = Hold::None;  // ByHand also stands for Failed: the engine keeps why a scene was declined
};
struct View {
    QString active, target;  // the active scene, the scene of the first matching rule (empty = none)
    QString fallback;        // the AC scene: the way back when no scene is active yet
    QString declined;        // not tried again until its app closes
    bool ac = false;
};

inline Move next(const Owner &owner, const View &v) {
    if (owner.held()) {
        if (v.active != owner.scene) return {Do::Forget, {}, {}, Hold::None};
        if (v.target == owner.scene) return {};
        if (v.target.isEmpty() || v.target == owner.base || v.target == v.declined || !v.ac)
            return owner.base == owner.scene ? Move{Do::Forget, {}, {}, Hold::None} : Move{Do::Return, owner.base, {}, Hold::None};
        return {Do::Apply, v.target, owner.base, Hold::None};
    }
    if (v.target.isEmpty() || v.target == v.active) return {};
    if (!v.ac) return {Do::Nothing, {}, {}, Hold::Battery};
    if (v.target == v.declined) return {Do::Nothing, v.target, {}, Hold::ByHand};
    if (v.active.isEmpty() && v.fallback.isEmpty()) return {Do::Nothing, v.target, {}, Hold::NoScene};
    return {Do::Apply, v.target, v.active.isEmpty() ? v.fallback : v.active, Hold::None};
}

// Match the helpers' power policy. Under load a laptop can discharge
// while plugged in. A known online charger therefore wins over any battery.
// Optional attributes may be absent. An empty read indicates a busy EC.
template <typename Read>
std::optional<bool> onAc(const QStringList &entries, Read read, bool lenient = false, bool *confirmedOnline = nullptr) {
    if (confirmedOnline) *confirmedOnline = false;
    bool charger = false, battery = false, discharging = false;
    bool supplyError = false, batteryError = false;
    for (const auto &name : entries) {
        const auto scope = read(name + QStringLiteral("/scope"));
        if (scope && scope->isEmpty()) { supplyError = true; continue; }
        if (scope && *scope == QLatin1String("Device")) continue;
        const auto type = read(name + QStringLiteral("/type"));
        if (!type) continue;
        if (type->isEmpty()) { supplyError = true; continue; }
        if (*type == QLatin1String("Mains") || *type == QLatin1String("USB")) {
            charger = true;
            const auto online = read(name + QStringLiteral("/online"));
            if (online && *online == QLatin1String("1")) {
                if (confirmedOnline) *confirmedOnline = true;
                return true;
            }
            if (!online || *online != QLatin1String("0")) supplyError = true;
        } else if (*type == QLatin1String("Battery")) {
            const auto present = read(name + QStringLiteral("/present"));
            if (present && present->isEmpty()) { supplyError = true; continue; }
            if (present && *present == QLatin1String("0")) continue;
            battery = true;
            if (charger) continue;
            const auto status = read(name + QStringLiteral("/status"));
            if (!status || status->isEmpty() || *status == QLatin1String("Unknown")) batteryError = true;
            else if (*status == QLatin1String("Discharging")) discharging = true;
        }
    }
    if (supplyError && !lenient) return std::nullopt;
    if (charger) return false;
    if (!battery || (batteryError && !lenient)) return std::nullopt;
    return !discharging;
}

} // namespace scenerules
