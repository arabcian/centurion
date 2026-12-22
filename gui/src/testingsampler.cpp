#include "testingsampler.h"

#include "advanceddiagnostics.h"
#include "diagsources.h"
#include "healthcenter.h"
#include "nvml.h"
#include "scenes.h"
#include "sysinfo.h"

#include <QDateTime>
#include <QFileInfo>
#include <cmath>

using namespace healthtesting;

LimitSampler::LimitSampler() = default;
LimitSampler::~LimitSampler() = default;

/// The only NVIDIA display controller; reading this does not wake it.
static QString findGpu() {
    const QString base = QStringLiteral("/sys/bus/pci/devices/");
    QStringList found;
    for (const auto &id : diagsrc::dir(base))
        if (diagsrc::read(base + id + QStringLiteral("/vendor"), 16) == QLatin1String("0x10de")
            && diagsrc::read(base + id + QStringLiteral("/class"), 16).startsWith(QLatin1String("0x03"))) found << id;
    // NVML attaches to every NVIDIA GPU: with more than one, "this one is awake" is not enough.
    return found.size() == 1 ? found.first() : QString();
}

static bool gpuAwake(const QString &address) {
    return !address.isEmpty() && diagsrc::read(QStringLiteral("/sys/bus/pci/devices/") + address + QStringLiteral("/power/runtime_status"), 32) == QLatin1String("active");
}

/// Errors since boot at both ends of a GPU's link. Its audio function shares that link and is left out.
struct LinkErrors { std::optional<double> cor, unc; };
static LinkErrors linkErrors(const QString &device, const QString &port) {
    const auto total = [](const QString &end, const QString &file, const QString &name) -> std::optional<double> {
        for (const auto &line : diagsrc::read(end + QLatin1Char('/') + file, 4096).split(QLatin1Char('\n'))) {
            bool number = false;
            const auto value = line.section(QLatin1Char(' '), -1).toULongLong(&number);
            if (number && line.startsWith(name + QLatin1Char(' '))) return double(value);
        }
        return {};
    };
    LinkErrors out;
    const auto cor = total(device, QStringLiteral("aer_dev_correctable"), QStringLiteral("TOTAL_ERR_COR"));
    const auto nonfatal = total(device, QStringLiteral("aer_dev_nonfatal"), QStringLiteral("TOTAL_ERR_NONFATAL")), fatal = total(device, QStringLiteral("aer_dev_fatal"), QStringLiteral("TOTAL_ERR_FATAL"));
    if (cor) out.cor = *cor + total(port, QStringLiteral("aer_dev_correctable"), QStringLiteral("TOTAL_ERR_COR")).value_or(0);
    if (nonfatal && fatal)
        out.unc = *nonfatal + *fatal + total(port, QStringLiteral("aer_dev_nonfatal"), QStringLiteral("TOTAL_ERR_NONFATAL")).value_or(0)
                  + total(port, QStringLiteral("aer_dev_fatal"), QStringLiteral("TOTAL_ERR_FATAL")).value_or(0);
    return out;
}

/// The GPU's link. The caller has checked that the GPU is awake, and so is the port above it.
static LimitSample::Link readLink(const QString &address) {
    const QString device = QFileInfo(QStringLiteral("/sys/bus/pci/devices/") + address).canonicalFilePath(), port = QFileInfo(device).path();
    const auto lower = [&](const char *file) { // what both ends can do; 0 = one of them did not say
        const auto at = [file](const QString &end) { return diagsrc::read(end + QLatin1String(file), 32).section(QLatin1Char(' '), 0, 0).toDouble(); };
        return std::min(at(device), at(port));
    };
    LimitSample::Link out;
    out.port = QFileInfo(port).fileName();
    out.functions = diagsrc::dir(port, {address.section(QLatin1Char('.'), 0, 0) + QStringLiteral(".*")});
    out.speed = diagsrc::read(device + QStringLiteral("/current_link_speed"), 32).section(QLatin1Char(' '), 0, 0).toDouble(); // "2.5 GT/s PCIe"
    out.width = diagsrc::read(device + QStringLiteral("/current_link_width"), 32).toInt();
    out.maxSpeed = lower("/max_link_speed");
    out.maxWidth = int(lower("/max_link_width"));
    const auto errors = linkErrors(device, port);
    out.cor = errors.cor;
    out.unc = errors.unc;
    return out;
}

void LimitSampler::readGpu(LimitSample &sample) {
    const QString address = findGpu();
    if (!gpuAwake(address) || (nvml_ && address_ != address)) {
        nvml_.reset();
        return;
    }
    sample.link = readLink(address);
    if (!nvml_) {
        nvml_.reset(Nvml::open(address.toLatin1()));
        address_ = address;
        if (!nvml_) return;
    }
    if (const auto mw = nvml_->enforcedLimitMw()) sample.limits.insert(DriverLimit + address + QStringLiteral(" (W)"), *mw / 1000.0);
    if (const auto mw = nvml_->powerMw()) sample.measured.insert(MeasuredGpuPower, *mw / 1000.0);
    if (const auto usage = nvml_->usage()) sample.measured.insert(MeasuredGpuLoad, usage->gpu);
    if (const auto reasons = nvml_->eventReasons()) sample.gpuHeld = throttleText(*reasons);
    if (const auto celsius = nvml_->temp()) sample.measured.insert(MeasuredGpuTemp, *celsius);
}

LimitSample LimitSampler::sample(bool liveGpu) {
    auto out = limitSample();
    out.suspendNs = sysinfo::suspendOffsetNs();

    out.conditions = cpuConditions();
    const auto scene = scenes::activeScene();
    out.conditions.insert(QStringLiteral("scene"), scene);
    out.conditions.insert(QStringLiteral("scene_state"), scene.isEmpty() ? QString() : scenes::activeScenePartial() ? QStringLiteral("partial") : QStringLiteral("complete"));
    out.conditions.insert(QStringLiteral("games"), QString::number(scenes::gameSessions()));

    if (const auto watts = zenpowerPackage()) {
        out.measured.insert(MeasuredCpuPower, *watts);
        out.cpuSource = QStringLiteral("zenpower RAPL_P_Package");
    } else {
        const auto reading = sysinfo::presentationReading(sysinfo::PresentationMetric::PackagePower);
        if (reading.packageWatts && reading.fresh()) {
            out.measured.insert(MeasuredCpuPower, *reading.packageWatts);
            out.cpuSource = QStringLiteral("RAPL (powercap)");
        }
    }
    if (const auto celsius = sysinfo::cpuTempC()) out.measured.insert(MeasuredCpuTemp, *celsius);
    const auto ticks = lightingsources::cpuTicks(diagsrc::read(QStringLiteral("/proc/stat"), 4096).toLatin1());
    if (const auto busy = lightingsources::cpuPercent(std::exchange(ticks_, ticks), ticks)) out.measured.insert(MeasuredCpuLoad, *busy);
    if (const auto fans = sysinfo::presentationReading(sysinfo::PresentationMetric::Fans); fans.fresh())
        for (const auto &fan : fans.metrics) // "fan4_rpm"
            out.fans.insert(QStringView(fan.key).mid(3).chopped(4).toInt(), {fan.value, fan.source});
    out.dimms = dimmReadings(true);
    if (liveGpu) readGpu(out);

    scenes::onAc(false, &out.adapterOnline);
    const auto battery = sysinfo::batteryState();
    if (battery.present) {
        if (battery.capacity >= 0 && battery.capacity <= 100) out.batteryPct = battery.capacity;
        // Voltage sag alone moves an estimate made from charge × live voltage.
        if (!battery.energyUsesLiveVoltage && std::isfinite(battery.energyWh)) out.batteryWh = battery.energyWh;
        out.conditions.insert(QStringLiteral("battery_status"), battery.status);
    }
    const QString supplies = QStringLiteral("/sys/class/power_supply/");
    for (const auto &name : diagsrc::dir(supplies, {QStringLiteral("BAT*")}, 4)) {
        // "Fast Standard [Long_Life]": the bracketed entry is active.
        const auto types = diagsrc::read(supplies + name + QStringLiteral("/charge_types"), 256);
        const auto open = types.indexOf(QLatin1Char('['));
        if (open >= 0) out.conditions.insert(QStringLiteral("charge_type"), types.mid(open + 1).section(QLatin1Char(']'), 0, 0));
    }
    return out;
}

QJsonObject sleepTrialStart() {
    const auto snapshot = healthtesting::nvidiaSnapshot();
    QJsonObject options;
    for (const auto *group : {"options", "related"}) {
        const auto fields = snapshot.value(QLatin1String(group)).toObject();
        for (auto it = fields.begin(); it != fields.end(); ++it) options.insert(it.key(), it.value().toObject().value(QStringLiteral("value")));
    }
    QJsonObject out{{"t", QDateTime::currentSecsSinceEpoch()}, {"boot", snapshot.value(QStringLiteral("boot"))},
                    {"driver", snapshot.value(QStringLiteral("version"))}, {"options", options},
                    {"kernel", diagsrc::read(QStringLiteral("/proc/sys/kernel/osrelease"), 200)},
                    {"gpu_mode", sysinfo::gpuMode().value_or(QString())},
                    {"fail", diagsrc::read(QStringLiteral("/sys/power/suspend_stats/fail"), 32)}};
    if (const auto gpu = findGpu(); gpuAwake(gpu))
        if (const std::unique_ptr<Nvml> nvml{Nvml::open(gpu.toLatin1())})
            if (const auto used = nvml->memoryUsed()) out.insert(QStringLiteral("vram_mib"), double(*used >> 20));
    return out;
}

/// The saved Xid and GSP events; false when there is no readable saved log.
static bool gpuEvents(QList<diagsrc::LogLine> &out) {
    const auto log = diagsrc::savedLog(diagsrc::SavedLog::Health, 3000);
    for (const auto &line : log.lines)
        if (line.kind == QLatin1String("xid") || line.kind == QLatin1String("gsp")) out << line;
    return log.files[1].state == diagsrc::LogFileState::Read;
}

healthtesting::SleepEvidence sleepEvidence() {
    healthtesting::SleepEvidence out;
    const auto in = advanceddiagnostics::sleepInputsFromSystem();
    out.sleeps = in.sleeps;
    out.died = in.died;
    out.inflight = in.inflight;
    out.boot = in.currentBoot;
    out.eventsRead = gpuEvents(out.events);
    for (const auto &item : healthcenter::loadStore(QStringLiteral("sleep-diffs")).value(QStringLiteral("items")).toArray()) {
        const auto before = item.toObject().value(QStringLiteral("before")).toObject(), after = item.toObject().value(QStringLiteral("after")).toObject();
        out.differences.append({before.value(QStringLiteral("t")).toInteger(), after.value(QStringLiteral("t")).toInteger(), healthcenter::sleepDiff(before, after)});
    }
    return out;
}

QJsonObject errorReading(const QJsonObject &nvidiaSnapshot) {
    const auto options = nvidiaSnapshot.value(QStringLiteral("options")).toObject();
    const auto option = [&](const char *key) { return options.value(QLatin1String(key)).toObject().value(QStringLiteral("value")); };
    const QString boot = nvidiaSnapshot.value(QStringLiteral("boot")).toString();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QJsonObject out{{"t", now}, {"boot", boot}, {"driver", nvidiaSnapshot.value(QStringLiteral("version"))},
                    {"kernel", diagsrc::read(QStringLiteral("/proc/sys/kernel/osrelease"), 200)},
                    {"recovery", option("EnablePCIeErrorRecovery")}, {"logs", option("EnableGpuFirmwareLogs")}};
    out.insert(QStringLiteral("boot_t"), now - qint64(diagsrc::read(QStringLiteral("/proc/uptime"), 64).section(QLatin1Char(' '), 0, 0).toDouble()));
    if (const auto gpu = findGpu(); !gpu.isEmpty()) {
        const QString device = QStringLiteral("/sys/bus/pci/devices/") + gpu;
        bool ok = false;
        const auto active = diagsrc::read(device + QStringLiteral("/power/runtime_active_time"), 32).toLongLong(&ok);
        if (ok) out.insert(QStringLiteral("active_ms"), double(active));
        const auto errors = linkErrors(device, QFileInfo(QFileInfo(device).canonicalFilePath()).path());
        if (errors.cor) out.insert(QStringLiteral("cor"), *errors.cor);
        if (errors.unc) out.insert(QStringLiteral("unc"), *errors.unc);
    }
    QList<diagsrc::LogLine> lines;
    if (gpuEvents(lines)) {
        QJsonArray times;
        for (const auto &line : lines) {
            const auto at = QDateTime::fromString(line.time, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            if (line.boot.size() >= 8 && boot.startsWith(line.boot, Qt::CaseInsensitive) && at.isValid()) times << at.toSecsSinceEpoch();
        }
        out.insert(QStringLiteral("events"), times);
    }
    return out;
}
