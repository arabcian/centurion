// The texts of Optimizations, made from answers of the helper.
#include "../src/optimizetexts.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
using namespace optimizetexts;

static QJsonObject json(const char *text) { return QJsonDocument::fromJson(text).object(); }

static int conflicts() {
    CHECK(conflictReport({}).isEmpty() && firmwareLimits({}).isEmpty() && swapTiers({}).isEmpty());
    const auto d = json(R"({"conflicts":[{"message":"one"},{},{"message":"two"}],"firmware_limits":{"cpu_temp":95,"ppt_pl1_spl":80,"other":1},
        "swap_tiers":[{"device":"/dev/zram0","priority":100,"used_kib":2048},{"device":"/swap","priority":-2,"used_kib":0}]})");
    CHECK(firmwareLimits(d) == QStringLiteral("PL1 80W · CPU temp 95°C"));
    CHECK(conflictReport(d) == QStringLiteral("Optimization conflicts: one | two\nFirmware limits (readback): PL1 80W · CPU temp 95°C\n"
                                              "Swap tiers (read-only): /dev/zram0 (prio 100, 2 MiB used) → /swap (prio -2, 0 MiB used)"));
    CHECK(conflictReport(json(R"({"firmware_limits":{"other":1}})")) == "Firmware limits (readback): ");
    return 0;
}

static int topology() {
    CHECK(topologyText({}).startsWith("No L3 topology found.<br>") && topologyText({}).contains("Single CCD:"));
    auto two = json(R"({"cache_ccd":0,"frequency_ccd":1,"online":"0-31","present":"0-31","ccds":[
        {"index":0,"cpus":"0-7,16-23","l3_kib":98304,"max_khz":5250000},{"index":1,"cpus":"8-15,24-31","l3_kib":32768,"max_khz":5700000}]})");
    const QString text = topologyText(two);
    CHECK(text.contains("<b>CCD0</b> · CPUs 0-7,16-23 · 96 MB L3 · max 5250 MHz <b style=") && text.contains("V-Cache</b><br><b>CCD1</b>"));
    CHECK(text.endsWith("frequency</b>"));
    two["online"] = "0-15";
    CHECK(topologyText(two).endsWith("Online CPUs: 0-15 of 0-31 — a CCD is parked or SMT is off.</span>"));
    const auto hybrid = json(R"({"ccds":[{"index":0,"l3_kib":36864}],"hybrid":{"pcores":"0-15","pcore_max_khz":5400000,"ecores":"16-23","ecore_max_khz":3900000}})");
    CHECK(!topologyText(hybrid).contains("CCD"));
    CHECK(topologyText(hybrid).endsWith("E-cores</b> · CPUs 16-23 · max 3900 MHz<br>Shared L3 · 36 MB"));
    return 0;
}

static int tips() {
    CHECK(liveTip("vm.x", true, "1", json(R"({"files":3})")) == "3 file(s)");
    CHECK(liveTip("vm.x", false, "1", json(R"({"files":3,"zone_reclaim_off":true,"pressure_denom":100})")) == "Not present on this kernel/hardware");
    CHECK(liveTip("vm.x", true, "50", json(R"({"files":1,"zone_reclaim_off":true,"pressure_denom":100})"))
          == "1 file(s)\nLocal reclaim is off (zone_reclaim_mode = 0). This threshold has no effect.\nVFS cache pressure ratio 50 / 100");
    CHECK(liveTip("vm.x", true, "", json(R"({"files":1,"pressure_denom":100})")) == "1 file(s)");
    CHECK(liveTip("irq.affinity", true, "x", json(R"({"files":1,"irqs":{"kept":2,"movable":3}})"))
          == "1 file(s)\n3 of 5 interrupts can be moved. The kernel places the other 2 itself; that is no error.");
    CHECK(liveTip("irq.nvme0", true, "x", json(R"({"files":1,"irqs":{"kept":2}})"))
          == "1 file(s)\nNone of the 2 interrupts can be moved: the kernel places them itself. They belong to the disk queues and answer on the core that asked for the data.");
    CHECK(liveTip("f2fs.gc", true, "x", json(R"({"files":1,"gc_context":{"dirty_segments":7,"free_segments":"?"}})")) == "1 file(s)\nDirty segments  7");
    CHECK(liveTip("npu.x", true, "x", json(R"({"files":1,"npu":{"name":"XDNA","npu_mhz":1000,"h_mhz":2000}})")) == "1 file(s)\nNPU  XDNA\nNPU clocks  1000 / 2000 MHz");
    return 0;
}

static int calibration() {
    calibrationjob::Status job;
    CHECK(calibrationText(job, {}, {}, true).text.startsWith("Measures what") && calibrationText(job, {}, {}, false).text.startsWith("Autotune:"));
    CHECK(calibrationText(job, {}, json(R"({"sessions":3,"budget":20})"), true).text == QStringLiteral("calibration scheduled for the next boot (3 × 20 min)"));
    CHECK(calibrationText(job, json(R"({"state":"running","session":2,"sessions":3})"), {}, true).text == "boot calibration: session 2 of 3 running");
    CHECK(calibrationText(job, json(R"({"state":"incomplete","done":1,"sessions":3})"), {}, true).text == "boot calibration incomplete: 1 of 3 session(s)");
    job.valid = true; job.state = "done"; job.message = "a <b>"; job.detail = "why"; job.reapplied = 1; job.reapply = "Mine";
    const auto done = calibrationText(job, {}, json(R"({"sessions":3,"budget":20})"), true);
    CHECK(done.text == QStringLiteral("Calibration completed — recovery journals clear. “Mine” is active again."));
    CHECK(done.toolTip == "a &lt;b&gt;\nwhy<br>Another calibration is scheduled for the next boot.");
    // The boot run speaks first, except over a failure.
    CHECK(calibrationText(job, json(R"({"state":"waiting","why":"idle"})"), {}, true).text == "boot calibration: idle");
    job.state = "failed";
    CHECK(calibrationText(job, json(R"({"state":"waiting","why":"idle"})"), {}, true).text == QStringLiteral("Calibration failed — see status details."));
    job.verify = true; job.preset = "Mine"; job.state = "stopped";
    CHECK(calibrationText(job, {}, {}, true).text == QStringLiteral("Verification stopped: Mine — recovery journals clear."));

    job = {}; job.valid = job.active = true; job.sessions = 3; job.phase = "io"; job.state = "running";
    CHECK(runningCalibration(job) == "Calibration: preparing session 1 of 3");
    job.session = 2; job.minutesLeft = 12;
    CHECK(runningCalibration(job) == QStringLiteral("Calibration: session 2/3 · Storage · about 12 min left"));
    job.state = "stopping";
    CHECK(runningCalibration(job) == QStringLiteral("Stopping calibration safely… waiting for restoration."));
    job.stale = true;
    CHECK(runningCalibration(job).startsWith("Calibration status is stale"));
    job = {}; job.valid = job.active = job.verify = true; job.sessions = 4; job.preset = "Mine"; job.phase = "load";
    CHECK(runningCalibration(job) == QStringLiteral("Verifying Mine: ABBA block 1/4 · Load"));
    job.phase = "restoring";
    CHECK(runningCalibration(job) == "Verifying Mine: restoring / saving results");
    return 0;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    return conflicts() || topology() || tips() || calibration();
}
