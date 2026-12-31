// The limits log: what held the CPU and the GPU back over time.
#include "diagsources.h"
#include "testingmodel_parts.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDateTime>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace healthtesting {

namespace {

QString scalar(const QString &value) {
    static const QRegularExpression pattern(QStringLiteral(R"(^(?:[0-9]{1,20}|0[xX][0-9a-fA-F]{1,16}|[YNyn])$)"));
    if (!pattern.match(value).hasMatch()) return {};
    if (value.compare(QLatin1String("y"), Qt::CaseInsensitive) == 0) return QStringLiteral("1");
    if (value.compare(QLatin1String("n"), Qt::CaseInsensitive) == 0) return QStringLiteral("0");
    bool ok = false;
    const auto n = value.toULongLong(&ok, value.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? 16 : 10);
    return ok ? QString::number(n) : QString();
}

}

LimitSample limitSample() {
    LimitSample out;
    out.power = powerSample();
    const QString base = QStringLiteral("/sys/class/firmware-attributes/");
    for (const auto &id : diagsrc::dir(base, {QStringLiteral("lenovo-wmi-other-*")}, 8)) {
        for (const auto *key : {"ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_cpu_cl",
                                "gpu_nv_ctgp", "gpu_nv_ppab", "gpu_nv_cpu_boost", "gpu_nv_ac_offset", "cpu_temp", "gpu_temp"}) {
            const QString path = base + id + QStringLiteral("/attributes/") + QLatin1String(key) + QStringLiteral("/current_value");
            bool ok = false;
            const auto value = diagsrc::read(path, 80).toInt(&ok);
            const QString unit = QLatin1String(key).endsWith(QLatin1String("_temp")) ? QStringLiteral(" (°C)") : QStringLiteral(" (W)");
            if (ok && value >= 0) out.limits.insert(id + QLatin1Char('/') + QLatin1String(key) + unit, value);
        }
    }
    if (!samePower(out.power, powerSample())) out.power.supply.clear();
    const QString pmf = QStringLiteral("/sys/bus/platform/drivers/amd-pmf");
    const auto devices = diagsrc::dir(pmf, {QStringLiteral("AMDI*")}, 16);
    out.actors.insert(QStringLiteral("AMD PMF"), devices.join(QStringLiteral(", ")));
    out.actors.insert(QStringLiteral("amd_pmf"), QFileInfo::exists(QStringLiteral("/sys/module/amd_pmf")) ? Text::tr("Module present") : QString());
    for (const char *key : {"smart_pc_support", "pb_actions_ms", "metrics_table_loop_ms"}) {
        const auto value = scalar(diagsrc::read(QStringLiteral("/sys/module/amd_pmf/parameters/") + QLatin1String(key), 80));
        out.actors.insert(QStringLiteral("amd_pmf/") + QLatin1String(key), value);
    }
    const auto bus = QDBusConnection::systemBus();
    const auto request = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
        QStringLiteral("/org/freedesktop/DBus"), QStringLiteral("org.freedesktop.DBus"), QStringLiteral("ListNames"));
    const QDBusReply<QStringList> reply = bus.call(request, QDBus::Block, 250);
    const auto names = reply.value();
    const bool ppd = names.contains(QStringLiteral("org.freedesktop.UPower.PowerProfiles")) ||
                     names.contains(QStringLiteral("net.hadess.PowerProfiles"));
    out.actors.insert(QStringLiteral("power-profiles-daemon"), reply.isValid() ? (ppd ? Text::tr("D-Bus service present") : Text::tr("D-Bus service absent")) : QString());
    out.actors.insert(QStringLiteral("tuned"), reply.isValid() ? (names.contains(QStringLiteral("com.redhat.tuned")) ? Text::tr("D-Bus service present") : Text::tr("D-Bus service absent")) : QString());
    return out;
}

std::optional<double> zenpowerPackage(const QString &root) {
    const QString base = QStringLiteral("/sys/class/hwmon/");
    for (const auto &chip : diagsrc::dir(root + base, {QStringLiteral("hwmon*")}, 64)) {
        if (rd(root, base + chip + QStringLiteral("/name")) != QLatin1String("zenpower")) continue;
        for (const auto &label : diagsrc::dir(root + base + chip, {QStringLiteral("power*_label")}, 16)) {
            if (rd(root, base + chip + QLatin1Char('/') + label) != QLatin1String("RAPL_P_Package")) continue;
            bool ok = false;
            const double uw = rd(root, base + chip + QLatin1Char('/') + QString(label).replace(QLatin1String("_label"), QLatin1String("_input"))).toDouble(&ok);
            if (ok && uw > 0) return uw / 1e6;
        }
    }
    return {};
}

QMap<QString, QString> cpuConditions(const QString &root) {
    QMap<QString, QString> out;
    const QString base = QStringLiteral("/sys/devices/system/cpu/cpufreq/");
    const auto policies = diagsrc::dir(root + base, {QStringLiteral("policy*")}, 512);
    const auto distinct = [&](const QString &file) {
        QStringList values;
        for (const auto &policy : policies) {
            const auto v = rd(root, base + policy + QLatin1Char('/') + file);
            if (!v.isEmpty() && !values.contains(v)) values << v;
        }
        values.sort();
        return values.join(QStringLiteral(", "));
    };
    out.insert(QStringLiteral("governor"), distinct(QStringLiteral("scaling_governor")));
    out.insert(QStringLiteral("epp"), distinct(QStringLiteral("energy_performance_preference")));
    out.insert(QStringLiteral("boost"), rd(root, base + QStringLiteral("boost")));
    const QString x3d = QStringLiteral("/sys/bus/platform/drivers/amd_x3d_vcache/");
    for (const auto &device : diagsrc::dir(root + x3d, {QStringLiteral("AMDI*")}, 4))
        out.insert(QStringLiteral("x3d"), rd(root, x3d + device + QStringLiteral("/amd_x3d_mode")));
    return out;
}

namespace {
constexpr double FanMargin = 100; // RPM above the idle range; many fans are reported in steps of 100
constexpr qint64 MaxGapMs = 12000; // two missed 5-second readings: what the battery did in between is unknown

QString clockTime(const QDateTime &at) { return at.toString(QStringLiteral("HH:mm:ss")); }

QString limitValue(const QString &key, double v) {
    const bool celsius = key.endsWith(QLatin1String("/cpu_temp")) || key.endsWith(QLatin1String("/gpu_temp"));
    return (celsius ? Text::tr("%1 °C") : Text::tr("%1 W")).arg(v, 0, 'f', 0);
}

std::optional<double> median(QList<double> v) {
    if (v.isEmpty()) return {};
    std::sort(v.begin(), v.end());
    return (v.at(v.size() / 2) + v.at((v.size() - 1) / 2)) / 2;
}

QString conditionLabel(const QString &key) {
    static const QMap<QString, const char *> labels{
        {QStringLiteral("scene"), QT_TRANSLATE_NOOP("HealthTesting", "Scene")},
        {QStringLiteral("scene_state"), QT_TRANSLATE_NOOP("HealthTesting", "Scene result")},
        {QStringLiteral("games"), QT_TRANSLATE_NOOP("HealthTesting", "Game sessions")},
        {QStringLiteral("x3d"), QT_TRANSLATE_NOOP("HealthTesting", "X3D mode")},
        {QStringLiteral("epp"), QT_TRANSLATE_NOOP("HealthTesting", "CPU energy preference (EPP)")},
        {QStringLiteral("governor"), QT_TRANSLATE_NOOP("HealthTesting", "CPU governor")},
        {QStringLiteral("boost"), QT_TRANSLATE_NOOP("HealthTesting", "CPU boost")},
        {QStringLiteral("charge_type"), QT_TRANSLATE_NOOP("HealthTesting", "Charge type")},
        {QStringLiteral("battery_status"), QT_TRANSLATE_NOOP("HealthTesting", "Battery status")},
    };
    return labels.contains(key) ? Text::tr(labels.value(key)) : key;
}

QString conditionText(const QString &key, const QString &value) {
    if (key == QLatin1String("scene_state") && !value.isEmpty()) return value == QLatin1String("partial") ? Text::tr("Partly applied") : Text::tr("Applied");
    if (key == QLatin1String("scene")) // quoted, so that a shared copy can replace the name and nothing else
        return value.isEmpty() ? Text::tr("None") : QStringLiteral("“%1”").arg(value);
    return value.isEmpty() && key == QLatin1String("scene_state") ? Text::tr("None") : shown(value);
}

QString measuredLabel(const QString &key) {
    return key == MeasuredGpuPower ? Text::tr("GPU power (W)") : key == MeasuredGpuLoad ? Text::tr("GPU load (%)")
         : key == MeasuredCpuLoad ? Text::tr("CPU load (%)") : key == MeasuredGpuTemp ? Text::tr("GPU temperature (°C)") : key == MeasuredCpuPower ? Text::tr("CPU package power (W)")
         : Text::tr("CPU temperature (°C)");
}
}

void LimitLog::event(const QDateTime &at, const QString &text, const QDateTime &since) {
    if (events_.size() < 5000) events_.append({at, text, since});
}

const QString CtgpLimit = QStringLiteral("/gpu_nv_ctgp (W)");

/// What one sample read, in one line: the settings, the driver's limit and the consumption stay apart.
static QString readingsText(const LimitSample &sample) {
    QStringList out;
    const auto whole = [](double v) { return QString::number(v, 'f', 0); };
    for (auto it = sample.limits.cbegin(); it != sample.limits.cend(); ++it) {
        if (it.key().endsWith(CtgpLimit)) out << QStringLiteral("cTGP %1 W").arg(whole(*it));
        if (it.key().startsWith(DriverLimit)) out << Text::tr("driver limit %1 W").arg(whole(*it));
    }
    for (const auto &key : {MeasuredGpuPower, MeasuredGpuLoad, MeasuredGpuTemp, MeasuredCpuPower, MeasuredCpuLoad, MeasuredCpuTemp})
        if (sample.measured.contains(key)) out << QStringLiteral("%1 %2").arg(measuredLabel(key), whole(sample.measured.value(key)));
    if (!sample.gpuHeld.isEmpty()) out << Text::tr("GPU clocks held back by: %1").arg(sample.gpuHeld);
    if (sample.batteryPct >= 0) out << Text::tr("battery %1%").arg(sample.batteryPct);
    return out.join(QStringLiteral(" · "));
}

QString loadName(Load load) {
    return load == Load::Cpu ? Text::tr("CPU load") : load == Load::Combined ? Text::tr("CPU and GPU load") : Text::tr("No load");
}

void LimitLog::setLoad(const QDateTime &at, Load load) {
    event(at, Text::tr("Load marked: %1").arg(loadName(load)));
    phases_.append({at, load, {}, {}, {}, {}, {}, {}, {}});
}

void LimitLog::count(Range &range, double value) {
    if (!range.count++) range = {value, value, value, value, 1};
    range.last = value;
    range.low = std::min(range.low, value);
    range.high = std::max(range.high, value);
}

void LimitLog::add(const LimitSample &sample, const QDateTime &at) {
    ++samples_;
    if (phases_.isEmpty()) phases_.append({at, Load::None, {}, {}, {}, {}, {}, {}, {}});
    auto &phase = phases_.last();
    for (auto it = sample.measured.cbegin(); it != sample.measured.cend(); ++it) phase.measured[it.key()] << it.value();
    if (!sample.gpuHeld.isEmpty()) ++phase.held[sample.gpuHeld];
    for (auto it = sample.dimms.cbegin(); it != sample.dimms.cend(); ++it) {
        if (!dimms_.contains(it.key())) dimms_.insert(it.key(), {*it, *it, {}, {}});
        auto &dimm = dimms_[it.key()];
        dimm.last = *it;
        phase.dimmPeak.insert(it.key(), std::max(phase.dimmPeak.value(it.key(), it->celsius), it->celsius));
        const auto alarm = [&at](Alarm &seen, const std::optional<bool> &on) {
            if (!on) return;
            if (!seen.read) seen.atStart = *on;
            else if (*on && !seen.now && !seen.appeared.isValid()) seen.appeared = at;
            seen.read = true;
            seen.now = *on;
        };
        alarm(dimm.max, it->maxAlarm);
        alarm(dimm.crit, it->critAlarm);
    }
    if (sample.link) {
        const auto &link = *sample.link;
        const bool busy = phase.load != Load::None && sample.measured.value(MeasuredGpuLoad) >= 50;
        if (link.speed > 0) { phase.speeds << link.speed; if (busy) phase.busySpeeds << link.speed; }
        if (link.width > 0) { phase.widths << link.width; if (busy) phase.busyWidths << link.width; }
        // Only what is new since the last reading counts; a total that went back was reset.
        const auto grown = [](const std::optional<double> &from, const std::optional<double> &to) { return from && to ? std::max(0., *to - *from) : 0; };
        if (link_ && link_->port == link.port) {
            phase.cor += grown(link_->cor, link.cor);
            phase.unc += grown(link_->unc, link.unc);
        }
        link_ = link;
    }
    const bool steady = last_.isValid() && last_.msecsTo(at) <= MaxGapMs && std::abs(sample.suspendNs - lastSuspendNs_) <= 10000000;
    trackFans(sample, at, steady);
    const auto watts = [&sample](const QString &key) { return sample.measured.contains(key) ? std::optional(sample.measured.value(key)) : std::nullopt; };
    const auto limit = [&sample](auto matches) -> std::optional<double> {
        for (auto it = sample.limits.cbegin(); it != sample.limits.cend(); ++it) if (matches(it.key())) return *it;
        return {};
    };
    power_.append({at, phase.load, watts(MeasuredCpuPower), watts(MeasuredGpuPower), samples_ > 1 && !steady, readingsText(sample),
                   limit([](const QString &key) { return key.endsWith(CtgpLimit); }), limit([](const QString &key) { return key.startsWith(DriverLimit); })});
    // A value that could not be read once did not change. No active scene is a value of its own.
    const auto changes = [&](QMap<QString, QString> &known, const QMap<QString, QString> &now) {
        for (auto it = now.cbegin(); it != now.cend(); ++it) {
            if (it.value().isEmpty() && !it.key().startsWith(QLatin1String("scene"))) continue;
            const bool charging = it.key() == QLatin1String("charge_type") || it.key() == QLatin1String("battery_status"); // no trigger of a limit
            if (!charging && known.contains(it.key()) && known.value(it.key()) != it.value())
                event(at, QStringLiteral("%1 %2 → %3").arg(conditionLabel(it.key()), conditionText(it.key(), known.value(it.key())), conditionText(it.key(), it.value())), last_);
            known.insert(it.key(), it.value());
        }
    };
    changes(actors_, sample.actors);
    changes(conditions_, sample.conditions);
    for (auto it = conditions_.cbegin(); it != conditions_.cend(); ++it)
        if (!firstConditions_.contains(it.key())) firstConditions_.insert(it.key(), *it);
    const auto scene = conditions_.value(QStringLiteral("scene"));
    const auto &profile = sample.power.profile, &supply = sample.power.supply;
    if (contexts_.isEmpty()) contexts_.append({at, profile, supply, scene, {}, {}});
    else {
        const auto &now = contexts_.last();
        Context next{at, now.profile, now.supply, scene, {}, {}};
        const bool newScene = scene != now.scene;
        const auto changed = [&](QString &known, const QString &now, const QString &name) {
            if (now.isEmpty() || now == known) return false;
            if (!known.isEmpty()) event(at, QStringLiteral("%1 %2 → %3").arg(name, known, now), last_);
            known = now;
            return true;
        };
        // Both calls must run: each one updates its field and records the change.
        const bool profileChanged = changed(next.profile, profile, Text::tr("Profile"));
        const bool supplyChanged = changed(next.supply, supply, Text::tr("Power source"));
        if (profileChanged || supplyChanged || newScene) contexts_.append(next);
    }
    auto &context = contexts_.last();
    if (sample.measured.contains(MeasuredGpuPower)) context.gpuWatts << sample.measured.value(MeasuredGpuPower);
    if (sample.measured.contains(MeasuredCpuPower)) context.cpuWatts << sample.measured.value(MeasuredCpuPower);
    if (sample.batteryPct >= 0) {
        if (context.firstPct < 0) context.firstPct = sample.batteryPct;
        context.lastPct = sample.batteryPct;
    }
    for (auto it = sample.measured.cbegin(); it != sample.measured.cend(); ++it) count(measured_[it.key()], it.value());
    if (!sample.cpuSource.isEmpty()) cpuSource_ = sample.cpuSource;
    trackBattery(sample, at);
    for (auto it = sample.limits.cbegin(); it != sample.limits.cend(); ++it) {
        const double value = it.value();
        count(ranges_[it.key()], value);
        if (!stable_.contains(it.key())) { stable_.insert(it.key(), value); continue; }
        // Dynamic Boost moves the driver's limit by fractions of a watt all the time.
        const bool driver = it.key().startsWith(DriverLimit);
        const auto same = [value, tolerance = driver ? 2 : 1](double other) { return std::abs(value - other) < tolerance; };
        auto &stable = stable_[it.key()];
        auto *change = current_.contains(it.key()) ? &changes_[current_.value(it.key())] : nullptr;
        if (change && change->end == End::Open) {
            if (!steady || change->seen != last_) change->end = End::Interrupted; // nobody saw how much longer it lasted
            else {
                change->seen = at;
                if (same(stable)) change->held = at;
            }
        }
        auto pending = pending_.take(it.key());
        if (!steady || pending.at != last_) pending = {}; // what happened in between is unknown
        if (pending.at.isValid() && !same(pending.value) && !driver && brief_.size() < 500)
            brief_.append({pending.since, pending.at, it.key(), stable, pending.value, contexts_.last().profile, contexts_.last().supply, {}, {}, End::Open});
        if (same(stable)) continue;
        if (pending.at.isValid() && same(pending.value)) {
            if (change && change->end == End::Open) change->end = End::Changed;
            current_.remove(it.key());
            if (changes_.size() < 500) {
                current_.insert(it.key(), changes_.size());
                changes_.append({pending.since, pending.at, it.key(), stable, value, contexts_.last().profile, contexts_.last().supply, at, at, End::Open});
            }
            stable = value;
        } else pending_.insert(it.key(), {last_, at, value});
    }
    last_ = at;
}

LimitLog::Loss LimitLog::currentLoss(const QString &end) const {
    return {drainFrom_, drainLast_, drainSeen_, drain_.pct, drain_.wh, drainType_, drainStatus_, end};
}

/// Battery lost with a confirmed charger, counted from this observation's own first reading.
void LimitLog::trackBattery(const LimitSample &sample, const QDateTime &at) {
    const bool steady = last_.isValid() && last_.msecsTo(at) <= MaxGapMs && std::abs(sample.suspendNs - lastSuspendNs_) <= 10000000;
    lastSuspendNs_ = sample.suspendNs;
    const auto close = [this](const QString &why) {
        if (drain_.recorded && losses_.size() < 500) losses_.append(currentLoss(why));
        drain_ = {};
    };
    if (!sample.adapterOnline) { close(Text::tr("Adapter disconnected or not confirmed")); return; }
    const auto step = drain_.advance(sample.batteryPct, sample.batteryWh, steady);
    if (step == acdrain::Stretch::Step::Grew && !drainSeen_.isValid()) drainSeen_ = at;
    if (step == acdrain::Stretch::Step::Ended) {
        close(!steady ? Text::tr("Readings missing or the machine slept")
              : sample.batteryPct < 0 && sample.batteryWh < 0 ? Text::tr("Battery reading lost") : Text::tr("Battery charging"));
        drain_.begin(sample.batteryPct, sample.batteryWh);
        batteryRead_ |= drain_.open;
        drainFrom_ = at;
        drainSeen_ = {};
    }
    drainLast_ = at;
    drainType_ = sample.conditions.value(QStringLiteral("charge_type"));
    drainStatus_ = sample.conditions.value(QStringLiteral("battery_status"));
}

void LimitLog::addLoss(diag::Report &out) const {
    auto losses = losses_;
    if (drain_.recorded) losses.append(currentLoss(Text::tr("End of the observation")));
    if (losses.isEmpty()) {
        if (batteryRead_) out.add(diag::Level::Info, Text::tr("No battery loss was observed while the adapter was connected."));
        return;
    }
    diag::Table t;
    t.title = Text::tr("Battery Loss on the Adapter");
    t.tab = diag::ReportTab::Course;
    t.headers = {Text::tr("Time"), Text::tr("Percentage points"), Text::tr("Energy (Wh)"), Text::tr("First seen"), Text::tr("Charge type"),
                 Text::tr("Battery status"), Text::tr("Ended by")};
    int points = 0;
    double energy = 0;
    for (const auto &loss : std::as_const(losses)) {
        t.add({QStringLiteral("%1 – %2").arg(clockTime(loss.from), clockTime(loss.to)), loss.pct > 0 ? QString::number(loss.pct) : QStringLiteral("—"),
               loss.wh > 0 ? QString::number(loss.wh, 'f', 2) : QStringLiteral("—"), clockTime(loss.seen), shown(loss.chargeType), shown(loss.status), loss.end},
              diag::Level::Review);
        points += loss.pct;
        energy += loss.wh;
    }
    QStringList lost;
    if (points > 0) lost << Text::tr("%1 percentage points").arg(points);
    if (energy > 0) lost << Text::tr("%1 Wh").arg(energy, 0, 'f', 2);
    out.add(diag::Level::Review, Text::tr("The battery lost %1 while the adapter was connected.").arg(lost.join(QStringLiteral(" · "))),
            Text::tr("Only loss inside this observation is counted. This alone does not show that the adapter is too weak or faulty."));
    out.tables << t;
}

/// Everything the observation saw, in order, also when no limit changed; and the conditions at both ends.
void LimitLog::addTimeline(diag::Report &out) const {
    if (power_.isEmpty()) return;
    struct Row { QDateTime at, since; QString text; diag::Level level = diag::Level::Info; };
    QList<Row> rows;
    for (const auto &event : events_) rows.append({event.at, event.since, event.text});
    const auto value = [](double v) { return QString::number(std::round(v * 10) / 10); };
    for (const auto &c : changes_) rows.append({c.at, c.since, QStringLiteral("%1 %2 → %3").arg(c.limit, value(c.from), value(c.to)), diag::Level::Review});
    for (const auto &c : brief_) rows.append({c.at, c.since, Text::tr("%1 %2 → %3 in one reading only").arg(c.limit, value(c.from), value(c.to))});
    auto losses = losses_;
    if (drain_.recorded) losses.append(currentLoss({}));
    for (const auto &loss : std::as_const(losses)) {
        const auto seen = std::find_if(power_.cbegin(), power_.cend(), [&loss](const PowerPoint &p) { return p.at >= loss.seen; });
        rows.append({loss.seen, seen == power_.cbegin() ? QDateTime() : std::prev(seen)->at, Text::tr("Battery loss on the adapter first seen"), diag::Level::Review});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.at < b.at; });
    rows.prepend({power_.first().at, {}, Text::tr("Observation started")});
    constexpr qsizetype MaxRows = 500;
    diag::Table t;
    t.title = Text::tr("Timeline");
    t.tab = diag::ReportTab::Course;
    t.headers = {Text::tr("Time"), Text::tr("Event"), Text::tr("Readings at that time")};
    t.note = Text::tr("Two times mean that it happened between two readings. Events close together need not have caused each other.");
    if (rows.size() > MaxRows) {
        t.note += QLatin1Char(' ') + Text::tr("Only the first %1 of %2 events are listed.").arg(MaxRows).arg(rows.size());
        rows.resize(MaxRows);
    }
    if (!ended.isEmpty()) rows.append({power_.last().at, {}, ended});
    for (const auto &row : std::as_const(rows)) {
        const auto sample = std::find_if(power_.cbegin(), power_.cend(), [&row](const PowerPoint &p) { return p.at >= row.at; });
        t.add({row.since.isValid() ? QStringLiteral("%1 – %2").arg(clockTime(row.since), clockTime(row.at)) : clockTime(row.at), row.text,
               shown(sample == power_.cend() ? power_.last().readings : sample->readings)}, row.level);
    }
    out.tables << t;
    diag::Table c;
    c.title = Text::tr("Conditions");
    c.tab = diag::ReportTab::Course;
    c.headers = {Text::tr("Condition"), Text::tr("First"), Text::tr("Last")};
    for (auto it = firstConditions_.cbegin(); it != firstConditions_.cend(); ++it)
        c.add({conditionLabel(it.key()), conditionText(it.key(), *it), conditionText(it.key(), conditions_.value(it.key()))});
    if (!c.rows.isEmpty()) out.tables << c;
}

/// Each firmware limit as the kernel and as the firmware method report it, at both ends of the observation.
void LimitLog::addSources(diag::Report &out) const {
    const auto time = [](const Sources &end) { return end.at.isValid() ? clockTime(end.at) : QStringLiteral("—"); };
    diag::Table t;
    t.title = Text::tr("Limit Sources at Start and End");
    t.tab = diag::ReportTab::Limits;
    t.headers = {Text::tr("Limit"), Text::tr("Kernel (sysfs)"), Text::tr("Firmware method (WMAE)"), Text::tr("Firmware default"),
                 Text::tr("Allowed range"), Text::tr("Step"), Text::tr("Assessment")};
    t.note = Text::tr("Read at %1 and %2. These two readings say nothing about the time between them. A default is what the firmware reports, not a verified value to restore.")
        .arg(time(first), time(last));
    QMap<QString, QPair<QJsonObject, QJsonObject>> rows;
    for (const auto &v : first.reply.value(QStringLiteral("limits")).toArray()) rows[v.toObject().value(QStringLiteral("id")).toString()].first = v.toObject();
    for (const auto &v : last.reply.value(QStringLiteral("limits")).toArray()) rows[v.toObject().value(QStringLiteral("id")).toString()].second = v.toObject();
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto &[a, b] = it.value();
        const auto shownAt = [&](const QJsonObject &o, const char *key) {
            const auto v = number(o.value(QLatin1String(key)));
            return v ? limitValue(it.key(), *v) : QStringLiteral("—");
        };
        const auto both = [&](const char *key) {
            const QString x = shownAt(a, key), y = shownAt(b, key);
            return x == y || a.isEmpty() || b.isEmpty() ? (a.isEmpty() ? y : x) : QStringLiteral("%1 → %2").arg(x, y);
        };
        const auto &any = b.isEmpty() ? a : b;
        const auto differ = [](const QJsonObject &o) {
            const auto x = number(o.value(QStringLiteral("sysfs"))), y = number(o.value(QStringLiteral("wmae")));
            return x && y && *x != *y;
        };
        const auto code = any.value(QStringLiteral("wmae_status")).toString();
        const bool compared = number(any.value(QStringLiteral("wmae"))) && number(any.value(QStringLiteral("sysfs")));
        const QString verdict = differ(a) || differ(b) ? Text::tr("The two sources differ")
            : compared ? Text::tr("Both sources agree")
            : code == QLatin1String("acpi_call_missing") ? Text::tr("Kernel value only: acpi_call is not loaded")
            : code == QLatin1String("gpu_unavailable") ? Text::tr("Kernel value only: the GPU is not available")
            : code == QLatin1String("unsupported") ? Text::tr("Kernel value only: firmware support was not verified")
            : code == QLatin1String("read_failed") ? Text::tr("Kernel value only: the firmware method did not answer")
            : Text::tr("Kernel value only");
        const bool ranged = number(any.value(QStringLiteral("max"))).has_value();
        const auto step = number(any.value(QStringLiteral("step")));
        t.add({it.key(), both("sysfs"), both("wmae"), shownAt(any, "default"),
               ranged ? QStringLiteral("%1 – %2").arg(shownAt(any, "min"), shownAt(any, "max")) : Text::tr("Not reported"),
               step ? QString::number(*step) : QStringLiteral("—"), verdict},
              differ(a) || differ(b) ? diag::Level::Review : diag::Level::Info);
    }
    if (std::any_of(t.levels.cbegin(), t.levels.cend(), [](diag::Level l) { return l == diag::Level::Review; }))
        out.add(diag::Level::Review, Text::tr("The kernel and the firmware method report different values for a limit."),
                Text::tr("Both are listed. The kernel's copy of a GPU limit without a range can be out of date."));
    for (const auto *end : {&first, &last})
        if (!end->error.isEmpty()) { out.add(diag::Level::Unknown, Text::tr("Limit sources could not be compared."), end->error); break; }
    if (first.reply.value(QStringLiteral("charger_weak")).toBool() || last.reply.value(QStringLiteral("charger_weak")).toBool())
        out.add(diag::Level::Review, Text::tr("The firmware rates the connected adapter below the machine's full power budget."),
                Text::tr("This is the firmware's own judgement and is separate from the measured battery loss."));
    if (!t.rows.isEmpty()) out.tables << t;
}

/// CPU and GPU under the loads the user marked. A lower CPU power is no changed setting by itself.
void LimitLog::addPhases(diag::Report &out) const {
    if (phases_.size() < 2) return;
    const auto typical = [](const Phase &phase, const QString &key) { return median(phase.measured.value(key)); };
    const auto text = [](const std::optional<double> &v) { return v ? QString::number(*v, 'f', 0) : QStringLiteral("—"); };
    diag::Table t;
    t.title = Text::tr("Marked Loads");
    t.tab = diag::ReportTab::Measured;
    t.headers = {Text::tr("Since"), Text::tr("Load"), Text::tr("CPU package, median (W)"), Text::tr("GPU power, median (W)"), Text::tr("CPU load, median (%)"),
                 Text::tr("GPU load, median (%)"), Text::tr("CPU / GPU peak (°C)"), Text::tr("GPU clocks held back by")};
    const Phase *cpu = nullptr, *combined = nullptr;
    for (const auto &phase : phases_) {
        const auto peak = [&](const QString &key) {
            const auto v = phase.measured.value(key);
            return text(v.isEmpty() ? std::nullopt : std::optional(*std::max_element(v.cbegin(), v.cend())));
        };
        QStringList held;
        for (auto it = phase.held.cbegin(); it != phase.held.cend(); ++it) held << QStringLiteral("%1 (%2)").arg(it.key()).arg(it.value());
        t.add({clockTime(phase.at), loadName(phase.load), text(typical(phase, MeasuredCpuPower)), text(typical(phase, MeasuredGpuPower)),
               text(typical(phase, MeasuredCpuLoad)), text(typical(phase, MeasuredGpuLoad)),
               QStringLiteral("%1 / %2").arg(peak(MeasuredCpuTemp), peak(MeasuredGpuTemp)), held.isEmpty() ? QStringLiteral("—") : held.join(QStringLiteral(" · "))});
        if (phase.measured.value(MeasuredCpuPower).size() < 3) continue;
        if (phase.load == Load::Cpu) { cpu = &phase; combined = nullptr; }
        if (phase.load == Load::Combined && cpu && !combined) combined = &phase;
    }
    t.note = Text::tr("The number after a reason is how many readings showed it.");
    out.tables.insert(std::min<qsizetype>(1, out.tables.size()), t);
    if (!combined) return;
    const double alone = *typical(*cpu, MeasuredCpuPower), together = *typical(*combined, MeasuredCpuPower);
    if (alone - together < 5) return;
    QStringList why;
    const bool changed = std::any_of(changes_.cbegin(), changes_.cend(), [&](const Change &c) { return !c.limit.startsWith(DriverLimit) && c.at >= cpu->at; });
    why << (changed ? Text::tr("A limit changed after the CPU load began; see Limit Changes.") : Text::tr("No limit setting was seen to change."));
    const auto limit = [this](const char *name) {
        for (auto it = ranges_.cbegin(); it != ranges_.cend(); ++it)
            if (it.key().endsWith(QLatin1Char('/') + QLatin1String(name) + QStringLiteral(" (W)"))) return QString::number(it->last);
        return QString();
    };
    if (const auto sustained = limit("ppt_pl1_spl"), cross = limit("ppt_cpu_cl"); !sustained.isEmpty() && !cross.isEmpty())
        why << Text::tr("The firmware sets %1 W for the CPU alone and %2 W for CPU and GPU together.").arg(sustained, cross);
    const auto before = typical(*cpu, MeasuredCpuLoad), after = typical(*combined, MeasuredCpuLoad);
    if (before && after && *before - *after >= 15) why << Text::tr("CPU load also fell from %1% to %2%, so lower demand can explain it.").arg(*before, 0, 'f', 0).arg(*after, 0, 'f', 0);
    out.add(diag::Level::Info, Text::tr("The CPU used %1 W less with the GPU under load (%2 W → %3 W).").arg(alone - together, 0, 'f', 0).arg(alone, 0, 'f', 0).arg(together, 0, 'f', 0),
            why.join(QLatin1Char(' ')));
}

void LimitLog::trackFans(const LimitSample &sample, const QDateTime &at, bool steady) {
    for (auto it = sample.fans.cbegin(); it != sample.fans.cend(); ++it) {
        auto &series = fans_[it.key()];
        FanReading next{at, it->rpm, it->source, 0, {}};
        if (!series.isEmpty()) {
            const auto &before = series.last();
            if (before.source != next.source) next.cut = Text::tr("Reading source changed");
            else if (!steady || before.at != last_) next.cut = Text::tr("Readings missing");
            next.run = before.run + !next.cut.isEmpty();
        }
        series.append(next);
    }
}

/// How long each fan took to rise after a marked load began and to come back after it ended.
void LimitLog::addFans(diag::Report &out) const {
    diag::Table t;
    t.title = Text::tr("Fan Response");
    t.tab = diag::ReportTab::Measured;
    t.headers = {Text::tr("Load since"), Text::tr("Fan"), Text::tr("Idle range (RPM)"), Text::tr("Highest under load (RPM)"), Text::tr("Rose after"), Text::tr("Back to idle after")};
    t.note = Text::tr("Counted from when you marked the load, as the time between two readings. A rise is two readings in a row more than %1 RPM above the idle range just before the load; the way back is two within it.").arg(FanMargin);
    for (qsizetype p = 1; p < phases_.size(); ++p) {
        if (phases_.at(p).load == Load::None || phases_.at(p - 1).load != Load::None) continue;
        const QDateTime idleFrom = phases_.at(p - 1).at, begin = phases_.at(p).at;
        QDateTime end, next; // of the load, and of the idle time after it
        for (auto q = p + 1; q < phases_.size() && !next.isValid(); ++q) {
            if (!end.isValid() && phases_.at(q).load == Load::None) end = phases_.at(q).at;
            else if (end.isValid() && phases_.at(q).load != Load::None) next = phases_.at(q).at;
        }
        for (auto fan = fans_.cbegin(); fan != fans_.cend(); ++fan) {
            QList<FanReading> idle, load, after;
            for (const auto &r : *fan) {
                if (r.at >= idleFrom && r.at < begin) idle << r;
                else if (r.at >= begin && (!end.isValid() || r.at < end)) load << r;
                else if (end.isValid() && r.at >= end && (!next.isValid() || r.at < next)) after << r;
            }
            if (load.isEmpty()) continue;
            // Only the readings just before the load, from one unbroken series: an earlier load may still have been cooling down.
            if (idle.size() > 10) idle = idle.last(10);
            while (!idle.isEmpty() && idle.first().run != idle.last().run) idle.removeFirst();
            const auto rpm = [](const FanReading &a, const FanReading &b) { return a.rpm < b.rpm; };
            const auto name = Text::tr("Fan %1").arg(fan.key()), since = QStringLiteral("%1 · %2").arg(clockTime(begin), loadName(phases_.at(p).load));
            const auto top = QString::number(std::max_element(load.cbegin(), load.cend(), rpm)->rpm, 'f', 0);
            if (idle.size() < 3) {
                t.add({since, name, Text::tr("Too few readings"), top, Text::tr("Unknown"), Text::tr("Unknown")}, diag::Level::Unknown);
                continue;
            }
            const double low = std::min_element(idle.cbegin(), idle.cend(), rpm)->rpm, high = std::max_element(idle.cbegin(), idle.cend(), rpm)->rpm;
            const int run = idle.last().run;
            // The first of two readings in a row on the wanted side, as "10 – 15 s"; `none` when there is no such pair.
            const auto first = [&](const QList<FanReading> &readings, const QDateTime &from, QDateTime before, bool above, const QString &none) {
                for (qsizetype i = 0; i < readings.size(); ++i) {
                    const auto &r = readings.at(i);
                    const auto side = [&](const FanReading &x) { return x.run == run && (x.rpm > high + FanMargin) == above; };
                    if (r.run != run) {
                        const auto cut = std::find_if(fan->cbegin(), fan->cend(), [run](const FanReading &x) { return x.run == run + 1; });
                        return cut->cut;
                    }
                    if (side(r) && i + 1 < readings.size() && side(readings.at(i + 1)))
                        return Text::tr("%1 – %2 s").arg(std::max<qint64>(0, from.secsTo(before))).arg(from.secsTo(r.at));
                    before = r.at;
                }
                return none;
            };
            const auto rise = first(load, begin, idle.last().at, true, Text::tr("No lasting rise"));
            const bool rose = std::adjacent_find(load.cbegin(), load.cend(), [&](const FanReading &a, const FanReading &b) {
                return a.run == run && b.run == run && a.rpm > high + FanMargin && b.rpm > high + FanMargin; }) != load.cend();
            t.add({since, name, low == high ? QString::number(low, 'f', 0) : QStringLiteral("%1 – %2").arg(low, 0, 'f', 0).arg(high, 0, 'f', 0), top, rise,
                   !rose ? QStringLiteral("—") : first(after, end, load.last().at, false, Text::tr("Not seen in this observation"))});
        }
    }
    if (!t.rows.isEmpty()) out.tables << t;
}

/// Memory module temperatures by load, with the alarm bits as they were at the start and as they appeared.
void LimitLog::addDimms(diag::Report &out) const {
    diag::Table t;
    t.title = Text::tr("Memory Module Temperatures");
    t.tab = diag::ReportTab::Measured;
    t.headers = {Text::tr("Module"), Text::tr("First (°C)"), Text::tr("Highest by load (°C)"), Text::tr("High / critical limit (°C)"),
                 Text::tr("High alarm"), Text::tr("Critical alarm"), Text::tr("Assessment")};
    t.note = Text::tr("An alarm bit can stay set from an earlier time, and reading it can clear it. An alarm at the start does not show when the limit was passed, and no alarm shows whether the memory is stable.");
    const auto celsius = [](const std::optional<double> &v) { return v ? QString::number(*v, 'f', 2) : QStringLiteral("—"); };
    const auto alarm = [](const Alarm &a) {
        if (!a.read) return Text::tr("Not reported");
        QStringList seen;
        if (a.atStart) seen << Text::tr("At the start");
        if (a.appeared.isValid()) seen << Text::tr("Appeared at %1").arg(clockTime(a.appeared));
        return seen.isEmpty() ? Text::tr("None") : seen.join(QStringLiteral(" · "));
    };
    QStringList hot;
    for (auto it = dimms_.cbegin(); it != dimms_.cend(); ++it) {
        QStringList peaks;
        double peak = it->first.celsius;
        for (const auto &phase : phases_)
            if (phase.dimmPeak.contains(it.key())) {
                const double value = phase.dimmPeak.value(it.key());
                peak = std::max(peak, value);
                peaks << (phases_.size() < 2 ? celsius(value) : QStringLiteral("%1 %2").arg(loadName(phase.load), celsius(value)));
            }
        const auto limit = it->last.max ? it->last.max : it->last.crit;
        const bool over = limit && peak >= *limit, appeared = it->max.appeared.isValid() || it->crit.appeared.isValid();
        const bool atStart = it->max.atStart || it->crit.atStart;
        if (over || appeared) hot << it.key();
        t.add({it.key(), celsius(it->first.celsius), peaks.join(QStringLiteral(" · ")), QStringLiteral("%1 / %2").arg(celsius(it->last.max), celsius(it->last.crit)),
               alarm(it->max), alarm(it->crit),
               over ? Text::tr("Reached its limit") : appeared ? Text::tr("Alarm appeared, readings below the limit")
               : atStart ? (limit ? Text::tr("Alarm at the start, readings below the limit") : Text::tr("Alarm at the start"))
               : limit ? Text::tr("Below its limit") : Text::tr("No limit reported")},
              over || appeared ? diag::Level::Review : limit ? diag::Level::Info : diag::Level::Unknown);
    }
    if (t.rows.isEmpty()) return;
    if (!hot.isEmpty())
        out.add(diag::Level::Review, Text::tr("A memory module reached its temperature limit or raised an alarm: %1.").arg(hot.join(QStringLiteral(", "))),
                Text::tr("The limit is the one stored in the module's sensor. This does not show a memory error."));
    out.tables << t;
}

/// The GPU's link under the marked loads. It slows down when idle, so only readings with a busy GPU are judged.
void LimitLog::addLink(diag::Report &out) const {
    const bool combined = std::any_of(phases_.cbegin(), phases_.cend(), [](const Phase &p) { return p.load == Load::Combined; });
    if (!link_) {
        if (combined) out.add(diag::Level::Unknown, Text::tr("The GPU's PCIe link was not read."), Text::tr("It is read only with live GPU readings on and while the GPU is awake."));
        return;
    }
    const auto gts = [](double v) { return QString::number(v); };
    std::optional<int> code;
    for (const auto *end : {&first, &last})
        if (const auto v = end->reply.value(QStringLiteral("pcie_targets")).toObject().value(link_->port).toObject().value(QStringLiteral("code")).toInt(); v >= 1 && v <= 7) code = v;
    const double target = code ? QList<double>{2.5, 5, 8, 16, 32, 64, 128}.at(*code - 1) : 0;
    diag::Table t;
    t.title = Text::tr("GPU Link");
    t.tab = diag::ReportTab::Measured;
    t.headers = {Text::tr("Since"), Text::tr("Load"), Text::tr("Speed (GT/s)"), Text::tr("Width"), Text::tr("With a busy GPU"), Text::tr("New corrected errors"), Text::tr("New uncorrected errors")};
    t.note = Text::tr("One link, shared by %1. Both ends can do %2 GT/s ×%3; the port's target is %4. A slower link while the GPU is idle is normal. The errors are those of the GPU and its port, counted while the GPU was awake.")
        .arg(link_->functions.join(QStringLiteral(", ")), link_->maxSpeed > 0 ? gts(link_->maxSpeed) : QStringLiteral("—"), link_->maxWidth > 0 ? QString::number(link_->maxWidth) : QStringLiteral("—"),
             target > 0 ? Text::tr("%1 GT/s").arg(target) : Text::tr("not known"));
    const auto range = [](const auto &values, const QString &prefix) {
        if (values.isEmpty()) return QStringLiteral("—");
        const auto [low, high] = std::minmax_element(values.cbegin(), values.cend());
        return prefix + (*low == *high ? QString::number(*low) : QStringLiteral("%1 – %2").arg(*low).arg(*high));
    };
    const QString times = QString(QChar(0x00d7));
    QList<double> speeds;
    QList<int> widths;
    double cor = 0, unc = 0;
    for (const auto &phase : phases_) {
        speeds += phase.busySpeeds;
        widths += phase.busyWidths;
        cor += phase.cor;
        unc += phase.unc;
        t.add({clockTime(phase.at), loadName(phase.load), range(phase.speeds, {}), range(phase.widths, times),
               phase.busySpeeds.isEmpty() ? QStringLiteral("—") : QStringLiteral("%1 (%2)").arg(range(phase.busySpeeds, {})).arg(phase.busySpeeds.size()),
               link_->cor ? QString::number(phase.cor) : QStringLiteral("—"), link_->unc ? QString::number(phase.unc) : QStringLiteral("—")},
              phase.cor > 0 || phase.unc > 0 ? diag::Level::Review : diag::Level::Info);
    }
    const double expected = target > 0 && link_->maxSpeed > 0 ? std::min(target, link_->maxSpeed) : link_->maxSpeed;
    if (speeds.size() < 3 || widths.size() < 3 || expected <= 0 || link_->maxWidth <= 0) {
        if (phases_.size() > 1)
            out.add(diag::Level::Unknown, Text::tr("The GPU's link under load could not be judged."),
                    Text::tr("This needs at least three readings of the link with 50% GPU load or more while a load is marked."));
    } else {
        const double speed = *std::max_element(speeds.cbegin(), speeds.cend());
        const int width = *std::max_element(widths.cbegin(), widths.cend());
        if (speed < expected || width < link_->maxWidth)
            out.add(diag::Level::Review, Text::tr("The GPU's link stayed at %1 GT/s ×%2 under load; %3 GT/s ×%4 was expected.").arg(gts(speed)).arg(width).arg(gts(expected)).arg(link_->maxWidth),
                    target > 0 ? Text::tr("The port's target speed and both ends allow more.") : Text::tr("The port's target speed was not read, so a lower setting there can explain it."));
        else
            out.add(diag::Level::Info, Text::tr("The GPU's link reached %1 GT/s ×%2 under load.").arg(gts(speed)).arg(width),
                    target > 0 && target < link_->maxSpeed ? Text::tr("The port's target speed keeps it below the %1 GT/s both ends can do.").arg(link_->maxSpeed) : QString());
    }
    if (cor > 0 || unc > 0)
        out.add(diag::Level::Review, Text::tr("The GPU's link reported new errors: %1 corrected, %2 uncorrected.").arg(cor).arg(unc),
                Text::tr("Errors counted before the observation are left out. The table shows under which load they came; this does not name the cause."));
    out.tables << t;
}

/// How long the new value stayed. `next` = the change that ended it.
QString LimitLog::heldText(const Change &change, const Change *next) {
    if (change.end != End::Changed || !next)
        return Text::tr("at least %1 s").arg(change.at.secsTo(change.held)) + (change.end == End::Interrupted ? QStringLiteral(" · ") + Text::tr("readings interrupted") : QString());
    const auto time = Text::tr("%1 – %2 s").arg(change.at.secsTo(change.held)).arg(change.since.secsTo(next->at));
    return std::abs(next->to - change.from) < 1 ? QStringLiteral("%1 · %2").arg(time, Text::tr("then back to %1").arg(QString::number(std::round(next->to * 10) / 10))) : time;
}

diag::Report LimitLog::report() const {
    auto out = healthtesting::report(QStringLiteral("limits"), Text::tr("Power Limit Changes"));
    const auto time = clockTime;
    const auto number = [](double value) { return QString::number(std::round(value * 10) / 10); };
    diag::Table changes, limits, contexts, measured, brief, actors;
    changes.title = Text::tr("Limit Changes");
    changes.headers = {Text::tr("Time"), Text::tr("Limit"), Text::tr("Before"), Text::tr("After"), Text::tr("Profile"), Text::tr("Power source"), Text::tr("Time at the new value"), Text::tr("At the same time")};
    changes.note = Text::tr("At the same time lists events from five seconds before the last old value to five seconds after the first new one. Near does not mean cause.");
    const auto nearby = [this](const Change &change) {
        QStringList near;
        for (const auto &event : events_)
            if (event.at >= change.since.addSecs(-5) && event.at <= change.at.addSecs(5) && !near.contains(event.text)) near << event.text;
        return near;
    };
    int unexplained = 0, driverChanges = 0;
    QString driverLimit;
    bool firmwareChanged = false;
    for (qsizetype i = 0; i < changes_.size(); ++i) {
        const auto &change = changes_.at(i);
        const auto next = std::find_if(changes_.cbegin() + i + 1, changes_.cend(), [&](const Change &c) { return c.limit == change.limit; });
        const auto near = nearby(change);
        // The driver moves its limit with the load (Dynamic Boost), so such a change needs no trigger.
        const bool driver = change.limit.startsWith(DriverLimit);
        if (driver) { ++driverChanges; driverLimit = change.limit; }
        else unexplained += near.isEmpty();
        firmwareChanged |= !driver && !change.limit.startsWith(QLatin1String("SMU "));
        changes.add({time(change.at), change.limit, number(change.from), number(change.to), shown(change.profile), shown(change.supply),
                     heldText(change, next == changes_.cend() ? nullptr : &*next), near.isEmpty() ? Text::tr("Nothing seen") : near.join(QStringLiteral("; "))}, near.isEmpty() && !driver ? diag::Level::Review : diag::Level::Info);
    }
    const auto settings = changes_.size() - driverChanges;
    const bool enough = std::any_of(ranges_.cbegin(), ranges_.cend(), [](const Range &range) { return range.count >= 3; });
    if (unexplained)
        out.add(diag::Level::Review, Text::tr("%1 of %2 limit changes had no visible trigger.").arg(unexplained).arg(settings),
                Text::tr("No profile or power source change, ACPI event, suspend or Centurion helper run was seen near them. The firmware or another program changed the limit."),
                Text::tr("Check the visible power policy interfaces, stop one of them and observe again."));
    else if (settings)
        out.add(diag::Level::Info, Text::tr("Each of the %1 limit changes has an event near it.").arg(settings),
                Text::tr("The same event before every change of a limit is the likely trigger."));
    else if (enough)
        out.add(diag::Level::Info, Text::tr("No persistent limit change observed."), Text::tr("Check the min and max columns for brief changes."));
    else
        out.add(diag::Level::Unknown, Text::tr("Not enough readable samples."), Text::tr("A limit needs at least three readable samples. Check whether the firmware or ryzen_smu exports one."));
    if (!brief_.isEmpty()) out.add(diag::Level::Info, Text::tr("%1 brief changes").arg(brief_.size()),
                                   Text::tr("These values appeared in one reading only and are not counted as a change."));
    // What the driver allows and what the GPU draws are separate from the firmware's settings.
    const auto gpu = measured_.value(MeasuredGpuPower);
    if (driverChanges)
        out.add(diag::Level::Info, Text::tr("The GPU limit reported by the driver changed %1 times, between %2 W and %3 W.").arg(driverChanges)
                    .arg(number(ranges_.value(driverLimit).low), number(ranges_.value(driverLimit).high)),
                (firmwareChanged ? Text::tr("A firmware limit also changed; compare the times in the table.") : Text::tr("The firmware limits that could be read stayed the same."))
                    + QLatin1Char(' ') + Text::tr("Dynamic Boost can move this limit with the load. The component that changed it could not be identified."));
    else if (std::none_of(changes_.cbegin(), changes_.cend(), [](const Change &c) { return c.limit.contains(QLatin1String("/gpu_nv_")); })
             && gpu.high - gpu.first >= 20) { // a CPU limit says nothing about the GPU
        const bool driverRead = std::any_of(ranges_.keyBegin(), ranges_.keyEnd(), [](const QString &key) { return key.startsWith(DriverLimit); });
        out.add(diag::Level::Info, Text::tr("GPU power rose from %1 W to %2 W without a lasting change of a GPU limit.").arg(gpu.first, 0, 'f', 0).arg(gpu.high, 0, 'f', 0),
                driverRead ? Text::tr("Only consumption changed. A heavier load explains this without a change of settings.")
                           : Text::tr("The driver did not report its limit, so a change there cannot be ruled out."));
    }
    limits.title = Text::tr("Observed Limits");
    limits.headers = {Text::tr("Limit"), Text::tr("First"), Text::tr("Last"), Text::tr("Min / max"), Text::tr("Readable samples")};
    limits.note = Text::tr("SMU rows are the limits the CPU applies now. The others are the settings the firmware reports.")
        + (std::any_of(ranges_.keyBegin(), ranges_.keyEnd(), [](const QString &key) { return key.startsWith(DriverLimit); })
               ? QLatin1Char(' ') + Text::tr("The NVIDIA driver row is the limit the driver enforces.") : QString());
    const auto addRange = [&](diag::Table &table, const QString &name, const Range &range) {
        table.add({name, number(range.first), number(range.last), QStringLiteral("%1 / %2").arg(number(range.low), number(range.high)),
                   QStringLiteral("%1 / %2").arg(range.count).arg(samples_)});
    };
    for (auto it = ranges_.cbegin(); it != ranges_.cend(); ++it) addRange(limits, it.key(), *it);
    measured.title = Text::tr("Measured During the Observation");
    measured.headers = {Text::tr("Reading"), Text::tr("First"), Text::tr("Last"), Text::tr("Min / max"), Text::tr("Readable samples")};
    if (!cpuSource_.isEmpty()) measured.note = Text::tr("CPU package power comes from %1.").arg(cpuSource_);
    for (auto it = measured_.cbegin(); it != measured_.cend(); ++it) addRange(measured, measuredLabel(it.key()), *it);
    brief.title = Text::tr("Brief Changes");
    brief.headers = {Text::tr("Time"), Text::tr("Limit"), Text::tr("Before"), Text::tr("Single reading"), Text::tr("At the same time")};
    for (const auto &change : brief_) {
        const auto near = nearby(change);
        brief.add({time(change.at), change.limit, number(change.from), number(change.to), near.isEmpty() ? Text::tr("Nothing seen") : near.join(QStringLiteral("; "))});
    }
    contexts.title = Text::tr("Profile, Power Source and Scene");
    contexts.headers = {Text::tr("Since"), Text::tr("Profile"), Text::tr("Power source"), Text::tr("Scene"), Text::tr("GPU power, median (W)"),
                        Text::tr("CPU package, median (W)"), Text::tr("Battery")};
    for (const auto &context : contexts_) {
        const auto scene = conditionText(QStringLiteral("scene"), context.scene);
        if (!context.scene.isEmpty() && !out.privateNames.contains(scene)) out.privateNames.insert(scene, QStringLiteral("#%1").arg(out.privateNames.size() + 1));
        const auto typical = [&](const QList<double> &watts) { const auto m = median(watts); return m ? number(*m) : QStringLiteral("—"); };
        const auto percent = [](int pct) { return Text::tr("%1%").arg(pct); };
        contexts.add({time(context.at), shown(context.profile), shown(context.supply), scene,
                      typical(context.gpuWatts), typical(context.cpuWatts), context.firstPct < 0 ? QStringLiteral("—")
                      : context.firstPct == context.lastPct ? percent(context.lastPct) : QStringLiteral("%1 → %2").arg(percent(context.firstPct), percent(context.lastPct))});
    }
    actors.title = Text::tr("Visible Power Policy Interfaces");
    actors.headers = {Text::tr("Interface"), Text::tr("Last reading")};
    for (auto it = actors_.cbegin(); it != actors_.cend(); ++it) actors.add({it.key(), shown(it.value())});
    using Tab = diag::ReportTab;
    for (auto *table : {&changes, &limits, &brief, &actors}) table->tab = Tab::Limits;
    contexts.tab = Tab::Course;
    measured.tab = Tab::Measured;
    for (const auto &table : {changes, limits, contexts, measured, brief}) if (!table.rows.isEmpty()) out.tables << table;
    addTimeline(out);
    addPhases(out);
    addFans(out);
    addDimms(out);
    addLink(out);
    addLoss(out);
    addSources(out);
    if (!actors.rows.isEmpty()) out.tables << actors;
    if (!effectiveError.isEmpty()) out.limits << Text::tr("The CPU's effective limits were not read. %1").arg(effectiveError);
    out.limits << Text::tr("Visible modules and D-Bus services are candidates. Samples do not identify which process or firmware changed a limit.");
    return out;
}

}  // namespace healthtesting
