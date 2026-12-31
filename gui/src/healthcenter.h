#pragma once
// Health Center checks HC01–HC55 (docs/HEALTH_CENTER_FEATURES.md): reports that relate measurements Centurion
// already takes, show what the collection could and could not cover, and keep the result reachable from the
// existing Investigations page. Every report is built from a Sources value, so tests run on fixtures; the
// *FromSystem readers fill it from the real files. Read-only towards hardware: nothing here writes a kernel
// or firmware setting, wakes a sleeping dGPU (no NVML / nvidia-smi while it is suspended) or starts a test.
// Qt Core only; safe to call off the GUI thread.
#include "diagreport.h"
#include "diagsources.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace healthcenter {

// ── Registry ─────────────────────────────────────────────────────────────────────────────────────────────

/// Investigations combo sections (the layout of the proposal: Incidents, Diagnostics, Hardware Health,
/// Power & Sleep, History, Maintenance).
enum class Section { Incidents, Diagnostics, HardwareHealth, PowerSleep, History, Maintenance };
struct Feature {
    const char *code;     // "HC01"
    const char *name;     // untranslated, context "healthcenter"
    Section section;
    bool needsBoots;      // asks health-reader for "boots"
    bool needsEvidence;   // asks health-reader for "diagnostics"
};
const QList<Feature> &features();
QString sectionName(Section s);
bool isFeature(const QString &code);
/// The health-reader operations a feature needs.
QStringList opsFor(const QString &code);

// ── Sources ──────────────────────────────────────────────────────────────────────────────────────────────

/// One flight-recorder ring as flightrec::parseRing returns it ({boot, interval, samples}); empty when missing.
struct Sources {
    qint64 now = 0;                       // seconds since the epoch
    QString root;                         // prefix for sysfs / procfs paths (tests: a fake tree)
    QString currentBoot;                  // full boot_id
    QList<diagsrc::LogLine> events;       // health.log (classified events), oldest first
    QList<diagsrc::LogLine> kernel;       // kernel.log (warnings and worse), oldest first
    QJsonArray boots;                     // health-reader "boots" (newest first); empty when not fetched
    bool bootsFetched = false;
    bool bootsRequested = false;          // the check asked for boot history (coverage lists it only then)
    QJsonObject evidence;                 // health-reader "diagnostics"
    QJsonObject flight, flightPrev;       // flight.ring, flight-prev.ring
    QList<QJsonObject> sleeps;            // sleep.log, oldest first
    QJsonObject stores;                   // Centurion's own records by name (see store())
    /// Read state of a store loaded from disk: "missing", "invalid" or "valid". A store a test or caller
    /// put into `stores` without an entry here counts as valid.
    QHash<QString, QString> storeState;
    QJsonObject current;                  // configSnapshot() now
    QJsonObject notes;                    // incident-notes.json "items"
    QHash<QString, QString> commands;     // optional command outputs ("pw-top", "kscreen-doctor", "systemctl:<unit>")
};

/// The local records the checks read and the samplers write, under diagsrc::dataDir() unless noted:
/// incident-snapshots, stable-reference, last-check, pressure-ring, rss-history, fs-usage, thermal-trend,
/// power-limits, aer-history, driver-bindings, sleep-diffs, maintenance, presets; and the files other pages
/// keep: smart (smart.json), battery (battery.json), cooling (cooling.json), dgpu (dgpu.json).
QString storePath(const QString &name);
QJsonObject loadStore(const QString &name);
/// Like loadStore, and tells a missing file ("missing") from an unreadable or corrupt one ("invalid").
QJsonObject loadStore(const QString &name, QString *state);
/// Atomic, owner-only. Empty = saved, else the reason. Refuses to replace an unreadable existing store.
QString saveStore(const QString &name, const QJsonObject &o);

/// Reads what `code` needs (all of it for an empty code) from the real files.
Sources commonSourcesFromSystem(const QHash<QString, QJsonObject> &fetched);
Sources sourcesForCheck(const QString &code, const Sources &common);
Sources sourcesFromSystem(const QString &code, const QHash<QString, QJsonObject> &fetched);

/// Builds report `code` (HC01 … HC55) from the sources.
diag::Report report(const QString &code, const Sources &src);

// ── Shared building blocks (tested on their own) ───────────────────────────────────────────────────────

/// Feature 9: how much a finding rests on. Strong / Moderate / Weak, with the basis in words.
struct Evidence { int score = 0; QString grade, basis; };
Evidence evidenceStrength(double coverage, int samples, qint64 gapSeconds, bool sameDevice, bool sameBoot);

/// A local wall time ("yyyy-MM-dd HH:mm:ss") of a saved log line as seconds since the epoch; 0 when invalid.
qint64 lineTime(const diagsrc::LogLine &l);

/// The configuration a check compares: versions, boot parameters (redacted), power profile, governor, EPP,
/// NVIDIA modeset, and the PCI devices (vendor:device, no serials).
QJsonObject configSnapshot(const QString &root = {});
/// "field: before → after" for every differing field of two snapshots; lists compare as sets.
QStringList configDiff(const QJsonObject &before, const QJsonObject &after);

/// Feature 1: events of one boot closer than `windowS` form a cluster; each cluster with more than one
/// kind is a candidate explanation.
struct Cluster { QString boot; qint64 start = 0, end = 0; QList<diagsrc::LogLine> lines; };
QList<Cluster> clusters(const QList<diagsrc::LogLine> &lines, qint64 windowS);

/// Feature 26: least-squares slope (units per second) and intercept; false when fewer than 3 points or no spread.
bool linearFit(const QList<QPair<double, double>> &points, double *slope, double *intercept);

/// Feature 2: the flight samples of `ring` between `from` and `to` (seconds since the epoch).
QJsonArray samplesBetween(const QJsonObject &ring, qint64 from, qint64 to);

// ── Samplers (healthsampler.cpp calls these; pure over `root`) ─────────────────────────────────────────────

/// Whether centurion-health-collector samples (gui.ini, health/collect_in_background; on unless turned off). The
/// window samples in any case while it runs.
bool collectInBackground();
/// False when the setting could not be saved.
bool setCollectInBackground(bool on);
/// Deletes the records the collector keeps (rss-history, power-limits, audio-errors); returns the files that stayed.
QStringList deleteCollected();

/// Samples the user's PipeWire graph and keeps counter increases in audio-errors (a bounded local record) under a
/// lock shared by the window and centurion-health-collector. Skipped (false) when PipeWire is not reachable, the
/// record is locked or unreadable, or the same graph was sampled less than AUDIO_SAMPLE_SPACING_S seconds ago.
constexpr qint64 AUDIO_SAMPLE_SPACING_S = 270;
bool sampleAudioErrors(const QString &boot, qint64 now);
/// PSI, memory, swap, zram, reclaim, major faults, interrupt and softirq totals now.
QJsonObject pressureSample(const QString &root = {});
/// The largest processes by RSS: {pid, start (clock ticks after boot), comm, rss_kb}.
QJsonArray processSample(const QString &root = {}, int top = 40);
/// Adds the 20 largest processes to rss-history ({t, boot: first 8 characters, procs}, the newest 144 samples) under
/// a lock shared by the window and centurion-health-collector. Skipped (false) when the record is locked, unreadable,
/// or already has a sample of this boot from the last PROCESS_SAMPLE_SPACING_S seconds.
constexpr qint64 PROCESS_SAMPLE_SPACING_S = 540;
bool sampleProcesses(const QString &boot, qint64 now, const QString &root = {});
/// Local, non-network file systems: {mount, type, size, used, inodes, iused}.
QJsonArray fsSample(const QString &root = {});
/// PCI and USB devices with their driver: {bus, addr, id, cls, driver}.
QJsonArray driverBindings(const QString &root = {});
/// fs-usage: adds a fsSample() ({t, fs}, the newest 240) when the newest sample is six hours old, from another clock
/// (later than now) or empty. An empty fsSample() is not saved. False when nothing was written.
bool sampleFilesystems(qint64 now, const QString &root = {});
/// aer-history: this boot's aerCounts() with its running time ({t, up, devices}), one entry per boot. Beyond 30 boots,
/// this boot and the 29 newest others with a valid time (0 < t <= now) are kept. False when nothing was written.
bool sampleAer(const QString &boot, qint64 now, const QString &root = {});
/// driver-bindings: this boot's driverBindings() ({boot, t, devices}), refreshed while it runs; the newest 20 boots.
bool sampleDriverBindings(const QString &boot, qint64 now, const QString &root = {});
/// What the firmware, the platform profile and the drivers report as power limits now (no dGPU wake-up).
QJsonObject powerLimitsSample(const QString &root = {});
/// Feature 10: keeps the last powerLimitsSample() in power-limits and adds {t, boot, what} for each change (the newest
/// 200), under a lock shared by the window and centurion-health-collector. False when nothing was written (no change,
/// locked or unreadable record).
bool samplePowerLimits(const QString &boot, qint64 now, const QString &root = {});
/// Per-device PCIe link and driver state, runtime PM, power limits and sensors: a sleep diff side.
QJsonObject sleepSide(const QString &root = {});

/// Feature 27: AER totals per PCI device now: {addr: {id, cor, nonfatal, fatal}}.
QJsonObject aerCounts(const QString &root = {});
/// Feature 10: "name: before → after" for every power limit that differs between two powerLimitsSample()s.
QStringList limitsDiff(const QJsonObject &before, const QJsonObject &after);
/// Feature 13: what differs between the two sides of one sleep (sleepSide before and after).
QStringList sleepDiff(const QJsonObject &before, const QJsonObject &after);

/// Appends `sample` to the array `key` of `store`, keeping at most `max` entries (oldest dropped).
void appendBounded(QJsonObject &store, const QString &key, const QJsonValue &sample, int max);

/// Feature 39/41: folds flight samples into per-day, per-power-bin temperature sums (thermal-trend store).
void foldThermal(QJsonObject &trend, const QJsonArray &samples);

/// Feature 49: whether a new alert of `severity` (0 warn, 1 error, 2 critical) for `family` is shown now,
/// given the last shown alert. Related alerts within `windowS` are summed up; a higher severity is shown.
struct AlertState { qint64 lastShown = 0; int severity = -1; QString family; int suppressed = 0; };
bool alertDue(AlertState &state, const QString &family, int severity, qint64 now, qint64 windowS = 300);

// ── Incident tools (features 2, 6, 46, 50) ─────────────────────────────────────────────────────────────────

/// Feature 2: keeps the flight samples around a critical event in incident-snapshots (bounded).
QString captureIncidentSnapshot(const QJsonObject &event, const QString &bootId);
/// Feature 6: records the configuration with a Monitoring / Resolved note, so the fix can be checked later.
QJsonObject verificationStamp(const QString &root = {});
/// Feature 46: one text with the explanation, kernel lines, flight samples, notes and related findings.
QString unifiedIncident(const diagsrc::LogLine &line, const Sources &src);
/// Features 46 and 50: the same as a report (configuration, kernel lines and sensor samples as tables), for the
/// report view and its preview / masking export.
diag::Report incidentExport(const diagsrc::LogLine &line, const Sources &src);

// ── Feature 47 / 4 / 45 / 54 records ───────────────────────────────────────────────────────────────────────

/// Saves the current configuration as "last checked" (feature 47).
QString markChecked();
/// Feature 4: saves the current configuration as the last stable reference when the running boot has
/// been up `minHours` with no error or critical event. True when saved.
bool maybeSaveStableReference(const QList<diagsrc::LogLine> &events, double uptimeHours, double minHours = 8);
/// Feature 45: a maintenance entry ("fans", "paste", "battery", "ssd", "other").
QString addMaintenance(const QString &kind, const QString &date, const QString &note);
QStringList maintenanceKinds();
/// Feature 54: saved sets of read-only checks.
struct Preset { QString name; QStringList codes; };
QList<Preset> presets();
QString savePreset(const Preset &p);
QString deletePreset(const QString &name);
/// The read-only checks a preset may contain (HC and H codes that need no confirmation).
QStringList presetCandidates();

// ── Overview summaries ───────────────────────────────────────────────────────────────────────────────────

/// Feature 5: "12 of 15 checks can run" and the ones that cannot.
struct Coverage {
    int running = 0, total = 0;
    QStringList blocked;
    struct Row { QString name; bool running = false; QString reason; };
    QList<Row> checks;  // all of them, with why one cannot run
};
Coverage coverage(const Sources &src);
/// Feature 47: the differences since the last check.
QStringList changesSinceCheck(const Sources &src);
/// What coverage() and changesSinceCheck() need, without the logs: for System Overview (worker thread).
Sources overviewSources(const QJsonObject &monitor);
/// One line for System Overview: "Diagnostic coverage: 9 of 11 checks can run … · 2 changes since the last check".
QString overviewLine(const Sources &src);

}  // namespace healthcenter
