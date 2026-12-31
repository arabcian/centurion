// Scene engine policy without hardware: deferred GPU enable state, thermal priority over workload rules,
// temporary-scene histories, deletion dependencies and recovery outcomes (gui/src/scenepolicy.h).
#include "../src/scenepolicy.h"
#include "../src/scenepowerd.h"
#include <QTemporaryDir>

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace scenepolicy;

// BUG-02: a workload or thermal apply keeps its deferred GPU curve with automatic switching disabled.
static void deferredGpu() {
    CHECK(deferredGpuAllowed("workload enter", false, false, false));
    CHECK(deferredGpuAllowed("workload restore", false, false, false));
    CHECK(deferredGpuAllowed("thermal adjustment", false, false, false));
    CHECK(!deferredGpuAllowed("workload enter", true, true, true));      // Pause stops every automatic change
    CHECK(!deferredGpuAllowed("power: on AC", false, true, false));      // automatic switching needs `enabled`
    CHECK(deferredGpuAllowed("power: on AC", true, false, false));
    CHECK(!deferredGpuAllowed("power: on AC", true, true, true));
    CHECK(!deferredGpuAllowed("automatic process rule", true, false, false));  // the rules have their own switch
    CHECK(deferredGpuAllowed("automatic process rule", false, true, false));
    CHECK(deferredGpuAllowed(ruleReturnTrigger(), false, false, false)); // switching the rules off starts the return
    CHECK(!deferredGpuAllowed(ruleReturnTrigger(), true, true, true));
    CHECK(ruleTrigger("automatic process rule") && ruleTrigger(ruleReturnTrigger()) && !ruleTrigger("power: on AC") && !ruleTrigger("manual"));
}

// A scene can be partial for an unrelated reason while its GPU curve is still wanted.
static void gpuPrerequisites() {
    CHECK(!blocksDeferredGpu("Optimizations", "partial", true));
    CHECK(!blocksDeferredGpu("Fan curve", "skipped", true));
    CHECK(!blocksDeferredGpu("AMD GPU", "skipped", true));      // another GPU
    CHECK(blocksDeferredGpu("AMD GPU", "failed", false));
    // With the NVIDIA GPU off, the CPU limits of the same WMI helper are still sent.
    CHECK((withoutGpuLimits({{"pl1", 55}, {"ctgp", 100}, {"boost_up", 15}, {"boost_down", 5}, {"gpu_temp", 80}, {"ac_offset", 60}}) == QJsonObject{{"pl1", 55}}));
    CHECK(withoutGpuLimits({{"ctgp", 100}}).isEmpty());
    CHECK(!blocksDeferredGpu("Power profile", "verified", true));
    CHECK(blocksDeferredGpu("Optimizations", "failed", false));
    CHECK(blocksDeferredGpu("Optimizations", "skipped", true)); // game-owned preset
    CHECK(blocksDeferredGpu("Fan curve", "failed", false));
    CHECK(blocksDeferredGpu("Power profile", "failed", false));
    CHECK(blocksDeferredGpu("Firmware limits", "partial", true));
    CHECK(blocksDeferredGpu("CPU curve", "skipped", true));
    CHECK(blocksDeferredGpu("Command", "failed", false));
}

// Lowered with a GPU reading: an unreadable GPU only counts as cool while the dGPU is asleep or gone.
static void thermalRestoreWithoutGpuReading() {
    Policy p;
    p.adaptive = true;
    p.gpuRequired = true;
    p.baseProfile = "performance";
    p.adaptiveProfile = "balanced";
    CHECK(decide(p, {.cpu = 60, .gpu = -1, .battery = 80, .load = -1}).action.isEmpty());
    const auto d = decide(p, {.cpu = 60, .gpu = -1, .battery = 80, .load = -1, .gpuAsleep = true});
    CHECK(d.action == "thermal adjustment" && d.target == "performance");
    CHECK(decide(p, {.cpu = 90, .gpu = -1, .battery = 80, .load = -1, .gpuAsleep = true}).action.isEmpty());  // CPU still hot
}

static Policy hotGamingWorkload() {
    Policy p;
    p.adaptive = true;
    p.baseProfile = "performance";
    p.adaptiveProfile = "balanced";       // thermal control already lowered it
    p.workloadBase = "Gaming";
    p.workloadBaseProfile = "performance";
    p.current = "Render";
    return p;
}

// BUG-03: thermal control outranks the workload return.
static void thermalPriority() {
    Policy p = hotGamingWorkload();
    // GPU load dropped, still hot: the return to a performance scene waits.
    auto d = decide(p, {.cpu = 90, .gpu = 80, .battery = 80, .load = 5});
    CHECK(d.action.isEmpty() && d.thermalHold);
    // Cooled: thermal control restores its base first; the workload return comes on a later tick.
    d = decide(p, {.cpu = 60, .gpu = 60, .battery = 80, .load = 5});
    CHECK(d.action == "thermal adjustment" && d.target == "performance" && !d.thermalHold);
    p.adaptiveProfile.clear();
    d = decide(p, {.cpu = 60, .gpu = 60, .battery = 80, .load = 5});
    CHECK(d.action == "workload restore" && d.target == "Gaming" && d.seconds == 60);
    // A return that does not raise the profile may go while hot (back to a quieter scene).
    p = hotGamingWorkload();
    p.workloadBaseProfile = "balanced";
    d = decide(p, {.cpu = 90, .gpu = 80, .battery = 80, .load = 5});
    CHECK(d.action == "workload restore");
    p.workloadBaseProfile = "quiet";
    CHECK(decide(p, {.cpu = 90, .gpu = 80, .battery = 15, .load = 50}).action == "workload restore");
    // Unknown or custom profile counts as higher: held.
    p.workloadBaseProfile.clear();
    CHECK(decide(p, {.cpu = 90, .gpu = 80, .battery = 80, .load = 5}).thermalHold);
    p.workloadBaseProfile = "custom";
    CHECK(decide(p, {.cpu = 90, .gpu = 80, .battery = 80, .load = 5}).thermalHold);
    // Unchanged behaviour without thermal reduction: hot base drops to balanced first, entry and return as before.
    Policy q;
    q.adaptive = true;
    q.baseProfile = "performance";
    q.workloadTarget = "Render";
    q.current = "Gaming";
    d = decide(q, {.cpu = 95, .gpu = 50, .battery = 80, .load = 90});
    CHECK(d.action == "thermal adjustment" && d.target == "balanced" && d.seconds == 6);
    d = decide(q, {.cpu = 60, .gpu = 50, .battery = 80, .load = 90});
    CHECK(d.action == "workload enter" && d.target == "Render" && d.seconds == 15);
    q.adaptiveProfile = "balanced";
    CHECK(decide(q, {.cpu = 82, .gpu = 50, .battery = 80, .load = 90}).action.isEmpty());  // no entry while lowered
    CHECK(profileRank("low-power") < profileRank("balanced") && profileRank("balanced") < profileRank("performance"));
}

// BUG-04 / BUG-05: separate manual and automatic histories.
static void histories() {
    using Stack = QList<StackEntry>;
    Stack stack;
    QString base;
    commitHistory(stack, base, "stack push", "Daily", true);
    CHECK((stack == Stack{{"Daily", {}}}));
    commitHistory(stack, base, "workload enter", "Temp", true);      // automatic switch keeps the manual stack
    CHECK((stack == Stack{{"Daily", {}}}) && base == "Temp");
    commitHistory(stack, base, "thermal adjustment", "Render", false);
    CHECK(base == "Temp");                                             // a failed thermal step keeps the way back
    commitHistory(stack, base, "workload restore", "Render", false);
    CHECK(base == "Temp" && (stack == Stack{{"Daily", {}}}));           // failed return: Return tries again
    commitHistory(stack, base, "workload restore", "Render", true);
    CHECK(base.isEmpty() && (stack == Stack{{"Daily", {}}}));
    commitHistory(stack, base, "stack restore", "Temp", true);
    CHECK(stack.isEmpty());
    commitHistory(stack, base, "workload enter", "Daily", false);     // partial entry keeps its way back
    CHECK(base == "Daily");
    stack = {{"Daily", {}}};
    const auto kept = stack;
    commitHistory(stack, base, "automatic process rule", "Render", true);  // an app rule comes and goes by itself
    commitHistory(stack, base, ruleReturnTrigger(), "Game", true);
    CHECK(stack == kept && base.isEmpty());
    commitHistory(stack, base, "manual", "Render", true);
    CHECK(base.isEmpty() && stack.isEmpty());
    stack = {{"A", {}}};
    commitHistory(stack, base, "power: on AC", "B", true);            // other switches still end the manual stack
    CHECK(stack.isEmpty());
    // Push and Return during a workload scene: the automatic way back returns with the scene.
    stack.clear();
    base = "Daily";
    commitHistory(stack, base, "stack push", "Render", true);
    CHECK((stack == Stack{{"Render", "Daily"}}) && base.isEmpty());
    commitHistory(stack, base, "stack restore", "Temp", false);        // a failed Return can be tried again
    CHECK(stack.size() == 1 && base.isEmpty());
    commitHistory(stack, base, "stack restore", "Temp", true);
    CHECK(stack.isEmpty() && base == "Daily");
}

// A GPU that is asleep or gone is idle; one that cannot be read is not.
static void gpuLoads() {
    CHECK(gpuLoad({{"active", 90}, {"active", 5}}) == 90);
    CHECK(gpuLoad({{"suspended"}}) == 0 && gpuLoad({}) == 0);
    CHECK(gpuLoad({{"active", 40}, {"suspended"}}) == 40);
    CHECK(gpuLoad({{"active"}}) == -1 && gpuLoad({{"active"}, {"suspended"}}) == -1);
    CHECK(gpuLoad({{"resuming"}}) == -1 && gpuLoad({{QString()}}) == -1);
    Policy p;
    p.workloadBase = "Daily";
    CHECK(decide(p, {.battery = 80, .load = gpuLoad({{"suspended"}})}).action == "workload restore");
    CHECK(decide(p, {.battery = 80, .load = gpuLoad({{"active"}})}).action.isEmpty());
}

// BUG-06: what points at a scene before it is deleted.
static void deletion() {
    QMap<QString, QJsonObject> studios{
        {"Child", QJsonObject{{"parent", "Base"}}},
        {"Mixed", QJsonObject{{"layers", QJsonArray{"Other", "Base"}}, {"workload", "Base"}}},
        {"Base", QJsonObject{{"parent", "Base"}}},
        {"Free", QJsonObject{{"icon", "x"}}}};
    const auto d = dependents("Base", studios, {{"steam", "Base"}, {"GameMode", "Other"}}, "Base", "Free");
    CHECK((d.blocking == QList<Reference>{{"Child", Ref::Parent}, {"Mixed", Ref::Layer}}));
    CHECK((d.detachable == QList<Reference>{{"Mixed", Ref::Workload}, {"steam", Ref::Rule}, {{}, Ref::OnAc}}));
    const auto none = dependents("Free", studios, {}, {}, {});
    CHECK(none.blocking.isEmpty() && none.detachable.isEmpty());
}

// BUG-07: recovery outcome from the components' final states.
static void recovery() {
    using C = QList<std::pair<QString, QString>>;
    CHECK(recoveryOutcome(C{{"Power profile", "failed"}}) == "none");
    CHECK(recoveryOutcome(C{{"Power recovery", "not_needed"}}) == "none");
    CHECK(recoveryOutcome(C{{"Power recovery", "returned_ok"}, {"Brightness recovery", "returned_ok"}}) == "full");
    CHECK(recoveryOutcome(C{{"Power recovery", "returned_ok"}, {"Brightness recovery", "recovery_held"}}) == "partial");
    CHECK(recoveryOutcome(C{{"Power recovery", "returned_ok"}, {"Brightness recovery", "failed"}}) == "partial");
    CHECK(recoveryOutcome(C{{"Power recovery", "recovery_held"}}) == "held");
    CHECK(recoveryOutcome(C{{"Power recovery", "failed"}, {"Brightness recovery", "recovery_held"}}) == "failed");
}

// SC-PREVIEW: no real sysfs, process or service operations in these checks.
static void powerdPreview() {
    using scenepowerd::requestsOffline;
    CHECK(!requestsOffline({}));
    CHECK(!requestsOffline(QJsonObject{{"cpu.smt","on"},{"cpu.ccd_park","none"}}));
    CHECK(requestsOffline(QJsonObject{{"cpu.smt","off"},{"cpu.ccd_park","none"}}));
    for (const auto *role : {"ccd1","ccd12","frequency","cache","ecore","pcore"})
        CHECK(requestsOffline(QJsonObject{{"cpu.ccd_park",QString::fromLatin1(role)}}));
    for (const auto *role : {"ccd","ccdfoo","ccd-1","ccd999999999999999999999999999999","none",""})
        CHECK(!requestsOffline(QJsonObject{{"cpu.ccd_park",QString::fromLatin1(role)}}));
    CHECK(!scenepowerd::requestsPark(QJsonObject{{"cpu.smt","off"},{"cpu.ccd_park","none"}}));
    CHECK(scenepowerd::requestsPark(QJsonObject{{"cpu.ccd_park","ccd1"}}));
    CHECK(!requestsOffline(QJsonObject{{"cpu.smt",false},{"cpu.ccd_park",1}}));
    CHECK(!requestsOffline(QJsonObject{{"cpu.x3d_mode","cache"},{"irq.affinity","ecore"}}));
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    if (!tmp.isValid()) return;
    const QDir proc(tmp.path());
    auto put = [&](const QString &pid, const QByteArray &name) {
        CHECK(proc.mkpath(pid));
        QFile f(proc.filePath(pid + "/comm"));
        CHECK(f.open(QIODevice::WriteOnly));
        CHECK(f.write(name) == name.size());
    };
    CHECK(!scenepowerd::running(tmp.path()));
    put("test", "nvidia-powerd\n"); // non-PID directory
    put("12", "nvidia-powerd-x\n"); // no prefix match
    put("13", "nvidia-persistenced\n");
    CHECK(!scenepowerd::running(tmp.path()));
    put("42", "nvidia-powerd\n");
    CHECK(scenepowerd::running(tmp.path()));
    CHECK(QFile::remove(proc.filePath("42/comm")));
    CHECK(!scenepowerd::running(tmp.path()));
}

static void displayModes() {
    CHECK((scenepolicy::displayMode("1920x1080@60") == QStringList{"1920", "1080", "60"}));
    CHECK((scenepolicy::displayMode("2560x1600@165.0212") == QStringList{"2560", "1600", "165.0212"}));
    for (const char *bad : {"", "1920x1080", "1920x1080@", "1920x1080@6", "19x1080@60", "1920x1080@60.", "1920x1080@60.12345",
                            " 1920x1080@60", "1920x1080@60Hz", "1920X1080@60", "1920x1080@1000"})
        CHECK(scenepolicy::displayMode(bad).isEmpty());
}

int main() {
    displayModes();
    powerdPreview();
    deferredGpu();
    gpuPrerequisites();
    thermalPriority();
    thermalRestoreWithoutGpuReading();
    histories();
    gpuLoads();
    deletion();
    recovery();
    if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    std::puts("scenepolicy: ok");
    return 0;
}
