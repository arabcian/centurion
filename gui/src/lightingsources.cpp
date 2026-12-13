#include "lightingsources.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QMutex>
#include <QThreadPool>
#include <QWidget>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace lightingsources {

std::optional<double> memoryPercent(const QByteArray &meminfo) {
    qint64 total = -1, available = -1;
    for (const QByteArray &line : meminfo.split('\n')) {
        const auto value = [&] {
            bool ok;
            const auto kb = line.mid(line.indexOf(':') + 1).simplified().split(' ').first().toLongLong(&ok);
            return ok ? kb : qint64(-1);
        };
        if (line.startsWith("MemTotal:")) total = value();
        else if (line.startsWith("MemAvailable:")) available = value();
    }
    if (total <= 0 || available < 0) return std::nullopt;
    return std::clamp(100.0 * double(total - available) / double(total), 0.0, 100.0);
}

QHash<QString, qint64> busyTicks(const QByteArray &diskstats, const QStringList &disks) {
    QHash<QString, qint64> out;
    for (const QByteArray &line : diskstats.split('\n')) {
        const auto fields = line.simplified().split(' ');
        bool ok = false;
        // major minor name, then the stat fields; io_ticks is the tenth.
        if (fields.size() >= 13 && disks.contains(QString::fromLatin1(fields[2]))) {
            const qint64 ticks = fields[12].toLongLong(&ok);
            if (ok && ticks >= 0) out.insert(QString::fromLatin1(fields[2]), ticks);
        }
    }
    return out;
}

CpuTicks cpuTicks(const QByteArray &stat) {
    for (const QByteArray &line : stat.split('\n')) {
        if (!line.startsWith("cpu ")) continue;
        // cpu user nice system idle iowait irq softirq steal (guest time is already in user / nice).
        const auto fields = line.simplified().split(' ');
        if (fields.size() < 9) return {};
        qint64 values[8];
        for (int i = 0; i < 8; ++i) {
            bool ok = false;
            values[i] = fields[i + 1].toLongLong(&ok);
            if (!ok || values[i] < 0) return {};
        }
        qint64 total = 0;
        for (qint64 v : values) total += v;
        return {total - values[3] - values[4], total};
    }
    return {};
}

std::optional<double> cpuPercent(const CpuTicks &before, const CpuTicks &after) {
    if (before.total < 0 || after.total <= before.total || after.busy < before.busy) return std::nullopt;
    return std::clamp(100.0 * double(after.busy - before.busy) / double(after.total - before.total), 0.0, 100.0);
}

bool percentSource(const QString &id) {
    if (id.startsWith(QLatin1String("gpu/")) && id.endsWith(QLatin1String("/temp"))) return false;
    return id.startsWith(QLatin1String("memory/")) || id.startsWith(QLatin1String("disk/"))
        || id.startsWith(QLatin1String("cpu/")) || id.startsWith(QLatin1String("gpu/"))
        || id.startsWith(QLatin1String("battery/"));
}

bool valid(const std::optional<double> &value, bool percent) {
    if (!value || !std::isfinite(*value)) return false;
    return percent ? *value >= 0 && *value <= 100 : *value > -40 && *value < 150;
}

std::optional<double> percentOf(qint64 used, qint64 total) {
    if (total <= 0 || used < 0) return std::nullopt;
    return std::clamp(100.0 * double(used) / double(total), 0.0, 100.0);
}

bool dgpuOnly(const QStringList &displayDrivers) {
    return !displayDrivers.isEmpty()
        && std::all_of(displayDrivers.cbegin(), displayDrivers.cend(), [](const QString &d) { return d == QLatin1String("nvidia"); });
}

// NVML (libnvidia-ml, loaded at run time). Opened by a sampling worker the first time an NVIDIA GPU is read and
// closed once sampling pauses: an open NVML keeps /dev/nvidia* open. After a failed open it is not tried again
// until close().
class Nvml {
public:
    struct Reading {
        std::optional<double> busy, vram, temp;
    };
    ~Nvml() { close(); }
    /// The GPU at PCI address `slot`; nothing when NVML cannot be opened.
    std::optional<Reading> read(const QString &slot) {
        const QMutexLocker lock(&mutex_);
        if (!open()) return std::nullopt;
        Reading r;
        void *device = nullptr;
        if (byBusId_(slot.toLatin1().constData(), &device) != 0) return r;
        struct { unsigned gpu, memory; } utilization{};          // nvmlUtilization_t
        struct { unsigned long long total, free, used; } memory{};  // nvmlMemory_t
        unsigned celsius = 0;
        if (utilization_(device, &utilization) == 0) r.busy = utilization.gpu;
        if (memory_(device, &memory) == 0) r.vram = percentOf(qint64(memory.used), qint64(memory.total));
        if (temperature_(device, 0 /* NVML_TEMPERATURE_GPU */, &celsius) == 0) r.temp = celsius;
        return r;
    }
    bool isOpen() {
        const QMutexLocker lock(&mutex_);
        return open_;
    }
    void close() {
        const QMutexLocker lock(&mutex_);
        if (open_) shutdown_();
        open_ = failed_ = false;
        if (library_.isLoaded()) library_.unload();
    }

private:
    bool open() {
        if (open_ || failed_) return open_;
        library_.setFileNameAndVersion(QStringLiteral("nvidia-ml"), 1);
        const auto init = reinterpret_cast<int (*)()>(library_.resolve("nvmlInit_v2"));
        shutdown_ = reinterpret_cast<int (*)()>(library_.resolve("nvmlShutdown"));
        byBusId_ = reinterpret_cast<int (*)(const char *, void **)>(library_.resolve("nvmlDeviceGetHandleByPciBusId_v2"));
        utilization_ = reinterpret_cast<int (*)(void *, void *)>(library_.resolve("nvmlDeviceGetUtilizationRates"));
        memory_ = reinterpret_cast<int (*)(void *, void *)>(library_.resolve("nvmlDeviceGetMemoryInfo"));
        temperature_ = reinterpret_cast<int (*)(void *, unsigned, unsigned *)>(library_.resolve("nvmlDeviceGetTemperature"));
        open_ = init && shutdown_ && byBusId_ && utilization_ && memory_ && temperature_ && init() == 0;
        failed_ = !open_;
        if (failed_ && library_.isLoaded()) library_.unload();
        return open_;
    }

    QMutex mutex_;
    QLibrary library_;
    bool open_ = false, failed_ = false;
    int (*shutdown_)() = nullptr;
    int (*byBusId_)(const char *, void **) = nullptr;
    int (*utilization_)(void *, void *) = nullptr;
    int (*memory_)(void *, void *) = nullptr;
    int (*temperature_)(void *, unsigned, unsigned *) = nullptr;
};

} // namespace lightingsources

using namespace lightingsources;

namespace {
qint64 steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Whether a GPU may be read: runtime PM reports it active (or the device has no runtime PM).
bool awake(const QString &device) {
    const QByteArray power = readAll(device + QStringLiteral("/power/runtime_status")).trimmed();
    return power.isEmpty() || power == "active";
}

// amdgpu reports its load in gpu_busy_percent and its VRAM in mem_info_vram_used / _total (bytes). A
// runtime-suspended GPU is listed without values: reading it would wake it.
QList<Source> amdGpus() {
    QList<Source> out;
    const QDir drm(QStringLiteral("/sys/class/drm"));
    for (const QString &card : drm.entryList({QStringLiteral("card*")}, QDir::Dirs | QDir::System | QDir::NoDotAndDotDot, QDir::Name)) {
        if (card.contains('-')) continue;  // connectors (card0-DP-1)
        const QString device = drm.filePath(card) + QStringLiteral("/device");
        if (QFileInfo(device + QStringLiteral("/driver")).symLinkTarget().section('/', -1) != QLatin1String("amdgpu")
            || !QFileInfo::exists(device + QStringLiteral("/gpu_busy_percent")))
            continue;
        const QString slot = QFileInfo(device).canonicalFilePath().section('/', -1);
        const QString id = QStringLiteral("gpu/%1/busy").arg(slot);
        if (std::any_of(out.cbegin(), out.cend(), [&](const Source &s) { return s.id == id; })) continue;
        const QString hardware = QStringLiteral("amdgpu (%1)").arg(slot);
        Source source{id, hardware, LightingSources::tr("GPU load"), true, std::nullopt};
        const bool hasVram = QFileInfo::exists(device + QStringLiteral("/mem_info_vram_total"));
        Source vram{QStringLiteral("gpu/%1/vram").arg(slot), hardware, LightingSources::tr("VRAM use"), true, std::nullopt};
        if (awake(device)) {
            bool ok = false;
            const int busy = readAll(device + QStringLiteral("/gpu_busy_percent")).trimmed().toInt(&ok);
            if (ok) source.value = busy;
            const auto bytes = [&](const QString &name) {
                bool read = false;
                const qint64 value = readAll(device + name).trimmed().toLongLong(&read);
                return read ? value : qint64(-1);
            };
            if (hasVram) vram.value = percentOf(bytes(QStringLiteral("/mem_info_vram_used")), bytes(QStringLiteral("/mem_info_vram_total")));
        }
        out.append(source);
        if (hasVram) out.append(vram);
    }
    return out;
}

// NVIDIA GPUs, in dGPU mode only (dgpuOnly): there the GPU runs the displays and is awake anyway. In hybrid mode
// they are not listed and NVML stays closed, since every query wakes the GPU or restarts its idle timer. Nothing
// is listed when NVML cannot be opened.
QList<Source> nvidiaGpus(Nvml &nvml) {
    // Display-class (PCI base class 03) functions with a driver bound: the iGPU in hybrid mode, the dGPU, or both.
    const QDir pci(QStringLiteral("/sys/bus/pci/devices"));
    QStringList devices, drivers;
    for (const QString &slot : pci.entryList(QDir::Dirs | QDir::System | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString device = pci.filePath(slot);
        if (!readAll(device + QStringLiteral("/class")).startsWith("0x03")) continue;
        const QString driver = QFileInfo(device + QStringLiteral("/driver")).symLinkTarget().section('/', -1);
        if (driver.isEmpty()) continue;
        devices.append(device);
        drivers.append(driver);
    }
    if (!dgpuOnly(drivers)) {
        nvml.close();
        return {};
    }
    QList<Source> out;
    for (const QString &device : devices) {
        const QString slot = device.section('/', -1);
        const QString hardware = QStringLiteral("nvidia (%1)").arg(slot);
        Source busy{QStringLiteral("gpu/%1/busy").arg(slot), hardware, LightingSources::tr("GPU load"), true, std::nullopt};
        Source vram{QStringLiteral("gpu/%1/vram").arg(slot), hardware, LightingSources::tr("VRAM use"), true, std::nullopt};
        Source temp{QStringLiteral("gpu/%1/temp").arg(slot), hardware, LightingSources::tr("GPU temperature"), false, std::nullopt};
        // dGPU mode keeps the GPU active; should it be suspended all the same, it is not woken.
        if (awake(device)) {
            const auto reading = nvml.read(slot);
            if (!reading) return {};
            busy.value = reading->busy;
            vram.value = reading->vram;
            temp.value = reading->temp;
        }
        out << busy << vram << temp;
    }
    return out;
}
}

LightingSources::LightingSources(QObject *parent) : QObject(parent), nvml_(std::make_shared<Nvml>()) {
    clock_.start();
    timer_.setInterval(SampleMs);
    connect(&timer_, &QTimer::timeout, this, &LightingSources::sample);
    timer_.start();
}

void LightingSources::demand() {
    demandedAt_ = now();
    // The first reading after a pause should not wait for the next tick.
    if (!sampling_ && (sampledAt_ < 0 || now() - sampledAt_ > 3 * SampleMs)) sample();
}

void LightingSources::watch(QWidget *widget) {
    watched_.removeIf([](const QPointer<QWidget> &w) { return w.isNull(); });
    watched_.append(widget);
}

bool LightingSources::wanted() const {
    if (demandedAt_ >= 0 && now() - demandedAt_ <= 1000) return true;
    return std::any_of(watched_.cbegin(), watched_.cend(), [](const QPointer<QWidget> &w) { return w && w->isVisible(); });
}

std::optional<Reading> LightingSources::reading(const QString &id) const {
    const auto it = readings_.constFind(id);
    if (it == readings_.cend()) return std::nullopt;
    return *it;
}

bool LightingSources::fresh(const QString &id) const {
    const auto r = reading(id);
    return r && now() - r->at <= StaleMs;
}

QString LightingSources::title(const QString &id) const {
    for (const auto &s : sources_)
        if (s.id == id) return QStringLiteral("%1 · %2").arg(s.hardware, s.name);
    if (id == QLatin1String("cpu/usage")) return tr("CPU · Load");
    if (id == QLatin1String("memory/usage")) return tr("Memory · Usage");
    if (id == QLatin1String("battery/charge")) return tr("Battery · Charge");
    return id.section('/', -2);
}

void LightingSources::sample() {
    if (sampling_) return;
    if (!wanted()) {
        // Nobody needs the readings: let NVML go (on a worker, its shutdown takes a moment).
        if (nvmlOpen_) {
            nvmlOpen_ = false;
            QThreadPool::globalInstance()->start([nvml = nvml_] { nvml->close(); });
        }
        return;
    }
    const qint64 at = now();
    // After a pause the old readings say nothing about now: drop them and anything still being read.
    if (sampledAt_ < 0 || at - sampledAt_ > 3 * SampleMs) {
        ++generation_;
        readings_.clear();
        diskAt_ = -1;
        cpu_ = {};
        battery_ = {};
        restartedAt_ = at;
    }
    sampledAt_ = at;
    sampling_ = true;
    QPointer<LightingSources> self(this);
    QThreadPool::globalInstance()->start([self, generation = generation_, at, nvml = nvml_] {
        Raw raw;
        raw.temps = sysinfo::temperatureSensors();
        raw.meminfo = readAll(QStringLiteral("/proc/meminfo"));
        raw.diskstats = readAll(QStringLiteral("/proc/diskstats"));
        raw.stat = readAll(QStringLiteral("/proc/stat"));
        // Whole physical disks only: partitions are not in /sys/block, and loop, zram and dm devices have no device link.
        const QDir block(QStringLiteral("/sys/block"));
        for (const QString &disk : block.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name))
            if (QFileInfo::exists(block.filePath(disk) + QStringLiteral("/device"))) raw.disks.append(disk);
        raw.gpus = amdGpus() + nvidiaGpus(*nvml);
        raw.nvmlOpen = nvml->isOpen();
        raw.battery = sysinfo::batteryState();
        raw.at = steadyMs();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, raw, generation, at] {
            if (!self) return;
            self->sampling_ = false;
            self->nvmlOpen_ = raw.nvmlOpen;
            if (self->generation_ == generation && self->now() - at <= StaleMs) self->apply(raw, at);
        });
    });
}

void LightingSources::apply(const Raw &raw, qint64 captured) {
    // Loads first, then memory (with its temperature where spd5118 / jc42 report it), disks and the other temperatures.
    QList<Source> loads, memory, disks, other;
    const CpuTicks cpu = cpuTicks(raw.stat);
    loads.append({QStringLiteral("cpu/usage"), tr("CPU"), tr("Load"), true, cpuPercent(cpu_, cpu)});
    cpu_ = cpu;
    loads.append(raw.gpus);
    if (raw.battery.present)
        loads.append({QStringLiteral("battery/charge"), tr("Battery"), tr("Charge"), true,
                      raw.battery.capacity >= 0 ? std::optional<double>(raw.battery.capacity) : std::nullopt});
    memory.append({QStringLiteral("memory/usage"), tr("Memory"), tr("Usage"), true, memoryPercent(raw.meminfo)});
    for (const auto &t : raw.temps) {
        const bool dimm = t.hardware.startsWith(QLatin1String("spd5118")) || t.hardware.startsWith(QLatin1String("jc42"));
        (dimm ? memory : other).append({t.id, dimm ? tr("Memory") + QStringLiteral(" (%1)").arg(t.hardware) : t.hardware,
                                        t.name, false, t.celsius});
    }
    // Activity: the share of the time since the last reading that the disk spent doing I/O.
    const auto ticks = busyTicks(raw.diskstats, raw.disks);
    for (const QString &disk : raw.disks) {
        std::optional<double> busy;
        if (diskAt_ >= 0 && raw.at > diskAt_ && ticks.contains(disk) && diskTicks_.contains(disk) && ticks[disk] >= diskTicks_[disk])
            busy = std::clamp(100.0 * double(ticks[disk] - diskTicks_[disk]) / double(raw.at - diskAt_), 0.0, 100.0);
        disks.append({QStringLiteral("disk/%1/busy").arg(disk), tr("Disk"), tr("%1 activity").arg(disk), true, busy});
    }
    diskTicks_ = ticks;
    diskAt_ = raw.at;
    sources_ = loads + memory + disks + other;
    for (const auto &source : sources_)
        if (valid(source.value, source.percent)) readings_[source.id] = {*source.value, captured};
    if (raw.battery.present && raw.battery.capacity >= 0 && raw.battery.capacity <= 100)
        battery_ = {raw.battery.capacity, raw.battery.status == QLatin1String("Charging"), captured};
    Q_EMIT sampled();
}
