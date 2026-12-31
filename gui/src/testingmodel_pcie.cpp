// PCIe links: the settings of a capture, its errors, and two captures compared.
#include "pcihardware.h"
#include "testingmodel_parts.h"

#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace healthtesting {

namespace {

struct Draw {
    double median = 0, spread = 0;
};
std::optional<Draw> draw(const QList<PowerSample> &samples) {
    if (samples.isEmpty() || samples.first().supply != QLatin1String("battery")) return {};
    for (const auto &sample : samples)
        if (!samePower(samples.first(), sample) || !sample.watts || !std::isfinite(*sample.watts)) return {};
    auto watts = newReadings(samples);
    if (watts.size() < MinReadings) return {};
    std::sort(watts.begin(), watts.end());
    const qsizetype mid = watts.size() / 2;
    return Draw{(watts.at(mid) + watts.at((watts.size() - 1) / 2)) / 2, watts.last() - watts.first()};
}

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

QString unitName(Workload::Unit unit) {
    return unit == Workload::Unit::Us ? QStringLiteral("µs") : unit == Workload::Unit::S ? Text::tr("s") : QStringLiteral("ms");
}

/// New PCIe errors of all devices in one capture; nothing when a counter could not be read at both ends. The root ports'
/// totals count the same errors again and are left out.
std::optional<qulonglong> newErrors(const LinkRun &run) {
    const auto first = run.start.value("power_settings").toObject(), last = run.snapshot.value("power_settings").toObject();
    qulonglong sum = 0;
    bool any = false;
    for (auto it = last.begin(); it != last.end(); ++it) {
        const auto start = first.value(it.key()).toObject(), end = it.value().toObject();
        if (end.value("root_aer").toBool() || (start.value("aer").toString().isEmpty() && end.value("aer").toString().isEmpty())) continue;
        const auto from = start.value("aer").toString().split(QStringLiteral(" / ")), to = end.value("aer").toString().split(QStringLiteral(" / "));
        if (!matchesDevice(start, end)) return {};
        for (int i = 0; i < 3; ++i) {
            const auto delta = counterIncrease(from.value(i), to.value(i));
            if (!delta) return {};
            sum += *delta;
        }
        any = true;
    }
    return any ? std::optional(sum) : std::nullopt;
}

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

/// For a B that used less power: more PCIe errors than A in the same time belong in the same sentence.
void addErrorCost(const LinkRun &a, const LinkRun &b, diag::Report &out) {
    const auto before = newErrors(a), after = newErrors(b);
    if (!after.value_or(0)) return;
    const double lengthA = double(std::max<qint64>(1, a.windowMs)), lengthB = double(std::max<qint64>(1, b.windowMs));
    if (before && double(*after) / lengthB <= double(*before) / lengthA) return;
    out.findings.prepend({diag::Level::Review, Text::tr("B used less power, but PCIe errors came with it: A %1 · B %2 new errors.")
                              .arg(before ? QString::number(*before) : Text::tr("Unknown")).arg(*after),
                          Text::tr("Errors are repeated transfers and can cost more than the setting saves."), Text::tr("Keep A unless a repeat shows no errors with B."), {}, {}, {}});
}

QString workloadName(Workload::Kind kind) {
    switch (kind) {
    case Workload::Kind::Disk: return Text::tr("Disk read");
    case Workload::Kind::Network: return Text::tr("Network round trip");
    case Workload::Kind::Frame: return Text::tr("Frame time");
    default: return Text::tr("Other");
    }
}

std::optional<Workload> workload(const QString &text, Workload::Kind kind, Workload::Unit unit) {
    Workload out{kind, unit, {}, 0};
    const auto lines = QStringView(text).split(QLatin1Char('\n'));
    if (text.size() > 1 << 20 || lines.size() > MaxWorkloadLines) return {};
    for (const auto &line : lines) {
        auto item = line.trimmed().toString();
        if (item.isEmpty()) continue;
        bool ok = false;
        const double value = item.replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok); // two marks are no number
        if (ok && std::isfinite(value) && value >= 0) out.values << value;
        else ++out.invalid;
    }
    return out;
}

diag::Report pcieState(const LinkRun &run) {
    auto out = report(QStringLiteral("pcie"), Text::tr("PCIe Link Experiment"));
    out.tables = run.report.tables;
    if (!run.targetsError.isEmpty()) out.add(diag::Level::Unknown, Text::tr("Target register read unavailable"), run.targetsError);
    diag::Table power;
    power.title = Text::tr("PCIe Power State");
    power.viewKind = QStringLiteral("pcie-power");
    power.headers = {Text::tr("PCI address"), Text::tr("Hardware"), Text::tr("Upstream port"), Text::tr("Runtime state"),
                     Text::tr("PCI power state"), Text::tr("D3cold allowed")};
    power.note = Text::tr("D3cold depends on the device, other functions and the upstream port. Width is shown in the link tables.");
    const auto devices = run.snapshot.value("power_settings").toObject();
    for (auto it = devices.begin(); it != devices.end(); ++it) {
        const auto data = it.value().toObject();
        const auto allowed = data.value("settings").toObject().value("d3cold_allowed").toString();
        power.add({it.key(), pcihardware::title(it.key()), shown(data.value("port").toString()), shown(data.value("runtime_status").toString()),
                   shown(data.value("power_state").toString()), shownSetting(allowed, QStringLiteral("d3cold_allowed"))});
    }
    if (!power.rows.isEmpty()) out.tables.prepend(power);
    return out;
}

diag::Report pcieComparison(const LinkRun &a, const LinkRun &b, bool judgePower) {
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
    if (!judgePower) return out;

    diag::Table summary;
    summary.title = Text::tr("A/B Summary");
    summary.headers = {Text::tr("Capture"), Text::tr("Battery draw"), Text::tr("Workload latency, median"), Text::tr("Workload latency, p95"),
                       Text::tr("Latency readings"), Text::tr("New PCIe errors"), Text::tr("Time suspended")};
    summary.note = Text::tr("Errors are the sum of all devices without the root ports' totals. Time suspended belongs to the one device whose setting changed. Fewer than 20 latency readings: p95 is the largest of them.");
    const auto device = changedSettings.size() == 1 ? changedSettings.first().endpoint : QString();
    for (const auto *run : {&a, &b}) {
        const auto errorCount = newErrors(*run);
        const auto start = run->start.value("power_settings").toObject().value(device).toObject(), end = run->snapshot.value("power_settings").toObject().value(device).toObject();
        const auto active = counterIncrease(start.value("active_ms"), end.value("active_ms")), suspended = counterIncrease(start.value("suspended_ms"), end.value("suspended_ms"));
        const auto &power = run == &a ? valuesA : valuesB;
        QStringList times{Text::tr("Not entered"), Text::tr("Not entered"), Text::tr("Not entered")};
        if (run->workload) {
            const auto stats = latency(run->workload->values);
            const auto value = [&](double v) { return stats.count ? QStringLiteral("%1 %2").arg(QString::number(v, 'g', 6), unitName(run->workload->unit)) : Text::tr("Unknown"); };
            times = {value(stats.median), value(stats.p95) + (stats.count ? fewReadings(stats) : QString()),
                     QStringLiteral("%1 · %2").arg(workloadName(run->workload->kind)).arg(stats.count)
                         + (run->workload->invalid ? QStringLiteral(" · ") + Text::tr("not numbers: %1").arg(run->workload->invalid) : QString())};
        }
        summary.add(QStringList{run == &a ? QStringLiteral("A") : QStringLiteral("B"), context && power ? Text::tr("%1 W").arg(power->median, 0, 'f', 2) : Text::tr("Unknown")} + times
                    + QStringList{errorCount ? QString::number(*errorCount) : Text::tr("Unknown"),
                                  active && suspended && *active + *suspended ? Text::tr("%1%").arg(100. * double(*suspended) / double(*active + *suspended), 0, 'f', 0) : Text::tr("Unknown")},
                    errorCount.value_or(0) ? diag::Level::Review : diag::Level::Info);
    }
    out.tables.prepend(summary);
    if (a.workload && b.workload) {
        const auto first = latency(a.workload->values), second = latency(b.workload->values);
        if (a.workload->kind != b.workload->kind || a.workload->unit != b.workload->unit)
            out.add(diag::Level::Unknown, Text::tr("The two workload measurements are of different kinds or units and are not compared."));
        else if (!first.enough || !second.enough)
            out.add(diag::Level::Unknown, Text::tr("Each workload measurement needs at least four numbers to be compared."));
        else {
            const int change = latencyChange(first, second);
            out.add(change > 0 ? diag::Level::Review : diag::Level::Info,
                    change > 0 ? Text::tr("The workload took longer with B.") : change < 0 ? Text::tr("The workload was quicker with B.") : Text::tr("No clear difference in workload latency between A and B."),
                    Text::tr("Measured outside Centurion. A and B count as different when their middle halves do not overlap."));
        }
    } else if (a.workload || b.workload) {
        out.add(diag::Level::Unknown, Text::tr("Enter workload latency for both captures to compare it."));
    }
    if (context && valuesA && valuesB) {
        const double delta = valuesB->median - valuesA->median;
        const double noise = std::max({0.5, valuesA->spread, valuesB->spread});
        if (delta < -noise) addErrorCost(a, b, out);
        QString conclusion;
        if (changes != 1 || incompleteSettings || targetDrift || !sameLink)
            conclusion = Text::tr("Attribution requires one verified PCIe setting change.");
        else if (std::abs(delta) > noise)
            conclusion = Text::tr("The difference exceeds the observed variation. Repeat in B/A order under the same workload before drawing a conclusion.");
        else conclusion = Text::tr("The difference is within the observed variation or 0.5 W.");
        out.add(diag::Level::Info, Text::tr("Battery draw A %1 W · B %2 W · Δ %3 W")
            .arg(valuesA->median, 0, 'f', 1).arg(valuesB->median, 0, 'f', 1).arg(delta, 0, 'f', 1), conclusion);
    } else {
        const auto readingsA = newReadings(a.power).size(), readingsB = newReadings(b.power).size();
        out.add(diag::Level::Unknown, Text::tr("Comparable battery draw was unavailable."),
                context && a.power.first().supply == QLatin1String("battery") && std::min(readingsA, readingsB) < MinReadings
                    ? Text::tr("New battery readings: A %1 · B %2. Each capture needs %3.").arg(readingsA).arg(readingsB).arg(MinReadings) : QString());
    }
    return out;
}

}  // namespace healthtesting
