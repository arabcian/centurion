# Advanced Ryzen trials

The 5 × 3 editor stores a local draft. Read live replaces it. Mobile Ryzen
7000 HX/HX3D (Dragon Range, CPUID 19h/61h) and 9000 HX/HX3D (Fire Range,
CPUID 1Ah/44h or 47h) now have an experimental native write candidate.
It requires a supported Lenovo identity, matching driver codename, known
version-specific PM layout, atomic ryzen_smu ioctls and successful live
baseline/readback. Fire Range recognises PM 00620105, 00620205, 00621101,
00621102, 00621201 and 00621202; the matching PM decoder remains mandatory
for PBO limit baselines. A BIOS rejection remains a rejection.
The iGPU check requires the AMD display function directly behind the
internal 00:08.x bridge. A discrete card or eGPU does not count.

Protocol reference: [ZenSMU aca7428](https://github.com/brauliobo/zensmu/tree/aca7428).
These commands are experimental. The shared 0x994 table length does not
establish sensor compatibility. Centurion keeps its version-specific Fire
Range decoder. Do not interpret 0x5B4 using the 0x00620205 map.

## Qualification

For these mobile chiplet CPUs the helper derives the experimental candidate
from CPU brand + CPUID, supported machine, matching driver and recognised PM
version; a manually created verified-rsmu file is no longer required.
Each write still requires the helper unlock, successful mailbox self-test
(including the actual write mailbox), stable baseline, matching user snapshot,
bounded target, rollback worker and post-write verification. No mobile
firmware is declared hardware-certified by this policy. The ZenSMU MP1
alternative is tried only on an explicit RSMU unknown-command response
(0xFE), never after timeout, I/O failure or ambiguous firmware status. Other CPUs keep
the previous root-controlled /etc/centurion/verified-rsmu qualification.

The bootstrap limits for the mobile chiplet profile are bidirectional:
PPT, TDC, EDC and Tctl at most five units and 10% per trial; Fmax at most
200 MHz; Scalar one whole step; iGPU CO and Shaper at most five points
per cell, subject to absolute bounds. The UI derives scalar ranges from the
helper validator. Unchanged values are not writes. The older manually
qualified profile retains its previous reduction-only policy. PM baselines
accept a one-f32-ULP representation error (the captured 108.0000076 A TDC)
but reject genuinely fractional values. Fused values remain informational;
they are not rollback targets.

The PBO capability report additionally queries the fused APU slow limit,
sustained TDP/TjMax, overclockable, EXPO and LN2 flags using ZenSMU
9e24849's AM5 command table. Rejected or implausible values are unknown.
No PBO enable switch or additional slow-PPT write is invented when the
mobile firmware's protocol/readback is unverified.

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
applying changes. Only the experimental mobile chiplet profile offers an explicit Keep after a successful verified trial. Keep rechecks the target and unlock before cancelling automatic rollback; it does not save a boot preset and may be reset by firmware or reboot. Other advanced settings cannot be kept. Unless kept, the worker attempts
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
| Fire Range | Recognised mobile HX/HX3D family, PBO, Shaper and integrated GPU where present |
| Granite Ridge | Selected 9000 desktop SKUs with CPUID 1Ah/44h and PM 00620105 or 00620205. Shaper, PBO and integrated GPU where present |
| Dragon Range | PBO including MP1-only PPT writes, integrated GPU, no Shaper |
| Cezanne | Integrated GPU |
| Rembrandt, Phoenix, Hawk Point, Strix Point, Krackan Point, Strix Halo | Family-specific integrated GPU commands and existing mobile limits |

All groups require a supported Lenovo identity. Non-chiplet groups use manual qualification. No new hardware combinations are certified by this change. The firmware OC table separately authorizes PBO scalar,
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


## Regression / hardware handoff
- Run the advanced, PM table and helper tests; build the Qt GUI.
- On both 7845HX and 9955HX3D, collect capabilities, select each mapped
  feature and read live. Verify the reported per-setting bounds, CPUID,
  driver and PM version; unknown layouts, wrong driver and non-HX CPUs
  must not get automatic authorization.
- Test a small reversible change in both directions, then let the timeout
  revert. Verify exact readback before attempting Keep. Check stale baseline,
  unlock expiration, unsupported/locked operation, driver disappearance,
  concurrent tuner conflict, expired Keep, and reboot. Do not test large
  voltage/frequency/current increases; use controlled monitoring.
- Check UI errors and timer behavior on failed or expired Keep. Reboot must
  not auto-apply any kept advanced settings.
