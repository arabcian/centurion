#include "../src/testingmodel.h"

#include <QJsonDocument>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <functional>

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

    CHECK(changeLog(root).active.isEmpty() && changeLog(root).crashedBoot.isEmpty());
    const auto journal = [&](const QByteArray &boot) {
        put(root, "/var/lib/centurion/testing-changes.json", R"({"boot":")" + boot + R"(","changes":[
            {"kind":"nvidia","id":"n","label":"NVreg","original":[""],"applied":["1"]},
            {"kind":"pcie","id":"p","label":"Port","original":[4],"applied":[1]},
            {"kind":"pcie-l1","id":"l","label":"Link","original":{"l1_1_aspm":"1","l1_aspm":"1"},"applied":{"l1_1_aspm":"0","l1_aspm":"1"}}]})");
    };
    journal("test-boot");
    CHECK((changeLog(root).active == QStringList{"Link · l1_1_aspm 1 → 0", "Port · 4 → 1", "NVreg · — → 1"}));
    CHECK(changeLog(root).crashed.isEmpty());
    journal("old-boot");
    put(root, "/var/lib/centurion/exposure.json", R"({"boots":[{"boot":"old-boot","clean":true}]})");
    CHECK((changeLog(root).active == QStringList{"NVreg · — → 1"}) && changeLog(root).crashed.isEmpty());
    CHECK(changeLog(root).nvidia.size() == 1);
    put(root, "/var/lib/centurion/exposure.json", R"({"boots":[{"boot":"old-boot","clean":false},{"boot":"test-boot"}]})");
    CHECK((changeLog(root).crashed == QStringList{"Link · l1_1_aspm 1 → 0", "Port · 4 → 1"}));
    CHECK(changeLog(root).crashedBoot == "old-boot");

    // A restore lists every setting, also when one failed, and an NVIDIA option only as saved.
    const auto back = restoreReport({QJsonObject{{"kind", "pcie"}, {"label", "Port"}, {"original", QJsonArray{4}}, {"applied", QJsonArray{1}}, {"live", QJsonArray{2}}, {"error", "Changed outside"}},
        QJsonObject{{"kind", "pcie-l1"}, {"label", "Link"}, {"original", QJsonObject{{"l1_1_aspm", "1"}, {"l1_aspm", "1"}}}, {"applied", QJsonObject{{"l1_1_aspm", "0"}, {"l1_aspm", "1"}}}, {"live", QJsonValue()}},
        QJsonObject{{"kind", "nvidia"}, {"label", "NVreg"}, {"original", QJsonArray{""}}, {"applied", QJsonArray{"1"}}, {"live", QJsonArray{""}}}}).tables.first().rows;
    CHECK(back.size() == 4 && (back.at(0) == QStringList{"Port", "4", "1", "2", "Changed outside"}));
    CHECK((back.at(1) == QStringList{"Link · l1_1_aspm", "1", "0", "Unknown", "Restored"}) && back.at(2).at(2) == "1");
    CHECK(back.at(3).at(3) == QString::fromUtf8("— (saved)") && back.at(3).last().contains("until the driver is loaded again"));

    const auto link = [](const char *target, const char *aer, const char *identity) {
        return QJsonObject{{"links", QJsonObject{{"0000:01:00.0", QJsonObject{{"identity", identity},
            {"port", "0000:00:01.1"}, {"link", "8 GT/s ×16"}, {"target_speed", target}, {"aer", aer}}}}}};
    };
    AbRun ab{"Port", "Gen 4", "Gen 1", {}, {}, {}, {}};
    const auto block = [&](double watts, int fresh) {
        QList<PowerSample> out;
        for (int i = 0; i < 30; ++i) { out << power; out.last().watts = watts + (i * fresh / 30 - fresh / 2) * 0.1; }
        return out;
    };
    ab.blocks = {block(10.2, 7), block(8, 7), block(8.1, 7), block(10, 7)};
    CHECK(contains(abReport(ab), "B used 2.05 W (20.3%) less than A"));
    // A steady fall over the run is no effect of B.
    ab.blocks = {block(12, 7), block(11, 7), block(10, 7), block(9, 7)};
    CHECK(contains(abReport(ab), "The two pairs disagree: B − A was -1.00 W in the first and +1.00 W in the second."));
    CHECK(contains(abReport(ab), "moved one way through all four steps") && !contains(abReport(ab), "less than A"));
    CHECK(abRecord(ab, {}).value("inconsistent").toBool());
    // Pairs that disagree by less than the noise in their blocks say nothing; pairs that agree keep their result.
    ab.blocks = {block(10, 7), block(10.1, 7), block(10, 7), block(10.1, 7)};
    CHECK(contains(abReport(ab), "No clear difference") && !contains(abReport(ab), "disagree") && !abRecord(ab, {}).value("inconsistent").toBool());
    ab.blocks = {block(10, 7), block(8, 7), block(12, 7), block(10, 7)};
    CHECK(contains(abReport(ab), "pairs disagree") && !contains(abReport(ab), "moved one way"));
    // Matching repeats do not hide the noise inside the blocks.
    ab.blocks = {block(10, 7), block(10.1, 7), block(10.1, 7), block(10, 7)};
    CHECK(contains(abReport(ab), "No clear difference"));
    ab.blocks = {block(10, 7), block(8, 2), block(8, 7), block(10, 7)};
    CHECK(contains(abReport(ab), "too few new readings"));

    const auto disk = [](QJsonArray shortGap, QJsonArray longGap) {
        return QJsonArray{QJsonObject{{"name", "nvme0n1"}, {"short", shortGap}, {"long", longGap}, {"busy", 3}}};
    };
    const QJsonArray fast{80, 82, 84, 90}, similar{81, 83, 85, 200}, late{2000, 2100, 2200, 2300};
    CHECK(contains(abReport(ab), "no NVMe drive is behind this setting"));
    ab.latencyA = disk(fast, fast);
    ab.latencyB = disk(similar, similar);
    CHECK(contains(abReport(ab), "No clear difference in drive latency"));
    ab.latencyB = disk(similar, late);
    CHECK(contains(abReport(ab), "nvme0n1 took 2.02 ms longer to answer with B after a 3 s pause"));
    CHECK(!contains(abReport(ab), "after a 0.1 s pause"));
    std::swap(ab.latencyA, ab.latencyB);
    CHECK(contains(abReport(ab), "nvme0n1 answered 2.02 ms sooner"));
    ab.latencyB = disk(fast, {80, 82});
    CHECK(contains(abReport(ab), "could not be compared completely"));
    ab.latencyB = {};
    CHECK(contains(abReport(ab), "could not be compared completely"));
    CHECK(contains(latencyReport(disk(fast, late)), "2.10 ms / 2.30 ms (only 4 readings)"));
    QJsonArray many;
    while (many.size() < 19) many << 100;
    CHECK(contains(latencyReport(disk(many, many)), "(only 19 readings)"));
    many << 100;
    CHECK(!contains(latencyReport(disk(many, many)), "(only"));
    CHECK(contains(latencyReport(disk(fast, {})), "in use too often"));
    CHECK(contains(latencyReport({}), "No NVMe drive was found"));
    CHECK(contains(latencyReport({QJsonObject{{"name", "nvme1n1"}, {"error", "gone"}}}), "nvme1n1 could not be read"));

    // Every value is read four times; the first value and the first new one can be from before the capture.
    const auto readings = [&](const QList<double> &values) {
        QList<PowerSample> out;
        for (double watts : values) for (int i = 0; i < 4; ++i) { out << power; out.last().watts = watts; }
        return out;
    };
    CHECK((newReadings(readings({40, 30, 12, 13, 12})) == QList<double>{12, 13, 12}));
    CHECK(newReadings(readings({12})).isEmpty() && newReadings({}).isEmpty());

    LinkRun a, b;
    a.power = readings({40, 30, 12, 12.1, 12, 11.9, 12});
    b.power = readings({40, 30, 9, 9.1, 9, 8.9, 9});
    a.start = a.snapshot = link("32 GT/s", "1 / 9 / 0", "identical");
    b.start = b.snapshot = link("8 GT/s", "3 / 5 / 0", "identical");
    const auto links = pcieComparison(a, b);
    CHECK(contains(links, "12.0 W") && contains(links, "9.0 W"));
    CHECK(contains(links, "2 / Unknown / 0")); // reset non-fatal counter is not an increase
    CHECK(!contains(links, "No PCIe setting change"));
    a.captureOrder = 2;
    b.captureOrder = 1;
    CHECK(contains(pcieComparison(a, b), "Unknown / 4 / 0"));
    auto few = b;
    few.power = readings({9, 9.1, 9, 8.9});
    CHECK(contains(pcieComparison(a, few), "New battery readings: A 5 · B 2. Each capture needs 5."));
    CHECK(!contains(pcieComparison(a, few), "W · B"));
    b.power[3].profile = "performance";
    CHECK(contains(pcieComparison(a, b), "Comparable battery draw was unavailable") && !contains(pcieComparison(a, b), "New battery readings"));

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
    using W = Workload;
    const auto list = [](const QString &text, W::Kind kind = W::Kind::Disk, W::Unit unit = W::Unit::Ms) { return workload(text, kind, unit); };
    CHECK((list("0,75\n 0.8 \r\n\nfast\n1.2.3\n-1\nnan\n5")->values == QList<double>{.75, .8, 5}) && list("0,75\nfast\n1.2.3\n-1\nnan\n")->invalid == 4);
    CHECK(list(QString("1\n").repeated(9999)) && !list(QString("1\n").repeated(10000)));
    a.workload = list("0.7\n0.75\n0.8\n0.75\nx");
    b.workload = list("0.9\n0.95\n0.9\n1");
    const auto aspm = pcieComparison(a, b);
    CHECK(contains(aspm, "ASPM L1.1") && contains(aspm, "Disabled") && contains(aspm, "Enabled"));
    CHECK(contains(aspm, "2 / 0 / 0") && contains(aspm, "5 / 1 / 0"));
    CHECK(contains(aspm, "The workload took longer with B") && contains(aspm, "D3cold allowed"));
    const auto &sum = aspm.tables.first();
    CHECK(sum.title == "A/B Summary" && (sum.rows.first() == QStringList{"A", "12.00 W", "0.75 ms", "0.8 ms (only 4 readings)", "Disk read · 4 · not numbers: 1", "2", "Unknown"}));
    CHECK((sum.rows.last() == QStringList{"B", "9.00 W", "0.9 ms", "1 ms (only 4 readings)", "Disk read · 4", "6", "Unknown"}));
    CHECK(contains(aspm, "B used less power, but PCIe errors came with it: A 2 · B 6 new errors"));
    b.workload->kind = W::Kind::Network;
    CHECK(contains(pcieComparison(a, b), "different kinds or units") && !contains(pcieComparison(a, b), "took longer"));
    b.workload = list("0.9\n1", W::Kind::Disk, W::Unit::Ms);
    CHECK(contains(pcieComparison(a, b), "at least four numbers"));
    b.workload.reset();
    CHECK(contains(pcieComparison(a, b), "Enter workload latency for both"));
    // The same cost in the automatic run.
    auto costly = ab;
    costly.blocks = {block(10, 7), block(8, 7), block(8, 7), block(10, 7)};
    costly.a = a;
    costly.b = b;
    CHECK(contains(abReport(costly), "A 2 · B 6 new errors"));
    costly.a = b;
    costly.b = a;
    CHECK(!contains(abReport(costly), "came with it"));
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
    CHECK(contains(evidence, "Time suspended"));
    auto sleepy = b;
    sleepy.start = sleepy.snapshot = withPower("1", "on", "22 / 2 / 0");
    addCounters(sleepy.start, "600", "200", "5");
    addCounters(sleepy.snapshot, "650", "350", "5");
    CHECK(pcieComparison(a, sleepy).tables.first().rows.last().last() == "75%" && pcieComparison(a, sleepy).tables.first().rows.first().last() == "0%");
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
    const auto minutes = [&](const char *boot, const char *firmware, int count) {
        auto out = drive(boot, 10);
        auto controller = out.value("controllers").toArray().first().toObject();
        auto smart = controller.value("smart").toObject();
        smart.insert("warning_temp_minutes", count);
        smart.insert("critical_temp_minutes", 1);
        controller.insert("smart", smart);
        controller.insert("firmware", firmware);
        out.insert("controllers", QJsonArray{controller});
        return out;
    };
    const auto hot = [&](const QJsonObject &before, const QJsonObject &now) { return nvmeThermal(before, now).tables.first().rows.first().value(8); };
    CHECK(hot(minutes("boot", "1", 4), minutes("boot", "1", 7)) == "3 / 0" && hot(minutes("boot", "1", 7), minutes("boot", "1", 4)) == "Unknown / 0");
    CHECK(hot(minutes("boot", "1", 4), minutes("boot", "2", 7)) == "Unknown / Unknown" && hot(minutes("old", "1", 4), minutes("boot", "1", 7)) == "Unknown / Unknown");

    // The sensors by their own label: another drive, a limit of 65261.8 °C and other disks stay out.
    const auto link2 = [&](const QString &target, const QString &path) { QDir().mkpath(QFileInfo(root + path).path()); return QFile::link(root + target, root + path); };
    for (const QString n : {"0", "1"}) {
        const QString hw = "/sys/devices/nvme" + n + "/hwmon" + n;
        put(root, hw + "/name", "nvme");
        put(root, hw + "/temp1_label", "Composite");
        put(root, hw + "/temp1_input", n == "0" ? "46850" : "30850");
        put(root, hw + "/temp1_max", "81850");
        put(root, hw + "/temp2_label", "Sensor 1");
        put(root, hw + "/temp2_input", "67850");
        put(root, hw + "/temp2_max", "65261850");
        put(root, "/sys/devices/nvme" + n + "/power/pm_qos_latency_tolerance_us", "100000");
        CHECK(link2("/sys/devices/nvme" + n, "/sys/class/nvme/nvme" + n) && link2(hw, "/sys/class/hwmon/hwmon" + n) && link2("/sys/devices/nvme" + n, hw + "/device"));
    }
    put(root, "/sys/block/nvme0n1/stat", "  1 0 2000000 5 1 0 1000000 9 0 0 0");
    put(root, "/sys/block/nvme0n1p1/stat", "  1 0 2000000 5 1 0 1000000 9 0 0 0");
    put(root, "/sys/block/nvme1n1/stat", "  1 0 7 5 1 0 7 9 0 0 0");
    const auto sensed = nvmeSample("nvme0", root);
    CHECK((sensed.temps == QMap<QString, double>{{"Composite", 46.85}, {"Sensor 1", 67.85}}) && sensed.readMb == 1024. && sensed.writtenMb == 512.);
    CHECK((nvmeLimits("nvme0", root) == QMap<QString, double>{{"Composite", 81.85}}) && nvmeTolerance("nvme0", root) == "100000");
    CHECK(nvmeSample("nvme9", root).temps.isEmpty() && !nvmeSample("nvme9", root).readMb);

    // Warm-up and cooling: the way back is known within two readings.
    const auto watched = [](const QList<double> &composite, double stepS = 10) {
        NvmeRun run;
        run.name = "nvme0";
        run.limits = {{"Composite", 82}};
        const auto begin = QDateTime::fromSecsSinceEpoch(1800000000);
        for (qsizetype i = 0; i < composite.size(); ++i)
            run.samples << NvmeSample{begin.addMSecs(qint64(i * stepS * 1000)), {{"Composite", composite.at(i)}, {"Sensor 1", 85}}, 1000. * double(i), 0., 0};
        return run;
    };
    const auto curve = [](const NvmeRun &run) { diag::Report out; nvmeCurve(run, out); return out; };
    const auto back2 = [&](const NvmeRun &run) { return curve(run).tables.first().rows.first().last(); };
    const auto cooling = watched({40, 50, 70, 60, 42, 41, 40});
    CHECK((curve(cooling).tables.first().rows.first() == QStringList{"Composite", "40 °C", "70 °C", "20 s", "82 °C", "12 °C", "40 °C", "After 10 s to 20 s"}));
    CHECK((curve(cooling).tables.first().rows.last() == QStringList{"Sensor 1", "85 °C", "85 °C", "0 s", "Not reported", "Unknown", "85 °C", "It rose by less than 3 °C"}));
    CHECK(curve(cooling).findings.size() == 1 && nvmeCooled(cooling)); // Sensor 1 is not judged by the limit of Composite
    CHECK(back2(watched({40, 50, 70, 60, 42, 50, 60})) == "Not yet back" && !nvmeCooled(watched({40, 50, 70, 60, 42})));
    CHECK(contains(curve(watched({40, 83, 70})), "nvme0, Composite: 83 °C reached the sensor's limit of 82 °C"));
    auto lost = watched({40, 50, 70, 60, 55, 41, 40, 40});
    lost.samples[4].temps.clear();
    CHECK(back2(lost) == "After 10 s to 30 s");                    // 41 follows the missing reading: known only within the gap
    lost = watched({40, 50, 70, 60, 55, 54});
    for (int i = 4; i < 6; ++i) lost.samples[i].suspendNs = 60000000000;
    CHECK(back2(lost) == "Unknown, readings are missing" && nvmeGap(lost, 4) && !nvmeGap(lost, 5));

    // HCTM and APST over the watched runs.
    const auto settled = [&](int t1, const QString &apst, double gb, int events = 0) {
        auto run = watched({40, 70});
        run.samples.last().readMb = gb * 1000;
        const auto reply = [&](int count) {
            auto out = drive("boot", count);
            auto controller = out.value("controllers").toArray().first().toObject();
            auto thermal = controller.value("thermal").toObject();
            thermal.insert("tmt1_k", t1);
            controller.insert("thermal", thermal);
            out.insert("controllers", QJsonArray{controller});
            return out;
        };
        run.before = reply(10);
        run.after = reply(10 + events);
        run.apstBefore = run.apstAfter = apst;
        return run;
    };
    const auto settings = [](const QList<NvmeRun> &runs) { diag::Report out; nvmeSettings(runs, out); return out; };
    CHECK(settings({cooling}).tables.isEmpty() && settings({cooling}).findings.isEmpty());
    const auto both = settings({settled(343, "100000", 100, 2), settled(338, "100000", 105)});
    CHECK(contains(both, "Runs 1 and 2: only HCTM changed") && !contains(both, "different amounts"));
    CHECK((both.tables.first().rows.first().mid(2, 5) == QStringList{"70 °C / Off", "100000 µs", "100.0 GB", "70 °C", "2 / 0"}) && both.tables.first().rows.first().last() == "Not measured");
    CHECK(contains(settings({settled(343, "100000", 100), settled(338, "0", 100)}), "HCTM and APST both changed. This is an observation only"));
    CHECK(contains(settings({settled(343, "100000", 100), settled(343, "0", 50)}), "only the APST latency tolerance changed") && contains(settings({settled(343, "100000", 100), settled(343, "0", 50)}), "different amounts of data"));
    CHECK(contains(settings({settled(343, "0", 100), settled(343, "0", 100)}), "no setting changed"));
    QList<NvmeRun> timed{settled(343, "100000", 100), settled(338, "100000", 100)};
    for (auto &run : timed) run.after.insert("boot", "test-boot");
    const QJsonArray disks{QJsonObject{{"name", "nvme1n1"}, {"long", late}}, QJsonObject{{"name", "nvme0n1"}, {"long", fast}, {"hctm_k", QJsonArray{338, 0}}}};
    attachLatency(timed, disks, root);
    CHECK(timed.first().latency.isEmpty() && timed.last().latency.value("name") == "nvme0n1");
    CHECK(settings(timed).tables.first().rows.last().last() == "82 µs / 90 µs (only 4 readings)");
    // Runs survive a restart: the same table and the same comparison, without the curve.
    const auto kept = savedNvmeRuns(QJsonDocument::fromJson(QJsonDocument(saveNvmeRuns(timed)).toJson()).object());
    CHECK(kept.size() == 2 && kept.first().samples.size() == 2 && settings(kept).tables.first().rows == settings(timed).tables.first().rows);
    CHECK(settings(kept).findings.size() == settings(timed).findings.size() && settings(kept).findings.last().title == settings(timed).findings.last().title);
    CHECK(savedNvmeRuns({}).isEmpty() && savedNvmeRuns({{"runs", QJsonArray{1, QJsonObject{{"name", "nvme0"}}}}}).isEmpty());
    timed.last().latency = {};
    // Other thresholds, or none read, during the measurement: the latency belongs to no run.
    for (const auto &hctm : {QJsonValue(QJsonArray{343, 0}), QJsonValue()}) {
        attachLatency(timed, {QJsonObject{{"name", "nvme0n1"}, {"long", fast}, {"hctm_k", hctm}}}, root);
        CHECK(timed.last().latency.isEmpty());
    }
    timed.last().apstAfter = "0"; // APST has changed since
    attachLatency(timed, disks, root);
    CHECK(timed.last().latency.isEmpty());
    auto moved = settled(343, "0", 100);
    moved.apstAfter = "100000";
    CHECK(contains(settings({moved}), "Run 1 cannot show the effect") && contains(settings({moved, settled(343, "0", 100)}), "are not compared"));
    auto reset = settled(343, "0", 100, -3);                       // the counter went back
    CHECK(settings({reset}).tables.first().rows.first().at(6) == "Unknown / 0");
    auto otherBoot = settled(338, "0", 100);
    otherBoot.before.insert("boot", "two");
    otherBoot.after.insert("boot", "two");
    CHECK(contains(settings({settled(343, "0", 100), otherBoot}), "are not compared"));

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
    CHECK(trialReport.tables.at(1).rows.at(1).value(4) == "50 %" && trialReport.tables.at(1).rows.at(0).value(4) == "—");
    CHECK(trialReport.tables.at(1).rows.at(1).value(1) == "s2idle" && trialReport.tables.at(1).rows.at(1).value(2) == "Unknown"); // an old log line
    CHECK(contains(trialReport, "Not answered") && contains(trialReport, "S0ixThreshold=256") && contains(trialReport, "S0ixThreshold=not applicable"));
    // No hardware counter and no saved event log are unknown, not zero and not "no events".
    SleepEvidence bare{{slept(t0 + 60, "s2idle")}, {}, {}, bootA, {}, false, {}};
    trialReport = sleepReport(sleepResolve({mark(t0)}, bare));
    CHECK(trialReport.tables.at(1).rows.first().value(4) == "Unknown" && trialReport.tables.at(1).rows.first().value(7) == "Unknown");
    CHECK(trialReport.tables.at(2).rows.first().value(8) == "Unknown" && trialReport.tables.at(2).rows.first().value(9) == "Unknown");
    // Selected and entered are two columns, and the entered one decides the group.
    auto other = slept(t0 + 60, "s2idle", "300000000");
    other.insert("entered", "deep");
    trialReport = sleepReport(sleepResolve({mark(t0)}, SleepEvidence{{other}, {}, {}, bootA, {}, true, {}}));
    CHECK((trialReport.tables.at(1).rows.first().mid(1, 2) == QStringList{"s2idle", "S3 (deep)"}) && trialReport.tables.at(1).rows.first().value(4) == "—");
    CHECK(trialReport.tables.at(2).rows.first().first() == "S3 (deep)" && contains(trialReport, "S0ixThreshold=not applicable"));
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

    // ── GPU errors per hour of GPU active time, before and after a driver option ──
    {
    const auto reading = [](const QString &boot, qint64 t, const QString &recovery, QJsonValue hours, int cor, const QJsonValue &events = QJsonArray{}) {
        QJsonObject o{{"t", t}, {"boot", boot}, {"boot_t", 1000}, {"driver", "620"}, {"kernel", "7.4"}, {"recovery", recovery}, {"logs", "2"}, {"cor", cor}, {"unc", 0}};
        if (hours.isDouble()) o.insert("active_ms", hours.toDouble() * 3.6e6);
        if (events.isArray()) o.insert("events", events);
        return o;
    };
    const auto table = [](const QJsonArray &periods) {
        diag::Report r;
        errorRates(periods, r);
        return r.tables.isEmpty() ? diag::Table{} : r.tables.first();
    };
    // Two readings of one boot are one period from its start; a burst of lines is one event.
    auto periods = errorPeriods(errorPeriods({}, reading("a", 2000, "0", 0.5, 1)), reading("a", 9000, "0", 2, 4, QJsonArray{3000, 3001, 3200, 8000}));
    CHECK(periods.size() == 1 && periods.first().toObject().value("from") == 1000);
    auto line = table(periods).rows.first();
    CHECK(line.at(4) == "1" && line.at(6) == "4 (2 per hour)" && line.at(8) == "2 (1 per hour)" && line.at(9) == "4");
    // The log rotated: the count stays.
    CHECK(table(errorPeriods(periods, reading("a", 9500, "0", 2, 4))).rows.first().at(8) == "2 (1 per hour)");
    // Ten minutes with one error next to two hours with four: the rate shows it, and the option separates them.
    periods = errorPeriods(periods, reading("b", 2000, "1", 1 / 6.0, 1));
    CHECK(table(periods).rows.size() == 2 && table(periods).rows.last().at(6) == "1 (6 per hour)");
    // The driver was loaded again with another value: what came before belongs to the old one.
    periods = errorPeriods(periods, reading("b", 5000, "0", 1, 5));
    periods = errorPeriods(periods, reading("b", 6000, "0", 2, 6, QJsonArray{4000, 5500}));
    CHECK(periods.size() == 3 && periods.last().toObject().value("events") == 1);
    CHECK(table(periods).rows.first().at(4) == "2" && table(periods).rows.first().at(6) == "5 (1.7 per hour)");
    // Counters that start over do, and unknown time or an unread log gives no rate and no zero.
    CHECK(errorPeriods(periods, reading("b", 7000, "0", 2.5, 0)).size() == 4);
    line = table(errorPeriods({}, reading("c", 2000, "0", {}, 3, {}))).rows.first();
    CHECK(line.at(5) == "Unknown" && line.at(6) == "3" && line.at(8) == "Unknown" && line.at(9) == "Unknown");
    CHECK(errorPeriods({}, reading({}, 2000, "0", 1, 1)).isEmpty() && table({}).rows.isEmpty());
    }

    // Limits every 5 s; PL1 changes at 20 s.
    const QDateTime begin(QDate(2026, 12, 21), QTime(12, 0));
    const auto watch = [&](const QList<double> &values, const std::function<void(LimitLog &, int, LimitSample &)> &during = {}) {
        LimitLog log;
        for (int i = 0; i < values.size(); ++i) {
            LimitSample sample{power, {{"PL1 (W)", values.at(i)}}, {}};
            if (during) during(log, i, sample);
            log.add(sample, begin.addSecs(5 * i));
        }
        return log;
    };
    const QList<double> step{60, 60, 60, 60, 75, 75, 75, 75};
    auto drift = watch(step).report();
    CHECK(contains(drift, "1 of 1 limit changes had no visible trigger") && drift.tables.first().rows.size() == 1);
    CHECK((drift.tables.first().rows.first() == QStringList{"12:00:20", "PL1 (W)", "60", "75", "balanced", "battery", "at least 15 s", "Nothing seen"}));
    // How long a value stayed is known within the readings around it; a sleep, a gap or an unread value ends the count.
    const auto held = [](const LimitLog &log, int i = 0) { return log.report().tables.first().rows.at(i).at(6); };
    CHECK(held(watch({60, 60, 75, 75, 75, 60, 60, 60})) == QString::fromUtf8("10 – 20 s · then back to 60") && held(watch({60, 60, 75, 75, 75, 60, 60, 60}), 1) == "at least 10 s");
    CHECK(held(watch({60, 60, 75, 75, 90, 90})) == QString::fromUtf8("5 – 15 s"));
    CHECK(held(watch({60, 60, 75, 75, 60, 75, 75})) == "at least 20 s"); // one other reading ended nothing
    CHECK(held(watch({60, 60, 75, 75, 75, 75, 60, 60}, [](LimitLog &, int i, LimitSample &s) { if (i == 4) s.limits.clear(); })) == QString::fromUtf8("at least 5 s · readings interrupted"));
    CHECK(held(watch({60, 60, 75, 75, 75, 75}, [](LimitLog &, int i, LimitSample &s) { s.suspendNs = i < 5 ? 0 : 60000000000; })) == QString::fromUtf8("at least 10 s · readings interrupted"));
    CHECK(contains(drift, "60 / 75") && contains(drift, "8 / 8"));
    // One reading that does not last, and noise under 1 W, are no changes.
    CHECK(contains(watch({60, 60, 75, 60, 60, 60.6, 60, 60}).report(), "No persistent limit change observed"));
    CHECK(contains(watch({60, 60}).report(), "Not enough readable samples"));
    CHECK(watch({60, 60, 75, 75, 60, 60, 90, 90}).changes() == 3);
    // Two readings confirm a change only when nothing was missed between them: no sleep, gap or unread value.
    const auto interrupted = [&](const QList<double> &values, int lateS, qint64 sleptNs, int unread = -1) {
        LimitLog log;
        for (int i = 0; i < values.size(); ++i) {
            LimitSample sample{power, {{"PL1 (W)", values.at(i)}}, {}};
            if (i == unread) sample.limits.clear();
            sample.suspendNs = i < 3 ? 0 : sleptNs;
            log.add(sample, begin.addSecs(5 * i + (i < 3 ? 0 : lateS)));
        }
        return log;
    };
    CHECK(interrupted({60, 60, 75, 75}, 0, 0).changes() == 1);
    for (const auto &[lateS, sleptNs] : {std::pair{3600, 3600000000000LL}, {3, 3000000000LL}, {20, 0LL}}) {
        CHECK(interrupted({60, 60, 75, 75}, lateS, sleptNs).changes() == 0);
        CHECK(interrupted({60, 60, 75, 75, 75}, lateS, sleptNs).changes() == 1);
        CHECK(!contains(interrupted({60, 60, 75, 60, 60}, lateS, sleptNs).report(), "1 brief changes")); // nobody saw how long it lasted
    }
    CHECK(interrupted({60, 60, 75, 75, 75}, 0, 0, 3).changes() == 0);
    // The adapter was plugged in; the other event is too far away.
    drift = watch(step, [&](LimitLog &log, int i, LimitSample &sample) {
        if (i == 1) log.event(begin.addSecs(5), "far");
        if (i >= 4) sample.power.supply = "AC";
        if (i == 4) { log.event(begin.addSecs(17), "ACPI ac_adapter"); log.event(begin.addSecs(18), "ACPI ac_adapter"); }
    }).report();
    CHECK(contains(drift, "Each of the 1 limit changes has an event near it"));
    CHECK(drift.tables.first().rows.first().last() == "ACPI ac_adapter; Power source battery → AC");
    CHECK(drift.tables.at(2).rows.size() == 2 && drift.tables.at(2).rows.last().first() == "12:00:20");
    // A profile that could not be read once did not change.
    CHECK(!contains(watch(step, [](LimitLog &, int i, LimitSample &sample) { if (i == 4) sample.power.profile.clear(); }).report(), "Profile balanced"));

    // The power chart: one point per sample, nothing where a value was not read, a break after a sleep.
    const auto points = watch(step, [&](LimitLog &log, int i, LimitSample &s) {
        if (i == 2) log.setLoad(begin.addSecs(9), Load::Cpu);
        s.measured.insert(MeasuredCpuPower, 20 + i);
        s.suspendNs = i < 6 ? 0 : 60000000000;
        s.limits.insert("lenovo-wmi-other-0/gpu_nv_ctgp (W)", 115);
        if (i > 3) s.limits.insert(DriverLimit + "0000:01:00.0 (W)", 150);
    }).power();
    CHECK(points.at(3).ctgp == 115. && !points.at(3).driver && points.at(4).driver == 150.);
    CHECK(points.size() == 8 && points.at(3).cpu == 23. && !points.at(3).gpu && points.at(1).load == Load::None && points.at(2).load == Load::Cpu);
    CHECK(!points.first().gap && !points.at(5).gap && points.at(6).gap && !points.at(7).gap);

    // The firmware limit stays; brief readings, the driver's limit, scenes and measurements are told apart.
    drift = watch({60, 60, 75, 60, 60, 60}).report();
    CHECK(contains(drift, "1 brief changes") && contains(drift, "Brief Changes"));
    const QString driver = DriverLimit + "0000:01:00.0 (W)";
    const auto gpu = [&](const QList<double> &limit, const QList<double> &draw) {
        return watch(QList<double>(draw.size(), 60), [&](LimitLog &, int i, LimitSample &sample) {
            if (!limit.isEmpty()) sample.limits.insert(driver, limit.at(i));
            sample.measured.insert(MeasuredGpuPower, draw.at(i));
        }).report();
    };
    drift = gpu({125, 125, 150, 150}, {24, 116, 138, 144});
    CHECK(contains(drift, "changed 1 times, between 125 W and 150 W") && contains(drift, "stayed the same"));
    CHECK(!contains(drift, "no visible trigger") && drift.tables.first().levels.first() == diag::Level::Info);
    drift = gpu({149.6, 150.4, 150.9, 150.2}, {24, 60, 116, 116}); // Dynamic Boost's small swings
    CHECK(contains(drift, "GPU power rose from 24 W to 116 W") && contains(drift, "Only consumption changed"));
    CHECK(contains(gpu({}, {24, 60, 116}), "did not report its limit"));
    drift = watch(step, [](LimitLog &, int i, LimitSample &sample) {
        sample.conditions = {{"scene", i < 4 ? "" : "Game"}, {"epp", i == 2 ? "" : "power"}};
        sample.measured.insert(MeasuredCpuPower, i < 4 ? 20 : 50);
    }).report();
    CHECK(drift.tables.first().rows.first().last() == "Scene None → “Game”");
    CHECK(drift.tables.at(2).rows.size() == 2 && drift.tables.at(2).rows.last().at(3) == "“Game”" && drift.tables.at(2).rows.last().at(5) == "50");

    // The timeline lists what happened when no limit changed too, with the readings of that moment.
    const auto table = [](const diag::Report &r, const char *title) {
        for (const auto &t : r.tables) if (t.title == QLatin1String(title)) return t;
        return diag::Table{};
    };
    auto uneventful = watch({60, 60, 60, 60}, [&](LimitLog &log, int i, LimitSample &s) {
        if (i == 1) log.event(begin.addSecs(3), "ACPI Fn+Q");
        s.conditions = {{"scene", i < 2 ? "Quiet" : "Game"}, {"scene_state", i < 3 ? "partial" : "complete"}, {"x3d", i < 2 ? "frequency" : "cache"}, {"battery_status", i < 2 ? "Full" : "Not charging"}};
        s.limits.insert("lenovo-wmi-other-0/gpu_nv_ctgp (W)", 125);
        s.measured.insert(MeasuredGpuPower, 24 + i);
        s.adapterOnline = true;
        s.batteryPct = i < 3 ? 80 : 79;
    });
    CHECK(table(uneventful.report(), "Timeline").rows.last().at(1) != "Stopped");
    uneventful.ended = "Stopped";
    drift = uneventful.report();
    const auto line = table(drift, "Timeline").rows;
    CHECK(contains(drift, "No persistent limit change observed") && line.size() == 7);
    CHECK((line.at(0).mid(0, 2) == QStringList{"12:00:00", "Observation started"}) && (line.at(1) == QStringList{"12:00:03", "ACPI Fn+Q", QString::fromUtf8("cTGP 125 W · GPU power (W) 25 · battery 80%")}));
    CHECK((line.at(2).mid(0, 2) == QStringList{QString::fromUtf8("12:00:05 – 12:00:10"), QString::fromUtf8("Scene “Quiet” → “Game”")}));
    CHECK(line.at(3).at(1) == QString::fromUtf8("X3D mode frequency → cache") && (line.at(5).mid(0, 2) == QStringList{QString::fromUtf8("12:00:10 – 12:00:15"), "Battery loss on the adapter first seen"}) && line.last().at(1) == "Stopped");
    CHECK(!line.at(4).at(1).contains("Battery status") && table(drift, "Conditions").rows.contains(QStringList{"Battery status", "Full", "Not charging"}));
    CHECK(table(drift, "Conditions").rows.contains(QStringList{"Scene result", "Partly applied", "Applied"}));
    diag::redactPrivateFields(drift);
    CHECK(!contains(drift, "Quiet") && !contains(drift, "Game”"));
    CHECK((table(watch(step).report(), "Timeline").rows.at(1).mid(0, 2) == QStringList{QString::fromUtf8("12:00:15 – 12:00:20"), QString::fromUtf8("PL1 (W) 60 → 75")}));
    // A changed CPU limit does not hide that only the GPU's consumption rose; a changed GPU limit does.
    for (const auto &[limit, only] : {std::pair{"lenovo-wmi-other-0/ppt_pl1_spl (W)", true}, {"lenovo-wmi-other-0/gpu_nv_ctgp (W)", false}})
        CHECK(contains(watch({60, 60, 60, 60}, [&](LimitLog &, int i, LimitSample &s) {
            s.limits = {{limit, i < 2 ? 60 : 75}};
            s.measured.insert(MeasuredGpuPower, 24 + 30 * i);
        }).report(), "without a lasting change of a GPU limit") == only);

    // A shared copy numbers the scenes; a scene named like a profile takes nothing else with it.
    drift = watch({60, 60, 75, 75, 75, 60, 60, 60}, [](LimitLog &, int i, LimitSample &sample) {
        sample.conditions = {{"scene", i < 2 ? "" : i < 5 ? "balanced" : "Scene 1"}};
    }).report();
    CHECK(contains(drift, "“balanced” → “Scene 1”"));
    diag::redactPrivateFields(drift);
    CHECK(!contains(drift, "“") && contains(drift, "Scene None → #1") && contains(drift, "Scene #1 → #2"));
    CHECK(drift.tables.at(2).rows.last().at(1) == "balanced" && drift.tables.at(2).rows.last().at(3) == "#2");

    // Loads the user marked: less CPU power next to the GPU is no changed setting, and lower demand is named.
    const auto loads = [&](double load, double cross = 70) {
        return watch(QList<double>(9, 60), [&](LimitLog &log, int i, LimitSample &sample) {
            if (i == 3) log.setLoad(begin.addSecs(5 * i - 1), Load::Cpu);
            if (i == 6) log.setLoad(begin.addSecs(5 * i - 1), Load::Combined);
            sample.limits = {{"x/ppt_pl1_spl (W)", 120}, {"x/ppt_cpu_cl (W)", i < 7 ? 70 : cross}};
            sample.measured = {{MeasuredCpuPower, i < 3 ? 20 : i < 6 ? 118 : 69}, {MeasuredCpuLoad, i < 6 ? 95 : load}};
            if (i > 6) sample.gpuHeld = "power";
        }).report();
    };
    drift = loads(95);
    CHECK(contains(drift, "used 49 W less with the GPU under load (118 W → 69 W)") && contains(drift, "120 W for the CPU alone and 70 W"));
    CHECK(contains(drift, "No limit setting was seen to change") && !contains(drift, "lower demand") && drift.count(diag::Level::Review) == 0);
    CHECK(drift.tables.at(1).title == "Marked Loads" && drift.tables.at(1).rows.size() == 3 && drift.tables.at(1).rows.last().last() == "power (2)");
    CHECK(contains(loads(40), "fell from 95% to 40%") && contains(loads(95, 60), "A limit changed after the CPU load began"));
    CHECK(!contains(watch(step).report(), "Marked Loads"));

    // Fan response: idle until 20 s, loaded from 24 s to 59 s; fan 4 stays out of the merge of 1 and 2.
    const auto fans = [&](const std::function<void(int, LimitSample &)> &edit = {}, int count = 20) {
        return watch(QList<double>(count, 60), [&](LimitLog &log, int i, LimitSample &sample) {
            if (i == 5) log.setLoad(begin.addSecs(24), Load::Combined);
            if (i == 12) log.setLoad(begin.addSecs(59), Load::None);
            const bool loaded = i >= 7 && i < 15;
            sample.fans = {{1, {loaded ? 4000. : i % 2 ? 2200. : 2100., "a"}}, {2, {i == 6 ? 4000. : 2100., "a"}}, {4, {loaded ? 3000. : 0., "b"}}};
            if (edit) edit(i, sample);
        }).report();
    };
    const auto response = [](const diag::Report &report) {
        for (const auto &t : report.tables) if (t.title == "Fan Response") return t.rows;
        return QList<QStringList>();
    };
    auto fanRows = response(fans());
    CHECK(fanRows.size() == 3);
    CHECK((fanRows.at(0) == QStringList{"12:00:24 · CPU and GPU load", "Fan 1", "2100 – 2200", "4000", "6 – 11 s", "11 – 16 s"}));
    CHECK(fanRows.at(1).at(4) == "No lasting rise" && fanRows.at(1).at(5) == QString::fromUtf8("—")); // one reading is no rise
    CHECK(fanRows.at(2).at(1) == "Fan 4" && fanRows.at(2).at(2) == "0" && fanRows.at(2).at(4) == "6 – 11 s");
    CHECK(response(fans({}, 14)).first().last() == "Not seen in this observation");
    CHECK(response(fans([](int i, LimitSample &s) { if (i >= 6) s.fans[1].source = "c"; })).first().at(4) == "Reading source changed");
    CHECK(response(fans([](int i, LimitSample &s) { if (i == 9) s.fans.remove(1); })).first().last() == "Readings missing");
    CHECK(response(fans([](int i, LimitSample &s) { if (i < 3) s.fans.clear(); })).first().at(2) == "Too few readings");
    CHECK(response(watch(step, [](LimitLog &, int, LimitSample &s) { s.fans = {{1, {2000, "a"}}}; }).report()).isEmpty());

    // Memory modules: an old alarm, a new one, and a jc42 without limits; other chips and absurd limits are left out.
    {
    const auto chip = [&](const QString &n, const QByteArray &name, const QMap<QString, QByteArray> &files) {
        const QString path = "/dimm/sys/class/hwmon/hwmon" + n;
        put(root, path + "/name", name + "\n");
        put(root, "/dimm/i2c/0-005" + n + "/x", "");
        QFile::link(root + "/dimm/i2c/0-005" + n, root + path + "/device");
        for (auto it = files.cbegin(); it != files.cend(); ++it) put(root, path + "/temp1_" + it.key(), *it);
    };
    chip("0", "spd5118", {{"input", "48250"}, {"max", "55000"}, {"crit", "85000"}, {"max_alarm", "1"}, {"crit_alarm", "0"}});
    chip("1", "jc42", {{"input", "45250"}, {"max", "655350"}});
    chip("2", "nvme", {{"input", "45250"}});
    const auto modules = dimmReadings(true, root + "/dimm");
    CHECK(modules.keys() == QStringList({"0-0050", "0-0051"}) && modules["0-0050"].max == 55 && modules["0-0050"].maxAlarm == true);
    CHECK(modules["0-0051"].celsius == 45.25 && !modules["0-0051"].max && !modules["0-0051"].maxAlarm);
    CHECK(!dimmReadings(false, root + "/dimm")["0-0050"].maxAlarm);
    const auto memory = [&](const std::function<void(int, DimmReading &)> &edit = {}) {
        return watch(QList<double>(6, 60), [&](LimitLog &log, int i, LimitSample &sample) {
            if (i == 3) log.setLoad(begin.addSecs(14), Load::Cpu);
            sample.dimms = modules;
            if (i) sample.dimms["0-0050"].maxAlarm = false; // the driver cleared it with the first reading
            if (edit) edit(i, sample.dimms["0-0050"]);
        }).report();
    };
    const auto module = [](const diag::Report &report) { return report.tables.last().rows.first(); };
    drift = memory();
    CHECK(drift.tables.last().title == "Memory Module Temperatures" && drift.tables.last().rows.size() == 2 && drift.count(diag::Level::Review) == 0);
    CHECK((module(drift) == QStringList{"0-0050", "48.25", "No load 48.25 · CPU load 48.25", "55.00 / 85.00", "At the start", "None",
                                        "Alarm at the start, readings below the limit"}));
    CHECK(drift.tables.last().rows.last().at(4) == "Not reported" && drift.tables.last().rows.last().last() == "No limit reported");
    drift = memory([](int i, DimmReading &r) { if (i == 4) { r.celsius = 56; r.maxAlarm = true; } });
    CHECK(module(drift).at(4) == "At the start · Appeared at 12:00:20" && module(drift).last() == "Reached its limit" && contains(drift, "raised an alarm: 0-0050"));
    CHECK(module(memory([](int i, DimmReading &r) { r.critAlarm = i == 5; })).at(5) == "Appeared at 12:00:25");
    }

    // The GPU's link: slow when idle is normal, only a busy GPU is judged, and old errors are not new ones.
    const auto pcie = [&](double busySpeed, double load = 95, int target = 0, const std::function<void(int, LimitSample::Link &)> &edit = {}) {
        auto log = watch(QList<double>(8, 60), [&](LimitLog &log, int i, LimitSample &sample) {
            if (i == 3) log.setLoad(begin.addSecs(14), Load::Combined);
            sample.link = LimitSample::Link{"0000:00:01.1", {"0000:01:00.0", "0000:01:00.1"}, i < 3 ? 2.5 : busySpeed, 32, 16, 16, 7, 0};
            sample.measured.insert(MeasuredGpuLoad, i < 3 ? 0 : load);
            if (edit) edit(i, *sample.link);
        });
        if (target) log.last.reply = {{"pcie_targets", QJsonObject{{"0000:00:01.1", QJsonObject{{"code", target}}}}}};
        return log.report();
    };
    drift = pcie(32, 95, 5);
    CHECK(contains(drift, "reached 32 GT/s ×16 under load") && contains(drift, "target is 32 GT/s") && drift.count(diag::Level::Review) == 0);
    CHECK(drift.tables.last().title == "GPU Link" && drift.tables.last().rows.size() == 2 && contains(drift, "shared by 0000:01:00.0, 0000:01:00.1"));
    CHECK(drift.tables.last().rows.last().mid(1) == QStringList({"CPU and GPU load", "32", "×16", "32 (5)", "0", "0"}));
    CHECK(contains(pcie(8), "stayed at 8 GT/s ×16 under load; 32 GT/s ×16 was expected") && contains(pcie(8), "target speed was not read"));
    CHECK(contains(pcie(8, 95, 3), "keeps it below the 32 GT/s") && pcie(8, 95, 3).count(diag::Level::Review) == 0);
    CHECK(contains(pcie(2.5, 20), "could not be judged") && pcie(2.5, 20).count(diag::Level::Review) == 0);
    CHECK(contains(pcie(32, 95, 0, [](int, LimitSample::Link &l) { l.speed = 0; }), "could not be judged"));
    CHECK(contains(pcie(32, 95, 0, [](int i, LimitSample::Link &l) { l.cor = i < 5 ? 7 : 9; }), "new errors: 2 corrected, 0 uncorrected"));
    CHECK(contains(pcie(32, 95, 0, [](int i, LimitSample::Link &l) { if (i >= 3) l.width = 8; }), "stayed at 32 GT/s ×8"));
    CHECK(contains(fans(), "PCIe link was not read") && !contains(watch(step).report(), "PCIe link"));

    // Battery loss while the adapter stays connected, whatever the status text says.
    struct Charge { int pct; double wh = -1; bool online = true; qint64 suspendNs = 0; };
    const auto battery = [&](const QList<Charge> &charges) {
        return watch(QList<double>(charges.size(), 60), [&](LimitLog &, int i, LimitSample &sample) {
            sample.batteryPct = charges.at(i).pct;
            sample.batteryWh = charges.at(i).wh;
            sample.adapterOnline = charges.at(i).online;
            sample.suspendNs = charges.at(i).suspendNs;
            sample.conditions = {{"battery_status", "Not charging"}, {"charge_type", "Long_Life"}};
        }).report();
    };
    drift = battery({{80}, {79}, {78}});
    CHECK(contains(drift, "lost 2 percentage points while the adapter") && contains(drift, "Long_Life"));
    CHECK(contains(battery({{76, 75.93}, {76, 75.88}, {76, 75.83}}), "lost 0.10 Wh while"));
    CHECK(!contains(battery({{80}, {79, -1, false}, {78}}), "The battery lost")); // lost while unplugged
    CHECK(!contains(battery({{80}, {78, -1, true, 60000000000}, {78, -1, true, 60000000000}}), "The battery lost")); // lost while asleep
    drift = battery({{80}, {79}, {80}, {80}});
    CHECK(contains(drift, "lost 1 percentage points") && contains(drift, "Battery charging"));
    CHECK(contains(battery({{80}, {80}, {80}}), "No battery loss was observed"));
    CHECK(!contains(watch(step).report(), "battery loss was observed")); // no reading is not "no loss"

    // Sources: a mismatch shows both values, and a missing range is not a range of zero.
    const auto source = [&](int sysfs, int wmae) {
        return LimitLog::Sources{begin, {{"limits", QJsonArray{QJsonObject{{"id", "lenovo-wmi-other-0/gpu_nv_ctgp"}, {"sysfs", sysfs}, {"wmae", wmae}, {"default", 80}},
            QJsonObject{{"id", "lenovo-wmi-other-0/gpu_nv_ac_offset"}, {"sysfs", 100}, {"min", 10}, {"max", 130}, {"step", 1}}}}}, {}};
    };
    auto compared = watch(step);
    compared.first = source(99, 125);
    drift = compared.report();
    CHECK(contains(drift, "The two sources differ") && contains(drift, "99 W") && contains(drift, "125 W") && !contains(drift, "99 W → "));
    CHECK(contains(drift, "Not reported") && contains(drift, "10 W – 130 W") && !contains(drift, "0 W – 0 W"));
    compared.first = compared.last = source(99, 99);
    CHECK(!contains(compared.report(), "The two sources differ"));
    compared.last = {begin, {}, "helper failed"};
    CHECK(contains(compared.report(), "could not be compared") && contains(compared.report(), "helper failed"));
    CHECK(!contains(watch(step).report(), "Limit Sources"));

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

    // A saved observation: another computer, profile or power source is named, and so is one that cannot be read.
    put(root, "/sys/class/dmi/id/product_version", "Legion Pro 7 16AFR10H");
    put(root, "/sys/class/dmi/id/product_serial", "SECRET");
    put(root, "/sys/bus/pci/devices/0000:01:00.0/class", "0x030000");
    put(root, "/sys/bus/pci/devices/0000:01:00.0/vendor", "0x10de");
    put(root, "/sys/bus/pci/devices/0000:01:00.0/device", "0x2c59");
    const auto computer = testingDevice(root);
    CHECK(computer.contains("Legion Pro 7 16AFR10H · 0x10de:0x2c59") && !computer.contains("SECRET"));
    const QJsonObject recipe{{"minutes", 15}, {"gpu", true}, {"profile", "balanced"}, {"supply", "battery"}, {"device", computer}};
    CHECK(recipeMismatches(recipe, power, computer).isEmpty());
    auto otherPower = power;
    otherPower.profile = "performance";
    otherPower.supply.clear();
    CHECK((recipeMismatches(recipe, otherPower, "other") == QStringList{"Computer: " + computer + " then, other now", "Profile: balanced then, performance now", "Power source: battery then, Unknown now"}));
    CHECK(recipeMismatches({}, power, computer).size() == 3);

    // Sleep cycles.
    const auto sleeps = [&](QJsonArray runs, const QJsonObject &more = {}) {
        QJsonObject run{{"cycles", 3}, {"mode", "s2idle"}, {"ok", true}, {"stopped", "done"}};
        for (qsizetype i = 0; i < runs.size(); ++i) { auto o = runs.at(i).toObject(); o.insert("cycle", i + 1); runs[i] = o; }
        run.insert("runs", runs);
        for (auto it = more.begin(); it != more.end(); ++it) run.insert(it.key(), it.value());
        return sleepReport(run);
    };
    const QJsonObject good{{"ok", true}, {"asleep_ms", 40000}, {"hw_sleep_ms", 38000}, {"wake", "alarm"}, {"irq", "8 rtc0"}, {"suspend_ms", 900.5},
                           {"resume_ms", 1480}, {"missing", QJsonArray{}}, {"settings", QJsonArray{}}, {"events", QJsonArray{}}};
    const auto with = [&](const QJsonObject &change) { auto o = good; for (auto it = change.begin(); it != change.end(); ++it) o.insert(it.key(), it.value()); return o; };
    auto night = sleeps({good, good, good});
    CHECK(night.findings.size() == 1 && night.findings.first().level == diag::Level::Ok && contains(night, "came back after 3 sleeps"));
    CHECK((night.tables.first().rows.first() == QStringList{"1", "40.0 s", "95%", "0.9 s", "1.5 s", "The alarm", "Everything came back"}));
    night = sleeps({good, with({{"missing", QJsonArray{"NVMe nvme1", "USB 1-2"}}, {"events", QJsonArray{QJsonObject{{"level", "critical"}, {"title", "NVMe controller is down"}, {"text", "nvme nvme1: controller is down"}}}}})}, {{"stopped", "devices"}});
    CHECK(night.findings.first().level == diag::Level::Attention && contains(night, "Missing after sleep 2: NVMe nvme1, USB 1-2."));
    CHECK(contains(night, "logged 1 hardware events") && !contains(night, "Every device and setting came back"));
    night = sleeps({with({{"hw_sleep_ms", 4000}, {"settings", QJsonArray{QJsonObject{{"name", "a/current_value"}, {"from", "70"}, {"to", "55"}}}}}),
                    with({{"wake", "early"}, {"irq", "9 acpi"}, {"hw_sleep_ms", 2000}}), with({{"wake", "late"}, {"hw_sleep_ms", 0}})});
    CHECK(contains(night, "1 settings had another value") && contains(night, "Woken by IRQ 9 acpi.") && contains(night, "did not wake the machine from 1 sleeps"));
    CHECK(contains(night, "Only 5% of the sleep was deep.") && night.tables.at(1).rows.first().at(2) == "70");
    night = sleeps({QJsonObject{{"ok", false}, {"asleep_ms", 0}, {"last_failed_dev", "0000:01:00.0"}, {"last_failed_step", "suspend"}, {"last_failed_errno", "-16"}}, good}, {{"stopped", "stopped"}});
    CHECK(contains(night, "1 of 2 sleeps failed.") && contains(night, "0000:01:00.0 · suspend · -16") && contains(night, "Stopped after 2 of 3 sleeps."));
    night = sleeps({}, {{"ok", false}, {"error", "The battery is under 20%."}});
    CHECK(contains(night, "The test ended after 0 of 3 sleeps.") && contains(night, "under 20%") && night.tables.isEmpty());
    CHECK(!contains(sleeps({with({{"hw_sleep_ms", 0}})}, {{"mode", "deep"}}), "of the sleep was deep"));

    const QString guid = QStringLiteral("12345678-90AB-CDEF-1234-567890ABCDEF");
    put(root, QStringLiteral("/sys/bus/wmi/devices/") + guid + QStringLiteral("/notify_id"), "E3");
    const auto inventory = wmiInventory(root);
    CHECK(inventory.value(0xE3) == QStringList{guid});
    const WmiEvent event{QStringLiteral("wmi"), QStringLiteral("PNP0C14:00"), 0xE3};
    WmiWindow quiet, trial;
    quiet.complete = trial.complete = true;
    trial.counts.insert(event, 2);
    trial.firstMs.insert(event, 750);
    trial.action = "Fn+Q";
    trial.states = {{0, 5, power, {}}, {4900, 4905, power, {}}};
    trial.states.last().power.profile = "performance";
    const auto timeline = wmiReport(inventory, quiet, {trial, trial}, "Fn+Q");
    CHECK(contains(timeline, "Notifications by Window") && contains(timeline, "0.75 s"));
    CHECK(contains(timeline, "balanced → performance"));
    CHECK(contains(wmiReport(inventory, trial, {trial, trial}, "Fn+Q"), "Also seen while idle"));
    // Fn+Q sends E3 and E7, the charger E5, E7 and E9: E7 tells neither apart. Another action does not clear the windows.
    const auto sent = [&](const QString &name, const QList<uint> &codes) {
        WmiWindow w;
        w.action = name;
        w.complete = true;
        qint64 ms = 500;
        for (uint code : codes) w.add(ms += 100, {"wmi", "PNP0C14:00", code});
        return w;
    };
    const QMap<uint, QStringList> codes{{0xe3, {guid}}, {0xe5, {guid}}, {0xe7, {guid}}, {0xe9, {guid}}};
    WmiWindow still;
    still.complete = true;
    QList<WmiWindow> every{sent("Fn+Q", {0xe3, 0xe7, 0xe3}), sent("Fn+Q", {0xe3, 0xe7}), sent("Charger", {0xe5, 0xe7, 0xe9}), sent("Charger", {0xe5, 0xe7, 0xe9})};
    const auto verdicts = [&](const QString &action) {
        QMap<QString, QString> out;
        for (const auto &table : wmiReport(codes, still, every, action).tables)
            if (table.title == "Action Notifications") for (const auto &row : table.rows) out.insert(row.at(1), row.last());
        return out;
    };
    CHECK((verdicts("Fn+Q") == QMap<QString, QString>{{"0xE3", "Repeatable candidate"}, {"0xE7", "Shared with Charger"}}));
    CHECK((verdicts("Charger") == QMap<QString, QString>{{"0xE5", "Repeatable candidate"}, {"0xE7", "Shared with Fn+Q"}, {"0xE9", "Repeatable candidate"}}));
    CHECK(contains(wmiReport(codes, still, every, "Fn+Q"), "0xE3 → 0xE7 → 0xE3") && !contains(wmiReport(codes, still, every, "Fn+Q"), "0xE5 →"));
    every[2].gaps = every[3].gaps = 1; // windows with lost notifications decide nothing
    CHECK(verdicts("Fn+Q").value("0xE7") == "Repeatable candidate" && verdicts("Charger").value("0xE5").contains("Capture criteria unmet"));
    WmiWindow flood;
    for (int i = 0; i < 501; ++i) flood.add(i, {"wmi", "PNP0C14:00", 0xe3});
    CHECK(flood.sequence.size() == 500 && flood.gaps == 1);

    // From the first notification at 0.6 s to the change of a state, known between two readings.
    const auto timed2 = [&](QList<uint> events, qint64 changeAt, qint64 step = 200) {
        auto w = sent("Fn+Q", events);
        for (qint64 ms = 0; ms < 2000; ms += step) {
            w.states << WmiState{ms, ms + 10, power, {}};
            if (ms >= changeAt) w.states.last().power.profile = "performance";
        }
        return w;
    };
    const auto delay = [&](const WmiWindow &w) {
        for (const auto &table : wmiReport(codes, still, {w}, "Fn+Q").tables) if (table.title == "From Notification to State Change") return table.rows.first();
        return QStringList{};
    };
    CHECK((delay(timed2({0xe3}, 1000)) == QStringList{"Fn+Q · 1", "0xE3 at 0.60 s", "Profile", "balanced → performance", "0.20 to 0.41 s"}));
    CHECK(delay(timed2({0xe3}, 400)).last() == "Before the notification" && delay(timed2({0xe3}, 650, 50)).last() == "0.00 to 0.06 s");
    CHECK(delay(timed2({0xe3}, 700, 350)).last() == "Up to 0.11 s after it, or just before");
    CHECK(delay(timed2({0xe3}, 9000)).last() == "Notification, no change seen" && delay(timed2({}, 1000)).last() == "Change without a notification");
    CHECK(contains(wmiReport(codes, still, {timed2({0xe3}, 9000)}, "Fn+Q"), "no observed state changed, in 1 of 1") && contains(wmiReport(codes, still, {timed2({}, 1000)}, "Fn+Q"), "changed without a notification in 1 of 1"));
    CHECK(delay(timed2({}, 9000)).isEmpty() && contains(wmiReport(codes, still, {timed2({}, 9000)}, "Fn+Q"), "Keyboard backlight: not observed"));
    auto uncertain = timed2({0xe3}, 1000);
    uncertain.gaps = 1;
    CHECK(delay(uncertain).last().contains("Not certain"));
    uncertain = timed2({}, 9000);                    // unreadable for a moment is no change
    uncertain.states[4].power.profile.clear();
    CHECK(delay(uncertain).isEmpty() && keyboardBacklight(root).isEmpty());
    put(root, "/sys/class/leds/platform::kbd_backlight/brightness", "2");
    CHECK(keyboardBacklight(root) == "2");
    uncertain.states.last().backlight = "2";
    uncertain.states.first().backlight = "1";
    CHECK(delay(uncertain).at(2) == "Keyboard backlight" && !contains(wmiReport(codes, still, {uncertain}, "Fn+Q"), "not observed"));

    // Codes are named by their GUIDs everywhere, by the observed actions only on the model they were observed on.
    const QStringList power611{"D320289E-8FEA-41E0-86F9-611d83151b5f"};
    CHECK(wmiMeaning(0xE3, power611, root) == "Power mode changed" && wmiMeaning(0xE3, {guid}, root).isEmpty());
    put(root, "/sys/class/dmi/id/product_name", "83RU");
    CHECK(wmiMeaning(0xE3, power611, root) == "Power mode changed · seen with Fn+Q on this model");
    CHECK(wmiMeaning(0xE8, {}, root).contains("Fn+Space") && wmiMeaning(0xE7, {}, root).contains("Fn+Q / Charger change"));
    CHECK(wmiMeaning(0xD1, {}, root).isEmpty());
    CHECK(contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q", root), "seen with Fn+Q on this model"));
    // Keys: only those of every action window, and none that also came alone, belong to the action.
    CHECK(keyName({{"key", 203}, {"scan", 0x13d}}) == "KEY_PROG4 · scan 0x13d" && keyName({{"key", 700}, {"scan", QJsonValue()}}) == "KEY 700");
    CHECK(keyName({{"switch", 9}, {"value", 1}}) == "SW_CAMERA_LENS_COVER" && keyName({{"devices", QJsonArray{}}}).isEmpty());
    auto keyed = trial, other = trial;
    keyed.keys = {{{"Ideapad extra buttons", "KEY_PROG4"}, {2, 300}}, {{"Video Bus", "KEY_HELP"}, {1, 400}}};
    other.keys = {{{"Ideapad extra buttons", "KEY_PROG4"}, {1, 200}}};
    const QString reaches = "Fn+Q reaches the desktop as KEY_PROG4 (Ideapad extra buttons).";
    const auto keyReport = wmiReport(inventory, quiet, {keyed, other}, "Fn+Q");
    CHECK(contains(keyReport, reaches) && contains(keyReport, "Key and Switch Events") && contains(keyReport, "0.30 s"));
    CHECK(!contains(wmiReport(inventory, quiet, {keyed, trial}, "Fn+Q"), "reaches the desktop"));
    CHECK(!contains(wmiReport(inventory, other, {keyed, other}, "Fn+Q"), "reaches the desktop"));
    CHECK(!contains(timeline, "Key events were not read"));
    other.keyError = "The reading was not authorized.";
    CHECK(contains(wmiReport(inventory, quiet, {keyed, other}, "Fn+Q"), "Key events were not read. The reading was not authorized."));
    CHECK(contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    quiet.counts[event] = 1;
    CHECK(!contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    quiet.counts.clear();
    trial.gaps = 1;
    CHECK(!contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));

    // The experiment journal: repeats are found again after a restart, even when nvme0 and nvme1 have swapped.
    qputenv("XDG_DATA_HOME", (root + "/data").toUtf8());
    const auto journalPath = root + "/data/centurion/testing-experiments.json";
    for (const QString boot : {"/one", "/two"}) {
        put(root + boot, "/proc/sys/kernel/osrelease", boot == "/one" ? "7.3.0" : "7.4.0");
        put(root + boot, boot == "/one" ? "/sys/class/nvme/nvme0/address" : "/sys/class/nvme/nvme1/address", "0000:01:00.0");
        put(root + boot, boot == "/one" ? "/sys/class/nvme/nvme1/address" : "/sys/class/nvme/nvme0/address", "0000:02:00.0");
        for (const QString bdf : {"0000:01:00.0", "0000:02:00.0"}) {
            put(root + boot, "/sys/bus/pci/devices/" + bdf + "/vendor", "0x144d");
            put(root + boot, "/sys/bus/pci/devices/" + bdf + "/device", "0xa80c");
        }
    }
    const auto request = [](const char *id) {
        return QJsonObject{{"kind", "nvme-apst"}, {"id", id}, {"identity", "boot"}, {"expected", QJsonArray{"100000"}}, {"values", QJsonArray{"0"}}};
    };
    bool readable = false;
    CHECK(savedRuns(&readable).isEmpty() && readable && contains(runJournal({}), "No A/B experiment has been saved yet"));
    ab.latencyError.clear();
    ab.latencyA = ab.latencyB = {};
    QJsonArray runs;
    const auto finish = [&](double b, const char *id, const char *boot) {
        ab.blocks = {block(10, 7), block(b, 7), block(b, 7), block(10, 7)};
        const auto record = abRecord(ab, request(id), root + boot);
        CHECK(saveRun(record, runs).isEmpty() && savedRuns() == runs);
        return 0;
    };
    const auto together = [&] { return repeatFinding(runs, runs.last().toObject()); };
    CHECK(!finish(8, "nvme0", "/one") && !finish(8, "nvme0", "/one"));
    CHECK(together().title.contains("B used less power in 2 of 2 runs") && together().action.contains("at least three"));
    CHECK(!together().detail.contains("changed between"));
    CHECK(!finish(8, "nvme0", "/two"));                    // the other drive
    CHECK(together().title.contains("in 1 of 1 runs"));
    CHECK(!finish(8, "nvme1", "/two"));
    CHECK(together().title.contains("in 3 of 3 runs") && together().action.isEmpty());
    CHECK(together().detail.contains("Average difference -2.00 W") && together().detail.contains("changed between"));
    CHECK(!finish(12, "nvme1", "/two"));
    CHECK(together().title.contains("less power in 3 and more in 1 of 4 runs") && together().action.contains("Runs differ"));
    ab.latencyA = disk({80, 80, 80, 80}, {80, 80, 80, 80});
    ab.latencyB = disk({80, 80, 80, 80}, {2100, 2100, 2100, 2100});
    ab.blocks[0].first().profile = "quiet";                // another profile is another comparison
    runs.append(abRecord(ab, request("nvme1"), root + "/two"));
    CHECK(together().title.contains("in 1 of 1 runs") && together().detail.contains("After a 3 s pause a drive answered later with B in 1 of 1 runs"));
    CHECK(!together().detail.contains("0.1 s pause"));
    const auto journalReport = runJournal(runs);
    CHECK(journalReport.findings.size() == 3 && journalReport.tables.first().rows.size() == 6);
    CHECK(journalReport.tables.first().rows.first().contains("nvme0n1, 3 s: 80 µs → 2.10 ms"));

    for (int i = 0; i < 200; ++i) CHECK(saveRun(runs.last().toObject(), runs).isEmpty());
    CHECK(savedRuns().size() == 200);
    // A damaged file is reported and kept.
    put({}, journalPath, "{");
    CHECK(!saveRun(QJsonObject{{"key", "x"}}, runs).isEmpty() && runs.size() == 1);
    CHECK(savedRuns(&readable).isEmpty() && !readable && contains(runJournal({}, false), "could not be read"));
    QFile damaged(journalPath);
    CHECK(damaged.open(QIODevice::ReadOnly) && damaged.readAll() == "{");

    // NVMe load test: 180 s, throttling and a slower drive from second 60 on.
    const auto loadRun = [](double slowMbs, double throttle, int seconds, const char *stopped, double other) {
        QJsonArray samples;
        for (int t = 0; t <= seconds; ++t) {
            const double late = std::max(0, t - 60);
            QJsonObject sample{{"t", t}, {"temp_c", std::min(40 + t / 2, 80)}, {"throttle_light", 5 + (late > 0 && throttle > 0)},
                               {"throttle_heavy", 0}, {"throttle_light_s", 100 + throttle * late}, {"throttle_heavy_s", 0}};
            if (t) sample.insert("mbs", late > 0 ? slowMbs : 7000 + t % 3);
            samples << sample;
        }
        return QJsonObject{{"name", "nvme0"}, {"samples", samples}, {"thermal", QJsonObject{{"tmt1_k", 353}, {"tmt2_k", 0}}},
                           {"limit_c", 82}, {"stopped", stopped}, {"read_mb", 100000}, {"other_mb", other}};
    };
    const auto throttled = loadRun(3000, 1, 180, "time", 100), steady = loadRun(6900, 0, 180, "time", 100);
    auto loadReport = nvmeLoad({throttled});
    CHECK(contains(loadReport, "nvme0 throttled for 120 s of 180 s") && contains(loadReport, "It started after 61 s"));
    CHECK(contains(loadReport, "read slower than at the start for 120 s of 180 s") && contains(loadReport, "Speed 7001 MB/s at the start, 3000 MB/s at the end"));
    CHECK(!contains(loadReport, "counted no T1") && !contains(loadReport, "Other programs used the drive"));
    // The findings are about the last run, the table has both.
    loadReport = nvmeLoad({throttled, steady});
    CHECK(loadReport.findings.size() == 1 && contains(loadReport, "nvme0 kept its speed for 180 s. The peak was 80 °C."));
    CHECK(loadReport.tables.first().rows.size() == 2 && loadReport.tables.first().rows.last().contains("120 s / 0 s"));
    CHECK(loadReport.tables.first().rows.first().contains("80 °C / Off"));
    // Slower without host-managed throttling: no cause is claimed.
    CHECK(contains(nvmeLoad({loadRun(3000, 0, 180, "time", 100)}), "The drive counted no T1 or T2 throttling"));
    CHECK(contains(nvmeLoad({loadRun(6900, 0, 90, "limit", 9000)}), "reached its limit of 82 °C after 90 s"));
    CHECK(contains(nvmeLoad({loadRun(6900, 0, 90, "limit", 9000)}), "Other programs used the drive"));
    CHECK(contains(nvmeLoad({loadRun(6900, 0, 10, "stopped", 0)}), "too short to compare"));
    CHECK(contains(nvmeLoad({}), "gave no readings"));
    return 0;
}
