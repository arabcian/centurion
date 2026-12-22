#include "testingsampler.h"

#include "diagsources.h"
#include "nvml.h"
#include "scenes.h"
#include "sysinfo.h"

#include <QDir>

using healthtesting::LimitSample;

LimitSampler::LimitSampler() = default;
LimitSampler::~LimitSampler() = default;

void LimitSampler::readGpu(LimitSample::Gpu &gpu, bool live) {
    const QString base = QStringLiteral("/sys/bus/pci/devices/");
    QStringList found;
    for (const auto &id : diagsrc::dir(base))
        if (diagsrc::read(base + id + QStringLiteral("/vendor"), 16) == QLatin1String("0x10de")
            && diagsrc::read(base + id + QStringLiteral("/class"), 16).startsWith(QLatin1String("0x03"))) found << id;
    // NVML attaches to every NVIDIA GPU: with more than one, "this one is awake" is not enough.
    if (found.size() == 1) {
        gpu.address = found.first();
        gpu.runtime = diagsrc::read(base + gpu.address + QStringLiteral("/power/runtime_status"), 32);
    }
    if (!live || gpu.runtime != QLatin1String("active") || (nvml_ && address_ != gpu.address)) {
        nvml_.reset();
        return;
    }
    if (!nvml_) {
        nvml_.reset(Nvml::open(gpu.address.toLatin1()));
        address_ = gpu.address;
        if (!nvml_) return;
    }
    if (const auto mw = nvml_->powerMw()) gpu.watts = *mw / 1000.0;
    if (const auto mw = nvml_->enforcedLimitMw()) gpu.limitWatts = *mw / 1000.0;
    if (const auto c = nvml_->temp()) gpu.celsius = *c;
    if (const auto usage = nvml_->usage()) gpu.usage = usage->gpu;
    if (const auto mask = nvml_->eventReasons()) gpu.reasons = throttleText(*mask);
}

LimitSample LimitSampler::sample(bool liveGpu) {
    LimitSample out;
    out.suspendNs = sysinfo::suspendOffsetNs();
    out.power = healthtesting::powerSample();
    const QString base = QStringLiteral("/sys/class/firmware-attributes/");
    for (const auto &id : diagsrc::dir(base, {QStringLiteral("lenovo-wmi-other-*")}, 8)) {
        for (const auto *key : {"ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_cpu_cl", "gpu_nv_ctgp", "gpu_nv_ppab",
                                "gpu_nv_cpu_boost", "gpu_nv_ac_offset", "cpu_temp", "gpu_temp"}) {
            const QString path = base + id + QStringLiteral("/attributes/") + QLatin1String(key) + QStringLiteral("/current_value");
            bool ok = false;
            const auto value = diagsrc::read(path, 80).toInt(&ok);
            if (ok && value >= 0) out.limits.insert(id + QLatin1Char('/') + QLatin1String(key), QString::number(value));
        }
    }
    const auto after = healthtesting::powerSample();
    if (after.boot != out.power.boot || after.supply != out.power.supply || after.profile != out.power.profile) out.power.supply.clear();

    out.conditions = healthtesting::cpuConditions();
    const auto scene = scenes::activeScene();
    out.conditions.insert(QStringLiteral("scene"), scene);
    out.conditions.insert(QStringLiteral("scene_state"), scene.isEmpty() ? QString() : scenes::activeScenePartial() ? QStringLiteral("partial") : QStringLiteral("complete"));
    out.conditions.insert(QStringLiteral("games"), QString::number(scenes::gameSessions()));
    out.actors = healthtesting::powerActors();

    out.cpuWatts = healthtesting::zenpowerPackage();
    if (out.cpuWatts) out.cpuSource = QStringLiteral("zenpower RAPL_P_Package");
    else {
        const auto reading = sysinfo::presentationReading(sysinfo::PresentationMetric::PackagePower);
        if (reading.packageWatts && reading.fresh()) {
            out.cpuWatts = reading.packageWatts;
            out.cpuSource = QStringLiteral("RAPL (powercap)");
        }
    }
    out.cpuCelsius = sysinfo::cpuTempC();
    readGpu(out.gpu, liveGpu);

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
