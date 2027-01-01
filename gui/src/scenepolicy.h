#pragma once
// Scene engine decisions that do not touch the machine: which automatic policy may act, what the Studio policy
// tick chooses, how the temporary-scene histories change after an apply, which saved settings point at a scene,
// and what a transaction's recovery steps achieved. SceneEngine (scenes.cpp, scenestudio.inc) and ScenesTab use
// these; gui/tests/scenepolicy_test.cpp checks them without Qt widgets or hardware.
//
// Who may change the machine, highest first: hardware and firmware limits, Boot Guard and crash recovery,
// thermal control, calibration and hardware trials, power source, game and process rules, workload policy,
// ordinary scene preferences. Thermal control therefore holds back a workload return that would raise the
// platform profile again before the machine has cooled down.
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <utility>

namespace scenepolicy {

/// Width, height and refresh rate of a scene's display mode ("1920x1080@60"); empty when it is not written that way.
inline QStringList displayMode(const QString &text) {
    static const QRegularExpression format(QStringLiteral("^([0-9]{3,5})x([0-9]{3,5})@([0-9]{2,3}(?:[.][0-9]{1,4})?)$"));
    return format.match(text).capturedTexts().mid(1);
}

/// A Studio policy of the active scene (adaptive thermal control, workload switching) made the apply.
inline bool policyTrigger(const QString &trigger) {
    return trigger == QLatin1String("thermal adjustment") || trigger.startsWith(QLatin1String("workload "));
}

/// The app and game rules made the apply: the rule's scene, or the way back to the scene before it.
inline QString ruleReturnTrigger() { return QStringLiteral("automatic process rule: return"); }
inline bool ruleTrigger(const QString &trigger) { return trigger.startsWith(QLatin1String("automatic process rule")); }

/// The deferred GPU curve of an automatic apply still runs under the enable state of what triggered it:
/// Studio policies are a per-scene opt-in that only Pause stops (the same test as SceneEngine::policyAllowed);
/// a rule needs the rules switched on, except on its way back, which switching them off can start;
/// power-source, login and resume switching need automatic switching enabled.
inline bool deferredGpuAllowed(const QString &trigger, bool autoEnabled, bool rulesEnabled, bool paused) {
    if (paused) return false;
    if (policyTrigger(trigger) || trigger == ruleReturnTrigger()) return true;
    return ruleTrigger(trigger) ? rulesEnabled : autoEnabled;
}

/// A partial scene is not necessarily an unsafe GPU context. A Custom-only fan table
/// is inapplicable outside Custom (the EC uses its own fan control), an AMD GPU trial is
/// skipped by design outside a manual apply, and an accepted Optimizations preset can
/// report individual exceptions. None of them should veto an
/// independent NVIDIA profile. Hard failures and all other incomplete steps still do.
inline bool blocksDeferredGpu(const QString &step, const QString &state, bool ok) {
    if (!ok) return true;
    if (state == QLatin1String("partial")) return step != QLatin1String("Optimizations");
    if (state == QLatin1String("skipped")) return step != QLatin1String("Fan curve") && step != QLatin1String("AMD GPU");
    return false;
}

/// WMI limits that remain when the NVIDIA GPU is off: CPU limits can use the same helper request.
inline QJsonObject withoutGpuLimits(QJsonObject values) {
    for (const auto key : {"ctgp", "boost_up", "boost_down", "gpu_temp", "ac_offset"}) values.remove(QLatin1String(key));
    return values;
}

/// Platform profiles from least to most power. Custom, max-power and unknown rank highest (never "lower").
inline int profileRank(const QString &profile) {
    static const QMap<QString, int> ranks{{"low-power", 0}, {"quiet", 1}, {"cool", 1}, {"balanced", 2},
                                          {"balanced-performance", 3}, {"performance", 4}};
    return ranks.value(profile, 5);
}

struct Metrics {
    double cpu = -1;    // °C, -1 = not read
    int gpu = -1;       // °C, -1 = not read
    int battery = -1;   // %, -1 = not read
    int load = -1;      // GPU busy % (gpuLoad), -1 = not read
    bool gpuAsleep = false;  // the NVIDIA dGPU is runtime-suspended or off the bus: idle, so not the hot part
};

struct Policy {
    bool adaptive = false, gpuRequired = false;
    int cpuLimit = 85, gpuLimit = 78;          // already clamped
    QString baseProfile;                       // the scene's own platform profile
    QString adaptiveProfile;                   // the profile thermal control lowered it to; empty = not lowered
    QString workloadBase, workloadTarget, current;
    QString workloadBaseProfile;               // resolved platform profile of workloadBase; empty = unknown
};

struct Decision {
    QString action, target;
    int seconds = 15;           // dwell before acting
    bool thermalHold = false;   // a workload return waits for the machine to cool down
};

/// A GPU whose driver reports a load: its runtime power state and busy %, -1 = not read (never read unless active).
struct GpuCard {
    QString runtime;
    int busy = -1;
};

/// The highest load of the active GPUs. Asleep or gone is idle (0), so a workload scene can return; an active GPU
/// that cannot be read, or an unknown power state, is not (-1).
inline int gpuLoad(const QList<GpuCard> &cards) {
    int load = -1;
    bool idle = true;
    for (const auto &card : cards) {
        load = std::max(load, card.busy);
        idle = idle && card.runtime == QLatin1String("suspended");
    }
    return load < 0 && idle ? 0 : load;
}

inline bool thermalHot(const Policy &p, const Metrics &m) { return m.cpu >= p.cpuLimit || m.gpu >= p.gpuLimit; }
inline bool thermalCooled(const Policy &p, const Metrics &m) {
    return m.cpu > 0 && m.cpu < p.cpuLimit - 6 && (m.gpu >= 0 ? m.gpu < p.gpuLimit - 6 : !p.gpuRequired || m.gpuAsleep);
}

/// One policy tick. Thermal control first; then the workload return, unless thermal control lowered the profile
/// and the return would raise it before the machine has cooled (thermalHold); then the workload entry.
inline Decision decide(const Policy &p, const Metrics &m) {
    Decision d;
    if (p.adaptive && (p.baseProfile == QLatin1String("performance") || p.baseProfile == QLatin1String("balanced-performance"))) {
        if (p.adaptiveProfile.isEmpty() && thermalHot(p, m)) return {QStringLiteral("thermal adjustment"), QStringLiteral("balanced"), 6};
        if (!p.adaptiveProfile.isEmpty() && thermalCooled(p, m)) return {QStringLiteral("thermal adjustment"), p.baseProfile, 60};
    }
    if (!p.workloadBase.isEmpty() && ((m.load >= 0 && m.load < 20) || (m.battery >= 0 && m.battery <= 20))) {
        if (!p.adaptiveProfile.isEmpty() && profileRank(p.workloadBaseProfile) > profileRank(p.adaptiveProfile)) {
            d.thermalHold = true;
            return d;
        }
        return {QStringLiteral("workload restore"), p.workloadBase, 60};
    }
    if (p.workloadBase.isEmpty() && p.adaptiveProfile.isEmpty() && !p.workloadTarget.isEmpty() && m.load > 65 && m.battery > 20
        && p.current != p.workloadTarget)
        return {QStringLiteral("workload enter"), p.workloadTarget, 15};
    return d;
}

/// A step of the manual Scene Stack: the scene that Push left, and the automatic return point it had.
struct StackEntry {
    QString scene, workloadBase;
    bool operator==(const StackEntry &) const = default;
};

/// The manual Scene Stack (Push / Return) and the automatic workload return point after an apply that was published.
/// Each changes only through its own kind of transition: a workload switch keeps the manual stack, and a failed
/// workload switch (or thermal step) keeps the return point so that Return can try it again. An app rule comes and
/// goes by itself, so it keeps the manual stack too. Push puts the return point away with the scene; Return brings both back.
inline void commitHistory(QList<StackEntry> &stack, QString &workloadBase, const QString &trigger, const QString &previous, bool success) {
    if (trigger == QLatin1String("thermal adjustment")) return;
    if (trigger == QLatin1String("stack restore") && success && !stack.isEmpty()) {
        workloadBase = stack.takeLast().workloadBase;
        return;
    }
    if (trigger == QLatin1String("stack push") && !previous.isEmpty()) stack.append({previous, workloadBase});
    else if (trigger != QLatin1String("stack restore") && !trigger.startsWith(QLatin1String("workload ")) && !ruleTrigger(trigger)) stack.clear();
    if (trigger == QLatin1String("workload enter")) workloadBase = previous;
    else if (trigger != QLatin1String("workload restore") || success) workloadBase.clear();
}

/// Saved settings that name `scene`. `blocking`: scenes that inherit from it (parent, layers) and could no longer
/// be applied without it. `detachable`: references the deletion can simply drop (workload target, process rules,
/// AC / battery scene).
enum class Ref { Parent, Layer, Workload, Rule, OnAc, OnBattery };
struct Reference {
    QString who;  // the scene, or the rule's process ("GameMode"); empty for AC / battery
    Ref kind;
    bool operator==(const Reference &) const = default;
};
struct Dependents {
    QList<Reference> blocking, detachable;
    bool operator==(const Dependents &) const = default;
};

/// `studios`: every other saved scene's raw (unresolved) studio object by name. `rules`: (process or "GameMode", scene).
inline Dependents dependents(const QString &scene, const QMap<QString, QJsonObject> &studios,
                             const QList<std::pair<QString, QString>> &rules, const QString &onAc, const QString &onBattery) {
    Dependents d;
    for (auto it = studios.cbegin(); it != studios.cend(); ++it) {
        if (it.key() == scene) continue;
        const QJsonObject &s = it.value();
        if (s.value("parent").toString() == scene) d.blocking.append({it.key(), Ref::Parent});
        if (s.value("layers").toArray().contains(scene)) d.blocking.append({it.key(), Ref::Layer});
        if (s.value("workload").toString() == scene) d.detachable.append({it.key(), Ref::Workload});
    }
    for (const auto &[process, target] : rules)
        if (target == scene) d.detachable.append({process, Ref::Rule});
    if (onAc == scene) d.detachable.append({{}, Ref::OnAc});
    if (onBattery == scene) d.detachable.append({{}, Ref::OnBattery});
    return d;
}

/// What a transaction's recovery steps (Power recovery, Brightness recovery) achieved, from their final states:
/// "none" (none needed or none configured), "full", "partial", "held" (withheld, nothing restored) or "failed".
inline QString recoveryOutcome(const QList<std::pair<QString, QString>> &components) {
    int restored = 0, held = 0, failed = 0;
    for (const auto &[step, state] : components) {
        if (!step.endsWith(QLatin1String(" recovery"))) continue;
        if (state == QLatin1String("returned_ok") || state == QLatin1String("verified")) ++restored;
        else if (state == QLatin1String("recovery_held") || state == QLatin1String("skipped")) ++held;
        else if (state == QLatin1String("failed")) ++failed;
    }
    if (!restored && !held && !failed) return QStringLiteral("none");
    if (restored && !held && !failed) return QStringLiteral("full");
    if (restored) return QStringLiteral("partial");
    return failed ? QStringLiteral("failed") : QStringLiteral("held");
}

} // namespace scenepolicy
