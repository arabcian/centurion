#pragma once
// Health → Investigations (H01–H18): each turns records Centurion already keeps (boot history, the saved
// kernel logs, the sleep log, CO Search records, the flight recorder) into a diag::Report. The report
// functions take their inputs as arguments so they can be tested with fixtures; the *FromSystem helpers
// read the real files. Read-only: nothing here writes hardware or kernel state.
#include "diagreport.h"
#include "diagsources.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

namespace advanceddiagnostics {

/// P(X >= k) for X ~ Binomial(n, p): how surprising k of n events falling on one side is when that side
/// had a share p of the exposure. Small = the side with k really has the higher rate.
double upperTail(int k, int n, double p);

// H01. `boots`: health-reader "boots" (newest first). `legacy`: the GUI-sampled version file of the earlier
// release ({"boots": {boot_id: {kernel, nvidia, bios}}}), used for boots the boot guard did not record.
diag::Report bootRegression(const QJsonArray &boots, const QJsonObject &legacy, const QJsonObject &current);
QJsonObject currentVersions();
QJsonObject legacyVersions();

// H06. health-reader "nvme_deep".
diag::Report nvmeHealth(const QJsonObject &nvme);
/// "Invalid Field in Command" for status 0x2002 (phase bit already shifted out, as nvme-cli prints it).
QString nvmeStatus(quint64 statusField, bool *mediaError = nullptr);

// H10. Saved kernel-log lines (warnings and worse). `present`: USB port path → product name now.
diag::Report usbStability(const QList<diagsrc::LogLine> &kernel, const QHash<QString, QString> &present);
QHash<QString, QString> usbPresent();

// H12.
struct SleepInputs {
    QJsonObject stats;              // /sys/power/suspend_stats: name → value
    QList<QJsonObject> sleeps;      // /var/log/centurion/sleep.log, oldest first
    QList<QJsonObject> died;        // /var/log/centurion/sleep-failed.log
    QString inflight;               // /var/lib/centurion/sleep-inflight
    QString currentBoot, memSleep;  // boot_id, /sys/power/mem_sleep
};
SleepInputs sleepInputsFromSystem();
diag::Report sleepMatrix(const SleepInputs &in, const QJsonArray &boots);

// H13. `guardsValid`: the guard file is absent or readable (an unreadable one must not read as "no guards").
struct CoRecords {
    QJsonObject session;  bool sessionPresent = false;
    QJsonArray guards;    bool guardsValid = true;
    QJsonArray history;
    QString bios;
};
CoRecords coRecordsFromSystem();
diag::Report coCrossLink(const CoRecords &co, const QJsonArray &boots, const QJsonObject &evidence);

// H15.
diag::Report flightCoverage(const QJsonArray &boots);

// H16. `evidence`: health-reader "diagnostics" (its "xid" list); `activeQuery`: nvidia-smi -q -d ECC,… text
// when the user asked for it.
diag::Report gpuMemory(const QJsonObject &evidence, const QStringList &gpus, const QString &activeQuery);
/// NVIDIA display controllers now: "0000:01:00.0 · NVIDIA GeForce RTX … · runtime suspended".
QStringList nvidiaGpus();

// H17: classified events from health.log with their private status and note.
inline constexpr int IncidentNoteLimit = 400;     // notes in incident-notes.json
inline constexpr int IncidentListLimit = 400;     // newest incidents listed
inline constexpr int IncidentArchiveLimit = 5000; // notes in incident-notes-archive.json
struct Incident {
    diagsrc::LogLine line;
    QString status, note, edited;
    bool reviewed = false;     // "reviewed" is kept apart from the status and from the event's severity
    QString family;            // errorSignature()
    QString device;            // incidentDevice(); empty when the record names none
    QString reopenedFrom;      // the resolved incident of the same family and device this one reopens
    QString previousNote;      // that incident's note
};
/// Newest first, at most IncidentListLimit.
QList<Incident> incidents(const QList<diagsrc::LogLine> &events, const QJsonObject &notes);
QJsonObject incidentNotes();
/// Copies the event of every note that has no copy yet into the note store, so the incident stays listed after
/// its log line is gone (cleared or rotated away). Empty = done, else the reason.
QString keepIncidentEvents(const QList<diagsrc::LogLine> &events);
/// Notes whose line is not in `events`, as lines again, oldest first: from the kept copy, or (notes of earlier
/// releases, only those with a text or a status of their own) with just the time they were last changed.
QList<diagsrc::LogLine> lostIncidentEvents(const QList<diagsrc::LogLine> &events, const QJsonObject &notes);
QJsonObject incidentNote(const QString &key);
int incidentNoteCount();
/// Keeps the "reviewed" mark. Empty = saved, else the reason.
/// `verify` (feature 6): the configuration when the incident was set to Monitoring or Resolved; kept while it stays
/// in one of those, so the fix can be checked later (healthcenter HC06). Dropped when it goes back to New / Investigating.
QString saveIncident(const QString &key, const QString &status, const QString &note, const QJsonObject &verify = {}, const QJsonObject &event = {});
QString deleteIncidentNote(const QString &key);
/// Moves every Resolved note to incident-notes-archive.json (bounded, oldest dropped first).
QString archiveResolvedIncidents(int *moved);
/// Marks incidents reviewed (or not) without touching their status or note.
QString setIncidentsReviewed(const QStringList &keys, bool reviewed, const QHash<QString, QJsonObject> &events = {});
// Feature 7: error families. The text without what changes between occurrences (PIDs, process names,
// addresses, timestamps, queue tags); the raw record is never changed.
QString normalizedMessage(QString text);
/// "<kind>:<10 hex>": the same fault on any boot, device or process.
QString errorSignature(const diagsrc::LogLine &line);
/// The device a record names (PCI address, nvme0, sda, usb 1-2), or empty.
QString incidentDevice(const diagsrc::LogLine &line);
QStringList incidentStatuses();
/// "<boot>/<seq>" with the full boot_id UUID or, for lines of earlier releases, its first 8 hex digits.
bool validIncidentKey(const QString &key);

// H18: the category's checks merged into one report.
/// `shortLabel`: a few words for a button ("GPU / display").
struct TriageCategory { QString key; const char *label; QStringList checks; const char *shortLabel; };
QList<TriageCategory> triageCategories();
/// B10: how one check of a triage ended. Only Completed and Problem checks examined their part.
enum class TriageOutcome { Completed, Problem, Unreachable, Failed };
TriageOutcome triageOutcome(const diag::Report &check);
diag::Report triage(const QString &label, const QList<diag::Report> &checks);

// S04 helper, kept for the PCIe pages: the "TOTAL_ERR_COR: 14" line of an aer_dev_* file.
QString aerTotal(const QString &text, const QString &counter);

}  // namespace advanceddiagnostics
