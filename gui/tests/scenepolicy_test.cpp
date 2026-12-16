// Scene engine policy without hardware: deferred GPU enable state and thermal priority over workload rules
// (gui/src/scenepolicy.h).
#include "../src/scenepolicy.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace scenepolicy;

// BUG-02: a workload or thermal apply keeps its deferred GPU curve with automatic switching disabled.
static void deferredGpu() {
    CHECK(deferredGpuAllowed("workload enter", false, false));
    CHECK(deferredGpuAllowed("workload restore", false, false));
    CHECK(deferredGpuAllowed("thermal adjustment", false, false));
    CHECK(!deferredGpuAllowed("workload enter", true, true));          // Pause stops every automatic change
    CHECK(!deferredGpuAllowed("power: on AC", false, false));          // automatic switching needs `enabled`
    CHECK(!deferredGpuAllowed("automatic process rule", false, false));
    CHECK(deferredGpuAllowed("power: on AC", true, false));
    CHECK(!deferredGpuAllowed("power: on AC", true, true));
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

int main() {
    deferredGpu();
    thermalPriority();
    if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    std::puts("scenepolicy: ok");
    return 0;
}
