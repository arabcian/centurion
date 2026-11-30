#include "../src/testingmodel.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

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
    a.snapshot = link("32 GT/s", "1 / 9 / 0", "identical");
    b.snapshot = link("8 GT/s", "3 / 5 / 0", "identical");
    const auto links = pcieComparison(a, b);
    CHECK(contains(links, "12.0 W") && contains(links, "9.0 W"));
    CHECK(contains(links, "2 / Unknown / 0")); // reset non-fatal counter is not an increase
    CHECK(!contains(links, "No configured target change"));
    a.captureOrder = 2;
    b.captureOrder = 1;
    CHECK(contains(pcieComparison(a, b), "Unknown / 4 / 0"));
    b.power[3].profile = "performance";
    CHECK(contains(pcieComparison(a, b), "Comparable battery draw was unavailable"));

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
    CHECK(nvidia.at(1).value(2) == "1" && nvidia.at(1).value(3) == "procfs");
    CHECK(nvidia.at(2).value(2) == "1");
    CHECK(nvidia.at(3).value(2) == "2" && nvidia.at(3).value(3) == "sysfs");

    LimitSample p1{power, {{"PL1", "60"}}, {}}, p2{power, {{"PL1", "75"}}, {}}, p3 = p2;
    CHECK(contains(firmwareLimits({p1, p2, p3}), "Same profile and power source"));
    CHECK(!contains(firmwareLimits({p1, p2, p1}), "Same profile and power source"));
    p3.power.supply = "AC";
    CHECK(contains(firmwareLimits({p1, p2, p3}), "Profile or power source changed"));

    const QString guid = QStringLiteral("12345678-90AB-CDEF-1234-567890ABCDEF");
    put(root, QStringLiteral("/sys/bus/wmi/devices/") + guid + QStringLiteral("/notify_id"), "E3");
    const auto inventory = wmiInventory(root);
    CHECK(inventory.value(0xE3) == QStringList{guid});
    const WmiEvent event{QStringLiteral("wmi"), QStringLiteral("PNP0C14:00"), 0xE3};
    WmiWindow quiet{{}, true, 0}, trial{{{event, 2}}, true, 0};
    CHECK(contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    quiet.counts[event] = 1;
    CHECK(!contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    quiet.counts.clear();
    trial.gaps = 1;
    CHECK(!contains(wmiReport(inventory, quiet, {trial, trial}, "Fn+Q"), "Repeatable candidates: 1"));
    return 0;
}
