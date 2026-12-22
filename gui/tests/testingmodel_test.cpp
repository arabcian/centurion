#include "../src/testingmodel.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <algorithm>

using namespace healthtesting;

#define CHECK(condition) do { if (!(condition)) { qCritical() << "FAILED" << #condition << __LINE__; return 1; } } while (false)

static bool contains(const diag::Report &report, const QString &needle) {
    return report.toText().contains(needle);
}

static void put(const QString &root, const QString &path, const QByteArray &text) {
    QDir().mkpath(QFileInfo(root + path).path());
    QFile f(root + path);
    if (!f.open(QIODevice::WriteOnly) || f.write(text) != text.size()) qFatal("Could not write fixture");
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto root = dir.path();
    put(root, "/proc/sys/kernel/random/boot_id", "test-boot");
    put(root, "/sys/firmware/acpi/platform_profile", "balanced");
    put(root, "/sys/class/power_supply/BAT0/type", "Battery");
    put(root, "/sys/class/power_supply/BAT0/status", "Discharging");
    put(root, "/sys/class/power_supply/BAT0/current_now", "1000000");
    put(root, "/sys/class/power_supply/BAT0/voltage_now", "12000000");
    put(root, "/sys/class/power_supply/USB0/scope", "Device");
    put(root, "/sys/class/power_supply/USB0/online", "1");
    const auto power = powerSample(root);
    CHECK(power.supply == "battery" && power.profile == "balanced" && power.watts == 12.0);

    const auto link = [](const char *target, const char *aer, const char *identity) {
        return QJsonObject{{"links", QJsonObject{{"0000:01:00.0", QJsonObject{{"identity", identity},
            {"port", "0000:00:01.1"}, {"link", "8 GT/s ×16"}, {"target_speed", target}, {"aer", aer}}}}}};
    };
    LinkRun a, b;
    a.power = QList<PowerSample>(6, power);
    b.power = a.power;
    for (auto &sample : b.power) sample.watts = 9.0;
    a.start = a.snapshot = link("32 GT/s", "1 / 9 / 0", "identical");
    b.start = b.snapshot = link("8 GT/s", "3 / 5 / 0", "identical");
    const auto links = pcieComparison(a, b);
    CHECK(contains(links, "12.0 W") && contains(links, "9.0 W"));
    CHECK(contains(links, "2 / Unknown / 0")); // reset non-fatal counter is not an increase
    CHECK(!contains(links, "No PCIe setting change"));
    a.captureOrder = 2;
    b.captureOrder = 1;
    CHECK(contains(pcieComparison(a, b), "Unknown / 4 / 0"));
    b.power[3].profile = "performance";
    CHECK(contains(pcieComparison(a, b), "Comparable battery draw was unavailable"));

    const auto withPower = [&](const char *aspm, const char *runtime, const char *aer, const char *identity = "identical") {
        auto snapshot = link("8 GT/s", aer, identity);
        snapshot.insert("power_settings", QJsonObject{{"0000:01:00.0", QJsonObject{{"identity", identity},
            {"port", "0000:00:01.1"}, {"port_identity", "port-identity"}, {"aer", aer}, {"power_state", "D0"},
            {"settings", QJsonObject{{"l1_1_aspm", aspm}, {"runtime_pm", runtime}, {"d3cold_allowed", "1"}}}}}});
        return snapshot;
    };
    b.power[3].profile = "balanced";
    a.start = withPower("0", "on", "11 / 1 / 0");
    a.snapshot = withPower("0", "on", "13 / 1 / 0");
    b.start = withPower("1", "on", "17 / 1 / 0");
    b.snapshot = withPower("1", "on", "22 / 2 / 0");
    a.latencyMs = .75;
    b.latencyMs = .9;
    const auto aspm = pcieComparison(a, b);
    CHECK(contains(aspm, "ASPM L1.1") && contains(aspm, "Disabled") && contains(aspm, "Enabled"));
    CHECK(contains(aspm, "2 / 0 / 0") && contains(aspm, "5 / 1 / 0"));
    CHECK(contains(aspm, "Δ 0.150 ms") && contains(aspm, "D3cold allowed"));
    CHECK(!contains(aspm, "Attribution requires one") && !contains(aspm, "No PCIe setting change"));

    b.start = b.snapshot = withPower("0", "auto", "22 / 2 / 0");
    const auto runtime = pcieComparison(a, b);
    CHECK(contains(runtime, "Runtime PM") && contains(runtime, "auto"));
    CHECK(!contains(runtime, "Attribution requires one"));
    b.snapshot.remove("links"); // Auto can suspend the endpoint and hide live link readings.
    CHECK(contains(pcieComparison(a, b), "fixed PCIe generation and width could not be verified"));
    b.snapshot = withPower("1", "auto", "22 / 2 / 0");
    CHECK(contains(pcieComparison(a, b), "Some PCIe values changed during a capture"));
    CHECK(contains(pcieComparison(a, b), "Attribution requires one"));
    b.start = b.snapshot = withPower("1", "auto", "22 / 2 / 0");
    CHECK(contains(pcieComparison(a, b), "More than one PCIe value changed"));

    const auto addCounters = [](QJsonObject &snapshot, const char *active, const char *suspended, const char *errors) {
        auto devices = snapshot.value("power_settings").toObject();
        auto device = devices.value("0000:01:00.0").toObject();
        device.insert("active_ms", active);
        device.insert("suspended_ms", suspended);
        device.insert("aer_details", QJsonObject{{"correctable/RxErr", errors}});
        devices.insert("0000:01:00.0", device);
        snapshot.insert("power_settings", devices);
    };
    addCounters(a.start, "100", "200", "3");
    addCounters(a.snapshot, "400", "200", "5");
    addCounters(b.start, "600", "200", "5");
    addCounters(b.snapshot, "611", "420", "2"); // Counter reset in B.
    const auto evidence = pcieComparison(a, b);
    CHECK(contains(evidence, "Runtime PM Time per Capture") && contains(evidence, "300 / 0") && contains(evidence, "11 / 220"));
    CHECK(contains(evidence, "AER Error Types per Capture") && contains(evidence, "correctable/RxErr"));

    const auto drive = [](const char *boot, int count) {
        return QJsonObject{{"boot", boot}, {"controllers", QJsonArray{QJsonObject{{"identity", "node"},
            {"name", "nvme0"}, {"model", "Drive"}, {"firmware", "1"},
            {"thermal", QJsonObject{{"supported", true}, {"min_k", 318}, {"max_k", 356},
                                     {"warning_k", 356}, {"critical_k", 358}, {"tmt1_k", 343}, {"tmt2_k", 0}}},
            {"smart", QJsonObject{{"temp_c", 65}, {"throttle_light", count}, {"throttle_heavy", 0}}}}}}};
    };
    const auto nvme = nvmeThermal(drive("boot", 10), drive("boot", 12));
    CHECK(nvme.tables.first().rows.first().value(6) == QStringLiteral("5 °C"));
    CHECK(nvme.tables.first().rows.first().value(7) == "2 / 0");
    CHECK(nvmeThermal(drive("other", 10), drive("boot", 12)).tables.first().rows.first().value(7) == "Unknown / Unknown");

    put(root, "/sys/module/nvidia/version", "620.73.04");
    put(root, "/sys/module/nvidia/parameters/NVreg_EnableGpuFirmwareLogs", "0x2");
    put(root, "/proc/driver/nvidia/params", "EnableGpuFirmwareLogs: 0\nRestrictProfilingToAdminUsers: Y\nEnablePCIeErrorRecovery: 1\n");
    const auto nvidia = nvidiaOptions({}, nvidiaSnapshot(root)).tables.first().rows;
    CHECK(nvidia.at(1).value(3) == "1" && nvidia.at(1).value(4) == "procfs");
    CHECK(nvidia.at(2).value(3) == "1");
    CHECK(nvidia.at(3).value(3) == "2" && nvidia.at(3).value(4) == "sysfs");
    CHECK(nvidia.at(1).value(2) == "Unknown"); // configuration not read is not "not set"

    // ── One driver option from the saved change to the next boot ──
    const QString option = QStringLiteral("NVreg_EnablePCIeErrorRecovery"), ownFile = QStringLiteral("/etc/modprobe.d/zz-centurion-nvidia.conf");
    const auto loaded = [&](const QString &value, const QString &bootId) {
        return QJsonObject{{"version", "620"}, {"boot", bootId}, {"options", QJsonObject{{"EnablePCIeErrorRecovery", QJsonObject{{"value", value}, {"source", "procfs"}}}}}};
    };
    const auto conf = [&](const QList<QPair<QString, QString>> &sources) {
        QJsonArray list;
        for (const auto &[source, value] : sources) list.append(QJsonObject{{"source", source}, {"value", value}});
        return QJsonObject{{"file", ownFile}, {"params", QJsonArray{QJsonObject{{"module", "nvidia"}, {"name", option}, {"sources", list}}}}};
    };
    const auto tracked = nvidiaTrack({}, option, {}, "0x1", loaded("0", "boot-1"));
    const auto stateOf = [&](const QJsonObject &now, const QJsonObject &config, const QJsonObject &records) {
        return nvidiaOptions({}, now, config, records).tables.first().rows.at(1);
    };
    const auto own = conf({{ownFile, "0x1"}});
    auto row = stateOf(loaded("0", "boot-1"), own, tracked);
    CHECK(row.value(1) == "0" && row.value(2) == "Not set → 0x1" && row.value(3) == "0" && row.value(6).contains("Waiting for the next module load"));
    CHECK(stateOf(loaded("1", "boot-2"), own, tracked).value(6).startsWith("Loaded"));
    CHECK(stateOf(loaded("0", "boot-2"), own, tracked).value(6).contains("initramfs"));
    CHECK(stateOf(loaded({}, "boot-2"), own, tracked).value(6).contains("not confirmed"));
    CHECK(stateOf(loaded("0", {}), own, tracked).value(6) == "Saved, but not the running value"); // boot unknown
    row = stateOf(loaded("0", "boot-2"), conf({{ownFile, "1"}, {"kernel command line", "0"}}), tracked);
    CHECK(row.value(5) == "kernel command line = 0" && row.value(6).contains("Another source overrides"));
    row = stateOf(loaded("1", "boot-2"), conf({{"/etc/modprobe.d/nvidia.conf", "0"}, {ownFile, "1"}}), tracked);
    CHECK(row.value(5).contains("nvidia.conf = 0") && row.value(6).startsWith("Loaded"));
    CHECK(stateOf(loaded("0", "boot-1"), conf({}), tracked).value(6).contains("no longer in"));
    CHECK(stateOf(loaded("0", "boot-1"), QJsonObject{{"ok", false}}, tracked).value(6).contains("could not be read"));
    CHECK(stateOf(loaded("0", "boot-1"), conf({}), {}).value(6) == "No override saved");
    // Undone before it was loaded: nothing to track. A second value keeps the original starting point.
    CHECK(nvidiaTrack(tracked, option, "1", {}, loaded("0", "boot-1")).isEmpty());
    CHECK(nvidiaTrack(nvidiaTrack({}, option, "0", "1", loaded("0", "boot-1")), option, "1", "0x0", loaded("0", "boot-1")).isEmpty());
    // Removed after it was loaded: a new experiment that waits for its own boot.
    const auto removed = nvidiaTrack(tracked, option, "1", {}, loaded("1", "boot-2"));
    row = stateOf(loaded("1", "boot-2"), conf({}), removed);
    CHECK(row.value(1) == "1" && row.value(2) == "1 → Not set" && row.value(6).contains("Waiting"));
    CHECK(stateOf(loaded("0", "boot-3"), conf({}), removed).value(6) == "Override removed before this boot");
    CHECK(stateOf(loaded("1", "boot-1"), own, nvidiaTrack({}, option, {}, "1", loaded("1", "boot-1"))).value(6).contains("already running"));

    LimitSample p1{power, {{"PL1", "60"}}, {}}, p2{power, {{"PL1", "75"}}, {}}, p3 = p2;
    p2.elapsedMs = 2000;
    const auto drift = firmwareLimits({{p1, p2, p3}});
    CHECK(contains(drift, "Same profile and power source"));
    CHECK(contains(drift, "Firmware Limit Coverage") && contains(drift, "60 / 75"));
    CHECK(contains(drift, "Power Context Timeline") && contains(drift, "2.0 s"));
    CHECK(!contains(firmwareLimits({{p1, p2, p1}}), "Same profile and power source"));
    p3.power.supply = "AC";
    CHECK(contains(firmwareLimits({{p1, p2, p3}}), "Profile or power source changed"));

    // ── Sleep trials: the mark, its own sleep, and what may not be concluded ──
    {
    const QDateTime noon(QDate(2026, 12, 22), QTime(12, 0));
    const qint64 t0 = noon.toSecsSinceEpoch();
    const QString bootA = QStringLiteral("aaaaaaaa-0000-4000-8000-000000000000"), bootB = QStringLiteral("bbbbbbbb-0000-4000-8000-000000000000");
    const auto mark = [&](qint64 at, const QString &s0ix = "1", const QString &threshold = "256") {
        return QJsonObject{{"t", at}, {"boot", bootA}, {"driver", "620"}, {"kernel", "7.4"}, {"gpu_mode", "Hybrid (iGPU + dGPU)"}, {"fail", "0"}, {"vram_mib", 512},
            {"options", QJsonObject{{"EnableS0ixPowerManagement", s0ix}, {"S0ixPowerManagementVideoMemoryThreshold", threshold}}}};
    };
    const auto slept = [&](qint64 start, const QString &mode, const QString &hw = "0", const QString &fails = "0", const QString &boot = {}) {
        return QJsonObject{{"start", start}, {"end", start + 600}, {"kind", "suspend"}, {"mode", mode}, {"boot", boot.isEmpty() ? bootA : boot},
            {"dgpu_before", "suspended"}, {"dgpu_after", "active"}, {"hw_sleep_us", hw}, {"fail_total", fails}};
    };
    const auto event = [&](qint64 at, const QString &title, const QString &boot) {
        diagsrc::LogLine l;
        l.time = QDateTime::fromSecsSinceEpoch(at).toString("yyyy-MM-dd HH:mm:ss");
        l.boot = boot; l.kind = "xid"; l.title = title;
        return l;
    };
    const auto stateAt = [](const QJsonArray &trials, int i) { return trials.at(i).toObject().value("state").toString(); };
    SleepEvidence seen;
    seen.boot = bootA;
    seen.eventsRead = true;
    // Only a sleep after the mark, of the same boot, belongs to the trial.
    seen.sleeps = {slept(t0 - 900, "s2idle"), slept(t0 + 10, "s2idle", "0", "0", bootB)};
    CHECK(stateAt(sleepResolve({mark(t0)}, seen), 0).isEmpty());
    seen.sleeps << slept(t0 + 60, "s2idle", "300000000") << slept(t0 + 700, "deep");
    seen.events = {event(t0 + 30, "before the sleep", bootA), event(t0 + 665, "Xid 79", "aaaaaaaa"), event(t0 + 665, "Xid 79", bootA),
                   event(t0 + 666, "other boot", bootB), event(t0 + 1350, "of the next sleep", bootA)};
    seen.differences = {{t0 + 55, t0 + 680, {"0000:01:00.0: PCIe link 16 → 8"}}};
    auto trials = sleepResolve({mark(t0), mark(t0 + 690)}, seen);
    CHECK(stateAt(trials, 0) == "resumed" && trials.at(0).toObject().value("events").toArray() == QJsonArray{"Xid 79"});
    CHECK(trials.at(0).toObject().value("differences").toArray().size() == 1 && trials.at(1).toObject().value("mode") == "deep");
    CHECK(sleepResolve(trials, SleepEvidence{{}, {}, {}, bootB, {}, false, {}}) == trials); // the logs rotated: the result stays
    const auto sleepReport = [](const QJsonArray &list) {
        auto r = nvidiaOptions({}, {});
        sleepTrials(list, r);
        return r;
    };
    auto trialReport = sleepReport(trials);
    CHECK(trialReport.tables.at(1).title == "Sleep Trials" && trialReport.tables.at(2).title == "Sleep Trials by Condition");
    CHECK(trialReport.tables.at(2).rows.size() == 2); // S3 and s2idle are never one row
    CHECK(trialReport.tables.at(1).rows.at(1).value(3) == "50 %" && trialReport.tables.at(1).rows.at(0).value(3) == "—");
    CHECK(contains(trialReport, "Not answered") && contains(trialReport, "S0ixThreshold=256") && contains(trialReport, "S0ixThreshold=not applicable"));
    // No hardware counter and no saved event log are unknown, not zero and not "no events".
    SleepEvidence bare{{slept(t0 + 60, "s2idle")}, {}, {}, bootA, {}, false, {}};
    trialReport = sleepReport(sleepResolve({mark(t0)}, bare));
    CHECK(trialReport.tables.at(1).rows.first().value(3) == "Unknown" && trialReport.tables.at(1).rows.first().value(6) == "Unknown");
    CHECK(trialReport.tables.at(2).rows.first().value(8) == "Unknown" && trialReport.tables.at(2).rows.first().value(9) == "Unknown");
    // S0ix off: different thresholds are the same condition.
    bare.sleeps << slept(t0 + 2000, "s2idle");
    CHECK(sleepReport(sleepResolve({mark(t0, "0", "256"), mark(t0 + 1000, "0", "1024")}, bare)).tables.at(2).rows.size() == 1);
    CHECK(sleepReport(sleepResolve({mark(t0, "1", "256"), mark(t0 + 1000, "1", "1024")}, bare)).tables.at(2).rows.size() == 2);
    // A missing record is not a failure; a sleep that never came back is.
    trialReport = sleepReport(sleepResolve({mark(t0)}, SleepEvidence{{}, {}, {}, bootB, {}, true, {}}));
    CHECK(contains(trialReport, "No sleep recorded") && contains(trialReport, "not counted as a failure") && !contains(trialReport, "Sleep Trials by Condition"));
    const auto hung = sleepResolve({mark(t0)}, SleepEvidence{{}, {}, QStringLiteral("%1 %2 suspend").arg(bootA).arg(t0 + 5), bootB, {}, true, {}});
    CHECK(stateAt(hung, 0) == "lost" && contains(sleepReport(hung), "0 / 1"));
    CHECK(stateAt(sleepResolve({mark(t0)}, SleepEvidence{{}, {QJsonObject{{"boot", bootA}, {"start", t0 + 5}, {"kind", "suspend"}}}, {}, bootB, {}, true, {}}), 0) == "lost");
    CHECK(stateAt(sleepResolve({mark(t0)}, SleepEvidence{{}, {}, QStringLiteral("%1 %2 suspend").arg(bootA).arg(t0 + 5), bootA, {}, true, {}}), 0).isEmpty());
    CHECK(stateAt(sleepResolve({mark(t0)}, SleepEvidence{{slept(t0 + 5, "deep", "", "1")}, {}, {}, bootA, {}, true, {}}), 0) == "refused");
    }

    // ── Power observation: limits, spikes, gaps, sources, scenes and battery loss ──
    const auto ac = [&](qint64 ms, int ctgp, std::optional<double> driver = {}, std::optional<double> draw = {}) {
        LimitSample s;
        s.power = {QStringLiteral("test-boot"), QStringLiteral("custom"), QStringLiteral("AC"), {}};
        s.elapsedMs = ms;
        s.suspendNs = 0;
        if (ctgp >= 0) s.limits.insert(QStringLiteral("lenovo-wmi-other-0/gpu_nv_ctgp"), QString::number(ctgp));
        s.gpu.address = QStringLiteral("0000:01:00.0");
        s.gpu.limitWatts = driver;
        s.gpu.watts = draw;
        s.adapterOnline = true;
        return s;
    };
    auto found = limitChanges({ac(0, 125), ac(2000, 160), ac(4000, 125)});
    CHECK(found.size() == 1 && found[0].kind == LimitChange::Spike);
    found = limitChanges({ac(0, 125), ac(2000, 160), ac(4000, 160), ac(6000, 160), ac(8000, 125), ac(10000, 125)});
    CHECK(found.size() == 2 && found[0].kind == LimitChange::Confirmed && found[0].sameContext);
    CHECK(found[0].heldMs == 4000 && found[0].returnedMs == 8000 && found[1].returnedMs == -1);
    // A missed reading, a long pause or a sleep between the two samples cuts the confirmation.
    CHECK(limitChanges({ac(0, 125), ac(2000, 160), ac(4000, -1), ac(6000, 160)}).first().kind == LimitChange::Unconfirmed);
    CHECK(limitChanges({ac(0, 125), ac(2000, 160), ac(9000, 160)}).first().kind == LimitChange::Unconfirmed);
    auto slept = ac(4000, 160);
    slept.suspendNs = 60000000000;
    CHECK(limitChanges({ac(0, 125), ac(2000, 160), slept}).first().kind == LimitChange::Unconfirmed);
    CHECK(limitChanges({ac(0, 125), ac(9000, 160), ac(11000, 160)}).isEmpty()); // changed inside a gap
    // Another source for the driver's limit is another series, and its small swings are no change.
    auto otherGpu = ac(2000, 125, 175), otherGpu2 = ac(4000, 125, 175);
    otherGpu.gpu.address = otherGpu2.gpu.address = QStringLiteral("0000:02:00.0");
    CHECK(limitChanges({ac(0, 125, 125), otherGpu, otherGpu2}).isEmpty());
    CHECK(limitChanges({ac(0, 125, 149.6), ac(2000, 125, 150.4), ac(4000, 125, 150.9)}).isEmpty());

    LimitRun game{{ac(0, 125, 125, 24), ac(2000, 125, 125, 116), ac(4000, 125, 150, 138), ac(6000, 125, 150, 144)}, {{1500, true}}};
    const auto raised = firmwareLimits(game);
    CHECK(contains(raised, "reported by the driver rose by 25 W at 4.0 s") && contains(raised, "could not be identified"));
    CHECK(contains(raised, "firmware limits that could be read stayed the same") && contains(raised, "Load start marked"));
    CHECK(raised.tables.last().title == "Visible Power Policy Interfaces");
    const auto demand = firmwareLimits({{ac(0, 125, 125, 24), ac(2000, 125, 125, 60), ac(4000, 125, 125, 116)}});
    CHECK(contains(demand, "GPU draw rose from 24 W to 116 W") && contains(demand, "Only consumption changed"));
    const auto noDriver = firmwareLimits({{ac(0, 125, {}, 24), ac(2000, 125, {}, 60), ac(4000, 125, {}, 116)}});
    CHECK(contains(noDriver, "did not report its limit") && !contains(noDriver, "Only consumption changed"));

    // Same profile, another scene: a new segment, and the change is not called unexplained.
    auto inGame = ac(4000, 160), inGame2 = ac(6000, 160);
    inGame.conditions.insert("scene", "Game");
    inGame2.conditions = inGame.conditions;
    const LimitRun sceneRun{{ac(0, 125), ac(2000, 125), inGame, inGame2}};
    const auto scene = firmwareLimits(sceneRun);
    const auto segments = std::find_if(scene.tables.cbegin(), scene.tables.cend(), [](const auto &t) { return t.title == "Segments by Scene and Profile"; });
    CHECK(segments != scene.tables.cend() && segments->rows.size() == 2);
    CHECK(contains(scene, "0 persistent changes") && contains(scene, "2.0 s – 4.0 s"));

    // Sources: zero bounds mean "not reported", and a mismatch shows both values.
    LimitRun compared{{ac(0, 99), ac(2000, 99), ac(4000, 99)}};
    const auto source = [](int sysfs, int wmae) {
        return QJsonObject{{"limits", QJsonArray{QJsonObject{{"id", "lenovo-wmi-other-0/gpu_nv_ctgp"}, {"sysfs", sysfs}, {"wmae", wmae}, {"default", 80}},
            QJsonObject{{"id", "lenovo-wmi-other-0/gpu_nv_ac_offset"}, {"sysfs", 100}, {"min", 10}, {"max", 130}, {"step", 1}}}}};
    };
    compared.first = {source(99, 125), {}, 300};
    compared.last = {source(99, 125), {}, 4300};
    const auto mismatch = firmwareLimits(compared);
    CHECK(contains(mismatch, "The two sources differ") && contains(mismatch, "99 W") && contains(mismatch, "125 W"));
    CHECK(contains(mismatch, "Not reported") && contains(mismatch, "10 W – 130 W") && !contains(mismatch, "0 W – 0 W"));
    CHECK(limitChanges(compared.samples).isEmpty());
    compared.first = compared.last = {source(99, 99), {}, 300};
    CHECK(!contains(firmwareLimits(compared), "The two sources differ"));

    // Battery loss while the charger stays connected, whatever the status text says.
    const auto battery = [&](qint64 ms, int pct, double wh, bool online = true) {
        auto s = ac(ms, 125);
        s.batteryPct = pct;
        s.batteryWh = wh;
        s.adapterOnline = online;
        s.conditions.insert("battery_status", "Not charging");
        s.conditions.insert("charge_type", "Long_Life");
        return s;
    };
    const auto lost = firmwareLimits({{battery(0, 80, -1), battery(2000, 79, -1), battery(4000, 78, -1)}});
    CHECK(contains(lost, "lost 2 percentage points while the adapter") && contains(lost, "Long_Life"));
    CHECK(contains(firmwareLimits({{battery(0, 76, 75.93), battery(2000, 76, 75.88), battery(4000, 76, 75.83)}}), "lost 0.10 Wh while"));
    // Loss while unplugged is not adapter loss, and recharging ends the stretch without cancelling it.
    CHECK(!contains(firmwareLimits({{battery(0, 80, -1), battery(2000, 79, -1, false), battery(4000, 78, -1)}}), "The battery lost"));
    const auto recharged = firmwareLimits({{battery(0, 80, -1), battery(2000, 79, -1), battery(4000, 80, -1), battery(6000, 80, -1)}});
    CHECK(contains(recharged, "lost 1 percentage points") && contains(recharged, "Battery charging"));
    CHECK(contains(firmwareLimits({{battery(0, 80, -1), battery(2000, 80, -1), battery(4000, 80, -1)}}), "No battery loss was observed"));
    CHECK(!contains(firmwareLimits({{ac(0, 125), ac(2000, 125), ac(4000, 125)}}), "battery loss was observed")); // no reading ≠ no loss
    LimitRun partial{{ac(0, 125), ac(2000, 125)}, {}, LimitRun::Interrupted};
    CHECK(contains(firmwareLimits(partial), "Partial observation"));

    put(root, "/sys/class/hwmon/hwmon3/name", "zenpower");
    put(root, "/sys/class/hwmon/hwmon3/power1_label", "SVI2_P_Core");
    put(root, "/sys/class/hwmon/hwmon3/power1_input", "30000000");
    CHECK(!zenpowerPackage(root)); // the core rail is not the package
    put(root, "/sys/class/hwmon/hwmon3/power3_label", "RAPL_P_Package");
    put(root, "/sys/class/hwmon/hwmon3/power3_input", "44580000");
    CHECK(zenpowerPackage(root) == 44.58);
    put(root, "/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", "powersave");
    put(root, "/sys/devices/system/cpu/cpufreq/policy1/scaling_governor", "performance");
    put(root, "/sys/bus/platform/drivers/amd_x3d_vcache/AMDI0101:00/amd_x3d_mode", "frequency");
    CHECK(cpuConditions(root).value("governor") == "performance, powersave" && cpuConditions(root).value("x3d") == "frequency");

    const QString guid = QStringLiteral("12345678-90AB-CDEF-1234-567890ABCDEF");
    put(root, QStringLiteral("/sys/bus/wmi/devices/") + guid + QStringLiteral("/notify_id"), "E3");
    const auto inventory = wmiInventory(root);
    CHECK(inventory.value(0xE3) == QStringList{guid});
    const WmiEvent event{QStringLiteral("wmi"), QStringLiteral("PNP0C14:00"), 0xE3};
    WmiWindow quiet, trial;
    quiet.complete = trial.complete = true;
    trial.counts.insert(event, 2);
    trial.firstMs.insert(event, 750);
    trial.before = power;
    trial.after = power;
    trial.after.profile = "performance";
    const auto timeline = wmiReport(inventory, quiet, {trial, trial}, "Fn+Q");
    CHECK(contains(timeline, "Notifications by Window") && contains(timeline, "0.75 s"));
    CHECK(contains(timeline, "balanced → performance"));
    CHECK(contains(wmiReport(inventory, trial, {trial, trial}, "Fn+Q"), "Also seen while idle"));
    CHECK(contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    quiet.counts[event] = 1;
    CHECK(!contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    quiet.counts.clear();
    trial.gaps = 1;
    CHECK(!contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    return 0;
}
