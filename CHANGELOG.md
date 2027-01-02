# Changelog

Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Versions follow the
`[workspace.package] version` in `Cargo.toml`, which the GUI and every crate share.

## [Unreleased]

### Fixed
- **A device that fell asleep during a game no longer keeps game mode open.** With `pci.latency_timer` in the game's preset, a PCI device that was suspended
  when the game ended could not get its old value back, and every later preset, scene and setting was refused until it woke up. The game now ends; the old
  value stays on record and goes back with a later restore. A device that ignores the setting (most PCIe devices do) leaves no record at all.
- **Changing the preset or scene takes back every setting the new one does not have.** One applied on its own on top of a preset, for the same files (NVMe
  interrupts after all interrupts, for example), stayed in force while the change was reported as complete.
- **A setting that does not hold no longer costs another one its original value.** When a narrower setting (energy preference of the E-cores) went back and the
  general one stayed, a later restore reported success but left those cores changed.

### Changed
- **Gentoo:** the dev branch ebuild is now `sys-power/centurion-dev` (was `centurion-experimental`), after the branch it builds. The
  [centurion overlay](https://github.com/arabcian/centurion-overlay) has the releases as `sys-power/centurion`, and there Portage renames an installed
  `centurion-experimental` by itself. With a copy in a local overlay, unmerge the old one first. `LICENSE` now names CC0-1.0 and ISC too, which two crates use.

## [2027.1.1] - 2027-01-02

Published as a beta.

### Changed: branch names
- **`main` is now `stable` and `experimental` is now `dev`.** Both start from this release: `dev` takes the changes, `stable` follows with each release. The 0.9.x line ends with
  0.9.2. A clone made before needs the new name once: `git fetch --prune origin && git switch -C stable --track origin/stable`. Copies of the Gentoo ebuild and the Arch
  `-git` recipe that name the old branch have to be replaced. The package name stays `centurion-experimental`.

### Changed: one interface, two drawings
- **The Classic interface is gone.** Everybody has the interface with the navigation bar. Whoever had chosen Classic gets it with the rich drawing at the next start; themes, scenes, presets and the other settings stay.
- **Home → Preferences → Drawing** chooses between *Rich* (the default: light, gradients, glass and animation) and *Plain* (the same pages in flat colours, with the earlier palettes). The choice is kept; Centurion offers to restart for it. `CENTURION_GRAPHICS=rich|plain` still overrides it for one run; `CENTURION_UI` has no meaning any more.

### Changed
- **cTGP and Dynamic Boost take their limits from the BIOS on every model.** The firmware's own list of values for the fitted GPU was only read on the
  Legion Pro 5 16IRX8. Now it is asked for everywhere, and its highest value is the maximum. A BIOS without the list keeps the fixed limits. Models whose
  ACPI tables nobody has read can set these limits too when their BIOS lists them and does not mark them as not writable.
- **cTGP and Dynamic Boost go in steps of 1 W on every model,** cTGP from 5 W, Dynamic Boost from 0 W. The values in the BIOS list are only Lenovo's own steps
  (such as 15, 20 and 25 W); a Legion Pro 7 16AFR10H was seen holding 99 W and 1 W. Every write is read back, and undone if the firmware did not keep it.
  At 0 W the firmware takes Dynamic Boost as off and the kernel may stop listing it; Centurion keeps the row and can set it again through Lenovo WMI. 0 W
  has not been tried on a laptop yet, and neither have the steps on other models. The Dynamic Boost floor of the Legion Pro 5 16IRX8 stays read-only.
- **PL1 tau and the CPU and GPU temperature limits are open on every model** whose BIOS lists them as writable, where the kernel gives no range for them.
  Before, only the Legion Pro 5 16IRX8 had them. Range, steps and default are the BIOS's own; the values are written in Custom only and read back. On AMD
  the firmware may store PL1 tau without using it. Not tried on a laptop yet.
- **Live verification after a scene also reads the limits written over Lenovo WMI** (cTGP, Dynamic Boost and the ones above) back from the firmware. They
  were always listed as unverified. Without an answer, as with the NVIDIA GPU off, they still are; a different value fails the check like any other limit.
- **The cTGP ceiling subtracts the GPU's real Dynamic Boost,** the highest value the BIOS lists, instead of always 25 W.

### Fixed
- **A sleeping NVIDIA GPU no longer makes a scene incomplete.** In hybrid mode the GPU was not woken for the scene's curve, but after 5 minutes the curve
  was dropped and the scene reported as partial; *Reset to stock* was dropped at once. Now it stays pending and is applied within 5 seconds of the GPU
  waking up by itself, also after a restart of Centurion. Failures on a GPU that is awake are reported as before.
- **Intel: no more "was taken back" for the maximum clock after a game.** With turbo off, as in a power saving preset, intel_pstate shows the base clock
  (1500000 on the E-cores of an i7-13700HX) for every higher limit. Restoring the limit from before the game was taken for a failed write, the game's
  record stayed open, and the next preset was reported as incomplete. Such a limit now counts as accepted, as it did on AMD. A limit first
  changed while turbo is off is recorded as "no limit" instead of as the base clock, which used to stay as a cap nobody had set.
- **The Firmware page no longer jumps or flickers when its values are read again.** Every visit deleted all rows and drew new ones, showed "Not read yet"
  in between and greyed the page out, so it lost its scroll position and the keyboard focus. Now the new values go into the rows that are there. Apply
  pressed during a read waits for it. A message and the banner about the power profile no longer change the height of the rows either.
- **Rescan on the Firmware page no longer makes it jump.** It still deleted all rows and showed "Not read yet" in the ones read through acpi_call. Now they
  keep their last value until the new one is in; values not applied yet are dropped, as before. "Not read yet", "Unavailable" and the other notes take the
  room of the slider, so a row has the same height with and without one. A note that does not fit is cut; its tooltip has all of it.
- **Larger sliders on the Firmware page.** Each slider has a line of its own over the full width of its box, under the name, the value and the keys, and its
  rail and knob are thicker. In a wide window it used to share one line with all of them and got about a fifth of the box.
- **The values on the Firmware page are no longer cut** ("15" and half a "W") after Centurion started in the tray. The widths were measured before the
  fonts of the theme were there; now they are measured again when the theme arrives.
- **The open Firmware page follows a scene or a changed power profile.** It read its values only when it was opened. Values not applied yet stay.
- **Calibration sessions no longer look weaker than they count.** The session tables showed only how many runs were weak when the session ended, also after
  later versions had given those runs their weight back. *Weak now* beside it counts by the rules of today, over the runs that are still in the file.
- **Small jumps and flickers on other pages.** Every Health page was drawn about 40 pixels too low for a moment and then jumped up. The CPU temperature
  in System Overview changed to "unavailable" and back every two seconds. On the dGPU page the list moved down when the usage record arrived, at every
  visit. Intel Undervolt and GPU Curve greyed their controls out for the short read at every visit; now only a read that takes over a second does. The
  trace beside a number on Home grew and shrank with every digit.

### Security
- **Trying risky settings and keeping them needs the PIN.** A saved preset could be tried while Centurion was locked, and *Keep* made its risky values
  confirmed for good: from then on they were applied without a question. Any program of the same user could do the same. Now root refuses both unless
  the request comes from the unlocked window. Values that are confirmed already can still be applied while locked, and the way back is always open: *Take back*, the
  end of the countdown and the resets ask for nothing. When the window locks during a trial, *Keep* asks for the PIN and the countdown goes on. The
  same holds for *Keep* of an NVIDIA curve; AMD GPU and Ryzen trials already worked this way.

### Changed: passwords
- **Network Protection no longer asks for the password at every step.** polkit keeps it for about five minutes, like the runtime changes in Health that end with a
  reboot. It holds for the Centurion window that asked and for that one kind of change: another program, a program the window started, SSH and every
  other action still ask. Locking or closing the window drops it. Configuration files, kernel modules and driver options, firmware, backups, boot
  presets and setting the PIN ask each time, as before.

### Changed: PGO builds
- **The PGO training run also opens the Health pages.** It walked only the tabs before, so clang took nearly all code of the Health pages for never used and optimized it for size. What needs root, an unlocked Centurion or a click is still not covered. The run takes about 10 seconds longer, and keeps its state files in the private folder even when `XDG_STATE_HOME` is set.

## [2027.1.0] - 2027-01-01

Published as a beta.

### Documentation
- **A tutorial for the first days:** [English](docs/TUTORIAL.md) and [Turkish](docs/TUTORIAL_TR.md), from the installation to the first own setup.
- What's New covers the ten days from 22 December, and its Turkish text is written in a more formal tone.
- The old work notes in `docs/` are one file now, `docs/archive.tar.xz`. Reviews and screenshots that nothing used any more left the repository.

### Fixed: packages and the clang build
- **`install-clang.sh` works again.** It stopped with "Permission denied" before it built anything, because `install.sh` is not marked as executable.
- **Clang PGO:** when the training leaves a profile that `llvm-profdata` cannot read, the installer builds without it, as it already does when there is
  no profile. It used to stop. A clang without its profiling runtime (`compiler-rt`, a package of its own on Debian and Ubuntu) is noticed before the
  build, not after the first half of it.
- **`centurion-health-collector`** gets the same hardening as the window: stack protector, FORTIFY, full RELRO, CET. The Debian 13 package
  had none of it; elsewhere it depended on the distribution's own flags.
- **Arch:** the package build makes no empty `-debug` package any more.
- **Fedora:** the helpers are built without the debug information that rpm removed again.
- **Arch, Fedora, Debian:** Python 3, which the hardware report (`centurion-collect`) needs, is an optional or recommended package now.
- **Gentoo:** `metadata.xml` describes `USE=clang` and is valid again.

### Changed: the PCIe link speed is set in Health Center only
- **Optimize no longer has *PCIe link speed cap · device 1–4*.** When the kernel refused a value, the row gave the same message for every choice and
  dropped the reason. It also offered steps that a device slower than its port cannot use. Health Center → Misc → PCIe → *Edit settings…* sets the
  same thing as a PCIe generation: only those both ends support, with the kernel's error, a read-back and an automatic way back.
- Saved presets, scenes and the startup preset may still contain the old settings; they are skipped. An approved preset with one asks for approval again.
- **Fixed in Health Center:** the generation of a port that is faster than its device could not be set back. After a boot such a port asks for more than
  the device can do; that number was then refused by Undo and by the automatic way back.

### Security: a locked window applies approved NVIDIA profiles only
- **While the window is locked, the curve tools reset, and apply what you approved; nothing else.** NVIDIA profiles were the gap: any saved one could be
  applied. Now the root helper accepts a profile only with values that were applied from the unlocked window before, like the CPU profiles. This holds for
  the page, the tray, scenes and game mode. A profile saved with other values waits for approval again.
- **After this update, apply each NVIDIA profile you use once from the unlocked window**: the ones in scenes, and "GAMING" for game mode. *Waiting for
  approval…* lists both, and its count in Optimizations → Presets includes them. Apply Profile asks for the PIN when the profile is not approved.

### Fixed: findings of the December security, privacy and stability audit
- **System backup:** an image that fails its verification is marked. No increment continues it, and "keep the newest" removes it before any good image.
- **OpenRC modules file:** added lines may only set module names and plain module arguments; a command hidden in the quotes was accepted before.
- **modprobe settings:** a backslash can no longer hide an `install` command from the check.
- **sysctl and udev settings:** `fs.binfmt_misc` keys are refused; they can register an interpreter that setuid programs run through.
- **Configuration restore:** a scene file that cannot be read is left out and named, instead of being restored with the program it may start.
- **Configuration restore:** files that could not be restored are shown, a restore that stops halfway names the system files it already replaced, and a crash can no longer leave a user file half-written.
- **Crash and boot history:** the record is kept under its size limit by dropping the oldest boots, and a file that cannot be read is set aside. It was replaced by an empty one before.
- **Firmware updates (fwupd):** Quit in the tray and a logout wait while an update is written; Centurion could close and end it before.
- **System backup:** the page warns when the image is not encrypted, and asks first when the folder's filesystem cannot keep it from other users.
- **Crash records:** the archive of kernel crash logs (`/var/lib/centurion/pstore`) is readable by root only; existing files are tightened too.
- **Game history:** `game-sessions.jsonl` is readable by you only, and Optimizations → Game launch has a button to delete it.
- **Uninstalling:** the list of data that stays is complete, and the Arch, Debian, Fedora and Gentoo packages show it too.
- **Traffic per program:** the Traffic tab can delete the saved totals, also while counting is on.
- **`centurion-sysdump.py`:** MAC addresses, disk ids, UUIDs, asset tags and the host name are left out or replaced, and the file is for root only.
- **System restore:** asks first when an image does not belong to root, because somebody else may have changed it.
- **Calibration with `--dir`:** the test files in a folder of yours can no longer be redirected to another place through a link.
- The memory test puts a record on file when it starts, so a machine that goes down during the test shows as such afterwards.
- A record that is there but cannot be read (data used per program, tuning outcomes, memory and CPU test history) is no longer replaced by an empty one: the helpers set it aside as `.unreadable`, the tests leave it and say the result was not saved.
- The diagnostics report also hides the user name in `/run/media` and `/media` paths, unlabelled UUIDs and the host name in systemd's boot message; WMI GUIDs stay readable.
- **Health Center:** Background Record… turns off the sampling done while the window is closed, and deletes that record. It stays on by default.
- The dGPU wake and battery histories and the exported kernel log and connection lists are readable by you only.
- **System restore:** a restore that stops halfway leaves `CENTURION-RESTORE-INCOMPLETE` in the target and says so; it is removed when the restore finishes.
- **Start at login:** Centurion asks its helper a second time, with more patience, before it takes a slow answer for an unsupported machine and closes.
- **Game history:** the last 500 sessions are kept, older ones are removed.
- **System backup:** the unfinished image a power cut or a kill leaves behind is removed when the next backup starts in that folder. It blocked every full image of the same day.
- `centurion-purge` and `uninstall.sh --purge` delete stored data by tool or by kind (settings, history, logs, results…). They ask about each group, keep by default and never touch BIOS memory backups or system images.

### Added: back and forward on the Optimizations page
- An arrow at each side of the Apply key goes back to the view, group or preset you came from, and forward again, in both looks. It also leads back to
  the page you opened Optimizations from. Changes that wait stay as they are, and nothing is written. *Alt+Left* and *Alt+Right* take the same steps now;
  they went from page to page only.

### Fixed: tests that failed while a package was being built
- The tests that run during the build no longer depend on the laptop that builds. They read its model name, its power limits, its TLP settings and its
  default font, so a Legion Pro 5 16IRX8 with TLP failed tests that pass elsewhere. A slow or busy processor now gets more time in the GPU stress tool's
  software test.
- The interface tests need about 45 seconds at best instead of about three minutes.

### Taken over from main
- **Logout, `kill`:** Centurion no longer asks about the fans when it is told to quit and the firmware refuses Auto or does not answer within 5 seconds.
  Nobody was there to answer, and the open question kept it from exiting.
- **Lighting, music effects:** an even beat that is found by its sound is not taken for an uneven one. This check was lost in an earlier takeover.

### Fixed: a missing button in the Firmware parameter inspector
- "Read Power Limit Sources…" was never added to the window; it now shows under the platform profile line.

### Fixed: music effects that froze before a beat
- **Lighting, sound effects:** in the last 0.3 seconds before every expected beat the keyboard was sent no frames, so the lights stood still for up to
  0.3 seconds, in some music longer. The frames between two beats go out again. The pace of the keyboard is unchanged. Measured with a simulated keyboard.

### Fixed: Health Center, Throttling reasons
- A CPU that reports a core thermal throttle counter but no package counter no longer gets a made-up package reading; the row is left out.

### Fixed: power limits and imported game settings
- **Optimize, RAPL PL1/PL2:** where the laptop's firmware names no range, a value up to 250 W was accepted. The CPU's rated power or the value at
  startup, whichever is higher, is the most now. Where neither is known, nothing is written. Laptops whose firmware names a range are unchanged.
- **Scenes, Import:** a bundle that changes settings when a game starts (game scene, CPU or GPU curve) asks first and is imported switched off unless
  you turn it on.

### Fixed: udev rules, uninstall and the write log
- **Health, configuration files:** a new udev rule can no longer start a systemd unit (`TAG+="systemd"`, `ENV{SYSTEMD_WANTS}`, `IMPORT{file}`) or open a
  device to the logged-in user (`TAG+="uaccess"`, `SECLABEL`). Rules a file already has stay as they are.
- **Uninstall:** Health → Misc settings go back to their earlier values too, not only Optimize.
- **Write log:** `writes.log`, which every user can read, no longer names the directory of a backup or a restore.

### Fixed: ways back that could be lost
- **GPU trial:** a trial whose apply failed, and whose own rollback failed too, is no longer treated as over. The GPU goes back to stock if the
  previous settings are not in place, and other GPU writes are refused until that has worked. Reset All stays available.
- **Optimize:** when a tried setting cannot be put back and `/run` is full, the record of its old value is kept and the rollback is tried again.
- **Fan watch:** the root process that returns a fixed fan speed no longer reads a line of any length into memory. An overlong line ends the watch and
  gives the fans back to the EC.

### Lenovo firmware
- **Lenovo's firmware interfaces are found again on kernels that number every WMI device** (`CONFIG_ACPI_WMI_LEGACY_DEVICE_NAMES` off, as in Gentoo's
  distribution kernel 6.18). The fan curve, fan speeds, firmware switches, lights, GPU limits and the capability list were reported as missing there, on
  every model. The list of WMI notifications in Health was empty for the same reason.
- **Legion Pro 5 16IRX8 (82WK) with BIOS KWCN47WW is supported like KWCN54WW.** The ACPI tables in Lenovo's two BIOS packages hold the same Lenovo
  firmware methods, line for line. Full Speed, iGPU mode, Over Drive, cTGP, the Dynamic Boost ceiling, PL1 tau, the firmware switches and lights follow
  the rules KWCN54WW has. The GPU mode (MUX) switch stays off: this BIOS answers the support question with 2, and what 2 means is not known.
  Not yet tried on a laptop.
- **On any other BIOS this laptop is read-only on the firmware's own methods**, because those ACPI tables were not read. Values are shown; power profiles,
  Custom mode and the charge type work through the kernel's own interfaces.
- **PL1 and PL2 of the Legion Pro 5 16IRX8 (KWCN47WW and KWCN54WW) are read and written with the firmware's own method**, within the kernel's range. The
  kernel (seen in Linux 6.18) asks this BIOS with an id it does not know, so it showed 0 and its writes were lost without an error. Mapped from the
  BIOS's ACPI tables, not yet tried on a laptop.
- **The fan curve of the Legion Pro 5 16IRX8 can be written on every KWCN BIOS**, in the Custom profile only. The
  calls are those of Lenovo Legion Toolkit, which has no BIOS limit for this model, and the table is read back twice. A table the firmware has not
  filled yet is explained instead of being called unsupported. Not yet tried by Centurion on this laptop.
- **Four more limits on the Legion Pro 5 16IRX8 (KWCN47WW and KWCN54WW), in Custom only:** the CPU limit while CPU and GPU are both loaded, the CPU and
  the GPU temperature limit, and the extra total power on the full-power adapter. Range, step and default come from the BIOS's own list, a limit it does
  not list is not written, and every value is read back. The CPU temperature limit shares a register with *TCC offset* and Intel Undervolt; the
  page says so when they differ. Mapped from KWCN54WW's ACPI tables, not yet tried on a laptop.
- **The "Custom in Fn+Q" switch is shown on this laptop only if the BIOS lists it.**
- **The profile the kernel calls `performance` is named Extreme where it is Extreme.** Kernels before Linux 7.0 use that word for Lenovo's Extreme mode
  and `balanced-performance` for Performance, when both are offered. Home, tray, scenes and the game overlay now say what the profile does; what is
  written stays the same. A scene that uses `performance` there warns that the word changes its meaning with Linux 7.0.
- A limit the kernel lists without a range (0 to 0) says "Not supported by this BIOS".

### Intel
- **Turbo switched off by the firmware is recognised** (MSR 0x1A0 bit 38). Optimize, Undervolt and Health Center say so, and Optimize no longer
  tries to switch on what Linux cannot.
- **PL4 is found where only the MMIO copy of the limits has it**, as on Raptor Lake HX. The stock value remembers its interface; the two are never mixed.
- **PL1 and PL2 in Optimize:** the CPU's rated power (TDP) is no longer taken for the highest value allowed. The ceiling is the one the laptop's firmware
  names. The row shows the lower of the MSR and MMIO limits, the one the CPU follows, and lists both.

### Optimize
- **New: Lockup watchdog CPUs** (`kernel.watchdog_cpumask`, Kernel Tuning) keeps the lock-up detector's timer off the game's cores, and **AccECN counters
  in the TCP header** (`net.tcp_ecn_option`, Network Tuning). TCP ECN takes 3, 4 and 5 where the kernel has Accurate ECN. No preset sets any of them.
- **PCIe link speed cap:** a device that is slower than its port no longer reads as a cap that somebody set.

### Health and hardware report
- An NVMe drive that reports 0 °C counts as having no sensor, and a trip point of 0 °C is ignored.
- `lpm-collect.sh` collects the size of HID feature reports, and disassembles the ACPI tables one by one when they cannot be read together.

## [2026.12.4] - 2026-12-30

### Fixed: the medium findings of the December review
- **PIN and privacy:** a restart for a theme or language locks again, and "Copy all" in System Info no longer copies your mount paths.
- **GPU trial and test evidence:** the first trial after a restart no longer asks for Reset All, cards without clock locks can be tried, test results
  are kept when the power limit cannot be read or the base curve moved with temperature, and a test of another GPU is not labelled with the NVIDIA curve.
- **CPU and firmware:** a clean stop no longer counts as a crash for the Intel boot guard, a quit signal ends a running Intel trial, CPU stress and your
  own test end when the window dies, a firmware value that does not verify is put back, and the BIOS timing editor no longer locks up after a restore.
- **Optimize and calibration:** the discard limit can be written on a computer with a disk without TRIM, a shared interrupt file is restored, one failed
  stage no longer cancels the remaining calibration sessions, a setting left out on one power source is measured on the other, and an unreadable disk
  write ledger no longer starts again from zero.
- **Scenes and game mode:** a failed light or brightness step no longer drops the GPU curve, the previous scene returns when the power source has none
  of its own, "CO Verification" is known to game mode, and a power source change during a CPU trial is applied afterwards.
- **Sound effects:** screen effects get their sound back when the audio source ends.
- **Fans:** a fixed speed goes back to Auto when Centurion crashes or is killed.
- Removing the package says so when settings could not be restored, and missing Turkish texts were added.

### Autotune calibration
- **A new kernel costs less of the old measurements.** A run from another kernel version counts 0.9 instead of 0.8, and old runs now cover up to 5 of
  the 6 runs a value needs (before: 3), so a new kernel tries every value once and then goes on to pairs and doubts.

### Lenovo firmware
- **Legion Pro 5 16IRX8 (82WK) with BIOS KWCN54WW: lid logo light, white keyboard backlight level, GPU power limits and PL1 tau.** Mapped from that BIOS's
  ACPI tables and not yet tried on a laptop. cTGP and the Dynamic Boost ceiling take only the values the BIOS lists for the installed GPU (RTX 4070:
  115 W + 25 W = 140 W), PL1 tau only its 13 time steps from 20 to 160 s. These three need no kernel attribute, so they also work before Linux 7.1. The
  Dynamic Boost floor stays off: this BIOS sets it back to 0.
  A value outside those lists is refused even if the kernel reports a wider range, and nothing is written while the present value is implausible.
- **Lights the laptop does not have are no longer shown.** The white backlight level and the logo switch follow the firmware's own list of lights, and
  the white backlight level is never shown on a Legion Pro 7, whose keyboards are all RGB.

### Documentation
- The handbook now covers the new interface's Optimizations views, all Health pages, CO Search, Curve Shaper and PBO, SMU telemetry and the newer
  commands. New: an index of `docs/`, CONTRIBUTING and SECURITY.

## [2026.12.3] - 2026-12-29

Not published on its own; 2026.12.4 contains all of it.

### Optimize and Autotune
- **Autotune: a press on a value chooses it.** In every list with values, also "You can try by hand", "Left out for this goal" and "Estimates
  weighed and left out", a press on the proposed value takes it and a press on the running one leaves it alone; the chosen one is framed. What was
  chosen beside the proposal is written, saved and forecast together with it. A press on the name still opens the setting.
- **Autotune says what each setting is for.** The panel at the right names what the chosen goal is about, each proposed change what it was chosen
  for and why, and "Left out for this goal, and why" what the goal has no use for. A setting's own panel shows the same. "Not possible here" now
  lists only what this computer cannot take.
- Closing the page while a number field had the focus could crash it; fixed.
- **A setting that could not be applied says why, in English and Turkish, and is one click away.** "Show why" in the bar lists every setting with what
  was asked for, what stands now, the reason, and what helps: the nearest valid value, the setting it waits for, or another try. The names open the
  setting, also those that live in System tools. The list stands in the panel at the right, so nothing moves and no window comes up.
- **Risky settings are asked for before they are tried**, each with what can happen. One that can cost data or make a device disappear needs its own
  tick. The rest is written at once and stays, also when the trial of the risky ones is not confirmed.
- **The page says before Apply what will become of a value**: rounded, outside the limit, or waiting for another setting. Fields know the limits of the
  running kernel, where they come from, and the unit.
- **Desktop notifications** when a scene, a game or the start of the computer left a setting out, when a trial or the guard took values back, and when the
  computer stopped during a trial. "Show the setting" opens it. Nothing is shown while the window is open, except after such a stop.
- "Apply anyway…" is gone: the usual Apply already leaves out what this computer does not take, and says so.
- **Settings no longer offer values the kernel refuses.** `sched.preempt` lists what the running kernel takes; the two "Compile throughput" presets use
  `lazy` instead of `voluntary`, which recent kernels refuse on x86. The smallest value is now right for the socket send buffer, the per-CPU network
  memory, the receive time budget (it depends on the timer rate) and the per-CPU free lists. Request size, SATA queue depth and NVMe queue counts
  stop at what the device takes.
- **Rounding by the kernel is no failure any more.** A largest pipe of 100000 becomes 131072 and counts as applied; before, a preset could go back
  over it. The same holds for disk timeouts, deadlines, fault-around, RCU checks, the Intel uncore clock and three limits held by another setting.
- **A disk that is busy for a moment** is asked again, up to three times, when its scheduler or queue depth is changed.
- Nine on/off settings are switches instead of number fields; saved 0 and 1 stay valid. `vm.laptop_mode` says that Linux 7.0 and later ignore it.
  SATA link power also offers `min_power_with_partial`.
- **Every setting has a risk level**, from low to critical, in one table. More settings now ask for a 20 second trial because they can freeze the
  computer or lose a disk, among them the clock source, the reserve of free memory, PCIe power saving and the sleep mode. The helper also says for
  every setting its unit, the range this computer takes, which setting it has to agree with and which one it needs first.
- **One refused setting no longer takes the whole preset back.** Each setting stands for itself, only settings that belong together go back together.
  Harmless ones stay at once; the 20 second trial is for risky settings only. The reply and the history name every setting that did not hold, with the
  value, the reason and the limit.
- **A value the computer froze on is remembered.** It is on disk before it is tried. After a crash it is not applied again by itself. Scenes, games
  and startup write risky values only if they were kept once on this computer; those in presets already stored count as kept.
- **Autotune proposes only what the chosen goal is for.** Every goal stands for a few workloads, such as games, builds or idle time, and each setting names
  those that notice it. A setting the goal has no use for stays out however well it scores, and one it touches only on the side has to win by twice the margin.
  A reliable measurement on your computer outranks this. What was left out is listed with the reason, and values that the last goal had set are taken back.
- **Every setting of the Experimental Optimize page has a plain name and a one-line description**, in English and Turkish. 213 of the 592 showed the
  kernel's own name until now, such as `TTWU_QUEUE (debugfs)`. The search still finds them by the kernel's name. PCIe link caps and disk power levels
  keep the label that names their device.
- **Autotune now weighs every setting of the Optimize page.** Settings that no benchmark can show were left out. Each now has an estimate from
  documentation, kernel source or published tests. It counts less the more seldom the effect shows, and is chosen only when it passes the win threshold.
  An estimate never costs stability, and risky settings and those you changed stay yours. `docs/AUTOTUNE_ESTIMATES.md` lists all of them with their source.
- **The proposal shows its effect on the weights**: marks in every row (filled is measured, dashed is an estimate) and one graph for the whole proposal.
  "Estimates weighed and left out" says for each setting why it is not in.
- *Also choose settings on researched estimates* in "Weights and thresholds…" switches this off, `--no-estimates` on the command line.
- **Nine estimates were wrong and are corrected**, among them larger dm-crypt requests, which slow a disk down instead of speeding it up.
- **A calibration keeps its say much longer.** Measurements now lose half their weight in 180 days instead of 90, count 80 % instead of 50 % after a
  change of kernel version, and 85 % instead of 70 % after a BIOS or microcode update. Ten weeks and one kernel version later a calibration keeps
  about 60 % of its weight; it was 29 %. Existing calibrations gain at once, without measuring again. New measurements still count more.
- **The zram RAM limit can be set again, 0 (no limit) included.** The kernel lets its file only be written, so Centurion could not read the value and
  refused every change. It now takes the limit in force from the device's statistics, and the "Now" column shows it.
- **Autotune lifts the clock limits another profile left behind.** Gaming, Throughput and Desktop name the full clock and the boost of each AMD CCD
  they do not hold back themselves. Gaming on an X3D laptop still caps the frequency CCD at 70 %.
- **A clock cap above what the CPU can do becomes its highest clock**, in the field and in a preset, instead of being refused or reported as not in effect.
- **The allowed range names its unit** ("1 ms – 10 s" instead of "1000 – 10000000"), and the panel says what a number without a unit counts as.
- **The panel beside the settings no longer flickers or jumps when a value changes.** It is filled in one step and stays where it was scrolled to.
- **The lists stay where they are.** Going back to stock, "Show all", taking a proposed change out or folding a part of the proposal open no longer
  scrolls the list elsewhere or selects another setting.
- **The panel keeps up with the real values.** A value that is slow to read was shown from before a scene or another program had changed it, a request to
  read again was dropped while a reading was under way, and a saved preset or a new range did not reach the open panel.
- **Optimize asks the system for less.** The look at all settings every four seconds while the page is open makes about half as many system calls, with
  the same answer. Checking stored presets and values got cheaper in the same way.

### Calibration
- **A changed screen brightness no longer weakens a calibration on AC.** One change, or a screen that dimmed itself, made every later run of the
  phase count a fifth. Measured on a Legion, the brightness does not move the processor's power. A screen that goes off or on does: the runs after it
  are kept at full weight and compared with a reference run of their own. On battery a changed brightness still counts less.

### Sound effects
- **They wake the computer less.** Centurion reads the sound from PipeWire itself instead of through `parec`, which stays for PulseAudio. The window
  wakes 31 instead of 111 times a second while music plays (measured in a virtual machine with a virtual output, not on a laptop).
- **Silence is rest.** After 10 seconds without sound nothing is drawn until something plays, and the sound card can go to sleep. `parec` kept it awake.
- **Save power on battery**, a new choice on the Live effects page, off by default: on battery a sound effect lights the keyboard on every beat and
  twice between two beats.
- Only the four effects that show the spectrum still work it out.
- **They can follow music in the room.** "Sound source" on the Live effects page offers the microphone or line input. It is off by default and again after
  every start of Centurion. Nothing is recorded, and the noise of a quiet room does not light the keyboard.
- **A new song starts afresh.** When the player goes on to another song, the old tempo is dropped at once; when it pauses, the light calms down sooner.

### Screen effects
- **They follow the screen more closely.** Black bars of films are left out, dark scenes are lifted without turning grey, opposite colours no longer
  mix to mud, a cut is there with the first frame, and film noise no longer flickers. A small movement in a calm picture counts as much as a large
  one in a wild game.
- **No two are alike.** Heat camera no longer looks like Shadow theatre, nor Rain glass like Screen color sync: Heat camera tells warm colours from
  cold ones and leaves warm trails, the lantern of Shadow theatre swings, and the fog of Rain glass is dim. **Panoramic compass** finds pans in real
  pictures, where it stood still before. Stained glass, Color river, Paint splash, Flip mosaic, Prism, Screen shockwave, Rising bubbles, Color vortex
  and Falling blocks now answer to what happens on the screen and where. Names and saved choices stay as they are.
- **Less work:** the effects take about 40 % of the processor time they took (0.17 instead of 0.43 ms a frame on average, Motion comet 0.14 instead
  of 3.8 ms) and next to no memory traffic. Screen color sync draws nothing while the screen stands still. On Wayland the desktop is asked for at
  most 40 pictures a second instead of one for every frame of a 240 Hz screen, and the last picture of a change can no longer be missed. On X11
  shrinking the screen takes 0.1 instead of 2.4 ms. Measured with sample pictures, not on a keyboard.

### Keyboard lighting
- **Sound effects: the light falls on the beat more exactly.** The frame of a beat goes out at the beat's own moment instead of with the next regular
  frame, and to the keys alone; light strips follow one frame later. How long the keyboard takes for a frame is now measured, not assumed.
- **Sync…** on Live effects sets the light against the sound with a steady click, for example for wireless headphones. It is kept for each output.
- Live effects shows the tempo that the light follows, and whether the next beats are known.
- **Sound effects move with the music.** Rings, turns and fades follow the tempo, the light gathers just before a beat and opens on it, and one wave
  runs around the keyboard when the bass returns after four silent beats. With "Rotate colors" the colours change every eight bars instead of
  every 14 seconds.
- Even beats of a drum machine or a metronome are no longer taken for an aksak rhythm.

### NVIDIA page
- **Several selected points move together.** Dragging one of them takes the others along, and an arrow of the Offset field moves them all by the same
  step; both used to flatten or tear apart the curve between them. A number typed into the field still sets them all to that offset.
- **A locked page can still be looked at.** Zoom, pan, selection and the values of a point work without unlocking; no point moves. Reset Graph, which
  throws the draft away, now needs the unlock.
- **The graph starts about 150 pixels higher in windows below about 1240 pixels.** The readings take two rows there instead of four; the memory
  part of the load stands beside its caption.
- **The core cap sent is the one shown.** A profile with a cap but no compensation no longer takes over the compensation of the one before, a
  recorded cap just above 210 MHz is no longer raised, and turning only the cap off is applied instead of answered with "No offsets to apply".
- **A flatten takes its core cap along.** Editing a flattened point drops the flatten and the cap it filled in; a cap set by hand stays. Undo and
  Redo also cover the compensation.
- **Read Curve shows the VRAM lock in effect**, or "?" when it is unknown, so an older lock is not written again with the next Apply. A Min without
  a Max is reported instead of left out.
- **Unsaved edits survive Read Curve.** Restore Edits puts them back on the same curve, for example after a failed Apply.
- A scene that changes the curve while a draft is validated or a profile is named makes the old check void. A pressed point of a selection shows its
  own values, and points above 127 can be flattened.

### AMD GPU page
- **Load, the presets and the undervolt step change only what they say.** A profile without a voltage kept the one of the profile loaded before it, and a
  step also applied every other change waiting in the form. Both now start from what the card runs with; a step tests its 10 mV alone, and the
  waiting changes come back after the trial.
- **A failed Apply that could not be undone completely can be reverted again**, like a failed Revert. Until then only Revert and Reset work.
- **More cards have their controls**: the voltage offset of mobile RDNA2 cards that report nothing else (RX 6800M) and the power profiles of the RX 7700S.
- A running CUSTOM profile is shown instead of the first one in the list and is no longer sent. Next to a power profile that needs Manual, the
  performance level says Manual.
- Stock is what the driver reports after "Reset to stock". Before the first reset the driver's own defaults count where it names them, and the page
  says that the rest are the first values seen.
- During a trial, profiles cannot be loaded or saved. Settings changed by another program appear when you come back; your unapplied edits stay.
- Integrated graphics are recognised by a sensor only they have, not by the size of their memory.
- **Two equal columns, or one.** Cards of a row have the same width; below that they stand under each other. Tables with many points take the whole row
  and fold into 4 + 4 before anything scrolls sideways. The readings have fixed places in two rows, and profiles and card actions are two groups.

### Intel Undervolt page
- **Apply writes only what is ticked.** Ticking one voltage plane used to put the planes left unticked back to stock. Scenes and the tray still
  apply a saved profile as a whole.
- **A failed write says what became of it.** Each value put back is in the log, and "Hardware state unknown" stays on the page until a reset
  works, when one could not be. A failed UV lock test is no longer green.
- **A loaded profile brings nothing along from the one before it**: turbo groups, Speed Shift and uncore limits and power windows it does not name
  are "untouched". All its EPP switching rules survive saving. Limits this CPU has locked or does not have are left out, and the log names them.
- ThrottleStop import keeps different Core and Cache offsets, and one failed reading of a voltage plane no longer drops the values being edited.
- PL1/PL2 cannot be locked during a trial, and nothing is applied before the CPU has been read once.
- A boot profile that cannot be read is no longer replaced, which lost the other power source's values.
- The question before Reset voltages names everything that goes back, and Apply says that EPP switching needs the daemon.

### Scenes
- **The way back survives Push and Return.** After a temporary scene, the scene that a high GPU load had started still returns by itself. When an
  automatic return fails, Return goes to the scene that the message names, also with temporary scenes open.
- **A GPU that falls asleep ends the high load scene.** Its load could not be read then, and the scene stayed for good.
- **Capture current loses nothing.** Limits that cannot be read at the moment keep their saved value and are named, and a value changed by hand while
  the computer is still being read stays.
- Saving a scene on a computer without CPU tuning keeps its CPU profile.
- Apply and Push ask first when the scene's file was changed outside, instead of applying something else than the page shows. Deleting stops when
  another scene was built on it while the question was open.
- The refresh rate shows the stored value (59.94 instead of 60 Hz), and the hint of Fan boost gives the real order.

### Health Center
- **Missing readings are no longer shown as good results.** Sensor reliability without a readable temperature sensor and Sleep drain comparison
  without two groups to compare say so; a GPU's missing runtime counters show as "—" and a drive's missing Composite temperature as "N/A".
- **Sensor reliability judges every stretch on its own.** A frozen sensor stays reported when a longer steady stretch follows, and a sample without
  a power reading no longer counts as 0 W.
- **GPU power state residency counts a failure once and only for GPUs.** The same record in both saved logs was counted twice, and an NVMe drive's
  failed transition was counted too.

### Misc
- While a drive's temperature is watched, the load test runs on that drive; another one can be chosen after "Stop watching".
- Power Limit Drift: the late closing reading of one observation no longer replaces the report of a later one.

### Network
- **Wi-Fi Channel View has the new look.** The three bands stand side by side over the whole width, or one alone. Each network is as wide as the
  channels it takes and as high as it is strong, with its name on it; yours has the accent colour. Under each channel stands how many networks reach
  into it, and a sentence says how many share your channels and where the fewest are. A click finds a network in the chart and in the table.
  Frequency, center, range source and freshness are behind "Technical details". Counts come from what networks advertise, not from measured traffic.
- **It no longer opens empty.** Opened before Nearby Networks had been looked at, the window had nothing to show and did not say why. It now reads the
  results the system already has, can refresh and rescan by itself, and says what is missing: no adapter, no `iw`, no results yet, or an error.
  The classic interface is unchanged.

### Interface
- Reports without "Run again" have as many keys on the left of their bar as on the right.
- Fan Curve: the Level row under the chart is no longer cut in half while no fan has reported, and the columns stand exactly under their points.
- Events & Alerts keeps no empty strip free when there is no saved day to draw.
- A new temperature reading costs less to draw on the CPU and GPU cards of Home, and trying many accents or scene colours no longer fills memory.

### Fixed
- **NVIDIA: a trial is taken back even when something else changed the power limit meanwhile.** The limit stays as it is; the curve and VRAM go back.
  Until now nothing was taken back in that case.
- **Safe mode also resets AMD GPUs and the Misc settings.** It says so when a Misc preset is set to load at boot. For this, restoring all Misc
  settings to their originals no longer needs the unlock PIN; it still asks for administrator rights.
- **The safety check refuses more values that starve the machine:** huge pages over half of the RAM, strict overcommit with a ratio below 50, and a
  file name cache pressure below 0.1 through its divisor.
- **Kernel settings:** a denied sysctl key is also denied in another spelling, such as `kernel//modprobe`.
- **Misc presets:** the preset that loads at boot can no longer be overwritten with other values.
- **A trial in Optimize that could not be taken back is tried again** for about a minute. One failed write used to leave the risky value in place for
  good and forget the old one. Meanwhile nothing else is applied on top of it, and the page no longer says that a value went back when it did not.
- **A CPU or GPU power limit that the firmware caps is taken back.** When the firmware set another value than the one asked for, the request was
  reported as failed but the capped value stayed.
- **NVIDIA: an unconfirmed trial no longer stays because one driver call failed.** The way back is tried again and ends at stock when the previous
  settings cannot be put back. A reset to stock no longer writes the old offsets back when it cannot be verified.
- The GPU curve guard also resets the VRAM offset, and ends a running trial together with the VRAM lock and power limit it had set.
- **Scenes: a sleeping NVIDIA GPU no longer holds back thermal control and rules**, and starting a game does not wake it for its curve.
- **Scenes: the way back after a game is kept** until the earlier scene is really in place. A failed return used to lose it.
- **Firmware: a WMI limit that changed meanwhile is no longer overwritten.** The request names the value it was chosen against, and the helper writes
  nothing if the firmware holds another one.
- **Firmware: Apply All no longer stops halfway without saying so.** The WMI limits are checked in full before the kernel limits are written. If
  their write still fails, the page says what was applied and offers to put the kernel limits back.
- Firmware, CPU overclocking: the values that were sent count as saved, not what the boxes hold when the write ends. The strip is locked while it is
  written, counts as a running operation, and is read again by Rescan and whenever the page opens.
- Firmware: Default is only offered where the firmware reports a default (on the graphics limits it could set 5 W); a WMI limit that could not be
  read shows "Unavailable" instead of an old number; a read-only 0 is shown as 0; after a WMI write the value read back is compared with the one asked for.
- Firmware: remembered ranges are dropped after a BIOS update; the inspector says when a limit is not writable or Centurion is locked; the power
  budget shows the rounded value that is sent; nothing of a device that is gone stays on the page.
- **Curve Optimizer no longer sends other offsets than the fields show or were typed.** "CCD0 Only" and back to "All CCDs" keeps what was entered for
  the other CCD. "Refresh live CO" unticks Disable on a core whose offset it shows; the next apply used to send 0 there.
- **Saving a Ryzen profile asks when a disabled core makes all-core and per-core different**, and no longer saves a profile that has nothing to apply.
- Offsets edited while an apply is still running are marked as not being the active curve.
- Curve Shaper can be taken out of the selection while the SMU does not offer it, so the PBO targets can still be tested.
- SMU telemetry shows old values with the PM table version they were read with, and names the version of the failed read separately.
- **Fans: the Auto boxes follow.** After fixed speeds were handed back to Auto, the boxes under the fans stayed unticked. A typed 0 now asks for
  Auto and says why: the firmware has no value that stops a fan. Unticking Auto shows the
  fan's range and what 0 means; a speed outside the range is answered with it.
- **A fixed fan speed no longer outlives the session.** At logout, shutdown or a signal that ends Centurion, the fans go back to Auto, because
  nothing watches the temperature any more. The exit waits at most 5 seconds for the firmware. Fans at maximum stay as they are, and Quit still asks.
- **The fan guard keeps the firmware's lower temperature targets while Home is hidden.** 15 seconds after Home was left it only stepped in at 90 °C.
- A charge limit or an EC Full Speed that cannot be read is unknown on Home instead of 50 % or the last state, and the fan drawing empties when the
  speed cannot be read. A fan speed changed elsewhere replaces one that was typed but not sent.
- iGPU mode and Panel Over Drive are read again when Home is shown and after sleep. The iGPU mode is locked while it changes, and an NVIDIA GPU
  that does not come back after Default is reported, with Retry.
- **Earlier calibrations get their weight back.** Runs that counted 20 % because the brightness changed on AC, or half because the power budget
  was full, count in full again when they are read; nothing has to be measured again and the file stays as it is. The report says how many. Autotune
  may propose other values than before, and its first run afterwards takes longer.
- **Autotune no longer adds effects up beyond what a score can show.** Memory, storage and power scores end at a limit; two settings that
  both reach it were predicted at almost twice the limit. Predictions of memory use are far closer to the measurements, and Autotune may propose
  other values than before. No new calibration is needed; the first Autotune run afterwards takes longer.
- A confirmation at the end of a calibration in a noisy session is no longer called a surprise because of the noise alone.
- A calibration run is no longer thrown away because several small disturbances came together.
- **A calibration is no longer split by automatic sleep.** It blocks it while it measures; on AC the screen may still go off. If the machine sleeps
  all the same, only the run in progress is measured again.
- **An interrupted calibration can go on.** After a stop, a pulled charger or a crash, the Calibration window shows the time that was left and offers
  Resume, with the same choices, or Discard. Nothing starts by itself.
- **A crash or power cut during a calibration costs at most six runs.** The first part of each phase was saved only at its end.
- **A device that went away no longer leaves scene and preset switches incomplete.** After an unplugged disk, an unmounted file system, a reloaded
  driver, or a change back to another disk scheduler or CPU governor, every later switch was reported as partial until the next start.
- **Lighting: taking keys away from one gauge leaves the others alone.** On Resource Reactive, a drag that removed keys also removed those of every
  other gauge it passed, and saved it. Removing a gauge also no longer moves the selection to another one.
- **Lighting: the last brightness choice counts.** Lights off from the tray right after a move of the slider was undone by the slider.
- **Lighting: another live effect keeps the brightness.** It went back to full and the saved level was lost. Off, and Resource Reactive, which has no
  brightness slider, still start at full.
- Lighting: after a switch of the profile whose effects could not be read, the old profile's effects no longer stand under the new number, and the
  read is tried again.
- Lighting: a colour chosen while editing was locked, and a merge confirmed after the profile had changed, are no longer used. A key group that could
  not be saved is no longer reported as saved.
- 4-zone keyboards: Quit asks before it discards changes that were not applied, and waits for a write under way.
- With systemd, the boot guard can write the copy of the settings that only root can read, so Optimize shows them right after the start.
- A preset that leaves out a setting because its drive is another one now says that it is only partly in place.

### Packages
- The source archive never contains the `.git` folder. It got in at random.
- **The boot guard now runs before the login screen** on systemd and OpenRC, so scenes start only after the last boot has been checked for a crash.
- **Optional tools are named in the Arch, Fedora and Debian/Ubuntu packages** (network lookups, System tools, backups, screen settings), as on Gentoo.
- Every package carries the same user documents and the licences of the heading fonts; Arch no longer installs the developers' working notes.
- The services' "Documentation" link opened a file no package installs. It leads to the README on GitHub.

### Development
- Gentoo: `USE=ryzen-smu` needs the driver from [arabcian/ryzen_smu](https://github.com/arabcian/ryzen_smu) now (0.4.2_p20261218 or newer). The 0.1.5
  of the Gentoo repository was accepted before, which is too old for Centurion.
- `scripts/ci-local.sh --base main` runs the checks on `main` (0.9.1) instead of `experimental`, also together with `--prs`.
- CI runs the tests of the GPU stress tool once instead of twice. Pull requests that touch the packaging build the Arch and Debian 13 packages; all
  six are built every week, for a version tag and on request.

## [2026.12.2] - 2026-12-28

### Start, exit and hardware report
- **A laptop that is not in the model list gets its tray icon at once.** The question whether to report the model held up the start: until it was
  answered there was no tray icon, and a logout or `kill` in that time was lost, so Centurion had to be killed. It no longer waits for the answer.
- **`centurion-collect`** makes the hardware report of `lpm-collect.sh` from an installed Centurion, without a copy of the repository.
- System Information keeps "Related tools" beside its title at 1280 px, and Daily Traffic Charts has a Close key when there is no traffic record.

### NVIDIA page: editing the V/F curve
- **A click on a selected point no longer moves it.** One pixel of trembling could shift it by up to 169 MHz. A dragged point now moves exactly as far
  as the mouse and stops at the offset limit; raised points can be dragged further up.
- **Dragging the whole curve** against a limit and back gives the same curve again, is one undo step instead of one for each pixel, and is not thrown
  off by the wheel or a key. The curve stays in the frame. Esc takes a drag back.
- **Reset Graph also resets the core cap, memory offset and VRAM lock boxes.** A flatten's cap stayed there, and the next Apply sent it.
- **What the graph shows is what Apply sends**, also when a drag is cut off by a lock, a page change or a new read.
- **Zoom and selection stay** after Read Curve and Apply on the same card, and the live view no longer resets the zoom.
- **Undo survives** a failed or unrelated operation (PowerMizer, locks), and a typed number is one step.
- A profile, cap or lock that was just written no longer counts as an unsaved edit, and a scene's change during another operation is read afterwards.
- The selected point's values are whole at every width; Load shows "—" when the driver hangs; the live mark leaves no pieces of an old box behind.

### NVIDIA and Firmware pages: crashes in a small window are fixed
- **Centurion no longer crashes when the window is made about 1050 px wide on the NVIDIA page.** The three cards under the graph asked for less room
  beside each other than under each other, so they turned back and forth without end until the program ran out of stack. At which width, and whether
  at all, depended on font, compact rows and scale. A card now asks for one width in both arrangements.
- **The Firmware page had a second crash of this kind**, at about 980 px: its scroll bar came and went without end, because the page is taller beside
  the bar's place than next to the bar. A scroll bar that flickers like this now stays, on every page and in every dialog, until the window gets
  another size.
- The panel change of PR 109 (minimum widths on Scenes, Lighting and the Curve Optimizer search) is taken back.

### Dialogs, tables and the classic interface in small windows
- **Dialogs** no longer shrink until their text and keys are cut, and none opens larger than the screen. Windows that ask for a name show a long one.
  Their keys stand in the middle, the confirming one first.
- **Boxes in lists and tables** have an edge when they are not ticked; they were black on black.
- **Tables** use the whole width and show their column names whole (Sources & Conflicts, Live / Boot / Preset Diff, Wi-Fi Channel View, V/F and CO histories).
- **Health report pages:** "Jump to section…" is back in the compact view. CO Search Presets scrolls in a low window instead of pressing its fields together.
- **Tray:** a fan's menu offers about ten speeds instead of fifty and fits a small screen. Overview still takes any speed.
- **V/F graph:** the measured values no longer cover the title and the numbers of the axes.
- **Classic interface:** the smallest window is 900x600 as in the new one. The lock key stands beside the tabs and no longer over them. NVIDIA Curve,
  Optimizations, Lighting, Backups and the Health reports break their rows into lines or scroll where they were cut before.

### Interface: small windows and even rows
- **Overview no longer rebuilds its profile keys for ever** at window widths of about 880 to 1000 px. A changing status text no longer moves the cards
  either: both notes stand beside the tabs now. Fan keys, camera switch, firmware levels and the two processor cards line up.
- **Health keys no longer shrink to a line** below about 1180 px, and tool pages with a scroll bar can no longer end in an endless layout pass.
- **Firmware: a limit that reads 0 is not a change** until you change it. Before, *Apply All* counted it.
- **Optimize, Backups, Boot, Curve Optimizer tests and Lighting** keep their keys, columns and names whole in narrow windows. A cut name is in full in the tooltip.
- **The new look's smallest window is 900 × 600** (was 620 × 420); the classic look keeps its size.
- **NVIDIA page:** the readout above the graph is translated. A curve read again with fewer points during a drag no longer reaches past its end.

### Crash record
- **If Centurion crashes, the chain of calls is kept** in `~/.local/state/centurion/crash.txt` with the window size and the open page; the next start
  renames it to `crash-last.txt`. It stays on the computer. It led to the cause of the crash on the NVIDIA page.

### Top bar: the page mark slides
- The mark of the current page **slides to the chosen page** (0.22 s) and its name opens from the picture; before, both jumped. Quick clicks turn it
  on its way, and pages open as fast as before. The focus frame on a page key is now for the keyboard only.

### Calibration: schedulers, SMT, the clock driver's mode and NVIDIA interrupts
- **Every installed sched_ext scheduler is measured**, with the modes that start it differently, and so are SMT off and the other modes of the clock
  driver. Each gets runs of its own, at most 15 % of the time. Results are in the report; autotune does not choose any of them for you.
- **NVIDIA interrupts** have a new short benchmark: how long a program waits for the card beyond the work itself (0.3 s per run, on AC).
- **The real-time limit** (`sched_rt_runtime_us`) is only compared with no limit, on kernel 6.12 or newer.
- **Everything comes back, also after a kill.** What SMT or a driver mode resets (governor, limits, EPP, sleep states, interrupts) is recorded before
  the switch. If the calibration is killed, a guard process restores right away; before, that took `--restore` by hand.
- **Not measured:** the NPU's power mode. Centurion has no benchmark that loads an NPU.
- None of this has run on real hardware yet.

### Calibration: eight more settings
- **NVMe interrupts** (all drives, and each drive on its own) are measured in the storage phase, **PARANOID_AVG** with the other scheduler bits, and the
  **floor under a power limit** in the load phase on CPUs that have it. No new benchmark.
- **Realtek and Intel Wi-Fi sleep** (rtw88, rtw89, U-APSD): `centurion-calibrate --wifi-probe --only KEY`, only with such an adapter. Wi-Fi reconnects
  about eight times during it. Not tried on such hardware yet.
- **Still set by hand:** HRTICK_DL, extra huge pages on demand, smaller huge page records and the hardware error check. Nothing a benchmark runs feels them.

### NVIDIA page: one reset button
- **Reset All replaces Reset Curve and Reset All.** It puts everything back to stock without a question first: curve, core cap, VRAM offset and lock,
  power limit and PowerMizer. The old Reset Curve left the VRAM offset on the card. The tray's *GPU Curve* menu does the same.

### GPU trial: the rollback also works after a sleep
- **A trial that ran out while the laptop slept is taken back after waking up.** The card was read once, right at the resume, did not read back as the
  trial had left it, and the trial's settings stayed. It is now read again for up to 15 seconds. A change made by another program is still never
  overwritten, and the journal now names the value that differed.

### NVIDIA page no longer jumps while it measures
- **Live readings no longer move the page.** At some window widths a load reading one pixel wider folded the tiles from one row into two and back,
  and the V/F graph jumped with them. The tiles now keep room for the longest load reading; the other pages with such tiles fold at most once per visit.

### Undervolt planner: a clean core test counts again
- **A full Mix of 5 minutes or more is accepted as evidence.** The planner wanted more GPU time from the Step load than its pauses leave room for,
  so on an RTX 5080 Laptop every clean test was called weak. Results already in the history are judged anew.

### Autotune acts on smaller gains
- **A change has to win by 0.016 instead of 0.03** (estimates) **or 0.02** (measured settings). Expect a few more changes than before. In simulation this gave
  2.4 % more real gain, and 2 of 198 changes were wrong ones. How the calibration chooses its runs stays as it was.

### Calibration: settings without an effect are left out
- **A setting the data show to have no effect is no longer measured**, so later sessions are shorter or cover more. It takes at least 3 sessions per
  value and an interval inside the margin for every goal; too little data is not "no effect". Autotune's rules and the stored measurements stay.
- **`centurion-calibrate --parked`** lists them with the reason and the data, `--park KEY` leaves one out by hand and `--unpark KEY` measures it
  again. One taken back is only left out again after 3 new sessions.
- **Calibration → Left out** shows the same list with the reason, the data and the largest effect seen. *Measure again* brings the selected settings
  back from the next calibration on. What is excluded for safety is not on it.

### Calibration: when khugepaged makes huge pages
- **Three more settings are measured:** how many empty, shared or swapped pages the kernel accepts when it turns small pages into a huge one in the
  background. Each run takes about 0.1 s longer, and only when one of them is being measured. The result weighs memory used against memory speed.
- **Not measured:** khugepaged's pace, its defragmentation switch, and KSM. The first shows only over minutes, the second only when memory is badly
  fragmented, and KSM has nothing to merge unless a program such as a virtual machine asks for it.
- `max_ptes_shared` moved to the Optimize page, because autotune can set it now.

### Calibration: RCU waits and small files
- **Two short benchmarks for 13 more settings.** One times how long the kernel waits for RCU (five settings, about 0.4 s per run), the other lists many
  files with a cold cache and writes small ones (three ext4 and five F2FS settings, about 0.2 s per storage run). They run only when one of these
  settings is being measured, and measurements you already have keep their full weight.
- **File system settings are measured only where the test files are** (`--dir`), and never on another volume. The two settings that belong to a
  numbered F2FS volume appear in the report, but autotune does not choose them.
- The F2FS part has not been tried on a real F2FS disk yet.

### Calibration: 40 more settings, measured by the existing benchmarks
- **On this kind of laptop:** a clock cap per die, the sleep limit of CCD1, which CPUs do kernel work and take interrupts, long kernel jobs, shared
  memory pages from 16 KB to 1 MB, two accounting switches, four scheduler switches, and for disks the limits per disk, the NVMe scatter list and the
  writeback threads. At most two values each. Autotune follows the results.
- **Gaming stays as it was** for clock caps, kernel work and interrupts: a game keeps the V-Cache die to itself, whatever was measured.
- **On other hardware:** Intel performance limits, uncore clock, EPP per core type, UMWAIT and C1 demotion, the ondemand and conservative governors,
  and the yield type of Project C kernels. None of these has been tried on real hardware.
- **Five rows moved to the Optimize page** from the kernel tuning page, because autotune can set them now: four scheduler switches and the yield type.

### Calibration: which die comes first on X3D processors
- **`cpu.x3d_mode` is measured** (V-Cache die or higher-clocked die first), on the quiet machine only. Autotune follows the result and keeps its rule
  where nothing was measured or no difference was seen. Not measured on a real X3D laptop yet.
- **Gaming always keeps the V-Cache die first**, whatever was measured.
- **Turbo of the higher-clocked die is measured** (on or off). Until now the Desktop goal turned it off without a measurement. Gaming and power saving
  ignore the result, and the turbo row for both dies is no longer measured on these processors.

### Profile lists are empty while no profile is loaded
- **CPU, Intel, AMD GPU and Optimize showed the first saved profile** as if it were loaded, also right after a restart. The field is now empty until a
  profile is loaded or applied, and empty again after a reset. NVIDIA Curve already did this.
- **Ryzen: the list follows the offsets read from the processor.** It names the saved profile they belong to, or none. A profile with advanced
  settings is only named after it was loaded here, because the read says nothing about those.
- **AMD GPU: saving under a name that exists asks first.** It replaced the old profile without a word.

### Plain graphics
- The painting can be switched to plain: the same pages and controls, drawn without light, gradients, glass or
  animation, with the plain palettes and the older icons. It is off here. `CENTURION_GRAPHICS=plain` turns it on,
  which is how the two can be compared on one computer.

### Calibration: the frequency floor is measured again
- **`cpu.min_freq` gave no result** and the session could end with "restore incomplete; stop measurements" although every setting was back. The kernel
  sets a new frequency limit a moment after the write returns; the calibration read it back at once and saw the old value. It now reads again for up to
  one second. A value that has not arrived by then is still an error, and the message says what was set and what was read.
- **A restore that succeeded on the second try** is reported as such, not as incomplete.

### Home (Experimental look): three equal cards with five power profiles
- Where the machine offers five profiles, the profile card was wider than the processor and graphics cards in a narrow window. It now gets a row of
  its own as soon as three equal cards no longer fit.

### Optimize: what a setting does to the weights, as six bars
- **"Effect on the weights"** in the panel at the right: latency, throughput, power, memory, stability and storage. The bars follow the editor at once,
  before Apply, also for settings the calibration and Autotune never touch. Right is better; for power that means less of it.
- **Solid is measured on this computer, hatched is an estimate.** An estimate is marked "≈" and never stands beside a measurement on the same bar. A value
  nobody has described says "unknown" and has no bar.
- **One line says what it comes to** under the weights of the chosen goal, your own ones included. Load share, heat share and the CPU→GPU budget are
  named below it: they decide how measurements count and are no effect of a setting.
- **Several waiting changes** are shown together. Their estimates are not added up: each bar names the setting with the strongest effect in either direction.

### Safe mode from the terminal gives the fans back
- **`centurion-safe-mode` hands a fixed fan speed back to the embedded controller.** The window's own safe mode did this already; the terminal
  command left the fixed speed in place. Not tried on a real Legion yet.

### NVIDIA Curve: core tests count again, and one profile is one row in the history
- **Test results reach the profile marks and the undervolt planner** when no VRAM lock was written since boot. That state was taken for unknown and
  the result left out. A lock write that failed is still unknown. Results recorded before this change without a lock record still do not count:
  test the curve again.
- **A profile no longer gets a new row in Curve stability each time it is applied.** The clocks read back were part of its fingerprint, and they move
  with the temperature. Another offset, memory offset, power limit, lock or driver is still another row. Rows written before stay as they are.
- The curve journal keeps the values of a curve with all its points read back, up to 16 KiB instead of 8.

### Development: shorter CI, and the same checks on your own computer
- CI ran twice for every commit of an open pull request, and once more when a branch and `experimental` got the same commit. It now runs for pull
  requests and for pushes to `main` and `experimental`. The GUI job builds and tests on all cores and reuses compiled files between runs.
- **`scripts/ci-local.sh`** runs the CI checks without root. With `--prs 71 72` it merges those pull requests and tests them once, together.

### Fine settings, and what each is expected to do
- **223 more kernel settings** for all supported hardware: TCP and connection tracking, disk schedulers, ext4, XFS, btrfs and F2FS, software RAID and
  encryption, NVMe, network shares, memory, Intel and AMD graphics, USB, virtual machines. A setting whose file this computer lacks is not shown.
  189 are on Optimize under All. 34 that change neither speed nor power, or belong to a switch there, are on the Network, Storage and Kernel tuning pages.
- **"If you change it":** each of them says what raising, lowering or switching it off is expected to do to latency, throughput, power, memory,
  stability and storage. These are estimates from the kernel's source, not measurements. Press one to put the value in the draft.
- **Autotune lists settings to try by hand** that fit the goal's weights. It never writes them and the calibration does not measure them.
- Early memory reclaim (DAMON) shows its value again: only root can read that file, so it is now read through root's copy.

### NVIDIA Curve (Experimental look): the page no longer jumps while the live V/F is on
- The live reading under the graph grew longer when the card idled on points that share one clock. The row then folded into two and pushed the graph
  up. The readings now use the room beside the keys and never change the layout. Where the room is short they end in "…", with all of it in the tooltip.

### Optimize: interrupts on the CCD you choose, and every NVMe drive by itself
- **The CCD choice for interrupts shows what it did.** It moved the interrupts that can be moved, but the row kept reading "mixed", stayed in the
  waiting list and reported refused targets: it counted in those the kernel places itself, above all the queues of NVMe drives. These are left out
  now. The panel says how many can be moved and how many the kernel keeps. On kernels that do not mark them they are learned from the first refusal.
- **One row per NVMe drive** under "Mixed · one by one": interrupts, PCIe link sleep and the temperature alarm. Link sleep has a row for the network
  adapters too, and these rows can also switch it off for that device alone. The panel names the drive behind "NVMe 1".
- Moving an NVMe drive's interrupts changes little: only its control interrupt can be moved, the queues follow the core that asked for the data.

### Optimize and Autotune: more kernel settings
- **EPP has steps in between:** 64, 96 and 160 where the driver takes numbers (amd-pstate since 7.1, intel_pstate with HWP EPP). On CPUs with two
  CCDs the calibration now measures EPP, and Autotune can use the result. This needs a new calibration.
- **New settings:** 64 KB pages for shared memory, the F2FS checkpoint interval, the F2FS metadata writeback (kernel 7.4+), and the two RCU switches.
- **MediaTek Wi-Fi sleep** (mt76) moved from System tools to Optimize. Autotune keeps the adapter awake for gaming and lets it sleep to save power.
  The wireless power-management switch keeps both sleep settings from being turned on.
- **Autotune no longer turns NEXT_BUDDY on by rule.** The kernel switched it off again in January 2026; only a measurement turns it on now.
- **Workqueue scope** knows `cache_shard`, the kernel default since 7.1. Autotune replaced it with `cache` and called that the default.
- Expedited RCU left on by a tool is switched off. Set on the kernel command line it is kept and only noted.
- To save power Autotune lets F2FS write less often. After a crash up to about two minutes of work that no program synced can be lost.

### Calibration: what it no longer tries, and the lowest clock
- **Strict memory overcommit is never tried any more.** The calibration set `vm.overcommit_memory` to 2 on its own, which can stop games, browsers
  and Wine from starting while memory is free. Eight more settings no benchmark can judge are out too, so a session has more time for the rest.
  `--list` names each with its reason. What an older signature holds about them is no longer applied by Autotune.
- **The lowest CPU clock is measured:** the efficient floor against the hardware minimum, by idle power, frame time and power while gaming. Autotune
  follows the result where an effect is seen and keeps its rule otherwise.
- **NVMe sleep is judged by its wake-up too.** On battery the calibration now measures the NVMe sleep limit: the power it saves and how long the
  first read waits for the drive. It never lets a drive sleep deeper than it did at boot. Goals that weigh latency and storage can now pick a
  shallower sleep instead of none.
- **`centurion-calibrate --wifi-probe`** measures in about 3 minutes what Wi-Fi power save adds to the way to your gateway. Autotune uses it in
  place of its estimate. No network name or address is stored.

### Calibration: scheduler settings that only root can read
- The calibration plan, its data bars and Autotune know the values under `/sys/kernel/debug` again. Without root they were listed as "live value
  unreadable" and left out, among them the cache-aware scheduling epochs, the scheduler feature switches and the base slice.
- A setting this kernel does not have is now named as such, and Autotune no longer proposes one from debugfs that is not there.

### Optimize (Experimental look): "mixed", your own decision, and Autotune that remembers
- **"Mixed" is a choice.** Where every CCD, device or drive can have its own value, the setting for all of them offers **Mixed · one by one**: it
  writes nothing itself and frees the narrower settings. A preset that holds "mixed" or "stock (per driver)" is valid; the words are left out and the
  narrower values stay. A setting whose devices each had a value of their own offers **Stock · each its own**.
- **Approve without them:** a preset with values this computer refuses can be approved all the same. The refused values are left out and named.
- **Apply anyway:** when one refused setting would take a whole preset back, the report and the page offer to keep all the others. The rollback stays
  the default. A refused setting that never moved no longer blocks the next preset.
- **Undo last change** skips a trial that went back and what the guard took away: undoing those wrote the failed values again.
- **Autotune:** what you switched off stays off for its goal, also after another goal, another balance or a new search. A search can be cancelled. The
  page says when the weights, the power profile or the depth changed since the proposal. The weights stand first, with a plain explanation of each.
- Values set by hand are no longer saved as an older proposal of Autotune. The panel in History shows an entry of the list, not a hidden one.
- "Also at boot" no longer stored 0 for a number that read "mixed".

### GPU test: experimental core loads
- **Power** and **Droop-FMA** loads can be chosen for the core test, to compare how hard each one works the card. Mix stays the default. A pass
  of one load alone is not used as evidence by the Undervolt planner; a failure is.
- The test can run for 1 minute. The average power counts only while the load is running, without its first 5 seconds, and says when there were too
  few readings.
- A result is tied to a curve only when no other curve was applied during the test. A result file that cannot be read is no longer overwritten.

### Home: fans, GPU mode and firmware state
- **All fans to Auto counts as done only when the firmware reads back as Auto.** Until then Home shows it, fixed speeds stay blocked and
  **Retry Auto** asks again. The background check tries twice more, and never asks for a password.
- The fan guard now needs the processor temperature and, while the NVIDIA GPU is awake, the GPU temperature as well. It also reacts to a firmware
  temperature target below 90 °C. A Full Speed that is on stays on when the guard steps in.
- Closing Centurion with a fixed fan speed below the maximum asks to return the fans to Auto first. If the firmware never confirms it, **Exit
  anyway** closes the application.
- What cannot be read is shown as unknown instead of Auto, off, a maximum of 6000 RPM or a guessed GPU mode.
- The power profile on screen is the one read back after a switch. "Limiting now" gave a diagnosis the readings do not allow; the line now says
  which measured values are near their firmware target.
- The Cooling page's fan test does not start when the earlier fan targets cannot be read, and sets fixed speeds again only after Auto is confirmed.

### Screen effects
- **27 screen effects, each a picture of its own.** Many looked alike before: washed-out copies of the picture. Now each has its own shapes,
  colours and movement: a fire, a church window, velvet curtains, a fogged window, a radar scope, a plasma ball, a thermal camera and more.
  Dark parts stay dark, so the colours are pure, and all but Screen color sync go on moving while the picture stands still.
- New: Color river, Motion comet, Paint splash, Rising bubbles, Flip mosaic, Radar sweep, Prism, Heat camera, Water tank, Plasma ball,
  Fireflies, Color vortex, **Falling blocks** and **Koi pond**.
- **Pop art, Screen bars and Screen shockwave** also move with the beat of the playing sound (without a playback monitor they follow the
  picture alone).
- **Neon contour** is the new name of Ink contour. A saved effect keeps running.
- Fixed: a frame held back by the limit of three whole-keyboard flashes a second came out brighter than it was drawn.

### Build
- `tools/legion_session.py` records a hardware acceptance session: GPU offsets before and after, and how a GPU trial ends when Centurion or its
  helper is killed. It writes no hardware setting.
- No more "loop not unrolled" warnings from `ld.lld` in a build with PGO and LTO.

### CO Search
- **CO Search Presets**, a new tab of Curve Stability (AMD): put stress tests together into a preset of your own. Load, per core or all cores,
  minutes, idle ↔ load transitions, order and rounds are free, and the page shows how long the whole verification takes.
- **Verification** in CO Search picks the preset. It runs with the whole curve applied, at the end of a search and with Verify Profile…; the
  built-in check stays the default. A running search keeps its own copy, so editing the preset does not change it.
- **CO Verification**, a read-only scene for CO Search: the Performance power profile and the "CO validation" optimization preset. What was
  set before comes back after the search.
- The scene list also shows the scenes that cannot be used for a search, greyed out with the reason, instead of looking empty.
- **Apply to next tests** lines up with the All-core start row.

### Fixed
- **NVIDIA curve, trials:**
  - A trial whose result could not be recorded, or whose apply was killed halfway, ends at stock within a second. It stayed applied before.
  - A trial that ran out goes back before the next GPU write even when its timer is gone.
  - A stock reset that fails no longer cancels the trial's automatic way back.
- NVIDIA curve: a profile with a core cap applies again while the cap of the running curve is not known (another tool, a refused write).
  That curve goes to stock first, so it never runs under a higher cap than its own.
- **Optimize (Experimental look), four small gaps:**
  - Presets and Autotune no longer count a setting that another setting in the same preset decides over; the count is what gets written.
  - The note beside an Autotune proposal names the groups of settings with little data, and how many rules one more session could replace.
  - Presets: every scene that uses the preset has an **Open** link.
  - History also lists the comparisons of a preset with stock and what they found. A trial that ran out, one you took back and a step of the
    guard have a label each.
  - Switching a proposed change off no longer jumps to its page in Settings.
- **Autotune and Optimize (Experimental look), options the new page had left out are back:**
  - Autotune: **Explore…** after a fast search (other balances and close calls without a new run; your switches stay), **Use these weights** for
    another balance, **Close calls** (which decision a slightly different weight would change), the launch boost of the proposal, **Full report…**
    with evidence, confidence, scores and risks, and **Use for games** after saving a gaming proposal.
  - Settings: **Read the values again**, the list of the settings this kernel or hardware does not have, and **Leave it and hide the notice**
    for values another program changed.
  - Presets: what is written at boot can be stopped also when its preset is gone or has no page.
  - **A preset saved from Settings also holds the changed values of the System tools pages** (network, storage, kernel). Before, they were
    left out, and applying that preset put them back to stock.
- **A scene's GPU curve is applied again after a VRAM offset was typed in.** Some drivers set the offset in every performance state; Centurion
  took its own offset for another program's and refused every later profile and scene until Reset All.
- **A scene with the GPU curve on Reset** also takes back the VRAM offset, and **a scene chosen while a GPU trial apply runs** waits for the trial
  to end instead of dropping its curve. If you press Keep, your settings stay.
- **The gauges of the open NVIDIA page keep running while the graphics card is idle.** At 0 % load they moved only every ten seconds or more,
  hotspot and video memory temperature went to "—" and the PowerMizer box stayed grey until Read Curve. The page now lets the driver go when
  you leave it or minimize the window.
- **Read Curve no longer switches "Show live V/F" off**, and the PowerMizer box comes back right after a write.
- **Keep, pressed right after choosing a scene,** also holds when the trial ends before the scene's GPU curve is due. The scene replaced the kept
  settings before.
- **The NVIDIA page shows what a scene has set** while it is open, instead of the values typed in before. Unsaved edits stay.
- **Switching between two capped GPU curves:** the old curve no longer runs for a moment under the new, higher core cap.
- **`nvcurve snapshot restore`** brings back the core curve only. A snapshot taken under a VRAM offset could not be restored above +1000 MHz, and
  below that it could set the offset again.
- **NVIDIA V/F curve with a VRAM overclock:** Apply no longer fails with "post-NVML CT mismatch". Some drivers drop every core offset when
  the memory offset is set; the core curve is now written again and verified. An active VRAM offset is no longer cleared by the next Apply.
- **After a failed Apply** the previous curve comes back together with its core cap when that cap was last set or released in Centurion.
  Before, it always ended at stock.

### Curve Optimizer and Intel undervolt: second review
- **Curve Optimizer:** the page says when a fused-off core makes the core numbers unsafe to use (seen only from the slots the CPU answers for),
  a trial the helper had already ended no longer comes back as a countdown, a failed write whose result is unknown makes the page read the
  live values again, and saving a per-core profile asks when it would leave cores at 0 that an all-core offset covers now.
- **Intel, reset stays:** after Reset (page, tray) or the crash guard, the boot service no longer writes its own limits back within seconds and
  its voltages at the next plug change or resume. Store a boot profile again, or restart, to hand the CPU back to it.
- **Intel, resume without the service:** the values of a scene come back, not the boot profile.
- **Intel, locked by the BIOS:** a refused voltage write is reported as "nothing changed", not as an unknown state.
- **Intel page:** ticking PL1, PL2 or the TCC offset starts from the live value instead of a fixed one, a failed read keeps what is on the page,
  a profile from the tray waits for a running trial, and the ThrottleStop import says when it had to limit a value.
- **Simulated Intel CPUs** (`docs/qa/intel-uv-2026-12-26/run.sh`) run the real helper, service, search tool and page without the hardware.

### Changed
- **Home, Processor card (Experimental look):** the dial, the curve and the CCD temperatures are Ryzen red on an AMD processor; on Intel they
  stay blue. The red adapts to the theme. With it, the zone past the temperature limit is amber, and the disc lights up at the limit.
- **Curve Optimizer (Experimental look):** the activity log is three lines shorter and the core rows get that height. With the log closed the
  rows open a little further, so less of the page stays empty.

### Tray menu
- **Turn lights off / Turn lights on:** one entry at the top of Keyboard Lighting that says what it does now. It replaces the ticked "Lights off"
  under Built-in effects, which was also the only way to turn them on. It asks for administrator rights by itself where they are missing.
- **The lighting menu no longer stays grey after one failed answer from the keyboard.** Centurion reads the keyboard again by itself, the entry
  "Keyboard not read" tries again, and a refused change is shown as a notification.
- A choice shows at once, not only after the keyboard has confirmed it, also in Quick Settings.
- The menu closes when a question opens. On Wayland it could have covered the question and taken every click.
- **Fans:** "Auto" works while the window is closed; it was announced but not done, also in the emergency safe mode. Fixed speeds need the unlock PIN
  and are grey while it is locked, instead of announcing a change that was refused.
- **GPU Curve:** the menu tells how applying or resetting ended, and when a trial needs Keep. "Resetting" is no longer announced for the CPU while
  another change is running.
- The window stays maximized when it is opened from the tray, and a minimized one is offered as "Show window".

### GPU test
- **No pauses between pieces of work:** the next ones already wait on the GPU, and the VRAM test sends many blocks at once. The tool reports
  how busy the GPU was (`gpu_busy_pct`) and its longest piece of work.
- **Kernel errors count for the tested GPU only:** Intel GPU hangs now fail a test of an Intel GPU, and an error of a laptop's other GPU
  no longer fails the test, also when both are of the same make.
- **Slow or shared graphics memory:** the VRAM test starts small and grows with the measured speed, and leaves alone what is already in use.
- Work that does not finish in time is reported as such, not as proof that the curve is unstable. The result still counts as failed.
- **The core test tries more:** it now takes turns between steady work, work with results known in advance (an error that repeats the same way
  is found too), **sudden load changes** (bursts broken off by memory waits) and **pieces of work with pauses**. An unstable curve can
  freeze the machine: save your work first. `--load classic|exact|droop|step` runs one of them alone.
- **Every part of the core test runs at least once,** also in a test of a few seconds. Work that takes too long is made smaller at once, and the result
  says which part had the longest piece and when each found its first error.
- **Older core tests count as weaker:** the undervolt planner says when a curve passed only the test from before this and asks for a new one. A test
  that only ran out of time is no longer described as wrong results.
- One piece of core work takes at most 250 ms instead of 500 ms when it is set up, further from the drivers' time limits.

### Live keyboard effects
- **28 sound effects, no two alike.** Each one is a small world with its own shapes, movement and colours, and the beat drives each in its own way.
  New: Disco floor, Thunderstorm, Volcano, Northern lights, Lava lamp, Kaleidoscope, Laser show, Fireworks, Heartbeat, Drum kit, Ocean, Zigzag,
  Snake, Light tunnel, DNA helix, Glitch, Beat wipe and Sound wave. The ten older ones were redrawn. Several ideas come from KeyGlow.
- **Purer colours:** what a sound effect leaves dark stays dark, and no layer of sparks or backdrop lies over all of them any more.
- **Rotate colors** takes a sound effect through three sets of colours made for it, a new one every 14 seconds on a beat, instead of turning its colours round the wheel.
- **On the beat, not after it:** every new sample is heard, not only the last 21 ms before a frame, with an automatic gain for each of bass, mids
  and treble. Once the drum repeats, its next beats are drawn 0.17 s early, which is about the time the keyboard needs to show them.
- **Follows people who play, not only drum machines:** the sound effects keep up with a tempo that wanders, hits that come a little early or late and
  beats that are left out, and remember which steps of the last bars had a bass drum or a snare. On 41 recordings of drummers 70 % of the beats were lit
  within 70 ms of the sound, 21 % before. This was computed from the recordings, with the keyboard's delay taken as 0.17 s. In recordings of
  people talking no beat was made up.
- **Aksak rhythms:** 5/8, 7/8, 9/8 (2+2+2+3), 10/8 and 11/8 are lit on their long and short beats, wherever the long one stands. Tried only on
  generated drum patterns with uneven playing, not yet on recorded music.
- **Listening costs less:** about 0.1 % of one core instead of 0.12 %, and the same in silence. Until now the silence after music took up to 10 %.
- **Light strips in step with the keys:** sound effects draw the strips in a few blocks of one colour, so they reach the keyboard in the same frame.
- **Back to the effects before the rework of 22 December.** Screen effects look and move as they did before it. They had
  become slow and jerky on the 16AFR10H since. Gone with them: the fade from one effect to the next and the longer sound window of Chord garden.
- **Smoother:** frames now go to the keyboard at the pace it was measured to follow. In that test the 16AFR10H showed about 10 frames a second with
  keys and light strips moving and about 12 with the keys alone, instead of 6.6. Keys come first, busy light strips follow in turns.
  On keyboards with the 048D:C197 controller Centurion also tells it that the computer drives the lights, and gives them back at the end.
- **Kept:** Rain glass, separate **Rotate colors** choices for sound and screen effects, and at most three flashes of the whole keyboard in a second.

### Fixed
- **Resizing the window** no longer flickers: a page is arranged completely before its next frame is drawn, and the core rows on Curve Optimizer
  grow pixel by pixel instead of in jumps.
- **NVIDIA page:** closing it while a reading still runs can no longer crash.
- **EDID / VRR:** a sound EDID whose DisplayID section is filled up with zeros is no longer reported as damaged; its modes and
  refresh range are shown again.
- **EDID / VRR:** variable refresh, HDR and colour spaces are also read from DisplayID sections (Adaptive-Sync, and FreeSync and HDR blocks
  inside them), where laptop panels declare them.

## [2026.12.1] - 2026-12-25

### What's New and approvals
- **What's New** covers the last week and opens with what has to be done after the update: a box above the notes says what waits for
  approval right now, leads to the list and to a new PIN, and says when the boot presets are paused. The notes explain why approval
  matters, how it is done, and the other steps: a longer PIN, a restart for the boot services, an old copy of the polkit rules.
- **Approve presets…** in the list of what waits: shows every value of the waiting presets with what changed since the last approval, and
  approves the chosen ones at once without applying them. A preset whose values changed since its approval has to be ticked by hand.
- The list no longer opens by itself in front of What's New after an update.

### Themes (Experimental look)
- **No more bands** in the backdrop, the panels, the light behind the temperature dials and the fills under the curves: the slow gradients are
  worked out in 16 bits and dithered for each colour channel.
- **More contrast in every palette.** Panels are darker and show their colour by hue, not by brightness: text keeps at least four fifths of
  the contrast the palette gives it. Before, every dark palette was lit up to the same 4.5:1 limit.
- **The palette's own colour everywhere.** Pages and panels are lit in the accent. Green, amber and cyan stay with marks and values; as
  page light they gave every palette a greenish or yellowish cast. A yellow or lime accent does not light a cool page either: that is olive.
- **The 20 pastel themes are now futuristic ones**: Cyan Grid, Ion Blue, Ultraviolet, Hologram, Hot Magenta, Red Shift, Infrared, Solar Flare,
  Copper Core, Night City, Gold Circuit, Acid Lime, Matrix, Neon Mint, Aurora, Nebula, Arcade, Titanium, and two light ones, Polar Lab and White
  Reactor. A saved pastel theme opens as its successor.
- **The other 46 themes** keep their names and hues, with deeper surfaces, clearer text and stronger accents. Classic keeps all its palettes.

### Optimize (Experimental look)
- **A new Optimize page** with four views on one frame that never moves: *Settings*, *Autotune*, *Presets* and *History*. Every setting
  has a plain name, a sentence about what it does, its stock value, the live editor, and what the calibration measured for it on this
  computer (latency, throughput, power, memory; better or worse in words and arrows, no percentages).
- **Changes wait** until *Apply*: the key says how many there are, and the band shows where they lead before anything is written. The
  search also understands problems such as "stutter" or "battery".
- **Risky settings and Autotune proposals are tried for 20 seconds.** Without *Keep* the helper writes the old values back by itself, also
  when the window is gone.
- **Undo last change** and a **history** of every change, whoever made it (you, Autotune, a scene, game mode, boot, the guard).
- Autotune shows each proposed change with its reason, and whether it rests on a measurement or on a rule; single changes can be left out.
- Applying a preset makes the system exactly that preset: what it does not name goes back to stock.
- **One layout for the whole page:** search, tabs and the key at the right stand in one row; the list, the four effect columns and the panel at
  the right start and end at the same place in every view, also in *Game Launch*, *Boot Options*, *Calibration* and *Game measurements*. Long
  sentences in large letters are gone: the panel has one title size and one text size.
- *Game Launch* and *Boot Options* are lists like the settings, without tabs of their own. *Autotune* has a search.
- The tuning pages of System tools have the same rows and their own bar. The Classic look is unchanged.

### Calibration
- **A new calibration window:** leave everything to the automatic choice, or tick the groups to measure (processor, sleep and wake-ups,
  scheduler timing, core placement, BORE, memory, huge pages, storage, devices). Bars show which groups need data most, and one key picks them.
  Depth, situations, warm runs, disk writing, the final check and more can be set. *Now* and *At next boot* share the window.
- **The daily disk write limit is part of the plan.** A small limit (8 GiB, say) ended the whole calibration as failed once it was reached,
  and the rest of its time was lost. Storage now gets only the runs that still fit, with their final check, and the other groups get the
  remaining time; with nothing left for today, storage is left out. The window shows what was written today and remembers the limit.
- **Fixed:** *Calibrate now* did nothing visible while a preset was active. It now asks to return to the defaults first, starts, and can
  apply the preset again at the end. When a calibration ends early, a window says why.
- **Fans:** a calibration no longer sets the fans to full speed by itself. It is a choice in the window (`--fan-max`).
- Up to 12 sessions in one go, with the time left on the status line.
- **Fixed:** a calibration ended with "restore incomplete" after it had tried another disk scheduler together with `blk.async_depth`.
  Without a scheduler the kernel refuses that value and resets it, so nothing is left to put back. Restoring a preset had the same fault.
- **Fixed:** most `sched.feat_*` settings were left out ("journal alias or target identity changed"), because they share one file.
- No longer measured: `blk.async_depth`, `blk.io_timeout_ms`, `blk.discard_max_bytes` and `blk.write_cache` (the last one risks data at a
  power cut). Values that the kernel never accepts are no longer tried.
- `centurion-calibrate`: new `--groups` and `--list --json --need`; `--phase` takes several names.

### GPU Curve and Undervolt planner
- **The Undervolt planner starts from a goal:** *Full speed*, *Balanced* or *Cool and quiet*, or a clock of your own. Above that clock the
  curve either stops, or boosts on with its stock voltages.
- **It remembers what your tests showed.** A new column says which voltages passed or failed the GPU core test, took the machine down, or
  collected GPU errors in use. Curves are compared point by point, so a pass also counts for every curve that asks for less.
- **It names the next step:** the next voltage to try, the one between a pass and a failure, or the limit it found and a voltage with some
  room above it. *Choose it* picks that row.
- Estimates against full stock speed, and the clock to expect when the power limit holds the GPU back (from your own test).
- **GPU test…** on the page opens the core test, and tested profiles say *test passed* or *test failed* in the list. *Save As…* proposes a name for a planned
  curve, such as "2400 MHz 895 mV".
- **GPU test:** each result keeps the average clock, power and temperature under load (NVIDIA). When the machine goes down during a test,
  the next start of Centurion says so and stores it as a failure.
- Classic keeps its page; only the planner window is new there.

### Diagnostics, Live measurements
- Several measurements can run at the same time, and they keep running while another page is open or the window is minimized. The list
  says which ones run.
- **Fixed:** closing the window left the interval switch on. Closing now names the running measurements and asks; going on stops them all.

### Fixed
- **Changing the scene during the CPU stress test** no longer reports "a game is running". The test holds its "CO validation" preset as a game
  session; a scene picked by hand now takes its place and gets its own Optimizations preset at once. The test goes on and says so.
- **Brightness readback failed after a scene that switches HDR off.** KWin writes its own stored brightness some frames after HDR has gone, over the
  scene's value. A scene that changes the display now watches the backlight until its value stays. A brightness that is not confirmed also no longer
  cancels the scene's GPU curve or triggers the power profile's recovery.
- The program builds with clang again.
- **Incident notebook:** incidents you noted or marked reviewed stay listed after the saved kernel log is cleared or rotated away.
  Notes saved earlier whose log line is already gone are listed too, when they carry a text or a status.
- **Curve Stability:** the test cards no longer touch the tabs above them.
- **Latency and wakeups:** the kernel's background work is a second view of the wake-up card, so opening it no longer
  stretches the page.
- **Fan guard:** it returns the fans to Auto while the window is locked as well, and also when no temperature can be read any more.

### Security
- **Wine guard and app block list:** stricter with ports that several programs share, with senders that are gone already and under heavy load.
- **Configuration backups:** an archive with a file header that cannot be read is refused.

### Changed
- **Gentoo:** with `USE=lto` or `USE=pgo` the ebuild builds with clang and lld (ThinLTO) instead of GCC, which needed far more
  time and memory. Without both flags it uses your own compiler as before.
- **EDID / VRR:** the technical details stand under Modes & Timing instead of on a tab of their own.

## [2026.12.0] - 2026-12-23

### Security
- The PIN unlock belongs to the window alone: programs that Centurion starts can no longer make use of it.
- The udev rules editor reads a rule the way udev does before it accepts it, and refuses anything that is not a plain rule.

### Less work in the background
- Hidden in the tray, the app wakes up far less often: lighting readings, the health sampler, the Curve Optimizer alert and the USB-C power
  history now run on demand or on events.
- A minimized window on Wayland stops reading its page; on the NVIDIA page the graphics card can sleep again.
- While a game started through `centurion-gamemode` runs, it no longer polls ten times a second, and the boot guard wakes up less often.
- **Fixed:** with a fixed fan speed set and the window hidden, the fan guard watched only the CPU temperature. It watches the GPU again.

### Centurion Experimental: its own package and version
- The experimental branch is packaged as **centurion-experimental** (Gentoo and Arch: live from this branch; Fedora: spec) and counts by
  date: year.month.build. The packages used to build the main branch.
- It installs the same files, helpers and polkit actions as `centurion`: one package replaces the other. Settings, Scenes and presets stay.
- The window, the menu entry and `--version` say *Centurion Experimental*.
- Arch and Fedora build with libpipewire and LayerShellQt. Gentoo: `USE=screencast` for libpipewire, `USE=kde` also covers LayerShellQt.

### New interface (Experimental)
- A centred navigation bar at the top and symmetric cards on every page. Classic is unchanged.
- **Optimizations keeps still:** Preset and Autotune, groups with tabs and groups without them share one layout, so nothing moves when you
  switch. Game Launch, Boot Options and Calibration have their tabs in the same row, and the panel at the right explains the open page.
- **Calibration is readable:** five tabs instead of nine. Each opens with a chart that says better or worse, how sure that is and whether the
  model can be trusted; the tables and records are one key away.
- **Overview and Health** fit a 1844×852 window without scrolling.
- **Ryzen Curve Optimizer:** the live readings keep their place on all four tabs and replace the tiles of SMU Telemetry.
- **Ryzen Curve Optimizer grows evenly:** in a large window the space goes to the core rows only up to a limit; the reading tiles and the
  activity log grow along with them.
- **Boot history reads like a story:** a calendar of your sessions, a list with signs and lengths, and for every boot what happened, which
  curves it ran and its last ten minutes as charts. The former text is one key away.
- **Live measurements say what they mean:** one sentence with a verdict, six readings and cards with charts for all seven measurements. One
  press takes both samples a rate needs, and the interval follows Home refresh. The raw readings are still there.
- **Refresh intervals** in Preferences on Home, 0.5 to 10 s in steps of 0.1 s: one for Home and the other sensor pages, one for the
  processor page and one for the graphics pages. Without a choice each page keeps its former interval. Alerts, history and Scenes do not follow it.
- The dGPU page reads the state of the graphics card every second instead of every two.
- **Fixed:** the NVIDIA curve named a point twice, in two boxes over each other. One box now says it all.
- **Fixed:** turning the all-core Curve Optimizer dial past one end no longer jumps to the other end.
- **Fixed:** *Apply N settings* on Optimizations counts exactly the settings that Apply writes, those on the System tools pages included.
- **Fixed:** texts above the bar of a page (Kernel Log and other Health pages) were cut when they grew to more lines.
- **Fixed:** at about 1280 pixels the readings on Overview ran over their dials, notes in Game Launch were cut, and rows of controls in Misc
  and Backups were cut or needed sideways scrolling.
- **Fixed:** the fan card on Overview changed its width, and moved its buttons, when a fan's speed grew by a digit.
- **Health pages share one layout:** filters, chart, table, notes and a bar with the buttons, each at the same height on every tab of a page.
  Wi-Fi is the last tab of Network Protection and shows its readings in tables. System Tools reports follow the same layout.
- **CO Search** has the new layout: search, controls and conditions in three cards, the actions in a bar at the bottom.
- **Tray:** Quick Settings and the right-click menu have the new look and follow the theme. On Plasma the menu opens beside the icon as a card
  with pages instead of submenus (on Wayland with LayerShellQt). Other desktops draw the menu themselves and show the new icons.
  The card starts at the icon and opens to the right, or moves left where the screen ends. It stays open after a choice and shows the new
  state; a click beside it or on the icon closes it, and so does an entry that opens a window. Every entry has an icon: each live lighting
  effect, built-in Optimizations preset and Autotune preset has its own.
- **Menus in the window** have round corners without a square behind them, and submenus an arrow that points sideways.
- **Application icon** drawn anew: the same helmet in profile, with a layered crest, shaded metal and a raised frame. The tray shows the helmet
  without the frame, larger and simpler, readable on light and dark panels. In the window and the tray it follows the theme's accent. The menu
  entry is one file for both interfaces and changes for Classic too; inside, Classic keeps its icon.
- **Scene and power mode icons** are drawn anew: line pictures on tiles lit in their colour, on the theme's ground. The eight tones of
  scenes are new; a scene keeps its tone, or its own exact colour. Classic keeps the Gruvbox pictures.
- **Fixed:** tabs were cut and got scroll arrows although there was room (Optimizations: Memory, Scheduler, Storage, Devices).
- **Fixed:** Calibration on Optimizations made the whole page scroll and cut its column names.
- **Fan curve editor** has the new look and more to work with: the ready-made curves and your own saved ones in one row (*My curves* also
  copies a curve as text and pastes one), *Quieter* / *Cooler* move the whole curve, undo and redo, *Revert*, arrow keys, and the
  temperature the CPU has now on the chart. It says when a curve was not applied before it closes, and offers the way to the Custom
  profile when the curve would not take effect.
- **Backups:** both tabs have the same lines at the same height, a list at the right and a note under it. Nothing moves when the tab changes.
- **Misc → PCIe:** *Links and Power* is three tabs, *Links*, *Power State* and *Ports*, each with one table. One reading fills all three.
- **Misc → NVMe Thermal** has the tabs *Charts*, *Readings* and *Watched Runs*. The charts are drawn anew and show the drive's temperature limit.
- **Misc → Power Limit Drift** has the tabs *Summary*, *Limits*, *Timeline* and *Readings*. Copy and Save still take the whole report.
- **Diagnostics is compact:** Guided checks and This boot have one low board of keys at the same height, with the report right under it. A
  symptom's report no longer replaces the symptoms.
- **Every window** (PIN, Memory timings, Typography, Palette Contrast Audit, Monitoring, messages, …) stands on the ground of its page, with
  even buttons. The PIN is typed into four boxes and accepted at the fourth digit; a new one is repeated in the same window.
- **Memory timings:** the editor names every value that will be written, marks what differs, and *Reset changes* takes it back.
- **Monitoring** opens with the temperatures of the last hour instead of an empty chart, and shows the lowest, mean and highest reading.
- **Lighting:** the keyboard keeps one place, size and look on Profile editor, Live effects and Resource Reactive, between panels of equal
  width. All three share one drawing that repaints only the keys that changed; drawing a whole frame takes about a seventh of the time.
  Indicator cards are no longer cut at the right. A lit key group belongs to the chosen indicator as a whole.
- **Lighting, Animate:** Rain, Ripple and Type lighting move too (the last two with made-up typing), and every pulse of Colour pulse has one
  colour and goes dark in between. Messages such as *Profile 2 active* appear inside the keyboard's box and no longer push the page.
- **Scenes, app and game rules:** a rule can use **every saved scene**, with everything it sets, not only plain power profiles. When the app
  closes, the scene that was active before comes back. The new window has one card per rule: pick a running app by name and icon, see at once
  which rule matches, and read what would keep a rule from acting or what stays after it. Rules have their own switch.
  **Changed:** a rule now also starts from a scene you applied by hand on AC, and returns to that one instead of the AC scene.
- **Scenes, Scene options** is a new window whose five tabs share one grid. *Layers* is one ordered list beside a table of what comes out and
  from which scene; *Devices* lists the modes the screen offers; *Actions* warns about programs that are not found and about shell signs;
  *Adaptive* says whether it has any effect on the scene, with the temperatures of now and of the last hour. Classic keeps its windows.
- **Fixed:** the open Scenes page kept one processor thread fully busy: its two field panels laid themselves out again without end.
- **Scenes:** *Last Apply* names rejected and unconfirmed options on one small key; it opens a window with the full reasons.
- **Scenes:** *Last Apply* has its ring at the top in the middle, the results below it and the rejected options at the bottom edge. The panels
  on both sides share one width of labels, fields and keys and one height of rows.
- Calibration > Verification > Preset tests stands on one grid: equal columns, names over their cells, the record and its drawing side by side.
- SMU Telemetry and Raw PM Table: the heading, messages and Groups are in one box that stands still.
- Fan Curve: the measurement after Apply has its own box, so the chart no longer moves while it runs.
- **Health:** Diagnostics has its check and *Run* in the middle of one row, Curve Stability shows its list and the chosen curve in two equal
  cards and marks the curves in effect, and the charts of Misc fill the page while a test runs. Charts have round numbers at their axes.
- Turkish: the Firmware notice for profiles other than Custom, Game Launch, the kernel log state, battery use and several tooltips.

### Health Center: easier to find things
- **New page System Information** (Health → Start): model, BIOS, Secure Boot, kernel, desktop, processor, memory, graphics, displays, drives and
  their free space, network and battery on one page, with live temperatures, fan speed and CPU power. It has a search, *Copy All* for support
  requests (network addresses are left out), and a *Details* button on each card to the page that has more. It never wakes the dGPU.
- **System Tools:** every tool can be opened with one click from the closed categories; the last tools used stand above them.
- **Navigation:** Advanced starts folded, and the groups you fold stay so. *Events & Alerts* shows how many events wait for a review. In the
  search, Enter opens the best match, Down moves into the list, and a search without a result says so.
- *Mark reviewed* on Overview can be taken back with *Undo review*. A symptom check has a way back to all symptoms.
- **Fixed:** at every start the app announced errors since boot that were already marked reviewed.
- **Fixed:** reviewed battery, drive and sleep findings came back every day. They now come back when the reading has got worse.
- **Fixed:** This Boot's Evidence showed "watch" for findings that need attention, and "Nothing to review" when nothing could be read.
- **Fixed:** the live audio measurement read the first pass of `pw-top`, which has no numbers yet.

### Autotune
- The model of the calibration misses fewer real effects: it no longer shrinks a few large effects like the many that are nil, no longer
  takes "little data" for "certainly no effect", and one disturbed run no longer inflates the noise of all others. On simulated machines
  only; not tried on a real Legion. Existing calibrations are kept; their models are fitted again once.

## [0.9.1] - 2026-12-23

### Everything that waits for approval in one list
- **Waiting for approval…** (What's New and Optimizations) lists the presets that were never approved, changed since, or that this
  version checks differently; the startup preset when its own copy is out of date or differs from the approved preset; scenes with steps
  that are not approved, by step; and advanced Ryzen settings not yet tested in the scene's power mode. Each row says why it waits and
  what uses it. Built-in presets nobody edited or uses are left out.
- After an update the list opens by itself only when something waits. One approved copy that cannot be read no longer keeps it from
  opening; it is a row of the list.
- `tune-profile-helper` `scene_approvals` (read-only, through pkexec) answers which exact scene requests the caller has approved.
  `tune-helper` `preset_check` also reports the startup copy (`boot`).
- **What's New** opens with why approval matters and how it is done. The second, older news window is gone.

### Less memory while waiting in the tray
- Started in the tray, Centurion styles its window only when the window is first opened. Until then it uses about half the private
  memory. Quick Settings can be opened from the tray without giving this up.
- The Turkish texts are read in place instead of being unpacked into memory (2.5 MiB).
- Health records are read into a buffer of the file's size, not of the 16 MiB limit.
- The application icon is kept once instead of once per requested size.
- **Fixed:** Quick Settings opened a small window for a moment at start-up, its logo.

### Health → Advanced: Testing is now Misc, with presets
- **Misc** is the new name of the Testing tools.
- **PCIe** is split into four tabs: Links and Power, A/B Comparison, Drive Latency and Experiment Journal.
- **Edit settings** names the hardware first in *Setting or device*, for example "Samsung SSD 990 PRO (nvme0) · ASPM L1 · 0000:00:02.1 →
  0000:02:00.0". *Connected hardware* lists every function behind the chosen address; for a port or bridge, what is connected to it. The
  PCIe power table has the same names. They come from sysfs and `pci.ids`; no device is woken.
- **Presets** saves the settings that were kept as a named preset, applies it by hand or loads it at every startup. Choosing the startup
  preset needs the administrator password. It runs after the Optimizations preset, and the boot guard pauses both. A setting is written
  only to the hardware it was saved for, also when that has a new address. *Restore all original values* undoes a preset too.
- **Removed: NVIDIA Options.** NVIDIA → Driver options already sets driver parameters and shows running and saved values. The four options of
  the old page that were missing from its reviewed list are there now. Marked sleep trials, GPU error rates per driver option and the
  comparison with a saved baseline are gone. An option saved on the old page stays in Centurion's modprobe file and is changed there.
- PCI device names start with the vendor's short name: "AMD …" instead of "Advanced …".

### Home: larger processor readings, icons on the power profiles
- The readings beside the processor and graphics dials (CPU power, CCD0 / CCD1, the NVIDIA GPU's state) are in larger type.
- The power profiles show the drawn icons of the tray menu and the notifications instead of coloured dots.
- In a narrow window the name of the active power profile is no longer cut.

### Fixed: findings of the 2026-12-23 review
- **Scenes:** a captured read-only firmware value (`gpu_mode`, `dgpu_enable`, `dgpu_didvid`) no longer makes a scene partial, so its
  GPU curve is applied. In `centurion-gamemode`, a limit this machine lacks or an NVIDIA GPU that is off makes the scene partial, as
  in the window, instead of failed.
- **Calibration report:** opened through the verification history, it also loads the model, effects, coverage and baseline tabs.
- **Frame-time recording:** a HUD nobody asked for also stays hidden when `MANGOHUD_CONFIG` is set.
- **Intel undervolt search:** a recovery cut off by a reboot names the way out, `centurion-intel-uv uvsearch clear`.
- **cTGP limit:** placeholder identifiers of a GPU the driver has not started are never stored with the cached limit.

### Scenes: keyboard settings without unlocking lighting
- A scene's stored keyboard settings (Spectrum profile / brightness, 4-zone effect) no longer fail with "Unlock keyboard
  lighting before making changes" when the Lighting page's administrator rights are off. Like other scene values they
  are written once approved (a manual apply from the unlocked window), also by automatic applies and game mode; after
  this update apply each such scene once by hand. Editing on the Lighting page still needs its unlock.

### Lighting: the keyboard as it is
- **Key legends** follow the layout the desktop really uses. On Wayland the compositor is asked for its keymap; before, only KDE's
  settings and X11 were, and a Turkish keyboard could be drawn with US keys. Then come the country the keyboard reports, KDE,
  `xorg.conf.d`, `vconsole.conf`, Debian's and OpenRC's files. A keyboard with the extra key beside the left Shift is not a US one:
  if the desktop types US on it, the next layout or the region decides.
- *Key legends* beside the lid logo switch chooses the layout by hand; *Detect layout again* also looks for the language again.
- **The drawing** on all three pages has the key positions of the Legion Pro 7: straight edges, the L-shaped Enter, the arrows as a
  T in their own row, the numpad in line with Home … PgDn, light strips as wide as the keys. Fn and Copilot have their names.
- **Resource Reactive:** the 18 lights of the rear strip and the 6 of the front one can be chosen one by one, by click or drag, for
  different indicators. A strip chosen in an older version becomes all of its lights. Which lamps the controller reports belong to
  which light is computed from their positions and has not been checked on the hardware.
- **Resource Reactive:** *Fill from the middle to both sides* (Colours and fill…) fills every key row and strip symmetrically.

### Scene pictures and notifications that show them
- **Scenes:** the list is a grid of pictures with the names below. Sixteen drawn icons in the Gruvbox colours replace the emoji
  tiles; scenes keep the icon and colour they had, and other saved colours are drawn in the nearest tone
  unless *Scene options… → Card → Use exactly this color* is on (picking or typing a colour turns it on). What a scene sets is in its
  tooltip; the AC, battery and lock marks are badges. *Scene options* shows the icons and eight colours to pick from.
- **Notifications:** a scene switch carries the scene's picture, with a badge when it was applied in part or failed, and
  "Applying…" is replaced by the result instead of staying beside it.
- **New:** a notification for each power mode change, Fn+Q included, with the mode's picture. Quiet when a scene, a CO search or
  a calibration made the change; *Health → Notifications… → Power mode changes* turns it off.
- The tray's *Scene* and *Power Profile* menus and the scene overlay use the same pictures.

### Firmware page (Experimental)
- One row per limit instead of a tall, mostly empty card: picture, name, slider, difference from the default, value and keys
  stand in the same columns down the page. Names are tinted by panel (processor accent, graphics purple), not white.
- The default value is marked on the slider where it lies. *Apply* lights up only on a row with an unsent change.
- A scale over each panel shows the sustained, slow and fast CPU limits, and the graphics power with its boost, together.
- New pictures for every limit. Rows grow with the window; in a narrow one the slider moves to a line of its own.
- The range figures of the graphics power slider follow the range the helper reports.

### Health Center: runtime dependencies and icons
- **Feature support** also lists what Centurion uses at run time (Qt, polkit, kernel modules, libraries, command-line tools), in
  groups *Required*, *Recommended* and *Optional*: whether each is installed, where it was found and what needs it. Parts for
  hardware the computer does not have read *Not needed here*. Only files are read: nothing is started and a sleeping GPU stays asleep.
- **Experimental:** every page of the Health Center opens with its icon, its name and what it answers, with *Related tools* on the
  same line. The page list, tabs, buttons, drop-downs, event, boot, sleep and backup rows, report findings and the tool catalog
  have small icons, a colour for each part of the computer; states have an icon beside the word. They follow the theme.
- **Experimental:** *This boot* shows the 13 components it covers before the first scan; each of them starts it.

### Level columns and coloured titles (Experimental)
- **Home → Device:** the three columns end on one line on every machine. The switches stand one, two or three across,
  whichever comes closest to the height of the columns beside them, and the remaining space is shared between the rows.
- **Titles** of pages, cards and groups use the theme's accent colour on dark themes. Light themes keep the text colour.
  More cards have a small picture before their title, and cards on dark themes carry a faint accent on their upper edge.
- **Processor**, **Power Profile** and **Graphics** on Home have their titles on one line.
- **CPU Curve and GPU Curve:** the activity logs keep a fixed height. The one on CPU Curve is slightly lower than it was;
  spare height goes to the telemetry traces.

### Warnings at start and exit
- **Desktop portal:** with Qt 6.12 every start printed *Failed to register with host portal*, because Centurion and Qt both
  registered the app. Qt now does it first.
- **Exit:** the camera switch and EC sensor helpers get up to a second to end before the app does; every exit printed
  *QProcess: Destroyed while process is still running* for them.
- **Exit during the preset approval check:** the answer could reach the Optimizations page after it was deleted and crash the
  app. The check no longer belongs to the window; one that is still running then ends without an answer.

### Optimizations tooltips
- **Beside the *About This Setting* panel** the tooltip of a setting's name and editor no longer repeats the panel. It lists the
  value each preset gives the setting, marks the live one and shows the allowed range. Where the panel is not shown (Classic,
  a narrow window, the System tools pages) the tooltip still explains the setting.
- The live value's tooltip no longer repeats the *Saved for boot* and *State* columns.

### Compact curve pages and an undervolt planner (Experimental)
Classic keeps its layout; it shares the planner and the shorter button row under the Curve Shaper and PBO pages.
- **CPU Curve:** the per-core table keeps its height in every window and only grows sideways. Spare height goes to the telemetry
  tiles with their traces and to the activity log, which is open from the start and can be closed.
- **Curve Shaper / PBO:** the tables keep a fixed, compact height. *CPU capabilities and factory limits* is always open below them,
  is read with the page (once; *Read live* reads it again) and takes the rest of the window. *Read ACPI AOD ranges* opens and
  closes above it. The notes and buttons under it fit into one row and a line of text.
- **GPU Curve:** *Undervolt planner…* replaces *Curve tools*. *Undervolt target* and *Smart flatten* raised one point and left
  the ones below it at stock, so a power-limited GPU gained nothing; smoothing and the profile overlay did not help tuning. The
  planner lists, for a clock you choose, every lower voltage the GPU's own curve could hold it at, with the offset and the
  estimated core power, moves the curve below that point by the same offset and writes a draft only. The activity log is open
  from the start here too.
- **Fixed:** the apply buttons on the CPU Curve page could get narrower than their text; the Turkish *Tüm çekirdeklere uygula* was cut off.
- The page's symbol stands before its title in the top bar. Cards, tabs and telemetry tiles of the curve pages have small icons.

### Intel undervolt: address check and fixes
Every register it writes was compared again with other open-source Intel tools. The table and what is still open:
`docs/INTEL_UNDERVOLT_DENETIM_DEVIR_2026-12-23_TR.md`. None of this has run on an Intel CPU yet.
- **Names.** Voltage planes 3 and 4 are now called *iGPU Unslice* and *System Agent*; they were *System Agent* and *Analog I/O*.
  Saved profiles still write the same planes.
- **IccMax** for the cache and the iGPU is no longer raised above stock unless they share the core's rail. The lowest value
  is 5 A; a saved profile with less is refused. A CPU of unknown class can go back to its stock IccMax after lowering it.
- **TCC offset** locked by the firmware is shown as locked and not written.
- **Reset** and a change of power source also restore cTDP, C1E, PL4, the turbo ratios, PP0, the Speed Shift range and EPP, the
  uncore range, the package C-state limit, the MCHBAR power-limit copy and an "unlimited" IccMax. "0 mV" keeps a positive offset the
  BIOS had set instead of removing it.
- The daemon no longer writes registers that already hold the wanted value, and it and the GUI no longer write at the same time.
- **Temperature alarm:** checked every 2 seconds whatever the re-apply interval, not lifted for a moment by the re-apply, ends at
  the limits of the current power source, and gives the limits back when the daemon stops.
- `uvsearch` starts on Arrow Lake, where one plane does not exist.
- AC and battery profiles with different package C-state limits can be switched; going back up was refused and undid the
  whole profile.
- An MCHBAR copy that keeps a lower power limit is shown as a warning, with the limit that rules, instead of as a success.
- `centurion-intel-uv probe-fabric` also reads the VR topology and the IccMax of each VR address. It writes nothing.
- The hints, status lines, titles and choices of the Intel tab are translated to Turkish. Names a saved profile or the kernel
  uses (EPP values, `switch`, `package`) stay as they are.
- **Secure Boot / kernel lockdown:** PL1/PL2 and the TCC offset are written through the kernel's own drivers when it blocks MSR
  writes. Voltages and the other registers still need MSR writes.
- The Intel tab and `centurion-intel-uv read` show the power limit in force and whether the MSR or the MCHBAR copy sets it.
- **Stock and current values…** in the Intel tab lists every setting beside the value the firmware had set.
- `uvsearch` adds 60 s of light load and idle to every step (`--idle S`, 0 = none), and `--plane gpu` searches the iGPU. A new
  search no longer discards the record of an unverified return to the last good offset.
- The MCHBAR power-limit copy is known on more 8th to 11th generation host bridges.
- The live monitor keeps the per-CPU registers open between samples.

### Less work while idle and at start
No setting, reading or picture changes.
- **Home** repaints a temperature dial only when its picture changes. With steady temperatures the open window took a tenth of
  the instructions it needed before.
- The temperature, fan and power readings check that a sensor is still the same one without resolving its whole path each time.
- The previews of the 66 colour themes are drawn when the list is first used, not at every start.
- **Scenes** opens for the first time in about three quarters of the time (Experimental).
- Health reports compile their search patterns once, and the check after a fix goes through the saved errors once instead of
  once per fix.
- Fixed: a health report and the window asking for a PCI device's name at the same moment could crash Centurion.

### Scenes: the panels keep their size
- A Custom scene no longer moves or resizes the panels. *Firmware limits* is one line with the CPU and GPU power limits; a
  click opens all stored values. The note on what Custom allows for the CPU curve is behind an **i** beside the row's name.

### Tables, tabs and depth (Experimental)
Classic keeps its layout. The request and its acceptance criteria: `docs/UI_TALEP_PROMPTU_2026-12-22_TR.md`.
- Command output is shown as tables: *System Tools*, *Feature support*, *Lookup*, and the connection, IP and firewall
  details. Each command has its own tab, *Raw Output* keeps the text, and a cell, rows or a whole table can be copied.
  Hidden serial numbers stay hidden there too. *Kernel Log* and *Console* stay as text.
- Long pages are split into tabs: the *Optimize* groups, *Game Launch*, *Boot Options*, *Network Tuning*, *Kernel Tuning*,
  *Curve Stability*, *Battery Use* and *Sleep & Wake*. A search or a link opens the tab its setting is on.
- **Optimize** explains the setting under the pointer in a panel beside the list, not in cut-off text after its name.
- **CPU Curve** has one page for Curve Shaper and PBO/DPTC. Where the processor refuses Curve Shaper, its grid stays,
  greyed out, over the reason. Bars show each core's clock and power and where a limit stands in its trial range, and the
  telemetry tiles draw the last two minutes.
- **Curve Stability** draws a recorded curve and lists its values. The tooltip with the raw JSON is gone. The CPU, GPU and
  memory tests stand side by side on one page over one table of results; opening it does not wake a sleeping NVIDIA GPU.
- **Firmware** limits stand on raised cards with thicker sliders.
- Buttons, tabs and cards have a lit upper edge and a shaded lower one.
- **System Overview** cards have an icon and are as tall as their content; the two lists below them mirror each other. **Scenes** fills its page. On **Home**, switching between *Device*
  and *Hardware & Firmware* no longer resizes the cards above.
- Fixed: a filter in *Optimize* left the "Verify storage target" buttons of hidden rows on screen.

### Pages that use their space (Experimental)
Classic keeps its layout. No setting, shortcut or page was removed, and nothing is read more often than before.
- **Home** opens with three equal cards: Processor and Graphics, each with a temperature dial, its limit and peak and the last
  ten minutes, and the power profiles between them. Fans, storage, memory and battery follow as large tiles. The device card
  has titled columns, and each fan a bar of its speed.
- **CPU Curve** and **GPU Curve** show their readings as one row of tiles, with a bar where the firmware states a limit. The
  core rows fill the page and draw each core's clock and power. The GPU tools stand in three titled groups.
- **Health** cards show their figure and every recorded value without a click. *Recent Events* and *What Was Checked* stand
  below them.
- **Scenes** splits the editor into two columns; *Automatic Switching*, with its app and game
  rules, and *Last Apply* are visible side by side.
- **Firmware** puts processor and graphics limits side by side.
- All of these fold into fewer columns in a narrow window.
- Fixed: the battery status on Home and some *Optimize* labels stayed English in the Turkish interface.

### Interface polish and themes (Experimental)
Plan and measurements: `docs/UI_POLISH_PLAN_2026-12-22_TR.md`.
- One hairline and one flat fill for buttons, fields and tabs instead of a dark lower edge that looked cut off. The current
  page has a rounded key with an accent bar and an accent icon. Live readings are larger, slider knobs are round, and the
  active power profile is lit in its own colour.
- Accent colour of your own, on top of any theme: eight presets or a free choice, adjusted until it is readable. Three new
  themes: Praetorian, Carbon and Porcelain. The gallery shows every theme as a small window.
- Fixed: rail, lock, brand and tray icons kept the old theme's colours after a live theme change; arrows and check marks
  were hard to see on light themes; *Rosé Pine* was misspelt; the *Effects* panel on Lighting could open cut off; the CPU
  Curve and Scenes pages did not line up with the others; *Health & conflicts* showed an underscore.
- A Home refresh runs about 35 % fewer instructions: a new reading no longer measures the whole page again. The scene status
  timer stops while Home is not on screen.

### Autotune
- A calibrated knob whose boot value differs from the one the calibration started from is weighed again, against the boot
  value. It was left out of the joint pass, and its measured effects were ignored. Boot values that were never measured are
  named in the notes.
- Measured changes need a smaller gain (joint pass: margin 0.02 instead of 0.03, modesty 0.05 instead of 0.10), so presets
  hold more of the calibrated knobs. Chosen and checked on simulated machines, not on hardware: compare a new preset with
  `centurion-calibrate --verify`.
- Interpolated doses are no longer offered for a knob that is part of an unsafe combination.
- The predicted gain is worked out from the final plan. It counted settings this machine lacks or that a safety check had
  taken back, and left out THP and dirty writeback.
- Confidence is kept per objective and phase: noisy data of an objective without weight no longer holds back a measured one.
  A poorly measured THP value is blended with the rule instead of replacing it.
- A measured value counts as measured also for settings that have a rule, and the reason names the measurement and the
  stability cost separately. Past boots keep the reference they ran with.
- *Save As* keeps a preset's goal and weights, so the question before applying a risky preset is no longer skipped and
  *Verify* judges it by its own goal. Without a recorded goal it asks.
- Verification skips a setting it must not touch only when it would really change it. An approval holds for the goal and
  weights it was measured with. The result names the phases that ran and the settings it says nothing about.
- The report separates proposed settings from those that differ from the boot value, from the live value, and from what the
  editor filled in, and an effect that was measured and is too small from one that was never measured. It also lists what the
  joint search dropped and why.
- A boot snapshot taken after TLP or Centurion says so, with the reason. TLP's udev rule can run before any service.
- Two goals tuned at the same time no longer overwrite each other's record.
- A/B game launches can record their frame times with MangoHud (*Game Launch*, off by default). *Measured Game Sessions*
  compares both sides per game, with a 95% interval. Not tried with a real game yet.

### Calibration
- Stray runs keep their low weight in the model. Before, the second pass gave it back and the noise was overestimated.
  Models are refitted once after the update.
- Why a run counts less (busy machine, display, power limit …) is kept and shown.
- Weak or old runs no longer count as full coverage: the first session on a new kernel measures every value there again.
- The accuracy in another session is shown per phase and objective, with a note where a phase should be measured again.
- Simulated in equal time, `CENTURION_FAST_SCAN` costs 9–20 % of the true gain on realistic machines, `CENTURION_LOCAL_SENSITIVITY` never screens
  anything and `CENTURION_HEAT_BLOCK_AB` changes nothing the model does not already correct. All stay off.
- *Calibrate now* can also plan runs for your own Autotune weights (`--own-weights`).
- Opt-in `CENTURION_LOCAL_SENSITIVITY` screens a bounded number of optional idle/load experiment candidates against an already picked local neighbour, only with identified, tight per-objective contrasts and matching context evidence. Keep target-derived probes, coverage, defaults and safety/confirmation gates; validation pending.
- Opt-in `CENTURION_HEAT_BLOCK_AB` now alternates mixed thermal blocks across initial and sequential designs, skipping single-state blocks when advancing the orientation. Report observed order, elapsed-time and measured temperature balance; add prespecified synthetic order-bias acceptance. Default routing and thermal gates are unchanged.
- Reject under-sampled or strongly serially dependent latency tails instead of treating them as measured objectives. Preserve medians and other available metrics; keep existing probe duration caps.
- Opt-in `CENTURION_FAST_SCAN` now uses full idle probes for decision-uncertainty candidates, while keeping periodic full coverage, reference and confirmation probes. The default full-measurement path is unchanged. Quality and hardware acceptance are pending.
- The saved calibration file keeps the benchmark protocol of single-knob measurements; it was dropped on every save.

### Scenes page (SC-01 … SC-34)
Findings: `docs/SCENES_HATA_DENETIMI_2026-12-22_TR.md`. Tested with a simulated helper, not on hardware.
- A scene applied by `centurion-gamemode` includes what it inherits from its parent and layers. Steps only the window can
  run (AMD trial, live effect, *before* / *after* commands) are reported and make the result partial. A GPU curve that is
  dropped is reported too.
- A failing *On exit*, *After success* or similar command no longer undoes the scene or cancels its GPU curve; a failing
  *before* command still does. A command whose condition is not met counts as not needed. Commands of a scene picked by
  hand run during a game. A skipped AMD step no longer cancels the NVIDIA curve.
- Waiting for another scene writer is shown. After the 30 s limit the page says the scene was not applied, and CO Search
  gets its answer instead of staying busy. A pick dropped because a game started is reported.
- Thermal control and the workload rule continue after a game and after a restart of the window. Waking from sleep keeps
  the profile of an active rule. *Return* skips deleted scenes.
- A scene can replace an inherited display mode with a refresh rate (and the reverse). Choosing a profile other than
  Custom ends the inheritance of firmware limits and the fan table.
- With the NVIDIA GPU off, CPU limits written over WMI are still applied. **CPU and GPU limits are now two root requests:
  a scene with both needs one manual Apply before automatic switching can use them again.**
- The question about extreme Curve Optimizer offsets comes before the scene starts. A lighting failure no longer turns
  off the later check of the power profile. A late live-effect failure stays in the Execution Log.
- 59.94 and 60 Hz are told apart. A missing scene keeps its place in automatic switching ("missing"). A scene deleted
  outside the app while it has unsaved edits is reported on the page, and Save restores it. *Scene options* stays open
  when the options cannot be stored. A discarded capture says so. A new scene does not inherit the lock of a deleted one.
- The workload rule is off, with the reason, where no GPU reports its load. The preview lists read-only firmware values
  and recovery steps. The rules window can clear its AC scene and ignores empty rows.
- Import skips names the page would not list, and asks before it turns automatic switching on (default: off).
- Remaining page texts are translated.
- Thermal control also continues after a game when the scene is partial only because it has steps the window alone can run.
  It stays off when a step failed.
- *Optimizations → Game Launch* says which options of the chosen game scene are not applied at game start.
- Scene previews, step names, results and the import windows are translated, as are the remaining Tray and Firmware
  Attributes texts. Step names in saved logs stay English.
- A refresh rate that is not offered now keeps its decimals (59.94 Hz). The preview calls read-only firmware values
  read-only; it counted them as missing.

### Live effects
Details: `docs/LIGHTING_KALAN_ISLER_DEVIR_2026-12-22_TR.md`. Checked with simulated input on the real 319-lamp layout, not on
a keyboard.
- Effects span the keys and continue on the rear and front light strips. Every sound effect was reworked; the
  handbook describes them. New screen effect: **Rain glass**. The rework of the other nine screen effects was taken back:
  they look as they did before.
- The beat is tracked on a grid from 86 to 176 beats per minute, so a loud bass line or a missing kick no longer stops the
  effects that follow it.
- Switching effects fades for 0.3 s. A flash of the whole keyboard rises over several frames, at most three times a second.
- **Rotate colors** is kept separately for sound effects (on) and screen effects (off). A choice saved earlier stays for both.
- Resource Reactive: *Smooth* rises in 0.4 s and falls in 1.2 s. A gauge over the end of its range breathes slowly.
  The rear and the front light strip can each show an indicator.
- The keyboard drawing shows distant light strips beside the keys. Arrow keys and Space choose keys; Ctrl+arrow keys pan.

### Lighting page (LT-01 … LT-19)
Findings and checks: `docs/LIGHTING_DENETIM_DEVIR_2026-12-22_TR.md`. Tested with stand-in helpers, not on a keyboard.
- Profile editor: a colour picked while the profile changed underneath is dropped instead of written to the wrong effect
  (or past its end). Clicking *Lid logo* quickly ends on the last choice. *Paint selection* takes only the painted keys out
  of an all-lights effect. The animated preview runs in the direction the effect has.
- Live effects start again after sleep, or when the playback monitor drops out (at most three tries). A screen capture
  that ends is not restarted: it looks the same as the user ending the share. *Off* clears an old message and works while
  screen capture support is being checked.
- Chord garden tells neighbouring notes apart, short hits between two frames are no longer missed, beats are found over
  a bass line, Scene curtain reaches its colours, and Screen edge glow no longer flickers between two balanced colours.
- *Rotate colors* leaves bright whites white; before, a white picture was tinted.
- The live keyboard drawing shows the light strips and the legends of the active keyboard layout, also on a keyboard that
  reports no key codes. Resource Reactive keeps the lamps chosen there, and reads no sensors while the window is minimized.
- Dragging fast over the keys skips none, every effect tile says what it does, 4-zone lighting reports when its settings
  could not be saved, and the remaining texts of both pages are translated.

### Ryzen Curve page (RC-01 … RC-15)
Findings and checks: `docs/RYZEN_CURVE_DENETIM_DEVIR_2026-12-22_TR.md`. Tested against a simulated SMU, not on hardware.
- Saving asks which offsets to keep when the all-core value differs from the per-core ones; a profile no longer stores a
  curve other than the one it was tried with. A write carries the profile's name only if it is the write that profile applies.
- The fields follow the processor after an apply, a reset or a reverted trial. A loaded profile and unsaved edits are kept,
  with a note that the active curve may differ; returning to the tab no longer overwrites unsaved edits.
- Texts say what happens to slots that are not sent (disabled, empty, *CCD0 only*): their offset returns to 0.
- *Apply Per-Core* is off while a CCD is parked, and the per-core table is monitoring-only on Strix Point, Krackan and
  Strix Halo; the reason is shown.
- A scene that brings a parked CCD back applies its Optimizations preset before the Ryzen curve, so the per-core curve
  is no longer refused. Every other scene, also one that parks a CCD, keeps the curve first. Same rule in the preview and
  in `centurion-gamemode`.
- A CCD with missing or offline cores shows "–" for MHz, V, W and CPPC instead of another core's values.
- A telemetry recording can be stopped while the page is locked. A refused *Keep* leaves the trial buttons in place.
  Rollback conflicts are logged. Out-of-range offsets are not saved. A deleted profile's name is no longer attached to
  later writes. Readings of a stopped stream are cleared. Locked core tables scroll. Remaining texts are translated.

### Ryzen Curve sub-pages (RC-16 … RC-24)
Curve Shaper / iGPU, PBO / DPTC, SMU Telemetry, Raw PM Table and CO Search. Not tested on hardware.
- *Reset* during a Curve Shaper / PBO trial no longer leaves both pages and the curve buttons locked until restart.
- CO Search: *Repeat confirmation* can no longer be checked mid-search without its stock measurement, which ended the
  search at its verification. Time estimates include the own test and each core's Start. *Start search* works again after
  a failed reset. *Verify a profile* says that Curve Shaper, iGPU and PBO / DPTC settings are not applied or copied.
  A session export without a file extension uses the chosen file type.
- Raw PM Table: the index column follows a theme change. Turkish: the *Start* column header and the clipped *Apply*
  buttons.

### Ideas from ZenSMU
Read from ZenSMU 0.13.15 (MIT, see `NOTICE`). None of it has been tried on hardware yet. Memory timings stay read-only.
- Memory dialog: command rate, gear-down mode, power-down, refresh mode, tRFCsb, tREFI and tRFCsb in ns, and the BIOS's
  voltages, termination and drive strength (AOD). The order of tMRD and tMOD now
  follows ZenSMU; our own readings (equal values) cannot confirm it.
- Machine checks name the memory controller, Data Fabric or SMU when the record's IPID does. CO Search then stops instead
  of blaming a core.
- `cpu_uncap` reads the clock limit back. When amd-pstate stays stuck it goes through guided and back to active, and
  restores boost, governor, EPP and the minimum clock; a limit set by the firmware is reported, not fought.
- Health → power limits: *What Can Change These Limits* lists the firmware's clock limit, amd_pmf, nvidia-powerd and
  running power tools.
- The drift detector also watches the SMU limits of the active scene's CPU profile. It only warns.
- CO Search: *Own test* runs your own stress command (never as root) at the end of every verification round; the
  repeated confirmation shows how long it has been error-free. A search interrupted in that mode can be resumed again:
  its journal was refused as inconsistent, and the crashed offset was not kept.
- CPU test: *FFT in RAM*, larger than the L3 cache (`centurion-cpustress --load fftram`).
- CPU test: ZenSMU's six stress workloads (transient, mixed, integer, floating point, cache, memory), checked against
  a reference from two other cores instead of a second run on the same core. The loads of CO Search can be chosen here
  too: CO cycle, core switching and power limit. Every load says what it does on hover.
- Optimizations → Devices: NPU power mode, with firmware, clocks, power and load on hover. Only where `amdxdna` runs.
- Memory dialog, checked against ZenStates-Core: tRFC1 and tRFC2 come from the chip select in use, not always the first;
  tSTAG is read in full and tPHYWRD no longer includes a neighbouring field; refresh mode knows *Mixed* and *Per-bank only*
  and leaves reserved values out. Power-down says only on or off, because the sources disagree on its two kinds.
- Memory dialog and BIOS timing editor: a running tWrWrSd above 15 is no longer cut to its low 4 bits, which also lowered
  its safe minimum.
- BIOS timing editor: a stored value outside the editable range is shown as it is and only written when you change it.
  Before, it was pulled to the limit and written along with any other edit.

### Intel Undervolt
- A trial revert that fails (cancelled password prompt, failed reset) counts down and tries again until the offsets are
  reset or kept, as in the NVIDIA tab.

### NVIDIA Curve Optimizer
- A trial revert that fails (cancelled password prompt, failed reset) counts down and tries again until the curve is reset
  or kept. Before, the tested curve stayed active without protection.
- Compensation without a core cap is no longer sent or saved: Apply always failed with it, and saved profiles were refused
  by Apply, scenes and the boot autoload. Loading a profile without a cap keeps the compensation you measured.
- Read Curve shows the core cap last set by a scene, the boot autoload or the CLI, and Apply / Save As show such a cap
  first instead of silently releasing or omitting it. Caps set by other tools remain unknown: NVML can't report them.
- A failed or cancelled Apply, Read or Reset keeps the edited curve, so it can be sent again.
- An apply that ends after the time-out still starts its trial; the tab waits until the helper has exited.
- Clicking a selected curve point without dragging it no longer counts as an edit (it dropped a pending flatten).
- `nvcurve profile save` stores the core cap and VRAM lock last set through nvcurve and prints them; it used to leave them
  out of a new profile without a word.
- Health → Curve stability follows a rollback to stock, a reset whose later steps fail, and curves written with the
  `nvcurve` command, instead of blaming the previous curve.
- A refused or rolled back Apply no longer replaces the stored copy of the last applied curve (`_live`).
- A memory P-state the driver reports as "Not Supported" no longer blocks every profile; other read errors still do.
- The driver's base clocks are also used when every point carries an offset. Without them, a flatten over points held at
  the active core cap is refused: its offsets came out too high.
- Save As stores the GPU's name, so a profile of another card is refused; it asks before replacing a profile and keeps
  that profile's power limit.
- The editor stops at the helper's own offset limit (`max_delta_khz`, +500 MHz by default) instead of failing at Apply.
- Loading a profile without a VRAM lock says that the active lock stays. Its compensation no longer replaces the stored
  measured value, and the ★ marks the default of the GPU in use.
- A damaged `/etc/nvcurve/config.json` is reported instead of overwritten when the default profile changes. Deleting a
  profile says when its default entry could not be cleared.
- Snapshots taken with `nvcurve snapshot save` are no longer removed by the automatic ones, and two in one second no
  longer overwrite each other. Snapshots of earlier versions are kept as well.
- A profile's VRAM lock is set before its memory offset.
- The `nvcurve` command and the boot autoload follow the helper's rules: no new GPU state on an unrecognised machine,
  during a calibration or an active Ryzen CO trial. Resets need only that no calibration runs.
- When the driver refuses a profile's core cap, the running curve is kept if its own cap is known to hold; it used to go
  to stock every time.
- `nvcurve write` puts the previous offsets back after a driver error too (Linux NvAPI errors are negative codes).

### Testing and screen effects: open points closed
Not tried on the laptop yet.
- Power limit observation: the GPU power chart also draws the cTGP and the driver's limit, each as its own line.
- NVMe: watched runs are kept when Centurion closes. A drive latency counts for a run only when HCTM, not just APST, is
  still the same before and after the measurement. *Watch temperatures* says that it can keep a drive awake.
- Screen effects on X11 take the picture of the screen outside the window's thread. On a virtual 1920x1080 screen the
  window was held up 27% of the time before, 1% now.

### Testing: way back and trials
- **Restore original value** returns to the value before the first change, not only one step back, and still works after
  the window or the app was closed. **Restore all original values** does it for every setting changed in Testing.
- A live PCIe or NVMe change is a trial: it returns to the previous value after 15 seconds unless it is kept. The timer
  runs as root on its own, so it also works when the display or the app is gone.
- Each change is on disk before the hardware is written. After an unexpected end of the session, Testing names the changes
  that were in effect, the last one first. The stability history no longer charges such a crash to tuning settings.
- A restore lists every setting with its original value, the one set in Testing and the one read afterwards, also when one of them
  failed. For NVIDIA options it says that only the saved value is back until the driver is loaded again.

### Testing: automatic A/B experiment
- **Run A/B…** in the PCIe settings editor measures battery draw with the running value (A) and a chosen value (B) in
  A-B-B-A order, three to four minutes, and returns to A. It needs one password prompt. B is a trial of at most three
  minutes, so A also comes back after a hang of the app.
- The result compares the difference with how far repeats of the same value varied, and counts only new battery readings.
  A changed profile or power source ends the experiment.
- It also shows what the saving costs: the time of single 4 KiB reads after 0.1 s and 3 s pauses on the NVMe drives behind
  the setting. **Measure drive latency** does the same for every NVMe drive. The test only reads.
- **Experiment journal** keeps every finished run with its profile, kernel, BIOS and NVIDIA driver, and says in how many
  runs of the same comparison the result agreed. The report after a run says the same.
- The report shows B − A for each of the two pairs. When they point in opposite directions by more than the noise, it says that
  they disagree instead of "no clear difference". A saving that comes with new PCIe errors says so in the same sentence.
- A 95th percentile from fewer than 20 readings is marked, because it is only the largest of them.

### Testing: NVMe load test
- **Start load test** on the NVMe Thermal tab reads from one drive for up to three minutes and draws its temperature and speed
  live. The report says for how long the drive throttled, not only how often, and for how long it was slower than at the start.
- It writes nothing. It stops at the warning temperature the drive reports, when the temperature cannot be read, on **Stop**, and
  when the tab, the page or the app closes. Earlier tests of the visit stay in the table, to compare HCTM thresholds.

### Testing: NVMe temperatures under your own workload
- **Watch temperatures** reads the drive's own sensors every 10 seconds for up to an hour and starts no load. The report shows each
  sensor's peak, least headroom and how long it took to come back within 3 °C of the start. A load test starts one by itself, so
  the cooling is measured too. It goes on while other pages are open.
- Watched runs of one visit are listed with HCTM, the APST latency tolerance, the amount of data, throttling and warning minutes.
  Two runs are compared only when they share drive, firmware and boot. When HCTM and APST both changed, it is an observation only.
- Readings are compared with the first one of the visit until **Pin reference** makes the last one the reference. Before, every
  reading replaced it. New minutes above the warning and critical temperature are listed as well.
- **Not tested on Legion hardware yet.**

### Testing: power limits for up to an hour
- **Start observation** on the Limits tab watches for 1, 5, 15, 30 or 60 minutes. It goes on while other pages are open and after
  the PIN lock closes; it ends on **Stop** or when the app closes.
- Every lasting change is listed with its time, profile and power source, and with what else happened then: a profile or adapter
  change, an ACPI event, a suspend or a run of one of Centurion's own helpers.
- Each change also shows how long the new value stayed and whether the old one came back. A sleep or missing readings end the count.
- CPU and GPU power are drawn over time, side by side. Hover a point for the limits, load, temperatures and battery at that time.
- **Timeline** lists scene, profile, charger, Fn+Q and CPU policy changes in order with the readings of that moment, also when no
  limit changed. **Conditions** shows the CPU policy, scene result and charge type at the start and the end.
- **Save setup** keeps the length, GPU choice, profile, power source and computer model of an observation. **Repeat…** names what is
  different now and starts only when you say so.
- With `ryzen_smu` loaded, it also reads the limits the CPU applies (PPT, TDC, EDC, temperature), not only the firmware's settings.
- The report also lists values seen in one reading only, scene and CPU policy changes, measured CPU package power, and battery
  lost while the adapter is connected. It compares the kernel's limits with the firmware method's at the start and end.
- **Live GPU readings** (off by default) adds the limit the NVIDIA driver enforces and GPU power, load and temperature. It never
  wakes the GPU, but keeps an awake one from sleeping.
- Say when a CPU load or a CPU and GPU load is running, and the report compares power, load, temperatures and what holds the
  GPU back under each. Less CPU power next to a busy GPU is not reported as a changed setting.
- Exported and saved reports number your scenes (#1, #2) instead of showing the names you gave them.
- A sleep or missing readings between two samples no longer confirm a limit change.
- For each fan, the report shows how long it took to speed up after a load began and to slow down after it ended.
- Memory module temperatures are compared under each load with the modules' own limits. An alarm that was already set at the
  start is told apart from one that appeared during the observation. The memory sensor's driver clears an alarm when it is read.
- With live GPU readings, the speed, width and new errors of the GPU's PCIe link are listed under each load. A slow link is
  reported only when it stays slow while the GPU is busy. The GPU and its HDMI audio count as one link.
- **Not tested on Legion hardware yet.**

### Testing: sleep and wake cycles
- The new Sleep tab puts the machine to sleep and wakes it with the clock's alarm, 1 to 20 times. After every wake it lists missing
  devices, settings with another value, new hardware errors, how long the devices took, the share of deep sleep and what woke the
  machine. The test ends at the first missing device or after two failed sleeps in a row.
- It asks first, because a machine that does not wake has to be switched off. It does not start under 20% battery without the
  charger, while a program blocks sleep, or when another program has set the wake-up alarm.

### Testing: captures wait for new battery readings
- **Capture A** and **Capture B** on the PCIe tab last until the battery has reported enough new values, 12 to 45 seconds, instead
  of taking six readings two seconds apart. A battery that updates slowly repeated the same value, and the comparison counted every
  repeat; the first readings could still be from before the capture. With too few new values, the report says so and gives no
  difference.
- Workload latency is now a list of numbers, pasted or from a file, with its kind and unit, instead of one value in ms. Lists of
  different kinds or units are not compared. One table shows power, latency, new PCIe errors and suspended time for A and B.

### Testing: driver options and sleep across restarts
- NVIDIA Options tracks a driver option changed in its editor across restarts: the value before the change, Centurion's
  saved value, the running value and every other source on one row. A saved value counts as loaded only when the running
  value matches. Restoring the original value is followed the same way. **Not tested on NVIDIA hardware yet**.
- **Mark next sleep** on the same tab follows the next sleep you start yourself: resume, saved Xid / GSP events, hardware
  sleep and your answer about the display stay separate. Trials are counted by sleep mode, driver, kernel, GPU mode, VRAM in
  use and options; S3 and s2idle are never mixed. The state the kernel says it entered is shown beside the selected mode. The automatic cycles of the Sleep tab do not count as the marked sleep.
  Centurion starts no sleep here and changes no setting. **Not tested on NVIDIA hardware yet**.
- NVIDIA Options also counts AER errors on the GPU's link and saved Xid / GSP events per hour of GPU active time, for each
  setting of PCIe error recovery and firmware logs. Lines of one failure count once, and there is no rate when the active
  time is unknown. **Not tested on NVIDIA hardware yet**.

### Testing: what a WMI code means
- The WMI Events tab names the notification codes it knows, from their GUIDs: power mode, thermal mode, charging mode, Lenovo
  hotkey and more. On the Legion Pro 7 16AFR10H it also says which action was seen to send a code (Fn+Q, Fn+Space, charger). The
  power limit observation uses the same names.
- Each capture window also lists the keys and switches that hotkey devices report, with their scan codes, and says when an action
  reaches the desktop as a key that a shortcut can use. Keyboards that can type are never read.
- Choosing another action keeps the windows captured before. A code that another action sends too is named as shared and is no
  candidate. Notifications are listed in the order they came.
- Profile, power source and, where the kernel has it, the keyboard backlight are read about five times a second. The report shows
  how long after the first notification each one changed, and names a notification without a change and the reverse.

### Calibration
- Sequential calibration batches keep two fifths of their runs for the knobs and values measured least, at the same total
  number of runs. Strong effects are missed less often (AT-A3); the independent acceptance simulation still fails on one
  of three machines.
- Closing the terminal, Ctrl-\ or a crash (a broken output pipe is enough) no longer leaves a calibration's test values,
  fan lock or scene power in effect: they are put back as after Ctrl-C (CAL-S01). A run started with `nohup` goes on.
- An Autotune preset applied on its ABBA proof now holds entirely or not at all: if a setting is refused or reads back
  differently, the previous values are restored (CAL-A06). "Apply preset" and the tray menu ask the same high-risk question
  as "Apply checked"; with other tuning active, where the proof does not hold, the dialog appears instead of an error.

### Packaging
- Gentoo: the Manifest matches the live ebuild again; emerge would have refused the package. CI now checks it (PERF-03).

### Distribution detection
- The GUI and the helper read a carriage return at the very end of `os-release` (no line feed after it) the same way, so
  both always pick the same distribution family.

### GUI
- Health → This boot saves the report filter once typing pauses instead of on every key, and says when it cannot be saved.
- The Autotune report's source, objective, table and score labels follow the interface language (Turkish added).
- The Autotune report marks risky recommendations with ⚠ and says when a live value is stale, cached, unreadable or the
  setting is unavailable. Selecting a row also shows its risk, support, live value and what undo returns; settings left out
  show the reason (CAL-A08).
- The Scenes tab opens faster the first time (PERF-01): its page is built in place, so each part is styled once.

### Recommended sysctl settings
- *Configuration files* → sysctl: **Recommended settings…** offers general performance and latency values (swap, writeback,
  metadata cache, memory-map limit, BBR + fq, TCP latency, receive backlog) chosen for the machine's swap type and kernel.
  A live value that already goes further is never lowered, a key already set in the file is not ticked, and the three
  settings with a real cost are listed unticked. Nothing is written before *Save…*.

### More kernel and firmware settings
- 33 more manual rows: TCP buffer ceilings, retransmit, SACK compression, keepalive and FIN times, RFS and deferred
  buffer frees (Network Tuning); async depth, request timeout, largest discard and write cache (Storage Tuning);
  overcommit, reserves, huge pages, FUSE request size, watchdog threshold and slice scaling (Kernel Tuning); suspend,
  hibernation, built-in microphone gain and NVMe temperature warning (Devices). Built-in presets, calibration and
  Autotune do not pick them. A row that owns one number of a sysctl list leaves the others as they are.
- On the verified 83RU firmware only: power sub-level of Balanced and Performance, the firmware's logo light and white
  backlight level (Home), and the BIOS's CPU overclocking switch (Firmware tab, administrator password). These come from
  the firmware's code, are read back after every write and **have not been tested on hardware yet**.
- Boot advisor: `lenovo_wmi_other.expose_all_fans` and `relax_fan_constraint`.

### Copilot key for scenes
- Scenes → Shortcut → **Copilot + F…** gives a scene one of Copilot+F1 to F12. The keyboard sends a held Copilot key as
  Meta+Shift, so the saved shortcut is Meta+Shift+F1 and so on; keys used by another scene are listed with its name.

## [0.9.0] - 2026-12-21

### Version numbering
- Versions are renumbered: this release is 0.9.0 and later ones continue from it. It contains 2.0.0 and every change
  in this section. The Arch packages and the Fedora spec carry epoch 1, so 0.9.x stays an upgrade over
  an installed 2.0.0. The stable Arch package now builds a 0.9.0 snapshot, with translations.

### Game scenes and live keyboard effects
- `centurion-gamemode` no longer sends a scene's keyboard brightness as a stored Spectrum write when the scene also
  selects a live effect. Returning from a game scene to such a scene failed with "keyboard lighting needs the running
  Centurion app with administrator rights enabled" while keyboard lighting was locked. The brightness only dims the
  live stream, as in the GUI; a stored profile, or brightness without a live effect, still needs the unlocked session.

### Approvals after an update
- `tune-helper` `preset_check` (any user, read-only) reports each approved preset copy this version would approve
  differently from the same submitted values (validation, safety audit, storage identity). An expired session storage
  target is not a change. `preset_save` builds its record through the same function.
- The GUI runs the check at start-up. A stale copy loses its **[Approved]** mark and is not applied as approved until it is
  approved again. The first start after a version change opens **What's New** and lists the presets to approve again.
- **What's New** (Home → *What's new…*): the last week's improvements and plain-language approval steps, in English and Turkish.

### Linux 7.4 zero-range firmware routing
- Confirmed the 83RU SMCN19WW DSDT implements `gpu_nv_ctgp` (0x02020000, GPL2), `gpu_nv_ppab` (0x02010000, GPL1), and `gpu_nv_cpu_boost` (0x020B0000, G1PL) through Lenovo Other Method WMAE 0x11/0x12. For both zero bounds use WMAE regardless of scalar increment. Keep the seven ranged attributes on sysfs.
- Legacy path-based requests for the three zero-range limits now convert to the same WMAE transaction; mixed direct batches reject before writing and must be split by transport as the GUI and scenes already do. Unknown zero-range attributes are refused, never sent to sysfs or an unverified ACPI method.
- For this verified BIOS and the registered CAPDATA01 attribute, use positive WMAE readback as the baseline even if the zero-range sysfs value is stale. Keep explicit capability denials, exact approval, Custom profile, GPU power envelope, and rollback protection. Test the actual little-endian WMAE payload for all three keys without writing physical hardware.

### Firmware power limits and scene notifications
- On verified Lenovo 83RU firmware, accept kernel CAPDATA01-backed GPU power attributes with matching positive WMAE readback when CAPDATA00 has no corresponding record. Explicit capability denials, hardware bounds and readback checks remain enforced.
- Validate cTGP against live NVIDIA power data first, with a root-owned fallback tied to the exact PCI device, GPU UUID, video BIOS and system BIOS. Legacy unkeyed caches are never used to authorize writes.
- Preserve batch rollback requirements. A zero or unavailable original can only be handled by a separately confirmed manual sysfs write; automatic scenes do not bypass approval or baseline validation.
- Report per-attribute rejection and rollback errors, align scene firmware routing, and notify on game scene completion receipts even when the scene name is unchanged or its editor is visible. Log D-Bus notification delivery errors.

### Independent preset verification (AT-C4)
- Verify exact approved snapshots under the shared detached calibration supervisor and run-ID-scoped graceful stop; fixed four-block ABBA without automatic Apply.
- Add read-only verification history JSON, per-objective paired confidence intervals, prediction comparison and run-linked result details; preserve legacy mean/SE and existing authorization checks.
- Recovery/Polkit and measurements on physical hardware remain acceptance tests.

### Calibration diagnostics (AT-C2)
- Add read-only `centurion-calibrate --show --json` and `--list --json`, with versioned phase statistics, posterior intervals, coverage, progress and recent history.
- Optimizations includes an asynchronous Calibration tab, LOSO/LOO coverage bars, paginated effect forest plot, interactions, quality/verify history and live plan. Unknown or migrated evidence remains explicit.
- Full historical snapshot viewer is retained; no calibration or settings write is started by the report.

### sched_ext lifecycle (experimental)
- Configure scheduler and named mode as one journalled change; restore the previous scheduler and mode.
- Prefer the root-owned scx_loader service and verify kernel state/ops/enable_seq; never fall back on an ambiguous bus failure.
- Direct execution is limited to trusted scheduler binaries and reviewed flags; stop only an identified Centurion-owned process using a pidfd.
- Refuse mixed SCX and fair-class tuning, skip fair-class calibration under SCX, report kernel scheduler errors. Live hardware acceptance remains pending.

### NVIDIA driver options
- Apply writes only the options changed in the dialog, each checked against the value read from
  Centurion's file; every other option stays as it is, and a file changed meanwhile is refused.
- Apply is offered only while something changed, and lists each change (old → new) before writing,
  with No as the default answer. Enter in a field no longer applies, reloads or closes the dialog.
- Options discovered from the installed driver without reviewed limits are read-only until
  "Allow editing unreviewed options" is ticked; unticking it discards their unsaved changes.

### Page refresh on navigation
- Reopening remembered Ryzen subpages refreshes the active limits or curve, including after
  same-mode scene writes. Pending refreshes wait for busy operations and preserve selected targets.
- Wi-Fi hardware and nearby networks, configuration live columns and incident notebooks refresh
  on actual visibility. The Health tool catalog updates when shown again.
- Intel status and clean NVIDIA curve editors refresh on re-entry. NVIDIA skips automatic curve
  reads for sleeping or ambiguous devices. Firmware rescans retain the selected group and
  in-range pending targets, including WMI drafts when readback succeeds.

### Ryzen profiles and power modes
- Curve Shaper and iGPU Curve Optimizer share a selector with one live read per selection.
  PBO and mobile DPTC limits appear together with live values, targets and allowed ranges.
- Ryzen profiles can include a tested group of advanced settings with or without CPU offsets.
  Custom supports TDC, EDC, Curve Shaper, iGPU CO, Fmax and Scalar on qualified hardware.
  Tctl and the power limits remain grey in Custom. Scenes and game hooks preserve them in
  the profile and skip them during application. Approval covers only the active targets in
  that mode. See [Ryzen trials](docs/RYZEN_TRIALS.md).

### Review of experimental@98a6bee
- Trial apply: unticking "Trial apply" during a trial reverts (only Keep keeps); one decision per trial;
  the Intel/NVIDIA countdown runs on CLOCK_BOOTTIME, so a frozen GUI or a suspend reverts on the next tick.
- A stale trial revert can no longer reset a newer apply; a failed or cancelled reset keeps the trial's
  revert. The scene engine skips GPU / Intel steps while a trial runs instead of ending it.
- NVIDIA: trial and Reset All replies report each component; a verified VRAM-lock release clears the
  lock boxes. Reset All no longer shows success for an unreadable power limit or PowerMizer.
- Cooling test: stops at once when the temperature sensor disappears, needs a valid start temperature
  and full sample coverage, and stores nothing when power source, profile or limits change. Fans are
  keyed by hwmon device path; the fan max test stores a reference only after every fan reads back at
  maximum. History files that cannot be read are never overwritten; writers share a lock; a full store
  refuses a run instead of dropping it.
- Intel undervolt search: reads every kernel-log page and treats lost records as "not verified"; the
  window starts before the write; exact tick comparison; returns to the last good value are verified
  (unverified ones are restored first on the next run); another writer's value is left alone; an
  unreadable voltage plane stops the search instead of being reset to 0 mV.
- Scenes: an automatic request waiting for the scene lock is re-evaluated (pause, manual pick, target)
  and given up after 30 s; a source change blocked by a CO search or game recovery is applied
  afterwards; the flap hold applies to every automatic trigger.
- Battery: drops on the adapter add up over a stretch; a percent drop the energy counter contradicts
  needs a second reading. HC18 reports a missing or damaged battery.json instead of a green result.
- Autotune: a run whose power profile changed meanwhile is kept only as a marked audit entry.

### Hardware safety audit
- Strix Halo per-core Curve Optimizer is off until the CCD1 argument is
  verified on hardware (sources disagree); all-core is unchanged.
- HX chiplet trials can no longer ratchet limits upward through repeated
  keeps: raising stops at PPT 230 W, TDC 180 A, EDC 240 A and scalar 4x.
  TDC/EDC never go below 10 A.
- Strix Point PM tables use their own offsets (TDC 0x30, Tctl 0x40).
- Hawk Point model 0x7C is recognised.
- Intel: MCHBAR+0x59A0 is written only when it reads like a power-limit
  register; turbo ratio writes need a verified model; Haswell/Broadwell
  core limit reasons are read from 0x690.

### Setup wizard
- Review backup schedules, power and resume scenes, game launch settings,
  desktop alerts and optional daily SMART checks before saving. Finish can
  open a supported tuning or Health Center page. Reopening preserves existing
  assignments, shortcuts, rules and paused automation.
- Query systemd service state asynchronously. Commands remain copy-only.
- Disconnect pending cooling status callbacks before closing the main window.

### Experimental Home
- Align the Power Profile and Device tab strips, card padding and content
  insets, and distribute the available height across the controls.
- Live Sensors spans the top row. Power Profile and Device share the row
  below and stack on narrower windows. Hardware & Firmware is now a tab
  beside Device. Open the temperature chart from Dashboard panels → Monitoring.
- Text-only sensor values align with neighbouring readings. Hiding Live
  Sensors releases the whole row. Reset restores the default layout.

### Manual tuning
- Added 16 optional controls across Optimize, Kernel, Storage and Network
  Tuning. Built-in presets and automatic calibration remain unchanged.
- NVMe request sizes respect the device ceiling and logical block alignment.
  F2FS GC sleep bounds are checked together and rechecked before writes.
- Live values show inactive NUMA reclaim thresholds. Hover for F2FS GC
  counters or the VFS cache pressure ratio when the kernel provides them.
- Expanded the tuning collector, Turkish translations and search index.

### Game Launch and Scenes
- PRE and WRAP now keep a game scene active without a starred game preset.
  The helper tracks overlapping games without writing optimization values.
  RUN waits for scene setup. Install the matching tune-profile-helper too.
- Scenes → Execution Log can filter Game Launch events and shows scene steps,
  launcher PID, preset, session count and why a scene returned (POST, failed
  start or orphan recovery). Older entries have no recorded return reason.

### Review fixes for ada3751
- Built-in DRAM test: cache flush and single-worker sweeps no longer follow the
  pattern order, so every pattern and its inverse is read after a flush.
- SPD: a second EXPO signature no longer lists the same profiles twice.
- centurion-gamemode waits at most 20 s for the scene lease instead of blocking
  a game launch indefinitely.
- CO Search: continuous verification enabled during a round starts counting with
  the next round instead of reading an unstarted timer.
- Tests: updated stale model count and scene lifecycle source check; added
  regression tests for refinement, ZenSMU command pairs, SPD/XMP/EXPO, boot guard and DMI.

### Ryzen search, recovery and platform coverage
- Added a physical-core load to continuous verification, an error-free timer,
  selectable all-core refinement and additional evidence for clamped readbacks.
- Hold automatic presets after a reboot during an advanced trial. Expose
  command mappings and qualification separately. Extend selected Ryzen operations
  to Granite Ridge, Dragon Range and mobile iGPU families.
- Keep GUI and game scene writers serialized through publication. Respect
  negative panel capability replies and guard non-gaming keyboard streams.
- Extend DDR4, XMP and EXPO timings and clock ratios. Add cache flush phases
  and controller/fabric evidence to memory test reports.

### Firmware recovery and Ryzen limits
- Use the Lenovo logo descriptor and GameZone capability for normal logo and MUX operations.
  AOD restore verifies a matching backup, including product and SHA-256 on new backups.
  Keep layout checks for AOD edits, CPU firmware OC and forced display overrides.
- Query ACPI AOD parameters through the driver without launching ZenSMU. Add PBO
  factory queries and separately qualified, temporary PBO and mobile DPTC reductions.
  No hardware write profiles are bundled.
- Add a Markdown CO history export and parallel DRAM patterns with optional EDAC monitoring.

### Ryzen and platform safeguards
- Added an atomic Fire Range read path and separately qualified, self-reverting
  trials for Curve Shaper, iGPU CO and PBO Fmax. No write qualification is shipped.
  See docs/RYZEN_TRIALS.md before evaluating hardware support.
- Added XMP/EXPO timing rows, read-only AOD inventory, mobile
  power headroom, a pre-search stock measurement, repeat-crash recovery hold,
  per-core XML metrics, scene status and failure details in the overlay.
- Validate power baselines and restore owned changes in reverse order. Release
  the shared hardware hold after a verified automatic rollback.

### Fixed
- Health Center PCIe reliability (HC27): this boot's running time is read from the first number in `/proc/uptime`. It
  was taken as zero, so this boot's corrected errors per hour were ten times too high and a link could be reported as
  worse than in earlier boots.
- Build: `machine::policy()` compiles again; Curve Search no longer needs a Qt newer than 6.4; clippy is clean.
- A Ryzen trial hold no longer blocks recovery: fan auto / Full Speed, stock CO reset, NVIDIA and dGPU
  resets and the AOD / boot logo restores always run. An unverified advanced trial no longer refuses `reset`.
- CPU and advanced rollbacks leave values another tool changed in place (reported as a conflict).
- iGPU CO requires the integrated display behind the 00:08.x bridge (no discrete card or eGPU).
- `nvcurve-root-helper` refuses new GPU state on unrecognised machines; resets stay available.
- The RSMU qualification inventory counts only in a root-only `/etc/centurion`.
- DMI machine type and marketing name of different models now mean inventory only.
- Refine by 1 also tests the values between a failed start and stock, and keeps the step above
  a recorded crash; the native per-core and crash-guard simulations cover it again.
- Dynamic Boost floor and ceiling are written in an order that never inverts them.
- Unsupported machines show the read-only inventory; Custom stays available on handlers that advertise it.
- Turkish translations for the new Ryzen, Curve Search, Home, scene and memory strings.

### Security
- Use the Rust helper for startup inventory and model decisions. Unknown machines get inventory only.
  AOD edits and firmware OC require 83RU / 16AFR10H and SMCN19WW or SMCN20WW.
  Resolve WMI methods independently, verify fan rollback on lost replies, and serialize
  profile, firmware, NVIDIA and Ryzen writes through the CO lock.
- Ryzen Curve adds optional single-step refinement, repeat confirmation, delayed readback,
  a Curve Shaper draft and capability inventory. See the qualified trial rules above.
- Memory adds DDR4 SPD via ee1004, extension headers and a built-in memory pattern test.
  Run manually with `centurion-cpustress dram <MiB> <seconds>`.
- Platform profile writes: `legion-profile-helper` no longer reports the requested profile as the effective one when the
  readback fails (`effective: null`, `verified: false`, `readback_error`); a failed final write after a detour step is
  `partial`. New optional `expect` field refuses the write (`owner_changed` / `state_unknown`) when another manager changed
  the profile since the caller decided. Automatic scene rules pass it; the post-switch verify pass no longer re-applies the
  whole scene, never overrides a Custom profile chosen outside the scene or a profile assigned by TLP, and rewrites only the
  profile. sysfs offers no compare-and-swap: the check narrows the race, it does not remove it.
- Firmware writer: if descriptor isolation in the forked writer cannot be completed the write is refused (EIO).
- Curve Optimizer raw PCI mailbox (no ryzen_smu loaded) now follows ryzen_smu's `smu_send_command`: nothing is written
  until the previous SMU command has finished (response register non-zero; the self-test too), a failed write gives the
  idle response back instead of leaving the mailbox looking busy for every later client, an all-ones read is a bus
  failure instead of an "unexpected response" that was re-sent, and raw SMN writes are refused outside the SMU mailbox
  registers (0x3B10000..0x3B11000). The PCI index/data pair is ryzen_smu's 0xC4/0xC8 (was RyzenAdj's 0xB8/0xBC). Not
  verified on hardware; opcodes and argument encodings are unchanged (ryzen_smu does not define them).
- Curve Optimizer: Rembrandt's all-core/per-core floor is −30 (was −50; Zen 3+ parts below Zen 4 are ±30, so −31..−50 was
  sent to firmware with no defined meaning). The all-core argument is now the 16-bit value with zero upper bits
  (−20 → `0x0000FFEC`, as ZenStates-Core and ZenSMU send it) instead of the sign-extended 32-bit `0xFFFFFFEC` that
  `ryzenadj --set-coall` produced. Per-core encoding is unchanged. Not verified on hardware.
- Diagnostic report: the SMU firmware version is no longer masked as an IPv4 address (`version` is reported as `v4.98.23.71`).

### Changed
- System Tools: **Recent** lists the tools in the order they were opened, newest first, under its own heading instead
  of by category.
- Live lighting: the saved effect (Resource Reactive or any live effect) resumes at launch without unlocking keyboard
  lighting first. Only the stream is authorized, through the same pkexec action (`lighting-helper stream --layout`, no
  start handshake: a launch restore has no lighting session), so a `wheel` / `sudo` administrator at the machine sees no
  prompt. The page stays locked; choosing or editing an effect still needs the unlock. If pkexec refuses (dialog
  dismissed, not allowed), nothing is retried and the effect resumes when lighting is unlocked, as before.
- Live lighting, screen effects: **Panoramic compass** measures the picture's shift to a fraction of a thumbnail pixel
  (coarse search, then Lucas-Kanade steps), so slow pans register, and only when most of the picture changed, so a small
  moving object is no pan; a scrolled page moves the bands steadily instead of flickering them. The bands travel with the
  picture at its speed, over a dim glow of the screen's colour. **Scene curtain** keeps one drape per screen column (12,
  or the 4 zones) in that column's colour and wipes the new drapes over the old ones on a cut. **Shadow theatre** compares
  each key's spot with its surroundings, so a small highlight in a dark scene lights its key (the coarse tiles averaged it
  away). **Depth of field** shows the colours in focus instead of a fixed mint spot, and holds its focus until another
  patch is clearly sharper. **Screen edge glow** reads the stretch of the bottom edge above each key; **Motion embers**
  (16×6) and **Stained glass** (12×6) use finer grids on per-key keyboards. Four-zone keyboards keep their zones.
- Health: the navigation group headings (Start, Problems, Hardware, …) use the accent colour in the experimental UI.

### Added
- Health Center (docs/HEALTH_CENTER_FEATURES.md): 50 read-only checks under Health → Investigations grouped into
  Incidents, Diagnostics, Hardware Health, Power & Sleep, History and Maintenance (event correlation, pre-crash records,
  recurring faults, coverage, fix verification, power limits, throttling reasons, sleep differences, memory / storage /
  PCIe trends, kernel regressions, cooling trends and more), a background sampler with bounded local records, incident
  reports, per-incident and per-family review, grouped alerts, check presets and a coverage line on the Overview. The
  dGPU is never woken by these checks. Tested on fixtures, not on hardware.
- Health Center: `centurion-health-collector` (XDG autostart, user rights) now also records power limit changes (HC10)
  and PipeWire error counters (HC34) while the window is closed. The window and the collector share each record under a
  lock; PipeWire is sampled at most once per 4.5 minutes.
- Health → Runtime Diagnostics: storage and I/O (F2FS, diskstats, per-process writes), scheduler and IRQ placement (L3
  groups, PCI locality, suggested CPU lists), latency and wakeups, kernel capability baseline, USB reliability, Wi-Fi link
  and PipeWire XRUN reports with interval changes; privileged 4–10 s tracepoint captures in an isolated tracefs instance
  (block writes, wakeup/workqueue/timer latency, USB runtime PM), NVMe write-amplification counters (SMART, OCP, endurance
  group) and an ICMP packet-loss probe on a chosen Wi-Fi interface.
- Memory: the SPD dialog compares the BIOS's stored manual timings and DDR rate with the running ones; memory tests record
  DIMM peak temperatures and the temperatures near the first error. SMU Telemetry shows UCLK / MCLK and FCLK / MCLK.
- Tray Quick Settings: a left click on the tray icon opens a small panel with the power profiles (in their colours), the
  scene, keyboard brightness, battery conservation and a live CPU / GPU / battery line; double or middle click still
  toggles the window.
- Home → Live: readings as equal-width tiles with a two-minute trace each, laid out in mirror-symmetric rows; a new
  Memory tile shows the DIMM temperatures (spd5118 / jc42).
- Home → Power Profile: "Limiting now" line comparing the live CPU / GPU temperatures with the firmware temperature
  targets and the CPU package power with PL1.
- Home → Device: charge limit (%) and charge behaviour where a driver offers `charge_control_end_threshold` /
  `charge_behaviour` (`legion-profile-helper` keys `charge_end_threshold`, `charge_behaviour`); otherwise a note on
  lenovo_wmi_other's `force_load_psy_ext` and what it costs. Module options are never changed.
- Health → System tools → Kernel: `fs.inotify.max_user_instances` and `fs.inotify.max_user_watches` knobs.
- Resource Reactive: GPU sources in a **GPU** section of **Add source…**. amdgpu adds VRAM use
  (`mem_info_vram_used` / `mem_info_vram_total`) next to its load. NVIDIA GPUs offer load, VRAM use and temperature
  through NVML (`libnvidia-ml.so.1`, loaded at run time), only in dGPU mode: every display-class PCI function with a
  driver is bound to `nvidia`. In hybrid mode they are not listed and NVML is never opened; a GPU whose runtime PM is
  not `active` is not read. NVML is closed again when sampling pauses.
- Live lighting → **Sensor graph**: temperature columns drawn over any running live effect (audio or screen). Each
  chosen hwmon sensor (listed with hardware, name and current °C, saved by a boot-stable id) owns one column of
  side-by-side key pairs, planned from the LampArray lamp positions; a one-lamp wide key never counts as two cells and
  no two sensors share a key. Per-sensor range (default 40–80 °C), height `1 + round(p × (H − 1))`, one colour from
  off-white → blue → green → yellow → red for the whole column. Presets **Instant** and **Smooth** (1 s exponential).
  A sensor without a valid reading for 3 s loses only its column ("No data"); the effect shows through freed keys in
  the same frame. Settings in `gui.ini` (`lighting/sensor_graph`, older files open with the graph off); the page
  preview draws the frame the keyboard was sent. `lighting-helper stream --layout` now also reports each lamp's key
  usage (`gui/src/sensorgraph.cpp`, test `gui/tests/sensorgraph_test.cpp`).
- Sensor graph sources beyond temperatures: memory use (`/proc/meminfo`, MemTotal − MemAvailable) and the activity of
  each physical disk (share of time doing I/O from `/proc/diskstats` io_ticks), both in percent with a 0–100 % default
  range; memory temperature (spd5118 / jc42 hwmon) is listed first as **Memory**. **Show battery charge on the numpad**
  fills the numpad rows from the bottom, red → yellow → green, the top lit row breathing while charging; columns give
  up numpad keys while it is on (`battery` in `lighting/sensor_graph`).
- Health → Maintenance → **Console**: every program the GUI starts (helpers through pkexec, unprivileged helpers,
  system tools, tests, monitors) with its command line, stdin request, stdout / stderr lines and exit, plus the GUI's
  own Qt messages, as a terminal would show them. Search marks every match and steps through them (Ctrl+F, Enter /
  Shift+Enter, *n / total*). In memory only (last 20 000 lines, 128 KiB per program and channel; binary streams such
  as screen or audio capture get one note); PINs, passphrases and other secret values are masked. Output is read
  without taking it from the code that started the program (`gui/src/consolelog.cpp`, test
  `gui/tests/consolelog_test.cpp`).
- Live lighting remembers the chosen effect (`lighting/live_mode` in `gui.ini`) and starts it again at the next launch.
  A restore that fails before the first frame (sound server or polkit agent not up yet at login) is retried five times,
  3 s apart, without a notification; a dismissed password dialog, a screen-capture error or a missing `parec` is
  reported at once. Choosing **Off** clears it.
- Wayland screen effects remember the screen choice. Centurion now talks to the `org.freedesktop.portal.ScreenCast`
  portal itself (new `ScreenPortal`): monitors only, `persist_mode` 2, the single-use restore token of the last session is
  kept in `~/.config/centurion/screen-restore-token` (0600) and handed back at the next start, so the desktop's screen
  chooser appears only the first time. Qt's `QScreenCapture` cannot do this (it never passes a restore token). The pictures
  come from `gst-launch-1.0 pipewiresrc` (256x144 BGRx on a pipe, in the manner of `parec`), which needs GStreamer's
  PipeWire element; without it a build with Qt Multimedia still uses `QScreenCapture`. `CENTURION_SCREEN_BACKEND=qt` forces
  that path. A token the portal no longer honours just makes the desktop ask again.
- `centurion-export prometheus --headless`: per-process amdgpu VRAM (`centurion_gpu_process_vram_bytes`), engine busy time
  (`centurion_gpu_process_engine_seconds_total`, a counter) and `centurion_gpu_engine_capacity` where the driver reports it,
  from `/proc/<pid>/fdinfo`. The scan runs only while an amdgpu card is runtime-active.
- `centurion-gamemode AUTO`: AC / battery scene switching while the GUI is not running. Acts only on a debounced
  power-source change, never while the GUI owns `com.centurion.Centurion` (or its presence is unknown), scenes are paused,
  a boot or login guard is tripped or a game owns the scene. Generation-checked, approved values only, no retry or rollback.
- Lighting → **Resource Reactive**, a section of its own: the keyboard as gauges for CPU load, AMD GPU load
  (`gpu_busy_percent`, read only while the GPU is runtime-active), memory use, disk activity, temperatures and the
  battery charge, over a background colour (white, warm white, dim white, off or any colour). Each indicator owns the keys
  clicked (or dragged across) on a scalable keycap view of the keyboard, or added by group (number row, letters,
  function keys, numpad, arrows); a key belongs to one indicator. Keys fill from the bottom row up, left to right, like a
  level meter (green → yellow → orange → red by place; the battery in the colour of its charge); the key the level ends in
  fills in part; an indicator without a reading for 3 s idles in a dim tint of its colour. **Instant** / **Smooth**
  response. A first start shows CPU load on the number row and memory use on Q–P. Settings in `gui.ini`
  (`lighting/resource_reactive`); the keys of the first version (`resource_keys`, `battery_keys`) are taken over once
  (`gui/src/resourcereactive.cpp`, test `gui/tests/resourcereactive_test.cpp`).

### Changed
- Live lighting effects: keys an effect leaves dark glow in a dim contrasting backdrop instead of black (the complement
  of the effect's colour; for screen effects, the picture's leading colour). Automatic gain raises quiet playback up to
  2x. Layers (accents, harmonic ribbon, spectral bed) are composited so bright keys keep a pure colour; Chord garden
  normalises notes to the loudest recent one; peak caps, Chord garden stems and Vinyl groove keep more saturation.
- Live lighting timing: fades, falls, drifts, beat ages and the Sound loom scroll are per second instead of per frame,
  so effects look the same at any LampArray update interval. Audio frames are drawn when new samples arrive and screen
  frames when a new picture arrives instead of at the next timer tick; the GUI no longer drops a frame when its timer
  fires slightly before the controller's interval (the helper already holds a frame until the controller is ready).
- Lighting tab: three sections, **Profile editor**, **Live effects** and **Resource Reactive**, chosen in a segmented bar
  under the keyboard controls (the last one used opens again, `lighting/page`); 4-zone and LampArray-only keyboards get
  the same sections. Live effects are a gallery of sound and screen effects with the status, **Rotate colors**, **Live
  effects off** and the sensor graph below; a group that cannot run says why. The sensor graph's keyboard preview is
  the new keycap view (legends, Ctrl+wheel zoom, column numbers) instead of a small row of dots.
- Live lighting: an effect on another input (audio, screen, Resource Reactive) can be chosen directly; the running one
  stops and the new one starts once the helper has restored the keyboard, instead of asking for **Off** first.
- The sensor graph and Resource Reactive share one sampler (`gui/src/lightingsources.cpp`), which runs only while one of
  them draws or a page listing the readings is open. The sensor graph also lists CPU and AMD GPU load.
- Live effects: the **Sensor graph over the effect** section is removed, with its **Show battery charge on the numpad**
  choice; indicators and the battery gauge live in **Resource Reactive**. In its place **Keyboard colors** shows the
  keyboard as the running effect lights it. `lighting/sensor_graph` is still read once to take over old Resource
  Reactive keys; the lamp layout cache (`lighting/lamp_layout`) is now kept by the live lighting controller.
- Performance (no behaviour change): the Network page looks blacklisted peers up in a set, filters the connection log
  only when it or the filter changed, folds the block log per key before building rows, keeps the blacklist in a tree
  model rebuilt only when the list or its labels change, and hides filtered connections instead of rebuilding them.
  The block log is watched by Health itself (`BlockLog`), so block alerts no longer build the Network page. The saved
  kernel log is scanned on a worker thread and shown in batches; game/launcher detection sweeps `/proc` off the GUI
  thread, one sweep at a time. The traffic ledger and the calibration file are serialized from borrowed views (same
  bytes, no JSON value tree; calibration trimming works on row indices); autotune scores candidates on borrowed keys
  with the context terms worked out once; a model fit reuses its kernel buffer across hyperparameter trials (same fit,
  ~60 % fewer bytes allocated, same peak).

### Fixed
- Health monitor: the kernel scan pages through more than 300 new records instead of dropping them, `/dev/kmsg`
  overruns are reported as lost records, and health.log keeps the structured fields of each event (format 2; older lines
  still read). Incident notes accept full boot UUIDs, show how full the note store is and can be deleted or archived.
  Backup age counts only recognised archives. Investigation reports and the event timeline are built off the GUI thread.
  The Overview keeps a finding's level when it is marked reviewed. Guided Triage no longer sums up unknown or failed
  checks as clean.
- Desktop notifications: a new message on a topic is posted as a new notification and the topic's previous one is
  closed, instead of replacing it in place (`replaces_id`). Plasma marks a notification with action buttons that timed
  out as expired in its history without telling the sender, and a replacement inherited that state: it went to the
  history without a popup, and so did every later message on the topic.
- Tray: when the panel comes up more than ~6 s after Centurion at login, the window is shown as before and the tray is
  still looked for every 5 s for 2 minutes; the alerts and their notifications are wired to the tray and stayed silent.
- Wayland screen effects asked for the screen again: the portal keeps the permission under the app id of the D-Bus
  connection that asked, and that id is settled by the connection's first portal call. Qt and other parts of the GUI
  reach the portal first on the shared connection, so `Register("centurion")` was refused there and the id came from
  how Centurion was started (menu, login autostart, terminal). `ScreenPortal` now uses a connection of its own, on
  which Register comes first; on xdg-desktop-portal older than 1.19 the id is still the detected one.
- Live lighting, screen effects: **Panoramic compass** missed pans slower than a thumbnail pixel per frame (most film
  pans) and flickered between directions while a page scrolled; **Shadow theatre** stayed dark for small highlights.
- Calibration measurements (13 December autotune/calibration handover, 01-04): on battery an idle or load row's power
  objective takes only the battery's whole-machine reading; the CPU package's RAPL readings (package power, game-loop
  power, work per joule) no longer join it, so a loaded run on battery has no power score. Signatures of format 10 or
  older keep their rows, but the battery idle/load power scores and fast-scan load power scores are masked when read
  (signature format 11, model version 6; older fits are refitted). The OOM counter is read after every loaded run, also
  when a probe failed; a kill in a run that was thrown away or ended in an error, or an unreadable counter, is recorded
  as an uncertain event (never an unsafe set) and fails a verification. Both vmstat counters come from one read; a
  missing field or a counter going backwards is unknown, never 0. `CENTURION_FAST_SCAN` shortens only idle runs, with
  the full runs' settling, and only when a power reading exists. RAPL absent and a counter that did not move are no
  longer the same reading.
- Calibration decisions (handover 05-08): a prediction check joins the model's quality history only from a complete
  confirmation (both bookend references and every repeat measured, no OOM observation) of changes the model holds, or
  from a complete, restored verification against the calibration's own references whose every change the model holds;
  verify rows with a skipped key never join the design log. The confirmation contrast weighs runs by their quality and
  a low-quality side is worth no more than its weight. A confirmation is read on the scale (metrics, levels, weights,
  family gains) frozen before it; training still recomputes all rows. A global page-cache drop that fails ends the
  storage phase instead of recording a warm-cache row as benchmark 7.
- Autotune (handover 15-16): one request reads the live power profile once; the prefit, the main decision, the weight
  variants, the prediction and the history all use it. When the profile changed meanwhile the result carries
  `context_changed`, `application_advice.revalidate` and a note to run autotune again before applying. In the joint
  decision a knob that is not searched but keeps a measured value in the final profile is a fixed part of the search
  (an unmeasured value is not modelled), and the final configuration is checked against the unsafe sets once more.
- Calibration design (handover 09-13, 18): a run starts only if its estimated cost (measured per run kind in this
  phase, a hint before that) fits the time left, so a phase no longer overruns its budget by a whole run; skipped late
  runs and the overrun are in the quality record. Earlier sessions count as coverage only with the same phase, context,
  benchmark version and power source and a finite score for the objective. The confirmation reserve follows the number
  of distinct optima found so far instead of a fixed share. Confirmation repeats alternate their order (the last
  unpaired repeat is rotated by the seed). An explicit `--seed` gives every phase and session its own reproducible
  design seed (recorded in the quality record). Model hyperparameters are not refitted when the rows did not change and
  the previous search converged (`CENTURION_RETUNE_ALWAYS=1` refits every time).
- Wake-up latency probe (handover 14): a window's tail is computed only when the adaptive stop reads it, in place,
  instead of copying and sorting every window. Same result.
- Autotune (handover 17): `timings_ms` reports the weight-variant jobs and the time spent waiting for and cloning the
  shared profile (`variant_jobs`, `variant_lock_wait`, `variant_clone`).
- Optimizations: restoring some keys while a game runs no longer ends its session when the saved originals run out; a
  failed irqbalance or nvidia-powerd restart keeps its mark and is retried by the next restore (without holding the
  restore open). The pressure guard claims its keys under the tuning lock with the values written at that moment: a
  later apply takes over exactly the keys it wrote, an older guard never restores them, and no process is signalled
  by PID. Only a restore that read back counts as a guard rollback; pressure events and failed restores are recorded
  apart (older outcome records are kept as they are).
- AMD GPU trials: a rollback with failed or unverified fields stays pending: its backup is kept, a new trial is
  refused, Revert retries only those fields, Reset to stock gives up on them. The rollback worker retries a busy card
  lock instead of exiting, and the sleep hook also recovers expired trials.
- Calibration: nvidia-smi is bounded in time during the CPU-GPU coupling, which now stops on Ctrl+C and records the
  profile, power source, limits, adapter and GPU it ran in (autotune uses it only there); its summary pairs the GPU
  readings with the right CPU state. A signature that cannot be saved ends the session with an error. The storage
  suite's daily write budget is reserved on disk before each run, so an interrupted session still counts its writes.
- Resource Reactive: NVIDIA load, VRAM and temperature come back after a failed NVML start. Live effects: on Wayland a
  screen effect checks GStreamer's pipewiresrc in the background before it stops the running effect; a missing plugin
  keeps the running effect and the saved choice.
- Runtime Diagnostics: its command runs are watched by the console log like every other process (the GUI CI job failed
  on it), the reports are sampled on the thread pool instead of freezing the window (every 5 s with Live), and a trace
  capture that never cleaned up no longer blocks every later capture until a reboot.
- Key groups: an out-of-range key index in a saved group (1e300, NaN) is refused instead of reaching undefined behaviour,
  and a group name with "&" shows in its menu instead of turning into a shortcut letter.
- Lighting plan fitting: an all-keys effect later in the plan now clears the keys counted as static before it, and two
  effects are no longer merged past the 255 keys one effect can carry.
- Screen lighting: switching between screen modes starts a fresh motion history, so the first frame no longer reads the
  previous mode's frame as motion and flashes a burst of embers.
- Runtime Diagnostics: PipeWire xrun counts follow the node's id and name, so a FORMAT column with spaces (or none, on an
  idle node) no longer drops the node or restarts its count.
- Tray Quick Settings: the battery charge mode comes from the Home tab's control instead of a sysfs read on the GUI thread.
- Tray Quick Settings: choosing "(none)" as the scene no longer posts "scene '' not found"; a click on the tray icon closes
  an open panel instead of opening it again; keyboard rights granted from the panel are not dropped while it stays open.
- Home → Device: the charge limit is written only when it was changed (leaving the box used to write it, 50 % when the
  limit was unreadable); the charge limit and behaviour follow the hardware after a refused write or a change made
  elsewhere, and a charge behaviour the firmware did not keep is reported.
- Notifications: a replacement that raced a closed notification no longer re-posts its older text after a newer one.
- Turkish: the strings of this cycle's lighting, Home, memory and Runtime Diagnostics changes are translated; Home's
  "Limiting now", charge limit and camera strings had landed in the wrong context and showed in English.
- Tray notifications (scene changes and every other topic) could stop appearing for good: when a popup timed out while
  its replacement was on the way, the server replaced an already-closed notification (Plasma keeps it expired, so it
  goes to history without a popup) and the topic stayed bound to that dead id. The stale notification is now closed and
  the message posted anew (`gui/src/notify.cpp`, test case in `gui/tests/notify_test.cpp`).
- AMD GPU power profiles: the single-row header some SMU 13 parts print (RX 7700S) is parsed; it used to yield no profiles.
- Resource Reactive (first version): it lived inside the sensor graph, where its keys could only be picked in a small
  dialog that elided the legends and did not show the chosen keys, its controls squeezed the per-key profile editor, a
  keyboard with no keys chosen stayed plain white, and there was no CPU or GPU load to show. Replaced by the section above.

### Security
- Unlock PIN: the helpers that write new values to the hardware or the kernel (tune-helper, intel-uv-helper,
  ryzen-co-helper, amdgpu-helper, legion-gpu-helper fan/power, legion-profile-helper fan table / fan targets /
  firmware switches, nvcurve-root-helper, fwattr-helper) stay password-free in polkit but refuse those writes unless
  the request comes from the Centurion window unlocked with a 4-digit PIN (lock button; a refused write asks for it).
  Closing the window locks it again; scene steps keep running from the tray. The PIN is checked by root
  (salted, iterated SHA-256 in `/etc/centurion/pin.json`, 0600); from the 5th wrong PIN each try waits longer, the
  10th disables it until it is set again with the administrator password. Reads, stored presets, resets and the
  boot services are not affected.
- Approved scene values: scene and CPU-profile files live in the user's home, so the gated steps of a scene
  (firmware limits, CPU curve / undervolt, fan table, GPU power) now write only values the user approved. Root keeps
  a per-user list of approved step digests (`/etc/centurion/scene-approved.json`); applying a scene from the Scenes
  tab or the tray with the window unlocked approves its values. Automatic applies (power source, login, resume,
  shortcut, D-Bus, drift watch) and anything while the window is closed reuse approved values only: an edited scene
  is refused until it is applied once from the unlocked window. After this update, apply each automatic scene once
  by hand.
- Scene `command` line: it now needs the same approval as the values root writes (new gated `tune-helper` op
  `scene_command`). Applying a scene from the unlocked window approves its command; automatic applies run it only if
  that exact line was approved before. Apply each scene that has a command once by hand.
- Keyboard lighting: the udev `uaccess` rule on the ITE controller's hidraw node is gone (a session process could
  send it any HID report); lighting goes through `lighting-helper` and pkexec (silent for a wheel/sudo admin at the
  machine). The installer removes the old rule.
- `health-reader` (kernel-log scan, ksnap, boot history…): the polkit default for `com.centurion.health.read` is now
  `auth_admin_keep` instead of `yes`; only a wheel/sudo admin at the machine gets it silently.
- Scene files are opened with the owning user's file-system identity (`setfsuid`), so a symlinked `~/.config` or
  `scenes` directory cannot make root read a file the user cannot.
- CI: every `uses:` in the workflow is pinned to a commit SHA (tag or branch noted in a comment).
- New `tune-admin-helper` (polkit `com.centurion.tune.admin`, the administrator password every time): boot preset,
  boot calibration, wake sources, wireless power lock and the unlock PIN. The preset store stays in `tune-helper`:
  no password, but refused unless the window is unlocked with the PIN, like every other new value.
- `sysadmin-helper` split: configuration files, module load/unload and NVIDIA driver options moved to
  `sysadmin-config-helper` (polkit `com.centurion.sysadmin.config`, the password every time); runtime actions stay.
  Added lines may no longer use modprobe `install`/`remove` (except `/bin/false`/`/bin/true`), udev
  `RUN`/`PROGRAM`/`IMPORT{program}`, or sysctl keys that run a command or lower a kernel protection
  (`kernel.core_pattern=|…`, `kernel.modprobe`, `kernel.yama.ptrace_scope`, `fs.protected_*`, …).
- `/etc/fstab` edits: the changed lines are compared with the disks present (UUID / PARTUUID / LABEL / PARTLABEL /
  device node, file system type, mount point, field count, explicit `suid`/`dev`), with "did you mean" suggestions;
  saving with findings needs a second confirmation.
- Intel undervolt: no offset below -200 mV on any path (pkexec, boot file, daemon, scenes, search), -50 mV on Core
  Ultra CPUs. The Intel tab's spin boxes follow the CPU's floor.

- Keyboard lighting administrator rights: the Lighting page drops them when the Centurion window closes (reading
  the keyboard again needs *Use administrator rights*), and the tray's Keyboard Lighting menu can enable them; those
  end one minute after the tray menu closes. Reload keeps using rights that were granted.

### Changed
- nvcurve: the curve readback now says whether the driver's offset-free base clocks (V3 tuples) are in use and, if
  not, why: the driver refused the request, reports no tuples, or the V1 cross-check rejected them (with the points
  that disagree). Shown as `Base clocks:` in `nvcurve read`, as `base_note` in its JSON and in the helper's result
  files, and in the V/F history entry of each apply/reset. Before, a missing base only showed up as a silent `null`
  (history: "Unknown"). The cross-check itself is unchanged.
- Ryzen Curve → CO Search, per-core: the final verification of the whole set is 30 minutes instead of 20. It gains
  `centurion-cpustress percore --load hop`: one verified thread jumping between the undervolted cores every
  0.3–60 ms, with and without idle waits, over every ordered pair of cores (CoreCycler's core-to-core switching,
  thousands of times instead of once per core), and the last power-limit part is at least 130 s. An older
  `centurion-cpustress` without `hop` is refused before the search. See `docs/CO_STRESS_RESEARCH_2026-11-27.md`.
- 61 rows that neither calibration nor Autotune touch and no built-in preset sets (network latency and buffering, the
  Wi-Fi/Bluetooth rows, elevator and discard fine tuning, NUMA/KSM/khugepaged internals, unmeasured scheduler feature
  bits) moved off the Optimizations tab to three System tools pages: Network tuning, Storage tuning and Kernel tuning.
  Same keys, presets, Restore originals and boot defaults; only the page and its own Apply checked button differ.
- Memory: the tray app uses about half the memory it did (anonymous memory 60 → 33 MB at idle on a test machine,
  RSS 107 → 80 MB). Under the application style sheet every widget is costly for as long as the program runs, so
  Health builds Diagnostics → This Boot, Kernel Parameters and Sleep & Wake when they are first opened, and the
  System tools catalog only while it is on screen; a combo box gets its popup (nine widgets) when it is first shown
  instead of when the window is built. Pages look and behave the same.

### Fixed
- Health → Backups → Restore of an increment: the whole chain is checked before the first image is unpacked — each
  image's decompressor (a chain may mix gzip/xz/zstd), that the key or passphrase opens every encrypted image, and
  that no image is empty. Before, a decompressor missing at step 3 or a foreign key at step 2 stopped the restore
  after steps 1–2 had already been written to the target (which can be the running system).

### Added
- Diagnostics → *This Boot*: one sub-tab per component instead of five. New: Kernel (H19: lockups, oops / BUG /
  warnings, hung tasks, taint flags), Storage (H20: NVMe, SATA, block I/O, medium errors, software RAID, device
  mapper, SD / eMMC, per-disk failed-I/O counters), AMD / Intel GPU (H21), Thermal & Power (H22: temperature alarms,
  throttle counters, thermal zones near their critical limit, ACPI errors, D3cold, failed suspend steps), Memory (H23:
  OOM kills, allocation failures, EDAC, offline pages), USB (H24), Audio (H25) and Firmware & Drivers (H26). They read
  the same single scan: `health-reader diagnostics` now also groups this boot's kernel log by component.
- File Systems (H05, was F2FS only): every mounted disk file system the kernel supports — ext2/3/4, btrfs, XFS, F2FS,
  FAT, exFAT, NTFS, bcachefs, ZFS… — with the error state each keeps (ext4 error count, btrfs device stats and
  missing devices, F2FS flags, ZFS pool state), free space, read-only-after-errors, and each type's own repair tool.
  The kernel-log classifier now recognises errors of FAT, exFAT, NTFS3, bcachefs, UDF, NILFS2, UBIFS and squashfs,
  ext4 journal aborts and read-only remounts, btrfs critical errors and XFS shutdowns.
- Model tables synced with LenovoLegionToolkit 2.34.0: machine types 83Q6 and 83VK (Legion 5) and 83V9
  (Legion 7; the Gen 10+ Over Drive rule now reaches it), known-model prefixes 15ASH and 14IAP, the second system
  fan (capability 0x04030005, Home → *Live* "System 2", read-only), and *Device info…* says when the keyboard RGB is
  firmware-controlled (Legion 7 Gen 6, GKCN BIOS before 54). A Spectrum keyboard under a product-id family other
  than C1xx / C6xx / C9xx is found too (still only on a 960-byte feature report that answers the compatibility
  query; known families are tried first). `tests/test_llt_model_sync_static.py` pins the LLT state.
- What's new window after an update, starting with *Important*: the PIN, approving scenes and presets once, the
  lighting administrator rights and re-installing everything together. *Don't show again* hides it for good.
- Optimize: *Apply preset* in the experimental layout sits in the preset row (it was lost from the layout and floated
  over it); the greyed *Apply checked* explains why while locked.
- Health → Backups: every backup (system image and configuration backup) now also writes `<archive>.RESTORE.txt`
  beside it — a Turkish/English, step-by-step guide to restoring that exact archive by hand with Centurion not
  running (live USB): plain, encrypted (age key or passphrase), incremental (every file of the chain in order, without
  tar's own `--listed-incremental`), or both; the exact `tar`/`age`/decompressor commands and flags, mount points,
  fstab/bootloader steps. Retention and the automatic-backup pruning remove the guide with its archive.
- Game mode: *Reserve L3 cache for the game* (Optimizations → Game launch, `run.l3_reserve_pct`, 50 / 75 / 90 %). While a
  game runs, its threads go into their own resctrl group that may use every L3 way and the rest of the system is limited
  to the remaining lowest ways, so on an X3D chip background programs cannot evict the game from the V-Cache. Needs
  `cat_l3` (resctrl is mounted when nobody has, and unmounted again only then); the default group's schemata is saved
  first and written back by the restore that ends game mode. The game group's cache use and memory traffic show in the
  Optimizations banner. New `resctrl` module, `isolate_join` takes `l3_reserve_pct`.
- Optimizations → Devices: *PCIe link speed cap · device 1–4* (`pci.link_cap1…4`) caps the highest link speed of the port
  an NVMe drive or network adapter sits behind, through the kernel's `PCIe_Port_Link_Speed` cooling device (6.13+): 0 = no
  cap, each step is one PCIe generation lower. Restore always writes 0. The GPU's own link is deliberately not offered.
- Boot Advisor: `tsa=off`, `vmscape=off` and `sched_proxy_exec` rows, shown from the kernel's own vulnerability files / version.
- `lpm-collect.sh` also collects the scheduler debugfs (`llc_balancing`), resctrl `info/` and its mount state, so a dump shows
  whether those interfaces exist.
- System tools → Kernel: *Info…* next to Load / Unload runs `modinfo` for the module names typed in the field
  (several allowed), or for every loaded module when it is empty, and adds each module's current parameter values from
  `/sys/module/<name>/parameters`. Read-only, runs as the user.
- Six knobs found missing in a full /sys dump: *No EC wake-ups in s2idle* (`pm.ec_no_wakeup`, s2idle battery
  drain), *Freeze file systems before suspend* and *Removable-disk polling interval* (Optimizations → Devices);
  *KSM pages_to_scan*, *KSM sleep_millisecs* and *DAMON proactive reclaim* (System tools → Kernel tuning). Manual
  only: neither calibration nor Autotune sets them.
- Product-report follow-ups (docs/REPORT_FEATURES_2026-11-25.md):
  - Scenes: every apply records its trigger (manual, tray, shortcut, D-Bus, power source, login, resume, game end,
    CO Search, …) and the final state of each component; the Scenes tab shows them under *Last apply*, so a refused
    GPU step no longer hides the fan and CPU steps that went through. Both are kept in `scene-transactions.jsonl`.
  - Home: a power-profile change is confirmed by reading the profile back.
  - Health → Cooling: *Compare two runs* (e.g. one per fan curve) under equal conditions — steady / peak temperature,
    fan speed, clock and the new *time at the temperature limit* figure that `centurion-cooltest` now records.
  - Firmware: BIOS CPU overclocking values are compared with the firmware's read-back on the first start after the
    reboot (requested = read back, limited by firmware, or unreadable).
  - Lighting (Spectrum): *4-zone preview* of the profile, with what a 4-zone keyboard cannot show.
  - Ryzen CO Search: the first wrong result of a trial is kept with its core, CO value, kernel, data seed, the idle
    wait before the failing wake burst and the test command; `centurion-cpustress` error lines carry
    `kernel_index`, `data_seed` and `idle_ms`.
  - Intel Undervolt: *Context transitions* — the boot service journals every full apply (boot, AC ↔ battery,
    resume, scene) with each field's read-back and marks values refused by a firmware lock.
  - NVIDIA Curve: *Record used region* marks the curve points the GPU actually ran at during a session.
  - AMD GPU: a trial revert reads the driver's values back and lists matched / different / unreadable fields.
  - Autotune report: per-candidate latency / throughput / power trade-off and, with changed weights, which
    candidate would win and which weight decided it.
  - ABBA history: a coverage block (blocks done of planned, exclusions, measured and unmeasurable objectives,
    decision interval).
  - Frametime comparison: says so when the average improves but P99 gets worse, or the reverse.
  - CPU test history: tested CPUs, load, temperature range and duration per result; short scans are labelled.
  - Evidence Lab: an *incident focus* filters all five reports by one CPU / PCI address / Xid and is kept across
    tabs, rescans and restarts.
- Scheduling-domain rows: `imbalance_pct`, `min_interval`, `max_interval` and `busy_factor` of the MC (one cache
  domain) and PKG (balancing between CCDs) levels, written to every CPU's domain in debugfs `sched/domains/`. The
  level is found by the domain's `name`, so the rows follow the topology; measured by the Scheduler calibration.
- The on/off reader and writer now understand `true`/`false` files, and the swap VMA readahead row is a plain switch.
- 11 network latency and buffering rows: softirq packet and time budgets, NAPI weight, GRO batch, TCP output
  limit, autocorking, pacing ratios, ECN, and the socket buffer ceilings `rmem_max` and `wmem_max`. Manual only: the
  Network group has no calibration phase.
- Home → hardware inventory: four rows from plain sysfs/procfs reads, no helper and no password: Scheduler
  (EEVDF, BORE on or off, preemption model, sched_ext when present), CPU layout (cores and threads, SMT, L3 size per
  cache domain), CPU power (cpufreq driver, governor, EPP, boost) and Memory policy (THP mode, swappiness, zram).
- 20 more knobs found by a full `/sys` dump: cache-aware scheduling `epoch_period` and `epoch_affinity_timeout`,
  the rseq slice extension, `sched_rt_runtime_us`, `sched_rr_timeslice_ms`, the five NUMA-balancing scan knobs,
  `fault_around_bytes`, `tlb_single_page_flush_ceiling`, `vm.laptop_mode`, `vm.oom_kill_allocating_task`, KSM
  `use_zero_pages` and `smart_scan`, the tiering promote rate limit and the mac80211 AQL and mt76 threaded-NAPI
  switches. Seven are measured by the calibration; the rest are manual only and listed in `calib::EXCLUDED` with the
  reason (or, for the Wi-Fi rows, have no calibration phase).
- Latency and power rows from the same dump: mt76 Wi-Fi runtime power management, its idle timeout and deep sleep,
  Bluetooth LE minimum and maximum connection interval, and the swap VMA readahead switch (measured by the calibration).
  The cache-aware scheduling rows now also look in `sched/llc_balancing/`, where kernel 7.3 keeps them.
- Health → Advanced → *Kernel parameters*: the live value of every readable setting under a chosen part of `/sys`
  (scheduler, x86, CPU, memory, module parameters, or everything), debugfs included, with a filter. debugfs is
  root-only, so the page reads it through the new `health-reader {"op":"ksnap"}` (`ksnap.rs`): the same silent,
  read-only polkit action as the rest of `health-reader`, no new helper and no password. It never follows
  symlinks, skips write-only and binary files, opens debugfs only in `sched`, `x86`, `pm_qos` and `extfrag` (a
  root-only read of other debugfs files can reset a GPU or touch hardware registers), never reads serial numbers,
  cgroup, security or pstore trees, scrubs kernel addresses, and is bounded in entries, bytes, depth and time.
- Optimizations refreshes the root-only copy of the debugfs values every time the tab is shown
  (`health-reader {"op":"debugfs_snapshot"}`), so scheduler rows show live values and not those of the last apply.
- 13 more EEVDF scheduler feature bits in Optimizations → Scheduler: `PICK_BUDDY`, `DELAY_ZERO`, `WA_IDLE`,
  `WA_WEIGHT`, `WA_BIAS`, `UTIL_EST`, `NI_RANDOM` (measured by the calibration, chosen by autotune like the other
  bits) and `ATTACH_AGE_LOAD`, `NONTASK_CAPACITY`, `LB_MIN`, `NI_RATE`, `HRTICK_DL`, `PARANOID_AVG` (manual only,
  listed in `calib::EXCLUDED` with the reason). A test keeps every feature bit either measured or excluded.
- PipeWire Doctor → *Settings…*: tick-to-set table of well-known options with a hint for each (sample rate and
  allowed rates, buffer sizes, log level, Pulse request sizes, Bluetooth headset profile, new-output volume,
  auto-mute, idle-suspend delay and ALSA headroom). Written to `50-centurion.conf` files in `~/.config/pipewire`
  and `~/.config/wireplumber` (no root; they override the system files without changing them), then the sound
  servers are restarted; *Remove all changes* deletes the files.
- EDID / VRR shows more per display: physical size, bit depth, colour formats, HDR modes with peak / black level,
  colour spaces, audio, manufacture date, mode count, connector state, and the backlight devices. *Panel
  controls…* sets the built-in screen's brightness and refresh rate (as the user, through `centurion-display`).
- Health → Network → Wi-Fi shows more about the connection and the adapter. *Connection* adds access point,
  time connected, channel / band / width, Wi-Fi generation, the link-rate details, estimated usable speed,
  transmit power, data transferred and lost beacons. *Hardware* (new) gives adapter name, driver, bus, firmware,
  hardware ID, radio and rfkill state, power save, regulatory country, the bands with their channels, power and
  Wi-Fi generations, and the modes the adapter supports. *Nearby networks* (new) lists the networks the system
  has already scanned with signal, channel, security and age, tells how many networks share your channel, and
  has a *Rescan* button (NetworkManager). An adapter picker appears on machines with more than one adapter, and
  *Copy details* puts the page on the clipboard. All reads stay unprivileged; no new root helper or password.
- Health → System tools can change the system, not only read it, through a new root helper `sysadmin-helper`
  (polkit `com.centurion.sysadmin`: the administrator password, then polkit's keep window; the existing
  password-free helpers are unchanged). Tool pages: CPU boost / clock cap, drop caches, zswap, fstrim, SMART
  short / long self-test, USB autosuspend per device, PCIe ASPM policy, load / unload a module, fwupd install.
  Report findings with a concrete fix get a button (radio unblock, CPU cap / boost, zswap, huge-page defrag,
  HDA power saving, PipeWire restart, `options nvidia_drm modeset=1`). Sleep: suspend mode (s2idle / deep) for
  this boot. dGPU power: *Enable runtime PM* when power/control was left on.
- *Configuration files* (System tools): sysctl, modprobe, modules-load and udev drop-ins of Centurion's own,
  `/etc/sysctl.conf` and `/etc/fstab`, edited as a table (sysctl, modprobe, modules-load) or as text. Saving
  shows the difference, validates the lines (fstab with `findmnt --verify`), keeps the last 10 versions in
  `/var/lib/centurion/config-backups/` and writes atomically; any version can be restored.
- Health diagnostics rebuilt as interpreted reports (`docs/HEALTH_DIAGNOSTICS.md`): Evidence Lab (H02–H09),
  Investigations (H01–H18) and the System tools S01–S18 now give a verdict, findings with what to do, tables and
  their limits, with *Copy report* / *Save report…*; translated. Investigations opens on *Guided triage*, which
  runs the checks of a symptom (GPU, CPU / CO, crashes after an update, storage, Wi-Fi / Bluetooth, sleep, USB).
- H01 compares boots by kernel, NVIDIA driver, BIOS and microcode recorded per boot by the boot guard
  (`exposure.json` → `versions`), with a binomial test against luck.
- H12 reads the kernel's `suspend_stats` and recognises boots that went to sleep and never resumed (sleep hook
  marker `/var/lib/centurion/sleep-inflight`, `/var/log/centurion/sleep-failed.log`).
- H06 decodes `critical_warning` bits and error-log status codes (a rejected admin command is not a drive fault).
- S03 decodes display identity, range limits and FreeSync / HDMI VRR ranges; S13 lists the charger's USB-PD
  profiles; S18 flags zstd / xz firmware the kernel cannot decompress and devices without a driver; S10 flags
  zram + zswap together and memory pressure; S04 separates link width loss from idle down-clocking.

### Changed
- Intel *Voltage & safety* (Studio UI): *Voltage offsets* / *Extras* and *Limits* / *Limit reasons* sit in
  equal-width, equal-height pairs; *Startup & daemon* merged into the voltage page; pages scroll when a CPU
  offers more controls; an empty voltage list explains why (AMD CPU or hidden OC mailbox). Classic UI unchanged.
- Intel tab tooltips describe each option by itself instead of naming other undervolt tools.
- Network protection → Lookup → Port check accepts up to 1024 ports (was 64); at most 256 connections are tried at once.

### Fixed
- CO Search: opening the window with no journal file asked "Invalid CO search journal" every time (a missing file
  was treated as an unreadable one); the question now appears only when a journal exists.
- CO Search: the "Invalid CO search journal" question came back on every open when the journal could not be
  removed (e.g. owned by root) or the reset before removing it failed, both silently. It now names the file, its
  owner and the error, says when removal fails (with the command that removes it), and an unreadable journal can
  be removed after a failed reset.
- TCC offset above 15 °C is refused on Haswell/Broadwell (4-bit field there); MCHBAR mask table gains 0x9B61
  (Comet Lake-U) as in `throttled`.
- PCIe AER totals were never read: the kernel prints `TOTAL_ERR_COR 14`, the parser required a colon. Evidence
  Lab and Events & alerts showed every AER device as Unknown.
- NVMe Deep Health read smartctl field names from nvme-cli JSON (spare and life used missing) and showed the
  temperature in kelvin.
- Sleep / Resume matrix counted log lines that are never saved (always 0); NVIDIA parameters reported `0x02`
  and `2` as different; the incident list offered every kernel warning; CO Cross-Link printed no attempt count.

### Added
- Ryzen Curve → CO Search rewritten: all-core or per-core search, fast / medium / long levels, 60 s CPU cycles
  (`centurion-cpustress --load co`: 40 s of steady FFT / NTT load in the manner of Prime95 Small FFT and y-cruncher,
  then 20 s of load changes that move the clock and the idle states), single-core trials on the best-ranked cores,
  a confirmation pass, its own scene (no temperature cutoff of its own: the CPU firmware's thermal limits apply),
  AC power only, resume after a crash, and the result
  saved as a Ryzen Curve profile. Replaces the 20 s all-core SSE test.
- Health → Backups: distribution-aware defaults. `/etc/os-release` (ID / ID_LIKE) selects Gentoo, Arch (Manjaro,
  EndeavourOS, CachyOS), Debian/Ubuntu (Mint, Pop!_OS), Fedora/RHEL, openSUSE, Void or Alpine; the image's exclude
  list follows that layout (pacman sync DBs, apt lists, snap mounts, the Gentoo repository, snapper/Timeshift
  snapshots, core dumps). *Defaults ▾* offers this system's list, another distribution's, and optional exclusions
  (Steam games, caches, Docker/Podman, VM disks, journal, Ollama models…). Active swap files are always left out
  (`distro.rs`, mirrored by `gui/src/distroprofile.cpp`, kept in step by a test). A list saved with the old
  built-in default follows the new one; edited lists are kept.
  An incremental image whose exclude list or /home choice differs from its chain's starts a new full image
  (the sidecar keeps the chain's `rules`), so a chain restore never mixes two different selections.
- System profile: the package manager configuration and package list of every supported family (pacman, dpkg,
  rpm, xbps, apk; package queries time out after 20 s), plus `packages-explicit.txt` (world set / explicitly
  installed). Network configuration (netplan, ifupdown, ifcfg), which can hold Wi-Fi passphrases, is not copied. Install hints (age, polkit,
  nftables, acpi_call) and the restore-target placeholder follow the distribution.
- Events & alerts: an explanation pane and dialog per event — meaning, usual causes, steps, urgency and details
  read from the record (process, PCI device, drive, killed process, kernel function) — for every Xid group, GSP,
  MCE, AER, lockups, NVMe, file systems, i915/xe/amdgpu, Wi-Fi, thermal, OOM, oops and D3cold (`eventinfo.cpp`).
- Kernel log: 50 lines of context before an event (was 20), *Show the whole log*, `a|b` filters, quick filters
  per subsystem, *Save view…*, *What does this mean?*, *Copy this line*, *Show only lines like this*.
- Boot history: filter (unclean / events / curves), patterns (unclean rate per curve, session lengths), comparison
  with the previous boot, *Kernel log of this boot*, *Copy details*, *Save report…*; 50 saved kernel lines.
- Network protection: *Firewall* tab (default inbound / outbound policy, ordered port rules, live rule check with hit counters and other
  firewalls), open / LAN only / close from *Open ports*, blocked packets in the connection log; *Lookup* tab (whois for addresses, CIDR
  blocks, AS numbers and domains with routing data, DNS records, TCP port check, ping, traceroute).
- Network protection: *Open ports* tab (who can reach each listening socket, well-known services), CSV export
  of every list, rules export/import, traffic totals per program, busiest programs on the Connections tab.
- Drive health: power-on age, write rate, wear projection, heat and unsafe-shutdown notes.
- Health navigation: a tooltip per page.

### Security
- Root helpers have a hard run-time bound (`watchdog`): the GUI cannot kill a helper once
  pkexec has started it as root, so it no longer runs on unobserved after a GUI timeout.
- `fwattr-helper`, `ryzen-co-helper` and `legion-profile-helper` serialise their writes
  with a per-helper lock (`/run/centurion/<helper>.lock`).
- systemd units: `SystemCallFilter=~@reboot @obsolete @cpu-emulation`; `centurion-tune`
  also drops capabilities it never uses.
- `deny.toml`: RustSec advisories, licences and sources checked by `cargo deny` in CI.

### Fixed
- Ryzen Curve → CO Search: discarding an interrupted search in the same boot (the application had died, the
  machine had not) resets the CPU curve to stock first; the journal is removed only after a confirmed reset. The
  trial's offset could stay applied until the next reboot, while the dialog said the curve was not changed.
- Ryzen Curve → CO Search: only a machine restart records a crash guard. Quitting the application during a trial
  (after its confirmed stock reset) runs that trial again on resume; the application dying while the machine kept
  running counts as a failure in that search only. Both used to forbid the value on that core for good.
- Ryzen Curve → CO Search runs on AC power only: it does not start on battery, and unplugging the charger stops it
  with a stock reset. A battery running out used to end a trial like a crash (a false crash guard), and the lower
  battery power limits gave results that need not hold on AC.
- Ryzen Curve → CO Search, per-core: the first failure after a pass now ends that core at its last passing value;
  nothing more negative is tried on it again (it used to keep refining between the pass and the failure). The
  descent step is one setting (default 1) instead of coarse / refine steps. A crash guard forbids the crashed value
  and everything below it on that physical core in every later search; the two-reboot lockout is gone, since a
  guarded value can never be replayed. Cores can be unticked to stay at stock. A journal that cannot be resumed
  can now be discarded instead of blocking every later start. See `docs/CO_SEARCH_PERCORE_RULES_2026-11-20.md`.
- Ryzen Curve → CO Search, per-core: every core has its own Start, typed in the table or filled from a saved
  Ryzen Curve profile (*Preset*), so saved profiles can be tested and pushed further with the chosen step; a failed
  Start climbs back towards stock by the step. The global start moved to all-core (*All-core start*, default -5).
  The per-core confirmation is replaced by a 20-minute verification of the whole set that alternates single-core
  FFT-SSE / NTT / FFT-AVX cycles with all-core loads, twice up to the package power limit.
- Ryzen Curve → CO Search: a crash watcher. During every trial the MCA error counters and kernel events are
  committed to the recovery journal as they appear; after a hard reboot they, the machine checks the kernel finds
  at the next boot and pstore records are judged. Only a core's own units can blame it (shared L3 / memory /
  fabric, several cores, a core at stock or a lockup blame nobody), the blame only narrows the final
  verification's back-off and is believed once per search. *Save result as profile…* (named, also for a stopped
  or discarded search, marked not verified) and *Use result as Start*.
- `centurion-cpustress --load power`: dense AVX2 / AVX-512 FMA work on independent vectors (twice the FLOP rate of
  `avx512`), the load that reaches the package power limit; the CO verification's earlier all-core parts stayed
  far below it. One-ulp errors are kept by stirred integer accumulators (the map alone can round them away).
- `centurion-calibrate`: `--budget`/`--io-budget` refuse infinite (`inf`, `1e400`) and oversized values.
  `--io-budget inf` turned the daily write budget that protects the drive off (it saturated to `u64::MAX`).
- `centurion-calibrate --verify`: an interrupt is a failed verification wherever it lands. Between two
  runs it left no error, and a stopped verification could be recorded as passed.
- `centurion-calibrate --verify`: an OOM kill under the preset fails the verification and is reported
  (`oom_kills` in the record); the run was dropped without a word and the preset could still pass.
- `centurion-calibrate`: a run is dropped for severe interference on its final weight, after the SLC and
  display factors (a run at 0.2 x 0.3 was kept while one at 0.125 was dropped).
- `centurion-calibrate`: a phase's quality record counts its own thrown-away runs, refusals, power waits
  and outside activity (they were the session's running totals); a refused value is no longer also
  counted as a run thrown away.
- Autotune: an unknown `mode` is an error (it ran the most expensive mode, deep); with nothing to change
  the advice says so; `autotune-seen.json` is replaced whole (a torn write lost every goal's hysteresis).
- Optimizations → Explore…: computes the trade-offs of the result on screen without reloading the table
  (the user's edits were lost) or switching the mode to Balanced; it adds no second history entry. The
  advice line names how many settings would change, which is what its verdict is judged on.
- The "seen" threshold is called Bonferroni (it was called Šidák; the two differ by < 0.01 here).
- Health → Events & alerts: a dGPU that fails to wake from D3cold is reported when it happens. The GUI's
  kernel-log filter did not know that line, so the (critical) event waited for the next unrelated one.
- Health → Overview, *Sleep drain*: without a sleep long enough on battery to measure, the card says so
  instead of "draining 0.0 % per hour"; the count is worded as what it is (all sleeps of the last 7 days).
- Health → System tools: pages are grouped by their untranslated name. In Turkish *Thermal* ("Termal")
  was filed under *Kernel & firmware* instead of *Devices*.
- Health → Drive health: the "not installed" hint names this distribution's package manager (it said
  `emerge` everywhere).
- `centurion-calibrate`: a phase that ends early (Ctrl-C, input during a boot calibration, the
  charger gone, the ballast braked, the write budget) keeps the runs measured since its last
  commit; they were dropped, up to a whole space-filling stage.
- `centurion-calibrate`: a numeric option with a missing, malformed or negative value is an
  error instead of the default (`--budget nan` ran without a time limit).
- Autotune's "changed since last run" names new calibration data as the cause on a signature
  at its row cap too (it compared the row count only).
- `centurion-calibrate`: progressive sessions leave the base stage again after an OOM kill or a value
  the kernel refuses. A value no run can hold (unsafe on its own, or refused in the phase's newest
  session) stayed below 6 runs for good, so every later session was a base session: no pairs, no
  crowding, no heat, no dose refinement.
- `centurion-calibrate`: the storage phase is not planned on a drive without a readable temperature
  sensor (no storage run starts without one). Every run was skipped one by one and the phase spent its
  share of the session on nothing - without end under `--all`; its time now goes to the other phases.
- `centurion-calibrate`: 8 runs thrown away in a row (a machine that stays busy, a drive that stays
  hot, firmware power capping, `CENTURION_PREFLIGHT_STRICT`) end the phase with what it measured,
  instead of spending the rest of its budget on runs that are dropped.
- `centurion-calibrate --verify`: an error that ends the runs (the charger gone, the ballast braked,
  the write budget) reports and keeps the ABBA blocks measured so far; the verification still fails.
- The optimistic-predictions warning counts every session of a `--sessions N` run or a boot
  calibration: their confirmation checks were one group (the time the signature was loaded), so a
  night of sessions never reached the six groups the warning needs.
- `centurion-calibrate`: the measured cost per run takes out the heat soaks as timed, not "hot runs x
  soak length" (hot runs that follow each other only top up): the next session planned more runs
  than fit.
- Autotune's application advice is judged on the settings that would change something. It counted
  every decided setting, so every report said "high-impact" (12 settings or more) and the two
  milder verdicts could not be reached; the reply also carries `changes`.
- `writes.log` rotation is locked and keeps two generations (`.1`, `.2`); two helpers
  rotating at once could lose the previous log.
- Untranslated pkexec/polkit error messages and the Blackwell hotspot tooltip.
- NVIDIA tab tooltips are translatable (Turkish added).
- Loading an NVIDIA profile rejects non-integer, non-finite or out-of-range curve deltas again.

### Changed
- Single-colour label styles use the theme's `tone` property instead of inline stylesheets.
- One version for GUI and crates (crates were 0.1.0). Helpers report `helper_version`;
  the GUI warns once when it differs from its own.
- Launcher detection looks every 30 s instead of 15 s while no launcher runs.
- `EXPERIMENTAL-*.txt` moved to `docs/`; the outdated root `HANDBOOK.md` removed
  (`docs/HANDBOOK.md` is the current one).

### Added
- Health → Overview: *Drive health* card, from the daily SMART record (`smart.json`): drives with a SMART
  warning, wear or new media errors in the last 30 days. Read-only; SMART itself is still read only by
  *Drive health* and the daily check.
- Diagnostic report: IPv6 addresses (`<ip>`) and the user name in `/home/…` paths (`<user>`) are masked too.
- Autotune and `centurion-calibrate --show` warn when the confirmation/verify measurements fall
  short of the predictions systematically (optimistic predictions); `centurion-autotune <goal>`
  prints the application advice in its text output.
- `centurion-export prometheus [FILE]` / `mqtt HOST`: the D-Bus `SensorValues` for Prometheus
  (textfile collector) and MQTT (`mosquitto_pub`, retained); no port is opened.
- Tray: *Check for updates…* — one request to the GitHub releases API, only when clicked.
- Accessible names/descriptions for the painted widgets (V/F curve, fan curve, keyboard, charts);
  the charts describe their data to screen readers.
- `cargo-fuzz` targets (`fuzz/`: tarscan, tune-helper values, amdgpu OD) and a `clang-tidy`
  CMake target (`.clang-tidy`); clippy (`-D warnings`) and the nvcurve static test run in CI.
- CI (`.github/workflows/ci.yml`): Rust tests, cargo-deny, GUI build and tests under
  ASan/UBSan (`-DCENTURION_SANITIZE=ON`).
- AppStream metainfo (`io.github.arabcian.centurion.metainfo.xml`).
- logrotate configuration for `calibrate-boot.log` (the only log that does not trim itself).

## [2.0.0] - 2026-10-24
