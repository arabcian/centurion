# Advanced Ryzen trials

The 5 × 3 editor stores a local draft. Read live replaces it. The Fire Range controls require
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
can only decrease by up to 300 MHz. PPT, TDC, EDC and Tctl trials allow reductions of up to five whole
units and at most 10 percent. Scalar can drop by one whole step. Fused
PPT, TDC and EDC queries are informational. Missing values are unknown.
No factory preset is inferred from these numbers.

## Mobile and ACPI

Mobile STAPM, fast PPT and slow PPT are separate MP1 operations for
Rembrandt, Phoenix, Hawk Point, Strix Point, Krackan Point and Strix Halo.
They require the matching driver codename and exact PM layout, a whole-watt
baseline and a per-feature qualification using the full DMI product name.
The same five-unit and 10 percent reduction limits apply. Fire Range
does not take this path. Neither interface accepts arbitrary commands.

The native ACPI AOD inventory uses only the ryzen_smu AOD ioctl methods
1, 3, 8, 4 and 6. Its parameter list does not grant firmware write access.
Unsupported or malformed results can leave the list incomplete. The GUI
does not launch ZenSMU. Firmware timing recovery checks backup provenance
and matching BIOS independently of the live timing editor.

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
another tool changed is reported as a conflict and left in place. Unreadable
settings still trigger best-effort recovery. There is no atomic
compare-and-swap against external writers.

Use simulated devices for regression testing. Test stale snapshots, partial
row writes, driver disappearance, failure of an individual restore row,
worker startup failure, locked controls and a different trial owner.

## Discovery and recovery

The machine policy and Ryzen capability report expose the detected CPU,
driver, PM layout and per-feature command mapping. A mapped command is
not proof of successful readback. A matching write profile still requires
the driver's self-test, live checks, unlock and an armed rollback worker.
Unknown firmware never inherits authorization from a similar BIOS string.

| CPU group | Candidate operations |
| --- | --- |
| Fire Range | Existing 83RU restrictions above |
| Granite Ridge | Selected 9000 desktop SKUs with CPUID 1Ah/44h and PM 00620105 or 00620205. Shaper, PBO and integrated GPU where present |
| Dragon Range | PBO including MP1-only PPT writes, integrated GPU, no Shaper |
| Cezanne | Integrated GPU |
| Rembrandt, Phoenix, Hawk Point, Strix Point, Krackan Point, Strix Halo | Family-specific integrated GPU commands and existing mobile limits |

All groups require a supported Lenovo identity. New groups use the full DMI
product name for qualification. No new hardware combinations are certified
by this change. The firmware OC table separately authorizes PBO scalar,
boost and CPU CO. Each field must also pass WMI discovery and live bounds.

An advanced trial records its ID in the persistent boot guard before
writing. A verified rollback retires the matching marker. A reboot with
a pending marker pauses automatic presets for review, even after the normal
startup window. Recovery never replays a previous boot's SMU parameters.

Three stable intermediate observations indicate a possible clamp. A changing
readback or an independent writer can be ambiguous without firmware attribution.
Scene writers share the per-user scene lease through publication. Individual
hardware operations still take their own locks. External programs, unrelated
hardware clients and commands started by a scene cannot be rolled back atomically.
