#include "testingmodel.h"

#include "diagsources.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <tuple>

namespace healthtesting {
bool samePower(const PowerSample &a, const PowerSample &b) {
    return !a.boot.isEmpty() && a.boot == b.boot && !a.supply.isEmpty() && a.supply == b.supply
        && !a.profile.isEmpty() && a.profile == b.profile;
}

QList<double> newReadings(const QList<PowerSample> &samples) {
    QList<double> out;
    for (qsizetype i = 1; i < samples.size(); ++i)
        if (samples[i].watts && samples[i - 1].watts && *samples[i].watts != *samples[i - 1].watts) out << *samples[i].watts;
    if (!out.isEmpty()) out.removeFirst();
    return out;
}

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
    if (samples.isEmpty() || samples.first().supply != QLatin1String("battery")) return {};
    for (const auto &sample : samples)
        if (!samePower(samples.first(), sample) || !sample.watts || !std::isfinite(*sample.watts)) return {};
    auto watts = newReadings(samples);
    if (watts.size() < MinReadings) return {};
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
struct Latency {
    double low = 0, median = 0, high = 0, p95 = 0; // low and high are the quartiles
    int count = 0;
    bool enough = false;
};

Latency latency(QList<double> times) {
    if (times.isEmpty()) return {};
    std::sort(times.begin(), times.end());
    const auto rank = [&](double q) { return times.at(qsizetype(std::ceil(q * double(times.size()))) - 1); };
    return {rank(0.25), rank(0.5), rank(0.75), rank(0.95), int(times.size()), times.size() >= 4};
}

/// µs
Latency latency(const QJsonObject &disk, const QString &gap) {
    QList<double> times;
    for (const auto &value : disk.value(gap).toArray()) times << value.toDouble();
    return latency(times);
}

QString duration(double us) {
    return us < 1000 ? Text::tr("%1 µs").arg(us, 0, 'f', 0) : Text::tr("%1 ms").arg(us / 1000, 0, 'f', 2);
}
/// Under 20 readings the 95th percentile is the largest of them.
QString fewReadings(const Latency &value) {
    return value.count < 20 ? QStringLiteral(" ") + Text::tr("(only %1 readings)").arg(value.count) : QString();
}
QString shownLatency(const Latency &value) {
    return value.enough ? QStringLiteral("%1 / %2").arg(duration(value.median), duration(value.p95)) + fewReadings(value) : Text::tr("Unknown");
}
/// -1 = B is sooner, 1 = B is slower. A and B differ only when their middle halves do not overlap.
int latencyChange(const Latency &a, const Latency &b) { return b.low > a.high ? 1 : b.high < a.low ? -1 : 0; }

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

/// The values of one setting in root's journal.
static QString settingText(const QJsonValue &values) {
    QStringList out;
    for (const auto &value : values.toArray()) out << value.toVariant().toString();
    const auto text = out.join(QStringLiteral(", "));
    return text.isEmpty() ? QStringLiteral("—") : text;
}

static QString changeText(const QJsonObject &change) {
    const auto before = change.value("original"), after = change.value("applied");
    QStringList parts;
    if (before.isObject()) { // the L1 states of a PCIe link, changed together
        const auto old = before.toObject(), now = after.toObject();
        for (auto it = old.begin(); it != old.end(); ++it)
            if (now.value(it.key()) != it.value())
                parts << QStringLiteral("%1 %2 → %3").arg(it.key(), it.value().toString(), now.value(it.key()).toString());
    } else parts << QStringLiteral("%1 → %2").arg(settingText(before), settingText(after));
    return change.value("label").toString() + QStringLiteral(" · ") + parts.join(QStringLiteral(", "));
}

diag::Report restoreReport(const QJsonArray &results) {
    auto out = report(QStringLiteral("restore"), Text::tr("Restored Values"));
    diag::Table table;
    table.title = out.title;
    table.headers = {Text::tr("Setting"), Text::tr("Original"), Text::tr("Set in Testing"), Text::tr("Now"), Text::tr("Result")};
    table.note = Text::tr("Now was read after the restore. A value that something else has set since is left as it is.");
    for (const auto &item : results) {
        const auto row = item.toObject();
        const auto label = row.value("label").toString(), error = row.value("error").toString();
        const auto original = row.value("original"), applied = row.value("applied"), live = row.value("live");
        const bool saved = row.value("kind") == QLatin1String("nvidia");
        const auto result = !error.isEmpty() ? error
            : saved ? Text::tr("Saved value restored. The running module keeps its value until the driver is loaded again.") : Text::tr("Restored");
        const auto level = !error.isEmpty() ? diag::Level::Review : diag::Level::Info;
        const auto now = [&](const QString &value) { return live.isNull() || value.isEmpty() ? Text::tr("Unknown") : saved ? Text::tr("%1 (saved)").arg(value) : value; };
        if (original.isObject()) { // the L1 states of a PCIe link, restored together
            const auto old = original.toObject(), set = applied.toObject();
            for (auto it = old.begin(); it != old.end(); ++it)
                table.add({QStringLiteral("%1 · %2").arg(label, it.key()), it.value().toString(), shown(set.value(it.key()).toString()),
                           now(live.toObject().value(it.key()).toString()), result}, level);
        } else table.add({label, settingText(original), settingText(applied), now(settingText(live)), result}, level);
    }
    if (!table.rows.isEmpty()) out.tables << table;
    return out;
}

ChangeLog changeLog(const QString &root) {
    ChangeLog out;
    const auto journal = diagsrc::loadJson(root + QStringLiteral("/var/lib/centurion/testing-changes.json"));
    const auto boot = journal.value("boot").toString();
    const bool thisBoot = boot == rd(root, QStringLiteral("/proc/sys/kernel/random/boot_id"));
    bool unclean = false;
    if (!thisBoot) {
        const auto exposure = diagsrc::loadJson(root + QStringLiteral("/var/lib/centurion/exposure.json"), 8 << 20);
        for (const auto &entry : exposure.value("boots").toArray())
            if (entry.toObject().value("boot") == boot) unclean = entry.toObject().value("clean") == QJsonValue(false);
    }
    for (const auto &entry : journal.value("changes").toArray()) {
        const auto change = entry.toObject();
        // Saved NVIDIA overrides outlive a restart. Everything else is reset by it.
        const bool saved = change.value("kind") == QLatin1String("nvidia");
        if (saved) out.nvidia << change;
        if (thisBoot || saved) out.active.prepend(changeText(change));
        else if (unclean) out.crashed.prepend(changeText(change));
    }
    if (!out.crashed.isEmpty()) out.crashedBoot = boot;
    return out;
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

namespace {
QString gapText(const QString &gap) { return gap == QLatin1String("long") ? Text::tr("3 s") : Text::tr("0.1 s"); }
const QString latencyGaps[] = {QStringLiteral("long"), QStringLiteral("short")};

QString latencyNote() {
    return Text::tr("Median and 95th percentile of single 4 KiB reads, each after a pause in which nothing else used the drive. Under 20 readings the 95th percentile is the largest of them.");
}

QJsonObject diskNamed(const QJsonArray &disks, const QJsonValue &name) {
    for (const auto &disk : disks) if (disk.toObject().value("name") == name) return disk.toObject();
    return {};
}

void compareLatency(const AbRun &run, diag::Report &out) {
    diag::Table table;
    table.title = Text::tr("Drive Latency After a Pause");
    table.headers = {Text::tr("Drive"), Text::tr("Pause"), Text::tr("A median / p95"), Text::tr("B median / p95")};
    table.note = latencyNote();
    QList<diag::Finding> findings;
    bool unknown = false;
    for (const auto &item : run.latencyA) {
        const auto a = item.toObject();
        const auto name = a.value("name").toString();
        const auto b = diskNamed(run.latencyB, name);
        for (const auto &gap : latencyGaps) {
            const auto first = latency(a, gap), second = latency(b, gap);
            table.add({name, gapText(gap), shownLatency(first), shownLatency(second)});
            if (!first.enough || !second.enough) { unknown = true; continue; }
            const int change = latencyChange(first, second);
            if (!change) continue;
            const bool slower = change > 0;
            diag::Finding finding;
            finding.level = slower ? diag::Level::Review : diag::Level::Info;
            finding.title = (slower ? Text::tr("%1 took %2 longer to answer with B after a %3 pause.")
                                    : Text::tr("%1 answered %2 sooner with B after a %3 pause."))
                .arg(name, duration(std::abs(second.median - first.median)), gapText(gap));
            finding.detail = Text::tr("Median read time A %1 · B %2.").arg(duration(first.median), duration(second.median));
            findings << finding;
        }
    }
    if (unknown) findings << diag::Finding{diag::Level::Unknown, Text::tr("Drive latency could not be compared completely."),
                                           Text::tr("The drive was in use or could not be read."), {}, {}, {}, {}};
    else if (findings.isEmpty()) findings << diag::Finding{diag::Level::Info, Text::tr("No clear difference in drive latency between A and B."), {}, {}, {}, {}, {}};
    out.findings = findings + out.findings;
    out.tables.prepend(table);
}
}

diag::Report latencyReport(const QJsonArray &disks) {
    auto out = report(QStringLiteral("latency"), Text::tr("Drive Latency After a Pause"));
    diag::Table table;
    table.title = out.title;
    table.headers = {Text::tr("Drive"), Text::tr("Pause"), Text::tr("Median / p95"), Text::tr("Reads"), Text::tr("Skipped, drive in use")};
    table.note = latencyNote();
    for (const auto &item : disks) {
        const auto disk = item.toObject();
        const auto name = disk.value("name").toString();
        if (const auto error = disk.value("error").toString(); !error.isEmpty()) {
            out.add(diag::Level::Unknown, Text::tr("%1 could not be read.").arg(name), error);
            continue;
        }
        bool enough = true;
        for (const auto &gap : latencyGaps) {
            const auto value = latency(disk, gap);
            enough &= value.enough;
            table.add({name, gapText(gap), shownLatency(value), QString::number(disk.value(gap).toArray().size()),
                       QString::number(disk.value("busy").toInt())});
        }
        if (!enough) out.add(diag::Level::Unknown, Text::tr("%1 was in use too often to measure its latency.").arg(name), {},
                             Text::tr("Close programs that use the drive and measure again."));
    }
    if (!table.rows.isEmpty()) out.tables << table;
    if (disks.isEmpty()) out.add(diag::Level::Info, Text::tr("No NVMe drive was found."));
    else if (out.findings.isEmpty()) out.add(diag::Level::Info, Text::tr("Drive latency was measured."), {},
        Text::tr("To see what a setting changes, run A/B in Edit settings."));
    return out;
}

namespace {
QString signedWatts(double watts) { return Text::tr("%1 W").arg((watts > 0 ? QStringLiteral("+") : QString()) + QString::number(watts, 'f', 2)); }

struct Block { double mean = 0, low = 0, high = 0, variance = 0; int fresh = 0; };
struct AbPower {
    QList<Block> blocks;
    double a = 0, b = 0, noise = 0; // W
    bool enough = false;
    int change = 0; // -1 = B uses less, 1 = B uses more, 0 = within the noise
    double pairs[2] = {0, 0}; // B - A of blocks 1 and 2, and of blocks 4 and 3
    bool inconsistent = false; // the pairs point in opposite directions, each by more than the noise inside its blocks
};

AbPower abPower(const AbRun &run) {
    AbPower out;
    for (const auto &samples : run.blocks) {
        // The battery repeats a reading until its controller has a new one: only changes count as evidence.
        QList<double> fresh;
        double sum = 0;
        for (const auto &sample : samples) {
            const double watts = sample.watts.value_or(0);
            sum += watts;
            if (fresh.isEmpty() || fresh.last() != watts) fresh << watts;
        }
        Block block;
        block.fresh = int(fresh.size());
        if (!samples.isEmpty()) {
            block.mean = sum / double(samples.size());
            block.low = *std::min_element(fresh.cbegin(), fresh.cend());
            block.high = *std::max_element(fresh.cbegin(), fresh.cend());
            for (double w : fresh) block.variance += (w - block.mean) * (w - block.mean);
            block.variance /= std::max(1, block.fresh - 1);
        }
        out.blocks << block;
    }
    const auto &blocks = out.blocks;
    out.enough = blocks.size() == 4 && std::all_of(blocks.cbegin(), blocks.cend(), [](const Block &block) { return block.fresh >= 3; });
    if (!out.enough) return out;
    out.a = (blocks[0].mean + blocks[3].mean) / 2;
    out.b = (blocks[1].mean + blocks[2].mean) / 2;
    double error = 0;
    for (const auto &block : blocks) error += block.variance / block.fresh / 4;
    out.noise = std::max({std::abs(blocks[0].mean - blocks[3].mean), std::abs(blocks[1].mean - blocks[2].mean), 2 * std::sqrt(error)});
    if (std::abs(out.b - out.a) > out.noise) out.change = out.b < out.a ? -1 : 1;
    const auto clear = [&](int pair, const Block &a, const Block &b) {
        out.pairs[pair] = b.mean - a.mean;
        return std::abs(out.pairs[pair]) > 2 * std::sqrt(a.variance / a.fresh + b.variance / b.fresh);
    };
    const bool first = clear(0, blocks[0], blocks[1]), second = clear(1, blocks[3], blocks[2]);
    out.inconsistent = !out.change && first && second && out.pairs[0] * out.pairs[1] < 0;
    return out;
}
}

diag::Report abReport(const AbRun &run) {
    const auto measured = abPower(run);
    const auto &blocks = measured.blocks;
    LinkRun a = run.a, b = run.b;
    a.captureOrder = 1;
    b.captureOrder = 2;
    a.power = run.blocks.value(0);
    b.power = run.blocks.value(1) + run.blocks.value(2);
    auto out = pcieComparison(a, b, false);
    out.title = Text::tr("Automatic A/B Experiment");
    if (!run.latencyError.isEmpty()) out.findings.prepend({diag::Level::Unknown, Text::tr("Drive latency could not be measured."), run.latencyError, {}, {}, {}, {}});
    else if (!run.latencyA.isEmpty()) compareLatency(run, out);
    else out.limits << Text::tr("Latency was not measured because no NVMe drive is behind this setting. Deeper link sleep can save power and still make the first access after idle slower.");
    if (blocks.size() != 4) return out;

    diag::Table table;
    table.title = Text::tr("Battery Draw in A-B-B-A Order");
    table.headers = {Text::tr("Step"), run.setting, Text::tr("Average"), Text::tr("Lowest to highest"), Text::tr("New battery readings"), Text::tr("B − A of the pair")};
    table.note = Text::tr("Measuring A before and after B cancels a steady drift, such as a machine that is cooling down. The average is used because the battery repeats each value until it has a new one: every value counts for as long as it was reported. The journal keeps the same averages.");
    for (int i = 0; i < 4; ++i) {
        const bool second = i == 1 || i == 2;
        const auto &block = blocks.at(i);
        table.add({QStringLiteral("%1 · %2").arg(i + 1).arg(second ? QLatin1Char('B') : QLatin1Char('A')), second ? run.valueB : run.valueA,
                   Text::tr("%1 W").arg(block.mean, 0, 'f', 2),
                   Text::tr("%1 to %2 W").arg(block.low, 0, 'f', 2).arg(block.high, 0, 'f', 2), QString::number(block.fresh),
                   !second ? QString() : measured.enough ? signedWatts(measured.pairs[i - 1]) : Text::tr("Unknown")});
    }
    out.tables.prepend(table);

    diag::Finding power;
    if (!measured.enough) {
        power.level = diag::Level::Unknown;
        power.title = Text::tr("The battery reported too few new readings to compare A and B.");
    } else {
        const double delta = measured.b - measured.a;
        const auto amount = Text::tr("%1 W (%2%)").arg(std::abs(delta), 0, 'f', 2)
            .arg(measured.a > 0 ? 100 * std::abs(delta) / measured.a : 0, 0, 'f', 1);
        power.title = !measured.change ? Text::tr("No clear difference in battery draw between A and B.")
            : measured.change < 0 ? Text::tr("B used %1 less than A.").arg(amount) : Text::tr("B used %1 more than A.").arg(amount);
        power.detail = Text::tr("Measured difference %1 W. Repeats of the same value varied by up to %2 W.")
            .arg(delta, 0, 'f', 2).arg(measured.noise, 0, 'f', 2);
        if (measured.inconsistent) {
            const auto mean = [&](int i) { return blocks.at(i).mean; };
            power.level = diag::Level::Review;
            power.title = Text::tr("The two pairs disagree: B − A was %1 in the first and %2 in the second.").arg(signedWatts(measured.pairs[0]), signedWatts(measured.pairs[1]));
            if ((mean(0) < mean(1)) == (mean(1) < mean(2)) && (mean(1) < mean(2)) == (mean(2) < mean(3)))
                power.detail += QLatin1Char(' ') + Text::tr("The draw moved one way through all four steps. A steady drift, such as cooling down, looks like this without any effect of B.");
            power.action = Text::tr("Let the machine settle, keep the workload and screen brightness the same and run it again.");
        } else if (!measured.change) power.action = Text::tr("If you expect a small effect, close background programs and run it again.");
    }
    if (measured.change < 0) addErrorCost(a, b, out);
    out.findings.prepend(power);
    return out;
}

namespace {
constexpr int MaxRuns = 200;
QString runsPath() { return diagsrc::dataDir() + QStringLiteral("/testing-experiments.json"); }

/// The device a row ID names, without what changes over a restart: nvme0 and nvme1 can swap.
QString stableTarget(const QString &id, const QString &root) {
    const auto device = id.section(QLatin1Char('/'), 0, 0), setting = id.section(QLatin1Char('/'), 1);
    const auto address = device.startsWith(QLatin1String("nvme")) ? rd(root, QStringLiteral("/sys/class/nvme/%1/address").arg(device)) : device;
    const auto pci = QStringLiteral("/sys/bus/pci/devices/%1/").arg(address);
    return QStringLiteral("%1 %2:%3 %4").arg(address, rd(root, pci + QLatin1String("vendor")), rd(root, pci + QLatin1String("device")), setting);
}

}

QJsonObject abRecord(const AbRun &run, const QJsonObject &write, const QString &root) {
    const auto power = abPower(run);
    QJsonArray latencies;
    for (const auto &item : run.latencyA) {
        const auto a = item.toObject(), b = diskNamed(run.latencyB, a.value("name"));
        for (const auto &gap : latencyGaps) {
            const auto first = latency(a, gap), second = latency(b, gap);
            if (first.enough && second.enough)
                latencies << QJsonObject{{"disk", a.value("name")}, {"gap", gap}, {"a_us", first.median}, {"b_us", second.median},
                                         {"change", latencyChange(first, second)}};
        }
    }
    const auto profile = run.blocks.value(0).value(0).profile;
    const auto values = QJsonDocument(QJsonArray{write.value("expected"), write.value("values")}).toJson(QJsonDocument::Compact);
    return {{"key", QStringList{write.value("kind").toString(), stableTarget(write.value("id").toString(), root), QString::fromUtf8(values), profile}
                        .join(QLatin1Char('|'))},
            {"time", QDateTime::currentSecsSinceEpoch()}, {"setting", run.setting}, {"a", run.valueA}, {"b", run.valueB},
            {"enough", power.enough}, {"a_w", power.a}, {"b_w", power.b}, {"change", power.change}, {"inconsistent", power.inconsistent}, {"latency", latencies},
            {"profile", profile}, {"kernel", rd(root, QStringLiteral("/proc/sys/kernel/osrelease"))},
            {"bios", rd(root, QStringLiteral("/sys/class/dmi/id/bios_version"))},
            {"nvidia", rd(root, QStringLiteral("/sys/module/nvidia/version"))}};
}

QJsonArray savedRuns(bool *readable) {
    bool missing = false;
    const auto runs = diagsrc::loadJson(runsPath(), 1 << 20, &missing).value("runs");
    if (readable) *readable = missing || runs.isArray();
    return runs.toArray();
}

QString saveRun(const QJsonObject &record, QJsonArray &runs) {
    bool readable = false;
    runs = savedRuns(&readable);
    while (runs.size() >= MaxRuns) runs.removeFirst();
    runs.append(record);
    if (!readable) return Text::tr("The experiment journal is unreadable and was not overwritten: %1").arg(runsPath());
    return diagsrc::saveJson(runsPath(), {{"runs", runs}});
}

diag::Finding repeatFinding(const QJsonArray &runs, const QJsonObject &record) {
    int total = 0, less = 0, more = 0;
    double sum = 0;
    QMap<QString, int> timed, slower, sooner; // by pause
    QSet<QString> systems;
    for (const auto &item : runs) {
        const auto run = item.toObject();
        if (run.value("key") != record.value("key")) continue;
        systems << QStringList{run.value("kernel").toString(), run.value("bios").toString(), run.value("nvidia").toString()}.join(QLatin1Char('|'));
        QMap<QString, QSet<int>> changes;
        for (const auto &entry : run.value("latency").toArray())
            changes[entry.toObject().value("gap").toString()] << entry.toObject().value("change").toInt();
        for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
            ++timed[it.key()];
            slower[it.key()] += it.value().contains(1);
            sooner[it.key()] += it.value().contains(-1);
        }
        if (!run.value("enough").toBool()) continue;
        ++total;
        sum += run.value("b_w").toDouble() - run.value("a_w").toDouble();
        less += run.value("change").toInt() < 0;
        more += run.value("change").toInt() > 0;
    }
    diag::Finding out;
    QStringList detail{Text::tr("A %1 · B %2 · profile %3.").arg(record.value("a").toString(), record.value("b").toString(), shown(record.value("profile").toString()))};
    QString result;
    if (!total) {
        out.level = diag::Level::Unknown;
        result = Text::tr("no run had enough battery readings");
    } else {
        result = less && more ? Text::tr("repeats disagree, B used less power in %1 and more in %2 of %3 runs").arg(less).arg(more).arg(total)
            : less ? Text::tr("B used less power in %1 of %2 runs").arg(less).arg(total)
            : more ? Text::tr("B used more power in %1 of %2 runs").arg(more).arg(total)
                   : Text::tr("no clear difference in battery draw in %1 of %2 runs").arg(total).arg(total);
        detail << Text::tr("Average difference %1.").arg(signedWatts(sum / total));
    }
    for (const auto &gap : latencyGaps) {
        if (slower.value(gap)) detail << Text::tr("After a %1 pause a drive answered later with B in %2 of %3 runs.").arg(gapText(gap)).arg(slower[gap]).arg(timed[gap]);
        if (sooner.value(gap)) detail << Text::tr("After a %1 pause a drive answered sooner with B in %2 of %3 runs.").arg(gapText(gap)).arg(sooner[gap]).arg(timed[gap]);
    }
    if (systems.size() > 1) detail << Text::tr("The kernel, BIOS or NVIDIA driver changed between these runs.");
    out.title = QStringLiteral("%1: %2.").arg(record.value("setting").toString(), result);
    out.detail = detail.join(QLatin1Char(' '));
    const bool agree = less == total || more == total || (!less && !more);
    if (total < 3) out.action = Text::tr("Collect at least three runs. A real effect shows the same direction every time.");
    else if (!agree) out.action = Text::tr("Runs differ. Keep the workload and screen brightness the same and run it again.");
    return out;
}

diag::Report runJournal(const QJsonArray &runs, bool readable) {
    auto out = report(QStringLiteral("journal"), Text::tr("Experiment Journal"));
    if (!readable) {
        out.add(diag::Level::Unknown, Text::tr("The experiment journal could not be read."), runsPath());
        return out;
    }
    if (runs.isEmpty()) {
        out.add(diag::Level::Info, Text::tr("No A/B experiment has been saved yet."), {}, Text::tr("Run A/B in Edit settings. Each finished run is saved here."));
        return out;
    }
    diag::Table table;
    table.title = Text::tr("Saved A/B Experiments");
    table.headers = {Text::tr("Date"), Text::tr("Setting"), Text::tr("A"), Text::tr("B"), Text::tr("Battery A"), Text::tr("Battery B"), Text::tr("Difference"),
                     Text::tr("Drive latency"), Text::tr("Profile"), Text::tr("Kernel"), Text::tr("BIOS"), Text::tr("NVIDIA driver")};
    table.note = Text::tr("The newest %1 runs are kept on this computer.").arg(MaxRuns);
    QSet<QString> seen;
    for (qsizetype i = runs.size(); i-- > 0;) {
        const auto run = runs.at(i).toObject();
        if (const auto key = run.value("key").toString(); !seen.contains(key)) {
            seen << key;
            out.findings << repeatFinding(runs, run);
        }
        const bool enough = run.value("enough").toBool();
        const double a = run.value("a_w").toDouble(), b = run.value("b_w").toDouble();
        const auto entries = run.value("latency").toArray();
        QStringList changed;
        for (const auto &item : entries) {
            const auto entry = item.toObject();
            if (entry.value("change").toInt())
                changed << QStringLiteral("%1, %2: %3 → %4").arg(entry.value("disk").toString(), gapText(entry.value("gap").toString()),
                    duration(entry.value("a_us").toDouble()), duration(entry.value("b_us").toDouble()));
        }
        table.add({diagsrc::when(run.value("time").toInteger()), run.value("setting").toString(), run.value("a").toString(), run.value("b").toString(),
                   enough ? Text::tr("%1 W").arg(a, 0, 'f', 2) : Text::tr("Unknown"), enough ? Text::tr("%1 W").arg(b, 0, 'f', 2) : Text::tr("Unknown"),
                   !enough ? Text::tr("Unknown") : run.value("change").toInt() ? signedWatts(b - a)
                       : run.value("inconsistent").toBool() ? Text::tr("Inconsistent") : Text::tr("Not clear"),
                   entries.isEmpty() ? Text::tr("Not measured") : changed.isEmpty() ? Text::tr("Not clear") : changed.join(QStringLiteral("; ")),
                   shown(run.value("profile").toString()), shown(run.value("kernel").toString()), shown(run.value("bios").toString()),
                   run.value("nvidia").toString().isEmpty() ? Text::tr("Not loaded") : run.value("nvidia").toString()});
    }
    out.tables << table;
    return out;
}

namespace {
struct LoadResult {
    double seconds = 0, startTemp = 0, peakTemp = 0;
    double startSpeed = 0, endSpeed = 0; // MB/s, medians of the first and last ten seconds; 0 = too short
    double slow = 0;                     // seconds under 85% of the start speed
    std::optional<double> light, heavy;  // seconds of host-managed throttling, as the drive counts them
    int events = 0;                      // throttling transitions
    std::optional<double> throttledAt;
};

LoadResult loadResult(const QJsonArray &samples) {
    LoadResult out;
    const auto first = samples.first().toObject(), last = samples.last().toObject();
    const auto grown = [](const QJsonObject &from, const QJsonObject &to, const char *key) -> std::optional<double> {
        const auto a = number(from.value(QLatin1String(key))), b = number(to.value(QLatin1String(key)));
        if (!a || !b || *b < *a) return {};
        return *b - *a;
    };
    const auto median = [](QList<double> values) {
        std::sort(values.begin(), values.end());
        return values.at(values.size() / 2);
    };
    out.seconds = last.value("t").toDouble();
    out.startTemp = out.peakTemp = first.value("temp_c").toDouble();
    out.light = grown(first, last, "throttle_light_s");
    out.heavy = grown(first, last, "throttle_heavy_s");
    out.events = int(grown(first, last, "throttle_light").value_or(0) + grown(first, last, "throttle_heavy").value_or(0));
    QList<double> speeds;
    for (const auto &item : samples) {
        const auto sample = item.toObject();
        out.peakTemp = std::max(out.peakTemp, sample.value("temp_c").toDouble());
        if (sample.contains("mbs")) speeds << sample.value("mbs").toDouble();
        if (out.throttledAt) continue;
        for (const auto *key : {"throttle_light_s", "throttle_heavy_s", "throttle_light", "throttle_heavy"})
            if (grown(first, sample, key).value_or(0) > 0) out.throttledAt = sample.value("t").toDouble();
    }
    if (speeds.size() < 20) return out;
    out.startSpeed = median(speeds.first(10));
    out.endSpeed = median(speeds.last(10));
    double previous = 0;
    for (const auto &item : samples) {
        const auto sample = item.toObject();
        const double t = sample.value("t").toDouble();
        if (sample.contains("mbs") && sample.value("mbs").toDouble() < 0.85 * out.startSpeed) out.slow += t - previous;
        previous = t;
    }
    return out;
}
}

diag::Report nvmeLoad(const QJsonArray &runs) {
    auto out = report(QStringLiteral("nvme-load"), Text::tr("NVMe Load Test"));
    const auto seconds = [](double value) { return Text::tr("%1 s").arg(value, 0, 'f', 0); };
    const auto celsius = [](double value) { return Text::tr("%1 °C").arg(value, 0, 'f', 0); };
    const auto speed = [](double value) { return value > 0 ? Text::tr("%1 MB/s").arg(value, 0, 'f', 0) : Text::tr("Unknown"); };
    diag::Table table;
    table.title = Text::tr("Load Tests on This Visit");
    table.headers = {Text::tr("Test"), Text::tr("Drive"), Text::tr("T1 / T2"), Text::tr("Length"), Text::tr("Temperature, start to peak"),
                     Text::tr("Speed, start to end"), Text::tr("Slower than at the start"), Text::tr("T1 / T2 throttling")};
    table.note = Text::tr("Slower means under 85% of the median speed in the first ten seconds. The drive itself counts the time of T1 (light) and T2 (heavy) throttling.");
    for (qsizetype i = runs.size(); i-- > 0;) {
        const auto run = runs.at(i).toObject();
        const auto samples = run.value("samples").toArray();
        if (samples.isEmpty()) continue;
        const auto thermal = run.value("thermal").toObject();
        const auto name = run.value("name").toString();
        const auto threshold = [&](const char *key) {
            const auto kelvin = number(thermal.value(QLatin1String(key)));
            return !kelvin ? Text::tr("Unknown") : *kelvin == 0 ? Text::tr("Off") : celsius(*kelvin - 273);
        };
        const auto r = loadResult(samples);
        table.add({QString::number(i + 1), name, QStringLiteral("%1 / %2").arg(threshold("tmt1_k"), threshold("tmt2_k")), seconds(r.seconds),
                   QStringLiteral("%1 → %2").arg(celsius(r.startTemp), celsius(r.peakTemp)),
                   QStringLiteral("%1 → %2").arg(speed(r.startSpeed), speed(r.endSpeed)), r.startSpeed > 0 ? seconds(r.slow) : Text::tr("Unknown"),
                   QStringLiteral("%1 / %2").arg(r.light ? seconds(*r.light) : Text::tr("Unknown"), r.heavy ? seconds(*r.heavy) : Text::tr("Unknown"))});
        if (i != runs.size() - 1) continue;

        const auto stopped = run.value("stopped").toString();
        const double throttled = r.light.value_or(0) + r.heavy.value_or(0);
        if (stopped == QLatin1String("limit"))
            out.add(diag::Level::Review, Text::tr("%1 reached its limit of %2 after %3. The load stopped there.").arg(name, celsius(run.value("limit_c").toDouble()), seconds(r.seconds)),
                    Text::tr("The limit is the drive's warning temperature, or 80 °C when it reports none."), Text::tr("Check the airflow and the contact between the drive and its heatsink."));
        if (throttled > 0 || r.events > 0)
            out.add(diag::Level::Review, throttled > 0 ? Text::tr("%1 throttled for %2 of %3.").arg(name, seconds(throttled), seconds(r.seconds))
                                                        : Text::tr("%1 throttled for less than a second.").arg(name),
                    Text::tr("Light throttling %1, heavy %2. It started after %3.").arg(seconds(r.light.value_or(0)), seconds(r.heavy.value_or(0)), seconds(r.throttledAt.value_or(0))));
        const bool slower = r.slow >= 5;
        if (slower)
            out.add(diag::Level::Review, Text::tr("%1 read slower than at the start for %2 of %3.").arg(name, seconds(r.slow), seconds(r.seconds)),
                    Text::tr("Speed %1 at the start, %2 at the end.").arg(speed(r.startSpeed), speed(r.endSpeed))
                        + (throttled > 0 || r.events > 0 ? QString() : QLatin1Char(' ') + Text::tr("The drive counted no T1 or T2 throttling. Its own firmware limits or other programs can also slow it down.")));
        if (r.startSpeed <= 0)
            out.add(diag::Level::Unknown, Text::tr("The test was too short to compare speeds."), Text::tr("It needs at least 20 seconds."));
        else if (!slower && throttled <= 0 && !r.events)
            out.add(diag::Level::Info, Text::tr("%1 kept its speed for %2. The peak was %3.").arg(name, seconds(r.seconds), celsius(r.peakTemp)));
        if (stopped == QLatin1String("read")) out.add(diag::Level::Review, Text::tr("A read from %1 failed and ended the test.").arg(name), {}, Text::tr("Check the drive in Drive health."));
        if (stopped == QLatin1String("temperature")) out.add(diag::Level::Unknown, Text::tr("The temperature could no longer be read, so the load stopped."));
        if (const double other = run.value("other_mb").toDouble(); other > 0.05 * run.value("read_mb").toDouble())
            out.add(diag::Level::Info, Text::tr("Other programs used the drive during the test."), Text::tr("They moved %1 MB. Close them and run the test again for a clean result.").arg(other, 0, 'f', 0));
    }
    if (table.rows.isEmpty()) out.add(diag::Level::Unknown, Text::tr("The load test gave no readings."));
    else out.tables << table;
    return out;
}

diag::Report nvmeThermal(const QJsonObject &before, const QJsonObject &now) {
    auto out = report(QStringLiteral("nvme"), Text::tr("NVMe Thermal Experiment"));
    diag::Table table;
    table.title = Text::tr("Controller Thermal Settings");
    table.headers = {Text::tr("Controller"), Text::tr("HCTM"), Text::tr("Allowed range"), Text::tr("Warning / critical"), Text::tr("Active T1 / T2"),
                     Text::tr("Temperature"), Text::tr("Headroom"), Text::tr("New T1 / T2 events"), Text::tr("New warning / critical minutes")};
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
                        countDelta(old.value(QStringLiteral("throttle_heavy")), smart.value(QStringLiteral("throttle_heavy")))),
                   QStringLiteral("%1 / %2").arg(countDelta(old.value("warning_temp_minutes"), smart.value("warning_temp_minutes")),
                        countDelta(old.value("critical_temp_minutes"), smart.value("critical_temp_minutes")))});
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

namespace {
constexpr double NearStart = 3; // °C
const QString CompositeSensor = QStringLiteral("Composite");

/// {label, value} of every "temp*_<suffix>" of the controller, °C.
QMap<QString, double> nvmeTemperatures(const QString &controller, const QString &suffix, const QString &root) {
    const auto device = QFileInfo(root + QStringLiteral("/sys/class/nvme/") + controller).canonicalFilePath();
    QMap<QString, double> out;
    if (device.isEmpty()) return out;
    const auto hwmon = root + QStringLiteral("/sys/class/hwmon/");
    for (const auto &entry : diagsrc::dir(hwmon)) {
        const auto base = hwmon + entry + QLatin1Char('/');
        const auto parent = QFileInfo(base + QLatin1String("device")).canonicalFilePath();
        if (diagsrc::read(base + QLatin1String("name"), 32) != QLatin1String("nvme")
            || (parent != device && parent != QFileInfo(device + QLatin1String("/device")).canonicalFilePath())) continue;
        for (const auto &file : diagsrc::dir(base, {QStringLiteral("temp*_label")})) {
            bool ok = false;
            const double value = diagsrc::read(base + file.section(QLatin1Char('_'), 0, 0) + suffix, 32).toDouble(&ok) / 1000;
            if (ok && value > -40 && value < 150) out.insert(diagsrc::read(base + file, 32), value); // no drive means 65261.8 °C
        }
        break;
    }
    return out;
}

QJsonObject nvmeController(const QJsonObject &reply, const QString &name) {
    for (const auto &item : reply.value("controllers").toArray()) if (item.toObject().value("name") == name) return item.toObject();
    return {};
}

QString span(qint64 ms) {
    const auto s = ms / 1000;
    return s < 60 ? Text::tr("%1 s").arg(s) : Text::tr("%1 min %2 s").arg(s / 60).arg(s % 60);
}
}

NvmeSample nvmeSample(const QString &controller, const QString &root) {
    NvmeSample out;
    out.temps = nvmeTemperatures(controller, QStringLiteral("_input"), root);
    static const QRegularExpression disk(QStringLiteral("^nvme[0-9]+n[0-9]+$"));
    for (const auto &name : diagsrc::dir(root + QStringLiteral("/sys/block/"), {controller + QLatin1String("n*")})) {
        if (!disk.match(name).hasMatch()) continue;
        const auto fields = diagsrc::read(root + QStringLiteral("/sys/block/%1/stat").arg(name)).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 7) continue;
        out.readMb = out.readMb.value_or(0) + fields.at(2).toDouble() * 512 / 1e6;
        out.writtenMb = out.writtenMb.value_or(0) + fields.at(6).toDouble() * 512 / 1e6;
    }
    return out;
}
QMap<QString, double> nvmeLimits(const QString &controller, const QString &root) {
    auto out = nvmeTemperatures(controller, QStringLiteral("_max"), root);
    for (const auto &label : out.keys()) if (out.value(label) <= 0) out.remove(label);
    return out;
}
QString nvmeTolerance(const QString &controller, const QString &root) {
    return rd(root, QStringLiteral("/sys/class/nvme/%1/power/pm_qos_latency_tolerance_us").arg(controller));
}

void attachLatency(QList<NvmeRun> &runs, const QJsonArray &disks, const QString &root) {
    QSet<QString> seen;
    for (auto run = runs.rbegin(); run != runs.rend(); ++run) {
        if (seen.contains(run->name)) continue;
        seen << run->name;
        if (run->apstAfter.isEmpty() || run->apstAfter != nvmeTolerance(run->name, root)
            || run->after.value("boot").toString() != rd(root, QStringLiteral("/proc/sys/kernel/random/boot_id"))) continue;
        const auto thermal = nvmeController(run->after, run->name).value("thermal").toObject();
        for (const auto &item : disks) {
            const auto disk = item.toObject();
            if (!disk.value("name").toString().startsWith(run->name + QLatin1Char('n'))) continue; // nvme0n1 belongs to nvme0
            // Absent when HCTM could not be read or changed during the measurement.
            if (thermal.value("supported") == QJsonValue(false)
                || (number(thermal.value("tmt1_k")) && disk.value("hctm_k").toArray() == QJsonArray{thermal.value("tmt1_k"), thermal.value("tmt2_k")}))
                run->latency = disk;
            break;
        }
    }
}

QJsonObject saveNvmeRuns(const QList<NvmeRun> &runs) {
    QJsonArray out;
    for (const auto &run : runs) {
        const auto reply = [&](const QJsonObject &all) {
            return all.isEmpty() ? all : QJsonObject{{"boot", all.value("boot")}, {"controllers", QJsonArray{nvmeController(all, run.name)}}};
        };
        QJsonObject saved{{"name", run.name}, {"before", reply(run.before)}, {"after", reply(run.after)},
                          {"apst", QJsonArray{run.apstBefore, run.apstAfter}}, {"latency", run.latency}};
        if (!run.samples.isEmpty()) {
            const auto &a = run.samples.first(), &b = run.samples.last();
            saved.insert("at", QJsonArray{a.at.toMSecsSinceEpoch(), b.at.toMSecsSinceEpoch()});
            if (a.readMb && a.writtenMb && b.readMb && b.writtenMb) saved.insert("mb", QJsonArray{*a.readMb, *a.writtenMb, *b.readMb, *b.writtenMb});
            double peak = 0;
            for (const auto &sample : run.samples) peak = std::max(peak, sample.temps.value(CompositeSensor));
            if (peak > 0) saved.insert("peak", peak);
        }
        out << saved;
    }
    return {{"runs", out}};
}

QList<NvmeRun> savedNvmeRuns(const QJsonObject &saved) {
    QList<NvmeRun> out;
    for (const auto &item : saved.value("runs").toArray()) {
        const auto o = item.toObject();
        const auto at = o.value("at").toArray(), mb = o.value("mb").toArray(), apst = o.value("apst").toArray();
        if (o.value("name").toString().isEmpty() || at.size() != 2) continue;
        NvmeRun run;
        run.name = o.value("name").toString();
        run.before = o.value("before").toObject();
        run.after = o.value("after").toObject();
        run.apstBefore = apst.at(0).toString();
        run.apstAfter = apst.at(1).toString();
        run.latency = o.value("latency").toObject();
        for (int i = 0; i < 2; ++i) {
            NvmeSample sample;
            sample.at = QDateTime::fromMSecsSinceEpoch(at.at(i).toInteger());
            if (mb.size() == 4) { sample.readMb = mb.at(2 * i).toDouble(); sample.writtenMb = mb.at(2 * i + 1).toDouble(); }
            if (const double peak = o.value("peak").toDouble(); i == 1 && peak > 0) sample.temps.insert(CompositeSensor, peak);
            run.samples << sample;
        }
        out << run;
    }
    while (out.size() > MaxNvmeRuns) out.removeFirst();
    return out;
}

bool nvmeGap(const NvmeRun &run, qsizetype i) {
    if (i <= 0) return false;
    const auto &a = run.samples.at(i - 1), &b = run.samples.at(i);
    return a.at.msecsTo(b.at) > 2.5 * NvmeWatchIntervalMs || a.suspendNs != b.suspendNs || a.temps.keys() != b.temps.keys();
}

bool nvmeCooled(const NvmeRun &run) {
    if (run.samples.size() < 2) return false;
    const auto &first = run.samples.first().temps;
    for (const auto *sample : {&run.samples.at(run.samples.size() - 2), &run.samples.last()})
        for (auto it = first.begin(); it != first.end(); ++it)
            if (!sample->temps.contains(it.key()) || sample->temps.value(it.key()) > it.value() + NearStart) return false;
    return true;
}

void nvmeCurve(const NvmeRun &run, diag::Report &out) {
    if (run.samples.isEmpty()) return;
    const auto celsius = [](double value) { return Text::tr("%1 °C").arg(value, 0, 'f', 0); };
    diag::Table table;
    table.title = Text::tr("Temperature Watch, %1").arg(run.name);
    table.headers = {Text::tr("Sensor"), Text::tr("At the start"), Text::tr("Peak"), Text::tr("Time to the peak"), Text::tr("Limit"),
                     Text::tr("Least headroom"), Text::tr("At the end"), Text::tr("Back within 3 °C of the start, after the peak")};
    table.note = Text::tr("Watched for %1, one reading every 10 s. Each reading asks the drive for its temperature, which can keep it from its deepest sleep state. Every sensor is compared with its own limit only.")
        .arg(span(run.samples.first().at.msecsTo(run.samples.last().at)));
    QSet<QString> sensors;
    for (const auto &sample : run.samples) for (const auto &label : sample.temps.keys()) sensors << label;
    auto labels = sensors.values();
    labels.sort();
    for (const auto &label : labels) {
        std::optional<double> start, last;
        double peak = 0;
        qsizetype top = -1;
        for (qsizetype i = 0; i < run.samples.size(); ++i) {
            const auto it = run.samples.at(i).temps.constFind(label);
            if (it == run.samples.at(i).temps.cend()) { last.reset(); continue; }
            last = *it;
            if (!start) start = *it;
            if (top < 0 || *it > peak) { peak = *it; top = i; }
        }
        const auto &hot = run.samples.at(top).at;
        QString back;
        const bool rose = peak - *start >= NearStart;
        if (!rose) back = Text::tr("It rose by less than 3 °C");
        bool gap = false, found = false;
        qsizetype previous = top; // the last reading before a possible return
        const auto near = [&](qsizetype i) { return run.samples.at(i).temps.contains(label) && run.samples.at(i).temps.value(label) <= *start + NearStart; };
        for (qsizetype i = top + 1; rose && i < run.samples.size() && !found; ++i) {
            gap |= nvmeGap(run, i);
            if (!run.samples.at(i).temps.contains(label)) continue;
            if (near(i) && i + 1 < run.samples.size() && near(i + 1) && !nvmeGap(run, i + 1)) {
                back = Text::tr("After %1 to %2").arg(span(hot.msecsTo(run.samples.at(previous).at)), span(hot.msecsTo(run.samples.at(i).at)));
                found = true;
            }
            previous = i;
        }
        if (rose && !found) back = gap ? Text::tr("Unknown, readings are missing") : Text::tr("Not yet back");
        const auto limit = run.limits.constFind(label);
        const bool limited = limit != run.limits.cend();
        table.add({label, celsius(*start), celsius(peak), span(run.samples.first().at.msecsTo(hot)), limited ? celsius(*limit) : Text::tr("Not reported"),
                   limited ? celsius(*limit - peak) : Text::tr("Unknown"), last ? celsius(*last) : Text::tr("Unknown"), back},
                  limited && peak >= *limit ? diag::Level::Review : diag::Level::Info);
        if (limited && peak >= *limit)
            out.add(diag::Level::Review, Text::tr("%1, %2: %3 reached the sensor's limit of %4.").arg(run.name, label, celsius(peak), celsius(*limit)), {},
                    Text::tr("Check the airflow and the contact between the drive and its heatsink."));
        else if (label == CompositeSensor)
            out.add(diag::Level::Info, Text::tr("%1 went from %2 to %3.").arg(run.name, celsius(*start), celsius(peak)),
                    rose ? Text::tr("Back within 3 °C of the start, after the peak: %1.").arg(back) : QString());
    }
    if (labels.isEmpty()) out.add(diag::Level::Unknown, Text::tr("%1 reports no temperature.").arg(run.name));
    else out.tables << table;
}

void nvmeSettings(const QList<NvmeRun> &runs, diag::Report &out) {
    struct Side { QJsonObject drive, thermal, smart; };
    const auto side = [](const NvmeRun &run, const QJsonObject &reply) {
        const auto drive = nvmeController(reply, run.name);
        return Side{drive, drive.value("thermal").toObject(), drive.value("smart").toObject()};
    };
    // The same drive, firmware and boot, known on both sides.
    const auto same = [](const QJsonObject &bootA, const Side &a, const QJsonObject &bootB, const Side &b) {
        if (bootA.value("boot").toString().isEmpty() || bootA.value("boot") != bootB.value("boot") || a.drive.value("identity").toString().isEmpty()) return false;
        for (const char *key : {"identity", "model", "firmware"}) if (a.drive.value(QLatin1String(key)) != b.drive.value(QLatin1String(key))) return false;
        return true;
    };
    const auto hctm = [](const Side &s) -> std::optional<QPair<double, double>> {
        const auto t1 = number(s.thermal.value("tmt1_k")), t2 = number(s.thermal.value("tmt2_k"));
        if (!t1 || !t2) return {};
        return QPair{*t1, *t2};
    };
    const auto shownHctm = [](const std::optional<QPair<double, double>> &value) {
        if (!value) return Text::tr("Unknown");
        const auto one = [](double k) { return k == 0 ? Text::tr("Off") : Text::tr("%1 °C").arg(k - 273, 0, 'f', 0); };
        return QStringLiteral("%1 / %2").arg(one(value->first), one(value->second));
    };
    const auto tolerance = [](const QString &us) { return us.isEmpty() ? Text::tr("Unknown") : Text::tr("%1 µs").arg(us); };
    struct Result { qsizetype number; Side start, end; bool steady; std::optional<double> moved; double peak; };
    QList<Result> results;
    diag::Table table;
    table.title = Text::tr("HCTM and APST, Watched Runs");
    table.headers = {Text::tr("Run"), Text::tr("Drive"), Text::tr("T1 / T2"), Text::tr("APST latency tolerance"), Text::tr("Read and written"), Text::tr("Composite, peak"),
                     Text::tr("New T1 / T2 events"), Text::tr("T1 / T2 time"), Text::tr("New warning / critical minutes"), Text::tr("Read latency, 3 s pause, median / p95")};
    table.note = Text::tr("The drive's counters are read at the start and end of a run, and only the same drive, firmware and boot are compared. The latency comes from Measure drive latency on the PCIe tab, when it runs after the watch with the same HCTM and APST values. Runs are kept when Centurion closes. The tolerance is a permission: whether the drive entered its deepest sleep state is not read.");
    for (qsizetype i = 0; i < runs.size(); ++i) {
        const auto &run = runs.at(i);
        if (run.before.isEmpty() && run.after.isEmpty()) continue; // the watch beside a load test
        Result r{i, side(run, run.before), side(run, run.after), false, {}, 0};
        const bool matching = same(run.before, r.start, run.after, r.end);
        const auto t = hctm(r.start), t2 = hctm(r.end);
        r.steady = matching && t == t2 && (t || r.start.thermal.value("supported") == QJsonValue(false)) && !run.apstBefore.isEmpty() && run.apstBefore == run.apstAfter;
        if (!run.samples.isEmpty()) {
            const auto &a = run.samples.first(), &b = run.samples.last();
            if (a.readMb && b.readMb && a.writtenMb && b.writtenMb && *b.readMb >= *a.readMb && *b.writtenMb >= *a.writtenMb)
                r.moved = *b.readMb - *a.readMb + *b.writtenMb - *a.writtenMb;
        }
        for (const auto &sample : run.samples) r.peak = std::max(r.peak, sample.temps.value(CompositeSensor));
        const auto delta = [&](const char *x, const char *y, const QString &unit = {}) {
            const auto one = [&](const char *key) {
                const auto text = matching ? countDelta(r.start.smart.value(QLatin1String(key)), r.end.smart.value(QLatin1String(key))) : Text::tr("Unknown");
                return text == Text::tr("Unknown") || unit.isEmpty() ? text : unit.arg(text);
            };
            return QStringLiteral("%1 / %2").arg(one(x), one(y));
        };
        const auto between = [](const QString &a, const QString &b) { return a == b ? a : QStringLiteral("%1 → %2").arg(a, b); };
        table.add({QString::number(i + 1), run.name, between(shownHctm(t), shownHctm(t2)), between(tolerance(run.apstBefore), tolerance(run.apstAfter)),
                   r.moved ? Text::tr("%1 GB").arg(*r.moved / 1000, 0, 'f', 1) : Text::tr("Unknown"), r.peak > 0 ? Text::tr("%1 °C").arg(r.peak, 0, 'f', 0) : Text::tr("Unknown"),
                   delta("throttle_light", "throttle_heavy"), delta("throttle_light_s", "throttle_heavy_s", Text::tr("%1 s")),
                   delta("warning_temp_minutes", "critical_temp_minutes"),
                   run.latency.isEmpty() ? Text::tr("Not measured") : shownLatency(latency(run.latency, latencyGaps[0]))},
                  r.steady ? diag::Level::Info : diag::Level::Unknown);
        results << r;
    }
    if (results.isEmpty()) return;
    out.tables << table;
    const auto &last = results.last();
    const auto &run = runs.at(last.number);
    if (!last.steady)
        out.add(diag::Level::Unknown, Text::tr("Run %1 cannot show the effect of a setting.").arg(last.number + 1),
                Text::tr("The drive, its firmware, the boot, HCTM or APST changed during the run or could not be read at both ends."));
    const auto earlier = std::find_if(results.crbegin() + 1, results.crend(), [&](const Result &r) { return runs.at(r.number).name == run.name; });
    if (!last.steady || earlier == results.crend()) return;
    const auto &old = runs.at(earlier->number);
    const auto pair = Text::tr("Runs %1 and %2").arg(earlier->number + 1).arg(last.number + 1);
    if (!earlier->steady || !same(old.after, earlier->end, run.before, last.start)) {
        out.add(diag::Level::Unknown, Text::tr("%1 are not compared.").arg(pair), Text::tr("They need the same drive, firmware and boot, and settings that stayed the same during each run."));
        return;
    }
    const bool thermal = hctm(earlier->end) != hctm(last.start), apst = old.apstAfter != run.apstBefore;
    QStringList detail{Text::tr("Composite peak %1 °C → %2 °C.").arg(earlier->peak, 0, 'f', 0).arg(last.peak, 0, 'f', 0)};
    if (!earlier->moved || !last.moved) detail << Text::tr("The amount of data could not be compared.");
    else if (std::abs(*last.moved - *earlier->moved) > 0.2 * std::max(*last.moved, *earlier->moved))
        detail << Text::tr("The runs moved different amounts of data, %1 GB and %2 GB, so temperature and throttling cannot be put down to the setting.")
                      .arg(*earlier->moved / 1000, 0, 'f', 1).arg(*last.moved / 1000, 0, 'f', 1);
    if (thermal && apst)
        out.add(diag::Level::Review, Text::tr("%1: HCTM and APST both changed. This is an observation only.").arg(pair), detail.join(QLatin1Char(' ')), Text::tr("Change one of them at a time."));
    else
        out.add(diag::Level::Info, thermal ? Text::tr("%1: only HCTM changed.").arg(pair) : apst ? Text::tr("%1: only the APST latency tolerance changed.").arg(pair)
                                                                                                    : Text::tr("%1: no setting changed, so the difference between them is chance or workload.").arg(pair),
                detail.join(QLatin1Char(' ')), thermal || apst ? Text::tr("Repeat with the old value to confirm.") : QString());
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
            for (const auto *key : {"start", "end", "kind", "mode", "entered", "hw_sleep_us", "dgpu_before", "dgpu_after"}) trial.insert(QLatin1String(key), sleep->value(QLatin1String(key)));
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
/// The state the kernel entered; when its log did not say, the one selected when the sleep began.
QString sleepState(const QJsonObject &trial) {
    const QString entered = trial.value(QStringLiteral("entered")).toString();
    return entered.isEmpty() ? trial.value(QStringLiteral("mode")).toString() : entered;
}

QString stateName(const QString &state) { return state == QLatin1String("deep") ? QStringLiteral("S3 (deep)") : shown(state); }

/// s2idle, S3 and hibernation are different tests.
QString sleepMode(const QJsonObject &trial) {
    const QString kind = trial.value(QStringLiteral("kind")).toString();
    return !kind.isEmpty() && kind != QLatin1String("suspend") ? kind : stateName(sleepState(trial));
}

QString trialOptions(const QJsonObject &trial) {
    const auto options = trial.value(QStringLiteral("options")).toObject();
    const auto value = [&](const char *key) { const auto v = scalar(options.value(QLatin1String(key)).toString()); return v.isEmpty() ? QStringLiteral("?") : v; };
    // The threshold does something only in an s2idle sleep with S0ix on, so it must not split or explain other trials.
    const bool threshold = value("EnableS0ixPowerManagement") == QLatin1String("1") && trial.value(QStringLiteral("kind")) == QLatin1String("suspend")
        && sleepState(trial) == QLatin1String("s2idle");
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
    runs.headers = {Text::tr("Sleep started"), Text::tr("Selected mode"), Text::tr("Entered mode"), Text::tr("Duration"), Text::tr("Hardware sleep"), Text::tr("Resume"), Text::tr("GPU state"),
                    Text::tr("Xid / GSP events"), Text::tr("Display"), Text::tr("Differences after the wake")};
    runs.note = Text::tr("The selected mode is the setting when the sleep began, the entered mode is what the kernel logged. Hardware sleep is the measured share of the time; it stays unknown when nothing reports it. Events are searched until 5 minutes after the wake and need Centurion's saved event log.");
    groups.title = Text::tr("Sleep Trials by Condition");
    groups.headers = {Text::tr("Mode"), Text::tr("Driver"), Text::tr("Kernel"), Text::tr("GPU mode"), Text::tr("VRAM in use"), Text::tr("Options"),
                      Text::tr("Trials"), Text::tr("Resumed"), Text::tr("With GPU events"), Text::tr("Display returned")};
    groups.note = Text::tr("Mode is the entered one, or the selected one when the kernel's log did not show it. Each result is counted out of the trials where it is known. Compare two rows only when one condition differs. A few trials do not prove a difference. VRAM in use was read when the sleep was marked.");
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
        const bool s2idle = t.value(QStringLiteral("kind")) == QLatin1String("suspend") && sleepState(t) == QLatin1String("s2idle");
        const bool suspend = t.value(QStringLiteral("kind")) == QLatin1String("suspend");
        runs.add({diagsrc::when(start), !slept ? QStringLiteral("—") : suspend ? stateName(t.value(QStringLiteral("mode")).toString()) : sleepMode(t),
                  !slept || !suspend ? QStringLiteral("—") : stateName(t.value(QStringLiteral("entered")).toString()), resumed ? diagsrc::duration(length) : QStringLiteral("—"),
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

QJsonArray errorPeriods(QJsonArray periods, const QJsonObject &now) {
    constexpr int MaxPeriods = 40;
    constexpr qint64 SameEvent = 300; // s, as in HC12: one failure logs a burst of lines
    const auto last = periods.isEmpty() ? QJsonObject{} : periods.last().toObject();
    if (now.value(QStringLiteral("boot")).toString().isEmpty() || now.value(QStringLiteral("driver")).toString().isEmpty()) return periods;
    const bool sameBoot = last.value(QStringLiteral("boot")) == now.value(QStringLiteral("boot"));
    bool goesOn = sameBoot;
    for (const auto *key : {"driver", "recovery", "logs"}) goesOn &= last.value(QLatin1String(key)) == now.value(QLatin1String(key));
    const char *const counters[] = {"active_ms", "cor", "unc"};
    for (const auto *key : counters) { // a lower total means the device was set up again
        const auto before = number(last.value(QLatin1String(key))), after = number(now.value(QLatin1String(key)));
        goesOn &= !before || !after || *after >= *before;
    }
    auto period = goesOn ? last : now;
    if (!goesOn) {
        period.insert(QStringLiteral("from"), sameBoot ? now.value(QStringLiteral("t")) : now.value(QStringLiteral("boot_t")));
        for (const auto *key : counters) period.insert(QStringLiteral("from_") + QLatin1String(key), sameBoot ? now.value(QLatin1String(key)) : QJsonValue(0));
        period.remove(QStringLiteral("boot_t"));
        period.remove(QStringLiteral("events"));
    }
    period.insert(QStringLiteral("t"), now.value(QStringLiteral("t")));
    for (const auto *key : counters) period.insert(QLatin1String(key), now.value(QLatin1String(key)));
    if (const auto times = now.value(QStringLiteral("events")); times.isArray()) {
        int lines = 0, events = 0;
        qint64 previous = 0;
        for (const auto &time : times.toArray()) {
            const qint64 at = time.toInteger();
            if (at < period.value(QStringLiteral("from")).toInteger()) continue;
            if (!lines++ || at - previous > SameEvent) ++events;
            previous = at;
        }
        // The saved log rotates: what was counted once stays counted.
        period.insert(QStringLiteral("lines"), std::max(lines, period.value(QStringLiteral("lines")).toInt()));
        period.insert(QStringLiteral("events"), std::max(events, period.value(QStringLiteral("events")).toInt()));
    }
    if (goesOn) periods.removeLast();
    periods.append(period);
    while (periods.size() > MaxPeriods) periods.removeFirst();
    return periods;
}

void errorRates(const QJsonArray &periods, diag::Report &out) {
    if (periods.isEmpty()) return;
    struct Sum {
        std::optional<double> value = 0;
        void add(const std::optional<double> &v) { value = value && v ? std::optional(*value + *v) : std::nullopt; }
    };
    struct Row { int periods = 0; Sum activeMs, cor, unc, events, lines; };
    QMap<QStringList, Row> rows;
    for (const auto &item : periods) {
        const auto period = item.toObject();
        const auto text = [&](const char *key) { return shown(period.value(QLatin1String(key)).toString()); };
        const auto increase = [&](const QString &key) -> std::optional<double> {
            const auto from = number(period.value(QStringLiteral("from_") + key)), to = number(period.value(key));
            return from && to ? std::optional(*to - *from) : std::nullopt;
        };
        auto &row = rows[{text("recovery"), text("logs"), text("driver"), text("kernel")}];
        ++row.periods;
        row.activeMs.add(increase(QStringLiteral("active_ms")));
        row.cor.add(increase(QStringLiteral("cor")));
        row.unc.add(increase(QStringLiteral("unc")));
        row.events.add(number(period.value(QStringLiteral("events"))));
        row.lines.add(number(period.value(QStringLiteral("lines"))));
    }
    diag::Table t;
    t.title = Text::tr("GPU Errors by Driver Option");
    t.headers = {QStringLiteral("EnablePCIeErrorRecovery"), QStringLiteral("EnableGpuFirmwareLogs"), Text::tr("Driver"), Text::tr("Kernel"), Text::tr("Periods"),
                 Text::tr("GPU active"), Text::tr("AER correctable"), Text::tr("AER uncorrectable"), Text::tr("Xid / GSP events"), Text::tr("Log lines")};
    t.note = Text::tr("Each reading here extends the period of the running boot. Compare the rates per hour of GPU active time, not the counts, and only under a similar load. Lines less than five minutes apart are one event. Saved events can be missing for the time Centurion was not running.");
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto count = [](const std::optional<double> &n) { return n ? QString::number(*n, 'f', 0) : Text::tr("Unknown"); };
        const auto rate = [&](const std::optional<double> &n) {
            return n && it->activeMs.value.value_or(0) > 0 ? Text::tr("%1 (%2 per hour)").arg(*n, 0, 'f', 0).arg(*n * 3.6e6 / *it->activeMs.value, 0, 'g', 2) : count(n);
        };
        t.add(it.key() + QStringList{QString::number(it->periods), it->activeMs.value ? diagsrc::duration(qint64(*it->activeMs.value / 1000)) : Text::tr("Unknown"),
              rate(it->cor.value), rate(it->unc.value), rate(it->events.value), count(it->lines.value)},
              it->unc.value.value_or(0) > 0 || it->events.value.value_or(0) > 0 ? diag::Level::Review : diag::Level::Info);
    }
    out.tables.insert(std::min<qsizetype>(1, out.tables.size()), t);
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
        if (changed(next.profile, profile, Text::tr("Profile")) | changed(next.supply, supply, Text::tr("Power source")) | newScene) contexts_.append(next);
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

QString testingDevice(const QString &root) {
    const auto dmi = QStringLiteral("/sys/class/dmi/id/");
    QStringList out{rd(root, dmi + QLatin1String("product_name")), rd(root, dmi + QLatin1String("product_version"))};
    const auto devices = QStringLiteral("/sys/bus/pci/devices/");
    for (const auto &device : diagsrc::dir(root + devices))
        if (rd(root, devices + device + QLatin1String("/class")).startsWith(QLatin1String("0x03")))
            out << QStringLiteral("%1:%2").arg(rd(root, devices + device + QLatin1String("/vendor")), rd(root, devices + device + QLatin1String("/device")));
    out.removeAll(QString());
    return out.join(QStringLiteral(" · "));
}

QStringList recipeMismatches(const QJsonObject &recipe, const PowerSample &now, const QString &device) {
    QStringList out;
    const auto check = [&](const QString &name, const char *key, const QString &current) {
        const auto saved = recipe.value(QLatin1String(key)).toString();
        if (saved.isEmpty() || saved != current) out << Text::tr("%1: %2 then, %3 now").arg(name, shown(saved), shown(current));
    };
    check(Text::tr("Computer"), "device", device);
    check(Text::tr("Profile"), "profile", now.profile);
    check(Text::tr("Power source"), "supply", now.supply);
    return out;
}

diag::Report sleepReport(const QJsonObject &run) {
    using diag::Level;
    auto out = report(QStringLiteral("sleep"), Text::tr("Sleep Cycles"));
    const auto runs = run.value("runs").toArray();
    const auto seconds = [](const QJsonValue &ms) { return ms.isDouble() ? Text::tr("%1 s").arg(ms.toDouble() / 1000., 0, 'f', 1) : Text::tr("Unknown"); };
    const auto strings = [](const QJsonValue &list) { return list.toVariant().toStringList().join(QStringLiteral(", ")); };
    diag::Table sleeps, settings, events;
    sleeps.title = Text::tr("Sleeps");
    sleeps.headers = {Text::tr("Sleep"), Text::tr("Asleep"), Text::tr("Deep sleep"), Text::tr("Devices off in"), Text::tr("Devices on in"), Text::tr("Woken by"), Text::tr("Result")};
    settings.title = Text::tr("Settings Changed by Sleep");
    settings.headers = {Text::tr("Sleep"), Text::tr("Setting"), Text::tr("Before"), Text::tr("After")};
    events.title = Text::tr("Hardware Events in the Kernel Log");
    events.headers = {Text::tr("Sleep"), Text::tr("Event"), Text::tr("Message")};
    int slept = 0, failed = 0, early = 0, late = 0;
    double asleep = 0, deep = 0;
    bool severe = false;
    QString missing, failure;
    QStringList earlyBy;
    QSet<QString> changed;
    for (const auto &value : runs) {
        const auto sleep = value.toObject();
        const auto number = QString::number(sleep.value("cycle").toInt());
        const auto lost = strings(sleep.value("missing"));
        const auto wake = sleep.value("wake").toString(), irq = sleep.value("irq").toString();
        const bool ok = sleep.value("ok").toBool();
        QString result = Text::tr("Everything came back"), share = Text::tr("Unknown");
        auto level = Level::Ok;
        if (ok) {
            ++slept;
            early += wake == QLatin1String("early");
            late += wake == QLatin1String("late");
            if (wake == QLatin1String("early") && !irq.isEmpty() && !earlyBy.contains(irq)) earlyBy << irq;
            if (const auto hw = sleep.value("hw_sleep_ms"); hw.isDouble() && sleep.value("asleep_ms").toDouble() > 0) {
                asleep += sleep.value("asleep_ms").toDouble();
                deep += hw.toDouble();
                share = QStringLiteral("%1%").arg(std::min(100., 100 * hw.toDouble() / sleep.value("asleep_ms").toDouble()), 0, 'f', 0);
            }
        } else {
            ++failed;
            failure = QStringList{sleep.value("last_failed_dev").toString(), sleep.value("last_failed_step").toString(), sleep.value("last_failed_errno").toString()}
                          .join(QStringLiteral(" · "));
            result = Text::tr("Did not sleep: %1").arg(failure);
            level = Level::Review;
        }
        for (const auto &item : sleep.value("settings").toArray()) {
            const auto setting = item.toObject();
            const auto name = setting.value("name").toString();
            changed << name;
            settings.add({number, name, shown(setting.value("from").toString()), shown(setting.value("to").toString())}, Level::Review);
            if (ok) { result = Text::tr("Settings changed"); level = Level::Review; }
        }
        for (const auto &item : sleep.value("events").toArray()) {
            const auto event = item.toObject();
            const bool warning = event.value("level").toString() == QLatin1String("warn");
            severe |= !warning;
            events.add({number, event.value("title").toString(), event.value("text").toString()}, warning ? Level::Review : Level::Attention);
        }
        if (!lost.isEmpty()) {
            missing = lost;
            result = Text::tr("Missing: %1").arg(lost);
            level = Level::Attention;
        }
        sleeps.add({number, seconds(sleep.value("asleep_ms")), run.value("mode").toString() == QLatin1String("s2idle") ? share : QStringLiteral("—"),
                    seconds(sleep.value("suspend_ms")), seconds(sleep.value("resume_ms")),
                    !ok ? QStringLiteral("—") : wake == QLatin1String("alarm") ? Text::tr("The alarm") : irq.isEmpty() ? Text::tr("Unknown") : QStringLiteral("IRQ %1").arg(irq),
                    result}, level);
    }
    if (!missing.isEmpty())
        out.add(Level::Attention, Text::tr("Missing after sleep %1: %2.").arg(runs.size()).arg(missing),
                Text::tr("They had not come back 15 seconds after waking, so the test ended there."),
                Text::tr("Restart to get them back. If it happens again, repeat the test without the settings changed in Testing."));
    if (!events.rows.isEmpty())
        out.add(severe ? Level::Attention : Level::Review, Text::tr("The kernel logged %1 hardware events during the sleeps.").arg(events.rows.size()),
                Text::tr("They were logged while the machine went to sleep, slept or woke."));
    if (failed)
        out.add(Level::Review, Text::tr("%1 of %2 sleeps failed.").arg(failed).arg(runs.size()), Text::tr("Last failure: %1").arg(failure),
                Text::tr("The first name is the device whose driver refused."));
    if (!changed.isEmpty())
        out.add(Level::Review, Text::tr("%1 settings had another value after waking.").arg(changed.size()),
                Text::tr("A charger or profile change during the test can also be the reason."));
    if (late)
        out.add(Level::Review, Text::tr("The alarm did not wake the machine from %1 sleeps.").arg(late), Text::tr("It slept on until something else woke it, such as the power button."));
    if (early)
        out.add(Level::Review, Text::tr("%1 sleeps ended before the alarm.").arg(early),
                earlyBy.isEmpty() ? QString() : Text::tr("Woken by IRQ %1.").arg(earlyBy.join(QStringLiteral(", "))), Text::tr("Health → Sleep & wake lists the devices that may wake the machine."));
    if (run.value("mode").toString() == QLatin1String("s2idle") && asleep > 0 && deep < asleep / 2)
        out.add(Level::Review, Text::tr("Only %1% of the sleep was deep.").arg(100 * deep / asleep, 0, 'f', 0),
                Text::tr("The rest of the time the processor stayed partly awake, which costs battery."), Text::tr("Health → Sleep & wake shows what keeps the hardware awake."));
    if (slept && slept == runs.size() && out.findings.isEmpty())
        out.add(Level::Ok, Text::tr("Every device and setting came back after %1 sleeps.").arg(slept));
    if (const auto error = run.value("error").toString(); !error.isEmpty())
        out.add(Level::Unknown, Text::tr("The test ended after %1 of %2 sleeps.").arg(runs.size()).arg(run.value("cycles").toInt()), error);
    else if (run.value("stopped").toString() == QLatin1String("stopped"))
        out.add(Level::Info, Text::tr("Stopped after %1 of %2 sleeps.").arg(runs.size()).arg(run.value("cycles").toInt()));
    for (const auto &table : {sleeps, settings, events}) if (!table.rows.isEmpty()) out.tables << table;
    out.limits << Text::tr("Sleep mode: %1. The kernel gives the share of deep sleep only for s2idle.").arg(shown(run.value("mode").toString()))
               << Text::tr("Values that no file shows, such as Curve Optimizer offsets, are not compared.")
               << Text::tr("If the machine never woke, Health → Investigations → Sleep / Resume Failure Matrix lists that sleep after the restart.");
    return out;
}

bool WmiEvent::operator<(const WmiEvent &other) const {
    return std::tie(deviceClass, busId, type) < std::tie(other.deviceClass, other.busId, other.type);
}

void WmiWindow::add(qint64 ms, const WmiEvent &event) {
    if (sequence.size() >= 500 || (counts.size() >= 128 && !counts.contains(event))) {
        ++gaps;
        return;
    }
    sequence.append({ms, event});
    if (++counts[event] == 1) firstMs.insert(event, ms);
}

QString keyboardBacklight(const QString &root) { return rd(root, QStringLiteral("/sys/class/leds/platform::kbd_backlight/brightness")); }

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

bool wmiNotification(const QString &deviceClass, const QString &busId) {
    return deviceClass.contains(QLatin1String("wmi"), Qt::CaseInsensitive) || busId.startsWith(QLatin1String("PNP0C14"));
}

QString wmiMeaning(uint code, const QStringList &guids, const QString &root) {
    // Names from the kernel's lenovo-wmi-gamezone documentation, ideapad-laptop and LenovoLegionLinux.
    static const QMap<QString, const char *> names{
        {"8FC0DE0C-B4E4-43FD-B0F3-8871711C1294", QT_TRANSLATE_NOOP("HealthTesting", "Lenovo hotkey")},
        {"D320289E-8FEA-41E0-86F9-611D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Power mode changed")},
        {"D320289E-8FEA-41E1-86F9-611D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Power mode settings changed")},
        {"D320289E-8FEA-41E0-86F9-711D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Charging mode changed")},
        {"D320289E-8FEA-41E0-86F9-911D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Effective thermal mode changed")},
        {"BC72A435-E8C1-4275-B3E2-D8B8074ABA59", QT_TRANSLATE_NOOP("HealthTesting", "Fan cooling run finished")},
        {"10AFC6D9-EA8B-4590-A2E7-1CD3C84BB4B1", QT_TRANSLATE_NOOP("HealthTesting", "Key lock changed")},
        {"BFD42481-AEE3-4502-A107-AFB68425C5F8", QT_TRANSLATE_NOOP("HealthTesting", "GPU state changed")},
        {"D062906B-12D4-4510-999D-4831EE80E985", QT_TRANSLATE_NOOP("HealthTesting", "Overclocking changed")},
        {"BFD42481-AEE3-4501-A107-AFB68425C5F8", QT_TRANSLATE_NOOP("HealthTesting", "Temperature event")},
    };
    QStringList out;
    for (const auto &guid : guids)
        if (const auto *name = names.value(guid.toUpper())) out << Text::tr(name);
    // Observed on the Legion Pro 7 16AFR10H; other firmware can use the same codes for something else.
    if (rd(root, QStringLiteral("/sys/class/dmi/id/product_name")) == QLatin1String("83RU")) {
        QString action;
        switch (code) {
        case 0xd0: case 0xe8: action = QStringLiteral("Fn+Space"); break;
        case 0xe3: action = QStringLiteral("Fn+Q"); break;
        case 0xe5: case 0xe9: action = Text::tr("Charger change"); break;
        case 0xe7: action = QStringLiteral("Fn+Q / %1").arg(Text::tr("Charger change")); break;
        }
        if (!action.isEmpty()) out << Text::tr("seen with %1 on this model").arg(action);
    }
    out.removeDuplicates();
    return out.join(QStringLiteral(" · "));
}

QString keyName(const QJsonObject &line) {
#define NAMED(code) {code, #code}
    static const QMap<int, const char *> keys{
        NAMED(KEY_ESC), NAMED(KEY_MUTE), NAMED(KEY_VOLUMEDOWN), NAMED(KEY_VOLUMEUP), NAMED(KEY_POWER), NAMED(KEY_SLEEP),
        NAMED(KEY_WAKEUP), NAMED(KEY_PROG1), NAMED(KEY_PROG2), NAMED(KEY_PROG3), NAMED(KEY_PROG4), NAMED(KEY_F16),
        NAMED(KEY_CAMERA), NAMED(KEY_HELP), NAMED(KEY_SWITCHVIDEOMODE), NAMED(KEY_KBDILLUMTOGGLE), NAMED(KEY_KBDILLUMDOWN),
        NAMED(KEY_KBDILLUMUP), NAMED(KEY_BRIGHTNESSDOWN), NAMED(KEY_BRIGHTNESSUP), NAMED(KEY_DISPLAY_OFF), NAMED(KEY_WLAN),
        NAMED(KEY_RFKILL), NAMED(KEY_MICMUTE), NAMED(KEY_FAVORITES), NAMED(KEY_UNKNOWN), NAMED(KEY_TOUCHPAD_TOGGLE),
        NAMED(KEY_TOUCHPAD_ON), NAMED(KEY_TOUCHPAD_OFF), NAMED(KEY_PICKUP_PHONE), NAMED(KEY_HANGUP_PHONE), NAMED(KEY_ROOT_MENU),
        NAMED(KEY_SELECTIVE_SCREENSHOT), {0x232, "KEY_REFRESH_RATE_TOGGLE"}, {0x1bf, "KEY_LINK_PHONE"}};
    static const QMap<int, const char *> switches{NAMED(SW_LID), NAMED(SW_TABLET_MODE), NAMED(SW_CAMERA_LENS_COVER)};
#undef NAMED
    const bool key = line.contains(QStringLiteral("key"));
    if (!key && !line.contains(QStringLiteral("switch"))) return {};
    const int code = line.value(key ? QStringLiteral("key") : QStringLiteral("switch")).toInt();
    const auto *name = (key ? keys : switches).value(code);
    const QString out = name ? QString::fromLatin1(name) : QStringLiteral("%1 %2").arg(key ? QStringLiteral("KEY") : QStringLiteral("SW")).arg(code);
    const auto scan = line.value(QStringLiteral("scan"));
    return scan.isDouble() ? out + QStringLiteral(" · scan 0x%1").arg(uint(scan.toInt()), 2, 16, QLatin1Char('0')) : out;
}

diag::Report wmiReport(const QMap<uint, QStringList> &inventory, const WmiWindow &idle,
                       const QList<WmiWindow> &windows, const QString &action, const QString &root) {
    QList<WmiWindow> actions;
    QMap<WmiEvent, QStringList> elsewhere; // the other actions that send it too
    for (const auto &window : windows) {
        if (window.action == action) { actions << window; continue; }
        if (!window.complete || window.gaps) continue;
        for (const auto &key : window.counts.keys()) if (!elsewhere.value(key).contains(window.action)) elsewhere[key] << window.action;
    }
    auto out = report(QStringLiteral("wmi"), Text::tr("WMI Event Correlation"));
    const auto meaning = [&](uint code) { return shown(wmiMeaning(code, inventory.value(code), root)); };
    diag::Table summary, events, advertised, occurrences, keys, sequence, delays;
    sequence.title = Text::tr("Notification Sequence");
    sequence.headers = {Text::tr("Window"), Text::tr("Codes in order"), Text::tr("Times")};
    delays.title = Text::tr("From Notification to State Change");
    delays.headers = {Text::tr("Window"), Text::tr("First notification"), Text::tr("State"), Text::tr("Change"), Text::tr("Time after the notification")};
    delays.note = Text::tr("The state is read about five times a second, so a change is known only between two readings. The time from opening the window to the first notification depends on when you pressed and is no key latency. A notification close to a change does not prove that it caused it.");
    int silent = 0, unannounced = 0, observedStates = 0, backlight = 0;
    keys.title = Text::tr("Key and Switch Events");
    keys.headers = {Text::tr("Window"), Text::tr("Input device"), Text::tr("Key"), Text::tr("Count"), Text::tr("First seen")};
    keys.note = Text::tr("This is what the desktop receives. Keyboards that can type are never read, so keys they report, such as the brightness keys, can be missing here.");
    summary.title = Text::tr("Capture Windows");
    summary.headers = {Text::tr("Window"), Text::tr("Distinct notifications"), Text::tr("Observed capture gaps"), Text::tr("Complete"),
                       Text::tr("Elapsed"), Text::tr("Profile"), Text::tr("Power source")};
    occurrences.title = Text::tr("Notifications by Window");
    occurrences.headers = {Text::tr("Window"), Text::tr("Class / bus ID"), Text::tr("Type"), Text::tr("Meaning"), Text::tr("Count"), Text::tr("First seen")};
    const auto seconds = [](qint64 ms) {
        return ms < 0 ? Text::tr("Unknown") : Text::tr("%1 s").arg(ms / 1000., 0, 'f', 2);
    };
    const auto transition = [](const QString &a, const QString &b) {
        return a == b ? shown(a) : QStringLiteral("%1 → %2").arg(shown(a), shown(b));
    };
    auto append = [&](const QString &label, const WmiWindow &window) {
        summary.add({label, QString::number(window.counts.size()), QString::number(window.gaps), window.complete ? Text::tr("Yes") : Text::tr("No"),
                     seconds(window.elapsedMs), transition(window.states.value(0).power.profile, window.states.isEmpty() ? QString() : window.states.last().power.profile),
                     transition(window.states.value(0).power.supply, window.states.isEmpty() ? QString() : window.states.last().power.supply)});
        if (!window.sequence.isEmpty()) {
            QStringList codes, times;
            for (const auto &[ms, event] : window.sequence) { codes << hex(event.type); times << QString::number(double(ms) / 1000, 'f', 2); }
            if (codes.size() > 20) { codes = codes.first(20) << QStringLiteral("…"); times = times.first(20) << QStringLiteral("…"); }
            sequence.add({label, codes.join(QStringLiteral(" → ")), Text::tr("%1 s").arg(times.join(QStringLiteral(" · ")))});
        }
        for (auto it = window.counts.cbegin(); it != window.counts.cend(); ++it)
            occurrences.add({label, it.key().deviceClass + QStringLiteral(" / ") + it.key().busId, hex(it.key().type), meaning(it.key().type),
                             QString::number(it.value()), seconds(window.firstMs.value(it.key(), -1))});
        for (auto it = window.keys.cbegin(); it != window.keys.cend(); ++it)
            keys.add({label, it.key().first, it.key().second, QString::number(it->count), seconds(it->firstMs)});
    };
    append(Text::tr("Idle"), idle);
    /// What changed in the window, and how long after its first notification that does not also come while idle.
    const auto changes = [&](const QString &label, const WmiWindow &window) {
        std::optional<QPair<qint64, WmiEvent>> first;
        for (const auto &entry : window.sequence) if (!first && !idle.counts.contains(entry.second)) first = entry;
        const auto notified = first ? Text::tr("%1 at %2").arg(hex(first->second.type), seconds(first->first)) : Text::tr("None");
        struct Source { QString name; std::function<QString(const WmiState &)> value; };
        bool changed = false, readable = false;
        for (const auto &source : {Source{Text::tr("Profile"), [](const WmiState &s) { return s.power.profile; }}, Source{Text::tr("Power source"), [](const WmiState &s) { return s.power.supply; }},
                                   Source{Text::tr("Keyboard backlight"), [](const WmiState &s) { return s.backlight; }}}) {
            const WmiState *old = nullptr;
            for (const auto &state : window.states) {
                const auto value = source.value(state);
                if (value.isEmpty()) continue;
                readable = true;
                if (old && source.value(*old) != value) {
                    changed = true;
                    QString time;
                    const auto exact = [](qint64 ms) { return QString::number(double(ms) / 1000, 'f', 2); };
                    if (window.gaps) time = Text::tr("Not certain, notifications were lost");
                    else if (!first) time = Text::tr("Change without a notification");
                    else if (state.to < first->first) time = Text::tr("Before the notification");
                    else if (old->from < first->first) time = Text::tr("Up to %1 s after it, or just before").arg(exact(state.to - first->first));
                    else time = Text::tr("%1 to %2 s").arg(exact(old->from - first->first), exact(state.to - first->first));
                    delays.add({label, notified, source.name, QStringLiteral("%1 → %2").arg(source.value(*old), value), time});
                }
                old = &state;
            }
        }
        for (const auto &state : window.states) if (!state.backlight.isEmpty()) { ++backlight; break; }
        observedStates += readable;
        if (window.gaps || !window.complete) return;
        if (first && readable && !changed) {
            ++silent;
            delays.add({label, notified, QStringLiteral("—"), QStringLiteral("—"), Text::tr("Notification, no change seen")});
        }
        unannounced += !first && changed;
    };
    QMap<WmiEvent, int> observed;
    bool valid = idle.complete && idle.gaps == 0 && actions.size() >= 2;
    for (qsizetype i = 0; i < actions.size(); ++i) {
        const auto &window = actions.at(i);
        append(Text::tr("%1 · %2").arg(action).arg(i + 1), window);
        changes(Text::tr("%1 · %2").arg(action).arg(i + 1), window);
        valid &= window.complete && window.gaps == 0;
        for (auto it = window.counts.cbegin(); it != window.counts.cend(); ++it) ++observed[it.key()];
    }
    // Keys that came with every action and never on their own.
    QStringList steadyKeys;
    if (valid)
        for (auto it = actions.first().keys.cbegin(); it != actions.first().keys.cend(); ++it)
            if (!idle.keys.contains(it.key()) && std::all_of(actions.cbegin(), actions.cend(), [&](const WmiWindow &w) { return w.keys.contains(it.key()); }))
                steadyKeys << QStringLiteral("%1 (%2)").arg(it.key().second, it.key().first);
    events.title = Text::tr("Action Notifications");
    events.headers = {Text::tr("Class / bus ID"), Text::tr("Type"), Text::tr("Meaning"), Text::tr("Action windows"), Text::tr("Idle count"), Text::tr("Matching GUIDs"), Text::tr("Assessment")};
    int candidates = 0;
    for (auto it = observed.cbegin(); it != observed.cend(); ++it) {
        const auto &key = it.key();
        const int background = idle.counts.value(key);
        const auto guids = inventory.value(key.type);
        const bool candidate = valid && !guids.isEmpty() && it.value() == actions.size() && background == 0 && !elsewhere.contains(key);
        candidates += int(candidate);
        QStringList evidence;
        if (background > 0) evidence << Text::tr("Also seen while idle");
        if (elsewhere.contains(key)) evidence << Text::tr("Shared with %1").arg(elsewhere.value(key).join(QStringLiteral(", ")));
        if (it.value() != actions.size()) evidence << Text::tr("Absent from some action windows");
        if (guids.isEmpty()) evidence << Text::tr("No firmware GUID for this code");
        if (!valid) evidence << Text::tr("Capture criteria unmet");
        events.add({key.deviceClass + QStringLiteral(" / ") + key.busId, hex(key.type), meaning(key.type), QString::number(it.value()),
                    QString::number(background), guids.isEmpty() ? Text::tr("Unknown") : guids.join(QStringLiteral(", ")),
                    candidate ? Text::tr("Repeatable candidate") : evidence.join(QStringLiteral(" · "))});
    }
    advertised.title = Text::tr("Firmware Notification Inventory");
    advertised.headers = {Text::tr("Notify ID"), Text::tr("Meaning"), Text::tr("Advertised GUIDs")};
    for (auto it = inventory.cbegin(); it != inventory.cend(); ++it) advertised.add({hex(it.key()), meaning(it.key()), it.value().join(QStringLiteral(", "))});
    out.tables << summary;
    if (!events.rows.isEmpty()) out.tables << events;
    if (!sequence.rows.isEmpty()) out.tables << sequence;
    if (!delays.rows.isEmpty()) out.tables << delays;
    if (!keys.rows.isEmpty()) out.tables << keys;
    if (!occurrences.rows.isEmpty()) out.tables << occurrences;
    if (!advertised.rows.isEmpty()) out.tables << advertised;
    if (!valid) out.add(diag::Level::Unknown, Text::tr("A complete idle window and two complete action windows without capture gaps are required."),
                         Text::tr("Record a new quiet window if it contains unrelated activity. Then repeat the same action once per window."));
    else if (observed.isEmpty()) out.add(diag::Level::Info, Text::tr("No ACPI WMI notifications were observed in the action windows."),
                                         Text::tr("Check the reported profile change and whether the action works. A driver can handle a hotkey without a visible ACPI notification."));
    else out.add(diag::Level::Info, candidates ? Text::tr("Repeatable candidates: %1").arg(candidates) : Text::tr("No repeatable GUID candidate was isolated."),
                 Text::tr("Use the assessment and per-window counts to see which notifications also occur in the background."));
    if (silent) out.add(diag::Level::Info, Text::tr("A notification came, but no observed state changed, in %1 of %2 action windows.").arg(silent).arg(actions.size()),
                        Text::tr("The action may do nothing here, or change something that is not read."));
    if (unannounced) out.add(diag::Level::Info, Text::tr("A state changed without a notification in %1 of %2 action windows.").arg(unannounced).arg(actions.size()),
                             Text::tr("Something else can have changed it, or the firmware does not report it."));
    if (!steadyKeys.isEmpty())
        out.add(diag::Level::Info, Text::tr("%1 reaches the desktop as %2.").arg(action, steadyKeys.join(QStringLiteral(", "))),
                Text::tr("A desktop shortcut can use a key that arrives this way."));
    const auto &keyError = actions.isEmpty() ? idle.keyError : actions.last().keyError;
    if (!keyError.isEmpty()) out.limits << Text::tr("Key events were not read. %1").arg(keyError);
    if (observedStates && !backlight) out.limits << Text::tr("Keyboard backlight: not observed. The kernel reports no level for it.");
    out.limits << Text::tr("A matching code is a candidate. Several GUIDs may share a code, and observations do not prove what caused a notification.");
    return out;
}
}
