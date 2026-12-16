#pragma once
// Scene engine decisions that do not touch the machine: which automatic policy may act and what the Studio policy
// tick chooses. SceneEngine (scenes.cpp, scenestudio.inc) uses these; gui/tests/scenepolicy_test.cpp checks them
// without Qt widgets or hardware.
//
// Who may change the machine, highest first: hardware and firmware limits, Boot Guard and crash recovery,
// thermal control, calibration and hardware trials, power source, game and process rules, workload policy,
// ordinary scene preferences. Thermal control therefore holds back a workload return that would raise the
// platform profile again before the machine has cooled down.
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <utility>

namespace scenepolicy {

/// A Studio policy of the active scene (adaptive thermal control, workload switching) made the apply.
inline bool policyTrigger(const QString &trigger) {
    return trigger == QLatin1String("thermal adjustment") || trigger.startsWith(QLatin1String("workload "));
}

/// The deferred GPU curve of an automatic apply still runs under the enable state of what triggered it:
/// Studio policies are a per-scene opt-in that only Pause stops (the same test as SceneEngine::policyAllowed);
/// power-source, login, resume and process-rule switching also need automatic switching enabled.
inline bool deferredGpuAllowed(const QString &trigger, bool autoEnabled, bool paused) {
    return !paused && (autoEnabled || policyTrigger(trigger));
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
    int load = -1;      // active GPU busy %, -1 = not read (a suspended adapter is never woken)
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

inline bool thermalHot(const Policy &p, const Metrics &m) { return m.cpu >= p.cpuLimit || m.gpu >= p.gpuLimit; }
inline bool thermalCooled(const Policy &p, const Metrics &m) {
    return m.cpu > 0 && m.cpu < p.cpuLimit - 6 && (m.gpu >= 0 ? m.gpu < p.gpuLimit - 6 : !p.gpuRequired);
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

} // namespace scenepolicy
