#pragma once
#include "acdrain.h"
#include "diagreport.h"
#include "diagsources.h"
#include "dimmtemperatures.h"
#include <QDateTime>
#include <QJsonArray>
#include <QMap>
#include <QPair>
#include <QSet>
#include <optional>

namespace healthtesting {
struct PowerSample {
    QString boot, profile, supply;
    std::optional<double> watts;
};

/// Same boot, power source and profile, all of them known.
bool samePower(const PowerSample &a, const PowerSample &b);
PowerSample powerSample(const QString &root = {});
/// The battery repeats a reading (W) until its controller has a new one. These are the new ones, without the first: it
/// may average over what came before the capture. A capture needs MinReadings of them.
QList<double> newReadings(const QList<PowerSample> &samples);
constexpr int MinReadings = 5;

/// What Testing changed, from root's journal (centurion_helpers::testing_journal). Newest change first.
struct ChangeLog {
    QStringList active;    // can be restored now
    QStringList crashed;   // in effect when an earlier session ended unexpectedly
    QString crashedBoot;
    QList<QJsonObject> nvidia; // the saved driver overrides among them
};
ChangeLog changeLog(const QString &root = {});
/// The "results" of tune-helper testing_restore: the original value, the one set in Testing and the one read afterwards.
diag::Report restoreReport(const QJsonArray &results);

/// Latencies the user measured with another program, one number per line.
struct Workload {
    enum class Kind { Disk, Network, Frame, Other } kind = Kind::Disk;
    enum class Unit { Us, Ms, S } unit = Unit::Ms;
    QList<double> values;
    int invalid = 0; // lines that are no number
};
constexpr int MaxWorkloadLines = 10000;
QString workloadName(Workload::Kind kind);
/// Nothing = more than 1 MiB or MaxWorkloadLines lines.
std::optional<Workload> workload(const QString &text, Workload::Kind kind, Workload::Unit unit);

struct LinkRun {
    quint64 captureOrder = 0;
    QList<PowerSample> power;
    std::optional<PowerSample> closingPower;
    diag::Report report;
    QJsonObject start;
    QJsonObject snapshot;
    QString targetsError;
    std::optional<Workload> workload;
    qint64 windowMs = 0;
};

diag::Report pcieState(const LinkRun &run);
/// `judgePower` false leaves out the battery finding, for a caller with its own.
diag::Report pcieComparison(const LinkRun &a, const LinkRun &b, bool judgePower = true);
/// One automatic A-B-B-A run (TestingExperiment).
struct AbRun {
    QString setting, valueA, valueB;
    QList<QList<PowerSample>> blocks;  // A, B, B, A
    LinkRun a, b;                      // link readings around the first A block and around both B blocks
    QJsonArray latencyA, latencyB;     // health-reader disk_latency; empty when no NVMe drive is behind the setting
    QString latencyError;
    QString error;                     // why it ended early; empty = complete
};
diag::Report abReport(const AbRun &run);

/// The experiment journal: one record per finished A/B run, in the user's data directory. `write` is the run's
/// testing_write request. Runs with the same setting, values and profile are repeats of each other.
QJsonObject abRecord(const AbRun &run, const QJsonObject &write, const QString &root = {});
/// Every saved run, oldest first. `readable` false = the file exists but cannot be used.
QJsonArray savedRuns(bool *readable = nullptr);
/// Adds the record to `runs` and saves them. Empty = saved, else the reason; `runs` holds the record either way.
QString saveRun(const QJsonObject &record, QJsonArray &runs);
/// What the repeats of `record` in `runs` say together.
diag::Finding repeatFinding(const QJsonArray &runs, const QJsonObject &record);
diag::Report runJournal(const QJsonArray &runs, bool readable = true);
diag::Report latencyReport(const QJsonArray &disks);
/// NvmeLoad runs of this visit, oldest first; the findings are about the last one.
diag::Report nvmeLoad(const QJsonArray &runs);
diag::Report nvmeThermal(const QJsonObject &before, const QJsonObject &now);

/// One reading of a controller's own sensors. The kernel asks the drive for its SMART log at each of them.
struct NvmeSample {
    QDateTime at;
    QMap<QString, double> temps; // °C by the drive's own label: "Composite", "Sensor 1", …
    std::optional<double> readMb, writtenMb; // since boot
    qint64 suspendNs = -1;
};
/// A watch over one controller that starts no load.
struct NvmeRun {
    QString name;
    QMap<QString, double> limits;  // °C by label: each sensor's own limit, only a plausible one
    QList<NvmeSample> samples;
    QJsonObject before, after;     // health-reader "nvme_thermal" at both ends; empty = not read
    QString apstBefore, apstAfter; // latency tolerance, µs
    QJsonObject latency;           // the drive in health-reader "disk_latency", measured later with the same HCTM and APST values
};
constexpr int NvmeWatchIntervalMs = 10000, MaxNvmeRuns = 10;
NvmeSample nvmeSample(const QString &controller, const QString &root = {});
QMap<QString, double> nvmeLimits(const QString &controller, const QString &root = {});
QString nvmeTolerance(const QString &controller, const QString &root = {});
/// Every sensor read last is within 3 °C of where it started.
bool nvmeCooled(const NvmeRun &run);
/// The break before sample `i`: a sleep or missed readings.
bool nvmeGap(const NvmeRun &run, qsizetype i);
/// Gives the last watched run of each drive its latency: measured in the same boot with the same HCTM and APST values.
void attachLatency(QList<NvmeRun> &runs, const QJsonArray &disks, const QString &root = {});
/// What nvmeSettings() needs of the watched runs, kept across restarts: no temperature curve and no other drive.
QJsonObject saveNvmeRuns(const QList<NvmeRun> &runs);
QList<NvmeRun> savedNvmeRuns(const QJsonObject &saved);
/// Adds the temperatures of one watch to the report.
void nvmeCurve(const NvmeRun &run, diag::Report &out);
/// Adds what the watched runs, oldest first, say about HCTM and APST.
void nvmeSettings(const QList<NvmeRun> &runs, diag::Report &out);
QJsonObject nvidiaSnapshot(const QString &root = {});
/// Driver option changes saved in the Testing editor, by "NVreg_…" name, kept across restarts:
/// {before: the running value then, old / saved: Centurion's override ("" = none), boot, version}.
/// Returns `records` with this save added; a save that returns to the old override before it was loaded drops it.
QJsonObject nvidiaTrack(QJsonObject records, const QString &name, const QString &old, const QString &saved, const QJsonObject &snapshot);
/// `config`: tune-helper "nvreg_describe" (every modprobe.d and kernel command line source); empty = not read.
diag::Report nvidiaOptions(const QJsonObject &before, const QJsonObject &now, const QJsonObject &config = {}, const QJsonObject &records = {});

/// What is known about past sleeps, for the trials the user marked.
struct SleepEvidence {
    QList<QJsonObject> sleeps, died;   // sleep.log and sleep-failed.log, oldest first
    QString inflight, boot;            // "<boot> <time> <kind>" of a sleep without a resume; the current boot
    QList<diagsrc::LogLine> events;    // saved Xid and GSP events
    bool eventsRead = false;           // false: no saved event log, so "none" would be a guess
    struct Difference { qint64 before, after; QStringList text; };
    QList<Difference> differences;     // HC13
};
/// Sleep trials, oldest first: {t, boot, driver, kernel, gpu_mode, options, vram_mib, fail} when marked; then `state`
/// ("" waiting, "resumed", "refused", "lost", "unrecorded") with the matched sleep, its events and the user's `display`
/// answer ("ok" / "problem"). A trial takes the first sleep of its own boot after the mark; a result once found is kept.
QJsonArray sleepResolve(const QJsonArray &trials, const SleepEvidence &evidence);
void sleepTrials(const QJsonArray &trials, diag::Report &out);

/// GPU errors against GPU active time, one period per boot and set of driver options (T08). `now` is one reading: {t, boot,
/// boot_t, driver, kernel, recovery, logs, active_ms, cor, unc: totals since boot, absent when unreadable; events: times (s) of
/// this boot's saved Xid / GSP lines, absent when the log was not read}. The first reading of a boot counts from its start.
QJsonArray errorPeriods(QJsonArray periods, const QJsonObject &now);
void errorRates(const QJsonArray &periods, diag::Report &out);

struct LimitSample {
    PowerSample power;
    QMap<QString, double> limits; // the name ends with the unit
    QMap<QString, QString> actors;
    QMap<QString, QString> conditions; // scene, scene_state, games, x3d, epp, governor, boost, charge_type, battery_status
    QMap<QString, double> measured;    // consumption, load and temperature by Measured* name; not read = absent, never 0
    QString cpuSource;
    qint64 suspendNs = -1;             // CLOCK_BOOTTIME - CLOCK_MONOTONIC: a jump means the machine slept
    struct Fan { double rpm = 0; QString source; };
    QMap<int, Fan> fans;               // by fan number; a fan that several drivers report is in here once
    QMap<QString, DimmReading> dimms;
    struct Link {                      // the GPU's PCIe link, both ends; 0 / absent = not read
        QString port;
        QStringList functions;         // everything on this one link: the GPU and its HDMI audio
        double speed = 0, maxSpeed = 0; // GT/s
        int width = 0, maxWidth = 0;
        std::optional<double> cor, unc; // error totals since boot
    };
    std::optional<Link> link;
    QString gpuHeld;                   // the driver's reasons for lower GPU clocks; empty = none or not read
    bool adapterOnline = false;        // confirmed, not inferred from the battery status
    int batteryPct = -1;
    double batteryWh = -1;
};
inline const QString MeasuredGpuPower = QStringLiteral("gpu_power"), MeasuredGpuLoad = QStringLiteral("gpu_load"),
                     MeasuredGpuTemp = QStringLiteral("gpu_temp"), MeasuredCpuPower = QStringLiteral("cpu_power"),
                     MeasuredCpuTemp = QStringLiteral("cpu_temp"), MeasuredCpuLoad = QStringLiteral("cpu_load");
/// What the user says is running. An observation starts in None.
enum class Load { None, Cpu, Combined };
QString loadName(Load load);
/// Prefix of the limit the NVIDIA driver enforces, followed by the GPU's address and " (W)".
inline const QString DriverLimit = QStringLiteral("NVIDIA driver ");
/// Firmware limits, power context and visible policy interfaces. LimitSampler adds the rest.
LimitSample limitSample();
/// CPU package power from zenpower's RAPL channel, or nothing.
std::optional<double> zenpowerPackage(const QString &root = {});
/// scaling_governor, EPP, boost and the X3D mode; policies that differ are all named.
QMap<QString, QString> cpuConditions(const QString &root = {});

/// The limits over an observation (LimitWatch): each change that a second sample confirms, and the events near it.
class LimitLog {
public:
    /// `since`: the last reading before a change that only the samples show. Invalid = the time is exact.
    void event(const QDateTime &at, const QString &text, const QDateTime &since = {});
    void setLoad(const QDateTime &at, Load load);
    void add(const LimitSample &sample, const QDateTime &at);
    /// CPU package and GPU power of one sample and the GPU's two limits, W. `gap`: a sleep or missed samples before it.
    struct PowerPoint { QDateTime at; Load load = Load::None; std::optional<double> cpu, gpu; bool gap = false; QString readings; std::optional<double> ctgp = {}, driver = {}; };
    const QList<PowerPoint> &power() const { return power_; }
    /// Profile and power source of the first sample; empty = not readable.
    QPair<QString, QString> startConditions() const { return contexts_.isEmpty() ? QPair<QString, QString>{} : QPair{contexts_.first().profile, contexts_.first().supply}; }
    int samples() const { return samples_; }
    int changes() const { return int(changes_.size()); }
    diag::Report report() const;
    QString ended;          // why the observation ended; empty = still running
    QString effectiveError; // why the CPU's effective limits are missing; empty = read
    /// health-reader "limit_sources" at both ends of the observation. An invalid time = not asked.
    struct Sources { QDateTime at; QJsonObject reply; QString error; } first, last;

private:
    struct Event { QDateTime at; QString text; QDateTime since; };
    struct Pending { QDateTime since, at; double value = 0; };
    /// `held` is the last reading of the new value; `seen` the last of the limit, whatever its value.
    enum class End { Open, Changed, Interrupted };
    struct Change { QDateTime since, at; QString limit; double from = 0, to = 0; QString profile, supply; QDateTime held, seen; End end = End::Open; };
    static QString heldText(const Change &change, const Change *next);
    struct Range { double first = 0, last = 0, low = 0, high = 0; int count = 0; };
    struct Context {
        QDateTime at;
        QString profile, supply, scene;
        QList<double> gpuWatts, cpuWatts;
        int firstPct = -1, lastPct = -1;
    };
    struct Loss { QDateTime from, to, seen; int pct = 0; double wh = 0; QString chargeType, status, end; };
    static void count(Range &range, double value);
    void trackBattery(const LimitSample &sample, const QDateTime &at);
    Loss currentLoss(const QString &end) const;
    void addLoss(diag::Report &out) const;
    void addTimeline(diag::Report &out) const;
    void addSources(diag::Report &out) const;
    struct Phase {
        QDateTime at;
        Load load = Load::None;
        QMap<QString, QList<double>> measured;
        QMap<QString, int> held; // samples by reason
        QMap<QString, double> dimmPeak;
        QList<double> speeds, busySpeeds; // busy: the GPU worked while a load was marked
        QList<int> widths, busyWidths;
        double cor = 0, unc = 0;         // new errors
    };
    void addPhases(diag::Report &out) const;
    /// `run` changes where the readings cannot be compared with the earlier ones; `cut` says why.
    struct FanReading { QDateTime at; double rpm = 0; QString source; int run = 0; QString cut; };
    void trackFans(const LimitSample &sample, const QDateTime &at, bool steady);
    void addFans(diag::Report &out) const;
    QMap<int, QList<FanReading>> fans_;
    struct Alarm { bool read = false, atStart = false, now = false; QDateTime appeared; }; // appeared: went from off to on
    struct Dimm { DimmReading first, last; Alarm max, crit; };
    void addDimms(diag::Report &out) const;
    QMap<QString, Dimm> dimms_;
    void addLink(diag::Report &out) const;
    std::optional<LimitSample::Link> link_;
    QList<Phase> phases_;
    QList<Event> events_;
    QList<Change> changes_, brief_; // brief_: a value seen in one reading only
    QMap<QString, qsizetype> current_; // by limit: its latest entry in changes_
    QList<PowerPoint> power_;
    QList<Context> contexts_;
    QMap<QString, Range> ranges_, measured_;
    QMap<QString, double> stable_;
    QMap<QString, Pending> pending_;
    QMap<QString, QString> actors_, conditions_, firstConditions_;
    QString cpuSource_;
    acdrain::Stretch drain_;
    QList<Loss> losses_;
    QDateTime drainFrom_, drainSeen_, drainLast_;
    QString drainType_, drainStatus_;
    qint64 lastSuspendNs_ = -1;
    bool batteryRead_ = false;
    QDateTime last_;
    int samples_ = 0;
};

/// The computer model and its GPUs, without a serial number: a saved setup belongs to it.
QString testingDevice(const QString &root = {});
/// What differs now from a saved observation {minutes, gpu, profile, supply, device}; a condition that cannot be read is named too.
QStringList recipeMismatches(const QJsonObject &recipe, const PowerSample &now, const QString &device);

/// A run of `sysadmin-helper sleep_cycles`: {"cycles", "mode", "runs": [one line per sleep], "stopped", "error"}.
diag::Report sleepReport(const QJsonObject &run);

struct WmiEvent {
    QString deviceClass, busId;
    uint type = 0;
    bool operator<(const WmiEvent &other) const;
};
struct KeySeen {
    int count = 0;
    qint64 firstMs = -1;
};
/// Profile, power source and keyboard backlight; read between `from` and `to`, ms since the window opened. Empty = not readable.
struct WmiState {
    qint64 from = 0, to = 0;
    PowerSample power;
    QString backlight;
};
struct WmiWindow {
    QString action; // empty = quiet window
    QMap<WmiEvent, int> counts;
    QList<QPair<qint64, WmiEvent>> sequence; // every notification in order, ms
    QList<WmiState> states;
    void add(qint64 ms, const WmiEvent &event); // past the limits it counts as a gap
    QMap<QPair<QString, QString>, KeySeen> keys; // {input device, keyName()}
    QString keyError; // why keys were not read
    bool complete = false;
    int gaps = 0;
    QMap<WmiEvent, qint64> firstMs;
    qint64 elapsedMs = -1;
};
/// The kernel's keyboard backlight level, where a driver reports one.
QString keyboardBacklight(const QString &root = {});
QMap<uint, QStringList> wmiInventory(const QString &root = {});
bool wmiNotification(const QString &deviceClass, const QString &busId);
/// What a notification code stands for: the names of its GUIDs and, on the model it was observed on, the actions that
/// send it. Empty when neither is known.
QString wmiMeaning(uint code, const QStringList &guids, const QString &root = {});
/// The key or switch in one line of `health-reader hotkeys`, empty for any other line.
QString keyName(const QJsonObject &line);
/// `windows` holds those of every action; the report is about `action`.
diag::Report wmiReport(const QMap<uint, QStringList> &inventory, const WmiWindow &idle,
                       const QList<WmiWindow> &windows, const QString &action, const QString &root = {});
}
