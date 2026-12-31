#pragma once
// The CPU as Curve Optimizer sees it: CCDs, cores, L3 and the SMU slot of each core. Also where its profiles are.
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <optional>

namespace ryzen {
inline constexpr int SLOTS_PER_CCD = 8;
struct PhysCore { QList<int> cpus; std::optional<int> highestPerf; std::optional<int> coreId; };  // coreId: topology/core_id
struct Layout {
    int ccdCount = 0;
    QMap<int, QList<PhysCore>> cores;  // per CCD, ascending logical-CPU order
    QSet<int> parked;                  // CCDs parked by Optimizations (from tune-helper's park record)
    QMap<int, int> l3Kib;              // per CCD: L3 size (KiB) - hardware identity, e.g. the V-Cache die
    QList<int> offline;                // present CPUs that are offline and not part of a parked CCD
    QMap<int, QList<int>> smuSlots;    // per CCD, ascending: the slots the SMU answered for (last live read; empty = none yet)
};
/// What a live read found; detect() returns it from then on (a fuse map does not change).
void rememberSmuSlots(const QMap<int, QList<int>> &slots);
/// CPUs of the CCD parked by Optimizations, if the park is still in effect.
QList<int> parkedCpus();
Layout detect();
/// Empty when each core's list position is its SMU slot (CO Search relies on it); else why it is not.
QString slotMappingProblem(const Layout &layout);
QString profilesDir();
inline constexpr int ExtremeThreshold = -35;
/// The most negative CO offset ryzen-co-helper accepts for a CPU (crates/centurion-helpers/src/smu.rs, `detect` and
/// `SPECS`): -30 on Zen 3/3+ (Cezanne family 0x19 model 80, Rembrandt models 64/68), -50 on every other family.
constexpr int coFloorFor(int family, int model) {
    return family == 0x19 && (model == 80 || model == 64 || model == 68) ? -30 : -50;
}
/// coFloorFor() for this CPU (/proc/cpuinfo, read once).
int coFloor();
/// Whether ryzen-co-helper takes per-core offsets on a CPU (smu.rs, `per_core`): not on Strix Point, Krackan and Strix Halo.
constexpr bool perCoreSupportedFor(int family, int model) {
    return !(family == 0x1A && (model == 32 || model == 36 || model == 96 || model == 112));
}
/// perCoreSupportedFor() for this CPU.
bool perCoreSupported();
}
