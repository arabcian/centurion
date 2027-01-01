#include "testingmodel_parts.h"

#include "diagsources.h"

#include <QJsonValue>

#include <algorithm>
#include <cmath>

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

QString valueText(const QString &kind, const QJsonValue &value) {
    if (value.isObject()) { // the L1 states of a PCIe link
        QStringList out;
        const auto states = value.toObject();
        for (auto it = states.begin(); it != states.end(); ++it) out << QStringLiteral("%1 %2").arg(controlLabel(it.key()), shownSetting(it.value().toString(), it.key()));
        return out.join(QStringLiteral(" · "));
    }
    const auto values = value.toArray();
    if (kind == QLatin1String("pcie")) return QStringLiteral("Gen %1").arg(values.at(0).toInt());
    if (kind == QLatin1String("pcie-aspm")) return shownSetting(values.at(0).toString(), {});
    if (kind == QLatin1String("nvme")) {
        const auto celsius = [&](int i) { const int kelvin = values.at(i).toInt(); return kelvin ? QStringLiteral("%1 °C").arg(kelvin - 273.15, 0, 'f', 0) : Text::tr("Off"); };
        return QStringLiteral("%1 / %2").arg(celsius(0), celsius(1));
    }
    return settingText(value);
}

diag::Report restoreReport(const QJsonArray &results) {
    auto out = report(QStringLiteral("restore"), Text::tr("Restored Values"));
    diag::Table table;
    table.title = out.title;
    table.headers = {Text::tr("Setting"), Text::tr("Original"), Text::tr("Set in Misc"), Text::tr("Now"), Text::tr("Result")};
    table.note = Text::tr("Now was read after the restore. A value that something else has set since is left as it is.");
    for (const auto &item : results) {
        const auto row = item.toObject();
        const auto label = row.value("label").toString(), error = row.value("error").toString();
        const auto original = row.value("original"), applied = row.value("applied"), live = row.value("live");
        const auto result = !error.isEmpty() ? error : Text::tr("Restored");
        const auto level = !error.isEmpty() ? diag::Level::Review : diag::Level::Info;
        const auto now = [&](const QString &value) { return live.isNull() || value.isEmpty() ? Text::tr("Unknown") : value; };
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
        if (thisBoot) {
            out.active.prepend(changeText(change));
            out.changes.prepend(change);
        } else if (unclean) out.crashed.prepend(changeText(change)); // a restart resets every change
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
                Text::tr("Restart to get them back. If it happens again, repeat the test without the settings changed in Misc."));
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

}  // namespace healthtesting
