# Health Center (HC01–HC55)

Checks that relate what Centurion already records. They are listed under Health → Investigations, grouped into
Incidents, Diagnostics, Hardware Health, Power & Sleep, History and Maintenance. Every check is read-only: none writes a
kernel or firmware setting, starts a hardware test, or wakes a runtime-suspended NVIDIA dGPU (no NVML or nvidia-smi).
A check that cannot read its source says so; it never reports "no problem" for data it did not see.

Code: `gui/src/healthcenter*.{h,cpp}` (reports, Qt Core only), `gui/src/healthsampler.{h,cpp}` (background samples),
`gui/src/monitorstatus.{h,cpp}` (collection status). Tests: `gui/tests/healthcenter_test.cpp`.

## Checks in Investigations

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
- Overview shows one coverage line (HC05 / HC52).

## Local records

`hc-<name>.json` in the Centurion data folder, each bounded: incident-snapshots (40), stable-reference, last-check,
pressure-ring (1 h of 10 s samples), rss-history (1 day), fs-usage (every 6 h, 240), thermal-trend (by day),
power-limits, aer-history (30 boots), driver-bindings (20 boots), sleep-diffs (30), maintenance, presets (20).
The sampler runs only while the GUI runs; checks that depend on it show the period they cover.

## Code findings B1–B10

B1 incident keys accept full boot UUIDs (old 8-character keys still match) · B2 the kernel scan pages instead of
dropping events past 300 · B3 `/dev/kmsg` overruns (EPIPE) are reported as lost records · B4 backup age counts only
recognised archive names, with the verified file identity · B5 / B6 reports and the event timeline are built off the GUI
thread, stale results are dropped · B7 note store fill level, delete and archive · B8 reviewed state and level are kept
apart on the Overview · B9 health.log format 2 keeps structured fields (old lines still read) · B10 Guided Triage lists
completed, failed and unreachable checks separately.

Not validated on hardware: the reports are tested on fixtures.
