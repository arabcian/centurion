#pragma once
// Readings for the lighting indicators of Resource Reactive: hwmon
// temperatures, CPU load, GPU load and VRAM use (amdgpu; NVIDIA with its temperature in dGPU mode only), memory
// use, disk activity and the battery charge. Read on a worker thread every SampleMs, and only while someone wants
// them: a consumer calls demand() each time it draws, or watches a widget that shows the readings.
#include "sysinfo.h"
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QLibrary>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <memory>
#include <optional>

class QWidget;

namespace lightingsources {

/// A source without a valid reading for this long counts as lost.
inline constexpr int StaleMs = 3000;
inline constexpr int SampleMs = 500;

/// Memory in use (MemTotal - MemAvailable) in percent of /proc/meminfo's MemTotal.
std::optional<double> memoryPercent(const QByteArray &meminfo);
/// Milliseconds each of `disks` has spent doing I/O (io_ticks of /proc/diskstats).
QHash<QString, qint64> busyTicks(const QByteArray &diskstats, const QStringList &disks);
/// The aggregate "cpu" line of /proc/stat: busy and total jiffies (idle and iowait are not busy).
struct CpuTicks {
    qint64 busy = -1, total = -1;
};
CpuTicks cpuTicks(const QByteArray &stat);
/// Percent of the time between two /proc/stat readings that the CPUs were busy.
std::optional<double> cpuPercent(const CpuTicks &before, const CpuTicks &after);
/// Percentage sources (loads, memory and VRAM use, disk activity, battery charge) have ids starting with "cpu/",
/// "gpu/", "memory/", "disk/" or "battery/"; a GPU's "gpu/<slot>/temp" and everything else is a temperature in °C.
bool percentSource(const QString &id);
/// `used` in percent of `total`, or nothing when they are not a reading.
std::optional<double> percentOf(qint64 used, qint64 total);
/// dGPU mode: every display-class PCI function that has a driver is driven by "nvidia" (the integrated GPU is
/// switched off or has no driver), so the NVIDIA GPU runs the displays and is awake anyway. `displayDrivers` are
/// the names of the bound drivers.
bool dgpuOnly(const QStringList &displayDrivers);
// NVML (libnvidia-ml, loaded at run time). Opened by a sampling worker the first time an NVIDIA GPU is read and
// closed once sampling pauses: an open NVML keeps /dev/nvidia* open. A failed open is tried again after RetryMs
// while sampling goes on, and at once after close().
class Nvml {
public:
    struct Reading {
        std::optional<double> busy, vram, temp;
    };
    static constexpr qint64 RetryMs = 30000;
    explicit Nvml(qint64 retryMs = RetryMs) : retryMs_(retryMs) {}
    ~Nvml() { close(); }
    Nvml(const Nvml &) = delete;
    Nvml &operator=(const Nvml &) = delete;
    /// The GPU at PCI address `slot`; nothing when NVML cannot be opened.
    std::optional<Reading> read(const QString &slot);
    /// Open, or failed (a failure is remembered until close()): either way sampling's end should close it.
    bool needsClose();
    /// Counts reads: a close queued when sampling paused carries the count it saw.
    quint64 session();
    void close();
    /// close() unless a read came after `session` was taken: a late close never ends a session in use again.
    void closeIf(quint64 session);

private:
    bool open();
    void closeLocked();

    QMutex mutex_;
    QLibrary library_;
    bool open_ = false, failed_ = false;
    qint64 failedAt_ = 0, retryMs_ = RetryMs;
    quint64 session_ = 0;
    int (*shutdown_)() = nullptr;
    int (*byBusId_)(const char *, void **) = nullptr;
    int (*utilization_)(void *, void *) = nullptr;
    int (*memory_)(void *, void *) = nullptr;
    int (*temperature_)(void *, unsigned, unsigned *) = nullptr;
};
/// A reading this source can really give: 0–100 % or a plausible temperature.
bool valid(const std::optional<double> &value, bool percent);

struct Source {
    QString id, hardware, name;
    bool percent = false;
    std::optional<double> value;
};
struct Reading {
    double value = 0;
    qint64 at = -1;  // LightingSources::now() when it was read
};
struct Battery {
    int charge = -1;  // %, -1 = none read yet
    bool charging = false;
    qint64 at = -1;
};

} // namespace lightingsources

class LightingSources : public QObject {
    Q_OBJECT
public:
    explicit LightingSources(QObject *parent = nullptr);

    /// The readings are needed now: sampling runs while this was called within the last second.
    void demand();
    /// Sampling also runs while `widget` is visible (a list of the readings, for example).
    void watch(QWidget *widget);

    /// Milliseconds on this object's clock; every timestamp below uses it.
    qint64 now() const { return clock_.elapsed(); }
    /// When sampling last started again after a pause: older readings were dropped then.
    qint64 restartedAt() const { return restartedAt_; }
    /// Every source of the last reading: CPU and GPU loads and the battery, memory, disks, then the temperatures.
    const QList<lightingsources::Source> &sources() const { return sources_; }
    /// The newest valid reading of `id` since sampling last (re)started.
    std::optional<lightingsources::Reading> reading(const QString &id) const;
    /// A valid reading no older than StaleMs.
    bool fresh(const QString &id) const;
    const lightingsources::Battery &battery() const { return battery_; }
    bool batteryFresh() const { return battery_.charge >= 0 && now() - battery_.at <= lightingsources::StaleMs; }
    /// "Hardware · name" of a listed source, else the tail of its id.
    QString title(const QString &id) const;

    Q_SIGNAL void sampled();

private:
    /// What a worker reads; turned into sources on the GUI thread.
    struct Raw {
        QList<sysinfo::TemperatureSensor> temps;
        // Summarized on the worker: the GUI thread never parses /proc text.
        std::optional<double> memory;
        lightingsources::CpuTicks cpu;
        QStringList disks;
        QHash<QString, qint64> diskTicks;
        QList<lightingsources::Source> gpus;
        sysinfo::BatteryState battery;
        bool nvmlNeedsClose = false;
        quint64 nvmlSession = 0;
        qint64 at = 0;  // steady clock, ms
    };
    bool wanted() const;
    void resume();
    void sample();
    void apply(const Raw &raw, qint64 captured);

    QElapsedTimer clock_;
    QTimer timer_;
    qint64 demandedAt_ = -1, sampledAt_ = -1, restartedAt_ = 0;
    quint64 generation_ = 0;
    bool sampling_ = false;
    QList<QPointer<QWidget>> watched_;
    QList<lightingsources::Source> sources_;
    QHash<QString, lightingsources::Reading> readings_;
    QHash<QString, qint64> diskTicks_;
    qint64 diskAt_ = -1;
    lightingsources::CpuTicks cpu_;
    lightingsources::Battery battery_;
    /// Used by one sampling worker at a time; closed once sampling pauses.
    std::shared_ptr<lightingsources::Nvml> nvml_;
    bool nvmlNeedsClose_ = false;
    quint64 nvmlSession_ = 0;
};
