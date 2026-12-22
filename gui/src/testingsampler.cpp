#include "testingsampler.h"

#include "diagsources.h"
#include "nvml.h"
#include "scenes.h"
#include "sysinfo.h"

#include <cmath>

using namespace healthtesting;

LimitSampler::LimitSampler() = default;
LimitSampler::~LimitSampler() = default;

void LimitSampler::readGpu(LimitSample &sample) {
    const QString base = QStringLiteral("/sys/bus/pci/devices/");
    QStringList found;
    for (const auto &id : diagsrc::dir(base))
        if (diagsrc::read(base + id + QStringLiteral("/vendor"), 16) == QLatin1String("0x10de")
            && diagsrc::read(base + id + QStringLiteral("/class"), 16).startsWith(QLatin1String("0x03"))) found << id;
    // NVML attaches to every NVIDIA GPU: with more than one, "this one is awake" is not enough.
    const QString address = found.size() == 1 ? found.first() : QString();
    if (address.isEmpty() || diagsrc::read(base + address + QStringLiteral("/power/runtime_status"), 32) != QLatin1String("active")
        || (nvml_ && address_ != address)) {
        nvml_.reset();
        return;
    }
    if (!nvml_) {
        nvml_.reset(Nvml::open(address.toLatin1()));
        address_ = address;
        if (!nvml_) return;
    }
    if (const auto mw = nvml_->enforcedLimitMw()) sample.limits.insert(DriverLimit + address + QStringLiteral(" (W)"), *mw / 1000.0);
    if (const auto mw = nvml_->powerMw()) sample.measured.insert(MeasuredGpuPower, *mw / 1000.0);
    if (const auto usage = nvml_->usage()) sample.measured.insert(MeasuredGpuLoad, usage->gpu);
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
