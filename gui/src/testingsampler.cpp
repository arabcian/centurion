#include "testingsampler.h"

#include "advanceddiagnostics.h"
#include "diagsources.h"
#include "healthcenter.h"
#include "nvml.h"
#include "scenes.h"
#include "sysinfo.h"

#include <QDateTime>
#include <QDir>

using healthtesting::LimitSample;

LimitSampler::LimitSampler() = default;
LimitSampler::~LimitSampler() = default;

/// The only NVIDIA display controller and its runtime PM state; neither read wakes it.
static void findGpu(LimitSample::Gpu &gpu) {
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
}

void LimitSampler::readGpu(LimitSample::Gpu &gpu, bool live) {
    findGpu(gpu);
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
    LimitSample::Gpu gpu;
    findGpu(gpu);
    if (gpu.runtime == QLatin1String("active"))
        if (const std::unique_ptr<Nvml> nvml{Nvml::open(gpu.address.toLatin1())})
            if (const auto used = nvml->memoryUsed()) out.insert(QStringLiteral("vram_mib"), double(*used >> 20));
    return out;
}

healthtesting::SleepEvidence sleepEvidence() {
    healthtesting::SleepEvidence out;
    const auto in = advanceddiagnostics::sleepInputsFromSystem();
    out.sleeps = in.sleeps;
    out.died = in.died;
    out.inflight = in.inflight;
    out.boot = in.currentBoot;
    const auto log = diagsrc::savedLog(diagsrc::SavedLog::Health, 3000);
    out.eventsRead = log.files[1].state == diagsrc::LogFileState::Read;
    for (const auto &line : log.lines)
        if (line.kind == QLatin1String("xid") || line.kind == QLatin1String("gsp")) out.events << line;
    for (const auto &item : healthcenter::loadStore(QStringLiteral("sleep-diffs")).value(QStringLiteral("items")).toArray()) {
        const auto before = item.toObject().value(QStringLiteral("before")).toObject(), after = item.toObject().value(QStringLiteral("after")).toObject();
        out.differences.append({before.value(QStringLiteral("t")).toInteger(), after.value(QStringLiteral("t")).toInteger(), healthcenter::sleepDiff(before, after)});
    }
    return out;
}
