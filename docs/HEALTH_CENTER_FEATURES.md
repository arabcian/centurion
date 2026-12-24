# Health Center (HC01–HC55)

Checks that relate what Centurion already records. They are listed under Health → Diagnostics → Guided checks, grouped into
Incidents, Diagnostics, Hardware Health, Power & Sleep, History and Maintenance. Checks read hardware state without
changing settings or starting hardware tests. Session display probing is skipped unless every detected NVIDIA GPU is
runtime-active. NVIDIA readings that require a vendor tool are outside Health Center's collection scope.

Code: `gui/src/healthcenter*.{h,cpp}` (reports, Qt Core only), `gui/src/healthsampler.{h,cpp}` (background samples),
`gui/src/monitorstatus.{h,cpp}` (collection status). Tests: `gui/tests/healthcenter_test.cpp`.

## Finding a report

| Where | When to use it |
| --- | --- |
| System Overview | Read the current status. Unreviewed warnings open with their recommended actions. Expand **Check details** for coverage, temperature and report export. |
| Diagnostics → Guided checks | Pick a symptom for a read-only investigation. Use the group selector for the incident notebook, special checks, the six groups below or saved presets. |
| Diagnostics → This boot | Scan once, then select a component or jump to the next finding. A shared filter applies to all 13 reports. |
| Diagnostics → Live measurements | Pick a topic and choose **Measure now** or **Every 5 s** where available. **More actions** contains the optional traces, SSD counters, kernel baseline and packet loss probe. |
| Diagnostics → Boot history | Review shutdowns, compare boots, inspect kernel logs and export results. Expand **Recording options** for recorder settings and pstore management. |
| Events & Alerts | Inspect a logged event, its timeline and possible next steps. |
| System Tools | Search or expand a category. Selecting the star saves a favorite without opening the tool. |

The existing targets `page:investigations`, `page:evidence`, `page:runtimehealth` and `page:boot` address the four Diagnostics tabs. Previous favorites and the saved Health page keep their keys.

## System Information

`page:sysinfo` (Health → Start) shows what the computer is, one card per area. `systeminfo.cpp` reads sysfs, procfs and pci.ids on a worker
and starts no program: a sleeping dGPU is described by the identifiers the kernel keeps in memory. File system sizes are asked only for
local block devices, because a network mount can block. Rows marked `local` (addresses) are left out of *Copy All*.

## Check groups

| Section | Codes |
| --- | --- |
| Incidents | HC01 event correlation, HC02 pre-crash records, HC03 recurring faults, HC07 error families, HC12 GPU recovery timeline, HC46 unified incident view |
| Diagnostics | HC05 coverage, HC52 monitoring status, HC06 fix verification, HC09 evidence strength, HC17 power manager conflicts, HC19 NVIDIA component versions, HC30 Wayland / display, HC31 Vulkan manifests, HC36 services, HC38 system clock |
| Hardware Health | HC20 memory pressure, HC21 OOM scope, HC22 zram, HC23 leak suspects, HC24 NVMe trends, HC25 storage stalls, HC26 file system forecast, HC27 PCIe AER history, HC28 memory error context, HC16 CPU clock, HC32 USB disconnects, HC33 IRQ / latency, HC34 audio XRUNs, HC35 driver bindings, HC51 device identity, HC40 fan response, HC44 sensor reliability, HC42 battery capacity confidence |
| Power & Sleep | HC10 power limits, HC11 throttling reasons, HC13 before / after sleep, HC14 GPU power state residency, HC15 dGPU wake-ups, HC18 adapter stability, HC43 sleep drain |
| History | HC04 last stable reference, HC47 changes since last check, HC29 kernel regression, HC37 firmware changes, HC55 30 / 30-day comparison, HC39 passive cooling trend, HC41 thermal resistance |
| Maintenance | HC45 maintenance log, HC53 verified backups |

## Elsewhere

- HC08 reopen: the incident notebook links a recurrence of a resolved family on the same device to the earlier note.
- HC48 review: mark one incident, the selected incidents or a whole family reviewed (status and note are kept).
- HC49 grouping: alerts after the first are collected for 5 minutes and sent as one; a higher level is sent at once.
- HC50 incident report: "Open full report" in the notebook; Copy / Save uses the existing preview and masking.
- HC54 presets: "Save preset…" stores up to 12 read-only checks that run together.
- System Overview → Check details shows coverage (HC05 / HC52).

## Local records

`hc-<name>.json` in the Centurion data folder, each bounded: incident-snapshots (40), stable-reference, last-check,
pressure-ring (1 h of 10 s samples), rss-history (1 day), fs-usage (every 6 h, 240), thermal-trend (by day),
power-limits, aer-history (30 boots), driver-bindings (20 boots), sleep-diffs (30), maintenance, presets (20).
The existing boot-guard service samples pressure, IRQ and the platform profile every 10 seconds. It keeps six hours
of pressure samples and 200 profile changes. It records space and inode usage on local filesystems every six hours
and retains up to 240 snapshots. The GUI supplies pressure and filesystem samples if the service data is unavailable.
Process RSS for HC23, power limit changes for HC10 and PipeWire error counters for HC34 are also sampled by
`centurion-health-collector`, which XDG autostart starts in each desktop session with the user's rights, so these
histories continue while the window is closed. The window and the collector share `hc-rss-history.json`,
`hc-power-limits.json` and `hc-audio-errors.json`, each under its own lock. Process samples are saved at most once per
nine minutes; `/proc` entries the user cannot read (another user's processes under `hidepid`) are skipped, and a reused
PID with a new start time is a new process. Power limits are read every five minutes and saved only when they change.
PipeWire is sampled every five minutes (at most once per 4.5 minutes for the same graph), and HC34 shows counter
increases with nearby CPU pressure and USB audio log messages when available.

HC43 also uses the USB and Thunderbolt inventory taken before suspend by `centurion-sleep-log`. Device groups use
bus IDs and ports, without device serial numbers. Older sleep records still contribute to mode, duration and GPU
groups. HC21 reads recent journal records for systemd-oomd and earlyoom and falls back to readable earlyoom/syslog
messages for earlyoom. HC39 and HC41 use an explicitly labelled hwmon ambient or inlet sensor when paired samples
meet the report's minimums.

## Code findings B1–B10

B1 incident keys accept full boot UUIDs (old 8-character keys still match) · B2 the kernel scan pages instead of
dropping events past 300 · B3 `/dev/kmsg` overruns (EPIPE) are reported as lost records · B4 backup age counts only
recognised archive names, with the verified file identity · B5 / B6 reports and the event timeline are built off the GUI
thread, stale results are dropped · B7 note store fill level, delete and archive · B8 reviewed state and level are kept
apart on the Overview · B9 health.log format 2 keeps structured fields (old lines still read) · B10 Guided Triage lists
completed, failed and unreachable checks separately.

## Verification

`ctest -R '^healthcenter$'` runs the fixture checks. `python3 gui/tests/tur30_sleep_hook_test.py` exercises the shipped
sleep hook with synthetic sysfs and a wake source. For hardware verification on an NVIDIA hybrid laptop, record the
GPU's `power/runtime_status` before and after each report and confirm it stays suspended. `gui/tests/live/` (built on
its own) runs the reports one at a time, samples the status and `runtime_active_time` during each, and repeats a run
that woke the GPU. Check HC13 and HC43 after
a real sleep, and HC18 after an adapter change. HC30 and HC34 need a live compositor and PipeWire session to verify
the installed command versions. Checking kernel log pagination and overruns requires a readable real `/dev/kmsg`.
