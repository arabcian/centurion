# Centurion — technical notes

Implementation details, design decisions and the full tuning reference. For installation and everyday use see the [README](../README.md).

## Tab reference

- **Power profile (Home tab).** Pick a profile card; it's applied immediately
  through `legion-profile-helper`, no reboot needed.
- **GPU curve (NVIDIA tab).** *Read Curve* first, drag points or set
  Core/Memory offsets, *Apply Offsets*. *Save As…* keeps a named profile;
  ★ *Default* auto-applies one at every boot (needs
  `systemctl enable --now nvcurve-autoload` / `rc-update add nvcurve-autoload default`,
  see *Boot-time services*).
- **CPU curve (Ryzen tab).** Per-core Curve Optimizer offsets, or one offset
  for every core with *Apply All-Core*. *Disable* a slot if your CPU has fewer
  physical cores than SMU slots (common on cut-down/partially-populated CCDs).
- **CPU undervolt (Intel Undervolt tab, Intel CPUs only).** *Read current*,
  tick the values to write, *Apply*. Voltage offsets for core / cache / iGPU /
  iGPU unslice (key `uncore`) / system agent (key `analogio`) (OC mailbox MSR 0x150), IccMax, TCC offset and
  PL1/PL2 (MSR 0x610, mirrored to MCHBAR). A readback mismatch means the BIOS
  locks undervolting (Plundervolt, CVE-2019-11157). *⏻ Apply at boot & resume*
  stores the values for the `centurion-intel-uv` service; offsets are lost on S3,
  so the unit (systemd) / elogind hook (OpenRC) re-applies them after resume.
  Separate AC / battery profiles, BD PROCHOT, cTDP, PL lock, positive offsets
  (opt-in), ThrottleStop.ini import, live throttle/VCore/RAPL monitor.
  Optional daemon (`centurion-intel-uv-daemon` service): switches profile with the
  charger, re-applies after resume and every interval (the EC restores PL1/PL2),
  and runs hwphint EPP switching by load or RAPL power.
  Without the GUI: `sudo centurion-intel-uv read | apply … | reset | monitor | measure |
  probe-fabric | throttlestop FILE | turbo on|off | daemon`.
- **GPU power limits without a firmware range (Firmware Attributes tab).**
  `gpu_nv_ctgp`, `gpu_nv_ppab` and `gpu_nv_cpu_boost` are listed by
  lenovo-wmi-other with min = max = 0, so the kernel rejects sysfs writes. The
  tab writes these three through the Lenovo WMI method (\_SB.GZFD.WMAE) with
  acpi_call and verifies the result through the same method. Which values they
  may take comes from the firmware's own list (LENOVO_DISCRETE_DATA,
  `legion_wmi::allowed_values`) on every model that has one; only listed values
  are written. Without the list, Dynamic Boost is 1–25 W and the cTGP ceiling is
  the GPU's vBIOS maximum minus 25 W. With it, the highest listed Dynamic Boost
  is subtracted instead. On a model whose ACPI tables were not read, the list
  also opens the write, unless CAPDATA00 or LENOVO_CAPABILITY_DATA_01 marks the
  limit as not writable. A 16IRX8 with an unread BIOS stays read-only.
  On the 16AFR10H with a mapped BIOS (`machine::verified_firmware`) the list
  only gives the maximum: its method takes every watt, from 5 W for cTGP and
  0 W for Dynamic Boost (off; the kernel may then drop the attribute, WMAE still
  reads and writes it). Everywhere else 0 is refused.
  If WMAE returns zero or its original value is unavailable, the affected
  row shows the reason and can be checked again with **Rescan**. Writes
  require a usable live value for rollback. The reported default and NVIDIA's
  aggregate power limit cannot establish a per-knob rollback value.
- **System tuning (Optimizations tab).** Pick a built-in preset (top dropdown),
  *Load*, review the checked rows, *Apply checked*. ★ *Use for games* wires it
  into Lutris/Steam (see the Game launch sub-tab for the exact hooks); ⏻ *Apply
  at boot* stores it as the boot preset (needs enabling the `centurion-tune` service,
  see *Boot-time services*). *Restore originals* always available at the top of the tab.
  **Every row's tooltip explains what it does, when to change it, and what
  numbers to enter for common scenarios — hover before asking "what do I put
  here?"**; the section further down also walks through several tuning goals
  end to end.

## Boot-time services

Both nvcurve-autoload (★ Default GPU profile) and centurion-tune (⏻ Optimizations
boot preset) are installed for either init system; enable only the one your
distro actually runs:

    # systemd
    systemctl enable --now nvcurve-autoload.service
    systemctl enable --now centurion-tune.service
    systemctl enable centurion-intel-uv.service           # Intel only

    # OpenRC
    rc-update add nvcurve-autoload default
    rc-update add centurion-tune boot
    rc-update add centurion-intel-uv boot                 # Intel only

Neither does anything until you've actually set a ★ default profile / ⏻ boot
preset from the GUI — enabling the service early is harmless.

## Installed files and permissions

    /usr/bin/centurion                    GUI + tray
    /usr/bin/nvcurve                                 nvcurve CLI
    /usr/bin/centurion-gamemode                            Lutris/Steam game-mode hook (user, no setuid)
    /usr/bin/centurion-intel-uv                            standalone Intel undervolt CLI (root)
    /usr/bin/centurion-autotune                            proposals, audit and reports
    /usr/bin/centurion-calibrate                           measurements and preset verification (root to measure)
    /usr/bin/centurion-netguard                            network guard daemon and lookups
    /usr/bin/centurion-display                             display mode, brightness and audio (user)
    /usr/bin/centurion-export                              sensor values for Prometheus or MQTT (user)
    /usr/bin/centurion-cooltest                            cooling test (user)
    /usr/bin/centurion-cpustress  centurion-gpustress      CPU and GPU stability tests (user)
    /usr/bin/centurion-safe-mode                           everything back to safe values
    /usr/bin/centurion-purge                               deletes stored data, chosen by tool or kind
    /usr/bin/centurion-collect                             hardware report; runs collect/lpm-collect.sh below
    /usr/libexec/centurion/
        legion-profile-helper  fwattr-helper  ryzen-co-helper
        tune-helper  intel-uv-helper  legion-gpu-helper
        legion-firmware-helper  lighting-helper  amdgpu-helper  legion-ec-sensors  health-reader
        netguard-helper  backup-helper  sysadmin-helper  sysadmin-config-helper
        tune-profile-helper  tune-admin-helper
        nvcurve-sensors  collect/{lpm-collect.sh,centurion-monitor.py}
        centurion-boot-guard                                          (root:root 0755)
        nvcurve-root-helper                                     (root:root 0700)
    /usr/share/polkit-1/actions/com.centurion.policy
    /etc/polkit-1/rules.d/49-centurion.rules
    /etc/xdg/autostart/centurion.desktop  starts in the tray on login
    /etc/init.d/nvcurve-autoload                     OpenRC (GPU profile)
    /etc/init.d/centurion-tune                             OpenRC (tuning boot preset, runlevel boot)
    /etc/init.d/centurion-calibrate-boot                   OpenRC (calibration scheduled for the next boot; idle otherwise)
    /usr/lib/systemd/system/nvcurve-autoload.service systemd (GPU profile)
    /usr/lib/systemd/system/centurion-tune.service         systemd (tuning boot preset)
    /usr/lib/systemd/system/centurion-calibrate-boot.service systemd (calibration scheduled for the next boot)

Authorization (polkit): a `wheel` or `sudo` member at the machine (local,
active session) runs the helpers without a password. Everyone else (SSH, other
seats) is always asked for the administrator password. There is no longer a
graduated "security level" — the single tier is the password-free grant for a
local admin. `legion-firmware-helper` is the exception on top of that: it writes settings that persist in
firmware and can keep the laptop from booting — BIOS memory timings
(AodSetupRpl, including restoring a backup), BIOS CPU overclocking (PBO scalar,
boost override, all-core CO), the GPU MUX mode, and the forced "iGPU only"
override. Its action `com.centurion.firmware.write` asks for the
administrator password on every use (no caching, no silent grant), so no
program running as the user can change these unnoticed. The other helpers
refuse these operations.

Unchanged data locations: `/etc/nvcurve/{config.json,profiles/}` (GPU),
`~/.config/ryzen-curve-optimizer/profiles/` (CPU). New: `~/.config/centurion/
{tune-presets/,tune.json}` (tuning presets, ★ game preset),
`/etc/centurion/tune-boot.json` (root-owned boot preset),
`/run/centurion/tune/state.json` (saved originals; tmpfs).
Calibration and its records: `/var/lib/centurion/{signature.json,exposure.json,calibrate-on-boot.json,calibrate-resume.json,calibrate-inflight.json}`,
`/run/centurion/{calibrating.json,calibrate-status.json,co-state.json}`; while
`calibrating.json` names a live process, the hardware helpers (profile, firmware attributes,
GPU WMI, Curve Optimizer, Intel undervolt) refuse writes from anyone but that calibration and
the scene engine defers automatic switches (docs/AUTOTUNE.md, *Measurement conditions*).
Health → Advanced → Misc (`testing` in code): `/var/lib/centurion/testing-changes.json` (root-owned, 0644) holds the first
original and the last written value of every setting changed there. It is written before the hardware, so after
a hang it names what was being tried. A live PCIe or NVMe change is a 15-second trial: a detached root process
(`sysadmin-config-helper --testing-trial-worker`, refused through pkexec) puts the previous value back unless
`tune-helper {"op":"testing_keep"}` arrives. A reboot resets the settings and empties the journal. Presets of kept changes are in
`/etc/centurion/testing-presets.json` (`testing_presets.rs`; `tune-helper testing_preset_save | _apply | _delete`, `tune-admin-helper
testing_preset_boot`): requests carry a name only, the values come from the journal. `centurion-tune` loads the chosen one after
`tune-boot.json` and writes the outcome to `/var/lib/centurion/testing-preset-boot.json`. Every setting is matched by hardware IDs (drives by
model and serial number), not by address alone. `testing_write` takes `"trial_s"` (15 to 180) for the automatic A-B-B-A
experiment (`gui/src/testingexperiment.cpp`), which measures B during such a trial and ends it with `testing_revert`. Its latency part is
`health-reader {"op":"disk_latency"}` (`testing_latency.rs`): `O_DIRECT` reads of random 4 KiB blocks after idle gaps, times only.
A manual capture A or B reads the battery every 0.5 s and counts only values that differ from the one before, without the first
new one (`newReadings` in `gui/src/testingmodel.cpp`); it ends after 12 s with five of them, or after 45 s.
Finished experiments are saved in `~/.local/share/centurion/testing-experiments.json` (owner-only, newest 200; delete the file to
start over). Repeats are matched by setting, PCI address and vendor:device, both values and profile. The NVMe load
test is `health-reader {"op":"nvme_load"}` (`testing_nvme_load.rs`): eight readers of random 1 MiB `O_DIRECT` blocks, SMART once a
second, at most 180 s, ended by stdin EOF or the drive's warning temperature (80 °C if it reports none). The power limit
observation (`gui/src/limitwatch.cpp`) reads the firmware's limits every 5 s (2 s in the one-minute run) and, when `ryzen_smu` is loaded, the PM table's
through `ryzen-co-helper {"op":"monitor_stream"}`. A change counts once a second reading confirms it; the driver's limit
needs 2 W, because Dynamic Boost moves it. `LimitSampler` adds scene, CPU policy, measured power and battery to each sample, and NVML only when
asked and while the GPU is awake. `health-reader {"op":"limit_sources"}` reads each firmware limit from sysfs and, where supported, WMAE at both
ends (no closing read behind the PIN lock). Battery loss uses the same rules as Battery Use (`gui/src/acdrain.h`). The WMI Events
capture adds `health-reader {"op":"hotkeys"}` (`testing_hotkeys.rs`): key presses and switch changes of input devices without letters,
digits, keypad or pointer axes, until stdin EOF, at most 30 s. The sleep test
is `sysadmin-helper {"op":"sleep_cycles"}` (`testing_sleep.rs`), which asks for the password: it arms the RTC alarm 45 s ahead, pushes it
until the machine is asleep, suspends through logind and compares devices and settings with those before the first sleep; stdin EOF ends
it after the current cycle. `testing_revert` and `testing_restore` (one setting or all) also take
their values from that file only. None of the three asks for a password; all need the unlock PIN. A value changed
by something else is never overwritten. A restart resets everything.

## Supported machines

Hardware-safety rules taken from LenovoLegionToolkit (behaviour only, no code):

- China-market names without "Legion" in DMI (Y9000*, R9000*, Y7000*, R7000*,
  GeekPro G5000*) are accepted, in the GUI and in every helper.
- Firmware quirks are keyed on the BIOS prefix (`SMCN19WW` → `SMCN`):
  J2CN boards go Quiet → Balanced → Performance instead of straight to
  Performance; K1CN boards step through another mode when leaving Custom.
  Done in legion-profile-helper, so Home, tray, scenes and centurion-gamemode all
  get it; the reply's `via` names the intermediate mode.
- The Spectrum keyboard is only talked to on a 048D hidraw interface whose HID
  descriptor declares a 960-byte feature report and that answers the
  compatibility query (LLT 2.34 dropped its product-id filter for newer models;
  the known C1xx / C6xx / C9xx families are still tried first, the LampArray
  device last); the 4-zone keyboard only on a 048D:C9xx interface declaring a
  33-byte feature report. Any other interface of the same device gets no ioctl
  at all.
- Custom mode is not offered (GUI) and refused (helper) on first-generation
  boards before the BIOS that fixed it: G9CN < 24, GKCN < 46, H1CN < 39,
  HACN < 31, HHCN < 20.
- IdeaPad Gaming: the EC's Fn-lock bit means "F1–F12 primary", so the Fn lock
  switch is shown inverted there.
- Keyboard RGB owned by the firmware: Legion 7 Gen 6, and GKCN boards before
  BIOS 54, accept lighting commands and ignore them. *Device info…* says so
  (`lighting_note`); nothing is blocked.
- `machine.rs` carries the machine-type → series table and the generation rule
  ("16AFR10H" → 10); they select quirks only, never an address.
- Model tables last compared with LenovoLegionToolkit **2.34.0**
  (`tests/test_llt_model_sync_static.py` pins that state): machine types 83Q6,
  83VK (Legion 5) and 83V9 (Legion 7), the known-model prefixes 15ASH and 14IAP,
  and the extra system fan 0x04030005 came with it.
- Everything else stays capability-based: each control appears only where
  its sysfs node / WMI method answers (see the tabs' `present()` checks).

Checked by the GUI at start (`sysinfo::supportedMachine`) and by every Rust
helper in `centurion_helpers::init()` (`crates/centurion-helpers/src/machine.rs`), plus
`centurion-gamemode` and `centurion-intel-uv`: `/sys/class/dmi/id/sys_vendor` must be
`LENOVO` and `product_version` or `product_family` must contain the word
*Legion*, *LOQ* or *IdeaPad Gaming* (whole words, case-insensitive — e.g.
"Legion Pro 7 16AFR10H", "LOQ 15IRH8", "IdeaPad Gaming 3 15ACH6"), or the machine
type or name must be in a table: the gaming types in `machine.rs`, or the ThinkBook,
Yoga, Slim and IdeaPad models in `additional_lenovo_models.inc`. A machine whose type
and name contradict each other gets the inventory only. Being recognised is not a
promise that a control works there.
Elsewhere helpers answer `{"ok": false, "unsupported": true, ...}` and exit 1;
`centurion-gamemode RUN` / `WRAP` still start the game, just without tuning, so a
stale Lutris hook never blocks a launch. The standalone `nvcurve` CLI is not
restricted (it is a generic NVIDIA tool); its root helper is only reached
through the GUI and `nvcurve-autoload`.

## Tray & app behaviour

- Starts hidden in the tray; `--window` opens the window. Closing hides to the
  tray, Quit exits. No tray after ~6 s → the window is shown instead.
- A second launch never starts a second copy: it asks the running one to show
  its window (per-user QLocalServer, user-only socket permissions).
- Tray menu: Power Profile, CPU Curve (Ryzen), GPU Curve (NVIDIA) with saved
  profiles, reset entries and a 2.5 s cooldown, rebuilt on every open.
- The icon is drawn at runtime (same glyph as before); an SVG is installed for menus.

## Scenes

A scene is one name for the whole machine: power profile, firmware limits,
CPU curve (Ryzen CO or Intel undervolt), NVIDIA curve, Optimizations preset,
keyboard lighting (profile and brightness) and an optional command. It does not copy those settings — it names the
profiles the other tabs already save, so editing a profile updates every
scene that uses it. Each component can be left *Unchanged*.

Scenes are applied in dependency order through the same root helpers as the
tabs (power profile first, because firmware limits are only accepted in
Custom). A failing component is reported and the rest still run. Applying
never opens a dialog: results show in the Scenes tab, or as a tray
notification when the window is hidden.

- **CPU power limits are written in firmware order.** The EC keeps
  SPL (PL1) ≤ SPPT (PL2) ≤ FPPT (PL3) and silently drops a write that breaks
  it (lenovo-wmi-other ignores the WMI return code, so sysfs says "ok").
  `fwattr-helper` (and the WMAE fallback in `legion-gpu-helper`) therefore
  writes raises top-down (FPPT → SPPT → SPL), then lowers bottom-up, and the
  cross-loading limit `ppt_cpu_cl` last; every value is read back after a
  short settle, values that did not stick are written once more, and anything
  still different is reported as "firmware kept X (asked Y)". Before this the
  batch went alphabetically (`ppt_cpu_cl`, `ppt_pl1_spl`, …).

- **Optimizations presets are switched, not stacked.** A scene's preset is
  applied with `replace`: every knob the new preset does not set goes back to
  its original value, so nothing from the previous scene lingers.
  *Restore originals* puts everything back. While a game session holds game
  mode (`centurion-gamemode PRE`), scenes leave the tuning alone.
- **Firmware limits** are captured from the current firmware-attribute values
  (*Capture current*). The WMI-only GPU values (cTGP, Dynamic Boost) are
  included once the Firmware Attributes tab has read them this session.
- **Automatic switching** applies the chosen scene when the charger is
  plugged in or pulled (debounced) and once at login. A charger that stays
  connected counts as AC even when the battery dips under full load.
- **Run command** executes as the user, without a shell — for things this
  app does not manage (display refresh rate, audio profile…).
- **GPU curve profile 20 s after the scene.** A scene's NVIDIA curve
  *profile* is not written among its steps. It is applied 20 s after the
  scene has finished, in the background (GUI: `SceneEngine::GPU_DEFER_MS`,
  centurion-gamemode: a detached `GPU-DEFERRED` copy, logged to
  `$XDG_STATE_HOME/centurion/gpu-deferred.log`), so a game launch is not held
  back. Until then the previous curve stays. `gpu_pending` in `scene.json`
  names the one deferred apply still wanted: any scene applied meanwhile, by
  either side, cancels it; only a thermal step keeps it waiting. *Reset to
  stock* is still immediate. A runtime-suspended GPU is not woken: both sides
  look at its sysfs state every 5 s and apply the curve once it is awake,
  however long that takes. Until then the scene is complete with the curve
  pending (in the GUI a *Reset to stock* too), and the wait does not hold back
  thermal control and rules. The GUI takes its own waiting curve up again after
  a restart. An automatic scene's curve does not interrupt a game that woke the
  GPU: it follows when the game is over.

- **Game start** (Optimizations → Game launch → *System at game start*): pick
  a scene and the first game started through `centurion-gamemode PRE` / `WRAP`
  switches to it; the last `POST` returns to the scene that was active before
  (or to the AC / battery scene when automatic switching is on). The
  *Undervolt CPU / GPU* boxes decide whether the scene's curves are applied —
  unticked, the scene loads without touching them. The scene's Optimizations
  part is skipped while playing: the ★ game preset owns tuning. Automatic
  AC / battery switching waits until the last game has exited.
  `centurion-gamemode SCENE <name>` applies a scene from a script.
  Helper timeouts: only a pkexec still waiting for polkit is cancelled (after
  60 s). An authorized helper runs as root and cannot be cancelled, so it is
  waited for (up to 180 s) instead of being reported as failed — before, a
  slow game-preset apply made PRE leave the game scene while the helper went
  on and opened the game session, and the game ran on the pre-game scene.
  RUN waits for a live PRE (start lock) up to 10 min.

Files: `~/.config/centurion/scenes/<name>.json` and
`~/.config/centurion/scenes.json` (automatic switching); the
active scene is shared with centurion-gamemode in
`$XDG_RUNTIME_DIR/centurion/scene.json`. The tray
has a *Scene* menu with every scene and the auto-switch toggle.

## AMD GPU tuning (AMD GPU tab)

Shown when an `amdgpu` card exists (a discrete Radeon, or the CPU's integrated
graphics in Hybrid mode). The form is generated from what the driver reports
for the selected card, so each generation only gets the controls it has:

| `pp_od_clk_voltage` shape | Generations | Controls |
|---|---|---|
| per-state `OD_SCLK`/`OD_MCLK` with mV, range `VDDC` | Polaris, Vega 10 | clock + voltage of every state |
| `OD_VDDC_CURVE` | Vega 20, RDNA1 | min/max GPU clock, max memory clock, 3-point V/F curve |
| `OD_SCLK` 0/1, optional `OD_VDDGFX_OFFSET` | RDNA2, RDNA3, APUs | GPU/memory clock window, voltage offset |
| `OD_SCLK_OFFSET` | RDNA4 | GPU clock offset, memory clock, voltage offset |

Plus performance level, power profile (`pp_power_profile_mode`, CUSTOM not
offered), power limit (hwmon `power1_cap`) and the PMFW fan settings of RDNA3+
(`gpu_od/fan_ctrl/*`: zero-RPM, minimum speed, target temperature, acoustic
limits, 5-point curve).

- **Overdrive** needs bit `0x4000` in `amdgpu.ppfeaturemask`. Without it the tab
  shows the exact parameter (current mask | 0x4000) and Optimizations → Boot
  options lists it; nothing edits the bootloader.
- **amdgpu-helper** takes the complete wanted state of one card, re-reads every
  range from sysfs, rejects the whole request if anything is out of range, and
  only then writes: level `manual` → OD `r`, edits, `c` → power cap → fan
  (value + `c`) → profile → wanted level. A failed OD write restores the stock
  table before reporting. Extra limits on top of the driver's: clocks ≤ 4000
  MHz, voltages ≤ 1300 mV, voltage offset ≤ 0 (undervolt only). A value equal
  to what the driver currently reports is always accepted (some firmware ships
  stock points outside its own OD_RANGE).
- **Trial apply.** Every Apply runs as a trial: unless *Keep* is pressed within
  20 s, the previous settings are written back. *Undervolt step* lowers the
  voltage offset by 10 mV per trial — step until the game or stress test
  crashes, keep the last step that held. Nothing is applied at boot, so a hang
  is undone by a reboot.
- **Stock reference** (for the presets) and the last kept summary live in
  `~/.config/centurion/amdgpu-state.ini`; profiles in
  `~/.config/centurion/amdgpu/*.json` (with the card's PCI id).
- `CENTURION_AMDGPU_DRM=<dir>` points the tab at a fake `/sys/class/drm` tree (dev aid).

## nvcurve: sensors, PowerMizer, full reset

- **Temperatures NVML doesn't give on GeForce** (`nvcurve sensors`, NVIDIA tab):
  hotspot = NvAPI thermal channel 9 up to Ada, the aggregated hotspot register
  `0x00AD0AA0` on Blackwell; VRAM = channel 15 (GDDR6/6X) or, on Blackwell
  (GDDR7), the hottest per-partition register sensor with channel 10 as
  fallback. `--raw` lists every readable channel.
- **Throttle reasons** (NVML clock event reasons) in `sensors` and the tab's
  *Limit* field.
- **PowerMizer** (driver ≥ 580): `nvcurve powermizer status|set`, tab combo.
- **`nvcurve reset-all`** / *Reset All*: curve offsets on every point, NVML core
  and memory offsets in **every** P-state, core/VRAM clock locks, power limit,
  PowerMizer → Auto.
- **NVML ClockOffset fix**: `nvmlClockOffset_v1_t` is 24 bytes (offset + min +
  max); the old 16-byte struct was always rejected on version mismatch, so the
  per-P-state API never ran. Core offsets now use it; memory offsets still go
  through the per-domain call first (the ×2 raw scaling was measured on that
  path) — `CENTURION_NVML_MEM_NEW_API=1` tries the new API first. That call
  sets **every** P-state on some drivers (RTX 5080 Laptop GPU, 621.73) and only P0 on
  others; afterwards any other P-state that holds something else goes to 0.
- **VRAM offset unit**: Centurion counts MHz of memory clock, NVML the transfer
  rate (twice that). +1500 in Centurion is +3000 in NVML and in `nvidia-settings`.
- **`reset_gpu_curve` origins** (root helper): none (the guard after a driver fault) = curve, core cap
  and VRAM offset, after a running trial was ended at stock with every limit it had set; `scene` = the same,
  refused during a trial; `trial` = ends the trial with that ID and puts the previous settings back.
- **End of a GPU trial** (`trial.rs`): a failed driver call is tried again. If the previous settings still
  cannot be put back, the GPU goes to stock; if that fails too the journal stays `restoring`, other GPU writes
  are refused, and the worker and the next write try again. An apply that failed ends the same way: `restored`,
  `stock` or `restoring`. `unknown` means that something else changed the GPU.
- **Simulated card** (`crates/nvcurve/src/sim.rs`, tests only): NvAPI and NVML entry
  points of a fake GPU behind the real apply / reset / rollback code. `sim_tests.rs`
  fails every single driver call of every switch, on drivers that behave differently.
  After changing any of that code, run the long version too (about a minute):
  `cargo test --release -p nvcurve --lib any_driver -- --ignored`.
- **V/F point classification** from the driver's per-point records in the
  GetClockBoostMask buffer (`type`, `bVoltageBased`); the old flags heuristic
  is the fallback. `nvcurve read` prints which one was used.
- **0 MHz floor**: negative offsets that would take a point to ≤ 0 MHz are raised
  to the point's floor (base frequency from the V3 status when the driver has
  it); read-back verification accepts exactly that adjustment.

## Firmware interfaces and how each address was checked

Everything Centurion sends to Lenovo firmware, with the independent sources each
number was compared against: **LLT** = LenovoLegionToolkit, **K** = the
kernel's `Documentation/wmi/devices/lenovo-wmi-{gamezone,other}.rst` and
`drivers/platform/x86/lenovo/`, **LLL** = LenovoLegionLinux `legion-laptop.c`,
**HW** = decompiled DSDT + live test on the 16AFR10H (SMCN19/20WW).

| Interface | What Centurion uses | Checked against |
|---|---|---|
| GameZone `887B54E3-…` (WMAA) | 40/41/42 GSync (MUX), 49/50/51 Over Drive, 56 BIOS OC mode, 63/64/65 iGPU mode | K, LLL, HW |
| | 21/23/22 Super-key lock, 24/26/25 touchpad lock (IsSupport / Get / Set; 1 = disabled) | K, LLL, LLT (semantics) |
| | 43 SmartFan version, 55 thermal mode, 62 IsACFitForOC, 47 GetPowerChargeMode — read-only | K, LLL, LLT |
| | 60 GetCpuFrequency (NVS `CMSP` in both 16-bit halves; 5450 = SMBIOS Max Speed on the 9955HX3D): stock Fmax for the PBO trial window — read-only, verified firmware only | HW |
| Other method `DC2A8805-…` (WMAE) | 17 GetFeatureValue / 18 SetFeatureValue, `{u32 id, u32 value}` | K, LLL, HW |
| | ids: 0x0101–0x0104 CPU limits, 0x0201/0x0202/0x020B GPU, 0x04020000 fan full speed, 0x0301000{1,2} instant boot, 0x00100000 Fn+Q custom, 0x05050000 GPU temp | LLT, K, LLL, HW |
| | 0x00030000 flip to start, 0x001A0000 Over Drive, 0x0403000{1,2,4,5} fan RPM (5 = second system fan, read-only) — only when the capability list marks them valid | LLT, LLL |
| | 0x06040000 power-button light sync with the keyboard, values 0 / 2 (not 0 / 1), read back after the write — only when listed readable and writable | LLT only |
| | 0x001E0200 / 0x001E0300 power sub-level of Balanced / Performance, 0 = normal, 1–5 = another CPU power table; written only while GameZone 0x37 reports that profile, read back — verified firmware only, no hardware test yet | HW (DSDT only) |
| | 0x01080200 CPU overclocking switch, set 1 / 0, get 0x11 on / 0x10 off / 0 without the full-power adapter; administrator password — verified firmware only, no hardware test yet | HW (DSDT only) |
| Lighting method `8C5B9127-…` (WMAF) | 1 get(id) → `{state, level}`, 2 set `{id, state, level}`: id 0 white backlight level 1–3, id 3 lid logo 1 = on / 2 = off; read back, a light that ignores the write is not offered again — verified firmware only, no hardware test yet | HW (DSDT only), LLT / LLL (ids) |
| Capability data 00 `362A3AFE-…` | `{u32 id, u32 flags, u32 default}`; flags bit0 valid, bit1 get, bit2 set | K |
| Fan method `92549549-…` (WMAB) | 5 Fan_Get_Table, 6 Fan_Set_Table (`FSTM, FSID, FSTL, 10×u16`); 82WK on a KWCN BIOS: LLT's exact buffers (LLT, LLL; not HW) | LLL, LLT, HW |
| Fan table data `87FB2A6D-…` (WQA3, 15 instances) | Custom-mode (0xFF) rows `{mode, fan, 10, rpm[10], sensor, 10, temp[10]}` scanned from the DSDT; the firmware picks a set at run time (16AFR10H: NVS `GPTY` 7 / 9 / other, level-9 RPM 4000 / 4400 on fan 1, 4200 / 4500 on fan 2), so each instance is read live and the DSDT row with the served RPMs is shown (temperatures from that row: acpi_call cuts the reply near byte 42). Flagged expensive, like WQA6, WQA9 (capability data 00) and WQAD (battery info): an expensive block is queried only when no loaded ACPI table names its `WC<id>` enable method, as the kernel's `wmi.c` does (the 16AFR10H tables name none) | HW |
| | 1 Fan_Get_FullSpeed, 2 Fan_Set_FullSpeed — fallback where 0x04020000 is not listed | LLL, LLT |
| VPC2004 (`ideapad_laptop`) | sysfs `fn_lock`, `usb_charging`, `camera_power`, `charge_types`, LED `platform::kbd_backlight` | K |
| | HALS bit 15 / SALS 0x13, 0x12: USB charging on battery (bits 6/7 as in K) | LLT only |
| UEFI `FBSWIF-d743491e-…` | 4 data bytes, byte 0 = flip to start; attributes and other bytes preserved | LLT, LLL |
| UEFI `LBLDESP-871455d0-…` | 10 bytes: u8 enabled, u32 width, u32 height, u8 format mask (1 JPEG, 8 GIF, 0x10 BMP, 0x20 PNG) | LLT, HW (read) |
| UEFI `LBLDVC-871455d1-…` | 40 bytes: u32 version, 32-byte digest, 4 pad; ≥ 0x00020003 SHA-256 of the logo file, older CRC-32 of its first 512 bytes | LLT, HW (read) |
| CPU method (WMAC 0x0E), WQA6 | BIOS CPU OC tunes 0x414D4401–03 | LLT (ids), HW |
| Device information, read-only, verified firmware only | NVS `\OCRT` (BIOS restored its OC values after a boot that did not complete; read directly, because GameZone 54 IsRestoreOCValue clears it); `EC0.ACTY` adapter class 0–3 (+ raw `APTS`, `PDTT`); WMI `B642801B-…` (WQAB) fan ids with max / min RPM (also returned by `fan_table` get/set: the fan curve editor shows each fan's range in its column header and marks an RPM outside it); WMAE 0x13 id `0x08010002` modes 0x30 / 0x50 / 0x60 / 0x62 / 0x3E battery counters, shown raw under their DSDT names (units undocumented) | HW (DSDT only) |
| ACPI FPDT (`/sys/firmware/acpi/fpdt/boot`) | firmware time to the OS loader's start and the loader's time to ExitBootServices, stored with the running boot's `exposure.json` entry (`fpdt`) and shown in Boot history | kernel `acpi_fpdt.c` |
| Spectrum HID | 960-byte feature report id 7 | LLT, HW |
| 4-zone HID | 33-byte feature report `CC 16 effect speed brightness 4×RGB 00 ltr rtl` | LLT |

Notes:

- The fan table is written with `FSTL = 0` (as LLL does); LLT writes 10. LLL's
  DSDT notes say the firmware ignores the field; the HW-verified form is kept. The exception is the 82WK on a KWCN BIOS, which gets LLT's
  form (`FSTL = 10`, 64 bytes; get with `{1, 1}`) and LLT's two read-backs, 100 ms apart. LLL
  measured the same method on an 82WK with KWCN54WW: the DSDT copies the ten levels to EC RAM
  F9F0..F9F9 and ignores the header; level 9 gave 4400 / 4600 RPM, level 10 gave 5400 / 5400 RPM.
- LLL numbers the Custom rows of the fan table data 0x100 on some firmware (KWCN among them), LLT
  0xFF: the 0x100 rows are used only when the DSDT has no 0xFF row.
- Rows marked "LLT only" have a single source: USB charging on battery is
  therefore read back after every write, and a firmware that accepts the
  command without changing the bit is remembered (per machine + BIOS) and the
  switch is not offered again.
- Deliberately **not** implemented because the references disagree or the
  address could not be confirmed: port lights through
  `LENOVO_LIGHTING_METHOD` and the lid logo outside the verified firmware (LLT
  writes state 0 for "off", LLL writes 2; the SMCN19WW DSDT stores 2 for both), the
  power-button light's brightness through the same method (lighting id 4; only its
  WMAE sync switch is offered),
  battery night charge (Windows driver IOCTL only), first-generation Custom
  mode limits (`LENOVO_CPU_METHOD` / `LENOVO_GPU_METHOD` buffer layouts),
  the pre-capability "feature flags" methods, GameZone AI sub-mode.
- On the 16AFR10H nothing verified earlier changes path: the WMAE full-speed
  switch is pinned for the SMCN BIOS family, Over Drive still asks GameZone
  first, and the three old WMAE switches keep their old rule.

## Keyboard lighting (Lighting tab)

Laptops with the "Spectrum" per-key RGB keyboard (ITE 8258 controller, USB
`048d:c1xx` on Gen10 such as the Legion Pro 7 16AFR10H / 16IAX10H, `c9xx` on
Gen7–9 and Legion 9, `c6xx` on LOQ Gen10 / Legion 5 Gen11) get the Lighting tab
described here. Machines with the older 4-zone RGB keyboard (`048d:c9xx`,
33-byte report) get a small Lighting tab instead (`zone4tab.cpp`: effect,
speed, brightness, four colours; write-only controller, last applied values
kept in `~/.config/centurion/zone4.ini`; helper ops `z4_probe` /
`z4_set`). Without either controller no Lighting tab is created; a white
backlight is a level selector on Home (the kernel's `platform::kbd_backlight`).

- **Profiles.** The controller stores six lighting profiles itself (shared
  with Windows / Legion Space, kept across reboots). Choosing a profile
  activates it and loads its effect list into the editor.
- **Editor.** The keyboard is drawn from the controller's own key map (keys,
  18 rear + 10 front/side accent lights, lid logo). Select lights by click /
  drag (Ctrl/Shift adds), then *Paint selection* (a static colour), *Turn off
  selection*, or build effects (static, colour change / pulse / wave, smooth,
  rain, ripple, type lighting, rainbow wave / spiral) with speed, direction and
  colours. A light belongs to one effect at a time.
- **Apply** writes the profile into the controller. The whole profile must
  fit one 960-byte report (shown under the editor): about 36 distinct colours
  when every light is used. Writes land in the controller's non-volatile
  store — apply when done, not in a loop.
- **Brightness (0–9) and the lid logo** apply immediately. The tray has
  *Keyboard Lighting → Built-in effects* (profile, brightness, lights off) and scenes can set a
  profile and brightness.
- **Not available:** Audio bounce/ripple and Aurora (screen) sync need host
  processing that exists only in Windows; profiles containing them are shown
  and kept, not edited. Host-driven per-frame colour (LLT's Aurora protocol)
  is ignored by the Gen10 firmware.
- **Live LampArray effects.** The Lighting tab and tray offer audio spectrum, bass bloom, screen sync,
  screen edge glow and spiral rainbow. Centurion renders them using
  the detected lamp positions and restores the hardware effect on Off.
- **Access.** The Lighting tab and tray share a session lock. Unlocking runs the lighting helper's
  `authorize` request through pkexec before either set of controls can change the lighting. A saved
  live effect is the exception: at launch its stream alone is authorized through pkexec
  (`stream --layout`, no `--wait-start` handshake, since there is no session to bind it to) and
  lighting stays locked; if pkexec refuses it, the effect waits for the unlock.
  Read-only requests can run as the user. Writes and live streams require pkexec (polkit action
  `com.centurion.lighting.write`). The GUI waits for the helper to start under pkexec, then
  sends the request or starts the stream only if the original lighting session is still open.
  The streaming helper opens the LampArray device, drops administrator credentials, and
  confirms the change before processing frames. An established user stream can continue when
  the lighting session locks. Closing its stdin drops queued frames and restores the stored effect.
  The standalone game-mode program delegates RGB steps to the running app over the session bus.
  An older install's `70-centurion-lighting.rules` is removed by the installer.
- Protocol: `crates/centurion-spectrum` (feature reports, report id 7, from
  LenovoLegionToolkit; key legends after legion-spectrum-control, MIT).

## Boot guard

`centurion-boot-guard` (pulled in by every preset service: `centurion-tune`,
`nvcurve-autoload`, `centurion-intel-uv`, `centurion-intel-uv-daemon`, and the elogind
resume hook) keeps an unstable preset from crash-looping the machine. Each
boot is *armed* until it has run for 3 minutes or shuts down cleanly. A boot
that ends while armed (panic, hang, forced power-off) trips the guard: the
preset services are skipped — not failed — on every following boot until you
press *Resume boot presets* on Home (or run `centurion-boot-guard reset` as root).
The automatic login scene has the same protection at user level.
State: `/var/lib/centurion/boot-guard.json`
(`centurion-boot-guard status`).

## GPU mode (Home → Device)

Switches the MUX through the firmware's own GameZone WMI call
(`\_SB.GZFD.WMAA` 0x29 / 0x2A — the SMI Legion Space uses); the change takes
effect at the next boot. *Hybrid*: the AMD iGPU drives the panel and the
NVIDIA GPU can power off; *dGPU only*: the panel is wired to NVIDIA. Hybrid
is refused when the running kernel has no `amdgpu` (the panel would stay
black) unless you confirm a second warning; the BIOS setup (F2) has the same
switch as a way back. Needs `acpi_call`.

## Boot logo (Home → Hardware → Boot logo…)

Replaces the Lenovo logo shown at power-on (the firmware's "Logo DIY"). Shown only when the
UEFI variable `LBLDESP` exists. Status comes from `health-reader {"op":"boot_logo"}` (read-only);
writing goes through `legion-firmware-helper` (`boot_logo_set` / `boot_logo_reset`, password
every time). Code: `crates/centurion-helpers/src/bootlogo.rs`, `gui/src/bootlogodialog.*`.

- The GUI re-encodes every picture: scaled to fit the firmware's resolution (2560×1600 on the
  16AFR10H), centred on black, baseline JPEG, quality lowered until it is ≤ 4 MiB. The bytes
  travel hex-encoded in the request, so the root helper never opens a user-chosen path.
- The helper accepts only a complete baseline JPEG (SOF0, 8-bit, 1 or 3 components) at exactly
  the size `LBLDESP` lists — the firmware's image parsers are a known attack surface (LogoFAIL,
  CVE-2023-40238). It finds the ESP as the read-write vfat mount udev tags with the ESP
  partition type (without udev data: the only vfat mount with an `EFI` directory).
- Set: previous files in `EFI/Lenovo/Logo` are kept in memory and removed, the picture is
  written as `mylogo_<w>x<h>.jpg` (fsync), then `LBLDVC` gets the digest (version kept), then
  `LBLDESP` byte 0 = 1. Each variable write is read back; a failed step restores what the
  earlier steps changed, including the previous picture, and reports `state`.
- Reset: `LBLDESP` byte 0 = 0 first (the firmware then ignores the rest), digest zeroed with the
  version kept (LLT writes 0x00020003 here; on the 16AFR10H the result is the same), files removed.
- Neither variable is ever created. Checked in a private mount namespace with the 16AFR10H's
  variable contents on tmpfs and an ext4 stand-in for the ESP (the test kernel had no vfat):
  set, wrong size refused, enable-step failure → original state and previous picture restored,
  reset → factory bytes. **Not yet tried on the laptop** (whether the firmware shows the picture).

## Boot options (Optimizations → Boot options)

Read-only advisor for kernel command-line and NVIDIA module options: shows
what is already in effect, explains each, and builds a copyable command-line
addition and `/etc/modprobe.d/nvidia-centurion.conf`. It never edits the
bootloader.

## Export / import (Scenes tab)

One JSON file with scenes, automatic switching, Optimizations presets,
game-launch settings, Ryzen / Intel profiles and NVIDIA curve profiles.
Import shows what is inside, warns when the file comes from another model or
BIOS (curve offsets are chip-specific), and asks whether to overwrite or keep
existing items. NVIDIA profiles are written through `nvcurve-root-helper`,
which validates them.

## Backup (Health → Backup)

`backup-helper` (engine: `crates/centurion-helpers/src/backup.rs`) streams: one JSON
request line on stdin, `{"event":"start"|"progress"}` lines while it works, one
final `{"ok":…}` line. Stdin stays open; EOF cancels (tar and the compressor
run in their own process groups and are terminated, the `.partial` archive is
removed). polkit action `com.centurion.backup`: AUTH_ADMIN, never
cached, for everyone (including a local admin).

**System image** (`system_backup`, root):
`tar --acls --xattrs --xattrs-include='*' --ignore-failed-read --exclude=… -cvpf - / | pigz -pN -6`
→ `<folder>/backup-YYYY-MM-DD.tar.gz` (`_HHMMSS` added when the name exists;
`.tar.zst` / `.tar.xz` with the other compressors), 0600 root, written as
`.partial` and renamed, plus `<archive>.info.json` (entry count, kernel,
excludes, tar status, `level`, `chain`, `encrypted`).
**Increments** (`incremental` true): every image gets a root-owned snapshot (GNU tar `--listed-incremental`;
a missing file makes a full dump): `<archive>.snar`, or for an encrypted image
`/var/lib/centurion/backup-snar/<FNV-1a of the folder>-<name>.snar` (it names every archived path; the
folder is excluded from images). An increment copies the newest image's snapshot to a `.partial`, names the image
`backup-DATE_HHMMSS-iN.tar.<ext>` and records `level` N and `chain` (the full image's name).
It continues a chain only with the same encryption (`encryption` none / `recipient` + key / `passphrase` in
the sidecar); otherwise, or after `MAX_LEVEL` (6) increments, the image is a full one and the result's `notes` say
why. A passphrase is checked against the chain's newest image first (`key_opens`: age decrypts and authenticates
the first chunk) — a wrong one stops the backup. Retention (`prune`) works per chain: the newest `keep` chains
stay, and a chain is removed whole with its sidecars and snapshots.
**Encryption**: `recipient` = `age1…` → `age -r <key>`; `passphrase` → `age -p`. age 1.1.1 reads a
passphrase only from a terminal (and ignores `AGE_PASSPHRASE`), so age runs in a session of its own with a
pseudo-terminal as its controlling tty (`openpty`, `setsid`, `TIOCSCTTY`); a thread answers each
"…passphrase…:" prompt on the master side (twice when encrypting, at most four times). Reading with a secret
key: `identity` (the `AGE-SECRET-KEY-1…` lines of what was pasted or loaded) is written into a pipe that age
reads as `-i /dev/fd/3`. Secrets come only from the request on stdin, are never logged or written to a file,
and are overwritten when dropped (`Secret`). A passphrase image is verified at creation; a recipient image only
when an `identity` comes with the request (otherwise later, by `verify`).
 Default excludes use the `/proc/*` form, not `/proc`:
the empty mount points stay in the archive, so a restore onto a fresh file
system boots. The archive itself and older `backup-*.tar.*` files in the
folder are always excluded; `/home/*` unless "Include /home". tar status 1
(files changed while read) is normal on a live system; status 2 keeps the
archive and flags it. Optional: verify (read back through
`<decompressor> | tar -t`, entry count compared), retention (newest N
`backup-YYYY-MM-DD*` images kept), nice 19 + lowest best-effort I/O priority.

**Restore** (`system_restore`, root): compression from the magic bytes (an encrypted image: `age -d`, with `-i /dev/fd/3` or the passphrase prompt,
then the compression named by the `.tar.<ext>.age` file name), then
`<decompressor> | tar --acls --xattrs --xattrs-include='*' --numeric-owner -xvpf - -C <target>`.
An increment is restored after its full image and every increment before it (missing ones are named,
never skipped; each step emits a `start` event with `step`/`steps`). The steps follow each increment's
`parent` (the file name of the image it continued, in its sidecar), so a second increment of the same level —
made after the snapshot of the newest one was lost — is never mixed in; sidecars without `parent` fall back
to one image per `level` of the `chain`. tar's own incremental extraction
(`--listed-incremental=/dev/null`) is **not** used: it deletes every entry of an archived directory that was not
there when the image was made — e.g. `/home/<a newer user>` (the images exclude `/home/*`), or the disk mounted under
`/mnt` that the restore reads from. Instead the stream passes through `tarscan` (reads GNU/ustar/pax headers,
`L` long names, the `D` dumpdirs of GNU format and the `GNU.dumpdir` pax records GNU tar writes once `--xattrs`
selects POSIX format) on its way to a plain `tar -x`, and `ChainRestore`:
renames (`R`/`T`) are applied before the bytes behind them reach tar; after each increment, an entry is deleted
only if the chain itself restored it (hashed member names of the earlier steps) and the increment's dumpdir no
longer lists it — through `openat`/`unlinkat` with `O_NOFOLLOW`, never across a mount point (`st_dev`), a
directory only once it holds nothing unknown. Renames and deletions stay on the target's own file system: a
directory reached through a mount point under the target (a separate `/boot` or `/var`) gets tar's files but no
deletions, and a note says so. A stream it cannot read (bad checksum, multi-volume) disables
deletions for that step. tarscan takes a member's size from its pax `size` record when there is one (GNU tar
writes 0 in the header of a member of 8 GiB or more). The result reports `deleted`, `renamed` and `notes`.
The request must repeat the resolved target (`confirm`); the GUI asks to type
RESTORE for `/`. Missing mount points (`/proc /sys /dev /run /tmp /var/tmp
/mnt /media /home`) are created afterwards, so images made with a plain
`--exclude=/proc` restore to a bootable tree too. `--numeric-owner`: correct
when restoring from live media whose passwd differs.

**Compare** (`config_diff`, as the user): `a` and `b` (or `b` = `"current"`: the live configuration staged by
the same code as `config_backup`) are unpacked into a 0700 scratch directory, links kept as links (compared by
target, never followed), and read into memory. Two archives are ordered by `created` (then file time; `swapped`).
JSON files are compared key by key (`a.b[0].c`), `.ini` by section and key, and any text where ≥ 80 % of the
non-comment lines are `KEY=value` (kernel `.config` with `# CONFIG_X is not set`, conf.d, make.conf) by key;
other text by the lines only in one side (multiset, order ignored; `reordered` when only the order changed).
With `profile` and a system profile in both, `packages.txt` gives `packages` added / removed / changed (same
`category/name`, version split at the first `-digit`). Logs and per-boot facts are skipped (`ignored`); in
"current" mode, paths that could not be read now are `unreadable`, not removed. Lists are capped at 200.

**Centurion configuration** (`config_backup`, as the user): readable files are staged
and packed as `centurion-config-YYYY-MM-DD_HHMMSS.tar.gz` (0600):

    Centurion-BACKUP.json                 manifest: created, host, model, BIOS, kernel, counts, unreadable files
    user/config/…                   ~/.config/{centurion,ryzen-curve-optimizer}
    user/state/…                    logs (optional)
    system/etc/centurion, system/etc/nvcurve, system/var/lib/centurion,
    system/etc/modprobe.d/zz-centurion-nvidia.conf
    system-profile/                 reference only, never restored: root/etc/portage, world, kernel .config,
                                    fstab, grub/dracut/kernel, modprobe.d, modules-load.d, sysctl, conf.d,
                                    runlevels, udev rules; cmdline, DMI, modules, packages.txt
                                    (/etc/portage/gnupg is left out: Portage's regenerable keyring, root 0700)

Restore: the GUI first saves the current state (`…-pre-restore.tar.gz`), then
`config_restore_root` (pkexec) and `config_restore_user`. The root part goes
through a whitelist — `/etc/centurion/*`, `presets/*`,
`/etc/nvcurve/{config.json,profiles/*}`, the calibration files of
`/var/lib/centurion` (signature, calibration, outcomes, io-probe,
wmae-verified; not the boot-guard / boot-default state) and Centurion's NVIDIA
modprobe file — and every file is re-created root:root 0644 with an atomic
write; owner, mode and symlinks in the archive are ignored. Files that are not
in the backup stay.

## Components

Cargo workspace:

| Crate | Content | Status |
|---|---|---|
| `crates/centurion-helpers` | pkexec root helpers: `legion-profile-helper`, `fwattr-helper`, `ryzen-co-helper` | step 1 ✔ |
| `crates/centurion-helpers` `intel_uv` | Intel undervolt core, `intel-uv-helper`, `centurion-intel-uv` CLI | ✔ |
| `crates/centurion-spectrum` | Spectrum keyboard protocol (hidraw): key map, effects, profiles; `lighting-helper` in centurion-helpers | ✔ |
| `crates/nvcurve` | nvcurve core library: NvAPI + NVML (dlopen), HAL, safety, snapshots, profiles, autoload | step 2a ✔ |
| `crates/nvcurve` bins | `nvcurve` CLI, `nvcurve-root-helper` | step 2b ✔ |
| nvcurve REST/WS server | not ported — nothing in the GUI uses it | — |

    cargo test --release

## nvcurve core — mapping from the Python package

| Python | Rust |
|---|---|
| nvapi/bootstrap, constants, errors, types | `nvapi.rs`, `types.rs` |
| pynvml | `nvml.rs` (only the entry points used, resolved lazily by name) |
| hal/gpu, vfcurve, ranges, monitoring, limits, snapshot | `hal/*.rs` |
| safety, atomicio, config | `safety.rs`, `atomicio.rs`, `config.rs` |
| profiles/native, apply | `profiles/*.rs` |

No runtime dependency on Python, pynvml or nvidia-ml-py. Linking needs no
NVIDIA libraries; a missing driver is an `NvError::Unavailable`.

### Behavioural differences (all deliberate)
- `snapshot::restore(None)` now picks the newest *regular* `.bin` and applies the
  same snapshot-dir containment check as an explicit path. The Python version
  would follow a planted symlink that sorted last.
- `validate_limits` reports the offending field structurally; `apply_profile`
  no longer substring-matches error text to decide what to drop.
- `apply_profile` reads the ClockBoostTable once and reuses it for both the
  auto-snapshot and the write baseline (was two reads).
- nvidia-smi fallback only runs a root-owned, non-writable binary from a fixed
  list (`/usr/bin`, `/opt/bin`, `/usr/sbin`) — never `$PATH`.
- Profile loading rejects non-integer numeric fields at load time (was: loaded,
  then failed later). One bad file is skipped with a warning, as before.
- Profile-name filter uses Rust's Unicode `is_alphanumeric`; this can differ from
  Python's `str.isalnum` only for rare combining marks.

## nvcurve root helper

Same ops and JSON protocol as `root_helper.py`; results still land in
`/run/nvcurve-gui/*.json` in the same shape. Differences:
- No `python3 -m nvcurve` subprocesses at all (memlock, default profile and
  autoload were still shelled out) — one process, one NvAPI session.
- `write_nvcurve_profile` now applies the same schema check as
  `apply_gpu_offsets` (was: "any valid JSON"). Root applies this file later.
- Deleting a profile clears *every* auto-load entry that references it; the
  Python helper ran `profile default --clear`, which only cleared GPU 0's key.
- `profile_dir` is pinned to `/etc/nvcurve/profiles` (where the helper writes)
  instead of following config.json, so write and apply can't diverge.
- autoload's log output is captured and returned as the op message.

## nvcurve CLI

Ported: `read [--full|--json|--raw]`, `inspect`, `write`, `snapshot`, `gpus`,
`profile`, `memlock`, `autoload`; global `--gpu N`. Log level via
`NVCURVE_LOG=debug`. Not yet: `serve`, `daemon` (2c), `verify`, `setup`,
`read --diag`. Dropped: `service` (systemd; OpenRC init script comes in step 4).
Snapshot/profile dirs now follow `/etc/nvcurve/config.json` in every command
(the Python CLI used built-in defaults for `snapshot`).

### First hardware test (read-only first)
    nvcurve gpus
    sudo nvcurve read
    sudo nvcurve read --json | head -40
    sudo nvcurve inspect --point 0
    sudo nvcurve write --global --delta 0 --dry-run

## Qt6 GUI — `gui/`

    cmake -S gui -B gui/build -DCMAKE_BUILD_TYPE=Release
    cmake --build gui/build -j
    gui/build/centurion

Requires Qt ≥ 6.4 (Widgets) and a C++20 compiler. Helper directory is
`-DCENTURION_HELPER_DIR=/usr/libexec/centurion` (default; must match polkit).

Done: theme (same tokens/QSS), async pkexec runner, platform-profile reader,
Home tab (profile switcher, hardware inventory, live sensors).
All four tabs are ported (3a–3d). Tray + install layout: step 4.

Differences from the PySide6 Home tab:
- pkexec runs asynchronously; the window no longer freezes while the polkit
  dialog is open, and profile buttons are disabled during the switch.
- nvidia-smi runs asynchronously with a 3 s kill timeout, never stacked; the
  Python tab blocked the GUI thread up to 3 s every 2 s poll.
- hwmon sensors are ordered numerically (temp2 before temp10).
- `CENTURION_SCREENSHOT=/tmp/x.png` renders the window once and exits (dev aid).

### Look and theme contract

All colour, spacing and control styling lives in `gui/src/theme.{h,cpp}`; tabs
only use the tokens and selectors below, so a palette change reaches the
custom-painted views (V/F curve, fan curve, keyboard, tray icon) too.

- Surfaces: `BG0` window → `BG1` card → `BG2` inner panel → `BG3` control →
  `BG4` hover. Text inputs sit in a recessed `WELL` (darker than the card);
  buttons are one step above it. Amber `ACCENT` marks only what is active.
- Selectors: `btnAccent`, `btnDanger`, `btnMini`, `terminal`, `miniSlider`,
  `box_<colour>` (group title colour), `role=muted|title|value` (`value`: a
  live readout, brighter and heavier than its label), `mainTabs`
  (the header band). A `QGroupBox` inside another renders as a divided
  sub-section, not a second card.
- Header: the brand mark (icon + "Centurion" wordmark, `appMark` /
  `appWordmark`) sits at `theme::BRAND_X`; the page tabs are a recessed rail
  that starts at `theme::brandInset()` (measured with the wordmark's font).
  `MainWindow::fitTabs()` caps the rail to its keys and to the window, so it
  hugs the tabs and scrolls when the window is narrow. Rail keys keep one font
  weight in every state, so the rail never changes width with the selection.
- Surfaces derived per palette in `stylesheet()` (`mix()` of two palette
  colours, never a fixed grey): bezel, page floor, rail, lit top edges.
- `theme::banner(color, selector)` is the one callout style (profile lock,
  tuning state, crash guard, max fans, lighting access, AMD trial).
- `theme::profileAccent()` follows the Legion power-button LED: Power Saver
  blue, Balanced white, Performance red, Custom purple (Extreme magenta).
- The app style is Fusion behind a small proxy that gives nested layouts a
  6 px spacing (Fusion's fallback of 0 drew button pairs touching).
- Glyphs in `gui/data/theme/` (chevrons, check) are drawn for this palette at
  1× and 2×.
- Themes: 8 premade dark palettes in `PALETTES` (theme.cpp) — Graphite
  (default), Gruvbox, Dracula, Tokyo Night, Nord, Catppuccin Mocha, Crimson,
  Glacier. Picked on Home (top right), stored as `theme=` in
  `~/.config/centurion/gui.ini`, loaded before the first widget.
  A change restarts the app in place (`execv /proc/self/exe --window` after
  the event loop ends and the instance lock is released). Adding a theme is
  one row of 19 colours.

## Firmware Attributes tab

Port of `fwattr_tab.py`, same fwattr-helper protocol (single + batch).
Differences:
- Values are snapped to the driver's `min + k·step` grid before writing
  (the Python tab could send off-grid values; the helper only checks range).
- Writes are async; the tab is disabled while pkexec is pending, so a second
  Apply can't race the first.
- WMI limits go to `legion-gpu-helper` as `{"op": "apply", "values": …, "expected": …}`: `expected` holds the values the user saw, compared
  with the EC under the power-limit lock before the first write. `op: check` runs the same checks and writes nothing. *Apply All* sends it before the
  sysfs batch, because the two parts go through two helpers; if the WMI part still fails, the page offers to write the previous sysfs values back.
- `~/.cache/centurion/fwattr-ranges.json` carries `_machine` (`product_name|bios_version`); a file of another machine or BIOS is ignored.
- Home tab's profile switch unlocks/locks the tab immediately (signal).
- "Default" button no longer clipped (was fixed 60 px).
- `CENTURION_FWATTR_BASE=/path` renders against a fake tree (dev only; the helper
  still rejects anything outside `/sys/class/firmware-attributes`).

## Ryzen Curve Optimizer tab

Port of `ryzen_curve_optimizer.py`: CCD/L3 topology + CPPC detection, fixed
8-slot-per-CCD SMU grid, disable checkboxes, per-CCD fill, all-core, reset,
profiles in `~/.config/ryzen-curve-optimizer/profiles` (same files as before).
Differences:
- **Bug fix:** applying a saved profile from the tray fired the per-core batch
  while the all-core pkexec call was still running; it was rejected as "busy",
  so profiles with both parts only ever got the all-core half. Now chained:
  per-core runs after all-core succeeds.
- Profiles are written with QSaveFile (atomic, fsync) and reads are capped at 256 KiB.
- Layout redesign: **Reset Curve Optimizer** is a global action (it clears
  all-core *and* per-core offsets, now with a confirmation) next to Profile;
  Apply All-Core and Apply Per-Core share one width and right edge. Each CCD is
  a card with a single aligned grid (Slot · Offset · Disable · CPPC, header in
  the same grid), columns spread evenly, ★ marks the two best CPPC cores per CCD.
  The grid scrolls instead of being squeezed on short windows.
- The tab's private Gruvbox sheet is gone; it uses the app theme.

## NVIDIA Curve Optimizer tab

Port of `nvcurve_gui.py` (embedded mode), same nvcurve-root-helper ops and
`/run/nvcurve-gui/*.json` result files. The V/F chart is a QPainter widget
(no QtCharts). Differences, most of them fixes:
- **Group drag clamp bug:** the Python widget clamped every *frequency* to
  800–3000 MHz while dragging, so shifting the whole curve lifted all
  sub-800 MHz idle points to 800 — large unintended positive offsets that
  then got applied. Now *offsets* are clamped to the driver range (+1000 / -2000 MHz) and
  frequencies only to ≥ 0.
- **Arrow-key edits** in the Python widget changed only the plotted points and
  were lost on the next recompute (e.g. touching the core spin box). All edits
  now go through one offset model.
- **Stale result files:** a result JSON is only accepted if it was written
  during the current operation (the Python tab re-read an older file if the
  helper's best-effort write failed).
- **NVML** is opened (dlopen) only while the tab is visible and closed when
  hidden, so the dGPU can reach runtime D3cold; pynvml is no longer needed.
  Mem/hotspot temperature labels were dropped (pynvml has no such sensor
  constants, so they always read N/A).
- The first curve read (which may raise a polkit prompt) happens on first
  show, not at startup.
- "Apply Profile" button applies a saved profile directly (`apply_named_profile`). From the window unlocked with the PIN
  that approves the profile's values; until they change it can be applied while locked too, by hand, by scenes and by game mode;
  selecting a profile in the combo only loads it into the editor, as before.
- Ctrl+click toggles a point, Shift+click selects the range from the last clicked point
  (Ctrl+Shift adds it), Ctrl/Shift+drag on empty space box-selects (added to the selection), Ctrl+A selects all, Shift+↑/↓ steps 15 MHz.
- `CENTURION_NVCURVE_FAKE=/path/read.json` renders a canned curve (dev only).
- **Undervolt planner** (`gui/src/uvplan.h` pure rules + `tests/uvplan_test.cpp`, `uvevidence.cpp`, `undervoltdialog.cpp`): a plan holds
  one clock from a chosen voltage on (`Top::Stop` = flat above it, `Top::Boost` = stock again where stock is faster). Evidence = core
  records of `gpustress.json` for the same GPU (`running` of another boot = crash) and GPU errors that `curvehistory.cpp` attributes to a
  curve in use. Each recorded state is rebuilt as a curve on today's stock curve; a failure counts for every plan that asks for at least as
  much at every point, a pass for every plan that asks for no more (8 MHz tolerance), and a failure wins. Advice: first step 50 mV, then
  25 mV, then the middle between pass and failure, then 10 mV above the lowest pass. Core power is f·V² (no leakage, memory or board).

## Optimizations tab — lutris-game-tune, integrated

Everything `lutris-game-tune.sh` does at PRE/POST, plus the tuning knobs that
came up during the sysfs review, as one tab backed by a Rust root helper.

    crates/centurion-helpers/src/tune.rs          allowlist table + sysfs logic (shared)
    crates/centurion-helpers/src/bin/tune-helper  pkexec target: apply / restore / boost / boot
    crates/centurion-helpers/src/bin/tune-helper.rs is also built as tune-profile-helper (Cargo [[bin]]): only
    apply_preset (values from the root-owned store /etc/centurion/presets, by name) / restore / release /
    boost / boot / tools. Raw values and driver options stay in tune-helper, which accepts them through pkexec
    only from the Centurion window unlocked with the user's PIN (crates/centurion-helpers/src/unlock.rs).
    It is also built as tune-admin-helper (polkit com.centurion.tune.admin, password every time): set_boot,
    calibrate_now, calibrate_on_boot, wakeup_set, set_wireless_pm_lock and pin_set. preset_save/delete stay in tune-helper,
    behind the same unlock PIN as every other new value.
    crates/centurion-helpers/src/bin/centurion-gamemode Lutris/Steam front end (user process)
    gui/src/optimizetab.{h,cpp}             the tab
    packaging/openrc/centurion-tune               boot preset service

**Rows** (59, grouped CPU · Memory · Scheduler · Storage · Devices · Stability):
all lutris-game-tune parameters (governor/EPP, epp_boost, X3D mode, ASPM, deep
C-states, VM set, MGLRU, THP ×3, split-lock, watchdog, autogroup, CFS slice,
debugfs scheduler knobs, HDA power save, PCI latency timers) and new ones:
amd-pstate mode, boost, min freq = lowest_nonlinear, **SMT**, **CCD parking**
(hot-plug), khugepaged defrag, MGLRU min_ttl_ms, KSM, `vm.max_map_count`,
`numa_balancing`, `timer_migration`, preemption model, **unbound workqueue
cpumask** and **IRQ affinity** by CCD role, I/O scheduler / WBT / read-ahead
per disk, USB autosuspend, amdgpu iGPU DPM level, MCE poll interval.
Rows the machine does not have are shown greyed out ("n/a").

**Per-CCD governor / EPP / boost / max frequency.** amd-pstate has one
cpufreq policy per CPU, so `Governor · CCDn`, `EPP · CCDn`, `Boost · CCDn`
(per-policy `boost`, 6.11+) and `Max frequency · CCDn` write only the
policies whose CPUs sit on that L3 domain; the GUI names each die's role,
e.g. "(V-Cache)". The global `Scaling governor` and `Energy-performance
preference` rows are **hidden on any 2+ CCD chip** — the CCD rows cover the
same files and always apply after where the global row would, so showing
both invited setting one and wondering why the other value stuck. Set both
CCD rows the same for one governor/EPP across the chip, or split them (that's
what Gaming X3D and Competitive do). A single-CCD chip has no CCD rows, so
the global ones are the only way to set this there and stay visible.
`epp_boost` stays global regardless: the patch series has no per-policy
file. EPP's read-only `custom` state is not offered.

**CCD roles instead of CPU lists.** Values like `cache`, `frequency`, `ccd1`
are resolved against the live L3 topology (largest L3 = V-Cache die; highest
`cpuinfo_max_freq`, or the smaller-L3 die on a tie = frequency die), so one
preset works on any X3D part. Symmetric parts only offer `ccdN`; single-CCD
parts hide these rows. cpu0's CCD is never offered for parking.

**Reversibility.** The first write to each concrete file records its
original value (before the write, so a crash mid-batch is still restorable).
"Restore originals", the per-row ↺, the last POST and `rc-service centurion-tune
stop` write them back. Order matters and is fixed by the table: amd-pstate
mode first (it resets per-policy files); SMT and CCD parking last on apply
(an offline CPU's cpufreq policy returns EBUSY) and **first** on restore.

**Presets.** Six built-ins — Gaming X3D, Competitive, Low latency desktop,
Compile throughput, CO validation, Quiet battery — plus your own (Save as…).
A preset stores the checked rows and a `run` block (nice, autogroup,
CCD affinity). Loading skips values the machine does not offer and says which,
and checks every other row at its boot-guard default (`/var/lib/centurion/defaults.json`;
a row the snapshot lacks takes its live value while Centurion has not changed it), so a
loaded preset - and a preset saved from it - describes the whole state. The Wi-Fi / Bluetooth /
WWAN radio rows are the exception: they are never filled in (left as they are) and change only
when you check them yourself. The tray and the
drift re-apply send the same full set.
★ *Use for games* makes it centurion-gamemode's default; ⏻ *Apply at boot* stores the
checked rows (validated by root) in `/etc/centurion/tune-boot.json`.

**The Experimental page** (`optimizestudio.{h,cpp}`, `optimizeviews.cpp`, `knobrow.*`, `tunerail.*`, `knobcatalog.h`) shows the rows of
`OptimizeTab` in four views; editors, presets and requests stay in `optimizetab.cpp`. All views, and
the pages *Game Launch*, *Boot Options*, *Calibration* and *Game measurements*, keep one frame: a 34 px row (search, tabs, one key or switch
of the view), then list, rows and side panel; the names of the columns stand at one height, the effects are the last 272 px of a list
(`knobs::EFFECTS`), and `head()` starts every side panel. Titles are 11 pt, texts beside them `knobs::smallFont()`. Requests to
`tune-helper` / `tune-profile-helper` that it adds:

| Request | Meaning |
|---|---|
| `{"op":"forecast","goal":..,"values":{..}}` | read-only: where the given values lead, from the calibration; model units, never a percentage |
| `apply` / `apply_preset` with `"trial_ms":5000..60000` | settings of high and critical risk are on trial: a detached worker of the helper writes their old values back unless `tune_keep` arrives in time, also when the window is gone. The others stay at once |
| `apply` / `apply_preset` with `"strict":true` | all or nothing: one failure takes everything back, and with `trial_ms` all of it is on trial |
| `apply` / `apply_preset` with `"confirm":{key:value,..}` | the critical and the suspect values the user agreed to one by one; needs `trial_ms` |
| `{"op":"preset_check","values":{..}}` | read-only: what would become of these values, one row each as in the reply of an apply |
| `{"op":"tune_keep","id":..}` / `{"op":"tune_revert","id":..}` | end that trial: the values stay / the old ones return. `tune_keep` and a request with `trial_ms` need the unlocked window; taking back and the deadline never do |
| `apply` with `"release":[key,..]` | these settings go back to their originals under the same lock |
| `apply` with `"origin":"autotune"` or `"undo"` | the source that the history names |

An Autotune proposal shows measurements as filled marks and researched estimates as dashed ones (`knobs::Known::Estimated`); the side panel
draws the whole proposal on the weights with the same `weightgraph` as a single setting. Which estimates Autotune may use is described in
[AUTOTUNE.md](AUTOTUNE.md#settings-no-benchmark-sees).

The proposal also says what its goal is for (`workloads` in the report; words in `workloadnote.h`): the side panel names the workloads, each row
the one it was chosen for with the reason, and *Left out for this goal, and why* lists the `skipped` entries that carry a `code`. Entries without
one stay under *Not possible here*. A setting's own side panel repeats what the open proposal says about it. Reports of older helpers lack these
fields and show none of it. A new sentence in `workload.rs` needs its line in `optimization_translation_sources.cpp` and its Turkish text
(ctest `workloadnote`).

Every change is appended to `/var/lib/centurion/tune-history.jsonl` (`centurion_helpers::tunehistory`): time, boot id, source, preset, old and
new values, refused settings, and in `failed` what was tried, what stands instead and the code of the reason. `trial` marks changes that wait for an answer,
`batch` the changes that were asked for together with that trial and stay. A failure that repeats without any change is counted in `n` instead of
getting a new line; `op` is `crash` when the computer went down during a trial. If the file cannot be written the change still happens and the reply carries `history_error`. Values that
wait for *Apply* are kept in `~/.config/centurion/optimization-waiting-v1.json`.

**Lutris** (the Game launch sub-tab has copy buttons):

| Field | Value |
|---|---|
| Pre-game script | `/usr/bin/centurion-gamemode PRE` |
| Post-game script | `/usr/bin/centurion-gamemode POST` |
| Command prefix | `/usr/bin/centurion-gamemode RUN` |
| Steam launch options | `centurion-gamemode WRAP -- %command%` |

Append a preset name to pin one per game (`PRE "Competitive"`). Game mode is
reference counted like lutris-game-tune; WRAP forwards SIGINT/TERM/HUP to the
game so POST still runs when Steam stops it.

Differences from lutris-game-tune, all deliberate:
- **No setuid wrapper.** centurion-gamemode runs as the user; root work goes through
  `pkexec tune-helper`. The RUN boost renices only the process that called
  pkexec, and only if its real uid is the authenticated user (`PKEXEC_UID`).
- **CCD isolation uses affinity + kernel steering, not cgroup moves.** The v4
  cgroup constrain/move logic (and its session watcher) is replaced by
  `sched_setaffinity` inherited by the game tree, unbound workqueue and IRQ
  steering to the other CCD, and optionally parking that CCD. No process is
  ever moved between cgroups, so the elogind/D-Bus incident class cannot recur.
- The X3D `_DSM` write keeps lutris-game-tune's 3 s timeout (thread + abandon).
- PCI latency timers are written natively (one byte at config offset 0x0D via
  pwrite; never a full config write) instead of via `setpci`; per-device
  refusals are skipped like `setpci … || true`.
- THP / shmem / defrag are ordinary rows again (v3 forced `always`).
- State lives on tmpfs: a reboot is a full restore, as before.

Security: the tune-helper request carries only keys and values. Every path is
derived from the table and re-checked before writing (realpath inside /sys,
fixed `/proc/sys` files from the table, `/proc/irq/<n>/smp_affinity_list`);
values are revalidated against live option lists and ranges. The polkit rule
grants it without a prompt like the other everyday helpers — any process running
as the active user can therefore retune the kernel (all of it reverts on reboot);
tighten `49-centurion.rules` as described in that file if that
matters. Firmware-persistent writes are never password-less (see Install).

Dev aids: `CENTURION_TUNE_FAKE=/path/describe.json` renders canned data,
`CENTURION_OPT_SUBTAB=N` and `CENTURION_OPT_LOAD=<preset>` pick the sub-tab and preset
for `CENTURION_SCREENSHOT`.

### Added knobs (sysmap review)

- **CPU:** cpuidle governor (menu / teo …, from `available_governors`).
- **Memory:** multi-size THP per size (16 KB – 1 MB) and khugepaged
  (`max_ptes_none`, `pages_to_scan`, scan / alloc sleep).
- **Scheduler:** sched_ext scheduler (`scx_lavd`, `scx_bpfland` …) — started
  detached by tune-helper, stopped on restore / game-mode release. Only
  allowlisted `scx_*` binaries, root-owned in system directories, are run.
- **Network** (new group): TCP congestion control (bbr offered when the module
  exists), default qdisc (only qdiscs the running kernel has), Wi-Fi power save
  (through `iw`; NetworkManager may re-enable it on reconnect).
- **Devices:** PCIe ASPM per link (`l1` / `l1ss`), for links a driver or the
  firmware left without ASPM; links that refuse are skipped.

Like every other knob these record the original value on first write and go
back on *Restore originals*, game-mode release or a scene switch.

An original whose file went away for good (`tune::target_gone`: an unplugged disk, a freed IRQ, an unmounted file system,
the settings of a scheduler or governor that is no longer chosen) is dropped, and its key named in `"gone"` of the restore
reply. A file that can return with its old value (an offline CPU, debugfs, firmware limits) keeps its original.

### Risk levels, limits and refusal codes

`crates/centurion-helpers/src/tunerisk.rs` holds the tables: the risk of every row, its unit, `PAIRS` (rows that have to stay in order) and
`DEPENDS` (rows that work only with a certain scheduler or governor). A row in none of the risk tables is low; a test counts them, so a new row
needs a decision. `tunerefusal.rs` holds the codes. The helper sends codes and values, the GUI makes the sentences.

A full `describe` has these fields per row, a light one has none of them:

| Field | Content |
|---|---|
| `risk` | 0 low, 1 medium, 2 high, 3 critical: the highest level any value has. `caution` is the same as `risk >= 2` and will go away |
| `risk_why` | for 2 and 3: `freeze`, `heat`, `memory`, `data`, `device`, `link` or `sleep` |
| `risk_when` | `{"values": [...]}` or `{"above": n}`: only these values have the level, the others are medium |
| `unit`, `step` | the unit as text; the distance of the numbers the kernel keeps, or `"pow2"` |
| `limits` | `{"min", "max", "by"}` for number rows; `by` is `kernel`, `driver`, `centurion` (the fixed range) or the key of the row that sets the limit |
| `pairs` | `[{"key", "rel"}]`: this value has to be `<`, `<=`, `>` or `>=` the other one |
| `options_off` | choices this kernel does not take |
| `unavailable` | `{"code": "not_here"}` or `{"code": "needs_first", "needs": {"key", "value"}}`; without `value` anything but `none` is enough |
| `confirmed`, `suspect` | values from `/var/lib/centurion/tune-risk.json` |

A refused row carries `key`, `ok`, `code`, `error` (English, for the log) and what is known of `tried`, `now`, `old`, `limit`, `options`, `by`,
`needs`, `near` and `errno`. The codes are in `tunerefusal::Code`; `rounded` and `allocated_less` say that the value stands.

`tune::check` takes what a person typed. For low and medium rows it puts spelling, unit and rounding right; for high and critical rows it only cuts
blanks at the ends and refuses the rest with the right spelling in `near`. A number outside the range is never cut to the limit.
`tune::validate` stays strict for stored values.

### Reading fast without reading stale

`tune::read_pass()` starts a stretch of reads: until its guard is dropped, the thread looks up the files of a row, the real path of a directory, the
PCI devices, the GPU tree and the NVMe drives once. Values are never kept, only where they are. `describe`, `vet`, `relate` and the check of stored
presets run inside one. Any write ends it, so the checks right before and after a write (identity of a drive, GPU tree, sleeping device) always look
again. Do not hold one across a sleep or around `write_rows`.

The state record is written once per setting that changes, before its files are, and not once for all: a value that an earlier row of the same
request moves (the EPP follows the governor) has to be on record as it is right before its own write.

The light `describe` keeps the option lists: the GUI builds its choices from every reply, and some lists change while the page is open (EPP
with the governor, CCDs with parking).

### How a request is applied

`tune-helper.rs`: `vet` looks at every value on its own, `relate` at pairs and needs, `Gate` at the permission for risky values. What does not
pass is left out with its reason; the rest is written.

1. Low and medium settings are written, read back and stay. One that does not hold gets its old value back, together with its partners from
   `PAIRS` and the settings that need it from `DEPENDS`. Such a row says `reverted_with`, the failed key in `by` and all of them in `group`.
2. High and critical settings, and what belongs to them, are written as a second step and only as a trial. The trial is on disk and its timer runs
   before the first of these writes, so a helper that dies half-way is taken back as well. The time to answer starts after the check. If one does
   not hold, all of this step goes back. Any other operation that writes settings takes a running trial back first.

Without a trial (scenes, games, startup) a risky value is written only if it was confirmed on this computer or is the value of this boot; else its row
says `needs_confirm`. A value that a crash was put down to says `suspect`. Going back to a saved original is always allowed.

The reply has `ok` (nothing failed, or something of the request stands), `partial`, `applied`, `counts` (`applied`, `rounded`, `skipped`, `refused`,
`reverted`) and `trial` (`id`, `deadline_ms`, `keys`) if there is something to answer. Rows with `skipped` are `ok`: the setting does not concern this
computer or this moment. `state.preset_partial` lists what is missing of the preset in place.

`strict` keeps the old rule of all or nothing. Measured presets (`require_verified`) and the preset after a calibration use it.

`/var/lib/centurion/tune-risk.json` (`tunesuspect.rs`) records which risky values are being tried, were confirmed, or are suspect. The value being tried
is synced to disk before it is written. At the next boot `centurion-boot-guard` looks whether the last one ended properly: if not, the tried value
becomes suspect and values confirmed in that boot are held back for one boot. Without the service the helper compares the boot ids itself. A computer
without the file starts with the risky values of its stored presets as confirmed; a damaged file confirms nothing.

### Deep-optimization guide

Every row's tooltip already explains what it does, when to touch it, and what
to enter — this section is for combining rows toward a goal, the reasoning a
single tooltip can't carry. All of it applies through **checking rows and
Apply checked**, or by loading/editing one of the six built-in presets
(Preset dropdown → *Load*) and saving your own variant (*Save as…*).

**Chasing 1% lows / frame-time spikes in a specific game.** Start from
*Gaming X3D* and change one thing at a time — this is empirical, not a
formula:
1. `cpu.x3d_mode` = cache, launch affinity (Game launch tab) = the V-Cache
   CCD. This alone is usually the single biggest win on an X3D chip for
   cache-hungry games (open-world, simulation-heavy, emulators).
2. `wq.cpumask` and `irq.affinity` = the *other* CCD, so filesystem/network
   work and interrupts physically cannot land on the game's cores.
3. Try `cpu.smt` = off. Some titles' 1% lows improve with SMT off (no sibling
   cache contention), most don't care — this is genuinely per-game, test it.
4. If still spiky, `cpu.cstate_max` to a shallow state (e.g. `1`) trims
   wake-from-idle jitter at the cost of idle power/heat while gaming.
5. Last resort, not first: `cpu.ccd_park` the non-gaming CCD (*Competitive*
   preset). Total isolation, but you lose those cores entirely until restored
   — only worth it if steps 1–4 didn't get you there.

**A game crashes or hangs specifically under Wine/Proton, not on native
titles.** Check `kernel.split_lock_mitigate` = 0 first (some titles trigger
the split-lock mitigation and stall ~1000× on affected instructions) and
`vm.max_map_count` = 2147483642 (some Proton titles map more regions than
old distro defaults allow and crash on it). Both are already in every gaming
preset; if you built a preset from scratch, these two are the "don't forget"
rows for Proton compatibility specifically.

**Validating a Ryzen Curve Optimizer offset (Ryzen tab) before trusting it.**
Load the *CO validation* preset here first: it keeps boost on and every
C-state enabled (idle→boost transitions are where a marginal core first
misbehaves — you want that path exercised, not avoided), re-enables the
kernel watchdog, and drops the MCE poll interval to 10s. Apply it, then apply
your CO offsets in the Ryzen tab, then stress the affected cores while
watching `dmesg -w` (or rasdaemon if installed) for correctable-error or
watchdog messages. Restore this preset once you're done — it's deliberately
not a tab to leave applied permanently.

**Compiling / long parallel builds (kernel, emerge -j).** *Compile
throughput* trades every latency-favouring row for throughput: EPP
`balance_performance` rather than `performance` (better sustained clocks
under sustained load), `cpu.x3d_mode` = frequency (compilers are usually more
clock-sensitive than cache-hungry), SMT on, no CCD parked, wider scheduler
slices (`sched.preempt` = lazy, `sched.base_slice_ns` larger), and I/O
scheduler back to `mq-deadline` for fair multi-process disk access instead of
`none`'s raw single-queue latency.

**Battery life on the go.** *Quiet battery*: EPP `power`, boost off, min
frequency at hardware floor rather than the efficient-but-higher
`lowest_nonlinear`, `cpu.cstate_max` = all (never restrict idle depth on
battery), aggressive ASPM (`powersupersave`), HDA and USB power-saving
re-enabled. This preset is the one place a lot of the "always safe" rows from
other presets get deliberately reversed — that's intentional, they trade
latency for power savings which is exactly backwards for gaming but right
here.

**Building your own preset from scratch.** A reasonable order: (1) start
from the closest built-in preset and *Load* it, (2) uncheck what you don't
want, (3) use *Select → Changed* to see at a glance which rows currently
differ from the live system, (4) *Apply checked* and actually use the system
for a while before deciding it's right, (5) *Save as…*. Rows marked ⚠ are the
ones most likely to cost you something (stability, heat, idle power) if
misapplied — read those tooltips before checking them, and prefer testing
them individually rather than as part of a first-time bulk apply.

**Per-CCD splits in general (X3D 2-CCD chips only).** The pattern behind
`Governor · CCDn` / `EPP · CCDn` / `Boost · CCDn` / `Max frequency · CCDn`:
treat the two CCDs as two different machines with two different jobs. The
game's CCD gets the aggressive settings (performance EPP, boost on, no
frequency cap); the other CCD gets efficiency settings (balance_power EPP,
maybe boost off, maybe a frequency cap) since it's mostly idle plus whatever
background work you steered onto it with `wq.cpumask`/`irq.affinity`. None of
these four rows do anything by themselves — they only matter paired with the
launch affinity (Game launch tab) that actually puts the game process on the
CCD you're optimizing for.

### NVIDIA curve: zoom
Zoom slider (1–12×, voltage axis) and pan slider under the graph; the
frequency axis auto-fits to the visible points. Over the graph: wheel zooms at
the cursor, Shift+wheel pans, `+`/`−` zoom, `0` fits. A strip at the top of the
plot shows where the window sits on the whole curve. Dev aid:
`CENTURION_NVCURVE_VIEW=zoom,pan` with `CENTURION_NVCURVE_FAKE`.

### systemd
Both init flavours are installed; the running init picks its own files.

    systemctl enable --now nvcurve-autoload.service   # ★ Default GPU profile
    systemctl enable --now centurion-tune.service           # ⏻ Apply at boot preset
    journalctl -u centurion-tune                            # helper's JSON result

`centurion-tune.service` runs after `systemd-sysctl` (so its values win over
`/etc/sysctl.d`) and module loading, before the display manager; `systemctl
stop centurion-tune` restores the originals. `nvcurve-autoload.service` retries for
a while if the NVIDIA device is not up yet. Both are skipped by a
`ConditionPathExists` when no default profile / boot preset is set.
Service files hold `@BINDIR@`/`@LIBEXEC@`; install.sh and the ebuild fill them
in (`PREFIX`, `UNITDIR` are honoured).

## Intel CPU support

The CPU vendor is read from `/proc/cpuinfo` (`vendor_id`) by both the GUI and
the helpers (`tune::cpu_vendor()`).

* **Ryzen Curve Optimizer tab** and the tray's *CPU Curve (Ryzen)* menu are only
  created on AMD. On Intel, *Undervolt CPU* in Game launch is disabled and
  `centurion-gamemode` skips the CPU step (an Intel undervolt tool is planned).
* Every tunable carries a vendor (`amd()` / `intel()` in `tune.rs`). Rows of the
  other vendor are left out of `describe` and reported as *not available* on
  apply, so preset files stay portable.
* Intel rows (Optimizations → CPU / Devices): `intel_pstate` mode, HWP dynamic
  boost, max/min perf %, EPB, EPP · P-cores / E-cores, max frequency · P/E,
  uncore min/max (`intel_uncore_frequency`), RAPL PL1/PL2 (MSR + MMIO, watts),
  TCC offset (`intel_tcc_cooling`), iGPU min/max MHz and SLPC profile (i915/xe).
  *Core performance boost* maps to `intel_pstate/no_turbo` (inverted).
* Hybrid topology (`/sys/devices/cpu_core|cpu_atom/cpus`) adds the `pcore` /
  `ecore` roles to launch affinity, unbound workqueue CPUs, IRQ affinity and
  parking (E-cores only; cpu0 is a P-core).
* Built-in presets are vendor-specific: *Intel gaming hybrid*, *Intel
  competitive*, *Intel low latency desktop*, *Intel compile throughput*,
  *Intel quiet battery*.
* Dev aid: `CENTURION_CPU_VENDOR=amd|intel` forces the GUI's vendor.


## October 2026 additions

**Scenes — display and keyboard extras.** New scene keys: `panel_od` (bool; legion-gpu-helper `set_panel_od`), `kbd_backlight` (0..max; legion-profile-helper `kbd_backlight`), `zone4` (the 4-zone Lighting tab request: effect, brightness, speed, right_to_left, colors; lighting-helper `z4_set`; *Capture* reads `~/.config/centurion/zone4.ini`), `display: {refresh: Hz}`. Applied after keyboard lighting, before the run command, the same way by the GUI engine and `centurion-gamemode`. Rows appear only where the hardware exists: Over Drive support is cached per user in `~/.cache/centurion/panel.json` when Home probes it (the probe is root-only), the white-backlight row needs the ideapad LED on a non-RGB keyboard, the refresh row needs `centurion-display list` to report more than one rate.

**centurion-display** (`crates/centurion-helpers/src/display.rs`, runs as the user, never via pkexec): KDE `kscreen-doctor -j` (Plasma, Wayland and X11), `wlr-randr --json` (wlroots, not GNOME) or `xrandr --query` (X11). Only the enabled internal panel (eDP / LVDS / DSI) and only its refresh rate: the closest offered rate at the current resolution. Every tool call has a hard time limit.

**Heroic / Bottles detection** (`gui/src/launcherwatch.cpp`, tune.json `detect_launchers`). Off = no timer. On: a process-name sweep of the user's processes every 15 s for `heroic` / `bottles`; only while one runs (or a detected game is alive) environments are read every 5 s, and those sweeps also check for the launcher (the 15 s sweep pauses, so the two never compete for the one sweep that may run). Heroic games carry `HEROIC_APP_NAME` (Heroic's `setupWrapperEnvVars`); Bottles games are `*.exe` processes whose `WINEPREFIX` is under a bottles directory, minus Wine's service programs and installers. Two sweeps to start, two to end. Start / end run `centurion-gamemode PRE` / `POST` detached with `CENTURION_GAME` and `CENTURION_OWNER_PID` (= the GUI; gamemode accepts it only for a live process of the same user and tune-helper re-checks the uid, so a session left by a crashed GUI is pruned). `centurion-gamemode RUN` / `WRAP` export `CENTURION_WRAPPED=1`, which the watcher skips.

**Battery use** (`gui/src/batterypage.cpp`, `~/.local/state/centurion/battery.json`): one status read per minute; on battery, energy_now differences are charged to the active scene; intervals over 10 min or where wall time ran ahead of monotonic time (a suspend) are dropped. One capacity sample per day (energy_full, design, cycle_count). Home's battery row shows draw and time left / to full (`sysinfo::batteryState`).

**Health event kinds** (`crates/centurion-helpers/src/health.rs::classify`, `gui/src/healthtab.cpp`): besides `xid`, `gsp`, `mce`, `aer`, `lockup`, `d3cold`, `amdgpu` the classifier emits `nvme` (I/O timeout / controller reset = error, controller down = critical), `fs` (EXT4-fs error, BTRFS error / csum failed, XFS corruption; critical), `igpu` (i915 GPU HANG, xe Timedout job / trying reset; error), `wifi` (iwlwifi microcode error, mt79xx message timeout, ath firmware crash; warn), `thermal` (critical temperature reached = critical, package temperature above threshold = warn), `oom` (warn) and `oops` (`Oops:` / `BUG:` / `WARNING: CPU:` at the start of the message; error; the title names the trailing `[module]` when present). `HealthTab::drainKmsg` pre-filters raw `/dev/kmsg` records with a `KEYS` list that must be extended with every new pattern, otherwise the line never starts a scan; keys anchored with `;` match the start of the message. `stability.rs::event_weight` gives all of the new kinds weight 0 and `curvepage.cpp` ignores kinds it does not know, so none of them is charged to a curve.

**Hibernate check** (`crates/centurion-helpers/src/hibernate.rs`, `gui/src/sleeppage.cpp`): `tune-profile-helper {"op":"hibernate_check"}` as the user (`userhelper`), read-only. Reads `/proc/meminfo`, `/proc/swaps` (zram excluded from the swap total), `/proc/cmdline` (`resume=`), `/sys/firmware/efi/efivars/HibernateLocation-8cf2644b-…`, `/sys/kernel/security/lockdown` (the bracketed mode), `/sys/power/state`, and for a device-mapper swap `/sys/block/dm-N/dm/{name,uuid}` (`CRYPT-LUKS…` / other `CRYPT-…` = plain). `analyse` gives codes (`no_disk_state`, `lockdown`, `no_swap`, `swap_small`, `no_resume`, `swap_plain_crypt`, `swap_luks`, `ready`); the GUI words them.

**Memory test** (`gui/src/memtest.cpp` logic + `tests/memtest_test.cpp`, `gui/src/memtestbox.cpp`, `memory_spd.rs::aod_snapshot`): Health → Curve stability. The GUI runs `stressapptest -M <MiB> -s <s>` (preferred) or `memtester <MiB>M` (no loop count; terminated at the deadline, which is its normal end) as the user. Size = the chosen share of `MemAvailable`; for memtester also at most `RLIMIT_MEMLOCK` (below 64 MiB it does not start and says how to raise the limit). Errors: memtester `FAILURE` lines and exit bits 0x02/0x04; stressapptest `Hardware Error:` lines, its `Found N hardware incidents` and `Status: PASS/FAIL`; plus `mce` events from `CurvePage::onFault` during the run. Verdict pass / fail / incomplete (stopped, crashed, no status line); an error found is a failure however the run ended. Before the run the GUI requests the same read-only `{"memory":"all"}` response as the Memory timings dialog and stores its live UMC snapshot with the result. If controller timings are unavailable, `tune-profile-helper {"op":"mem_snapshot"}` (any user, read-only) decodes the world-readable `AodSetupRpl` efivar on the mapped model/BIOS (`aod_supported`): `speed_mts`, `manual` (fields with mode 1) and `pending` (`/run/centurion/aod-pending` exists: written this boot). The verdict is decided 3 s after the tool exits (proc stays set and Start stays disabled), so an `mce` logged by the failure that ended the run, which reaches `onFault` ~1.5 s later through the HealthTab debounce, still counts. When `/dev/kmsg` cannot be opened HealthTab polls every `POLL_ROOT_MS` (5 min) and tells `CurvePage::setKernelLog(false)`; both test boxes then show a muted note that kernel events are not counted, and each result gets `"kernel_log": false` (key omitted when the log is live). Results: `$XDG_STATE_HOME/centurion/memtest.json`, JSON array, newest 50.

**Kernel parameters** (`crates/centurion-helpers/src/ksnap.rs`, `gui/src/kernelparamspage.cpp`): `health-reader {"op":"ksnap","roots":[...],"max_entries":N}` walks the given roots (default `/sys`; each must resolve inside `/sys`) as root and returns `{"p","v","w"}` entries. Policy lives in `ksnap::denied`: symlinks are never followed; write-only (no read bit) and non-UTF-8 files are skipped; below `/sys/kernel/debug` only `DEBUGFS_ALLOW` (`sched`, `x86`, `pm_qos`, `extfrag`) is entered, because reading some debugfs files has side effects (`dri/*/amdgpu_gpu_recover` resets the GPU, `regmap` and `i2c` read hardware registers, `tracing/trace_pipe` blocks); `DENY_PREFIXES` (`kernel/security`, `kernel/tracing`, `kernel/slab`, `fs/cgroup`, `fs/pstore`, `fs/selinux`, `firmware/efi/efivars`, ...) and `DENY_NAMES` (serial and UUID files, `sections`, `notes`, `uevent`, `modalias`) are refused anywhere, and an explicit root in one of them is an error. Files open `O_NOFOLLOW|O_NONBLOCK`, values are cut at 4 KiB and pass `health::scrub`. Bounds: 60000 entries, 12 MiB, 14 levels, 8 s (`"truncated"` and `"reason"` say which ended the walk); `health-reader` also arms a 30 s `alarm` for a sysfs read that never returns. `{"op":"debugfs_snapshot"}` rewrites `/run/centurion/debugfs.json` (the copy `describe` reads for the debugfs tunables) and never mounts debugfs; the Optimizations tab calls it when shown.

**Boot history and pstore** (`crates/centurion-helpers/src/boothist.rs`, `pstore.rs`, `gui/src/bootpage.cpp`): `health-reader {"op":"boots"}` (read-only, same silent polkit action as the scan) returns `boothist::build` over `exposure.json`, `oc-journal.jsonl` and `pstore::list`. A boot is `clean` (closed by centurion-boot-guard), `unclean` (`on_boot` found it open), `running` (current) or `unknown` (left open, the guard did not run). `curves` is the ordered, de-duplicated state list per journal kind; an empty object means stock or older than the journal's rotation. A pstore record is attributed to the unclean boot whose lifetime (start to the next boot's start) contains its time, else the nearest within 24 h, else left unattributed. `previous_unclean` (the boot before the current one, when it is unclean) feeds the band in `HealthTab`; the GUI reads that once ~4 s after start and when the page is shown, never periodically. The last 30 kernel-log lines of an unclean boot are taken by the GUI from its own `kernel.log` (`boot=<first 8 of boot_id> seq=` tag); the helper does not know the user's home. pstore sources: `/sys/fs/pstore`, `/var/lib/systemd/pstore` (up to 3 directory levels), and the archive; files are opened `O_NOFOLLOW`, must be regular, are read up to 1 MiB, clipped to the last 12 KiB and passed through `health::scrub`. `tune-helper {"op":"pstore_clear"}` takes nothing from the request: for every file in `/sys/fs/pstore` it writes the scrubbed text to `/var/lib/centurion/pstore/<crash time>-<name>.txt` (0600 in a 0700 directory, root only) and only then `unlink`s the pstore file (a record over 1 MiB, the read limit, stays in place and is reported) (the kernel frees the EFI variable; EFI variables are never touched directly), one `wlog` line per removal; archived crashes beyond the newest 10 are pruned, each crash whole (records less than 60 s apart are one crash: efi-pstore writes a dump as ~1 KiB parts over a few seconds, part 1 being the panic). `centurion-boot-guard arm` runs the same `pstore::clear()` at every boot, so a crash's EFI variables are freed at the next boot; a failure is logged and never stops the boot. From the GUI the op is confirmed first; it is not in `PROFILE_OPS`.

**Ryzen limit reasons** (`crates/centurion-helpers/src/pmtable.rs`): `ryzen-co-helper monitor_stream` with `"limits": true` reads the limit pairs from the `ryzen_smu` PM table. The decoder selects a layout by the driver's CPU codename ID and full table version, checks the table size and field ranges, and reports unknown layouts by version. Offsets can differ even within a CPU family, and fields with no defined offset are omitted. The tab counts readings at or above 95% as binding and accumulates seconds per limit.

**Ryzen Curve Optimizer preview**: the all-core and per-core Preview buttons send a separate `"op": "preview"` request naming the planned write in `"action"`. The helper validates against the host CPU's supported offset and slot ranges and returns a plan without opening the SMU transport or recording a curve change. A successful write reply reports `verification: "mailbox_acknowledged"`. This describes the firmware's acknowledgement of the command.

**Ryzen live Curve Optimizer offsets**: opening Ryzen Curve or clicking *Refresh live CO* runs `ryzen-co-helper` with `{"op":"read_curve"}`. The helper serializes the snapshot with Centurion's CO writes, checks the driver's codename and the RSMU test response, then queries fixed physical slots. The driver provides an atomic mailbox ioctl from `ryzen_smu` 0.3. Legacy sysfs takes the shared ZenSMU lock and checks the hardware RSMU response register before accepting a successful query. The returned slot counts must match the Linux physical core counts per CCD. The all-core value is the common offset when all slots agree. Readback requires a complete physical core topology and firmware that supports the query (Cezanne, Rembrandt, Phoenix, Hawk Point, Dragon Range and Fire Range). The Centurion driver under kernel lockdown may refuse these queries. The read does not change offsets or record a curve write.

**GPU test** (`crates/centurion-gpustress`, `gui/src/gpustress.cpp` logic + `tests/gpustress_test.cpp`, `gui/src/gpustressbox.cpp`; spec `docs/GPUSTRESS.md`): Health → Curve stability. Vendor-neutral Vulkan 1.1 compute, run as the user; the tool never touches clocks or curves, it loads the GPU while the user's curve is in effect. `ash` loads `libvulkan.so.1` at run time (none → `init_failed`); the WGSL shaders in `shaders/` are compiled to SPIR-V by `naga` in `build.rs`. `centurion-gpustress list` prints the devices (PCI address via `VK_EXT_pci_bus_info`, else a unique vendor/device match in sysfs; CPU implementations as `"type":"cpu"`, hidden by the GUI); `vram --device <pci> --percent 10..95 --seconds <s>` and `core --device <pci> --seconds <s> [--load mix|classic|exact|droop|step]` print JSON lines `start` / `progress` / `error` / `end` (16 error lines per pass, 200 per run; exit 0 pass, 1 errors, 2 device lost, 3 init failure, 4 stopped by SIGTERM/SIGINT). VRAM: chunks of at most 256 MiB from the `DEVICE_LOCAL` heap (share of the `VK_EXT_memory_budget` budget not yet used, keeping 256 MiB free), dispatches of 8 MiB up to a whole chunk and as many of them per submission as take about 75 ms (sized from measured times, starting small). Up to three submissions are in flight, each with its own fence, timestamps and result region, so the GPU does not wait for the host; `end` reports the measured `gpu_busy_pct` and `submit_ms_max` (a fence not signalled within 10 s is a hung GPU: `device_lost`, exit 2); patterns addr / walk1 / walk0 / solid / random are a stateless function of (pattern, global word index, pass), so the check recomputes the expected word and keeps no copy. Core takes turns between four loads (`mix`, the default; `--load` runs one alone). `classic`: 1 Mi invocations of dependent f32 FMA + integer mixing, the first two runs must agree and become the reference, every later run is compared with it on the GPU; one dispatch is calibrated to about 100 ms (50–250 ms accepted) and the seed (new reference pair, recalibration) changes every 60 s. `exact`: `a*b+c` with whole numbers up to 2^24, which f32 must return exactly, compared in the shader with the integer unit and for 64 words a pass with the CPU; no reference run. `droop`: the same steps in bursts of 16–8192, broken off by 1–8 dependent reads of a table of up to 256 MiB between two `workgroupBarrier`s, every pair swept. `step`: `exact` work in pieces of 10–100 % after 1–200 ms idle, left out of `gpu_busy_pct`. `start` says `suite` (3 = the present mix, in which every load runs at least once) and `end` has passes, errors and GPU seconds per load; the record keeps both (`suite`, `test_loads`), and `uvevidence.cpp` marks a core pass with a lower or no `suite` as weak: any current pass outranks it and the planner asks for a new test. Build feature `fault-inject` (tests only) corrupts one word after the write of pass 3 / disturbs one invocation (loads with known results: one that the shader and one that only the CPU can see). The GUI follows the Memory test: verdict pass / fail / incomplete, kernel events from `CurvePage::onFault` count as faults when they are of the tested GPU's vendor (`vendor_id` of `list`: `xid` except 45 / 154 for NVIDIA, `amdgpu` for AMD, `igpu` for Intel) and do not name another PCI address, the run is killed `seconds + 120` s after start, the verdict is decided 3 s after the tool exits so the kernel events the failure caused (delayed by the Monitor's debounce) still count, and it is not offered while an NVIDIA dGPU is on the bus but unusable. With a restricted kernel log (`CurvePage::setKernelLog(false)`, see Memory test) the box shows a note that GPU errors are not counted and each result gets `"kernel_log": false`. Results: `$XDG_STATE_HOME/centurion/gpustress.json`, JSON array, newest 50, with the GPU curve state in effect at start. Stored as `"verdict": "running"` with `boot` at start; `settle()` turns that into `crashed` (another boot) or `incomplete`, as for the CPU test. On NVIDIA `GpuLoadMeter` reads NVML once a second in its own thread and stores averages (`mhz`, `watts`, `celsius`, at least 20 samples).

The opt-in core experiments `power-1/2/4`, `power-mem64/256` and `droop-fma-control/barrier/fma` provide FMA and table-load comparisons without changing the default mix. The output records parameters, checked bytes and completed FMA operations; a single profile remains suite 1. The power comparison window excludes the first five seconds of active work and requires at least 30 intervals, 20 valid samples and 80% coverage. A changed or unreadable GPU journal excludes single-curve evidence. Compare separately on real hardware; the tool cannot establish transient voltage droop from averaged telemetry. See GPUSTRESS.md for limits and experimental CLI options. The selected AMD/Intel PCI device also supplies best-effort active-only sysfs telemetry; memory clocks use separate counts, and experimental runs retain complete shader-reported XOR bit counters and VRAM logical throughput. The undervolt planner requires measured complete Mix exposure for strong positive evidence. VRAM alternatives are opt-in: fused verify/invert with deterministic complement and alternating slice order, and combined profiles with separate FMA reservations and drained-queue interleaving. They require verified coverage of both relevant parts and preserve the default pattern sequence.

**CPU test** (`crates/centurion-cpustress`, `gui/src/cpustress.cpp` logic + `tests/cpustress_test.cpp`, `gui/src/cpustressbox.cpp`): Health → Curve stability. Own crate because the AVX-512 intrinsics need Rust 1.89. Run as the user; touches no clocks or curves. `info` prints the online physical cores (`thread_siblings_list`, first logical CPU first, L3 id) and the loads this CPU runs (`sse` always; `avx2` = AVX2 + FMA; `avx512` = AVX-512F, runtime detection). `percore --load L --seconds S [--cycles N] [--transitions] [--cpus LIST]` pins one thread (`sched_setaffinity`, checked with `sched_getcpu`) to the first logical CPU of each core in turn; `allcore --load L --seconds S [--transitions]` one thread per online logical CPU. Work: a chunk (about 15 ms) fills a 256 KiB buffer from its seed (8 seeds, rotating), then iterates the logistic map x ← 3.99·(x − x²) on 8 / 16 / 32 doubles (scalar SSE2 / 256-bit FMA / 512-bit FMA), an integer multiply-shift chain that absorbs every double's bits before each step (so a wrong bit cannot be rounded away), and a dependent load-xor-store walk through the buffer; the result is a 64-bit hash. Before the test the 8 reference hashes are computed on two CPUs at once (the first and last tested); on disagreement a third decides per seed and the outvoted CPU counts as failed; no majority = `fail`. A CPU's first wrong chunk ends its turn (per-core: the next core; all-core: that thread stops). `--transitions`: the last third of each core's time (all-core: of the run) sleeps 1–200 ms after every chunk. JSON lines `start` / `core` / `progress` (1 Hz) / `error` (200 lines max) / `core_end` / `end` with `failed` CPUs; exit 0 pass, 1 errors, 3 init failure or bad arguments, 4 stopped (SIGTERM/SIGINT, checked after every chunk). `--load fftram` squares one FFT per chunk whose 40 bytes a point exceed 1.5 × the L3 its threads share (2^17–2^23 points; refused when it needs over half of the free memory); a wrong result there can come from RAM, so CO Search does not use it. `--load int|fp|cache|mem|transient|mixed` (`zen.rs`) are the six workloads of ZenSMU 0.13.15 with the reference check described above instead of its second run on the same core; `mem` uses 128 MiB per thread (32 MiB with more than two threads) and the same free-memory rule. In the GUI `co` takes whole minutes (`--cycles`) and `hop` one duration for the run; both hide the rounds and disable the transitions box. Build feature `fault-inject` (tests only) corrupts the 4th chunk on the highest-numbered CPU. GUI: verdict as the GPU test; `mce` and `lockup` events from `CurvePage::onFault` count as faults and the CPU they name (`CPU 3:` / `CPU#3`) is listed; the run is killed `total + 120` s after start; verdict 3 s after exit. The record is stored as `"verdict": "running"` (with `boot` and the current `cpu`) at start and at every `core` line; on the next start of the GUI, `settle()` turns such records into `crashed` (another boot: the machine went down with that CPU loaded; a notification is raised) or `incomplete` (same boot). AMD only: *Hold the "CO validation" preset* sends tune-helper `{"op": "apply", "mode": "game", "preset": "CO validation", "values": OptimizeTab::builtinValues(…), "owner_pid": <GUI pid>}` before the run and `{"op": "release", "owner_pid": …}` after it: the game-session layer restores the previous tuning, and a dead GUI's session is pruned like a dead launcher's. Records: `$XDG_STATE_HOME/centurion/cpustress.json`, newest 50, with `curve` = `CurvePage::currentState("cpu")` (Curve Optimizer or Intel undervolt journal state), `vendor`, and for a `profile:NAME` curve on AMD `profile_hash` (first 16 hex digits of the SHA-1 of the profile file). The Ryzen Curve tab shows the newest pass / fail / crashed record whose curve and hash match the selected profile (`cpustress::verification`). For that, the Ryzen tab now names the profile in `set_coall` / `set_coper_batch` (`"profile"`, journalled as `profile:NAME` by ryzen-co-helper) while the grid is unchanged since the profile was loaded or saved.

**CO cycle and CO Search** (`crates/centurion-cpustress/src/co.rs`, `cowork.rs`; `gui/src/costrategy.cpp` + `tests/costrategy_test.cpp`, `gui/src/cosearchdialog.cpp`): Normal `--load co` cycles are 60 s: 40 s steady FFT/NTT, then ten 2 s load-transition patterns (5/5 ms, 1 ms gaps, partial cores, kernel swaps, deep idle, random bursts and so on). `--seconds 24` selects quick probes: 12 s steady and those SAME ten load-transition patterns at 1.2 s each, rather than skipping idle/boost coverage; only `24` and `60` are accepted. A phase line reports sampled clocks; `--kernel` selects the starting algorithm and subsequent cycles rotate. All-core CO Search descends from its start (default -5) by 5, then by 1 after a failure, and tests the best-ranked CPPC cores alone before all cores; its confirmation backs off by 1 (2 after a crash). Per-core CO Search tests one physical core at a time with every OTHER core at stock, CCDs alternating, from that core's own Start (typed, or from a saved profile; default -15) in steps of the chosen size (default 1). The first failure after a pass ends the core at its last pass; a failed Start climbs back towards stock. The whole set then gets the 30-minute verification (single-core co cycles alternating with all-core `power` loads at the package power limit, and `percore --load hop`: one thread jumping between the undervolted cores over every ordered pair, see `docs/CO_STRESS_RESEARCH_2026-11-27.md`); a failure backs the named core off by 1, or every undervolted core when none can be named (2 after a crash). Rules: `docs/CO_SEARCH_PERCORE_RULES_2026-11-20.md`. Passing is not long-term stability. CO Search has no temperature cutoff of its own: firmware thermal control is unaffected, throttle warnings are logged, and **critical** thermal platform emergencies abort. It runs on AC power only (not started on battery; unplugging stops it with a stock reset). The optional scene cannot apply a separate CPU curve. The journal (version 3) at `$XDG_STATE_HOME/centurion/co-search-session.json` must be durably saved **before** every SMU write. On the next start: a machine restart during a trial records its value in the persistent crash guard (never tried on that core again; an all-core trial's value goes to `co-search-allcore-guard.json`, and all-core searches never go to it or below); the application dying while the machine kept running fails the value in that search only; an application quit after a confirmed stock reset runs the trial again. Discarding a journal of the current boot resets the curve to stock first. The final result is saved as a Ryzen Curve profile without automatic application, and a stock reset is attempted after every search.

**Legion Pro 5 16IRX8 with unread ACPI tables** (`machine::unread_firmware`): every 82WK whose BIOS is neither KWCN47WW nor KWCN54WW (`machine::kwcn_firmware`). The DSDTs of those two come from Lenovo's packages `kwcn47ww.exe` (586610 bytes, the size of the DSDT on a KWCN47WW laptop) and `kwcn54ww.exe` (586873 bytes). `\_SB.GZFD`, the device with every Lenovo WMI method, is the same in both; the 54 only adds EC events for a DPTF policy (`ODV3`) and three EC flags in space that was unnamed before. The fan curve is the one exception, on a KWCNnnWW BIOS and in the Custom profile (`fan_table::write_gate`). `legion_wmi::acpi_raw` refuses each call that is not a known read, `set_igpu_mode` refuses before it releases the NVIDIA driver, and `legion-firmware-helper` refuses `boot_logo_set`. The archive of a KWCN47WW laptop (kernel 6.18, no disassembled tables) confirms only kernel interfaces: `ppt_pl1_spl` 30-135 W (default 70), `ppt_pl2_sppt` 55-190 W (default 119), `ppt_pl3_fppt` without a range (never written), the profiles of `lenovo-wmi-gamezone` and `charge_types`. All three `current_value` files read 0 there (taken in `low-power`). To open another BIOS, its DSDT has to be read the same way.

**PL1 and PL2 on KWCN47WW and KWCN54WW** (`legion_wmi::kernel_id_misses`): the DSDT's WMAE compares the whole id, `0x01020000` (PL1, EC CCP1) and `0x01010000` (PL2, EC F5E0), with the thermal mode byte 0. `lenovo-wmi-other` in Linux 6.18 fills that byte (0xFF in Custom, else the mode), so no branch matches: a get returns 0 and a set does nothing while the sysfs write succeeds. Centurion therefore treats both as WMAE limits there (as LenovoLegionToolkit does, which masks the byte out), takes min, max and step from the kernel attribute, and refuses without it. A set changes the running limit only in Custom (`CTMD == 1 && EXMF == 0`); otherwise the EC only stores it. Source: the DSDTs of both packages. Not tried on a laptop.

**Four limits without a kernel attribute on the same two BIOS versions** (`legion_wmi::KWCN_LIMITS`): `ppt_cpu_cl` `0x01060000`, `cpu_temp` `0x01040000`, `gpu_temp` `0x02030000`, `ac_offset` (`gpu_nv_ac_offset`) `0x02040000`, again with the mode byte 0. Range, step and default are read from WMI block WQA5 (`7A8F5407-CB67-4D6E-B547-39B3BE018154`, records of six u32: id, flags, default, step, min, max; the Custom row has `0xFF` in the mode byte) and cached for the boot in `/run/centurion/limit-ranges.json`; the list depends on the GPU, so no number of it stands in the code. Without a writable row there, nothing is written. A kernel attribute is used instead once it has a range and a value inside it. `gpu_temp` and `ac_offset` need the NVIDIA GPU awake and are left out of scenes with it off; `ac_offset` also needs the firmware to report the full-power adapter. `cpu_temp` ends in MSR 0x1A2, which `cpu.tcc_offset` and Intel Undervolt write too: status carries `cpu_holds` when the register says something else. The ids and the list were read in KWCN54WW's tables; that KWCN47WW answers the same rests on the comparison of the two DSDTs. Not tried on a laptop.

**Profile names of `lenovo-wmi-gamezone`** (`platformprofile.h`: `pp::meaning`, `profile_meaning` in `centurion-gamemode`): before Linux 7.0 the driver calls Extreme `performance` and Performance `balanced-performance` whenever it offers both; from 7.0 on Extreme is `max-power`. Labels, icons and texts follow the meaning. The word that is stored and written stays the kernel's.

**Intel turbo, PL4 and RAPL sources.** MSR 0x1A0 bit 38 (turbo disabled by the firmware) is only read: `no_turbo` then reads 1 and cannot be cleared, so *Core performance boost* refuses with `by: firmware`. PL4 (`peak_power`) is taken from `intel-rapl:0` or, where that has none, from `intel-rapl-mmio:0`; `pl4` stock records carry the zone. `cpu.rapl_pl1/2` report `rapl.sources` (name, package, watts, enabled) and `rapl.tdp`; `constraint_N_max_power_uw` is the rated power. The ceiling is the firmware attribute's `max_value`; where there is none, the higher of the rated power and the untouched boot snapshot, and without either the write is refused.

**PL1 tau** (`legion_wmi::status`, Firmware tab): WMAE get `0x01070000` returns the EC's F5E4 decoded to seconds (20, 24, 28, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160; default 56). The SMCN19WW DSDT stores a set only in the EC and passes it nowhere else, and the encoding is Intel's time-window format, so on AMD the effect of a write is unknown; the value is reported as `pl1_tau_s` (when > 0) and shown read-only. It is written where LENOVO_DISCRETE_DATA lists its values (`legion_wmi::allowed_values`), only to those: 13 steps on the 16IRX8 (82WK) with BIOS KWCN47WW or KWCN54WW. On other models also only while the kernel has no range for it and the range list does not mark it as not writable. Not tried on a laptop yet.

**Temperature limits on other models** (`legion_wmi::own_limit`): `cpu_temp` and `gpu_temp` of `KWCN_LIMITS`, same ids with mode byte 0, where the kernel has no range for them and LENOVO_CAPABILITY_DATA_01 has a Custom row with flags 7 and bounds. That their DSDTs take mode byte 0 is an assumption from the 16IRX8 and 16AFR10H; a value that does not read back plausibly is never written. The window learns of these rows and of PL1 tau from the helper's status and keeps `wmi_listed` per attribute in `~/.cache/centurion/fwattr-ranges.json` (bound to model and BIOS), so scenes and game launches find the route before the page was opened; the root helper checks again. `ppt_cpu_cl` and `ac_offset` stay on the 16IRX8.

**Live verification** (`SceneEngine::verifyPower`): limits with a kernel range are compared in sysfs, those written over WMI against the helper's `status`. No value there (no acpi_call, GPU off) = unverified; another value = the step fails.

**NTSYNC** (`centurion-gamemode`, Optimizations → System at game start): tune.json `"ntsync": true` makes WRAP / RUN set `PROTON_USE_NTSYNC=1` before exec when `/dev/ntsync` is readable and writable for the user (`access(R_OK|W_OK)`) and the variable is not set already; otherwise a log line. The GUI shows whether the device exists and is usable.

**Curve journal and stability** (`ocjournal.rs` in both crates, `gui/src/curvepage.cpp`): ryzen-co-helper, intel-uv-helper, nvcurve-root-helper and the `nvcurve` command append `{"t","boot","kind","state"}` to `/var/lib/centurion/oc-journal.jsonl` (0644, rotated at 256 KiB) after every successful curve write, and after a rollback to stock. Health → Curve stability builds per-boot timelines (boot start / end from `exposure.json`, stock from each boot's start) and attributes the saved Xid / GSP / D3cold (GPU) and MCE / lockup (CPU) lines of `health.log` to the state in effect; Xid 45 / 154 are follow-ups and not counted. Guard: a new Xid 13/31/43/61/62/69/109/119/120 with a non-stock GPU curve raises a notification and — opt-in — runs `reset_gpu_curve` (never after Xid 79, never while the dGPU is unusable); an MCE / lockup with a non-stock CPU curve does the same with the CPU helper's `reset`. At most one reset per minute.

**Trial apply** (`gui/src/trialbar.cpp`; gui.ini `nvidia/trial`, `ryzen/trial`, `intel/trial`): 30 s after a successful apply the tab's own reset runs unless *Keep* is pressed; a reset or a new apply ends the trial.

**Monitor repeats and *Mark all seen*** (`gui/src/healthtab.cpp`; gui.ini `health/seen_ms`): an event with the same boot, kind, code and raw title as the newest row, within 300 s of kernel time, updates that row (`×N`) instead of adding one; `groups_` keeps the newest row per key and forgets it when the 500-row cap drops it. The counters only count events whose wall-clock time (kernel µs + boot time) is after `seen_ms`. The Overview gets the same boundary as `kernel_seen` (seconds) and drops the older `health.log` lines before counting (`overview::unseen_log`), so the kernel card and the Home badge agree with the Monitor.

**Lid watch** (`gui/src/lidwatch.cpp`; gui.ini `sleep/bag_warn_min`, default 10, 0 = off): UPower's `LidIsClosed` on `org.freedesktop.UPower` (system bus, `PropertiesChanged` plus one `Get` at start-up). Closing starts one single-shot timer; opening stops it. When it fires, a `/sys/class/drm` connector other than eDP / LVDS / DSI reading `connected` cancels the warning; otherwise the CPU temperature (k10temp / zenpower / coretemp `temp1_input`) and the fastest `fan*_input` go into one tray notification. Nothing is polled and no helper runs.

**Cooling fan checks** (`crates/centurion-helpers/src/cooling.rs`, `centurion-cooltest`): each run stores `fans` (mean rpm per fan over the steady window) and `fan_spread` = (max − min) / max in percent; `assess` turns a rise of 15 points or more over the baseline's spread into a `fan_split` watch reason, and runs without `fan_spread` (older records) are not judged for it. The fan max test is driven by the GUI, not the tool: `CoolingPage` saves the Home tab's fan targets and mode through `FanControls` (wired in `mainwindow.cpp` to `HomeTab::fanInfo / setAllFansMax / setAllFansAuto / setFanTarget`), reads `centurion-cooltest fans` every 2 s for 35 s (5 s before, 30 s at maximum), then restores the fans (all Auto, then the fixed targets; waits for pending Home writes) and calls `centurion-cooltest fanmax --peaks …`. The first clean fan test under a key is stored in `fanmax.json` (`{key: {"t", "peaks"}}`); later peaks are compared by `check_fan_peaks` (warn at 8 % below baseline per fan). `forget` removes both the runs and that key.

**Drift detector** (`gui/src/driftwatch.cpp`): reference snapshot ~20 s after a scene finished or a game scene changed, and whenever tune-helper's state (source, preset, changed keys) differs from the one the reference was taken for; checks 30 s after a power-source change and every 10 min (`tune-helper describe` light, as the user, + the active scene's firmware attributes + the platform profile). Compared in the same read-back form, so representation differences never count. Skipped while a game session runs or a calibration holds the machine. Culprits listed: running power-profiles-daemon, tuned, auto-cpufreq, thermald, system76-power, ananicy-cpp, laptop_mode, powertop, cpupower, gamemoded, and TLP when its service is enabled.

**Sleep** (`packaging/sleep/centurion-sleep-log`, `gui/src/sleeppage.cpp`, `wakeup.rs`): the system-sleep hook (elogind `40-centurion-sleep-log`, systemd `system-sleep/centurion-sleep-log`) keeps a pre-sleep snapshot in `/run/centurion/sleep-pre` and appends one JSON line per sleep to `/var/log/centurion/sleep.log` (start, end, selected mode, the state the kernel logged as entered, energy before / after, capacity, status, dGPU runtime_status before / after, `last_hw_sleep`, wake IRQ, wakeup sources whose count rose). Reads sysfs and the kernel log only; never blocks a suspend. Wake sources: tune-helper `wakeup_set` {device, enabled} toggles `/proc/acpi/wakeup` (read before, read back after) and records the choice in `/etc/centurion/wakeup.json`; `tune-helper boot` (centurion-tune) restores it at every boot.

**Automatic backups** (`gui/src/backuppage.cpp`): checked 3 min after start and every 6 h. When the newest configuration archive in the folder is older than *auto_days* (default 7), `backup-helper config_backup` runs as the user with tag `auto`; only `…-auto.tar.gz` beyond *auto_keep* are pruned. System images need root, so only a reminder (at most once per 20 h) when the newest `backup-*` image is older than *remind_days* (default 30, 0 = off).

**Fan curve assistant** (`gui/src/fanassist.cpp`): CPU limit (the preset's `cpu_min`–`cpu_max`, within the firmware's `cpu_temp` range) and GPU limit (`gpu_temp` range), written through fwattr-helper in one batch, snapped onto the firmware's step grid, only when changed and only in the Custom profile; without `cpu_temp` the curve assumes 100 °C. Presets built into the program, or from `~/.config/centurion/fan-presets.json` when the user creates one (`{"presets": [{"name", "level", "cpu_min", "cpu_max", "ramp_from"}]}`, or `"curve": [10 levels]` in place of level / ramp_from, used as it is; built-in: Quiet / Balanced / Performance / Max, each with its own `curve`, CPU 85–89 / 92 / 95 / 100 °C; a file that does not parse or validate — level 1–10, 0 < cpu_min ≤ cpu_max, 0 < ramp_from < cpu_min, or a curve of 10 levels 1–10 that never goes down with its last three ≥ 3 / 5 / 7 — is reported and the built-in presets used): shaped on the EC temperature steps of the fan whose thresholds reach the hottest (the CPU's; sensor ids differ per model), the step in use at the limit (last threshold ≤ limit) gets the holding level, steps below ramp to it from level 1 at `ramp_from`, steps above hold it up to limit + 8 °C, then 10 (three hottest steps ≥ 3 / 5 / 7, as the helper requires). The curve only goes into the editor.

**Kernel log view** (`gui/src/klogview.cpp`, `klogpage.cpp`): the saved lines (`persist`'s format) are parsed by `klogview::parse`; `normalize` replaces every digit run with `#` (the repeat key), `group` collapses rows per key, and `firstBoots` maps each key to the boot tag of its first occurrence in the whole saved log, so *Only new* is judged over all boots whatever the scope. Muted keys are `normalize(msg)` in `gui.ini` `klog/muted`. The right-click menu finds the key of a row by its rendered line text (`rowKey_`). Test: `gui/tests/klogview_test.cpp`.

**Console** (`gui/src/consolelog.cpp`, `consolepage.cpp`; Health → Maintenance → Console): every `QProcess` the GUI creates is passed to `consolelog::watch(p[, stdin JSON])` on the next line, before the caller connects its own slots (a `QProcess` member: in its class's constructor, before the first `connect` to it; `gui/tests/console_watch_static_test.py` enforces both; `startDetached` goes through `consolelog::detached`). The watcher logs the command line when the program starts (or fails to start), each stdout / stderr line and the exit code with the elapsed time. It never consumes output: on `readyRead` / `channelReadyRead` it peeks the channel buffer, and since callers read from the front, the already-logged bytes still in the buffer are a suffix of what was logged; the logged count is re-read by a zero timer after the caller's slots, and the last 512 bytes logged settle the cases without an event loop (`waitForReadyRead` loops, polling timers). `consolelog::installMessageHandler()` (main) adds Qt messages and chains to the previous handler. Lines live in a mutex-guarded ring of 20 000 (128 KiB per program and channel, 4000 characters per line; a channel whose output looks binary — a NUL byte or over 5 % control characters, as raw screen or audio capture — gets one note and is not read further), never on disk; `consolelog::masked` replaces `pin` / `*_pin` / `*passphrase*` / `*password*` / `*secret*` / `*token*` JSON values (also in a cut-off line) and age secret keys. The page appends only while visible and catches up on show. Test: `gui/tests/consolelog_test.cpp`.

**Notifications** (`gui/src/notifyprefs.cpp`, `notifydialog.cpp`, `tray.cpp::gatedNotify`): `HealthTab::alert(category, severity, title, message)` carries the notifyprefs key (`kernel`, `network`, `backup`, `curve`, `smart`, `heat`) and, for kernel alerts, the worst severity (`error` / `critical`). `notifyprefs::decide` is the whole gate (Show / Hide / Defer); the Tray holds deferred lines while `scenes::gameSessions() > 0` (`/run/centurion/tune/state.json`, written by the game hooks) and sends one summary from `flushDeferred()` when a game ends (`LauncherWatch::gameEnded`, or `SceneEngine::activeSceneChanged` with a non-game scene). Settings in `gui.ini` `notify/off`, `notify/critical_only`, `notify/defer_game`. Test: `gui/tests/notifyprefs_test.cpp`.

**Fan guard and crashes.** The temperature guard is a timer in the GUI (`HomeTab::checkFanGuard`). While it is armed the GUI also holds
`legion-profile-helper --fan-guard` open: stdin closing without a `release` line writes 0 to every fan target. The helper ignores TERM, HUP
and INT, so it survives the session teardown until the GUI's pipe closes. It does not survive a SIGKILL of the whole cgroup.

**Charger history** (`gui/src/batterypage.cpp`, `batteryadvice.cpp`): on every tick the page adds the seconds on the charger to `ac_days[today]` (and those at capacity ≥ 98 % to `full`), using the same monotonic-gap rule as the scene statistics, so a suspend ends the stretch. For `ac_drain`, both samples must see a system supply online. Inference from battery status alone is insufficient. A fall of at least one percentage point or 0.01 Wh counts independently of the status string. Energy estimates based on live voltage are excluded. The GUI saves the first decrease immediately and updates the same row on consecutive drops in the same scene. Each row stores the start `t` in epoch milliseconds, sampled duration `sec`, starting scene, and the observed losses `wh` and/or `pct` (percentage points). HC18 groups by local start date and accepts older Wh-only rows. Tests cover both paths in `hometab_test.cpp` and `healthcenter_test.cpp`. `batteryadvice::evaluate` decides the Long_Life advice from the last 30 days; `parseChargeTypes` reads the bracketed mode from the battery's `charge_types`. The button calls `legion-profile-helper` `charge_type` through `privileged::run`, as Home does. Test: `gui/tests/batteryadvice_test.cpp`.

## Network: traffic ledger, Wi-Fi, blocklist subscriptions

- **Traffic** (`crates/centurion-helpers/src/traffic.rs`, `netguard.rs` `acct_*`): with `traffic: true`
  in `/etc/centurion/netguard.json` the daemon sets `net.netfilter.nf_conntrack_acct = 1` (logged in
  `writes.log`), opens a NETLINK_NETFILTER socket on groups NEW (1) and DESTROY (3), and adds an `ct state
  invalid counter` rule (no verdict) so conntrack tracks local flows. At NEW the owner is looked up while the
  socket exists (sock_diag, then `/proc/<pid>/fd` in batches); at DESTROY the counters are added to that
  program's day in the ledger. Forwarded flows (no local socket) are ignored. Totals are written at most every
  10 s (`TRAFFIC_FLUSH`) and on stop. File: 0640 root:wheel, 90 days, 256 programs per day (rest under
  `(other)`). Connections the daemon did not see open are not counted.
  The conntrack socket has a 4 MiB receive buffer (`SO_RCVBUFFORCE`); if a burst still overflows it
  (`ENOBUFS`), the lost events' connections are not counted and the daemon log says so (at most once a minute).
- **Wi-Fi** (`wifi.rs`): `iw dev <if> link` and `iw dev <if> station dump`, unprivileged, through the
  user op `netguard-helper {"op":"wifi"}`. The first `/sys/class/net/*` with `phy80211` or `wireless`, one whose `operstate` is `up` first.
  The tab also counts this boot's `WIFI` lines in `health.log` (tail only, reread when the file changes). Warnings:
  signal below −75 dBm; retries above 10 % or failures above 2 % of transmitted packets (since association).
- **Blocklist subscriptions** (`gui/src/blocklistsubs.*`, `netpage.cpp` `updateSubscription`): stored in
  `gui.ini` as `netguard_subs/N/*`. The GUI downloads over https (30 s timeout, 8 MiB cap), parses
  (`parseBlocklist`: at most 100 000 tokens), and sends one `blacklist` request: `add` = new list, `label` = the subscription name,
  `replace: true` (the helper drops the group's old entries before adding, so an entry stored in another form —
  a range split into CIDR blocks, `1.2.3.5/24` stored as `1.2.3.0/24` — is not removed again). The helper validates every entry
  and saves once, so a refused request changes nothing. The blacklist cap is `MAX_BLACKLIST = 100 000`; the
  helper request limit is 4 MiB and the config read limit 8 MiB.

## Health analysis ops (read-only)

The Health pages use five read-only ops. They run as the user through `tune-profile-helper` (no pkexec) from `gui/src/userhelper.cpp` (QProcess, 15 s timeout, the last stdout line is the reply). They write nothing to the system and never query the dGPU through NVML or `nvidia-smi`.

- `{"op":"overview","battery":bool,"dgpu":bool,"backup_dirs":[abs dirs],"kernel_seen"?:epoch,"unclean_seen"?:epoch}` → `{"ok":true,"cards":[{"id","level",…}],"worst":n}`. Analysis in `crates/centurion-helpers/src/overview.rs`. Levels: −1 no data, 0 ok, 1 watch, 2 attention. Card ids: `kernel`, `unclean` (`unclean_seen` = start of the newest unclean boot marked reviewed, `gui.ini` `health/unclean_seen`; boots up to it count in `reviewed`, the card returns `newest` for the button), `battery` (with a battery), `cooling`, `disk`, `backup`, `dgpu` (NVIDIA only), `sleep`. `disk` is decided from `smart.json` (one SMART sample per drive and day, written by *Drive health* and `SmartWatch`; this op never reads SMART itself, which needs root): drives with a sample in the last 30 days, by the rules of the *Drive health* cards — `faulty` (critical warning, failed self-assessment, spare below its threshold → level 2), `caution` (life used ≥ 80 %, or more media errors than in the first sample of the window → level 1); the card returns `disks`, `faulty`, `caution`, `date` (newest sample) and `name` (model of the worst drive). No sample in 30 days: level −1.
- `{"op":"dgpu_usage"}` → `{"ok":true,"today":{…},"wakes":[…],"power":{…}}`: the analysis of `$XDG_STATE_HOME/centurion/dgpu.json` (default `~/.local/state/centurion/`). The GUI writes that file (`gui/src/dgpuusage.cpp`), not the helper: one sample a minute from the Battery use tick, plus one row per wake-up with the holders found at that moment. Format, version 1: `days[YYYY-MM-DD][bat|ac]{awake_ms,asleep_ms}`, `power{awake|asleep}{sec,wh}`, `wakes[{t,holders}]`. Battery intervals count only when the energy difference is plausible (0 to 50 Wh) and no suspend lies in between.
- `{"op":"battery_trend"}` → `{"ok":true,"status","samples","health","months_to_80"}`: the wear forecast for Battery use. Least squares of health (full ÷ design, %) over the daily `capacity` samples of `battery.json` from the last 180 days. `status`: `insufficient` (under 30 samples; no forecast), `no_decline` (flat or rising), `at_or_below` (already 80 % or less), `ok` (with `months_to_80`). Analysis in `crates/centurion-helpers/src/trends.rs`.
- `{"op":"event_days"}` → `{"ok":true,"days":[{"d":"YYYY-MM-DD","kinds":{kind:n}}]}`: kernel events per local day and kind for the last 30 days, oldest first (Monitor's chart). Counted from the last 2 MiB of `health.log.1` and `health.log`, so older lines of a long log are not counted. Analysis in `trends.rs`.
- `{"op":"diag_report","version":…,"dgpu":bool}` → a preview `{"ok","files":[{name,status,bytes,masked,text}],"masked"}` (64 KiB of text per file). Add `"out":"/abs/x.tar.gz"` to write the archive instead: mode 0600, written to `.partial` and renamed, reply `{"ok","file","bytes","included"}`. Collection and scrubbing (serial/UUID → `<hidden>`, MAC → `<mac>`, IPv4 → `<ip>`, kernel addresses → `<addr>`) live in `crates/centurion-helpers/src/diagreport.rs`; the list of files is in HANDBOOK §9.

The GUI pieces are `overviewpage.cpp` (cards, refresh, report button), `reportpreview.cpp` (the preview dialog), `dgpupage.cpp` (usage and wake-up rows) and `batterypage.cpp` (the sample call).
