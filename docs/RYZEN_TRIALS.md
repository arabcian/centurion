# Advanced Ryzen trials

The 5 × 3 editor shows live values beside the profile targets. Mobile Ryzen
7000/8000 HX/HX3D (Dragon Range, CPUID 19h/61h) and 9000 HX/HX3D (Fire Range,
CPUID 1Ah/44h or 47h) now have an experimental native write candidate.
It requires a supported Lenovo identity, matching driver codename, known
version-specific PM layout, atomic ryzen_smu ioctls and successful live
baseline/readback. Fire Range recognises PM 00620105, 00620205, 00621101,
00621102, 00621201 and 00621202; the matching PM decoder remains mandatory
for PBO limit baselines. A BIOS rejection remains a rejection.
The iGPU check requires the AMD display function directly behind the
internal 00:08.x bridge. A discrete card or eGPU does not count.

Protocol reference: [ZenSMU a634ccfb310a36cdc338f2e00647e6e724a7965a](https://github.com/brauliobo/zensmu/tree/a634ccfb310a36cdc338f2e00647e6e724a7965a).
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

The mobile profile supports bounded changes in both directions.
PPT, STAPM, slow PPT, TDC and EDC can change by at most 40 units per
trial, below the PPT 230 W, TDC 180 A and EDC 240 A soft ceilings and,
where ACPI AOD reports them, below the BIOS's own "Set PPT/TDC/EDC
Limit" maxima (195 W, 140 A and 176 A on the 16AFR10H).
Tctl stays within 79–100 °C and Scalar within 1–7; a factory value
outside any of these windows can be read, kept and lowered, never raised.
Fmax can change by 200 MHz, but never above the stock boost clock plus
AMD's largest boost override of 200 MHz. The stock clock is the
firmware's GameZone GetCpuFrequency (5450 MHz on the 16AFR10H, equal to
SMBIOS Max Speed), so 5650 MHz is the ceiling there whether or not the
BIOS override is already applied. The live Fmax cannot serve (with PBO
on it already holds the override) and neither can cpufreq's
amd_pstate_max_freq, a CPPC estimate (5684.9 MHz there). Without the
verified firmware the stock clock is unknown and Fmax can only be
lowered. iGPU CO and
Shaper move by five points per cell. The UI shows these windows as
"Trial range", taken from the helper validator. Unchanged values are not writes. The older manually
qualified profile retains its previous reduction-only policy. PM baselines
accept a one-f32-ULP representation error (the captured 108.0000076 A TDC)
but reject genuinely fractional values. Fused values remain informational;
they are not rollback targets.

The PBO capability report additionally queries the fused APU slow limit,
sustained TDP/TjMax, overclockable, EXPO and LN2 flags using ZenSMU
a634ccf's AM5 command table. Rejected or implausible values are unknown.
No PBO enable switch or additional slow-PPT write is invented when the
mobile firmware's protocol/readback is unverified.

## Using the HX controls

1. Select the power mode you want to use, including Custom.
   **Curve Shaper / iGPU** reads the selected curve once on entry and on each
   combo selection. **PBO / DPTC** reads all mapped limits in a single helper
   request. A failed field stays unavailable. Refresh with **Read live**.
   The Experimental interface shows both on one page, **Curve Shaper / PBO**, and reads them one after the other.
2. Edit a target or tick its box. Selected values survive refreshes and page
   switches. Uncheck a row to use the live value again. **Clear selection**
   removes all advanced targets from the editor without writing hardware.
3. **Save** stores the checked targets from both pages in the existing Ryzen
   profile. Enable **Save CPU offsets too** for a mixed profile. A profile with
   only advanced settings never resets the regular CPU offsets. **Load** only
   changes the editor. After loading, visit each selected page or curve for a
   live snapshot before testing. Older CO-only profiles still work.
4. Unlock and use **Test selected for 30 s**. Review the entire group, including
   targets from the other page. **Revert now** restores the attempted writes in
   reverse order. **Keep live setting** alone keeps the current session's changes.
   To authorize replay, tick **Approve for presets in this mode** before Keep.
   This requires verified HX support for every target. Test again after changing
   the set of targets, their values or the power mode. Saving alone grants no
   permission and creates no boot preset.
5. Pick the saved profile in the scene's **CPU curve (Ryzen)** field. Scenes,
   tray and game hooks use the same approval. The helper rechecks the effective
   mode, the live limits and each target before writing. A scene with no power
   selection inherits the current mode. Unknown modes and failed mode switches
   block advanced writes. Ordinary CPU CO remains independent.

### Which settings apply?

| Profile targets | Custom | Other recognised power modes |
| --- | --- | --- |
| CPU CO (all-core or per-core) | Usual CO rules | Usual CO rules |
| Curve Shaper, iGPU CO, TDC, EDC, Fmax, Scalar | Eligible | Eligible |
| Tctl, PPT, STAPM, fast PPT, slow PPT | Read only in Ryzen. Use FW Attributes where supported. | Eligible |

Eligibility still requires a supported processor, firmware, live readback and
valid ranges. The table concerns runtime controls. It does not change next-boot
BIOS settings. In Custom the grey rows retain their saved targets. **Save**
preserves those values for other modes. **Clear selection** removes the whole
advanced selection, including grey rows. The confirmation, trial, approval and
scene apply use only the eligible subset. For example, a profile with TDC and
Tctl tests and applies only TDC in Custom. Changing its Tctl value does not
change the Custom approval. A Balanced approval cannot authorize Custom.
If no advanced targets remain, the scene continues without an advanced write
or an extra approval. Skipping a value sends no reset command. The firmware
may retain an earlier setting until changed or restarted.

Dragon Range FL1 requires driver ID 20 and PM 0x00540108 (0x6BC bytes)
or 0x00540208 (0x8D0 bytes). The fast PPT control has one entry because
PPT and fast PPT share a register. STAPM, fast PPT and slow PPT use
MP1 commands 0x4F, 0x3E and 0x5F with milliwatt payloads. Readback uses
the PM limits at 0x00, 0x08 and 0x10. The helper checks STAPM ≤ slow PPT
≤ fast PPT before a change. APU slow at 0x18 is informational. No time
constant is written without a readable rollback value.

Fire Range uses driver ID 23. Its 0x00621202 capture supports additional
read-only power readings. It keeps the Zen 5 Curve Shaper and PBO routes.
It never receives Dragon Range STAPM or slow PPT commands.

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
settings are retried twice (50 ms and 100 ms delays); if still unreadable,
no rollback write is performed. Legacy trials without a target can only
verify an already-restored baseline. Unverified rollback retains the journal
and boot guard for manual retry or restart. CPU stock CO reset stays available.
There is no atomic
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
| Dragon Range | PBO, MP1-only fast PPT, slow PPT and STAPM, integrated GPU, no Shaper |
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
The CO operation log distinguishes command acknowledgement from verified readback,
shows requested and sampled per-slot offsets before any rollback, and labels
possible firmware clamping as an inference, not a confirmed cause. Unknown or
conflicting readback is never shown as verified. Rollback results remain separate.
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
- Check UI errors and timer behavior on failed or expired Keep. After reboot, only an explicitly
  approved profile in an eligible scene may replay the advanced settings.
