# Centurion — Handbook

A short, task-by-task guide. For what each feature is, see the
[README](../README.md); for internals, [TECHNICAL.md](TECHNICAL.md) and
[AUTOTUNE.md](AUTOTUNE.md). Hover any setting in the GUI — every row has a tooltip.

**Golden rules**

1. Change one thing at a time, test, then save it as a profile.
2. Everything has an undo: *Restore originals*, *Reset*, *Factory reset*, *↺ Return to boot-guard defaults*.
3. Firmware-level changes (BIOS memory timings, BIOS CPU OC, GPU MUX) ask for the admin password — read the warning first.

---

## 1. First ten minutes

1. Install ([README → Install](../README.md#install)), log out and in once.
2. Start the app from the menu. It sits in the **tray**; closing the window hides it, *Quit* in the tray menu exits.
3. The first time the window opens, the **setup wizard** walks through the rest; every step can be skipped, and Home → Hardware & Firmware → *Setup wizard…* opens it again (Home → Hardware in Classic).
   - *Your machine* — model, support status, the interfaces found.
   - *Boot services* — tick the ones you want (`centurion-boot-guard` first — it protects the rest) and run the command it shows (root, so the wizard does not run it itself):
     ```sh
     rc-update add centurion-boot-guard boot        # OpenRC
     systemctl enable centurion-boot-guard          # systemd
     ```
   - *Backups* — **Back up the configuration now** immediately writes a copy in the folder shown. Set the interval, automatic copy count and system image reminder in days. A zero interval turns off the corresponding schedule. Only automatic copies are pruned.
   - *Power and scenes* — **Capture current** immediately saves the power profile and readable firmware limits as “Default”. Use Scenes to include fan settings. Set a shortcut for Default, pick AC and battery scenes and optionally reapply after sleep. Enabling switching may apply the current source's scene at Finish. A pause stays in force.
   - *Game launch* — choose a game scene, opt into Heroic/Bottles detection, copy commands for Steam or Lutris, or show the scene and profile in MangoHud when available. Select a game preset under Optimizations before using hooks. Curve settings are preserved.
   - *Health and notifications* — choose desktop alerts, filter hardware errors by severity, or defer notifications until a game ends. Daily SMART checks are a separate opt-in. They require silent helper access and may wake disks.
   - *Review and finish* — review pending changes, optionally choose a page to open, then press **Finish**. Use **Back** to edit. **Skip setup** discards pending edits and leaves manual backups and captured scenes in place. If a save fails, review the remaining changes and retry.

4. Open **Home**, pick a power profile, look at the *Live* box to see sensors work.

## 2. The window and the tray

| Where | What |
|---|---|
| Tabs | Home · Scenes · Firmware · Ryzen / Intel · NVIDIA · AMD GPU · Optimizations · Lighting · Health (only those your machine supports) |
| Tray icon | Click: show / hide the window. Right-click menu: Scene, Power Profile, CPU Curve, GPU Curve, Optimizations, Keyboard Lighting, Fans, Show/Hide, Quit |
| Second launch | Just shows the running window |

The new interface calls Home **Overview** and shows most tabs as icons; point at one for its name. This handbook says Home for both.

Use the tray for daily switching; use the tabs when you tune.

## 3. Home

- **Power profile** — click a card. Applies instantly. *Custom* unlocks firmware limits and the fan curve.
- **Live box** — temps, fans, power, battery (with draw and time left / to full). Updates only while the Home tab is visible (saves power). The dGPU row shows *asleep* or its temperature without waking it.
- **Device box** — battery charge mode, GPU mode (Hybrid / dGPU only, takes effect next boot), iGPU-only mode, Panel Overdrive, Fn lock, camera, USB charging when off / on battery, keyboard backlight level (white keyboards), Instant Boot, Custom in Fn+Q, Flip to start, Super-key lock, touchpad lock, power light sync (the power-button light follows the keyboard backlight). A switch your firmware does not report is simply not shown.
  - **Device info…** (Hardware box) lists what the firmware reports: series, BIOS, interfaces, capability list. Use *Copy report* when filing a bug for another model.
  - **What's new…** (Hardware box) shows the improvements of the last week. The *Important* box above them says what to do after an update: what waits for approval now, a longer PIN, paused boot presets. It opens by itself at each start until *Don't show again* is ticked for that version.
  - **Boot logo…** (Hardware box, only where the firmware supports it) puts your own picture at power-on. Pick any image; it is fitted to the screen on black and saved on the EFI partition (admin password; shows from the next boot). *Restore Lenovo logo* undoes it.
  - **iGPU-only mode** unloads the NVIDIA driver. If the dGPU does not return, press **Bring NVIDIA back**.
- **Fans** — per fan: *Auto*, *Max*, or set a value and press *Set*. **Turbo fan** = EC full speed. **Fan curve…** edits the table used in Custom mode (AC power); new interface: ready-made and saved curves, *Quieter* / *Cooler*, undo, and arrow keys (← → step, ↑ ↓ level, Page Up / Down the whole curve). **Assistant…** sets the firmware's CPU limit (85–100 °C, `cpu_temp`) and GPU limit (`gpu_temp`, the firmware's own range) — the chip throttles there instead of running hotter — and proposes a table for a noise preset, shaped on the firmware's temperature steps. Presets are built into the program; to use your own, copy `fan-presets.json.example` from the program's root folder to `~/.config/centurion/fan-presets.json`, edit it and reopen the assistant: each has a `name`, the fan `level` at the CPU limit (1–10), the CPU limits it offers (`cpu_min`–`cpu_max`) and `ramp_from` (a temperature step, 0–9 as in the editor; steps up to it stay at level 1) — or, instead of `level` / `ramp_from`, its own `curve`: 10 levels, one per temperature step as in the editor (never going down, last three at least 3 / 5 / 7). Stock presets: Quiet / Balanced / Performance / Max, each with its own `curve`, CPU 85–89 / 92 / 95 / 100 °C. An invalid file (including an old `ramp_from` in °C) is reported and the stock presets are used. The limits are set when the proposal goes into the editor (Custom profile) — press *Apply* there to keep the curve.
  - **When the session ends** (logout, shutdown, or a signal that ends Centurion) a fixed fan speed goes back to *Auto*, because nothing watches the temperature any more. This waits at most 5 seconds for the firmware. Fans at *Max* stay as they are, and *Quit* asks first. After a crash or `kill -9` a small watch process returns the fixed fans to *Auto*. If it dies at the same moment (the system kills the whole process group, or Centurion warned that the fan crash guard is not running), open Centurion again and choose *Auto*, or run `centurion-safe-mode`.
- **Memory timings** — *Reload* reads live timings; *Edit timings…* → *Write to BIOS* (admin password; applies next boot; *Restore previous…* undoes it). Wrong timings can stop the laptop from booting — change small steps only.
- **Boot guard box** — appears when a crashed boot paused presets. Fix the cause (usually an undervolt that is too deep), then *Resume boot presets* / *Resume login scene*.

## 4. Scenes

A scene is a **name for a whole setup**. It stores power profile, firmware limits, CPU curve, NVIDIA curve, Optimizations preset, lighting (Spectrum profile / brightness, or the 4-zone keyboard's effect and colours via *Capture*), white keyboard light level, panel Over Drive, the internal panel's **refresh rate**, fan boost, Custom-mode fan curve and an optional command. Each part can stay *Unchanged*; rows only appear where the machine has the thing behind them. The refresh rate is set as you through the desktop's own tool (KDE `kscreen-doctor`, `wlr-randr`, or `xrandr` on X11) at the current resolution — e.g. 60 Hz in the battery scene.

**Make one:** Scenes → *New…* → *Capture current* (copies firmware limits and the fan table) → pick profiles per component → *Save*. *Apply* tests it.

**The scene panel** shows each scene as its picture and name; point at one for what it sets. Corner badges: lightning = the scene for AC, battery = the scene for battery, padlock = locked. Drag to reorder. *Scene options… → Card* picks the picture and its colour: one of eight tones, or your own colour, which is used exactly as it is (Classic: untick *Use exactly this color* for the nearest tone).

**Automatic switching:** tick *Switch scenes with the power source*, choose a scene for AC and for battery. The tray has *Pause scenes* — while paused nothing is written automatically, even on plug / unplug.

**Automatic app and game rules:** each rule names an app (its process, picked from the running ones or typed), any game that Feral GameMode reports, or one such game, and **any of your saved scenes**. On AC power the first matching rule applies its whole scene. When the app closes, Centurion applies the scene that was active before, also one you applied by hand. Rules have their own switch and work without *Switch scenes with the power source*.
- What the scene before does not set stays as the rule's scene left it; the window names these settings under the rule.
- A rule never approves new firmware limits, curves or commands. Apply its scene once by hand first.
- If you apply another scene while the app runs, your choice stays: the rule waits until the app has closed and started again.
- Rules wait on battery, while the automatic scenes are paused, after a crash (*Resume* on Overview) and for a game that Game Launch looks after. The Scenes page says which.

**Scene options…** (stored with *Save* on the Scenes page; a dot marks the tabs that hold settings):
- **Card** — picture, colour and the overlay shown when the scene is applied.
- **Layers** — build a scene on others. They are applied in the listed order, a later one wins, and the scene itself wins over all. The table shows what comes out and from which scene. Commands, shortcut, card and rules are not taken over.
- **Devices** — resolution and rate from the modes the screen offers now, scale, HDR, colour source, live lighting effect. A resolution replaces the refresh rate on the Scenes page.
- **Actions** — commands before, after, on failure, when another scene takes over and on return. No shell is used: write `sh -c "…"` for pipes, `~` or variables.
- **Adaptive** — temperature control for the two strongest profiles (Extreme and Performance, or Performance and Balanced Performance). Custom has the temperature limits of the firmware instead.

**Game start:** Optimizations → Game launch → *System at game start*: the first game switches to the chosen scene, the last exit switches back.

**Shortcut:** click the *Shortcut* field of a scene, press a key combination (e.g. Ctrl+Alt+1) and *Save*. To replace it, enter the new combination and save again. Centurion renews its portal session immediately. Confirm the desktop prompt if it opens. The line under the field shows the key the desktop assigned. Where the portal offers it (interface version 2), *Change on desktop…* opens its shortcut dialog directly. Without the portal, bind `centurion-gamemode SCENE "Name"` in the desktop's shortcut settings instead. A copied scene starts without a shortcut.

**In games (MangoHud):** tick *Show the active scene and power profile in games* under Automatic switching. It adds a marked block to `~/.config/MangoHud/MangoHud.conf` (`custom_text=Centurion` + `exec=cat $XDG_RUNTIME_DIR/centurion-overlay`, a file Centurion keeps current while it runs — empty when it is not running), shown from the next game start. Blocks added by older versions run `centurion-gamemode OVERLAY` instead and keep working; untick and tick again for the new form. MangoHud runs `exec` only with `legacy_layout=0`, which draws only the listed elements, so when your file does not use that layout the block also lists MangoHud's defaults (GPU, CPU, FPS, frame time). Unticking removes the block and leaves the file as it was.

**Scripts:** `centurion-gamemode SCENE "Name"`, or the D-Bus API (section 10). Export / import scenes from the Scenes tab.

## 5. Firmware tab

Needs **Custom** profile for most limits.

- **CPU PL1 / PL2 / PL3** — sustained / short boost / peak power. Raise in small steps; watch temperature in Home.
- **CPU PL1 tau** (*PL1 time window* in the new interface, last row of the CPU box) — how long the CPU may stay above PL1. It can be set where the BIOS lists its values (on the Legion Pro 5 16IRX8: 13 steps from 20 to 160 s), and only to those. This has not been tried on a laptop yet. On AMD the firmware may store the value without using it: in the ACPI tables of the Legion Pro 7 16AFR10H nothing passes it on. Without a list the row is read-only.
- **CPU and GPU temperature limits** — from the kernel where it has them, otherwise through Lenovo WMI if the BIOS lists a writable range. Range and default come from the BIOS.
- **Temperature target** — where the CPU starts to throttle.
- **Legion Pro 5 16IRX8 (82WK) with BIOS KWCN47WW or KWCN54WW** — also the CPU limit for CPU and GPU loaded together (*cross loading*) and the extra total power. Range and default come from the BIOS. The extra total power needs the full-power adapter. The CPU temperature limit is the same register as *TCC offset* in Optimizations and in Undervolt: set it in one place, the last write counts. Mapped from the BIOS and not tried on a laptop yet.
- **GPU cTGP / Dynamic Boost** — GPU power and the boost ceiling / floor. Written over WMI (needs `acpi_call`). The values on offer are the ones the BIOS itself lists for the fitted GPU; a BIOS without such a list gets fixed limits. A scene that holds a value the BIOS does not list is refused with the list in the message: choose a listed value and save the scene again.
- **CPU overclocking (firmware, next boot)** — PBO scalar, boost override, all-core CO stored in the BIOS. Asks for the password.

## 6. Undervolting

### NVIDIA GPU (NVIDIA tab)
1. *Read Curve*.
2. Quick way: set the **Core offset** (negative = undervolt) → *Apply Offsets*. Detailed way: drag or select points on the graph (*Fit* shows all, *Reset Graph* drops unapplied edits).
   Or let the **Undervolt planner…** build the curve: pick a goal (*Full speed*, *Balanced*, *Cool and quiet*) or a clock, choose what happens *Above it* (stop there, or boost on at stock voltage), take the row the planner names and press *Use as draft*, then *Apply*. Run the **Core** GPU test (*GPU test…* opens it) and open the planner again: the *Tested* column shows what passed (✓) and failed (✗), and the line above the table names the next voltage, until the limit is found and it proposes one with some room. Powers and clocks are estimates.
3. Stress test a game. Stable → *Save As…*; add ★ **Default** to apply at boot (needs `nvcurve-autoload`).
4. Other controls: **Lock / Unlock** the VRAM clock, **Cap / Uncap** the GPU core clock, **Driver options…** (NVIDIA module parameters). *Reset All* puts the curve, core cap, VRAM offset and lock, power limit and PowerMizer back to stock.

### Ryzen CPU (Ryzen tab)
- **All-core:** enter an offset (negative = undervolt) → *Apply All-Core*.
- **Per-core:** enter offsets per core (CPPC-ranked, one column per CCD) → *Apply Per-Core*. Each CCD's *Fill* sets every enabled core of that CCD to one value; *Clear* empties the fields. A slot that is empty, disabled or on a CCD hidden by *CCD0 only* is not sent and its offset returns to 0. With a parked CCD, per-core offsets cannot be applied.
- **CO Search…** (experimental) looks for the offsets itself: all cores together or one core at a time, going more negative until a test fails, then a 30-minute check of the whole set. It runs on AC power only, can take hours, and the machine may freeze or restart on the way; save your work first. After a restart it goes on from its journal and never tries the value that crashed on that core again. The curve goes back to stock afterwards and the result is saved as a profile, not applied. Passing is not proof of long-term stability.
- **Curve Shaper / PBO** (Classic: two pages, *Curve Shaper / iGPU* and *PBO / DPTC*) changes the curve per frequency and temperature range, the iGPU offset and the power limits, only on supported mobile Ryzen HX chips. *Test selected for 30 s* tries the ticked values and takes them back. Read [RYZEN_TRIALS.md](RYZEN_TRIALS.md) first.
- **SMU Telemetry** and **Raw PM Table** show what the processor reports about power, limits, voltages, clocks and cores. They only read, and need the `ryzen_smu` driver and a PM table that Centurion knows.
- *Save* a profile (if the all-core and per-core offsets differ, choose which one it stores); the tray *CPU Curve* menu applies it. *Reset Curve Optimizer* clears all offsets.
- Crash or reboot after applying → lower the offsets (e.g. −5 steps).

### Intel CPU (Intel Undervolt tab)
*Read current* → tick the values to write → *Apply*. If the readback differs, the BIOS locks undervolting (*Test UV lock*). *⏻ Apply at boot && resume* stores it; separate AC / battery profiles; *Import ThrottleStop.ini…*.

### AMD GPU (AMD GPU tab)
Change values → *Apply*. It is a **trial**: unless you press **Keep** within 20 s, the old settings return. *Undervolt step −10 mV* repeats until a game crashes; keep the last step that held. Nothing is applied at boot, so a hang is fixed by rebooting. Needs `amdgpu.ppfeaturemask` bit `0x4000` (the tab shows the exact value).

## 7. Optimizations

The new interface has four views: **Settings**, **Autotune**, **Presets** and **History**. The Classic look keeps its own controls, described where they differ.

### 7.1 Settings and presets
**Change something:** *Settings* → pick a group at the left → change a value. It waits; nothing is written before **Apply**. *Essential* shows what most people need, *Changed* what waits or differs from stock, *All* everything this computer offers. A press on a name opens its panel at the right: what it does, the value now, stock, range and risk. *Discard* drops what waits.

**Finding the way back:** the arrows at both sides of **Apply** (Classic: *Apply checked*) go back to the page, group or preset you came from, and forward again, also to another page of Centurion (*Alt+Left*, *Alt+Right*). They only show pages: what waits stays, and nothing is written.

**Risky settings.** Every setting has a risk level: low, medium, high or critical. Low and medium ones are written at once and stay. High and critical ones are asked for first, each with what can happen, and a critical one needs its own tick (*I want to try this one*), else it is left out. They are tried for **20 seconds**: press **Keep** if sound, picture and mouse are fine, or *Take back now*. Without an answer the old values return; the harmless ones stay. A trial shows only what goes wrong at once, not what happens in sleep or under long load.

**If the computer freezes in a trial,** the value is remembered as suspect. Scenes, games and startup do not write it any more, and its panel says so. They write a risky value only if you kept it once on this computer.

**Show why** in the bar lists every setting that could not be applied: what was asked for, what stands now, the reason, and what helps. One refused setting does not take the others back, except those that only go together with it.

**Going back:** *Undo last change*, or *Back to stock* for everything Centurion changed. *History* lists what was changed and when.

**Presets:** *Save as preset…* keeps what you have. In *Presets*, pick one and apply it: the system then is exactly that preset, and other changes go back to stock. *Use for games* and *Write at boot* are there too.

**Classic:** choose a preset → **Load** → review the checked rows → **Apply checked**.
Loading a preset (or an autotune result) checks **every** row: the preset's own values, and every row it leaves out at the
value `centurion-boot-guard` captured at boot. Applying a preset therefore also puts back whatever an earlier preset or a
manual change left behind, and a preset you save holds the whole state. (Rows the snapshot does not cover take their live
value while Centurion has not changed them; the status line says how many rows came from where.)
**Save as…** keeps your own preset. **Restore originals** undoes everything applied this session.
**↺ Return to boot-guard defaults** pauses Scenes and rewrites all knobs to the values captured at boot — use it as a clean baseline.

**[Approved]** in front of a preset means root keeps an approved copy that scenes, the tray and game launches apply while the window is locked.
At every start Centurion checks those copies (`tune-helper` `preset_check`, read-only, no password). When an update makes this
version approve a preset's values differently (a renamed or retired setting, a new limit, a new storage identity), the mark
changes to **[Approval needs review]**, and **What's New** says how many wait. Its *Review and approve…* (or **Waiting for
approval** in Optimizations) opens the list of presets and scenes. **Approve presets…** there shows every value and what changed since your
last approval, and approves the chosen presets without applying them. Do not approve a change you did not make.

Rows are grouped: **CPU · Memory · Scheduler · Storage · Network · Devices · Power · Stability**. The number on each sub-tab is how many rows your machine supports.

### 7.2 Autotune (let the program choose)
1. Optional but recommended: enable `centurion-boot-guard` and reboot once (it records the boot defaults).
2. *Autotune* → pick a goal: *power saving*, *gaming*, *throughput* or *desktop* → **Work out a proposal**. This only reads.
3. Look through the proposal. It names what each change is for, whether it rests on a measurement, a rule or an estimate, and what was left out for this goal and why. A press on the proposed value takes it, a press on the running value leaves it alone; this also works under *You can try by hand* and in the lists of what was left out.
4. **Apply**, or *Save as preset…* to try it later. Risky settings get their 20-second trial (7.1).

**Weights and thresholds…** shifts the priorities (latency, throughput, power, footprint, stability), sets how much a change must gain, and switches estimates off.

Classic: **⚙ Autotune** → goal → review the rows (every row is checked, changed ones are bold) → **Apply checked**. A guard rolls memory settings back if the system stalls. How a value is chosen: [AUTOTUNE.md](AUTOTUNE.md).

### 7.3 Calibration (teach the program your machine)
Optional, improves Autotune. 15 minutes, do not use the PC meanwhile.
```sh
# Pause Scenes, press "↺ Return to boot-guard defaults" (or reboot), then:
sudo centurion-calibrate --budget 15
centurion-calibrate --show        # what was learned
```
Results accumulate in `/var/lib/centurion/signature.json`. After a BIOS / hardware change the old signature is set aside automatically.

In the window: **Calibration…** → *Calibrate now…* or *Calibrate at next boot…*. If a calibration was stopped, lost its power source or crashed, the same window shows how much time was left; **Resume** goes on with the same choices, and what was already measured counts. *Discard* drops only the rest. Less than five minutes are not offered.
Settings without a measurable effect are not measured again; the calibration report lists them under *Left out*, where **Measure again** brings them back into the next calibration.

### 7.4 Games
**Game launch** sub-tab:
1. Choose a preset and press **★ Use for games**.
2. Steam → game → Launch options:
   `centurion-gamemode WRAP -- %command%`
3. Lutris → Configure → System options:
   - Pre-launch script: `/usr/bin/centurion-gamemode PRE`
   - Post-exit script: `/usr/bin/centurion-gamemode POST`
   - Command prefix (optional launch boost): `/usr/bin/centurion-gamemode RUN`
4. Pin a preset per game by appending its name, e.g. `PRE "Competitive"`.

Game mode is reference-counted: the first game applies, the last exit restores. If the preset is not approved yet: `centurion-gamemode APPROVE "Name"`.

**Heroic and Bottles** have no hook like Lutris: tick *Detect games started from Heroic and Bottles* (System at game start). Centurion then notices their games itself (Heroic: `HEROIC_APP_NAME` in the game's environment; Bottles: a Windows program running in a bottle) and runs the same PRE / POST — game scene, ★ game preset, session record. It only looks at processes while Heroic or Bottles runs; games you already wrap with `centurion-gamemode WRAP` are left alone.

**NTSYNC** (*NTSYNC for Wine / Proton*): the kernel driver for Windows synchronisation objects (`/dev/ntsync`). Wine 11 uses it on its own; GE-Proton 10 and similar builds only with `PROTON_USE_NTSYNC=1`. With the box ticked, `centurion-gamemode WRAP` / `RUN` (Steam launch options) set that variable for the game unless the launch options already do. Lutris starts the game itself, so set it in the game's environment there. The line next to the box says whether `/dev/ntsync` exists and is read / write for you (Linux 6.14 and later: yes; older kernels need a udev rule `KERNEL=="ntsync", MODE="0666"`).

**Drift banner:** when TLP, power-profiles-daemon, tuned, auto-cpufreq or a script changes a setting Centurion applied, a banner at the top of Optimizations lists it (what it is now, what it was) and the tools found running; *Re-apply* puts the active scene (or preset) back. A tray notification says the same, with a *Re-apply* button.

### 7.5 Boot options
Shows kernel parameters that help (ASPM, THP, amdgpu mask…) as copy-paste text. Nothing edits your bootloader.

### 7.6 Apply at boot
**⏻ Apply at boot** makes the selected preset the boot preset (needs `centurion-tune`). **Clear boot** removes it.

## 8. Lighting (Spectrum and 4-zone keyboards)

Spectrum saves the keyboard layout after the first successful read. Later visits can show a grey, read-only preview while Centurion is locked or keyboard access is unavailable. Ordinary reloads reuse the saved map for the same controller. Use **Detect layout again** after replacing the keyboard.

Use **Enable administrator rights** in the Lighting tab or under **Keyboard Lighting** in the tray to change built-in profiles, brightness, colours or live effects. Closing the main window releases the rights. A grant from the tray expires one minute after the menu closes. When lighting locks, a live effect stops and the controller returns to its stored effect.
In the desktop app, **Scenes → Scene options → Devices → Live effect** can switch or stop a live effect while keyboard lighting is locked. Starting a new stream uses the same polkit authorization as launch restore. Screen effects still require desktop capture permission. The scene log records the request. Check Lighting for the running effect or an authorization error.

When a live effect is selected, the keyboard brightness field scales the stream only. Level 9 sends full output, lower levels dim the effect and 0 sends black. Leave the keyboard profile at **Unchanged** for a live-only scene. A scene's stored keyboard settings (profile, brightness, 4-zone) need no keyboard lighting unlock, but like its other root writes they must be approved: apply the scene once by hand from the unlocked window. Power source, game mode and other automatic applies then write exactly those values; changed values need a new manual apply.

**Scene options → Actions** can request the previous power profile and screen brightness after a failed step. Lighting errors alone and skipped steps do not trigger recovery or cancel the deferred GPU curve. **Recovery withheld** gives the reason Centurion avoided a write. A failed restore request still reports an error.

1. Pick one of the 6 hardware **profiles**.
2. Select keys: click, drag, Ctrl / Shift to add.
3. **Paint selection** (static colour) or add an **effect** (colour change, pulse, wave, rain, ripple, type lighting, rainbow…) with speed, direction, colours.
4. **Apply to profile** writes it to the keyboard (limit: 960 bytes, shown under the editor). *Revert* discards edits; *Factory reset profile* restores defaults.
5. **Brightness (0–9)** and **Lid logo** apply immediately. In the tray, profiles and brightness are in **Keyboard Lighting → Built-in effects**. Scenes can set profile + brightness.

Apply when finished — do not apply in a loop (writes go to non-volatile memory).

**4-zone RGB keyboards** (older Legion 5 / LOQ / IdeaPad Gaming) get a smaller Lighting tab: effect (static, breath, wave, smooth), brightness, speed and four zone colours, then **Apply**. The keyboard cannot be read back, so the tab shows what it applied last.

On keyboards with a supported **LampArray** interface the Lighting tab has three sections under the keyboard controls: **Profile editor** (the effects stored in the keyboard), **Live effects** and **Resource Reactive**; it opens on the section used last. 4-zone keyboards show **Zones** in place of the profile editor. Live effects are also in the **Keyboard Lighting** tray menu.
An active effect continues after you release administrator rights or close the window to the tray. To edit effects or select one directly in Lighting or the tray, unlock keyboard lighting again. Scenes can switch live effects and apply their stored keyboard settings without unlocking the editor. **Live effects off** restores the built-in effect and clears the saved choice. Quitting Centurion restores the built-in effect. At the next launch Centurion resumes the saved effect (including Resource Reactive) by itself. Keyboard lighting stays locked: only the live stream is authorized through the same polkit action, which an administrator (`wheel` / `sudo`) at the machine is not asked a password for. If that authorization is refused, the effect resumes when you unlock lighting.

- Every sound effect has its own shapes, movement and colours. What it leaves dark is nearly black while the music plays, so the colours stay pure; in silence the keys glow dimly in all its colours. With **Rotate colors** a sound effect goes through three sets of colours, a new one every eight bars of four beats (14 seconds while the tempo is not known), always on a beat. A screen effect turns all its colours round the
  colour wheel together. Sound effects (on at first) and screen effects (off at first) each keep their own **Rotate colors** choice.
  Quiet playback is raised automatically, so
  the effects stay bright at low volume; silence stays silence. Fades, falls and drifts run in real
  time, so an effect looks the same whatever update rate the keyboard allows, and a frame is drawn as soon as new sound or
  a new screen picture arrives.

- **What the sound effects hear:** bass, mids and treble each have their own automatic gain, so a hi-hat counts as much as a kick drum. The beat drives every effect, each in its own way. The light arrives later than the sound, so Centurion works out the next beats and draws them that much early. How much depends on the keyboard: the time it takes to accept a frame is measured while the effect runs, the share of the sound capture and the keyboard's controller is assumed. The frame of a beat goes out at the beat's own moment, and to the keys alone; light strips follow one frame later. It follows the tempo of drum machines and of people, whose beats come a little early or late, and it remembers which of the sixteen steps of the last bars had a bass drum or a snare. It needs a few seconds of music to find the rhythm. It also follows aksak rhythms, whose beats are not equally long: 5/8, 7/8, 9/8 (2+2+2+3), 10/8 and 11/8, with the long beat in any place. The light then falls on the long and the short beats, a little stronger on the first of the bar. These need a few bars more, and until the bar is clear they are followed like other music. A beat that is left out is lit all the same, which leaves one flash too many when the music stops. Where it is not sure of the rhythm, and when people only talk, nothing is drawn ahead: hits light up when they are heard. Music without a drum follows its other accents, and calm music gets soft beats of its own. The sound is what the default output plays. Centurion reads it from PipeWire itself; with PulseAudio, or in a build without libpipewire, install `parec` (PulseAudio tools). `CENTURION_AUDIO_BACKEND=parec` chooses `parec` on PipeWire too.
- **Tempo and Sync:** next to the effect's state Live effects shows the tempo it follows, for example *120 BPM · locked*; *Finding the rhythm…* means that nothing is drawn ahead yet. **Sync…** sets the light against the sound: it plays a steady click, the keyboard flashes with it, and you move the slider (−100 to +400 ms) until you hear and see both together. This is for outputs that play later than the computer thinks, such as wireless headphones. The setting is kept for each output, and it changes by itself with the default output. It does not apply to the microphone. The click needs `pacat`, the output's name `pactl` (both PulseAudio tools). While a positive setting is larger than the light's own delay, hits that were not foreseen are held back by the rest too.
- **Movement with the music:** the pictures move at the music's tempo: rings, turns and fades last as many beats in a slow song as in a fast one, up to 150 beats a minute. Just before a known beat the light draws together and dims a little, and it opens on the beat. When the bass has been silent for four beats or more and comes back, one wave runs from the front edge round both sides of the keyboard to the rear. The limit of three flashes a second stays, and regular beats pass it.
- **Sound source:** choose "Microphone or line input" to follow an instrument or music in the room. Centurion opens the default input of your system settings, so pick the device there. The sound stays in memory for a quarter of a second and is never recorded; what does not stand out from the noise of the room counts as silence. After a restart Centurion follows the sound of the computer again.
- **Players:** a player that speaks MPRIS (most do) tells Centurion about a new song, and the tempo of the last one is dropped at once. When it pauses, the keyboard calms down with the first silence and drawing stops without the wait of 10 seconds.
- **Power:** after 10 seconds without sound the keyboard keeps its calm picture and nothing is drawn until something plays or you change a setting. With PipeWire the sound card can go to sleep meanwhile; `parec` keeps it awake, and so does the microphone as a source. **Save power on battery** (off by default) lights the keyboard on every beat and twice between two beats while the computer runs on battery, for sound effects only.
- **The sound effects** (some of the ideas come from KeyGlow):
  - *Shapes of the sound:* **Audio reactive** is a 16-band equalizer, bass in the middle and treble at both ends, each bar under a cap that falls slowly (four-zone keyboards show bass to treble from left to right). **Sound loom** is a waterfall: the newest moment appears at the rear and falls towards you, dark for quiet, white hot for loud. **Sound wave** is one line of neon that the bass swings up to the full height. **Stereo wings** is a butterfly; each channel moves its own wing. **Chord garden** grows a flower for every note it detects. **Drum kit** gives every drum its place: bass drum in the middle, snares beside it, cymbals in the corners.
  - *Moving light:* **Bass bloom** throws a ring from the middle on every beat. **Beat wipe** sweeps a new colour over the keyboard, each time from another side. **Cross echo** sends beats across from the left and the right in turns. **Spiral rainbow** and **Vinyl groove** turn about the middle and jump on the beat. **Pendulum** swings a ball that strikes a wall on every beat. **Zigzag** marches sideways and turns round on every beat. **Snake** crawls along the rows, longer with more bass. **Light tunnel** flies faster with more bass.
  - *Patterns:* **Rhythm weave** runs along the rows on one beat and across them on the next. **Disco floor** deals its coloured tiles anew, **Kaleidoscope** turns its mirrored glass, **Laser show** snaps its five beams into another formation. **DNA helix** lights the rungs between two strands. **Glitch** tears a test card apart.
  - *Pictures:* **Thunderstorm** (rain, and lightning on the beat), **Volcano**, **Northern lights**, **Lava lamp**, **Ocean** (beats drop into the water), **Fireworks** and **Heartbeat**.
- **Screen color sync** samples the primary screen on X11. On Wayland it uses the desktop's ScreenCast portal and reads the stream directly when built with libpipewire 0.3.40 or newer. Otherwise it needs `gst-launch-1.0` with GStreamer's PipeWire element (`pipewiresrc`: Arch `gst-plugin-pipewire`, Debian / Ubuntu `gstreamer1.0-pipewire` and `gstreamer1.0-tools`, Fedora `pipewire-gstreamer`, Gentoo `media-video/pipewire[gstreamer]`). Centurion asks the portal to remember the chosen monitor and keeps its token in `~/.config/centurion/screen-restore-token` (readable by you only). It asks as the app `centurion` (xdg-desktop-portal 1.19 or newer with the installed `centurion.desktop`), so the permission holds however Centurion was started: from the menu, at login or from a terminal. The last active effect resumes at launch, using the saved monitor permission when the portal accepts it. Select **Live effects off** to cancel automatic capture. On KDE Plasma, screen sharing can activate Do Not Disturb according to your desktop notification settings. Delete that file to be asked again, or revoke the permission in the desktop's settings. The desktop asks again whenever it can no longer restore the choice (the screen is gone, the permission was withdrawn). Only monitors are offered. Sway and other wlroots desktops need no token: set `chooser_type=none` and `output_name=<screen>` under `[screencast]` in `~/.config/xdg-desktop-portal-wlr/config`. Without either PipeWire reader, a build with Qt Multimedia 6.8 or newer uses Qt's own capture, which asks every time (`CENTURION_SCREEN_BACKEND=qt` forces it).
- **The screen effects** each make something else of the picture, with colours and movement of their own. All but Screen color sync go on moving while the picture stands still:
  - *The picture itself:* **Screen color sync** gives each key the colour of the part of the screen behind it; a cut is there at once, small changes ease in. **Depth of field** shows the true colours only in a round lens over the place where something happens; the rest melts into dark blue. **Rain glass** is a fogged window: drops wipe clear tracks, through which the picture shows until the glass mists over again; movement brings more rain. **Scene curtain** plays the picture between red velvet curtains with gold hems, in a spotlight that follows the action; they fall at every cut and open on the new scene. **Stained glass** is a church window with dark lead between the panes and the sun behind it where the screen is brightest. **Flip mosaic** is a split-flap board of large tiles: one turns over when its part of the screen changes, and a cut sends a wave of opposite colours over the board. **Pop art** prints the picture three times in loud, wrong colours, anew on every beat of the sound.
  - *Light and shapes:* **Screen edge glow** pours the bottom of the picture over the hinge in its own colours and lets it run to the front in waves. **Neon contour** draws the outlines, upright ones in cyan and level ones in pink. **Shadow theatre** has the amber light of a swinging lantern behind black silhouettes. **Heat camera** shows fire, skin and lamps hot and a blue sky cold; what moves leaves a warm trail, and the hottest key blinks white. **Prism** splits a white beam into a rainbow whose bands are as bright as their colours are strong in the picture; a colourful picture opens the fan wide.
  - *Movement:* **Motion embers** sets fire to whatever moves; a still picture leaves a bed of coals. **Panoramic compass** marches coloured arrows when the whole picture pans or scrolls (slow pans count too, a small object moving over a still picture does not); its needle goes on pointing there. **Motion comet** hunts what moves and drags a rainbow tail. **Radar sweep** finds what stands out on the screen with a green beam: amber echoes, red for what moves. **Plasma ball** sends violet arcs to the bright and moving parts, and a flash on the screen lets them all strike. **Paint splash** throws paint in the colour of every change, right where it happened, the bigger the change the more of it; it runs down and dries.
  - *Little worlds in the picture's colours:* **Color river** (four winding streams, each as wide as its colour's share), **Color vortex** (a black hole that swallows spiral arms and turns the way the camera pans), **Water tank** (filled by a bright picture, drained by a dark one, with waves that slosh from wall to wall), **Rising bubbles** (from whatever catches the eye), **Fireflies** (at the lights of the picture), **Falling blocks** (where something moves; full rows flash and are gone) and **Koi pond**. Movement on the screen speeds them up or attracts them, a flash startles the fireflies and the koi.
  - *Screen and sound:* **Pop art**, **Screen bars** (sound bars in the picture's colours that open from the middle row) and **Screen shockwave** (a ring from the very place of a flash or a cut, and one on every beat) also hear the playing sound; without a playback monitor they follow the picture alone.
  - *What they all see:* one small picture of the screen, at most 40 times a second. Black bars of a film are left out, dark scenes are lifted, a hue that fills most of a key's part is not mixed with its opposite, and film noise does not count as movement. A cut is told from a pan and from a moving object.
- Per-key profile editors also offer the firmware's own **Spiral rainbow** effect.
- **Keyboard colors** (Live effects): the keyboard as the running effect lights it, frame by frame.
- **Resource Reactive** has its own section: the keyboard becomes a set of gauges over a background colour (white unless changed under **Background**). **Add source…** adds an indicator (CPU load, GPU load or VRAM use, memory use, a disk's activity, a temperature or the battery charge); then click keys on the keyboard, drag across several, or use the group buttons (number row, letters, function keys, numpad, arrows) to give it keys. Clicking a key the indicator has takes it away; a key belongs to one indicator. On keyboards with light strips, click a strip or use **Rear strip** / **Front strip** to show an indicator there: a strip shows the whole gauge from left to right, alone or together with keys. Its keys fill from the bottom row up and left to right, like a level meter (green → yellow → red), the battery in the colour of its charge; numbers on the keys show the order. Set the range of each indicator on its card; **Smooth** lets the gauges glide. While a reading is over the end of its range its gauge breathes slowly. Keys of an indicator without a reading glow dimly in its colour. NVIDIA GPUs (load, VRAM use, temperature) are listed only in dGPU mode, when the NVIDIA driver runs every display and the integrated GPU is off: in hybrid mode each query would wake the dGPU or keep it awake. A sleeping GPU is never woken; its gauges wait. A first start shows CPU load on the number row and memory use on Q–P. Ctrl+wheel zooms the keyboard, a double click beside the keys fits it again.
- Legion Gen 10 (048D:C193): the keyboard accepts live frames but shows them only when **Dynamic Lighting** is enabled in the BIOS; with it off the stored effect keeps running.
- Choose another effect at any time. An effect that uses the same input (sound or screen) takes over at once; one on another input (or Resource Reactive) starts after the running one has stopped, so the stored effect shows for a moment. Live frames stay in memory.

## 9. Health

The pages stand in four groups at the left, with a search above them. Health opens on the page you had open last time.

| Group | Pages |
|---|---|
| **Start** | System Overview · System Information · Diagnostics · Events & Alerts · System Tools |
| **Hardware** | Sleep & Wake · Battery Use · dGPU Power · Cooling · Drive Health |
| **Maintenance** | Network Protection · Backups |
| **Advanced** | Feature support · Curve Stability · Kernel Log · Kernel Parameters · Console · Misc |

Pages your machine has no hardware for are not shown.

Changes from Health ask for the administrator password once (then polkit keeps it for a few minutes): the *Change:* row of a tool page (CPU boost and clock cap, drop caches, zswap, TRIM, SMART self-tests, USB autosuspend, ASPM policy, load / unload a module, firmware updates), the fix button under a report finding, the suspend mode on *Sleep*, *Enable runtime PM* on *dGPU power*, and **Configuration files** (System tools → Kernel & firmware): sysctl, modprobe, modules-load and udev files of Centurion's own, `/etc/sysctl.conf` and `/etc/fstab`. Each save shows what changes and keeps the previous version; *Restore backup…* puts any of the last 10 back. For the sysctl files, *Recommended settings…* lists general performance and latency values that fit this machine (swap type, BBR support, values already better are left alone); the ticked ones go into the table and are written by *Save…*. Prefer Centurion's own file: systemd does not read `/etc/sysctl.conf` at boot unless the distribution links it into `/etc/sysctl.d`. Runtime switches last until reboot; the configuration files are what makes a change permanent.

### System Overview
The first page: one card per area, coloured by its level — **ok** (green), **watch** (yellow), **attention** (red), or **no data** (grey) until there is something to judge:
- *Kernel errors* — critical and error lines of the last 24 h and 7 days.
- *Unclean shutdowns* — boots that ended in a crash, hang or power loss: watch at 1, attention at 3 or more. Once you have looked into them, **Mark reviewed** on the card stops them from counting (the card says how many are marked); the next unclean boot counts again. Boot history still lists them all.
- *Battery health* (only with a battery) — full capacity against design: ok from 80 %, watch from 70 %, attention below.
- *Cooling test* — the verdict of the last cooling test (stable, close to the limit, reached the limit, or inconclusive).
- *Drive health* — the drives' last recorded SMART values (Drive health keeps one sample a day): attention on a critical warning, a failed self-assessment or spare capacity below its threshold; watch from 80 % life used, or when the media-error count rose in the last 30 days. No check in the last 30 days is "no data" — **Show** opens Drive health, which runs one.
- *Last backup* — age of the newest archive in the backup folders: ok up to 7 days, watch up to 30, attention after that. The system image folder (`/`) is not read.
- *dGPU awake time today* (only with an NVIDIA dGPU) — the share of today's time on battery the GPU was awake; watch above 20 %.
- *Sleep drain* — the sleeps of the last 7 days: battery per hour asleep (watch above 2 %/h), measured over the sleeps that started on battery and lasted 15 minutes or more, and any dGPU error on wake (attention).

**Show** opens the page with the details. The worst level also appears as a small badge on Home and as a line at the top of the tray menu, both hidden until the first reading. The thresholds are fixed rules of thumb, not a diagnosis.

Nothing runs in the background: the page reads its data when it is shown, once at start-up, a few seconds after a kernel fault, and on **Refresh**.

### Diagnostic report
**Create diagnostic report…** at the bottom of System Overview builds one `.tar.gz` for a bug report. A preview comes first: every file with its status (included, not present, too large or unreadable — the last two are left out), and the text as it will be saved. **Save…** writes the archive (readable by you only) where you choose. Nothing is uploaded.

The report holds the system identity from DMI (vendor, model, BIOS, kernel, release, NVIDIA driver version), the Health records (health and kernel logs, sleep and cooling records, battery and dGPU usage, the boot record, the last 200 writes Centurion made to sysfs or firmware) and a README. Long logs contribute only their recent part.

Before saving, serial numbers, UUIDs and asset tags are replaced with `<hidden>`, MAC addresses with `<mac>`, IPv4 and IPv6 addresses with `<ip>`, the user name in `/home/…` paths with `<user>`, and kernel addresses with `<addr>`. The replacement is best effort: look through the preview before you attach the archive anywhere public.

### System Information
What this computer is, one card per area: model, firmware, processor, memory, graphics, displays, drives, network and battery. It starts no program and does not wake a sleeping dGPU. *Copy All* leaves out rows with addresses.

### Diagnostics
- **Guided checks** — pick a symptom or a single check; it relates what Centurion has recorded and changes nothing.
- **This boot** — one scan for hardware and driver errors of this session, by component.
- **Live measurements** — disk activity, delays, USB, Wi-Fi and audio, measured while a problem occurs.
- **Boot history** — see below.

All checks: [HEALTH_CENTER_FEATURES.md](HEALTH_CENTER_FEATURES.md).

### Events & Alerts (Monitor)
*Scan now* lists NVIDIA Xid / GSP, MCE, AER, lockups and guard rollbacks with uptime. Events are saved across boots — **Open saved log** / **Clear saved log**. Use it first when games crash after tuning.

Above the list, a chart of the last 30 days: one column per day, stacked by kind (Xid, NVMe, file system, and so on), read from the saved log. Click a day to show only its rows from this session; click it again to show all. The list holds this session only, so an older day points you to the saved log.

The same event repeating within five minutes is one row, marked `×N`, with its first and last uptime; the saved log still has every line. **Mark all seen** stops the events shown so far from counting as new: the summary then reads *Not seen yet* and counts only what came after, and the Overview's kernel card and the Home badge follow the same count. Nothing is deleted by it.

Double-click an event (or right-click it) to see it in the Kernel log: the 20 saved lines before and after it, the event itself in bold. The menu also offers the page the event points to, when there is something to do there now: dGPU power for Xid 79 and D3cold; **Reset GPU curve to stock** for a GPU Xid while a GPU curve is in effect; the CPU curve tab for a machine check or lockup while a CPU curve is in effect; SMART for NVMe and file system errors.

Also recognised: NVMe timeouts and controller resets, file system errors (ext4, Btrfs, XFS), Intel iGPU hangs (i915 / xe), Wi-Fi firmware crashes (iwlwifi, mt79xx, ath1xk), critical / throttling temperatures, out-of-memory kills and kernel oops / BUG / WARNING lines (with the module name when the kernel prints one). Their counters appear in the summary line once seen. They are shown and saved like the rest but do not count against a CPU / GPU curve in Curve stability.

### Boot history (Diagnostics)
One row per boot Centurion has seen: when it started, how long it lasted, how it ended (**clean**, **unclean** = crash, hang or power loss, **running**, or *not tracked* when the boot guard did not run in it), its kernel events and the CPU / GPU curves that were in effect. Select a row for the details. For an unclean boot you also get the last 30 saved kernel-log lines of that boot and the pstore records (panic text the kernel saved across the crash, with kernel addresses removed). Repeated unclean boots with the same curve in effect point at that curve.

When the previous session ended unexpectedly, a band at the top of Monitor says so (*Show* opens this page, *Dismiss* hides it for that boot).

pstore records pile up in firmware (EFI) storage on systems without systemd-pstore, so the boot guard archives them at every boot: it copies them to `/var/lib/centurion/pstore` — with kernel addresses removed, the newest 10 crashes are kept, each whole — and then deletes them from `/sys/fs/pstore`; a record that could not be archived is not deleted. **Archive and clear pstore…** (only shown while there are records) does the same at once. The deletion is listed in `/var/log/centurion/writes.log`.

### Curve Stability
Every CPU / GPU curve applied (tabs, scenes, game hooks, boot autoload) is journaled by the helpers; this page lays the saved Xid / GSP / D3cold and machine-check / lockup errors over it: hours in effect, errors, errors per 10 h per profile, highlighted when clearly worse than stock. Optional guard: *Take the GPU curve back to stock after an Xid* and the same for the CPU curve after a machine check — otherwise you only get a notification naming the curve. After such a reset the notification has *Undo*, which applies the saved profile that was in effect again (not for unsaved edits). The curve tabs also have **Trial apply**: after Apply you have 30 s to press *Keep*, else the curve goes back to stock (Ryzen: to the previous curve). *Apply profile* on the Ryzen tab does not start a trial.

**CPU test** checks a Curve Optimizer offset (AMD) or an undervolt (Intel), as you, no password. **Per core** moves one thread from core to core (1, 3, 6 or 10 minutes each, default 3; *Rounds* repeats the whole tour): a lone thread runs at the highest boost, where a too-negative offset of one core fails first. Use it after per-core offsets. **All cores** loads every CPU for 5–60 minutes: use it after an all-core offset. The load is **SSE** (highest clock, the best first test), **AVX2** or **AVX-512** (more heat and current, lower clock), only those the CPU has. *Idle ↔ load transitions* (on by default) spends the last third of each core's time in short bursts with pauses, because offsets often fail while a core leaves an idle state and boosts. Every result is compared with a reference computed on two other cores; a wrong result, or a machine check or lockup reported by the Monitor during the run, is a failure, and the failing CPUs are named — on AMD with their CCD and the Ryzen Curve slot (*CPU 5 (CCD0 slot 5)*); make those slots less negative and test again. An unstable offset may freeze or reset the machine instead: the test is stored as running while it runs, so after the reboot the section shows *machine went down* with the core that was loaded, and a notification says so. On AMD, *Hold the "CO validation" preset during the test* (on by default; asks for the password) applies that Optimizations preset for the test and returns the tuning from before afterwards (not while a game holds the tuning). Each result is kept (newest 50, `~/.local/state/centurion/cpustress.json`) with the CPU curve in effect. A Ryzen Curve profile that was applied by name (loaded or saved and applied unchanged, from the tray or a scene) and then tested shows **✓ verified** — or **✗ failed** / **✗ crashed** — next to it in the Ryzen Curve tab (**⚠ RAM or core** when a load that also uses the RAM gave wrong results without a machine check or lockup: run the memory test first); saving the profile again clears the badge, since the tested offsets changed.

**Memory test** checks BIOS memory timings or speed: it writes and reads back a share of the free memory (10–90 %, default 70 %) for 5, 15, 30 or 60 minutes with `stressapptest` (preferred) or `memtester`, as you, no password, while machine checks reported by the Monitor count as errors. The machine is slow meanwhile. Each result is kept (newest 50, `~/.local/state/centurion/memtest.json`) with the BIOS memory timing settings it ran under — speed and the overridden timings, "changed this boot" when a new setting is not in effect yet; read without a password on the Legion Pro 7 16AFR10H, "not readable" elsewhere. memtester must lock the memory it tests: it is held to the session's memlock limit (`ulimit -l`), and a limit under 64 MiB is reported with how to raise it; stressapptest needs no lock. A failure also raises a *Curve guard* notification. If the kernel log needs a password on this machine, machine checks are not counted during the test, the section says so and each result is marked; only the tool's own result counts. Without either tool the section shows the install command.

**GPU test** checks a graphics-card undervolt, overclock or VRAM offset: it runs work whose correct result is known on the chosen GPU (never an unnamed "first" one, so laptops pick the discrete card) for 1, 5, 10, 15, 30 or 60 minutes (default 10) and counts every wrong result, as you, no password. Run **VRAM** after changing a memory offset (it fills 10–95 %, default 80 %, of the video memory) and **Core** after changing a core curve. The core test changes between steady work, sudden load changes and pauses, because an undervolt often fails when the load jumps. **Save your work first**: an unstable curve can freeze the machine. The screen may stutter meanwhile. Needs the Vulkan driver of your GPU. A lost GPU, any wrong result, or an error of the tested GPU's own driver (NVIDIA Xid, amdgpu, Intel i915 / xe) reported by the Monitor during the run is a failure; errors of the other GPU in a laptop do not count. A pass is evidence, not proof. Each result is kept (newest 50, `~/.local/state/centurion/gpustress.json`) with the curve state in effect and, on NVIDIA, the average clock, power and temperature under load. The test is stored as running while it runs, so if the machine goes down the section shows *machine went down* after the reboot and a notification says so. The Undervolt planner and the profile list of the GPU Curve page read these results; a pass of the older core test, from before the sudden load changes, counts as weaker and the planner asks for a new one. If the kernel log needs a password on this machine, these driver errors are not counted during the test, the section says so and each result is marked; only the tool's own result counts. In a terminal, `centurion-gpustress core --device <pci> --seconds 600 --load exact` runs one part of the core test alone: `classic`, `exact`, `droop` (sudden load changes) or `step` (pieces of work with pauses); `centurion-gpustress list` shows the address. These results are not kept.

Core also offers experimental Power and Droop-FMA profiles for separate comparison. Mix remains the default; a single experimental profile is not a full stability test. Use at least one minute per candidate at the same curve and cooling conditions, and compare only valid active-window power readings. An unstable curve can still freeze the machine; save your work. A power reading cannot prove a transient voltage drop. VRAM also offers Verify and invert (two opposite checked sweeps) and experimental Combined Power / Droop-FMA (interleaved compute and VRAM, potentially less allocated VRAM). The default Patterns test is unchanged. VRAM throughput comparisons are warnings, not pass/fail criteria; missing sensors are not zeros. A short or incomplete-coverage Core pass is history only in the undervolt planner.

### Sleep & Wake
Suspend mode, suspend statistics (failures, last failing device), hardware-sleep time, and one row per sleep from the sleep hook: duration, battery used and %/h, hardware-sleep share, NVIDIA dGPU state before → after, what woke the machine. **Wake sources**: untick an ACPI device to stop it waking the laptop (remembered; restored at boot by `centurion-tune`). **Suggestions**: an enabled wake source that woke the machine at least twice with the lid closed (neither the lid nor the power button among the wake sources) is listed with the battery the machine then spent awake before sleeping again, and a *Disable* button that does the same as unticking it. The battery cost is measured only on battery and when the next sleep came within 2 h.

**Warn when the lid has been closed this long** (default 10 minutes, 0 = never): a laptop shut in a bag but still awake gets one tray notification after that many minutes, with the CPU temperature and the fastest fan. It is not sent when a monitor is connected besides the built-in panel, and nothing is checked while the lid is open. It works while the window is closed, from UPower's lid signal; no polling.

### Cooling
Does the laptop still cool as well as it did? **Run cooling test** loads every CPU thread for 2, 4 (recommended) or 8 minutes after a short cool-down, and records die temperature, the fastest fan and the clock. Nothing runs in the background; the fans will be loud. The first clean run under a set of firmware settings (PL1 / PL2 / PL3, CPU temperature target, power profile, power source) is the **baseline**; later runs are compared with it. A hotter die at the same load, louder fans or, when the firmware holds the die at its temperature target, a lower clock suggest dust in the heat sink or dried-out paste: clean the vents and fans first. A changed power limit or temperature target starts a new baseline, because it changes how much heat the load makes. Runs disturbed by other programs or started warm are marked and not compared. Runs made under other settings stay stored and are listed in grey with what differs (for example *temperature target 90 → 89*); they are never compared with the current settings. For a fair test: charger in, fans on Auto, other programs closed, same room, same length. After cleaning, **Use the latest run as baseline**. **Forget results for these settings** deletes the stored runs; they live in `~/.local/state/centurion/cooling.json`.

Every run also records how unevenly the fans spin (the gap between the fastest and the slowest fan, in points). A gap that grows by 15 points or more against the baseline is a watch item — one fan is slower than the others: dust in that fan, a blocked duct or a loose cable. A baseline from before this was recorded cannot be compared.

**Fan max test…** puts every fan at maximum (the same as *Max all fans* on Home) for 30 seconds, after 5 seconds of reading, and records each fan's highest speed. Afterwards the fans go back to what they were set to on Home. It needs the Home tab's fan controls, and it asks first because the fans will be loud. The first test under a set of firmware settings is the baseline for the peaks; a fan peaking 8 % or more under its baseline is flagged (dust in that fan, or a blocked air path). Cancelling restores the fans at once. **Forget results for these settings** also forgets the fan baseline (`fanmax.json`).

**Trend** (above the table, shown from two clean runs on) plots the steady die temperature of each clean run under the same firmware settings, by day.

**Overdue reminder**: the *Remind me when the newest clean test is older than* setting (default 120 days, 0 = off) sends one tray notification when the newest clean run is that old, at most once a week. Centurion checks it once, a few minutes after start-up, and does not check again until the next start. Nothing is shown when no clean run exists yet. The notification is in the *Cooling test reminders* category under Notifications.

### Battery Use
Time left at the current draw, battery drain per scene (energy actually taken from the battery while each scene was active, sleep excluded) with "full charge lasts ~", and a daily capacity / health history.

The charts: average draw per scene as bars, and the health line (full charge against design capacity, one point per day). **Wear forecast** under the history fits a straight line to the last 180 days of daily samples. With at least 30 samples it says when health reaches 80 % of design at the current rate, in months. A flat or rising trend gets no forecast, and fewer than 30 samples get none either. It is a rule of thumb from the samples, not a warranty.

**Charger use** — time on the charger and how much of it the battery spent at full charge (98 % or more), kept for 60 days. When more than 70 % of the charger time over the last 30 days was at full charge (and at least 20 hours of charger time), and the battery has a *Long_Life* charge mode that is not selected, the page offers **Set charge mode to Long_Life…** (asks for the password, same helper as Home). The table below lists drops in battery level while the adapter was online, with the starting time, sampled duration, scene and available Wh or percentage readings. This also works at a charge limit when the battery says *Not charging*. A drop alone cannot establish an adapter fault. Run **Adapter stability** for daily totals, including days with no USB-C events. These totals add the decreases without subtracting subsequent recharges. Centurion samples once per minute while the GUI is running and saves the newest 100 intervals in `~/.local/state/centurion/battery.json` (`ac_drain`). A dip that fully recovers between samples can go unseen.

### dGPU Power
Why the NVIDIA GPU is awake: runtime-PM state, sibling functions, upstream port, open handles. **Copy report** for bug reports.

To ask one of your applications to exit, select it under **Open handles (your processes)** and choose **Close selected GPU process…**. Centurion checks that the same process still has a handle to this GPU and sends it `SIGTERM`. Save your work in the application before closing it.

**Usage on battery** — awake time per day (the share of time on battery), and how many watts more the battery spends while the dGPU is awake than while it sleeps. The comparison appears only after at least 30 minutes on battery in each state. **Wake-ups (last 20)** — each time the GPU left runtime suspend, with the programs that had its device open at that moment (read from `/proc`). The record lives in `~/.local/state/centurion/dgpu.json`. It is sampled once a minute while Centurion runs, from the runtime-PM counters in sysfs. Nothing asks the driver or NVML for data, so looking at it never wakes the GPU.

**Long-awake warning** — on battery, a dGPU that stays awake for 10 minutes without a break raises one desktop notification naming the program that held it. *Show* opens this page. Each awake stretch is reported once; the warning is not stored.

### Network Protection
Needs the `centurion-netguard` service.
- **Connections** — live sockets with the program behind them. Right-click: *Details…*, *Kill connection*, *Whitelist program*, *IP info*, blacklist options.
- **Block non-whitelisted Wine / .exe programs** — a Windows program not on the whitelist is cut off at its first packet and listed in **Blocked**. Whitelist it from the right-click menu or **Rules**. **LAN exempt** leaves private addresses alone.
- **Rules** — *Whitelist* (path, folder or name) and *Blacklist* (IP, CIDR `198.51.100.0/24`, range `192.0.2.10 - 192.0.2.80`). **Add many…** bans a pasted list as one group you can remove with one click. Right-click an address: blacklist the IP, its subnet, or the owner's whole network (from whois).
- **Subscriptions…** (Rules) — a published list, e.g. `https://iplists.firehol.org/files/firehol_level1.netset`, banned as one group named after it. Add it with a name, an https address and an interval (daily, weekly, monthly). Nothing is downloaded on its own: when an update is due, the page says so, and **Update now** downloads the list here and applies it with one administrator prompt. Entries that reach local or reserved addresses are left out (such lists name them as addresses that should not come from the internet). A failed download, an invalid entry or more than 100 000 entries keeps the group as it was. **Remove** also un-bans its addresses. The daemon never goes online itself.
- **Log connections** — on: every new connection to and from the machine goes to **Log** (and `/var/log/centurion/connections.log`). Off: nothing is logged.
- **Traffic accounting** — on: the daemon counts the bytes each program sends and receives, per day. A connection is counted when it closes. **Connections** gets a *Today* column, and the **Traffic** tab lists the last 30 days (totals are kept for 90 days in `/var/lib/centurion/traffic.json`, readable by the wheel group). Off: nothing is counted; the saved totals stay until **Delete totals…** on the Traffic tab.
- **Wi-Fi** — shown only on a machine with a wireless interface: link name, signal, link rate, retries and failed transmissions since connecting, with a plain warning when the signal is weak or the link loses packets, and how often the Wi-Fi firmware crashed since boot (Monitor's Wi-Fi events). Read every 3 s while the tab is open (`iw` is needed).
  **Channel View…** draws the networks around you by channel: each is as wide as the channels it takes and as high as it is strong, yours in the accent colour. Under each channel stands how many networks reach into it, and a sentence says where the fewest are. *Rescan* asks for a new scan. It counts networks, not their traffic.
- **IP info** — reverse DNS + whois. **Full lookup…** opens the address in **Lookup**.
- **Firewall** — **Firewall on**, then what happens by default to new **incoming** and **outgoing** connections: *Allow*, *Block* (dropped silently) or *Reject* (refused at once). **Rules** are tried from the top; the first match decides. A rule has a direction, an action, TCP / UDP / both, ports (`22, 8000-8100`), and optionally a remote address (`lan`, an address, CIDR block or range) and an interface (`wlan0`, `wg*`). A yellow rule can never match because one above it already decides. Loopback, replies to open connections, DHCP and IPv6 neighbour discovery always pass. Choosing *Block* for outgoing offers to keep DNS, NTP and web open first. A new blocking rule also ends the live connections it covers; changing a default policy leaves open connections alone.
  **Check live rules…** (administrator password) shows hit counters, what is really loaded, and other firewalls on the same hooks. A drop in another table (ufw, firewalld, `iptables-nft`) wins over an allow here. While **Log connections** is on, what the firewall stops appears in **Log** with the program, at most 20 packets a second. The rules live in the `centurion-netguard` service: when it stops, its table goes and nothing is filtered, so keep it enabled. It starts before the network, and puts its table back if something removes it (`nft flush ruleset`, a restart of the nftables service). If `/etc/centurion/netguard.json` cannot be read, it blocks new incoming connections and says so until the file is fixed. *Local networks* means private addresses: everyone on the network you are connected to, on public Wi-Fi too; add an interface to a rule to limit it further. Traffic forwarded for VMs and containers is not filtered, but connections to ports published for them count as incoming, and so do their connections *to this machine*: allow them (for example with an interface rule for `virbr0`) when incoming is blocked.
- **Open ports** — who can reach each listening socket, with its firewall state. **Open**, **LAN only**, **Close** and **Use default** change the selected port in the firewall (the program itself keeps running).
- **Lookup** — **Whois** for an address, CIDR block, AS number (`AS15169`) or domain: registry and registrar records, dates, status, name servers, abuse contact. *Routing data* adds the origin AS, BGP prefix and AS name from Team Cymru's public service, which then also receives the query. **DNS records** (A, AAAA, CNAME, MX, NS, TXT, or PTR for an address; optionally through a chosen server), **Port check** (TCP, up to 1024 ports), **Ping**, **Traceroute**. Nothing runs until you press **Run**.

### System Tools
Sensors · CPU · Memory · DMI · PCI · PCIe detail · USB · Storage · SMART · NVIDIA · Graphics · Kernel · Battery · Thermal · Security · Firmware updates. Each runs the matching system command and shows the output (DMI, PCIe detail, SMART need the admin password; NVIDIA and Graphics may wake the dGPU). A tool that is not installed shows the command for your distribution (`emerge`, `pacman -S`, `dnf install` or `apt install`, from `/etc/os-release`), or only its name when the distribution is not recognised.
- **Thermal** — every ACPI thermal zone's type, temperature (millidegrees Celsius) and trip points. Shown only when the kernel has a thermal zone; many AMD laptops have none, their temperatures are on the Sensors page.
- **Security** — CPU vulnerability mitigations, kernel lockdown, Secure Boot (`mokutil`), the kernel taint flags decoded into one line per flag, and the microcode revision.
- **Firmware updates** — `fwupdmgr get-devices` and `get-updates`. Looking for updates contacts the LVFS server on the internet, so this page runs only on **Run again**, never when it is opened.
- **EDID / VRR → Panel controls…** — internal brightness, resolution and refresh rate through KDE Plasma, wlroots or XRandR where available. Per-panel scaling uses KDE Plasma or wlroots. HDR, wide color gamut and panel EDID/sRGB profiles appear when the Plasma backend reports the corresponding capability.
- **PipeWire Audio Doctor → Audio controls…** — volume and mute for the default output and microphone. Uses WirePlumber (`wpctl`) or PulseAudio (`pactl`) in the logged-in session.

PCI lists the live link of each GPU and NVMe drive. A link running with fewer lanes than the device supports is flagged with a line naming the lane count; check again under load, because a lower speed at idle is normal and only noted.

**Why doesn't the hardware sleep?** appears when the last three sleeps of at least 10 minutes each spent under 2 % of their time in the hardware (SoC) low-power state. One click reads the settings that usually keep it from being reached: the suspend mode, PCIe ASPM policy, NVMe power states and runtime power management, USB devices kept awake, whether the NVIDIA GPU is powered now, and the AMD / Intel power counters from debugfs (root; the password is not asked for an active session). It changes nothing. Findings are listed in plain words, and the raw counters are shown below them.

**Can this machine hibernate?** (Sleep) checks, without a password and without changing anything, what a hibernate needs: the kernel offers it (`disk` in `/sys/power/state`), no kernel lockdown (Secure Boot usually turns it on, and the kernel then refuses), swap on disk at least as large as the memory (zram does not count: it lives in memory), `resume=` on the kernel command line or systemd's `HibernateLocation` EFI variable, and whether the swap is encrypted (plain dm-crypt with a random key cannot hold the image; LUKS must be unlocked by the initramfs).

### Kernel Log
Warnings or worse, kept across boots.

- **Level** — *WARN and worse* (everything saved), *ERR and worse*, *CRIT and worse*, *ALERT and worse* or *EMERG only*.
- **Group repeats** (on by default) — messages that differ only in their numbers (counters, addresses, process ids) become one line with `×N` and the time of the last one. The saved log keeps every line.
- **Only new** — shows the messages that no earlier boot in the saved log had. After a kernel or driver update this is the list of what changed.
- **Mute this message** — right-click a line. Muted messages are hidden (the count is shown under the list); **Show muted** brings them back, and **Unmute this message** undoes it. The list is kept in `gui.ini` (`klog/muted`).

The page reads the saved log when it is shown or its options change; nothing runs in the background for it.

### Notifications…
The **Notifications…** button on the Monitor's toolbar (Health) picks which alerts reach the desktop:
- *Hardware and driver errors* (Health scan), *Blocked connections* (Network guard), *Backup reminders and finished backups*, *Curve guard* (suspect or reset curves), *Disk health* (SMART), *Lid closed while the machine stays awake*, *Cooling test reminders* and *Power mode changes*. A switched-off category is hidden on the desktop; the event itself stays where it is listed (Monitor, Network, Curve stability, Backup, SMART, Cooling).
- *Hardware and driver alerts: critical only* — hides plain errors and keeps critical ones.
- *While a game runs, hold these alerts* — the alerts that arrive during a game session wait, and when the session ends one summary notification lists them (the first five, then the count).

A scene switch and a power mode change (Fn+Q, Centurion or the firmware) show the scene's or the mode's own picture. A scene that also changes the mode sends one notification, the scene's. Pressing Fn+Q several times sends one, for the last mode. Mode changes made during a game are not held for the summary.

Other notifications (a game detected, a scene switched, fans put back to Auto) are not in these categories and always show. Settings are kept in `gui.ini` (`notify/…`).

### Backups
- **Centurion configuration** — scenes, presets, curves, lighting, boot profiles, network rules, calibration. Optional *System profile* (Portage config, kernel config, fstab, package list — reference only) and *Logs*. Saving needs no password; restoring the root-owned part does. A safety copy is made before every restore.
- **System image** — choose folder and compressor, options *Low priority*, *Verify*, *Include /home*, retention. Writes `backup-DATE.tar.gz` of `/`. **Restore** to any target path (type `RESTORE` for `/`). Admin password every time.
  - *Incremental* — writes only what changed since the newest image in the folder (`backup-DATE_HHMMSS-iN.tar.gz`, up to 6 increments after a full image). An increment keeps its chain's encryption: switching encryption on or off, or to another public key, starts a new chain with a full image (the log says why); with a passphrase, the chain's passphrase is checked first. Retention removes a whole chain (a full image with its increments), never a single increment. In the list an increment sits under its full image, with the size of the whole set.
  - **Restoring an increment** unpacks the full image and each increment in order. What was deleted or renamed on the system between the images is deleted or renamed again — but only among the files these images themselves restored. Files the target has of its own, everything the images excluded (`/home/*`, `/mnt/*`, the disk you restore from…) and anything behind a mount point are never touched. (GNU tar's own incremental restore deletes all of those; Centurion does not use it.)
  - *Encryption* — **Passphrase**: asked (twice) when the image is made and when it is read back, never stored; the image is verified right away like an unencrypted one. **Public key (age)**: paste an `age1…` key or make one with **New key pair…** (`age-keygen`; the secret key goes into a file you choose, readable only by you — move it off this computer). The image is written as `….tar.gz.age`. Reading it back asks for the `AGE-SECRET-KEY-…` line or the key file (**Load key file…**); an image made to a key is verified later, from the list, with that key. Secrets are used for that run only: they reach the helper on its standard input, a key goes to age through a pipe and a passphrase through age's own prompt — never into a file. Without the passphrase or the secret key the image cannot be read. The snapshot of an encrypted image (the list of every archived path) stays in `/var/lib/centurion/backup-snar`, not next to the image.
  - *Verify selected* works on several archives at once (one line per archive). Each result is remembered (`~/.local/state/centurion/backup-verify.json`) and shown in the list: *readable DATE*, or in red *FAILED verification* with the reason, until the file changes. An increment whose earlier images are missing is reported as readable but incomplete.
- **Automatic** — the configuration is backed up on its own when the newest one in the folder is older than the set interval (default 7 days; no password; only `…-auto` archives are pruned, keep-newest count). A system image needs the password, so Centurion only **reminds** you (tray, at most once a day) when the newest image is older than the interval you set (default 30 days, 0 = off).
- **Compare two…** — select two *Centurion configuration* archives (Ctrl+click); they are put in time order. **Compare with now…** — one archive against the configuration as it is now ("what did I change since this backup?"). A window lists, under *Changed / Added / Removed*, each file and inside it the keys that changed (JSON, `.ini`, and KEY=value files such as a kernel `.config` — `# CONFIG_X is not set` counts — `conf.d` or `make.conf`), or the lines removed and added for other text. When both have a system profile, *Packages* shows installed packages added, removed and at another version. Logs and per-boot facts (mounts, loaded modules) are not compared; files that cannot be read now are listed apart rather than as removed. A filter box and **Copy as text**. Reads only, restores nothing.
- **Before firmware writes** — the BIOS memory timings, BIOS CPU OC, GPU MUX mode and a forced iGPU-only switch persist in firmware and always ask for the password. Right before each one, the configuration is copied to the same folder as `…-pre-memtiming`, `…-pre-biosoc`, `…-pre-gpumux` or `…-pre-igpu` (no password; a system profile is included when the Backup page has it ticked). Only the newest 5 of these copies are kept. If the copy fails, the write still goes ahead and a notification says why.

### Misc
Health → Advanced → **Misc** is for experiments: compare a value before and after a change (A/B) for PCIe links, NVMe, power limits, WMI events and sleep. It opens read-only; a live PCIe or NVMe change is a 15-second trial and needs the unlock PIN. *Restore all original values* puts everything back, and so does a restart, unless you chose a Misc preset to load at boot. Save your work before the load and sleep tests.

### Console
Health → Advanced → **Console** shows what a terminal would show if every command Centurion runs had been typed
there: each program's command line (`$ …`, with a `#N name` tag so the lines of programs running at the same time
can be told apart), the request it was sent on its standard input (`< {"op": …}`), every line it printed (standard
error in amber), and how it ended (exit code and time taken, red when it failed or could not start). Programs started
on their own (a scene's command, game hooks) show only their command line. Centurion's own warnings and messages are
listed too, and still reach the terminal it was started from.

- **Search** (Ctrl+F) marks every match; **Enter** / **Shift+Enter** (or the arrows) step to the next / previous one,
  wrapping around, and the counter shows *n / total*. The newest match is selected first. Not case-sensitive.
- **Clear** empties the console; programs still running keep adding their lines.
- Kept in memory for the session only (the last 20 000 lines, at most 128 KiB of output per program and channel;
  raw data such as live-lighting screen or audio capture is replaced by one note), never written to disk. The unlock PIN, backup passphrases and other `pin` / `passphrase` / `password` / `secret` /
  `token` values in requests and replies, and age secret keys, are shown as `***`.

## 10. Command-line cheat sheet

```sh
centurion --window            # open the window
centurion-gamemode STATUS                      # game-mode state
centurion-gamemode SCENE "Gaming"              # apply a scene from a script
centurion-gamemode AUTO                        # AC/battery scenes while the GUI is not running (autostart it)
centurion-gamemode RESTORE                     # undo game tuning
centurion-autotune gaming                      # preview a preset
centurion-autotune gaming --save               # save as "Auto Gaming"
centurion-autotune audit --fix                 # repair unsafe saved values
centurion-autotune report 30                   # memory / PSI over 30 s
sudo centurion-calibrate --budget 15           # measure the machine
centurion-boot-guard status                    # boot-guard state (sudo … reset to clear)
centurion-netguard status | list | whois 1.2.3.4 | whois AS15169 | whois example.com
sudo centurion-intel-uv read                   # Intel undervolt state
nvcurve sensors                          # hotspot / VRAM temps, throttle reasons
sudo nvcurve reset-all                   # everything NVIDIA back to stock
centurion-gamemode OVERLAY                     # "Scene · Profile" line (MangoHud exec=)
centurion-safe-mode                            # everything back to safe values, see section 11
centurion-cooltest run                         # cooling test in a terminal (about 4 minutes of full load)
centurion-cooltest status                      # its results and baseline
centurion-export prometheus                    # sensor values as Prometheus text (Centurion must run)
centurion-export prometheus FILE --headless --interval 30   # without the GUI: fewer sensors, file renewed every 30 s
centurion-export mqtt HOST --topic centurion   # one retained message per value (needs mosquitto_pub)
sudo centurion-collect                         # hardware report for adding a model; look through it before sharing
```

**D-Bus API** (session bus, while Centurion runs — for KDE Connect, Home Assistant, Stream Deck, scripts):

```sh
D="gdbus call --session -d com.centurion.Centurion -o /com/centurion/Centurion -m com.centurion.Centurion"
$D.ListScenes                    # ['Gaming', 'Quiet']
$D.ApplyScene Gaming             # queued like a tray click; signal SceneApplied(name, ok)
$D.ActiveScene
$D.PowerProfiles                 # profiles the firmware offers
$D.SetPowerProfile performance   # signal PowerProfileChanged(profile)
$D.PowerProfile
$D.Sensors                       # Home's Live rows: cpu, fans, storage, power, igpu, battery
$D.SensorValues                  # the same as numbers: cpu_temp_c, fan1_rpm, battery_percent, …
$D.HealthSummary                 # Health → Overview: worst level (-1 no data, 0 ok, 1 watch, 2 attention) and the cards
$D.HealthEvents 0                # up to the last 5000 classified kernel events seen this session, seq > 0, oldest first; signal HealthEvent(kind, level, title)
$D.SafeMode                      # same as centurion-safe-mode; signal SafeModeFinished(ok, log)
```

Any process of your user can call it, like `centurion-gamemode`; root work still asks polkit as usual.

For a Scene’s **Run command** or a desktop shortcut, these run in the current user session:

```sh
centurion-display list
centurion-display set-mode 1920 1080 60
centurion-display set-scale 1.25
centurion-display set-hdr on
centurion-display set-wcg on
centurion-display set-color-profile edid
centurion-display audio speaker volume 40
centurion-display audio microphone mute on
```

## 11. When something goes wrong

Go down the list until it is fixed:

1. **Odd behaviour after tuning** → Optimizations → *Back to stock* (Classic: *Restore originals*).
2. **Still odd** → *↺ Return to boot-guard defaults* (Classic), then `centurion-autotune audit --fix`.
3. **Everything at once** → `centurion-safe-mode` in a terminal, or *Emergency safe mode…* in the tray. It resets the CPU curve or undervolt, NVIDIA and AMD GPU settings, optimizations and Misc settings, gives the fans back to the firmware and picks the Balanced profile. It goes on when a step fails and names it. It does not switch off boot services, so what they apply comes back after a restart.
4. **Crash on boot** → boot-guard pauses presets automatically; fix the offending undervolt / curve, then *Resume boot presets* on Home (or `sudo centurion-boot-guard reset`).
5. **Bad GPU curve** → NVIDIA tab → *Reset All*; or `sudo nvcurve reset-all` from a console.
6. **Bad CPU curve** → Ryzen → *Reset Curve Optimizer* (tray: *CPU Curve → Reset curve*).
7. **dGPU gone after iGPU-only** → Home → *Bring NVIDIA back*, or reboot.
8. **BIOS setting changes by itself** → read `/var/log/centurion/writes.log` to see what Centurion wrote.
9. **Laptop will not boot after BIOS memory timings** → BIOS recovery / reseat RAM; this is why that editor asks for confirmation — change small steps.
10. **Restore a known-good setup** → Health → Backup → *Centurion configuration* → restore.

## 12. Glossary

| Term | Meaning |
|---|---|
| **Scene** | Named setup of the whole machine |
| **Preset** | Named set of Optimizations rows |
| **★ / ⏻** | ★ = default (games / GPU boot curve); ⏻ = applied at boot |
| **Boot guard** | Pauses boot presets after a crashed boot |
| **CCD** | CPU chiplet; on X3D chips one CCD has the V-Cache |
| **CO** | Curve Optimizer (Ryzen undervolt) |
| **cTGP / Dynamic Boost** | GPU base power limit / extra shared with the CPU |
| **EPP** | Energy-performance preference of the CPU governor |
| **PSI** | Linux pressure-stall information (stall time for CPU / memory / I/O) |
| **D3cold** | Deepest PCIe power-off state — what lets the dGPU sleep |
| **MUX** | Hardware switch that wires the panel to the iGPU or the dGPU |
