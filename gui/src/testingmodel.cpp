#include "testingmodel.h"

#include "acdrain.h"
#include "diagsources.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDir>
#include <QFileInfo>
#include <QJsonValue>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <tuple>

namespace healthtesting {
namespace {
class Text { Q_DECLARE_TR_FUNCTIONS(HealthTesting) };

QString rd(const QString &root, const QString &path) { return diagsrc::read(root + path, 4096); }
QString shown(const QString &v) { return v.isEmpty() ? Text::tr("Unknown") : v; }

diag::Report report(const QString &code, const QString &title) {
    diag::Report out;
    out.code = QStringLiteral("testing-") + code;
    out.title = title;
    return out;
}

bool samePower(const PowerSample &a, const PowerSample &b) {
    return !a.boot.isEmpty() && a.boot == b.boot && !a.supply.isEmpty() && a.supply == b.supply
        && !a.profile.isEmpty() && a.profile == b.profile;
}

std::optional<double> number(const QJsonValue &v) {
    if (!v.isDouble() || !std::isfinite(v.toDouble())) return {};
    return v.toDouble();
}

QString countDelta(const QJsonValue &before, const QJsonValue &after) {
    const auto a = number(before), b = number(after);
    if (!a || !b || *a < 0 || *b < *a) return Text::tr("Unknown");
    return QString::number(*b - *a, 'f', 0);
}

struct Draw {
    double median = 0, spread = 0;
};
std::optional<Draw> draw(const QList<PowerSample> &samples) {
    if (samples.size() < 5 || samples.first().supply != QLatin1String("battery")) return {};
    QList<double> watts;
    for (const auto &sample : samples) {
        if (!samePower(samples.first(), sample) || !sample.watts || !std::isfinite(*sample.watts)) return {};
        watts.append(*sample.watts);
    }
    std::sort(watts.begin(), watts.end());
    const qsizetype mid = watts.size() / 2;
    return Draw{(watts.at(mid) + watts.at((watts.size() - 1) / 2)) / 2, watts.last() - watts.first()};
}

struct Parameter {
    const char *key;
    const char *purpose;
};
const Parameter parameters[] = {
    {"S0ixPowerManagementVideoMemoryThreshold", QT_TRANSLATE_NOOP("HealthTesting", "Compare suspend and resume with S0ix enabled, using the same VRAM load.")},
    {"EnablePCIeErrorRecovery", QT_TRANSLATE_NOOP("HealthTesting", "Compare naturally occurring AER and Xid events across otherwise equivalent runs.")},
    {"RestrictProfilingToAdminUsers", QT_TRANSLATE_NOOP("HealthTesting", "Check the required profiler as your normal user. Relaxing the restriction grants wider access to GPU performance counters.")},
    {"EnableGpuFirmwareLogs", QT_TRANSLATE_NOOP("HealthTesting", "Check whether firmware messages add useful context to a repeatable GSP problem.")},
};
/// Not edited here, but they decide what a suspend or power experiment can show.
const char *const relatedParameters[] = {"UseKernelSuspendNotifiers", "PreserveVideoMemoryAllocations",
                                         "EnableS0ixPowerManagement", "DynamicPowerManagement"};

QString scalar(const QString &value) {
    static const QRegularExpression pattern(QStringLiteral(R"(^(?:[0-9]{1,20}|0[xX][0-9a-fA-F]{1,16}|[YNyn])$)"));
    if (!pattern.match(value).hasMatch()) return {};
    if (value.compare(QLatin1String("y"), Qt::CaseInsensitive) == 0) return QStringLiteral("1");
    if (value.compare(QLatin1String("n"), Qt::CaseInsensitive) == 0) return QStringLiteral("0");
    bool ok = false;
    const auto n = value.toULongLong(&ok, value.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? 16 : 10);
    return ok ? QString::number(n) : QString();
}

QString hex(uint code) { return QStringLiteral("0x%1").arg(code, 2, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x")); }

struct PcieControl {
    QString device, name, identity, value;
    QString endpoint;
};

QMap<QString, PcieControl> pcieControls(const QJsonObject &snapshot) {
    QMap<QString, PcieControl> controls;
    const auto devices = snapshot.value("power_settings").toObject();
    for (auto it = devices.begin(); it != devices.end(); ++it) {
        const auto device = it.value().toObject();
        const auto settings = device.value("settings").toObject();
        for (auto setting = settings.begin(); setting != settings.end(); ++setting) {
            const bool link = setting.key().startsWith(QLatin1String("l")) || setting.key() == QLatin1String("clkpm");
            const auto port = device.value("port").toString();
            const auto address = link && !port.isEmpty() ? port : it.key();
            auto identity = device.value("identity").toString();
            if (setting.key() == QLatin1String("apst_latency_us")) {
                const auto controller = device.value("apst_identity").toString();
                identity = identity.isEmpty() || controller.isEmpty() ? QString() : identity + QLatin1Char('/') + controller;
            }
            if (link) {
                const auto parentIdentity = device.value("port_identity").toString();
                identity = parentIdentity.isEmpty() || identity.isEmpty() ? QString() : parentIdentity + QLatin1Char('/') + identity;
            }
            const auto key = address + QLatin1Char('/') + setting.key();
            if (!controls.contains(key)) controls.insert(key, {address, setting.key(), identity, setting.value().toString(), it.key()});
        }
    }
    const auto policy = snapshot.value("aspm_policy").toString();
    if (!policy.isEmpty()) {
        controls.insert(QStringLiteral("aspm_policy"), {Text::tr("System"), QStringLiteral("aspm_policy"),
                        snapshot.value("boot").toString(), policy, {}});
    }
    return controls;
}

QString controlLabel(const QString &name) {
    if (name == QLatin1String("runtime_pm")) return Text::tr("Runtime PM");
    if (name == QLatin1String("autosuspend_delay_ms")) return Text::tr("Autosuspend delay (ms)");
    if (name == QLatin1String("apst_latency_us")) return Text::tr("APST latency tolerance (µs)");
    if (name == QLatin1String("d3cold_allowed")) return Text::tr("D3cold allowed");
    if (name == QLatin1String("aspm_policy")) return Text::tr("ASPM policy");
    static const QMap<QString, QString> labels{
        {QStringLiteral("l1_aspm"), QStringLiteral("ASPM L1")}, {QStringLiteral("l1_1_aspm"), QStringLiteral("ASPM L1.1")},
        {QStringLiteral("l1_2_aspm"), QStringLiteral("ASPM L1.2")}, {QStringLiteral("l0s_aspm"), QStringLiteral("ASPM L0s")},
        {QStringLiteral("l1_1_pcipm"), QStringLiteral("PCI-PM L1.1")}, {QStringLiteral("l1_2_pcipm"), QStringLiteral("PCI-PM L1.2")},
        {QStringLiteral("clkpm"), QStringLiteral("Clock PM")},
    };
    return labels.value(name);
}

QString shownSetting(const QString &v, const QString &name) {
    if (name == QLatin1String("autosuspend_delay_ms") || name == QLatin1String("apst_latency_us")) return shown(v);
    if (v == QLatin1String("0")) return Text::tr("Disabled");
    if (v == QLatin1String("1")) return Text::tr("Enabled");
    return shown(v);
}

QString aerIncrease(const QJsonObject &first, const QJsonObject &last, bool &errors) {
    const auto start = first.value("aer").toString().split(QStringLiteral(" / "));
    const auto end = last.value("aer").toString().split(QStringLiteral(" / "));
    QStringList deltas;
    for (int i = 0; i < 3; ++i) {
        bool x = false, y = false;
        const auto a = start.value(i).toULongLong(&x), b = end.value(i).toULongLong(&y);
        if (x && y && b >= a) { deltas << QString::number(b - a); errors |= b > a; }
        else deltas << Text::tr("Unknown");
    }
    return deltas.join(QStringLiteral(" / "));
}

std::optional<qulonglong> counterIncrease(const QJsonValue &start, const QJsonValue &end) {
    bool firstOk = false, lastOk = false;
    const auto first = start.toString().toULongLong(&firstOk), last = end.toString().toULongLong(&lastOk);
    if (!firstOk || !lastOk || last < first) return {};
    return last - first;
}

bool matchesDevice(const QJsonObject &first, const QJsonObject &last) {
    const auto identity = first.value("identity").toString();
    return !identity.isEmpty() && identity == last.value("identity").toString();
}
}

PowerSample powerSample(const QString &root) {
    PowerSample out;
    out.boot = rd(root, QStringLiteral("/proc/sys/kernel/random/boot_id"));
    const QString base = QStringLiteral("/sys/class/platform-profile");
    const QStringList handlers = diagsrc::dir(root + base, {QStringLiteral("platform-profile-*")}, 128);
    for (const QString &handler : handlers) {
        const QString folder = base + QLatin1Char('/') + handler;
        if (rd(root, folder + QStringLiteral("/name")) == QLatin1String("lenovo-wmi-gamezone")) {
            out.profile = rd(root, folder + QStringLiteral("/profile"));
            break;
        }
    }
    if (out.profile.isEmpty()) out.profile = rd(root, QStringLiteral("/sys/firmware/acpi/platform_profile"));

    bool external = false, discharging = false, complete = true, otherBattery = false;
    double watts = 0;
    const QString ps = QStringLiteral("/sys/class/power_supply/");
    for (const QString &name : diagsrc::dir(root + ps, {QStringLiteral("*")}, 64)) {
        const QString path = ps + name;
        if (rd(root, path + QStringLiteral("/scope")) == QLatin1String("Device")) continue;
        const QString type = rd(root, path + QStringLiteral("/type"));
        if (type != QLatin1String("Battery")) {
            external |= rd(root, path + QStringLiteral("/online")) == QLatin1String("1");
            continue;
        }
        if (rd(root, path + QStringLiteral("/present")) == QLatin1String("0")) continue;
        const QString status = rd(root, path + QStringLiteral("/status"));
        if (status != QLatin1String("Discharging")) {
            otherBattery |= status != QLatin1String("Not charging") && status != QLatin1String("Full");
            continue;
        }
        discharging = true;
        bool ok = false;
        const double power = rd(root, path + QStringLiteral("/power_now")).toDouble(&ok);
        if (ok && power > 0 && std::isfinite(power)) watts += power / 1e6;
        else {
            bool currOk = false, voltOk = false;
            const double curr = rd(root, path + QStringLiteral("/current_now")).toDouble(&currOk);
            const double volt = rd(root, path + QStringLiteral("/voltage_now")).toDouble(&voltOk);
            if (currOk && voltOk && curr != 0 && volt > 0 && std::isfinite(curr * volt)) watts += std::abs(curr) * volt / 1e12;
            else complete = false;
        }
    }
    if (external) out.supply = QStringLiteral("AC");
    else if (discharging) {
        out.supply = QStringLiteral("battery");
        if (complete && !otherBattery) out.watts = watts;
    }
    return out;
}

diag::Report pcieState(const LinkRun &run) {
    auto out = report(QStringLiteral("pcie"), Text::tr("PCIe Link Experiment"));
    out.tables = run.report.tables;
    if (!run.targetsError.isEmpty()) out.add(diag::Level::Unknown, Text::tr("Target register read unavailable"), run.targetsError);
    diag::Table power;
    power.title = Text::tr("PCIe Power State");
    power.headers = {Text::tr("PCI address"), Text::tr("Upstream port"), Text::tr("Runtime state"),
                     Text::tr("PCI power state"), Text::tr("D3cold allowed")};
    power.note = Text::tr("D3cold depends on the device, other functions and the upstream port. Width is shown in the link tables.");
    const auto devices = run.snapshot.value("power_settings").toObject();
    for (auto it = devices.begin(); it != devices.end(); ++it) {
        const auto data = it.value().toObject();
        const auto allowed = data.value("settings").toObject().value("d3cold_allowed").toString();
        power.add({it.key(), shown(data.value("port").toString()), shown(data.value("runtime_status").toString()),
                   shown(data.value("power_state").toString()), shownSetting(allowed, QStringLiteral("d3cold_allowed"))});
    }
    if (!power.rows.isEmpty()) out.tables.prepend(power);
    return out;
}

diag::Report pcieComparison(const LinkRun &a, const LinkRun &b) {
    const auto &latest = a.captureOrder > b.captureOrder ? a : b;
    auto out = pcieState(latest);
    const QString error = b.targetsError.isEmpty() ? a.targetsError : b.targetsError;
    if (!error.isEmpty() && error != latest.targetsError)
        out.add(diag::Level::Unknown, Text::tr("Target register read unavailable"), error);
    if (a.power.isEmpty() || b.power.isEmpty()) {
        out.add(diag::Level::Info, Text::tr("Capture both A and B to compare readings."));
        diag::Table values;
        values.title = Text::tr("Captured PCIe Settings");
        values.headers = {Text::tr("PCI address"), Text::tr("Setting"), Text::tr("Value")};
        const auto controls = pcieControls(latest.snapshot);
        for (const auto &control : controls) values.add({control.device, controlLabel(control.name), shownSetting(control.value, control.name)});
        if (!values.rows.isEmpty()) out.tables.prepend(values);
        return out;
    }

    const auto valuesA = draw(a.power), valuesB = draw(b.power);
    const auto linksA = a.snapshot.value(QStringLiteral("links")).toObject();
    const auto linksB = b.snapshot.value(QStringLiteral("links")).toObject();
    const auto startLinksA = a.start.value("links").toObject(), startLinksB = b.start.value("links").toObject();
    const bool context = samePower(a.power.first(), b.power.first()) &&
        std::all_of(a.power.cbegin(), a.power.cend(), [&](const auto &s) { return samePower(s, a.power.first()); }) &&
        std::all_of(b.power.cbegin(), b.power.cend(), [&](const auto &s) { return samePower(s, a.power.first()); }) &&
        (!a.closingPower || samePower(*a.closingPower, a.power.first())) &&
        (!b.closingPower || samePower(*b.closingPower, a.power.first()));
    diag::Table links;
    links.title = Text::tr("Matching Endpoints");
    links.headers = {Text::tr("Endpoint"), Text::tr("Link A"), Text::tr("Link B"), Text::tr("Target A → B"),
                     Text::tr("AER between captures (corr / non-fatal / fatal)")};
    QSet<QString> changedPorts;
    bool targetDrift = false;
    bool errors = false;
    for (auto it = linksA.begin(); it != linksA.end() && context; ++it) {
        const auto first = it.value().toObject(), last = linksB.value(it.key()).toObject();
        if (!matchesDevice(first, last)) continue;
        const QString firstTarget = first.value(QStringLiteral("target_speed")).toString(), lastTarget = last.value(QStringLiteral("target_speed")).toString();
        const QString port = first.value(QStringLiteral("port")).toString();
        if (!port.isEmpty() && port == last.value("port").toString() && !firstTarget.isEmpty() && !lastTarget.isEmpty()) {
            const auto stableTarget = [&](const QJsonObject &start, const QJsonObject &end) {
                return matchesDevice(start, end) && start.value("port") == end.value("port") &&
                       start.value("target_speed") == end.value("target_speed");
            };
            if (!stableTarget(startLinksA.value(it.key()).toObject(), first) ||
                !stableTarget(startLinksB.value(it.key()).toObject(), last)) targetDrift = true;
            else if (firstTarget != lastTarget) changedPorts.insert(port);
        }
        const bool reverse = a.captureOrder > b.captureOrder;
        links.add({it.key(), shown(first.value(QStringLiteral("link")).toString()), shown(last.value(QStringLiteral("link")).toString()),
                   QStringLiteral("%1 → %2").arg(shown(firstTarget), shown(lastTarget)),
                   aerIncrease(reverse ? last : first, reverse ? first : last, errors)});
    }
    if (!links.rows.isEmpty()) out.tables.prepend(links);

    diag::Table values;
    values.title = Text::tr("PCIe Settings A/B");
    values.headers = {Text::tr("PCI address"), Text::tr("Setting"), QStringLiteral("A"), QStringLiteral("B")};
    values.note = Text::tr("Each column shows the value at the start and end of its capture when those readings differ.");
    const auto aStart = pcieControls(a.start), aEnd = pcieControls(a.snapshot);
    const auto bStart = pcieControls(b.start), bEnd = pcieControls(b.snapshot);
    QMap<QString, PcieControl> changedSettings;
    QSet<QString> keys;
    for (const auto *set : {&aStart, &aEnd, &bStart, &bEnd})
        for (auto it = set->begin(); it != set->end(); ++it) keys.insert(it.key());
    auto orderedKeys = keys.values();
    orderedKeys.sort();
    bool incompleteSettings = false;
    for (const auto &key : orderedKeys) {
        const auto sa = aStart.value(key), ea = aEnd.value(key), sb = bStart.value(key), eb = bEnd.value(key);
        const auto description = bEnd.value(key, aEnd.value(key, bStart.value(key, sa)));
        const auto displayed = [&](const PcieControl &first, const PcieControl &last) {
            return first.value == last.value ? shownSetting(last.value, description.name) :
                QStringLiteral("%1 → %2").arg(shownSetting(first.value, description.name), shownSetting(last.value, description.name));
        };
        const bool verified = context && !sa.identity.isEmpty() && sa.identity == ea.identity && sa.identity == sb.identity &&
            sa.identity == eb.identity && !sa.value.isEmpty() && !sb.value.isEmpty() && sa.value == ea.value && sb.value == eb.value;
        const bool changed = verified && ea.value != eb.value;
        incompleteSettings |= !verified;
        if (changed) changedSettings.insert(key, description);
        values.add({description.device, controlLabel(description.name), displayed(sa, ea), displayed(sb, eb)},
                   changed ? diag::Level::Review : verified ? diag::Level::Info : diag::Level::Unknown);
    }
    if (!values.rows.isEmpty()) out.tables.prepend(values);

    diag::Table aer;
    aer.title = Text::tr("AER Increase per Capture");
    aer.headers = {Text::tr("PCI address"), Text::tr("Counter scope"),
                   Text::tr("A (corr / non-fatal / fatal)"), Text::tr("B (corr / non-fatal / fatal)")};
    diag::Table aerTypes, residency;
    aerTypes.title = Text::tr("AER Error Types per Capture");
    aerTypes.headers = {Text::tr("PCI address"), Text::tr("Device error counter"), QStringLiteral("A"), QStringLiteral("B")};
    residency.title = Text::tr("Runtime PM Time per Capture");
    residency.headers = {Text::tr("PCI address"), Text::tr("A active / suspended (ms)"), Text::tr("B active / suspended (ms)")};
    const auto startDevicesA = a.start.value("power_settings").toObject(), endDevicesA = a.snapshot.value("power_settings").toObject();
    const auto startDevicesB = b.start.value("power_settings").toObject(), endDevicesB = b.snapshot.value("power_settings").toObject();
    for (auto it = endDevicesA.begin(); it != endDevicesA.end() && context; ++it) {
        const auto ea = it.value().toObject(), eb = endDevicesB.value(it.key()).toObject();
        const auto sa = startDevicesA.value(it.key()).toObject(), sb = startDevicesB.value(it.key()).toObject();
        if (!matchesDevice(ea, eb) || !matchesDevice(sa, ea) || !matchesDevice(sb, eb)) continue;
        const auto amount = [](const std::optional<qulonglong> &value) {
            return value ? QString::number(*value) : Text::tr("Unknown");
        };
        const auto activeA = counterIncrease(sa.value("active_ms"), ea.value("active_ms"));
        const auto activeB = counterIncrease(sb.value("active_ms"), eb.value("active_ms"));
        const auto suspendedA = counterIncrease(sa.value("suspended_ms"), ea.value("suspended_ms"));
        const auto suspendedB = counterIncrease(sb.value("suspended_ms"), eb.value("suspended_ms"));
        if (activeA || activeB || suspendedA || suspendedB) {
            residency.add({it.key(), QStringLiteral("%1 / %2").arg(amount(activeA), amount(suspendedA)),
                           QStringLiteral("%1 / %2").arg(amount(activeB), amount(suspendedB))});
        }
        const auto firstTypes = sa.value("aer_details").toObject(), lastTypes = ea.value("aer_details").toObject();
        const auto otherStart = sb.value("aer_details").toObject(), otherEnd = eb.value("aer_details").toObject();
        QStringList counters = lastTypes.keys();
        for (const auto &name : otherEnd.keys()) if (!lastTypes.contains(name)) counters << name;
        counters.sort();
        for (const auto &name : counters) {
            const auto deltaA = counterIncrease(firstTypes.value(name), lastTypes.value(name));
            const auto deltaB = counterIncrease(otherStart.value(name), otherEnd.value(name));
            if (deltaA.value_or(0) || deltaB.value_or(0)) {
                aerTypes.add({it.key(), name, amount(deltaA), amount(deltaB)}, diag::Level::Review);
                errors = true;
            }
        }
        if (sa.value("root_aer") != ea.value("root_aer") || sb.value("root_aer") != ea.value("root_aer") ||
            eb.value("root_aer") != ea.value("root_aer")) continue;
        if (sa.value("aer").toString().isEmpty() && ea.value("aer").toString().isEmpty() &&
            sb.value("aer").toString().isEmpty() && eb.value("aer").toString().isEmpty()) continue;
        const auto aDelta = aerIncrease(sa, ea, errors), bDelta = aerIncrease(sb, eb, errors);
        aer.add({it.key(), ea.value("root_aer").toBool() ? Text::tr("Root port total") : Text::tr("Device"), aDelta, bDelta});
    }
    if (!aer.rows.isEmpty()) {
        if (a.windowMs > 0 && b.windowMs > 0)
            aer.note = Text::tr("Capture durations A %1 s · B %2 s. Compare counts over similar durations.")
                .arg(a.windowMs / 1000.0, 0, 'f', 1).arg(b.windowMs / 1000.0, 0, 'f', 1);
        out.tables.insert(values.rows.isEmpty() ? 0 : 1, aer);
    }

    if (!residency.rows.isEmpty()) out.tables.insert(values.rows.isEmpty() ? 0 : 1, residency);
    if (!aerTypes.rows.isEmpty()) out.tables.insert(values.rows.isEmpty() ? 0 : 1, aerTypes);

    const auto changes = changedPorts.size() + changedSettings.size();
    bool sameLink = true;
    if (changedSettings.size() == 1 && changedPorts.isEmpty()) {
        const auto control = changedSettings.first();
        const auto first = linksA.value(control.endpoint).toObject(), last = linksB.value(control.endpoint).toObject();
        const auto startA = startLinksA.value(control.endpoint).toObject(), startB = startLinksB.value(control.endpoint).toObject();
        const auto link = first.value("link").toString();
        const auto target = first.value("target_speed").toString();
        sameLink = matchesDevice(first, last) && matchesDevice(startA, first) && matchesDevice(startB, last) &&
            !link.isEmpty() && link != QStringLiteral("—") && last.value("link") == first.value("link") &&
            startA.value("link") == first.value("link") && startB.value("link") == first.value("link") &&
            !target.isEmpty() && last.value("target_speed") == first.value("target_speed") &&
            startA.value("target_speed") == first.value("target_speed") && startB.value("target_speed") == first.value("target_speed");
        if (!sameLink) out.add(diag::Level::Unknown, Text::tr("A fixed PCIe generation and width could not be verified for the changed setting."));
    }
    if (!context) out.add(diag::Level::Unknown, Text::tr("Power source, profile or boot differed or was unverified."));
    else if (changes == 0) out.add(diag::Level::Info, Text::tr("No PCIe setting change was verified on a matching device or link."));
    else if (changes > 1) out.add(diag::Level::Review, Text::tr("More than one PCIe value changed, including any coupled ASPM states."));
    if (context && (incompleteSettings || targetDrift))
        out.add(diag::Level::Unknown, Text::tr("Some PCIe values changed during a capture, were unreadable or belonged to a different device."));
    if (errors) out.add(diag::Level::Review, Text::tr("One or more PCIe error counters increased in the observed interval."));
    if (a.latencyMs && b.latencyMs) {
        out.add(diag::Level::Info, Text::tr("Workload latency A %1 ms · B %2 ms · Δ %3 ms")
                .arg(*a.latencyMs, 0, 'f', 3).arg(*b.latencyMs, 0, 'f', 3).arg(*b.latencyMs - *a.latencyMs, 0, 'f', 3),
                Text::tr("Entered from an external workload measurement."));
    } else if (a.latencyMs || b.latencyMs) {
        out.add(diag::Level::Unknown, Text::tr("Enter workload latency for both captures to compare it."));
    }
    if (context && valuesA && valuesB) {
        const double delta = valuesB->median - valuesA->median;
        const double noise = std::max({0.5, valuesA->spread, valuesB->spread});
        QString conclusion;
        if (changes != 1 || incompleteSettings || targetDrift || !sameLink)
            conclusion = Text::tr("Attribution requires one verified PCIe setting change.");
        else if (std::abs(delta) > noise)
            conclusion = Text::tr("The difference exceeds the observed variation. Repeat in B/A order under the same workload before drawing a conclusion.");
        else conclusion = Text::tr("The difference is within the observed variation or 0.5 W.");
        out.add(diag::Level::Info, Text::tr("Battery draw A %1 W · B %2 W · Δ %3 W")
            .arg(valuesA->median, 0, 'f', 1).arg(valuesB->median, 0, 'f', 1).arg(delta, 0, 'f', 1), conclusion);
    } else out.add(diag::Level::Unknown, Text::tr("Comparable battery draw was unavailable."));
    return out;
}

diag::Report nvmeThermal(const QJsonObject &before, const QJsonObject &now) {
    auto out = report(QStringLiteral("nvme"), Text::tr("NVMe Thermal Experiment"));
    diag::Table table;
    table.title = Text::tr("Controller Thermal Settings");
    table.headers = {Text::tr("Controller"), Text::tr("HCTM"), Text::tr("Allowed range"), Text::tr("Warning / critical"), Text::tr("Active T1 / T2"),
                     Text::tr("Temperature"), Text::tr("Headroom"), Text::tr("New T1 / T2 events")};
    const auto temperature = [](const QJsonValue &v, bool threshold) {
        const auto n = number(v);
        if (!n) return Text::tr("Unknown");
        if (threshold && *n == 0) return Text::tr("Off");
        return Text::tr("%1 °C").arg(*n - (threshold ? 273.0 : 0.0), 0, 'f', 0);
    };
    QMap<QString, QJsonObject> saved;
    const QString boot = now.value(QStringLiteral("boot")).toString();
    if (!boot.isEmpty() && boot == before.value(QStringLiteral("boot")).toString())
        for (const auto &item : before.value(QStringLiteral("controllers")).toArray()) {
            const auto d = item.toObject();
            const QString id = d.value(QStringLiteral("identity")).toString();
            if (!id.isEmpty()) saved.insert(id, d);
        }
    for (const auto &item : now.value(QStringLiteral("controllers")).toArray()) {
        const auto dev = item.toObject(), thermal = dev.value(QStringLiteral("thermal")).toObject(), smart = dev.value(QStringLiteral("smart")).toObject();
        const auto previous = saved.value(dev.value(QStringLiteral("identity")).toString());
        const bool matching = previous.value(QStringLiteral("model")) == dev.value(QStringLiteral("model"))
            && previous.value(QStringLiteral("firmware")) == dev.value(QStringLiteral("firmware"));
        const auto old = matching ? previous.value(QStringLiteral("smart")).toObject() : QJsonObject{};
        const auto name = dev.value(QStringLiteral("name")).toString();
        const auto cap = thermal.value(QStringLiteral("supported"));
        const auto t1 = thermal.value(QStringLiteral("tmt1_k")), t2 = thermal.value(QStringLiteral("tmt2_k"));
        const auto temp = smart.value(QStringLiteral("temp_c"));
        double limit = 0;
        for (const auto &v : {t1, t2, thermal.value(QStringLiteral("warning_k"))}) {
            const double candidate = v.toDouble();
            if (candidate > 0 && (limit == 0 || candidate < limit)) limit = candidate;
        }
        QString headroom = Text::tr("Unknown");
        if (limit > 0 && number(temp)) headroom = Text::tr("%1 °C").arg(limit - 273.0 - temp.toDouble(), 0, 'f', 0);
        const auto pair = [&](const char *x, const char *y) {
            return QStringLiteral("%1 / %2").arg(temperature(thermal.value(QLatin1String(x)), true),
                                                  temperature(thermal.value(QLatin1String(y)), true));
        };
        table.add({name, cap.isBool() ? (cap.toBool() ? Text::tr("Supported") : Text::tr("Unsupported")) : Text::tr("Unknown"),
                   pair("min_k","max_k"), pair("warning_k","critical_k"), pair("tmt1_k","tmt2_k"),
                   temperature(temp, false), headroom,
                   QStringLiteral("%1 / %2").arg(countDelta(old.value(QStringLiteral("throttle_light")), smart.value(QStringLiteral("throttle_light"))),
                        countDelta(old.value(QStringLiteral("throttle_heavy")), smart.value(QStringLiteral("throttle_heavy"))))});
        const auto status = thermal.value(QStringLiteral("status")).toString();
        const auto min = number(thermal.value(QStringLiteral("min_k")));
        const auto max = number(thermal.value(QStringLiteral("max_k")));
        const auto outside = [&](const QJsonValue &value) {
            const auto kelvin = number(value);
            return min && max && kelvin && *kelvin > 0 && (*kelvin < *min || *kelvin > *max);
        };
        if (outside(t1) || outside(t2) || (t1.toDouble() > 0 && t2.toDouble() > 0 && t1.toDouble() > t2.toDouble()))
            out.add(diag::Level::Review, Text::tr("%1 reports unexpected active thermal thresholds.").arg(name));
        if (!status.isEmpty()) out.add(diag::Level::Unknown, name, status);
        if (thermal.isEmpty()) out.add(diag::Level::Unknown, name, dev.value(QStringLiteral("smart_status")).toString());
    }
    table.note = Text::tr("Headroom uses the lowest readable enabled threshold or warning temperature. Counter deltas require the same controller and boot.");
    if (table.rows.isEmpty()) out.add(diag::Level::Unknown, Text::tr("No NVMe controller was found."));
    else out.tables << table;
    return out;
}

QJsonObject nvidiaSnapshot(const QString &root) {
    QMap<QString, QString> proc;
    for (const auto &line : diagsrc::read(root + QStringLiteral("/proc/driver/nvidia/params"), 16384).split(QLatin1Char('\n'))) {
        const auto colon = line.indexOf(QLatin1Char(':'));
        if (colon > 0) proc.insert(line.left(colon).trimmed(), scalar(line.mid(colon + 1).trimmed().remove(QLatin1Char('"'))));
    }
    const auto running = [&](const QString &key) {
        const QString base = QStringLiteral("/sys/module/nvidia/parameters/");
        QString value, source;
        for (const QString &filename : {QStringLiteral("NVreg_") + key, key}) {
            const QString path = base + filename;
            if (value.isEmpty() && QFileInfo::exists(root + path)) {
                value = scalar(rd(root, path));
                source = value.isEmpty() ? QStringLiteral("unreadable") : QStringLiteral("sysfs");
            }
        }
        if (value.isEmpty()) {
            value = proc.value(key);
            if (!value.isEmpty()) source = QStringLiteral("procfs");
        }
        return QJsonObject{{"value", value}, {"source", source}};
    };
    QJsonObject fields;
    for (const auto &param : parameters) fields.insert(QLatin1String(param.key), running(QLatin1String(param.key)));
    QJsonObject related;
    for (const auto *key : relatedParameters) related.insert(QLatin1String(key), running(QLatin1String(key)));
    return QJsonObject{{"version", rd(root, QStringLiteral("/sys/module/nvidia/version"))},
                       {"boot", rd(root, QStringLiteral("/proc/sys/kernel/random/boot_id"))},
                       {"s0ix", running(QStringLiteral("EnableS0ixPowerManagement")).value(QStringLiteral("value"))},
                       {"options", fields}, {"related", related}};
}

namespace {
bool sameOption(const QString &a, const QString &b) {
    const auto x = scalar(a), y = scalar(b);
    return x.isEmpty() || y.isEmpty() ? a == b : x == y;
}

/// Where one option is configured: Centurion's own file and everything else, in modprobe's order.
struct OptionConfig {
    QString saved, final;   // Centurion's override; the value of the last source
    QStringList others;     // "file = value"
    bool ours = false;      // Centurion's file is the last source
};
OptionConfig optionConfig(const QJsonObject &config, const QString &name) {
    OptionConfig out;
    const QString file = config.value(QStringLiteral("file")).toString();
    for (const auto &item : config.value(QStringLiteral("params")).toArray()) {
        const auto param = item.toObject();
        if (param.value(QStringLiteral("name")).toString() != name || param.value(QStringLiteral("module")).toString() != QLatin1String("nvidia")) continue;
        for (const auto &entry : param.value(QStringLiteral("sources")).toArray()) {
            const QString source = entry.toObject().value(QStringLiteral("source")).toString();
            out.final = entry.toObject().value(QStringLiteral("value")).toString();
            out.ours = source == file;
            if (out.ours) out.saved = out.final;
            else out.others << QStringLiteral("%1 = %2").arg(source, out.final);
        }
    }
    return out;
}

/// What can be said about one option. A saved value counts as applied only when the running value matches it.
QString optionState(const QJsonObject &record, const OptionConfig &config, const QString &running, const QString &boot, diag::Level &level) {
    level = diag::Level::Info;
    const bool tracked = !record.isEmpty();
    const QString then = record.value(QStringLiteral("boot")).toString(), before = record.value(QStringLiteral("before")).toString();
    const bool known = !boot.isEmpty() && !then.isEmpty();
    if (config.saved.isEmpty()) {
        if (!tracked) return config.others.isEmpty() ? Text::tr("No override saved") : Text::tr("Set by another source");
        if (record.value(QStringLiteral("saved")).toString().isEmpty())
            return known && then != boot ? Text::tr("Override removed before this boot") : Text::tr("Override removed. Waiting for the next module load");
        level = diag::Level::Review;
        return Text::tr("The tracked override is no longer in Centurion's file");
    }
    if (running.isEmpty()) {
        level = diag::Level::Unknown;
        return Text::tr("Saved. The running value cannot be read, so loading is not confirmed");
    }
    if (sameOption(config.saved, running)) {
        if (tracked && sameOption(before, running)) return Text::tr("The same value was already running before the change");
        if (tracked) level = diag::Level::Ok;
        return Text::tr("Loaded. The running value matches");
    }
    if (!config.ours && !sameOption(config.final, config.saved)) {
        level = diag::Level::Review;
        return Text::tr("Another source overrides the saved value");
    }
    if (known && then != boot) {
        level = diag::Level::Review;
        return Text::tr("Not loaded after a restart. Check whether the initramfs was rebuilt");
    }
    return known ? Text::tr("Saved. Waiting for the next module load") : Text::tr("Saved, but not the running value");
}
}

QJsonObject nvidiaTrack(QJsonObject records, const QString &name, const QString &old, const QString &saved, const QJsonObject &snapshot) {
    const QString running = snapshot.value(QStringLiteral("options")).toObject().value(name.mid(6)).toObject().value(QStringLiteral("value")).toString();
    const auto boot = snapshot.value(QStringLiteral("boot"));
    auto record = records.value(name).toObject();
    // Saving again before the first change was loaded continues the same experiment.
    if (record.isEmpty() || record.value(QStringLiteral("boot")) != boot || record.value(QStringLiteral("before")).toString() != running)
        record = {{"before", running}, {"old", old}, {"boot", boot}, {"version", snapshot.value(QStringLiteral("version"))}};
    record.insert(QStringLiteral("saved"), saved);
    if (sameOption(record.value(QStringLiteral("old")).toString(), saved)) records.remove(name);
    else records.insert(name, record);
    return records;
}

diag::Report nvidiaOptions(const QJsonObject &before, const QJsonObject &now, const QJsonObject &config, const QJsonObject &records) {
    auto out = report(QStringLiteral("nvidia"), Text::tr("NVIDIA Driver Options"));
    diag::Table table, related, guide;
    table.title = Text::tr("Option Changes");
    table.headers = {Text::tr("Parameter"), Text::tr("Before"), Text::tr("Saved by Centurion"), Text::tr("Running"), Text::tr("Source"),
                     Text::tr("Also set in"), Text::tr("State")};
    table.note = Text::tr("Before is the value that was running when a change was saved in the editor here. Without a tracked change it comes from the saved baseline.");
    guide.title = Text::tr("How to test");
    guide.headers = {Text::tr("Parameter"), Text::tr("How to test")};
    const bool configured = config.contains(QStringLiteral("params"));
    const QString boot = now.value(QStringLiteral("boot")).toString();
    const auto unset = [](const QString &v) { return v.isEmpty() ? Text::tr("Not set") : v; };
    const auto sourceName = [](const QString &source) { return source == QLatin1String("unreadable") ? Text::tr("Unreadable") : shown(source); };
    const auto a = before.value(QStringLiteral("options")).toObject(), b = now.value(QStringLiteral("options")).toObject();
    for (const auto &p : parameters) {
        const QString key = QLatin1String(p.key), name = QStringLiteral("NVreg_") + key;
        const auto current = b.value(key).toObject();
        const auto record = records.value(name).toObject();
        const QString first = scalar(record.isEmpty() ? a.value(key).toObject().value(QStringLiteral("value")).toString()
                                                      : record.value(QStringLiteral("before")).toString());
        const QString last = scalar(current.value(QStringLiteral("value")).toString());
        const auto options = optionConfig(config, name);
        diag::Level level = diag::Level::Unknown;
        const QString state = configured ? optionState(record, options, last, boot, level) : Text::tr("The saved configuration could not be read");
        if (!record.isEmpty()) out.add(level, QStringLiteral("%1 · %2").arg(name, state));
        else if (!first.isEmpty() && !last.isEmpty() && first != last) level = diag::Level::Review;
        const QString saved = !configured ? Text::tr("Unknown")
            : record.isEmpty() ? unset(options.saved) : QStringLiteral("%1 → %2").arg(unset(record.value(QStringLiteral("old")).toString()), unset(options.saved));
        table.add({name, shown(first), saved, shown(last), sourceName(current.value(QStringLiteral("source")).toString()),
                   !configured ? Text::tr("Unknown") : options.others.isEmpty() ? QStringLiteral("—") : options.others.join(QStringLiteral(" · ")), state}, level);
        guide.add({name, Text::tr(p.purpose)});
    }
    related.title = Text::tr("Related Driver Settings");
    related.headers = {Text::tr("Parameter"), Text::tr("Baseline"), Text::tr("Running"), Text::tr("Source")};
    related.note = Text::tr("Shown for context only. Keep them unchanged during an experiment.");
    const auto c = before.value(QStringLiteral("related")).toObject(), d = now.value(QStringLiteral("related")).toObject();
    for (const auto *key : relatedParameters) {
        const auto current = d.value(QLatin1String(key)).toObject();
        const QString first = c.value(QLatin1String(key)).toObject().value(QStringLiteral("value")).toString(), last = current.value(QStringLiteral("value")).toString();
        related.add({QStringLiteral("NVreg_") + QLatin1String(key), shown(first), shown(last), sourceName(current.value(QStringLiteral("source")).toString())},
                    !first.isEmpty() && !last.isEmpty() && first != last ? diag::Level::Review : diag::Level::Info);
    }
    QString v0 = before.value(QStringLiteral("version")).toString();
    const QString v1 = now.value(QStringLiteral("version")).toString();
    for (const auto &record : records) {
        const auto version = record.toObject().value(QStringLiteral("version")).toString();
        if (!version.isEmpty() && version != v1) v0 = version;
    }
    if (v1.isEmpty()) out.add(diag::Level::Unknown, Text::tr("Running NVIDIA module version unavailable."));
    else if (!v0.isEmpty() && v0 != v1) out.add(diag::Level::Review, Text::tr("Driver version changed from %1 to %2.").arg(v0, v1));
    else out.add(diag::Level::Info, Text::tr("Running driver %1").arg(v1));
    if (!boot.isEmpty() && boot == before.value(QStringLiteral("boot")).toString())
        out.add(diag::Level::Info, Text::tr("Baseline and current values were read in the same boot."));
    if (now.value(QStringLiteral("s0ix")).toString() == QLatin1String("0"))
        out.add(diag::Level::Info, Text::tr("S0ix is disabled. This run cannot evaluate its VRAM threshold."));
    out.tables << table << related << guide;
    return out;
}

QJsonArray sleepResolve(const QJsonArray &trials, const SleepEvidence &evidence) {
    constexpr qint64 AfterWake = 300;  // s: an Xid or GSP timeout from the resume can take a while to appear
    const auto lost = evidence.inflight.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QJsonArray out;
    for (const auto &item : trials) {
        auto trial = item.toObject();
        const QString boot = trial.value(QStringLiteral("boot")).toString();
        const qint64 marked = trial.value(QStringLiteral("t")).toInteger();
        const auto ours = [&](const QJsonObject &o) {
            return !boot.isEmpty() && o.value(QStringLiteral("boot")).toString() == boot && o.value(QStringLiteral("start")).toInteger() >= marked;
        };
        const auto sleep = std::find_if(evidence.sleeps.cbegin(), evidence.sleeps.cend(), ours);
        if (sleep != evidence.sleeps.cend()) {
            const qint64 start = sleep->value(QStringLiteral("start")).toInteger(), end = sleep->value(QStringLiteral("end")).toInteger();
            const auto next = std::find_if(sleep + 1, evidence.sleeps.cend(), ours);
            const qint64 until = next == evidence.sleeps.cend() ? end + AfterWake : std::min(end + AfterWake, next->value(QStringLiteral("start")).toInteger());
            bool then = false, now = false;
            const int failsThen = trial.value(QStringLiteral("fail")).toString().toInt(&then), failsNow = sleep->value(QStringLiteral("fail_total")).toString().toInt(&now);
            trial.insert(QStringLiteral("state"), then && now && failsNow > failsThen ? QStringLiteral("refused") : QStringLiteral("resumed"));
            for (const auto *key : {"start", "end", "kind", "mode", "hw_sleep_us", "dgpu_before", "dgpu_after"}) trial.insert(QLatin1String(key), sleep->value(QLatin1String(key)));
            QStringList events;
            for (const auto &seen : trial.value(QStringLiteral("events")).toArray()) events << seen.toString();
            for (const auto &line : evidence.events) {
                const auto at = QDateTime::fromString(line.time, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                const QString title = line.title.left(100);
                if (line.boot.size() >= 8 && boot.startsWith(line.boot, Qt::CaseInsensitive) && at.isValid() && at.toSecsSinceEpoch() >= start
                    && at.toSecsSinceEpoch() <= until && !events.contains(title) && events.size() < 8) events << title;
            }
            trial.insert(QStringLiteral("events"), QJsonArray::fromStringList(events));
            if (evidence.eventsRead) trial.insert(QStringLiteral("events_read"), true);
            for (const auto &d : evidence.differences)  // taken when the desktop announces the sleep, up to a minute before the hook runs
                if (d.before >= start - 60 && d.before <= end && d.after >= end && d.after <= until)
                    trial.insert(QStringLiteral("differences"), QJsonArray::fromStringList(d.text.mid(0, 5)));
        } else if (trial.value(QStringLiteral("state")).toString().isEmpty() || trial.value(QStringLiteral("state")) == QLatin1String("unrecorded")) {
            const auto dead = std::find_if(evidence.died.cbegin(), evidence.died.cend(), ours);
            const bool hung = lost.size() >= 2 && !evidence.boot.isEmpty() && lost.at(0) != evidence.boot && lost.at(0) == boot && lost.at(1).toLongLong() >= marked;
            if (dead != evidence.died.cend() || hung) {
                trial.insert(QStringLiteral("state"), QStringLiteral("lost"));
                trial.insert(QStringLiteral("start"), hung ? QJsonValue(lost.at(1).toLongLong()) : dead->value(QStringLiteral("start")));
                trial.insert(QStringLiteral("kind"), hung ? QJsonValue(lost.value(2)) : dead->value(QStringLiteral("kind")));
            } else if (!evidence.boot.isEmpty() && evidence.boot != boot) trial.insert(QStringLiteral("state"), QStringLiteral("unrecorded"));
        }
        out.append(trial);
    }
    return out;
}

namespace {
/// s2idle, S3 and hibernation are different tests. The mode is the one selected when the sleep began.
QString sleepMode(const QJsonObject &trial) {
    const QString kind = trial.value(QStringLiteral("kind")).toString(), mode = trial.value(QStringLiteral("mode")).toString();
    if (!kind.isEmpty() && kind != QLatin1String("suspend")) return kind;
    return mode == QLatin1String("deep") ? QStringLiteral("S3 (deep)") : shown(mode);
}

QString trialOptions(const QJsonObject &trial) {
    const auto options = trial.value(QStringLiteral("options")).toObject();
    const auto value = [&](const char *key) { const auto v = scalar(options.value(QLatin1String(key)).toString()); return v.isEmpty() ? QStringLiteral("?") : v; };
    // The threshold does something only in an s2idle sleep with S0ix on, so it must not split or explain other trials.
    const bool threshold = value("EnableS0ixPowerManagement") == QLatin1String("1") && trial.value(QStringLiteral("kind")) == QLatin1String("suspend")
        && trial.value(QStringLiteral("mode")) == QLatin1String("s2idle");
    return QStringLiteral("S0ix=%1 · S0ixThreshold=%2 · PreserveVram=%3 · SuspendNotifiers=%4 · DynamicPM=%5")
        .arg(value("EnableS0ixPowerManagement"), threshold ? value("S0ixPowerManagementVideoMemoryThreshold") : Text::tr("not applicable"),
             value("PreserveVideoMemoryAllocations"), value("UseKernelSuspendNotifiers"), value("DynamicPowerManagement"));
}

QString joined(const QJsonValue &list) {
    QStringList out;
    for (const auto &v : list.toArray()) out << v.toString();
    return out.join(QStringLiteral(" · "));
}
}

void sleepTrials(const QJsonArray &trials, diag::Report &out) {
    if (trials.isEmpty()) return;
    diag::Table runs, groups;
    runs.title = Text::tr("Sleep Trials");
    runs.headers = {Text::tr("Sleep started"), Text::tr("Mode"), Text::tr("Duration"), Text::tr("Hardware sleep"), Text::tr("Resume"), Text::tr("GPU state"),
                    Text::tr("Xid / GSP events"), Text::tr("Display"), Text::tr("Differences after the wake")};
    runs.note = Text::tr("Mode is the setting selected when the sleep began. Hardware sleep is the measured share of the time; it stays unknown when nothing reports it. Events are searched until 5 minutes after the wake and need Centurion's saved event log.");
    groups.title = Text::tr("Sleep Trials by Condition");
    groups.headers = {Text::tr("Mode"), Text::tr("Driver"), Text::tr("Kernel"), Text::tr("GPU mode"), Text::tr("VRAM in use"), Text::tr("Options"),
                      Text::tr("Trials"), Text::tr("Resumed"), Text::tr("With GPU events"), Text::tr("Display returned")};
    groups.note = Text::tr("Each result is counted out of the trials where it is known. Compare two rows only when one condition differs. A few trials do not prove a difference. VRAM in use was read when the sleep was marked.");
    struct Count { int trials = 0, resumed = 0, events = 0, eventsKnown = 0, display = 0, answered = 0; };
    QMap<QStringList, Count> counts;
    for (qsizetype i = trials.size() - 1; i >= 0; --i) {
        const auto t = trials.at(i).toObject();
        const QString state = t.value(QStringLiteral("state")).toString();
        if (state.isEmpty()) continue;
        const bool resumed = state == QLatin1String("resumed"), slept = resumed || state == QLatin1String("lost");
        const qint64 start = t.value(QStringLiteral("start")).toInteger(), length = t.value(QStringLiteral("end")).toInteger() - start;
        const QString events = joined(t.value(QStringLiteral("events"))), display = t.value(QStringLiteral("display")).toString();
        const bool eventsKnown = resumed && (!events.isEmpty() || t.value(QStringLiteral("events_read")).toBool());
        bool measured = false;
        const double hardware = t.value(QStringLiteral("hw_sleep_us")).toString().toDouble(&measured) / 1e6;
        const bool s2idle = t.value(QStringLiteral("kind")) == QLatin1String("suspend") && t.value(QStringLiteral("mode")) == QLatin1String("s2idle");
        runs.add({diagsrc::when(start), slept ? sleepMode(t) : QStringLiteral("—"), resumed ? diagsrc::duration(length) : QStringLiteral("—"),
                  // The counter also reads 0 when no platform driver fills it.
                  !resumed || !s2idle ? QStringLiteral("—") : measured && hardware > 0 && length > 0 ? QStringLiteral("%1 %").arg(std::min(100.0, 100 * hardware / double(length)), 0, 'f', 0) : Text::tr("Unknown"),
                  resumed ? Text::tr("Resumed") : state == QLatin1String("lost") ? Text::tr("Never resumed")
                      : state == QLatin1String("refused") ? Text::tr("Sleep attempt failed") : Text::tr("No sleep recorded"),
                  resumed ? QStringLiteral("%1 → %2").arg(shown(t.value(QStringLiteral("dgpu_before")).toString()), shown(t.value(QStringLiteral("dgpu_after")).toString())) : QStringLiteral("—"),
                  !resumed ? QStringLiteral("—") : !events.isEmpty() ? events : eventsKnown ? Text::tr("None saved") : Text::tr("Unknown"),
                  !resumed ? QStringLiteral("—") : display == QLatin1String("ok") ? Text::tr("Came back") : display == QLatin1String("problem") ? Text::tr("Problem") : Text::tr("Not answered"),
                  !t.contains(QStringLiteral("differences")) ? QStringLiteral("—") : t.value(QStringLiteral("differences")).toArray().isEmpty() ? Text::tr("None") : joined(t.value(QStringLiteral("differences")))},
                 state == QLatin1String("lost") ? diag::Level::Attention : !events.isEmpty() || display == QLatin1String("problem") || state == QLatin1String("refused") ? diag::Level::Review : diag::Level::Info);
        if (!slept) continue;
        const auto vram = number(t.value(QStringLiteral("vram_mib")));
        const QString mode = t.value(QStringLiteral("gpu_mode")).toString();
        auto &c = counts[{sleepMode(t), shown(t.value(QStringLiteral("driver")).toString()), shown(t.value(QStringLiteral("kernel")).toString()),
                          mode.isEmpty() ? shown(mode) : mode.startsWith(QLatin1String("Hybrid")) ? Text::tr("Hybrid") : Text::tr("dGPU only"),
                          !vram ? shown({}) : *vram < 1024 ? Text::tr("Below 1 GiB") : *vram < 4096 ? Text::tr("1 to 4 GiB") : Text::tr("4 GiB or more"), trialOptions(t)}];
        ++c.trials;
        c.resumed += resumed;
        c.eventsKnown += eventsKnown;
        c.events += !events.isEmpty();
        c.answered += !display.isEmpty();
        c.display += display == QLatin1String("ok");
    }
    const auto of = [](int n, int known) { return known ? QStringLiteral("%1 / %2").arg(n).arg(known) : Text::tr("Unknown"); };
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
        groups.add(it.key() + QStringList{QString::number(it->trials), of(it->resumed, it->trials), of(it->events, it->eventsKnown), of(it->display, it->answered)});

    const auto last = trials.last().toObject();
    const QString state = last.value(QStringLiteral("state")).toString();
    if (state.isEmpty()) out.add(diag::Level::Info, Text::tr("Waiting for your next sleep."), Text::tr("Put the computer to sleep as usual, then read the running values again after it wakes. Centurion does not start the sleep."));
    else if (state == QLatin1String("lost")) out.add(diag::Level::Attention, Text::tr("The marked sleep never resumed."), Text::tr("The machine hung or lost power while asleep or while waking. This does not show that the GPU was the cause."));
    else if (state == QLatin1String("refused")) out.add(diag::Level::Review, Text::tr("The kernel counted a failed sleep attempt."), Text::tr("The computer may not have slept, so this trial says nothing about the resume."));
    else if (state == QLatin1String("unrecorded")) out.add(diag::Level::Unknown, Text::tr("No sleep was recorded for the last mark before the restart."), Text::tr("A missing record is not counted as a failure. The sleep hook (centurion-sleep-log) must be installed."));
    else if (!last.value(QStringLiteral("events")).toArray().isEmpty()) out.add(diag::Level::Review, Text::tr("GPU events were saved around the last marked sleep."), joined(last.value(QStringLiteral("events"))));
    else out.add(diag::Level::Info, Text::tr("The last marked sleep resumed."), last.value(QStringLiteral("display")).toString().isEmpty() ? Text::tr("Say whether the display returned. A resume record alone does not show that.") : QString());
    if (!groups.rows.isEmpty()) out.tables.insert(1, groups);
    if (!runs.rows.isEmpty()) out.tables.insert(1, runs);
}

QMap<QString, QString> powerActors() {
    QMap<QString, QString> out;
    const QString pmf = QStringLiteral("/sys/bus/platform/drivers/amd-pmf");
    const auto devices = diagsrc::dir(pmf, {QStringLiteral("AMDI*")}, 16);
    out.insert(QStringLiteral("AMD PMF"), devices.join(QStringLiteral(", ")));
    out.insert(QStringLiteral("amd_pmf"), QFileInfo::exists(QStringLiteral("/sys/module/amd_pmf")) ? Text::tr("Module present") : QString());
    for (const char *key : {"smart_pc_support", "pb_actions_ms", "metrics_table_loop_ms"}) {
        const auto value = scalar(diagsrc::read(QStringLiteral("/sys/module/amd_pmf/parameters/") + QLatin1String(key), 80));
        out.insert(QStringLiteral("amd_pmf/") + QLatin1String(key), value);
    }
    const auto bus = QDBusConnection::systemBus();
    const auto request = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
        QStringLiteral("/org/freedesktop/DBus"), QStringLiteral("org.freedesktop.DBus"), QStringLiteral("ListNames"));
    const QDBusReply<QStringList> reply = bus.call(request, QDBus::Block, 250);
    const auto names = reply.value();
    const bool ppd = names.contains(QStringLiteral("org.freedesktop.UPower.PowerProfiles")) ||
                     names.contains(QStringLiteral("net.hadess.PowerProfiles"));
    out.insert(QStringLiteral("power-profiles-daemon"), reply.isValid() ? (ppd ? Text::tr("D-Bus service present") : Text::tr("D-Bus service absent")) : QString());
    out.insert(QStringLiteral("tuned"), reply.isValid() ? (names.contains(QStringLiteral("com.redhat.tuned")) ? Text::tr("D-Bus service present") : Text::tr("D-Bus service absent")) : QString());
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
constexpr qint64 MaxStepMs = 5000;   // two missed 2-second readings: the value in between is unknown
const QString DriverLimit = QStringLiteral("nvidia");

/// Nothing was missed between two neighbouring samples: same boot, no sleep, no long pause.
bool continuous(const LimitSample &a, const LimitSample &b) {
    if (a.power.boot.isEmpty() || a.power.boot != b.power.boot) return false;
    if (std::abs(a.suspendNs - b.suspendNs) > 10000000) return false;
    return a.elapsedMs < 0 || b.elapsedMs < 0 || b.elapsedMs - a.elapsedMs <= MaxStepMs;
}

bool samePolicy(const LimitSample &a, const LimitSample &b) {
    static const QStringList keys{QStringLiteral("scene"), QStringLiteral("scene_state"), QStringLiteral("x3d"),
                                  QStringLiteral("epp"), QStringLiteral("governor"), QStringLiteral("boost")};
    return std::all_of(keys.cbegin(), keys.cend(), [&](const QString &k) { return a.conditions.value(k) == b.conditions.value(k); });
}

QString seconds(qint64 ms) { return ms < 0 ? Text::tr("Unknown") : Text::tr("%1 s").arg(ms / 1000., 0, 'f', 1); }

QString limitName(const QString &key) {
    return key.startsWith(DriverLimit) ? Text::tr("GPU limit reported by the driver") : key;
}
QString limitValue(const QString &key, double v) {
    const bool celsius = key.endsWith(QLatin1String("/cpu_temp")) || key.endsWith(QLatin1String("/gpu_temp"));
    return (celsius ? Text::tr("%1 °C") : Text::tr("%1 W")).arg(v, 0, 'f', 0);
}
QString measured(const std::optional<double> &v, int digits = 0) { return v ? QString::number(*v, 'f', digits) : QStringLiteral("—"); }

/// Every limit as one series, one entry per sample. The driver's limit is a source of its own, and another
/// GPU address is another series, so a change of source never looks like a change of value.
QMap<QString, QList<std::optional<double>>> limitSeries(const QList<LimitSample> &samples) {
    QMap<QString, QList<std::optional<double>>> out;
    for (qsizetype i = 0; i < samples.size(); ++i) {
        const auto put = [&](const QString &key, double v) {
            auto &series = out[key];
            series.resize(samples.size());
            series[i] = v;
        };
        for (auto it = samples.at(i).limits.cbegin(); it != samples.at(i).limits.cend(); ++it) {
            bool ok = false;
            const int v = it.value().toInt(&ok);
            if (ok) put(it.key(), v);
        }
        if (const auto &gpu = samples.at(i).gpu; gpu.limitWatts) put(DriverLimit + QLatin1Char('/') + gpu.address, *gpu.limitWatts);
    }
    return out;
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
    return value.isEmpty() && key.startsWith(QLatin1String("scene")) ? Text::tr("None") : shown(value);
}

diag::Table sourceTable(const LimitRun &run) {
    diag::Table t;
    t.title = Text::tr("Limit Sources at Start and End");
    t.headers = {Text::tr("Limit"), Text::tr("Kernel (sysfs)"), Text::tr("Firmware method (WMAE)"), Text::tr("Firmware default"),
                 Text::tr("Allowed range"), Text::tr("Step"), Text::tr("Assessment")};
    t.note = Text::tr("Read at %1 and %2. These two readings say nothing about the time between them. A default is what the firmware reports, not a verified value to restore.")
        .arg(seconds(run.first.ms), seconds(run.last.ms));
    QMap<QString, QPair<QJsonObject, QJsonObject>> rows;
    for (const auto &v : run.first.reply.value(QStringLiteral("limits")).toArray()) rows[v.toObject().value(QStringLiteral("id")).toString()].first = v.toObject();
    for (const auto &v : run.last.reply.value(QStringLiteral("limits")).toArray()) rows[v.toObject().value(QStringLiteral("id")).toString()].second = v.toObject();
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto &[a, b] = it.value();
        const auto shownAt = [&](const QJsonObject &o, const char *key) {
            const auto v = number(o.value(QLatin1String(key)));
            return v ? limitValue(it.key(), *v) : QStringLiteral("—");
        };
        const auto both = [&](const char *key) {
            const QString x = shownAt(a, key), y = shownAt(b, key);
            return x == y ? x : QStringLiteral("%1 → %2").arg(x, y);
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
    return t;
}

/// Profile, power source, scene, CPU policy and service changes, and the user's load marks, in time order.
diag::Table eventTable(const LimitRun &run) {
    diag::Table t;
    t.title = Text::tr("Events During the Observation");
    t.headers = {Text::tr("Time"), Text::tr("Event"), Text::tr("Change")};
    t.note = Text::tr("A range means the change happened between those two readings. Events close together in time are not proof that one caused the other.");
    QList<QPair<qint64, QStringList>> rows;
    for (const auto &mark : run.marks)
        rows.append({mark.ms, {seconds(mark.ms), mark.loadStarted ? Text::tr("Load start marked") : Text::tr("Load end marked"), QStringLiteral("—")}});
    for (qsizetype i = 1; i < run.samples.size(); ++i) {
        const auto &a = run.samples.at(i - 1), &b = run.samples.at(i);
        const QString when = QStringLiteral("%1 – %2").arg(seconds(a.elapsedMs), seconds(b.elapsedMs));
        const auto add = [&](const QString &what, const QString &x, const QString &y) {
            rows.append({b.elapsedMs, {when, what, QStringLiteral("%1 → %2").arg(x, y)}});
        };
        if (!continuous(a, b)) rows.append({b.elapsedMs, {when, Text::tr("Readings missing or the machine slept"), QStringLiteral("—")}});
        if (a.power.profile != b.power.profile) add(Text::tr("Profile"), shown(a.power.profile), shown(b.power.profile));
        if (a.power.supply != b.power.supply) add(Text::tr("Power source"), shown(a.power.supply), shown(b.power.supply));
        for (const auto &map : {&LimitSample::conditions, &LimitSample::actors}) {
            auto keys = (a.*map).keys();
            for (const auto &k : (b.*map).keys()) if (!keys.contains(k)) keys << k;
            for (const auto &k : std::as_const(keys))
                if ((a.*map).value(k) != (b.*map).value(k)) add(conditionLabel(k), conditionText(k, (a.*map).value(k)), conditionText(k, (b.*map).value(k)));
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &row : std::as_const(rows)) t.add(row.second);
    return t;
}

/// One row per stretch with the same profile, power source, scene and CPU policy.
diag::Table segmentTable(const QList<LimitSample> &samples) {
    diag::Table t;
    t.title = Text::tr("Segments by Scene and Profile");
    t.headers = {Text::tr("Time"), Text::tr("Scene"), Text::tr("Profile"), Text::tr("Power source"), Text::tr("GPU draw, median (W)"),
                 Text::tr("CPU package, median (W)"), Text::tr("Battery")};
    for (qsizetype from = 0; from < samples.size();) {
        qsizetype to = from;
        while (to + 1 < samples.size() && continuous(samples.at(to), samples.at(to + 1)) && samples.at(to).power.profile == samples.at(to + 1).power.profile
               && samples.at(to).power.supply == samples.at(to + 1).power.supply && samePolicy(samples.at(to), samples.at(to + 1))) ++to;
        QList<double> gpu, cpu;
        for (qsizetype i = from; i <= to; ++i) {
            if (samples.at(i).gpu.watts) gpu << *samples.at(i).gpu.watts;
            if (samples.at(i).cpuWatts) cpu << *samples.at(i).cpuWatts;
        }
        const auto &a = samples.at(from), &b = samples.at(to);
        const auto charge = [](const LimitSample &s) { return s.batteryPct < 0 ? QStringLiteral("—") : Text::tr("%1%").arg(s.batteryPct); };
        t.add({QStringLiteral("%1 – %2").arg(seconds(a.elapsedMs), seconds(b.elapsedMs)), conditionText(QStringLiteral("scene"), a.conditions.value(QStringLiteral("scene"))),
               shown(a.power.profile), shown(a.power.supply), measured(median(gpu)), measured(median(cpu)),
               charge(a) == charge(b) ? charge(a) : QStringLiteral("%1 → %2").arg(charge(a), charge(b))});
        from = to + 1;
    }
    return t;
}

/// Battery lost with a confirmed charger, counted from this observation's own first reading.
void adapterDrain(const QList<LimitSample> &samples, diag::Report &out) {
    diag::Table t;
    t.title = Text::tr("Battery Loss on the Adapter");
    t.headers = {Text::tr("Time"), Text::tr("Percentage points"), Text::tr("Energy (Wh)"), Text::tr("First seen"), Text::tr("Charge type"),
                 Text::tr("Battery status"), Text::tr("Ended by")};
    acdrain::Stretch stretch;
    qint64 began = -1, seen = -1;
    int points = 0;
    double energy = 0;
    bool readable = false;
    const auto close = [&](qsizetype last, const QString &why) {
        if (stretch.recorded) {
            const auto &s = samples.at(last);
            t.add({QStringLiteral("%1 – %2").arg(seconds(began), seconds(s.elapsedMs)), stretch.pct > 0 ? QString::number(stretch.pct) : QStringLiteral("—"),
                   stretch.wh > 0 ? QString::number(stretch.wh, 'f', 2) : QStringLiteral("—"), seconds(seen),
                   shown(s.conditions.value(QStringLiteral("charge_type"))), shown(s.conditions.value(QStringLiteral("battery_status"))), why}, diag::Level::Review);
            points += stretch.pct;
            energy += stretch.wh;
        }
        stretch = {};
    };
    for (qsizetype i = 0; i < samples.size(); ++i) {
        const auto &s = samples.at(i);
        if (!s.adapterOnline) {
            if (i > 0) close(i - 1, Text::tr("Adapter disconnected or not confirmed"));
            continue;
        }
        const bool steady = i > 0 && continuous(samples.at(i - 1), s);
        const auto step = stretch.advance(s.batteryPct, s.batteryWh, steady);
        if (step == acdrain::Stretch::Step::Grew && seen < 0) seen = s.elapsedMs;
        if (step != acdrain::Stretch::Step::Ended) continue;
        if (i > 0) close(i - 1, !steady ? Text::tr("Readings missing or the machine slept") : s.batteryPct < 0 && s.batteryWh < 0
                                ? Text::tr("Battery reading lost") : Text::tr("Battery charging"));
        stretch.begin(s.batteryPct, s.batteryWh);
        readable |= stretch.open;
        began = s.elapsedMs;
        seen = -1;
    }
    if (!samples.isEmpty()) close(samples.size() - 1, Text::tr("End of the observation"));
    if (!t.rows.isEmpty()) {
        QStringList loss;
        if (points > 0) loss << Text::tr("%1 percentage points").arg(points);
        if (energy > 0) loss << Text::tr("%1 Wh").arg(energy, 0, 'f', 2);
        out.add(diag::Level::Review, Text::tr("The battery lost %1 while the adapter was connected.").arg(loss.join(QStringLiteral(" · "))),
                Text::tr("Only loss inside this observation is counted. This alone does not show that the adapter is too weak or faulty."));
        out.tables << t;
    } else if (readable) {
        out.add(diag::Level::Info, Text::tr("No battery loss was observed while the adapter was connected."));
    }
}
}

QList<LimitChange> limitChanges(const QList<LimitSample> &samples) {
    QList<LimitChange> out;
    const auto all = limitSeries(samples);
    for (auto it = all.cbegin(); it != all.cend(); ++it) {
        const auto &v = it.value();
        // Dynamic Boost moves the driver's limit by fractions of a watt all the time.
        const double tolerance = it.key().startsWith(DriverLimit) ? 2 : 0;
        const auto same = [&](double a, double b) { return std::abs(a - b) <= tolerance; };
        const auto linked = [&](qsizetype i) { return i > 0 && i < v.size() && v.at(i) && v.at(i - 1) && continuous(samples.at(i - 1), samples.at(i)); };
        double level = 0;
        qsizetype open = -1;  // the confirmed change whose value still holds
        const qsizetype first = out.size();
        for (qsizetype i = 0; i < v.size(); ++i) {
            if (!v.at(i)) { open = -1; continue; }
            const double now = *v.at(i);
            if (!linked(i)) { level = now; open = -1; continue; }  // a gap: whatever happened in it was not observed
            if (same(now, level)) {
                if (open >= 0) out[open].heldMs = samples.at(i).elapsedMs - samples.at(out.at(open).sample).elapsedMs;
                continue;
            }
            LimitChange change{it.key(), LimitChange::Unconfirmed, i, level, now};
            change.sameContext = samePower(samples.at(i - 1).power, samples.at(i).power) && samePolicy(samples.at(i - 1), samples.at(i));
            if (linked(i + 1)) {
                const double next = *v.at(i + 1);
                change.sameContext &= samePower(samples.at(i).power, samples.at(i + 1).power) && samePolicy(samples.at(i), samples.at(i + 1));
                if (same(next, now)) {
                    change.kind = LimitChange::Confirmed;
                    for (qsizetype old = out.size() - 1; old >= first; --old)
                        if (out.at(old).kind == LimitChange::Confirmed && out.at(old).returnedMs < 0 && same(out.at(old).from, now)) {
                            out[old].returnedMs = samples.at(i).elapsedMs;
                            break;
                        }
                    level = now;
                    open = out.size();
                } else if (same(next, level)) change.kind = LimitChange::Spike;
            }
            out.append(change);
        }
    }
    return out;
}

diag::Report firmwareLimits(const LimitRun &run) {
    const auto &samples = run.samples;
    auto out = report(QStringLiteral("limits"), Text::tr("Firmware Limit Drift"));
    if (samples.isEmpty()) return out;

    diag::Table changes, limits, timeline, actors;
    limits.title = Text::tr("Firmware Limit Coverage");
    limits.headers = {Text::tr("Limit"), Text::tr("First"), Text::tr("Last"), Text::tr("Min / max"), Text::tr("Readable samples")};
    const auto series = limitSeries(samples);
    int bestCoverage = 0;
    for (auto it = series.cbegin(); it != series.cend(); ++it) {
        QList<double> values;
        for (const auto &v : it.value()) if (v) values << *v;
        const auto [low, high] = std::minmax_element(values.cbegin(), values.cend());
        bestCoverage = std::max(bestCoverage, int(values.size()));
        limits.add({limitName(it.key()), limitValue(it.key(), values.first()), limitValue(it.key(), values.last()),
                    QStringLiteral("%1 / %2").arg(*low, 0, 'f', 0).arg(limitValue(it.key(), *high)), QStringLiteral("%1 / %2").arg(values.size()).arg(samples.size())});
    }

    changes.title = Text::tr("Limit Changes");
    changes.headers = {Text::tr("First seen"), Text::tr("Limit"), Text::tr("Previous"), Text::tr("New"), Text::tr("Result"),
                       Text::tr("Observed at the new value"), Text::tr("Came back"), Text::tr("Context")};
    int stable = 0, confirmed = 0, brief = 0;
    const LimitChange *driver = nullptr;
    const auto found = limitChanges(samples);
    bool firmwareChanged = false;
    for (const auto &c : found) {
        const bool persists = c.kind == LimitChange::Confirmed;
        confirmed += int(persists);
        brief += int(!persists);
        stable += int(persists && c.sameContext);
        if (c.key.startsWith(DriverLimit)) { if (persists && !driver) driver = &c; }
        else firmwareChanged |= persists;
        const auto at = samples.at(c.sample).elapsedMs;
        changes.add({at < 0 ? QString::number(c.sample + 1) : seconds(at), limitName(c.key), limitValue(c.key, c.from), limitValue(c.key, c.to),
                     persists ? Text::tr("Confirmed by a second sample") : c.kind == LimitChange::Spike ? Text::tr("Single-sample spike") : Text::tr("Not confirmed"),
                     persists ? seconds(c.heldMs) : QStringLiteral("—"), c.returnedMs >= 0 ? seconds(c.returnedMs) : QStringLiteral("—"),
                     !persists ? QStringLiteral("—") : c.sameContext ? Text::tr("Same profile and power source")
                                                                    : Text::tr("Profile or power source changed or is unknown")},
                    persists && c.sameContext ? diag::Level::Review : diag::Level::Info);
    }

    if (run.end == LimitRun::Interrupted)
        out.add(diag::Level::Unknown, Text::tr("Partial observation: the page was hidden, locked or switched before the end."));
    else if (run.end == LimitRun::Stopped)
        out.add(diag::Level::Info, Text::tr("The observation was stopped by the user after %1.").arg(seconds(samples.last().elapsedMs)));

    if (confirmed)
        out.add(stable ? diag::Level::Review : diag::Level::Info,
                Text::tr("%1 persistent changes with the same profile and power source").arg(stable),
                Text::tr("Compare the timestamps with the profile timeline. Repeat under the same workload to check whether the changes recur."));
    else if (bestCoverage < 3)
        out.add(diag::Level::Unknown, Text::tr("Not enough readable samples."),
                Text::tr("A limit needs at least three readable samples. Check firmware support and keep the power source steady."));
    else
        out.add(diag::Level::Info, Text::tr("No persistent limit change observed."),
                Text::tr("Check the min and max columns for brief changes. Observed limits are firmware settings; measure CPU or GPU power separately."));
    if (brief) out.add(diag::Level::Info, Text::tr("%1 brief or unconfirmed changes").arg(brief),
                       Text::tr("These values appeared in one sample only and are not counted as a change."));

    // What the driver applies and what the GPU draws are separate from the firmware's settings.
    std::optional<double> firstDraw, highDraw;
    for (const auto &s : samples) if (s.gpu.watts) {
        if (!firstDraw) firstDraw = s.gpu.watts;
        highDraw = std::max(highDraw.value_or(0), *s.gpu.watts);
    }
    if (driver) {
        const auto at = samples.at(driver->sample).elapsedMs;
        out.add(diag::Level::Info, (driver->to > driver->from ? Text::tr("The GPU limit reported by the driver rose by %1 W at %2.")
                                                              : Text::tr("The GPU limit reported by the driver fell by %1 W at %2."))
                    .arg(std::abs(driver->to - driver->from), 0, 'f', 0).arg(seconds(at)),
                (firmwareChanged ? Text::tr("A firmware limit also changed; compare the times in the table.") : Text::tr("The firmware limits that could be read stayed the same."))
                    + QLatin1Char(' ') + Text::tr("The component that changed the limit could not be identified."));
    } else if (firstDraw && *highDraw - *firstDraw >= 20 && !firmwareChanged) {
        const bool driverRead = std::any_of(series.keyBegin(), series.keyEnd(), [](const QString &k) { return k.startsWith(DriverLimit); });
        out.add(diag::Level::Info, Text::tr("GPU draw rose from %1 W to %2 W without a confirmed limit change.").arg(*firstDraw, 0, 'f', 0).arg(*highDraw, 0, 'f', 0),
                driverRead ? Text::tr("Only consumption changed. A heavier load explains this without a change of settings.")
                           : Text::tr("The driver did not report its limit, so a change there cannot be ruled out."));
    }

    const bool asked = run.first.ms >= 0 || run.last.ms >= 0;
    auto sources = asked ? sourceTable(run) : diag::Table{};
    if (std::any_of(sources.levels.cbegin(), sources.levels.cend(), [](diag::Level l) { return l == diag::Level::Review; }))
        out.add(diag::Level::Review, Text::tr("The kernel and the firmware method report different values for a limit."),
                Text::tr("Both are listed. The kernel's copy of a GPU limit without a range can be out of date."));
    for (const auto *end : {&run.first, &run.last})
        if (!end->error.isEmpty()) { out.add(diag::Level::Unknown, Text::tr("Limit sources could not be compared."), end->error); break; }
    adapterDrain(samples, out);
    if (run.first.reply.value(QStringLiteral("charger_weak")).toBool() || run.last.reply.value(QStringLiteral("charger_weak")).toBool())
        out.add(diag::Level::Review, Text::tr("The firmware rates the connected adapter below the machine's full power budget."),
                Text::tr("This is the firmware's own judgement and is separate from the measured battery loss."));

    if (!changes.rows.isEmpty()) out.tables.prepend(changes);
    if (auto events = eventTable(run); !events.rows.isEmpty()) out.tables << events;
    out.tables << segmentTable(samples);
    if (!sources.rows.isEmpty()) out.tables << sources;
    if (!limits.rows.isEmpty()) out.tables << limits;

    timeline.title = Text::tr("Power Context Timeline");
    timeline.headers = {Text::tr("Elapsed"), Text::tr("Profile"), Text::tr("Power source"), Text::tr("Firmware cTGP (W)"), Text::tr("Driver GPU limit (W)"),
                        Text::tr("GPU draw (W)"), Text::tr("GPU load (%)"), Text::tr("GPU (°C)"), Text::tr("GPU limited by"), Text::tr("GPU state"),
                        Text::tr("CPU package (W)"), Text::tr("CPU (°C)"), Text::tr("Battery"), Text::tr("Readable limits")};
    timeline.note = Text::tr("A dash means the value was not read. It does not mean zero.");
    QString cpuSource;
    for (const auto &s : samples) {
        QString ctgp = QStringLiteral("—");
        for (auto it = s.limits.cbegin(); it != s.limits.cend(); ++it) if (it.key().endsWith(QLatin1String("/gpu_nv_ctgp"))) ctgp = it.value();
        if (!s.cpuSource.isEmpty()) cpuSource = s.cpuSource;
        QStringList battery;
        if (s.batteryPct >= 0) battery << Text::tr("%1%").arg(s.batteryPct);
        if (s.batteryWh >= 0) battery << Text::tr("%1 Wh").arg(s.batteryWh, 0, 'f', 2);
        timeline.add({seconds(s.elapsedMs), shown(s.power.profile), shown(s.power.supply), ctgp, measured(s.gpu.limitWatts), measured(s.gpu.watts),
                      measured(s.gpu.usage), measured(s.gpu.celsius), !s.gpu.reasons ? QStringLiteral("—") : s.gpu.reasons->isEmpty() ? Text::tr("Nothing") : *s.gpu.reasons,
                      s.gpu.runtime.isEmpty() ? QStringLiteral("—") : s.gpu.runtime, measured(s.cpuWatts), measured(s.cpuCelsius),
                      battery.isEmpty() ? QStringLiteral("—") : battery.join(QStringLiteral(" · ")), QString::number(s.limits.size())});
    }
    if (!cpuSource.isEmpty()) timeline.note += QLatin1Char('\n') + Text::tr("CPU package power comes from %1.").arg(cpuSource);
    actors.title = Text::tr("Visible Power Policy Interfaces");
    actors.headers = {Text::tr("Interface"), Text::tr("Last reading")};
    for (auto it = samples.last().actors.cbegin(); it != samples.last().actors.cend(); ++it) actors.add({it.key(), shown(it.value())});
    out.tables << timeline << actors;
    out.limits << Text::tr("Visible modules and D-Bus services are candidates. Samples do not identify which process or firmware changed a limit.")
               << Text::tr("Values are read every 2 seconds. A change shorter than that can be missed.");
    if (!run.id.isEmpty())
        out.raw = QStringLiteral("run=%1 boot=%2 gpu=%3 samples=%4 end=%5").arg(run.id, samples.first().power.boot.left(8), samples.last().gpu.address).arg(samples.size())
            .arg(run.end == LimitRun::Completed ? QStringLiteral("completed") : run.end == LimitRun::Stopped ? QStringLiteral("stopped") : QStringLiteral("interrupted"));
    return out;
}

bool WmiEvent::operator<(const WmiEvent &other) const {
    return std::tie(deviceClass, busId, type) < std::tie(other.deviceClass, other.busId, other.type);
}

QMap<uint, QStringList> wmiInventory(const QString &root) {
    const QString base = QStringLiteral("/sys/bus/wmi/devices/");
    const QRegularExpression guid(QStringLiteral(R"(^[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$)"));
    QMap<uint, QStringList> out;
    for (const auto &device : diagsrc::dir(root + base, {QStringLiteral("*")}, 256)) {
        if (!guid.match(device).hasMatch()) continue;
        bool ok = false;
        const uint code = rd(root, base + device + QStringLiteral("/notify_id")).toUInt(&ok, 16);
        if (ok && code <= 255) out[code] << device;
    }
    return out;
}

diag::Report wmiReport(const QMap<uint, QStringList> &inventory, const WmiWindow &idle,
                       const QList<WmiWindow> &actions, const QString &action) {
    auto out = report(QStringLiteral("wmi"), Text::tr("WMI Event Correlation"));
    diag::Table summary, events, advertised, occurrences;
    summary.title = Text::tr("Capture Windows");
    summary.headers = {Text::tr("Window"), Text::tr("Distinct notifications"), Text::tr("Observed capture gaps"), Text::tr("Complete"),
                       Text::tr("Elapsed"), Text::tr("Profile"), Text::tr("Power source")};
    occurrences.title = Text::tr("Notifications by Window");
    occurrences.headers = {Text::tr("Window"), Text::tr("Class / bus ID"), Text::tr("Type"), Text::tr("Count"), Text::tr("First seen")};
    const auto seconds = [](qint64 ms) {
        return ms < 0 ? Text::tr("Unknown") : Text::tr("%1 s").arg(ms / 1000., 0, 'f', 2);
    };
    const auto transition = [](const QString &a, const QString &b) {
        return a == b ? shown(a) : QStringLiteral("%1 → %2").arg(shown(a), shown(b));
    };
    auto append = [&](const QString &label, const WmiWindow &window) {
        summary.add({label, QString::number(window.counts.size()), QString::number(window.gaps), window.complete ? Text::tr("Yes") : Text::tr("No"),
                     seconds(window.elapsedMs), transition(window.before.profile, window.after.profile),
                     transition(window.before.supply, window.after.supply)});
        for (auto it = window.counts.cbegin(); it != window.counts.cend(); ++it)
            occurrences.add({label, it.key().deviceClass + QStringLiteral(" / ") + it.key().busId, hex(it.key().type),
                             QString::number(it.value()), seconds(window.firstMs.value(it.key(), -1))});
    };
    append(Text::tr("Idle"), idle);
    QMap<WmiEvent, int> observed;
    bool valid = idle.complete && idle.gaps == 0 && actions.size() >= 2;
    for (qsizetype i = 0; i < actions.size(); ++i) {
        const auto &window = actions.at(i);
        append(Text::tr("%1 · %2").arg(action).arg(i + 1), window);
        valid &= window.complete && window.gaps == 0;
        for (auto it = window.counts.cbegin(); it != window.counts.cend(); ++it) ++observed[it.key()];
    }
    events.title = Text::tr("Action Notifications");
    events.headers = {Text::tr("Class / bus ID"), Text::tr("Type"), Text::tr("Action windows"), Text::tr("Idle count"), Text::tr("Matching GUIDs"), Text::tr("Assessment")};
    int candidates = 0;
    for (auto it = observed.cbegin(); it != observed.cend(); ++it) {
        const auto &key = it.key();
        const int background = idle.counts.value(key);
        const auto guids = inventory.value(key.type);
        const bool candidate = valid && !guids.isEmpty() && it.value() == actions.size() && background == 0;
        candidates += int(candidate);
        QStringList evidence;
        if (background > 0) evidence << Text::tr("Also seen while idle");
        if (it.value() != actions.size()) evidence << Text::tr("Absent from some action windows");
        if (guids.isEmpty()) evidence << Text::tr("No firmware GUID for this code");
        if (!valid) evidence << Text::tr("Capture criteria unmet");
        events.add({key.deviceClass + QStringLiteral(" / ") + key.busId, hex(key.type), QString::number(it.value()),
                    QString::number(background), guids.isEmpty() ? Text::tr("Unknown") : guids.join(QStringLiteral(", ")),
                    candidate ? Text::tr("Repeatable candidate") : evidence.join(QStringLiteral(" · "))});
    }
    advertised.title = Text::tr("Firmware Notification Inventory");
    advertised.headers = {Text::tr("Notify ID"), Text::tr("Advertised GUIDs")};
    for (auto it = inventory.cbegin(); it != inventory.cend(); ++it) advertised.add({hex(it.key()), it.value().join(QStringLiteral(", "))});
    out.tables << summary;
    if (!events.rows.isEmpty()) out.tables << events;
    if (!occurrences.rows.isEmpty()) out.tables << occurrences;
    if (!advertised.rows.isEmpty()) out.tables << advertised;
    if (!valid) out.add(diag::Level::Unknown, Text::tr("A complete idle window and two complete action windows without capture gaps are required."),
                         Text::tr("Record a new quiet window if it contains unrelated activity. Then repeat the same action once per window."));
    else if (observed.isEmpty()) out.add(diag::Level::Info, Text::tr("No ACPI WMI notifications were observed in the action windows."),
                                         Text::tr("Check the reported profile change and whether the action works. A driver can handle a hotkey without a visible ACPI notification."));
    else out.add(diag::Level::Info, candidates ? Text::tr("Repeatable candidates: %1").arg(candidates) : Text::tr("No repeatable GUID candidate was isolated."),
                 Text::tr("Use the assessment and per-window counts to see which notifications also occur in the background."));
    out.limits << Text::tr("A matching code is a candidate. Several GUIDs may share a code, and observations do not prove what caused a notification.");
    return out;
}
}
