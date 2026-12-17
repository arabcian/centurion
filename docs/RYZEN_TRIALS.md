# Advanced Ryzen trials

The 5 × 3 editor stores a local draft. Read live replaces it. A read requires
Fire Range, a Lenovo 83RU / 16AFR10H machine with SMCN19WW or SMCN20WW,
PM version 0x00621202 and a matching atomic ryzen_smu RSMU driver with a
successful self-test. The iGPU check also looks for an AMD display PCI
function. PCI presence alone cannot establish which GPU is integrated.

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
conflicting operations. The worker cannot recover from a machine freeze,
kernel failure or loss of driver access. Never run competing tuners during
a trial. An external change can be overwritten by baseline recovery.

Use simulated devices for regression testing. Test stale snapshots, partial
row writes, driver disappearance, failure of an individual restore row,
worker startup failure, locked controls and a different trial owner.
