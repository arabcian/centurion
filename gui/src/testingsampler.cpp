#include "testingsampler.h"

#include "advanceddiagnostics.h"
#include "diagsources.h"
#include "healthcenter.h"
#include "nvml.h"
#include "scenes.h"
#include "sysinfo.h"

#include <QDateTime>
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

void LimitSampler::readGpu(LimitSample &sample) {
    const QString address = findGpu();
    if (!gpuAwake(address) || (nvml_ && address_ != address)) {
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
