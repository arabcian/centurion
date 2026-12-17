# Advanced Ryzen trials

The 5 × 3 editor stores a local draft. Read live replaces it. A read requires
Fire Range, a Lenovo 83RU / 16AFR10H machine with SMCN19WW or SMCN20WW,
PM version 0x00621202 and a matching atomic ryzen_smu RSMU driver with a
successful self-test. The iGPU check requires the AMD display function
directly behind the internal 00:08.x bridge, so a discrete card or an eGPU
never counts as the integrated GPU.

Protocol reference: [ZenSMU aca7428](https://github.com/brauliobo/zensmu/tree/aca7428).
These commands are experimental. The shared 0x994 table length does not
establish sensor compatibility. Centurion keeps its version-specific Fire
Range decoder. Do not interpret 0x5B4 using the 0x00620205 map.

## Qualification

No advanced write profile ships with Centurion. The helper looks for an
exact match in the root-controlled /etc/centurion/verified-rsmu inventory
using machine type, BIOS, decimal CPU family and model, driver-reported SMU
version, PM version and individual feature. Each combination needs independent
hardware validation. Keep the inventory absent on unvalidated systems.
Ordinary CPU CO support does not qualify any advanced feature.

The helper compares the editor snapshot to a fresh baseline and checks it
again before starting a trial. Changed Shaper cells must be between −20 and
0, iGPU CO between −15 and 0, with at most five steps per change. Fmax
can only decrease by up to 300 MHz. Other PBO and mobile limits remain
telemetry in this interface. AOD range discovery optionally runs ZenSMU
with read-only arguments as the desktop user.

## Recovery

The helper arms a detached worker and writes a boot-local journal before
applying changes. Advanced settings cannot be kept. The worker attempts
restoration at 30 seconds even if the GUI exits. Manual revert uses the
same journal. A failed readback leaves the state uncertain and blocks
conflicting operations. Fan auto, Full Speed, a stock CO reset and firmware
restores stay available while that hold lasts. The worker cannot recover from
a machine freeze, kernel failure or loss of driver access. Never run competing
tuners during a trial. Rollback restores only values that are still the
baseline, the trial target or a partial or clamped step between them. A value
another tool changed is reported as a conflict and left in place.

Use simulated devices for regression testing. Test stale snapshots, partial
row writes, driver disappearance, failure of an individual restore row,
worker startup failure, locked controls and a different trial owner.
