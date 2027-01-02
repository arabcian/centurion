
                                                         ---Screenshots---
<img width="2319" height="1270" alt="Screenshot_20261224_005029" src="https://github.com/user-attachments/assets/9cae3e46-ae78-4aff-9b65-0004b4349331" />
<img width="2319" height="1270" alt="Screenshot_20261224_005215" src="https://github.com/user-attachments/assets/fcf63ea5-fa11-4061-af92-651db210daa7" />
<img width="2319" height="1100" alt="Screenshot_20261224_005233" src="https://github.com/user-attachments/assets/8d5550eb-8338-4afa-a519-ac46e909118b" />
<img width="2319" height="1232" alt="Screenshot_20261224_005310" src="https://github.com/user-attachments/assets/037a6706-0c9c-4f17-a835-0ee782c2194b" />
<img width="2319" height="1232" alt="Screenshot_20261224_005321" src="https://github.com/user-attachments/assets/34ad043a-daf0-4b16-a817-8f70638408d2" />
<img width="2319" height="1232" alt="Screenshot_20261224_005335" src="https://github.com/user-attachments/assets/ea8d6514-39f2-40e2-b3a8-fe5eab8a675b" />
<img width="2319" height="1232" alt="Screenshot_20261224_005345" src="https://github.com/user-attachments/assets/b10e0631-934b-406d-ada1-e2a4342f32bd" />
<img width="2319" height="1232" alt="Screenshot_20261224_005421" src="https://github.com/user-attachments/assets/e08a49d5-2b9f-4a5f-863f-51c28ec62ef0" />





# Centurion Experimental

**An advanced Linux system administration, hardware tuning and diagnostics console — built for Lenovo laptops.**

More than a Linux alternative to Legion Space or Vantage, Centurion brings hardware control, system configuration, performance tuning, automation, monitoring and troubleshooting together in one application. Manage your laptop from the tray, build complete operating profiles, tune the kernel to your machine and investigate problems without switching between dozens of utilities.

Native Qt 6 / C++ interface · Rust privileged helpers · OpenRC and systemd · English and Turkish · local data, no telemetry.

> [!NOTE]
> Development happens on the **dev** branch; **stable** follows with each release. Until 2027.1.1 these branches were called `experimental` and `main`. The package is still named `centurion-experimental` (on Gentoo `centurion` for releases and `centurion-dev` for the dev branch), and its version is year.month.build. It installs the same files as the earlier `centurion` package (0.9.x, last version [0.9.2](https://github.com/arabcian/centurion/tree/v0.9.2)), so one replaces the other; settings, Scenes and presets are shared.

> [!IMPORTANT]
> Centurion's capabilities depend on your hardware, firmware, kernel and installed tools. **Read the [installation requirements](#requirements) before installing.** Missing dependencies can hide controls or leave entire features unavailable.
>
> **Help us support your laptop:** run [`lpm-collect.sh`](#help-improve-centurion-and-add-your-model) and share the reviewed hardware report. It is one of the most useful ways to contribute, even without writing code.

[Install](#install) · [Requirements](#requirements) · [Supported hardware](#supported-hardware) · [Add your model](#help-improve-centurion-and-add-your-model) · [Tutorial](docs/TUTORIAL.md) · [Handbook](docs/HANDBOOK.md) · [Changelog](CHANGELOG.md)

> [!WARNING]
> Centurion can change low-level hardware, firmware and kernel settings. Back up your configuration and read [DISCLAIMER.md](DISCLAIMER.md) before applying changes. This is an independent community project, not affiliated with or endorsed by Lenovo. Lenovo, Legion, LOQ, IdeaPad, Legion Space and Vantage are Lenovo trademarks.

## What is inside

Features appear according to the detected capabilities of the machine. A recognized model is not a guarantee that every control is supported.

| Area | What you can do |
| --- | --- |
| **Home & tray** | Live CPU, GPU, memory, fan, battery and power readings; hardware inventory, power profiles, charge limits, MUX/iGPU modes, panel overdrive, keyboard backlight and device switches. Custom dashboard, themes, quick settings, fan control and a measured fan-curve assistant. |
| **Scenes & game automation** | Save one configuration for power, firmware, CPU/GPU curves, kernel tuning, fans, lighting, display refresh rate/brightness and commands. Switch on AC/battery, login, resume, shortcuts or game launch. Integrate Steam and Lutris, detect supported launchers, restore after games, display the active scene in MangoHud and inspect execution logs. |
| **Firmware & memory** | CPU and GPU power/temperature limits, Dynamic Boost, model-specific WMI controls, BIOS CPU OC, boot logo and memory timing controls where qualified. Inspect DDR4/DDR5 SPD, XMP/EXPO profiles, live timings and memory clock ratios. |
| **Ryzen Curve** | Per-core/all-core Curve Optimizer, CCD-aware controls, automatic CO Search with stability tests and crash recovery, Curve Shaper/iGPU CO, PBO/mobile DPTC, SMU Telemetry and Raw PM Table. Advanced writes require specific CPU/firmware qualification. |
| **Intel Undervolt** | Voltage offsets, power/current/thermal limits, search and stability monitoring, turbo controls, ThrottleStop profile import, AC/battery profiles and boot/resume application on supported CPUs. |
| **NVIDIA Curve** | Interactive voltage/frequency editor with zoom, core/memory offsets, clock locks and caps, curve profiles, trial apply, power/thermal/throttle telemetry, PowerMizer and driver module options. |
| **AMD GPU** | amdgpu Overdrive, clocks, voltages, power, fan and DPM profiles when exposed by the driver; trial apply with timed rollback. |
| **Optimizations** | Extensive CPU, memory, scheduler, storage, network, device, power and stability tuning; manual and measured presets, Autotune, calibration, real-game A/B comparison, boot-parameter advisor and experimental sched_ext integration. |
| **Lighting** | Spectrum per-key and supported four-zone RGB, hardware profile editor, audio/screen-reactive live effects and Resource Reactive lighting that turns keys into CPU/GPU, RAM, disk, temperature and battery gauges. |
| **Health Center** | Guided diagnostics, incident history, hardware stability tests, sleep and adapter/battery analysis, cooling trends, kernel/driver regression clues, GPU runtime power, storage health, network protection and backups. |
| **System administration** | System tool pages with interpreted results and authorized actions: module management, sysctl/modprobe/modules-load/udev/fstab configuration, kernel parameters, CPU/PCI/USB/storage tools, display/HDR/VRR, Wi-Fi and PipeWire diagnostics and settings. |

The GUI runs as your regular user. Privileged operations are separated into validating helpers. A sleeping NVIDIA GPU is not deliberately woken by the Home dashboard or Health Center's passive checks; active GPU tools and tests may wake it.

## Install

### Requirements

**Install the dependencies first.** The source installer builds and installs Centurion; it does not install system dependencies for you. Package names vary by distribution.

| Essential | Minimum / purpose |
| --- | --- |
| Rust and Cargo | Rust 1.89 or later |
| C++ compiler and CMake | C++20, CMake 3.19 or later |
| Qt 6 development packages | Qt 6.4+, Widgets, Network, SVG and D-Bus |
| Qt Linguist tools | Optional; build the Turkish translation |
| Linux and polkit | `pkexec`, a working desktop polkit agent, kernel platform-profile support for laptop power controls |
| Git, shell/build utilities | Clone and build the source |

**Feature dependencies — strongly recommended where relevant to your system:**

| Feature | Install / enable |
| --- | --- |
| Lenovo hardware controls | Kernel drivers `lenovo-wmi-gamezone`, `lenovo-wmi-other`, `ideapad_laptop`; `acpi_call` for supported firmware fallbacks, GPU power, fans and MUX |
| AMD CPU controls | `ryzen_smu` ≥ 0.1.9; driver mailbox/readback support, recommended over raw PCI access. `zenpower` / `zenergy` for extra sensors where available |
| Intel CPU controls | MSR driver / `CONFIG_X86_MSR`, compatible CPU and firmware |
| NVIDIA GPU | NVIDIA proprietary userspace driver (NVAPI/NVML); compatible kernel module |
| AMD GPU | `amdgpu`; Overdrive support (including `ppfeaturemask` bit 0x4000 where required) |
| Memory/BIOS | Appropriate SPD and hwmon drivers; efivarfs for supported EFI changes |
| Diagnostics & hardware tests | `lm-sensors`, `dmidecode`, `pciutils`, `usbutils`, `smartmontools`, `nvme-cli`, `cpupower`, `numactl`, `fwupd`, `mokutil`, `memtester`, Vulkan loader/tools, Mesa utilities |
| Network & firewall | `nftables` and kernel nftables/conntrack/netlink queue support for Netguard; `iw`, `ethtool`, `whois`, `traceroute` for network tools |
| Gaming overlay & desktop controls | MangoHud; `kscreen-doctor` (KDE), `wlr-randr` (wlroots) or `xrandr` (X11); logind/elogind or `brightnessctl`; display and audio backends as available |
| Live RGB | `libxkbcommon` and `libwayland-client` for keyboard layouts; PipeWire (`libpipewire`) or `parec` for audio capture; Wayland ScreenCast portal and GStreamer PipeWire plugin for screen capture, or optional Qt Multimedia 6.8+ |
| Backup & export | GNU `tar` with ACL/xattr support; `pigz`/gzip, optional zstd/xz, `age` for encryption; `mosquitto_pub` for MQTT |
| sched_ext (experimental) | A kernel with sched_ext support and compatible scx schedulers; scx_loader where available |
| Tray Quick Settings | Optional LayerShellQt 6.6+ development files for centered placement on Plasma Wayland |

Install the appropriate kernel modules for your **running kernel**. Do not enable every optional driver or change firmware switches just to expose a menu. See the distribution recipes below for package names and [Technical reference](docs/TECHNICAL.md) for interface details.

### Ready-made packages (no compiling)

[Releases](https://github.com/arabcian/centurion/releases) carry x86_64 packages for Arch Linux, Fedora, Ubuntu and Debian, with their install commands. They are named `centurion-experimental`; those of the earlier 0.9.x line are named `centurion`. If you installed with `install.sh` before, run `sudo bash uninstall.sh` first: its polkit rule in `/etc` would override the packaged one.

To build one of this source with Docker: `bash packaging/build-package.sh docker ubuntu:26.04` (or `archlinux:base-devel`, `fedora:45`, `debian:13`). The result is in `dist/packages/<image>`.

### From source

`stable` has the last release. For the newest development state use `--branch dev`.

```sh
git clone --branch stable https://github.com/arabcian/centurion.git
cd centurion
sudo bash install.sh
```

The installer builds the Rust helpers and GUI, installs to `/usr` and sets up the desktop entries, policies and optional services. Local builds use native CPU tuning, LTO, PGO and hardening by default.

- LLVM/Clang: `sudo bash install-clang.sh` (requires clang; uses lld and llvm-profdata when available).
- Faster build: `sudo bash install.sh --no-pgo`. Portable build: add `--no-native`.
- Update from the same branch: `git pull --ff-only`, then run the installer again.
- Uninstall: `sudo bash uninstall.sh`. Settings, histories and logs stay; with `--purge` it asks about each group of them.
- Delete stored data at any time: `sudo centurion-purge` asks group by group; `--list` shows the groups with their tool and kind, and `--delete history,logs --keep games` picks by either. BIOS memory backups and system images are never deleted.

### Distribution packages

Repository packaging files are provided; their presence here does not imply publication in a distribution's official repository.

### Gentoo

The [centurion overlay](https://github.com/arabcian/centurion-overlay) has the releases and the stable branch as `sys-power/centurion`, and the dev branch as `sys-power/centurion-dev`; its README has the setup.

Without that overlay, copy [`packaging/gentoo/sys-power/centurion/`](packaging/gentoo/sys-power/centurion/) into your configured local Portage overlay. If you copied it as `centurion-experimental` before, unmerge that one first. Select USE flags in [metadata.xml](packaging/gentoo/sys-power/centurion/metadata.xml) (especially `acpi-call`, `diagnostics`, `ryzen-smu`, `nvidia`, `netguard`, `nettools`, `sensors` and `backup` as appropriate).

```sh
sudo emerge --ask =sys-power/centurion-2027.1.1   # the release; needs ~amd64
sudo emerge --ask =sys-power/centurion-9999       # the stable branch from git; needs **
```

Both need the keyword named above in `package.accept_keywords`, and install dependencies according to USE flags. They build with GCC; `USE=clang` builds with clang and lld (pulled in as build dependencies). `lto` works with both, `pgo` needs `clang`. External tools not available in the main Gentoo repository can be installed separately.

### Arch Linux (AUR)

Use the [PKGBUILD](packaging/arch/centurion-experimental-git/) for `centurion-experimental-git` (live source of the dev branch; replaces `centurion`). Review dependencies and optional dependencies in the PKGBUILD; from its directory, run `makepkg -si` as a regular user.

### Fedora (COPR)

Use [`packaging/fedora/centurion-experimental.spec`](packaging/fedora/centurion-experimental.spec) and the source archive generated by `bash make-dist.sh`. The archive vendors Rust crates for offline package builds.

### Packaging for another distribution

Build from source, or package the common layout with [`packaging/install-files.sh`](packaging/install-files.sh) and a staging `DESTDIR`. The GUI's `CENTURION_HELPER_DIR` must match the installed helper directory.


### Upgrading from Legion Power Manager (LPM)

Centurion is the successor to LPM. Install **over** the old installation; do not uninstall first. The source installer migrates configuration, profiles, logs, service enablement and legacy game hooks. Close Steam before migration and log out/in afterwards.

### After installing

1. Log out and back in, then launch **Centurion** from your application menu (or run `centurion --window`).
2. Use the **Setup wizard** to review detected hardware, choose backups, scenes, game integration, notifications and optional services.
3. Open **Home → Device info…** to review the recognized model and capabilities.
4. Keep boot-time tuning disabled until you have tested the settings on your machine.

[Getting started](docs/TUTORIAL.md) ([Türkçe](docs/TUTORIAL_TR.md)) · [First ten minutes in the Handbook](docs/HANDBOOK.md#1-first-ten-minutes)

## Supported hardware

Centurion is developed primarily on the **Lenovo Legion Pro 7 16AFR10H (Ryzen 9 9955HX3D, RTX 5080 Laptop GPU)**. Intel Legion support has also been checked on a Core Ultra 7 255HX; that includes Intel undervolt writes.

The recognized model families include Legion, LOQ, IdeaPad Gaming, Legion Go, regional gaming variants and selected ThinkBook, Yoga, Slim and IdeaPad models.

- [Recognized machine types and firmware policy](crates/centurion-helpers/src/machine.rs)
- [Additional Lenovo model catalog](crates/centurion-helpers/src/additional_lenovo_models.inc)

Lenovo-specific writes are gated by hardware identity and interface discovery. Unknown/conflicting identities enter an inventory-only mode. Detected capabilities, not the model name alone, determine which features can be used. Some firmware controls require a verified BIOS layout; matching the DMI catalog is not proof of full functionality.

## Help improve Centurion and add your model

**Own a Lenovo laptop? Please send a hardware report, particularly if your model is not recognized or a feature is missing.** The collector is useful even before installing Centurion. Reports let the developer discover model-specific WMI/ACPI methods, firmware limits, drivers and kernel interfaces, improve detection, investigate regressions and build a more accurate model whitelist.

An installed Centurion has it as `centurion-collect`, with the same options. For the newest version use the [collector script](lpm-collect.sh) from a repository checkout:

```sh
# Collect a full hardware report (recommended for adding a model)
sudo bash lpm-collect.sh
```

If you have not cloned the repository yet, use the clone commands in [From source](#from-source). The script uses Python 3 and standard Linux utilities; installing ACPICA's `iasl` enables filtered ACPI disassembly when run as root. Additional tools such as `lspci`, `lsusb`, `rdmsr` and `ryzenadj` expand the available evidence. On Gentoo, an interactive root run can offer to install missing collector packages with Portage; consent is required.

| Mode | Command |
| --- | --- |
| Full hardware/interface report | `sudo bash lpm-collect.sh` → `lpm-hardware.tar.gz` |
| Tuning-only report | `sudo bash lpm-collect.sh --tuning-only` → `lpm-tuning.tar.gz` |
| Compact capability report (no root) | `bash lpm-collect.sh --share -o .` → compressed JSON |
| Live session monitor | `bash lpm-collect.sh --monitor --interval 10` → local HTML + SQLite history; stop with Ctrl-C |
| Gentoo: explicitly install missing collector packages | `sudo bash lpm-collect.sh --install-deps` |
| Skip package installation offers | `sudo bash lpm-collect.sh --no-install-deps` |

The full report is best for new-model development; the compact `--share` mode is more limited. `--gpu-active` adds direct NVIDIA queries and may wake the GPU. Use `-o DIRECTORY` (an existing directory) to choose where an archive is saved.

> **Privacy:** the collector uses best-effort data minimization. Raw firmware tables and unfiltered AML/SMBIOS are not exported; ACPI code is disassembled locally and filtered to preserve useful method logic and interface identifiers while redacting sensitive data. Collection does not write hardware settings or load modules, and reports are not automatically uploaded. No filter can guarantee removal of every OEM identifier or encoded value: inspect the archive (including `privacy.txt`) before sharing. Filtered ASL is for analysis, not recompilation.

Open a [GitHub issue](https://github.com/arabcian/centurion/issues/new) with the reviewed archive, machine type, BIOS/kernel version, and a short note about working and missing features. You do not need to supply your serial number, hostname or account details. A report helps enable support; physical hardware validation is still needed before marking a control as tested.

### Hardware session monitor

The monitor records fan speeds, CPU temperatures, GPU limiting counters where readable, battery history and kernel interface changes. Open its printed local HTML report and refresh it; compare runs before and after a kernel update.

## Safety model

- **Validated Rust helpers and model checks:** privileged requests are restricted by supported paths, hardware capabilities, ranges and readback.
- **Unlock and authorization:** read-only inventory and approved presets are separate from new writes. Many new tuning writes require the GUI's PIN unlock; set/change the PIN and sensitive persistent operations require administrator authorization. Local active `wheel`/`sudo` users may run permitted helpers without a password; other requests follow polkit.
- **Approval-based automation:** scenes, game hooks and boot presets reuse approved values. Review stale preset approvals after updates. Persistent configuration, boot-preset changes, firmware writes and backups require the administrator password; network guard rule changes also require authorization.
- **Recovery:** trial apply and rollback for supported curve controls, Boot Guard to pause automatic settings after an early crash, safe-mode reset, pressure guard for tuning and saved configuration backups. Recovery is not a guarantee against firmware or hardware damage.
- **Auditability:** hardware writes are recorded in `/var/log/centurion/writes.log`; Console and Scene Execution Log expose commands, results and failures.

## Quick start

- **Everyday power:** choose a profile on Home or in the tray.
- **One-click configuration:** Scenes → capture current settings, edit and approve a scene; assign it to AC/battery or a game.
- **Performance:** Optimizations → choose a preset or run Autotune, review changes, then apply them.
- **CPU/GPU curves:** establish a baseline, make small changes in a trial, run stability tests and save only tested profiles.
- **Troubleshooting:** open Health Center → System Overview / Diagnostics; follow the reported evidence before applying fixes.
- **Lighting:** choose a hardware profile, live effect or Resource Reactive indicators.
- **Back up first:** Health → Backups → Centurion configuration.

## Optimizations, Autotune, calibration

Manual tuning covers CPU/CCD/NUMA, EEVDF and other scheduler controls, memory and swap, I/O and filesystems, TCP/network, device and power management. Experimental sched_ext lifecycle support can select a compatible scheduler and mode; real-hardware acceptance remains pending. Many specialized manual rows are deliberately excluded from automatic tuning.

**Autotune** proposes goal-based settings for power saving, gaming, throughput or desktop responsiveness. It weighs latency, throughput, power, memory and stability against a baseline. Nothing is applied until you approve the result.

**Calibration** measures your own hardware and builds a machine signature for better recommendations. Review coverage, quality, uncertainty, effects and verification history in the Calibration reports. Verify a complete preset independently and use matched real-game A/B frame-time logs to check whether it actually helps.

```sh
centurion-autotune gaming
centurion-autotune audit
sudo centurion-calibrate --budget 15
centurion-calibrate --show --json
```

Pause Scenes and return to boot-guard defaults before calibration; keep power/thermal conditions consistent. More: [Autotune and calibration](docs/AUTOTUNE.md).

## Health suite

Health Center is a diagnostic and administration workspace, not just a sensor display.

- **50 guided read-only checks** plus review and reporting workflows: incident correlation, pre-crash evidence, boot comparisons, driver/firmware changes, kernel regressions and fix verification.
- **Hardware health:** CPU/GPU/DRAM stability tests, SMART/NVMe and PCIe reliability, memory pressure, OOM and leak clues, USB and filesystem health.
- **Power & thermal:** suspend/resume, wake sources, battery drain and adapter stability, dGPU residency, power limit changes, fan response and cooling baseline tests.
- **Runtime & system tools:** scheduler/IRQ placement, I/O and latency measurements, display EDID/HDR/VRR, Wi-Fi, PipeWire XRUN diagnostics, kernel settings and searchable interpreted reports. Selected administrative fixes can be applied with authorization.
- **Network protection:** live connections, nftables firewall, IP blacklist, Wine/.exe guard, open ports, connection logs and network lookup tools.
- **Maintenance:** alerts and history, searchable console, configuration and system-image backups, optional incremental/encrypted backups, verification and restore.

Reports distinguish unavailable evidence from healthy results. Selected histories are sampled locally by the user-session health collector and, if enabled, the boot recorder; the application does not upload them. The collector also records while the window is closed (process names among it); Health Center → Background Record… turns that off or deletes the record.

Details: [Health Center](docs/HEALTH_CENTER_FEATURES.md) · [Health diagnostics](docs/HEALTH_DIAGNOSTICS.md)

## Command-line tools

| Command | Purpose |
| --- | --- |
| `centurion --window` / `--version` / `--simulate` | Open GUI, report version or explore fixture-based simulation |
| `nvcurve` | NVIDIA V/F curves, profiles and sensors |
| `centurion-gamemode` | Game hooks, scene/preset switching, restore and overlay |
| `centurion-autotune` / `centurion-calibrate` | Recommendations, audits, measurements and verification |
| `centurion-cpustress` / `centurion-gpustress` / `centurion-cooltest` | CPU, memory, GPU and cooling tests |
| `centurion-intel-uv` | Intel undervolt operations |
| `centurion-display` | Display mode, brightness and audio controls |
| `centurion-netguard` | Network guard service and lookups |
| `centurion-purge` | Delete stored data, chosen by tool or by kind (settings, history, logs…) |
| `centurion-safe-mode` | Attempt to restore safe runtime settings |
| `centurion-export` | Prometheus/MQTT metrics, including supported headless metrics |

Usage and examples: [CLI cheat sheet](docs/HANDBOOK.md#10-command-line-cheat-sheet).

## D-Bus API

When the GUI runs, the session bus service `com.centurion.Centurion` at `/com/centurion/Centurion` provides scenes, power profiles, sensor values, health summaries/events and change signals. Use it in scripts or integrations such as KDE Connect, Stream Deck, Home Assistant or Grafana (via the optional `centurion-export` tool). See the [Handbook](docs/HANDBOOK.md#10-command-line-cheat-sheet).

## Boot services

Enable only what you need, after testing and approving its settings.

| Service | Purpose |
| --- | --- |
| `centurion-boot-guard` | Crash protection and boot evidence (recommended) |
| `centurion-tune` | Approved boot tuning preset |
| `nvcurve-autoload` | Default NVIDIA curve |
| `centurion-intel-uv` / `centurion-intel-uv-daemon` | Intel settings at boot/resume or AC switching |
| `centurion-netguard` | Network protection |
| `centurion-calibrate-boot` | Scheduled calibration at boot |

```sh
sudo rc-update add centurion-boot-guard boot           # OpenRC
sudo systemctl enable centurion-boot-guard.service   # systemd
```

Use the command that matches your init system. The wizard shows relevant service commands.

## Troubleshooting

| Symptom | Where to start |
| --- | --- |
| Missing tab or control | Check [Requirements](#requirements), Device info and firmware capability detection. [Send a model report](#help-improve-centurion-and-add-your-model) if an interface is missing. |
| Instability after tuning | Restore originals/reset curves; use `centurion-safe-mode` if appropriate. Review Boot Guard and Health events before resuming automation. |
| Battery drains on AC, GPU fails to sleep, resume fails | Health Center → Power & Sleep, adapter stability, dGPU power and boot history. |
| Firmware write fails or reverts | Check the running driver, BIOS qualification and `/var/log/centurion/writes.log`. |
| Privilege error | Confirm the polkit agent, active local session, admin group, PIN and preset approvals. |
| Game scene does not restore | Inspect Scenes → Execution Log and game-hook configuration. |

More: [Handbook](docs/HANDBOOK.md) · [GitHub issues](https://github.com/arabcian/centurion/issues).

## Language

English and Turkish are supported; untranslated strings fall back to English.

## Tests

```sh
cargo test --workspace
cmake -S gui -B gui/build
cmake --build gui/build
ctest --test-dir gui/build --output-on-failure
```

All CI checks on your own computer, without root: `scripts/ci-local.sh`. To test several pull requests in one round,
merged into `dev` in a worktree of their own: `scripts/ci-local.sh --prs 71 72`. `--base stable` uses the last release instead.

CI includes Rust and GUI checks. Passing software tests does not qualify a hardware write on a new model. How to help: [CONTRIBUTING.md](CONTRIBUTING.md). Security problems: [SECURITY.md](SECURITY.md).

## How it works

| Directory | Role |
| --- | --- |
| `gui/` | Qt 6 GUI, tray, system tools and diagnostics |
| `crates/centurion-helpers/` | Rust hardware helpers, safety policy, tuning, calibration, game hooks and network tools |
| `crates/nvcurve/` | NVIDIA V/F core and CLI |
| `crates/centurion-spectrum/` | Keyboard protocol |
| `crates/centurion-cpustress/`, `crates/centurion-gpustress/` | Stability tools |
| `packaging/` | Installation, polkit, services and distribution recipes |
| [`docs/`](docs/) | [Handbook](docs/HANDBOOK.md), [technical reference](docs/TECHNICAL.md), [Ryzen trials](docs/RYZEN_TRIALS.md), [Autotune](docs/AUTOTUNE.md) and further documentation |

User profiles and settings are stored locally, mainly in `~/.config/centurion/`, `~/.config/ryzen-curve-optimizer/` and the XDG data/state directories. System presets, calibration and logs use `/etc/centurion/`, `/etc/nvcurve/`, `/var/lib/centurion/` and `/var/log/centurion/`.

## Credits and inspiration

Centurion is an independent Rust/C++ implementation. Thanks to [Lenovo Legion Toolkit](https://github.com/LenovoLegionToolkit-Team/LenovoLegionToolkit), [LenovoLegionLinux](https://github.com/johnfanv2/LenovoLegionLinux), [legion-spectrum-control](https://github.com/alstergee/legion-spectrum-control), Linux kernel Lenovo WMI/IdeaPad driver developers, RyzenAdj, ThrottleStop, intel-undervolt, throttled, LACT and TLP for hardware knowledge, protocols and inspiration. Special thanks to Bartosz Cichecki and the LLT contributors for their model and lighting references.

Third-party notices: [NOTICE](NOTICE).

## License

Copyright © 2026 arabcian. Free software under the **GNU General Public License v3.0 or later** — see [LICENSE](LICENSE). No warranty; see [DISCLAIMER.md](DISCLAIMER.md).
