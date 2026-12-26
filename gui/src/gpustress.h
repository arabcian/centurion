#pragma once
// Health → Curve stability → GPU test: the logic behind GpuStressBox, kept free of widgets so it can be
// tested (tests/gpustress_test.cpp).
//
// `centurion-gpustress` (crates/centurion-gpustress, specification docs/GPUSTRESS.md) runs as the user:
// `vram` fills a share of the VRAM with patterns and reads them back (use it after a memory clock offset
// change), `core` runs dependent arithmetic and compares every run with a reference run of the same work
// (use it after a core curve change). It prints one JSON object per line: start, progress, error, end.
// Results go to $XDG_STATE_HOME/centurion/gpustress.json, newest last, at most KEEP entries, each with the
// GPU curve state in effect when the run started (CurvePage::currentState). A run is stored as "running" when it
// starts, so a machine that goes down under the test leaves a record ("crashed"): that is how most undervolts fail.
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QStringList>
#include <optional>

namespace gpustress {

enum class Mode { Vram, Core };
enum class Verdict { Pass, Fail, Incomplete };

constexpr int KEEP = 50;
/// The core test with all its loads in their present shares. A pass of one with a lower number (or none) is weaker evidence.
constexpr int SUITE = 3;
constexpr int MIN_PERCENT = 10, MAX_PERCENT = 95;
constexpr int DEFAULT_PERCENT = 80, DEFAULT_MINUTES = 10;

QString modeName(Mode m);  // "vram" / "core": the tool's argument and the record's value

struct Device {
    QString pci, name, type;  // type: discrete / integrated / other
    qint64 vramMib = 0;
    int vendorId = 0;  // PCI vendor: whose driver's kernel errors count (isGpuFault)
};
/// The devices of `centurion-gpustress list` the user may test: CPU implementations (lavapipe / llvmpipe) are left out.
QList<Device> parseDevices(const QByteArray &listJson);
/// Index of the GPU to preselect: the first discrete one, else the first.
int preselect(const QList<Device> &devices);

struct Plan {
    QStringList args;
    QString error;  // "device", "percent" or "seconds": not startable; args empty
};
/// `percent` is only used by Mode::Vram.
Plan plan(Mode m, const QString &pci, int percent, int seconds, const QString &profile = {});

/// What the output said so far, fed line by line.
struct Run {
    qint64 errors = 0;          // wrong words: the full count from progress / end lines, at least the error lines seen
    qint64 errorLines = 0;
    qint64 passes = 0;
    qint64 bytes = 0;        // start: how much one run tests
    QString name, driver, vramProfile; // start: device, driver and selected VRAM profile
    QString status;          // end: pass / fail / stopped / device_lost / init_failed
    QString msg;             // end
    QString reason;          // end: why it was lost or could not run ("timeout": work not finished in time, the driver reported no loss)
    QString load;            // start: what the core test runs (mix, or one load by name)
    int suite = 0;           // start: how much the core test finds (SUITE); 0 = a tool from before it said so
    QJsonObject experiment;  // start/end: experimental profile parameters
    QJsonObject loads;       // end: passes, errors and GPU seconds of each load of the core test
    QJsonObject traffic, errorStats; // progress/end: logical VRAM traffic and complete mismatch summaries
    double activeSeconds = 0;
    QJsonObject timing;      // end: gpu_busy_pct, submit_ms_max, timing, timing_invalid (docs/GPUSTRESS.md §3a), as far as given
    bool active = false, ended = false, deviceLost = false;
};
void feed(Run &r, const QString &line);

constexpr int NVIDIA = 0x10DE, AMD = 0x1002, INTEL = 0x8086;
/// A kernel event of this session that counts against a running test of a GPU of `vendorId`: an NVIDIA Xid (45 and
/// 154 are follow-ups of another Xid, as everywhere else), an amdgpu hang / reset, or an i915 / xe one ("igpu", also
/// for a discrete Intel card). A laptop has two GPUs: the other vendor's errors say nothing about the tested curve.
bool isGpuFault(const QString &kind, int code, int vendorId);
/// isGpuFault for an event of the Monitor, and it is not about another GPU: two cards of one vendor share a driver, but
/// its messages name the PCI address. One without an address counts.
bool faultOf(const QJsonObject &event, int vendorId, const QString &pci);

/// `cancelled`: the user stopped it. `crashed`: the process did not exit normally (or was killed after the
/// deadline). `gpuFaults`: isGpuFault events the Monitor saw during the run.
Verdict verdict(const Run &r, int exitCode, bool crashed, bool cancelled, int gpuFaults);
QString verdictName(Verdict v);

/// What NVML said while the test loaded the GPU: the clock, power and temperature the tested curve really gave.
struct Load {
    int samples = 0, limited = 0, busySamples = 0;
    int powerSamples = 0, temperatureSamples = 0, limitSamples = 0;
    int intervals = 0, windowSamples = 0;
    int memSamples = 0, windowClockSamples = 0, windowMemSamples = 0, windowTempSamples = 0;
    double memMhz = 0, windowMhz = 0, windowMemMhz = 0, windowCelsius = 0;
    double windowWatts = 0;
    double mhz = 0, watts = 0, celsius = 0;  // sums
    /// One reading. Without load (start-up, a pause between passes) or without a clock it is left out.
    void add(std::optional<unsigned> busy, unsigned clock, std::optional<unsigned> milliwatts, std::optional<unsigned> temperature, std::optional<bool> powerLimited, std::optional<unsigned> memoryClock = std::nullopt);
    void merge(const Load &other);
    /// {"mhz", "watts", "celsius", "power_limited"}: averages, and whether the power limit held the clock most of the
    /// time. Empty under MIN_SAMPLES.
    QJsonObject summary() const;
};
constexpr int MIN_SAMPLES = 20;
/// "2050 MHz · 78 W · 71 °C" of a stored summary; empty without one.
QString loadText(const QJsonObject &summary);

/// Active-window telemetry for devices without NVML. Only a verified active PCI device is read.
/// nowMs is monotonic; root may be a synthetic sysfs tree in a unit test.
class SysfsMeter {
public:
    Load read(const QString &root, const QString &pci, int vendor, qint64 nowMs);
private:
    QString energyPath_;
    std::optional<quint64> lastEnergy_;
    qint64 lastMs_ = -1;
};
QString windowText(const QJsonObject &summary);

/// Relative payload-throughput drop vs. the newest comparable prior clean run; unknown => no warning.
std::optional<double> vramDrop(const QJsonObject &record, const QJsonArray &history);

/// Advisory only: all five profiles must have two non-overlapping repeat ranges in comparable records.
std::optional<QString> powerWinner(const QJsonArray &history, const QString &pci);

QString stateFile();
QJsonArray load();
/// Stores a record: replaces the newest one when it is the same run ("id") and still "running", else appends.
/// Keeps the newest KEEP. False when the file could not be written.
bool store(const QJsonObject &result);
/// Runs left "running" by an earlier session: "crashed" when they started in another boot (the machine went down
/// under the test), "incomplete" when in this one (Centurion itself ended). Saved; returns the crashed ones.
QJsonArray settle(const QString &bootId);

} // namespace gpustress
