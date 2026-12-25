#include "testingsampler.h"

#include "diagsources.h"
#include "nvml.h"
#include "scenes.h"
#include "sysinfo.h"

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
    const auto limit = nvml_->enforcedLimitMw(), power = nvml_->powerMw();
    const auto usage = nvml_->usage();
    if (limit) sample.limits.insert(DriverLimit + address + QStringLiteral(" (W)"), *limit / 1000.0);
    if (power) sample.measured.insert(MeasuredGpuPower, *power / 1000.0);
    if (usage) sample.measured.insert(MeasuredGpuLoad, usage->gpu);
    if (const auto reasons = nvml_->eventReasons())
        sample.gpuHeld = throttleText(heldReasons(*reasons, usage ? std::optional(usage->gpu) : std::nullopt, power, limit));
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
