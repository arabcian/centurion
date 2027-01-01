// Home's fan guard and Auto recovery, GPU mode, profile and firmware switches against a fake helper, fake sysfs and a
// fake clock, one scenario per process (centurion-hometab-test --guard NAME). Nothing here reaches real hardware.
// Built with -fno-access-control. The test binary is its own pkexec: started with a helper path it plays the helper.
#include "../src/hometab.h"
#include "../src/dials.h"
#include "../src/experimentalui.h"
#include "../src/onscreen.h"
#include "../src/mainwindow.h"
#include "../src/operationevents.h"
#include "../src/platformprofile.h"
#include "../src/privileged.h"
#include "../src/shell.h"
#include "../src/sysinfo.h"
#include "../src/testingpage.h"
#include "../src/diagreportview.h"
#include "../src/limitwatch.h"
#include "../src/theme.h"
#include "../src/unlock.h"
#include "../src/userhelper.h"

#include <QtWidgets>
#include <unistd.h>

namespace pp { extern QString testClassDir; }
namespace sysinfo { extern qint64 testSuspend; extern QString testHwmon; extern telemetry::Tick testClock; }
extern QString testFanHwmon;
extern std::function<QHash<QString, int>()> testFirmware;
extern bool testDeviceReads;
extern std::optional<bool> testSilentAccess;
extern std::optional<QString> testNvidiaPci;
extern std::function<bool()> testOverviewGpu;
extern std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::fflush(nullptr); ::_exit(1); } } while (false)

static QString root;

static void put(const QString &name, const QByteArray &data) {
    const QString path = root + '/' + name;
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly) && f.write(data) == data.size());
}
static QByteArray get(const QString &name) {
    QFile f(root + '/' + name);
    return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
}
static QJsonObject json(const QString &name) { return QJsonDocument::fromJson(get(name)).object(); }

// ── the fake helper ─────────────────────────────────────────────────────────
// Files in the test folder steer it: refuse = device keys whose write fails, ignore = keys accepted but not kept.
int homeGuardHelper(char **argv) {
    root = qEnvironmentVariable("CENTURION_GUARD_TEST_ROOT");
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) return 1;
    if (argv[2] && qstrcmp(argv[2], "--fan-guard") == 0) {  // the fan watch: one line per start and end
        const auto note = [](const char *what) {
            QFile log(root + "/watch.log");
            if (log.open(QIODevice::Append)) log.write(QByteArray(what) + '\n');
        };
        note("armed");
        if (QFile::exists(root + "/watch.refuse")) return 126;
        bool released = false;
        for (QByteArray line = in.readLine(); !line.isEmpty(); line = in.readLine()) released |= line.trimmed() == "release";
        note(released ? "released" : "lost");
        return 0;
    }
    const auto request = QJsonDocument::fromJson(in.readLine()).object();
    const int ms = get("delay").toInt(); // before the log: a test that sees the request may change it
    {
        QFile log(root + "/requests.jsonl");
        if (log.open(QIODevice::Append)) log.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    }
    if (ms) ::usleep(useconds_t(ms) * 1000);
    QJsonObject reply{{"ok", true}};
    const QString op = request.value("op").toString();
    if (const QString key = request.value("device").toString(); !key.isEmpty()) {
        const QByteArray value = request.value("value").toString().toLatin1();
        const bool full = key == "fan_fullspeed", wmae = QFile::exists(root + "/wmae");
        const QString file = !full ? "fans/" + key : wmae ? QStringLiteral("wmae") : QStringLiteral("fans/pwm1_enable");
        if (get("refuse").split(' ').contains(key.toLatin1())) reply = {{"ok", false}, {"error", "refused"}};
        else {
            if (!get("ignore").split(' ').contains(key.toLatin1())) put(file, !full || wmae ? value : value == "1" ? "0" : "2");
            QByteArray now = get(file);
            if (full && !wmae) now = now == "0" ? "1" : "0";
            reply["effective"] = QString::fromLatin1(now);
        }
    } else if (request.contains("fan_fullspeed")) {
        const QByteArray now = get("wmae");
        if (now == "0" || now == "1") reply["on"] = now == "1";
        else reply = {{"ok", false}, {"error", "no answer"}};
    } else if (request.contains("wmae_toggle")) {
        reply = json(request.value("wmae_toggle").toString() == "get" ? "toggles.json" : "set.json");
    } else if (op == "gpu_mode") {
        reply = json("mux.json");
    } else if (op == "set_gpu_mode") {
        reply = json("setmux.json");
    } else if (op == "panel_extras" || op == "set_igpu_mode" || op == "set_panel_od" || op == "dgpu_restore") {
        reply = json(op + ".json");
    } else if (request.contains("profile")) {
        const QByteArray settle = get("settle");
        put("platform-profile/platform-profile-0/profile", settle.isEmpty() ? request.value("profile").toString().toLatin1() : settle == "?" ? QByteArray() : settle);
        reply["effective"] = request.value("profile");
        reply["verified"] = true;
    }
    std::puts(QJsonDocument(reply).toJson(QJsonDocument::Compact).constData());
    return 0;
}

// ── helpers of the scenarios ────────────────────────────────────────────────
static void wait(int ms) { QEventLoop l; QTimer::singleShot(ms, &l, &QEventLoop::quit); l.exec(); }
static bool until(auto ready) {
    QElapsedTimer t;
    t.start();
    while (!ready()) {
        if (t.elapsed() > 15000) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(1000);
    }
    return true;
}
/// Writes the helper received since the last call, as "key=value".
static QStringList writes() {
    QStringList out;
    for (const auto &line : get("requests.jsonl").split('\n')) {
        const auto o = QJsonDocument::fromJson(line).object();
        if (o.contains("device")) out << o.value("device").toString() + '=' + o.value("value").toString();
    }
    QFile::remove(root + "/requests.jsonl");
    return out;
}
static int count(const char *key) {
    int n = 0;
    for (const auto &line : get("requests.jsonl").split('\n')) n += QJsonDocument::fromJson(line).object().contains(QLatin1String(key));
    return n;
}
static void targets(const QByteArray &a, const QByteArray &b) { put("fans/fan1_target", a); put("fans/fan2_target", b); }
static void unlockGui(bool on = true) {
    auto &m = unlock::Manager::instance();
    m.unlocked_ = on;
    m.session_ = 1;
    Q_EMIT m.changed(on);
}
static void cpuTemp(double c) {
    if (c > 0) put("hwmon/hwmon0/temp1_input", QByteArray::number(int(c * 1000)));
    else QFile::remove(root + "/hwmon/hwmon0/temp1_input");
}
static void gpuTemp(HomeTab &h, int c) { h.ecGpuTemp_ = c; h.ecAt_ = sysinfo::testClock.count(); h.ecSuspendNs_ = sysinfo::testSuspend; }
static bool idle(const HomeTab &h) { return until([&] { return h.devicePending_ == 0 && h.deviceQueue_.isEmpty(); }); }
/// Everything as after a verified Auto.
static void reset(HomeTab &h) {
    QFile::remove(root + "/refuse");
    QFile::remove(root + "/ignore");
    targets("0", "0");
    put("fans/pwm1_enable", "2");
    h.fanRecovery_ = h.fanRecoveryAlerted_ = h.fanRecoveryKeepsFullSpeed_ = false;
    h.fanRecoveryAttempts_ = h.fanGuardMisses_ = 0;
    h.lowManualFans_.clear();
    if (h.fanGuard_) h.fanGuard_->stop();
    h.refreshDevice();
    writes();
}
/// Arms the guard as a low target the hardware reports does.
static void armLow(HomeTab &h) {
    targets("1500", "0");
    h.refreshDevice();
    CHECK(h.lowManualFans_ == QSet<QString>{"fan1_target"} && h.fanGuard_->isActive());
}
static const QStringList RECOVERY{"fan_fullspeed=0", "fan1_target=0", "fan2_target=0"};

// ── A1: which temperatures the guard needs ──────────────────────────────────
static void sensors() {
    HomeTab h;
    unlockGui();
    CHECK(h.fans_.size() == 2 && h.fullSpeedPwm_);
    const auto polls = [&](int n) { for (int i = 0; i < n; ++i) h.checkFanGuard(); };
    const auto recovers = [&] {  // exactly at the fifth poll
        polls(4);
        CHECK(!h.fanRecovery_);
        polls(1);
        return h.fanRecovery_ && idle(h) && writes() == RECOVERY && !h.fanRecovery_ && h.lowManualFans_.isEmpty();
    };
    const auto holds = [&] { polls(12); return !h.fanRecovery_ && writes().isEmpty(); };
    // The GPU is off the bus: the processor alone decides.
    armLow(h); cpuTemp(50); CHECK(holds());
    cpuTemp(-1); CHECK(recovers());
    // Restored after start-up: awake, but its temperature belongs to no known stream.
    reset(h); armLow(h); cpuTemp(50);
    put("pci/power/runtime_status", "active");
    testNvidiaPci = root + "/pci";
    CHECK(recovers());
    // Known from the start.
    h.dgpuRuntimeStatus_ = root + "/pci/power/runtime_status";
    reset(h); armLow(h); gpuTemp(h, 60); CHECK(holds());
    sysinfo::testClock += telemetry::Tick(6000);  // the stream stopped answering: an old reading is no reading
    CHECK(recovers());
    reset(h); armLow(h); gpuTemp(h, 60); cpuTemp(-1); CHECK(recovers());
    cpuTemp(50); h.ecGpuTemp_ = 0;
    reset(h); armLow(h); put("pci/power/runtime_status", "suspended"); CHECK(holds());
    // One missed reading does not count.
    put("pci/power/runtime_status", "active"); polls(4); gpuTemp(h, 60); polls(1); h.ecGpuTemp_ = 0; polls(4); CHECK(!h.fanRecovery_);
    // Heat: at once, at 90 °C or at a fresh firmware target below that; an old target no longer counts.
    reset(h); gpuTemp(h, 60); armLow(h); cpuTemp(89); polls(1); CHECK(!h.fanRecovery_);
    cpuTemp(90); polls(1); CHECK(h.fanRecovery_ && idle(h) && !h.fanRecovery_);
    reset(h); armLow(h); cpuTemp(82); h.fwLimits_ = {{"cpu_temp", 80}, {"gpu_temp", 100}}; h.fwLimitsAt_ = sysinfo::testClock.count() - 20000;
    polls(1); CHECK(!h.fanRecovery_);
    h.fwLimitsAt_ = sysinfo::testClock.count(); polls(1); CHECK(h.fanRecovery_ && idle(h) && !h.fanRecovery_);
    reset(h); armLow(h); cpuTemp(50); gpuTemp(h, 91); polls(1); CHECK(h.fanRecovery_ && idle(h) && !h.fanRecovery_);
    // Hidden page: the guard reads the firmware's own target itself.
    const auto before = testFirmware;
    testFirmware = [] { return QHash<QString, int>{{"gpu_temp", 87}}; };
    reset(h); armLow(h); gpuTemp(h, 87); h.fwLimits_.clear(); h.fwLimitsAt_ = sysinfo::testClock.count() - 20000;
    polls(1); CHECK(until([&] { return !h.guardLimitsBusy_; }));
    gpuTemp(h, 87); polls(1); CHECK(h.fanRecovery_ && idle(h) && !h.fanRecovery_);
    testFirmware = before;
}

// ── A2: an Auto recovery ends with a read-back, never with a request ────────
static void recovery() {
    HomeTab h;
    unlockGui();
    cpuTemp(50);
    QStringList alerts;
    QObject::connect(&h, &HomeTab::alert, [&](const QString &t, const QString &) { alerts << t; });
    // The guard stays armed while Auto is only asked for. A plain Auto that works needs no notification.
    armLow(h);
    h.exitMaxMode();
    CHECK(h.fanRecovery_ && h.hasGuardedFans() && !h.lowManualFans_.isEmpty() && h.fanBusy());
    CHECK(!h.setAllFansMax() && idle(h));
    CHECK(!h.fanRecovery_ && !h.hasGuardedFans() && writes() == RECOVERY && alerts.isEmpty());
    // The second fan refuses, is ignored, or cannot be read back.
    for (const char *fault : {"refuse", "ignore", "unreadable"}) {
        reset(h);
        targets("1500", "1500");
        h.refreshDevice();
        if (QByteArray(fault) == "unreadable") {
            put("ignore", "fan2_target");
            put("fans/fan2_target", "");
        } else put(QString::fromLatin1(fault), "fan2_target");
        alerts.clear();
        h.exitMaxMode();
        CHECK(idle(h) && h.fanRecovery_ && h.fanRecoveryFailed() && h.hasGuardedFans() && !h.lowManualFans_.isEmpty());
        CHECK(alerts == QStringList{"Fan recovery unverified"});
        CHECK(h.fanActions_->currentWidget() == h.fanRetryBtn_ && h.fanRetryBtn_->isEnabled() && !h.fanWarn_->isHidden());
        // Fixed speeds stay blocked.
        writes();
        CHECK(!h.setAllFansMax());
        h.setFanTarget("fan1_target", 3000);
        h.setDevice("fan_fullspeed", "1");
        CHECK(idle(h) && writes().isEmpty());
        // Two more attempts without a prompt, then only reads; the user can ask again.
        for (int i = 0; i < 6; ++i) { h.checkFanGuard(); CHECK(idle(h)); }
        CHECK(h.fanRecoveryAttempts_ == 3 && writes() == RECOVERY + RECOVERY);
        QFile::remove(root + "/refuse");
        QFile::remove(root + "/ignore");
        h.checkFanGuard();
        CHECK(idle(h) && h.fanRecovery_ && writes().isEmpty());
        h.fanRetryBtn_->click();
        CHECK(idle(h) && !h.fanRecovery_ && writes() == RECOVERY && alerts.last() == "Fan Auto targets verified");
        CHECK(h.fanActions_->currentWidget() == h.maxAllBtn_ && h.fanWarn_->isHidden());
    }
    // No access without a password: never asked again from the background.
    reset(h); armLow(h);
    put("refuse", "fan1_target");
    testSilentAccess = false;
    h.exitMaxMode();
    CHECK(idle(h) && h.fanRecovery_);
    writes();
    for (int i = 0; i < 4; ++i) h.checkFanGuard();
    CHECK(idle(h) && writes().isEmpty());
    // Fixed by someone else: the read alone ends it.
    targets("0", "0");
    h.checkFanGuard();
    CHECK(!h.fanRecovery_ && writes().isEmpty());
    testSilentAccess = true;
    // Requests queued before the recovery do not follow it; other devices keep theirs.
    reset(h);
    put("delay", "100");
    h.setDevice("fan1_target", "1500");
    h.setDevice("fan2_target", "1500");
    h.setDevice("charge_type", "Standard");
    h.exitMaxMode();
    CHECK(idle(h) && writes() == QStringList{"fan1_target=1500"} + RECOVERY + QStringList{"charge_type=Standard"} && !h.fanRecovery_);
    QFile::remove(root + "/delay");
    // Full Speed that will not go off is not Auto.
    reset(h);
    put("fans/pwm1_enable", "0");
    put("ignore", "fan_fullspeed");
    h.refreshDevice();
    h.exitMaxMode();
    CHECK(idle(h) && h.fanRecovery_);
    // The guard acts on heat: it must not take away a Full Speed that is on.
    reset(h);
    put("platform-profile/platform-profile-0/profile", "custom");
    put("fans/pwm1_enable", "0");
    armLow(h);
    cpuTemp(95);
    h.checkFanGuard();
    CHECK(idle(h) && writes() == RECOVERY.mid(1) && get("fans/pwm1_enable") == "0" && !h.fanRecovery_ && h.fansMaxMode());
    h.exitMaxMode();  // the user's own Auto does
    CHECK(idle(h) && get("fans/pwm1_enable") == "2" && !h.fanRecovery_ && !h.fansMaxMode());
}

// ── A3: unknown is not Auto, not off and not a maximum ──────────────────────
static void fans() {
    HomeTab h;
    unlockGui();
    CHECK(h.fans_.size() == 2 && h.fans_[0].max == 5000);
    armLow(h);
    targets("0", "3000");  // the first fan keeps its last speed while the other one is fixed
    h.refreshDevice();
    CHECK(h.lowManualFans_.contains("fan1_target"));
    targets("", "0");
    put("fans/fan1_input", "");
    h.refreshDevice();
    CHECK(h.lowManualFans_.contains("fan1_target") && h.fanInfo().at(0).target == -1);
    const auto &f = h.fans_[0];
    CHECK(f.autoBox->checkState() == Qt::PartiallyChecked && !f.maxBox->isChecked() && !f.target->isEnabled() && !f.set->isEnabled());
    CHECK(f.rpm->text() == "— RPM" && !h.fansMaxMode());
    // Known again: the partial mark goes, also on screen.
    h.resize(1500, 900);
    f.autoBox->window()->grab();
    const QImage partial = f.autoBox->grab().toImage();
    targets("0", "0");
    h.refreshDevice();
    CHECK(f.autoBox->checkState() == Qt::Checked && !f.autoBox->isTristate() && h.lowManualFans_.isEmpty());
    CHECK(partial != f.autoBox->grab().toImage());
    put("fans/pwm1_enable", "9");
    h.refreshDevice();
    CHECK(h.fullSpeed_->checkState() == Qt::PartiallyChecked);
    // Fixed speeds that go back to Auto together: the boxes follow, also with the old number and the cursor in the field.
    put("fans/pwm1_enable", "2");
    targets("1500", "2000");
    h.refreshDevice();
    CHECK(!f.autoBox->isChecked() && f.target->isEnabled() && f.target->text() == "1500" && !h.fans_[1].autoBox->isChecked());
    h.show();
    h.activateWindow();
    f.target->setFocus();
    h.setAllFansAuto();
    CHECK(idle(h) && !h.fanRecovery_);
    for (const auto &fan : h.fans_) CHECK(fan.autoBox->isChecked() && !fan.maxBox->isChecked() && !fan.target->isEnabled() && !fan.set->isEnabled());
    // An unticked Auto beside a typed number is still somebody about to press Set.
    f.autoBox->click();
    CHECK(h.status_->text().contains("1000 to 5000") && h.status_->text().contains("0 means Auto"));
    f.target->setText("2500");
    f.target->clearFocus();
    h.refreshDevice();
    CHECK(!f.autoBox->isChecked() && f.target->text() == "2500" && f.target->isEnabled());
    // 0 is Auto for the firmware, and what it refuses is said before it is asked.
    writes();
    for (const char *bad : {"", "500", "6000"}) {
        f.target->setText(bad);
        f.set->click();
        CHECK(h.status_->text().contains("1000 to 5000") && idle(h) && writes().isEmpty());
    }
    f.target->setText("0");
    f.set->click();
    CHECK(h.status_->text().contains("cannot be stopped"));
    CHECK(idle(h) && writes().contains("fan1_target=0") && f.autoBox->isChecked() && !f.target->isEnabled());
    h.hide();
    // No maximum: no fixed speed of any kind, and Auto still works.
    put("fans/fan3_target", "0");  // and with a gap in the numbers
    QFile::rename(root + "/fans/fan3_target", root + "/fans/fan4_target");
    QFile::remove(root + "/fans/fan2_max");
    HomeTab g;
    CHECK(g.fans_.size() == 3 && g.fans_[1].max == 0 && g.fans_[2].max == 0);
    g.refreshDevice();
    writes();
    CHECK(!g.maxAllBtn_->isEnabled() && !g.setAllFansMax() && !g.fans_[1].maxBox->isEnabled() && !g.fans_[1].target->isEnabled());
    g.setFanTarget("fan2_target", 3000);
    CHECK(idle(g) && writes().isEmpty());
    put("fans/pwm1_enable", "2");
    g.setFanTarget("fan2_target", 0);
    CHECK(idle(g) && writes().contains("fan2_target=0"));
}

// ── A4: Full Speed is what the flag says ────────────────────────────────────
static void fullspeed() {
    put("platform-profile/platform-profile-0/profile", "custom");
    HomeTab h;
    unlockGui();
    put("fans/fan1_input", "5000");
    put("fans/fan2_input", "5000");
    for (int i = 0; i < 4; ++i) h.refreshDevice();
    CHECK(!h.fansMaxMode() && h.fullSpeed_->checkState() == Qt::Unchecked);  // Auto near its top, flag off
    put("fans/pwm1_enable", "7");
    for (int i = 0; i < 4; ++i) h.refreshDevice();
    CHECK(!h.fansMaxMode() && h.fullSpeed_->checkState() == Qt::PartiallyChecked && !h.fanWarn_->isHidden() && h.fanWarn_->text().contains("possible"));
    put("fans/pwm1_enable", "0");
    h.refreshDevice();
    CHECK(h.fansMaxMode() && h.fullSpeed_->isChecked());
    // Through the firmware: a read that started before a write is dropped, a failed one stays unknown and is retried.
    put("fans/pwm1_enable", "2");
    put("wmae", "0");
    h.fullSpeedWmae_ = true;
    h.wmaeFullSpeed_ = false;
    h.refreshDevice();
    CHECK(until([&] { return !h.fsQueryPending_; }) && h.wmaeFullSpeed_ == false);
    put("wmae", "1");  // Fn key, Windows
    sysinfo::testClock += telemetry::Tick(31000);
    h.refreshDevice();
    CHECK(until([&] { return !h.fsQueryPending_; }) && h.wmaeFullSpeed_ == true && h.fansMaxMode());
    put("delay", "150");
    sysinfo::testClock += telemetry::Tick(31000);
    h.queryFullSpeed();
    h.setDevice("fan_fullspeed", "0");
    CHECK(until([&] { return !h.fsQueryPending_; }) && idle(h) && h.wmaeFullSpeed_ == false);
    QFile::remove(root + "/delay");
    put("wmae", "?");
    sysinfo::testClock += telemetry::Tick(31000);
    h.queryFullSpeed();
    CHECK(until([&] { return !h.fsQueryPending_ && !h.wmaeFullSpeed_; }) && h.fullSpeed_->checkState() == Qt::PartiallyChecked);
    put("wmae", "0");
    sysinfo::testClock += telemetry::Tick(7000);
    h.refreshDevice();
    CHECK(until([&] { return h.wmaeFullSpeed_ == false; }) && h.fullSpeed_->checkState() == Qt::Unchecked);
}

// ── B1: GPU mode ────────────────────────────────────────────────────────────
static void mux() {
    HomeTab h;
    // A row of its own, also on a Legion, where Home has made the real one.
    auto *box = h.gpuMode_ = new QComboBox(&h);
    box->addItem("Hybrid", "hybrid");
    box->addItem("dGPU", "dgpu");
    const auto read = [&] {
        h.readGpuMode();
        CHECK(!box->isEnabled());
        const auto gen = h.gpuModeReadGen_;
        CHECK(until([&] { return count("op") > 0 && privileged::activeOperations().isEmpty(); }) && gen == h.gpuModeReadGen_);
        writes();
    };
    put("mux.json", R"({"ok":true,"supported":true,"active":"dgpu","next_boot":"hybrid","reboot_pending":true})");
    read();
    CHECK(box->isEnabled() && box->currentData() == "hybrid" && box->currentText().contains("after reboot"));
    for (const char *bad : {R"({"ok":false,"error":"denied"})", R"({"ok":true,"supported":true,"active":"both","next_boot":"dgpu"})",
                            R"({"ok":true,"supported":false})"}) {
        put("mux.json", bad);
        read();
        CHECK(!box->isEnabled() && box->currentIndex() == -1);
        CHECK(h.gpuModeRead_ == QByteArray(bad).contains("false}"));  // unsupported is final, a failure is read again
    }
}

// ── B2: the profile shown is the profile read back ──────────────────────────
static void profile() {
    HomeTab h;
    QStringList changed;
    QObject::connect(&h, &HomeTab::profileChanged, [&](const QString &p) { changed << p; });
    const auto apply = [&](const char *settle) {
        put("settle", settle);
        changed.clear();
        h.applyProfile("performance");
        CHECK(until([&] { return !h.applying_; }));
        wait(20);
        QStringList on;
        for (auto it = h.buttons_.cbegin(); it != h.buttons_.cend(); ++it) if (it.value()->isChecked()) on << it.key();
        return on;
    };
    CHECK(apply("low-power") == QStringList{"low-power"} && changed == QStringList{"low-power"} && h.status_->text().contains("settled"));
    CHECK(apply("performance") == QStringList{"performance"} && changed == QStringList{"performance"});
    // A profile change drops the firmware targets that belonged to the old one, also those still being read.
    h.fwLimits_ = {{"cpu_temp", 80}};
    const auto gen = h.fwLimitsGen_;
    Q_EMIT pp::Watcher::instance().changed("balanced");
    CHECK(h.fwLimits_.isEmpty() && h.fwLimitsGen_ == gen + 1);
    if (!QFile::exists("/sys/firmware/acpi/platform_profile")) {
        CHECK(apply("?").isEmpty() && changed.isEmpty() && h.status_->text().contains("unknown"));
        CHECK(!h.medalName_ || h.medalName_->text() == "—");
    }
}

// ── B3: firmware switches ───────────────────────────────────────────────────
static void toggles() {
    HomeTab h;
    auto *box = new QCheckBox(&h);
    h.firmwareToggles_.insert("fnq_custom", box);
    put("toggles.json", R"({"ok":true,"toggles":{"fnq_custom":true}})");
    h.refreshFirmwareToggles();
    wait(50);
    CHECK(count("wmae_toggle") == 0);  // hidden
    h.show();
    h.live_->stop();
    CHECK(until([&] { return onscreen::visible(&h) && !h.firmwareToggleReadPending_; }));  // showing it starts a read
    const auto poll = [&] {
        sysinfo::testClock += telemetry::Tick(31000);
        h.refreshFirmwareToggles();
        return until([&] { return !h.firmwareToggleReadPending_; });
    };
    CHECK(poll() && box->checkState() == Qt::Checked);
    put("toggles.json", R"({"ok":true,"toggles":{"fnq_custom":false}})");
    const int asked = count("wmae_toggle");
    h.refreshFirmwareToggles();  // not before its time
    CHECK(!h.firmwareToggleReadPending_ && count("wmae_toggle") == asked);
    CHECK(poll() && box->checkState() == Qt::Unchecked);
    for (const char *bad : {R"({"ok":true,"toggles":{}})", R"({"ok":false})", R"({"ok":true,"toggles":{"fnq_custom":1}})"}) {
        put("toggles.json", bad);
        CHECK(poll() && box->checkState() == Qt::PartiallyChecked);
    }
    // A poll that began before a click must not undo it.
    put("toggles.json", R"({"ok":true,"toggles":{"fnq_custom":false}})");
    sysinfo::testClock += telemetry::Tick(31000);
    h.refreshFirmwareToggles();
    CHECK(h.firmwareToggleReadPending_);
    ++h.firmwareToggleGen_;
    box->setTristate(false);
    box->setChecked(true);
    CHECK(until([&] { return !h.firmwareToggleReadPending_; }) && box->isChecked());
    testSilentAccess = false;
    sysinfo::testClock += telemetry::Tick(31000);
    h.refreshFirmwareToggles();
    CHECK(!h.firmwareToggleReadPending_);
}

// ── B4: nearness to a limit is not a throttling diagnosis ───────────────────
static void limiter() {
    HomeTab h;
    h.updateLimiter(50., 40.);
    CHECK(h.limiterText_.isEmpty());  // no targets known
    h.fwLimits_ = {{"cpu_temp", 95}}; h.fwLimitsAt_ = sysinfo::testClock.count();
    h.updateLimiter({}, 40.);
    CHECK(h.limiterText_.isEmpty());  // nothing was compared
    h.updateLimiter(50., 40.);
    CHECK(h.limiterText_.contains("Available readings") && h.limiterTone_ == "muted");
    h.updateLimiter(94., {});
    CHECK(h.limiterText_.contains("95") && h.limiterText_.contains("not a throttling diagnosis") && h.limiterTone_ == "warn");
    h.fwLimits_["ppt_pl1_spl"] = 100;
    h.updateLimiter(50., 96.);
    CHECK(h.limiterText_.contains("PL1") && !h.limiterText_.contains("temperature target"));
    // D2: a new message ends the countdown of the one before.
    h.showStatus("short", 60);
    h.showStatus("stays", 0);
    wait(150);
    CHECK(h.status_->text() == "stays" && h.status_->toolTip() == "stays");
    h.showStatus("goes", 40);
    wait(150);
    CHECK(h.status_->text().isEmpty() && h.status_->toolTip().isEmpty());
}

// ── A6, D1: leaving Centurion, and the Health chip ──────────────────────────
static void window() {
    MainWindow w;
    wait(200);
    unlockGui();
    HomeTab &h = *w.home_;
    if (w.expBar_) {
        auto *chip = w.expBar_->healthChip();
        for (int level : {2, 0}) {
            w.syncHealthChip(level);
            CHECK(!chip->isHidden());
            w.syncHealthChip(-1);
            CHECK(chip->isHidden());
            theme::apply(*qApp);
            wait(50);
            CHECK(chip->isHidden());
        }
    }
    CHECK(idle(h));
    /// Answers the exit question with the button named `text`; reports the buttons it had.
    const auto quit = [&](const char *text, QStringList *seen = nullptr) {
        QTimer answer;
        bool asked = false;
        QObject::connect(&answer, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            asked = true;
            CHECK(box->objectName() == "guardedFans");
            QAbstractButton *pick = nullptr;
            for (auto *b : box->buttons()) {
                if (seen) *seen << b->text().remove('&');
                if (b->text().remove('&') == QLatin1String(text)) pick = b;
            }
            CHECK(pick);
            answer.stop();
            pick->click();
        });
        answer.start(20);
        const bool leaves = w.canQuit();
        return std::pair(asked, leaves);
    };
    CHECK(quit("") == std::pair(false, true));
    writes();
    armLow(h);
    QStringList seen;
    CHECK(quit("Cancel", &seen) == std::pair(true, false) && writes().isEmpty() && !h.fanRecovery_);
    CHECK(!seen.contains("Exit anyway"));
    CHECK(quit("Yes") == std::pair(true, false) && h.fanRecovery_ && idle(h) && !h.fanRecovery_);
    CHECK(quit("") == std::pair(false, true));
    // Firmware that never confirms Auto does not hold the application for good.
    armLow(h);
    put("refuse", "fan1_target");
    CHECK(quit("Yes") == std::pair(true, false) && idle(h) && h.fanRecovery_);
    CHECK(quit("Cancel") == std::pair(true, false));
    CHECK(quit("Exit anyway") == std::pair(true, true));

    // The end of the session asks nobody: a fixed speed goes back to Auto, and the exit waits for the firmware.
    const auto targetsAre = [](const char *v) { return get("fans/fan1_target") == v && get("fans/fan2_target") == v; };
    reset(h);
    CHECK(w.prepareForSignalExit() && writes().isEmpty());  // nothing fixed: nothing written, no wait
    {   // A firmware update being written holds the exit until it ends.
        QProcess update(&w);
        update.setObjectName("firmwareUpdateProcess");
        update.start("sleep", {"60"});
        CHECK(update.waitForStarted());
        CHECK(w.activeOperations().contains("Firmware update") && !w.prepareForSignalExit());
        update.kill();
        CHECK(update.waitForFinished());
        CHECK(!w.activeOperations().contains("Firmware update") && w.prepareForSignalExit());
    }
    w.fanReturn_.reset();
    armLow(h);
    CHECK(!w.prepareForSignalExit() && !w.prepareForSignalExit());
    CHECK(until([&] { return w.prepareForSignalExit(); }) && !w.fanReturn_->hasExpired());
    CHECK(targetsAre("0") && !h.hasGuardedFans());
    CHECK(writes().count("fan1_target=0") == 1);  // asked for once
    // Firmware that refuses, or a helper that never answers, does not hold the logout.
    w.fanReturn_.reset();
    armLow(h);
    put("refuse", "fan1_target");
    CHECK(until([&] { return w.prepareForSignalExit(); }) && !w.fanReturn_->hasExpired() && h.fanRecovery_);
    CHECK(quit("") == std::pair(false, true));
    reset(h);
    w.fanReturn_.reset();
    armLow(h);
    put("delay", "7000");
    int woken = 0;
    const auto listening = QObject::connect(&operations::events(), &operations::Events::changed, &w, [&] { woken += w.fanReturn_ && w.fanReturn_->hasExpired(); });
    QElapsedTimer held;
    held.start();
    CHECK(!w.prepareForSignalExit() && until([&] { return woken > 0; }) && w.prepareForSignalExit() && held.elapsed() < 6500);
    QObject::disconnect(listening);
    CHECK(h.fanBusy() && quit("") == std::pair(false, true));  // after the wait nothing is asked: nobody is there to answer
    QFile::remove(root + "/delay");
    CHECK(idle(h));
    // No password prompt nobody can answer.
    reset(h);
    w.fanReturn_.reset();
    armLow(h);
    testSilentAccess = false;
    CHECK(w.prepareForSignalExit() && writes().isEmpty() && !h.fanRecovery_);
    CHECK(quit("") == std::pair(false, true));
    testSilentAccess = true;
    // Announced by a session manager: the way out waits for the writes. Last, it ends the event loop.
    reset(h);
    w.fanReturn_.reset();
    armLow(h);
    put("delay", "300");
    w.prepareForSessionEnd();
    QTimer::singleShot(0, qApp, &QCoreApplication::quit);
    QApplication::exec();
    CHECK(targetsAre("0") && !h.hasGuardedFans());
}

// ── The watch that outlives the GUI: held while a fixed speed is guarded ────
static void watch() {
    auto h = std::make_unique<HomeTab>();
    unlockGui();
    cpuTemp(50);
    const auto log = [] { return get("watch.log").replace('\n', ' '); };
    armLow(*h);
    CHECK(until([&] { return log() == "armed"; }));
    h->refreshDevice();  // one watch, however often the target is read
    targets("0", "0");
    h->refreshDevice();
    CHECK(!h->fanWatch_ && until([&] { return log() == "armed released"; }));
    // The tab goes without a verified Auto: the pipe closes with no release, as at a crash.
    QFile::remove(root + "/watch.log");
    armLow(*h);
    CHECK(until([&] { return log() == "armed"; }));
    h.reset();
    CHECK(until([&] { return log() == "armed lost"; }));
    // Refused: said once, not started again at every read-back.
    QFile::remove(root + "/watch.log");
    put("watch.refuse", "1");
    targets("0", "0");
    HomeTab again;
    armLow(again);
    CHECK(until([&] { return again.fanWatchFailed_ && !again.fanWatch_; }));
    again.refreshDevice();
    wait(200);
    CHECK(log() == "armed");
}

// ── C: rows, limits and the sensor stream around the guard ──────────────────
static void streams() {
    HomeTab h;
    unlockGui();
    // The tray shows what the hardware holds, also when Home has not read it for a while.
    targets("1500", "0");
    h.refreshDevice();
    CHECK(h.fanInfo(true)[0].target == 1500);
    targets("1700", "0");
    CHECK(h.fanInfo(true)[0].target == 1500 && h.fanInfo()[0].target == 1700);
    sysinfo::testClock += telemetry::Tick(60000);
    CHECK(h.fanInfo(true)[0].target == 1700);
    // The limits stay on screen until the sweep after their 15 s has read them again.
    h.fwLimits_ = {{"cpu_temp", 80}};
    const auto shown = [&](int age) {
        h.fwLimitsAt_ = sysinfo::testClock.count() - age;
        h.updateLimiter(79., {});
        return !h.limiterText_.isEmpty();
    };
    CHECK(shown(0) && shown(25000) && !shown(30000));
    // A sensor or a policy domain that is gone leaves no old value; both stand in one row per die.
    const HomeTab::LiveRow *temps = nullptr;
    for (const auto &row : h.liveRows_) if (row.metric == sysinfo::PresentationMetric::CpuTemp && row.show) temps = &row;
    CHECK(temps);
    temps->show("68 °C  ·  CCD1 62°C  ·  CCD2 55°C");
    CHECK(h.ccdRows_.value("CCD0").temp->text() == "62 °C" && h.ccdRows_.value("CCD1").temp->text() == "55 °C");
    temps->show("68 °C  ·  CCD1 63°C");
    CHECK(h.ccdRows_.value("CCD0").temp->text() == "63 °C" && h.ccdRows_.value("CCD1").temp->text() == "—");
    // Firmware that never answers is left alone; one that did is tried again. A refused password is not asked for twice.
    h.ecStreamFailed(true); h.ecStreamFailed(true);
    CHECK(!h.ecGaveUp_ && h.ecRetryAt_ > sysinfo::testClock.count());
    h.ecStreamFailed(true);
    CHECK(h.ecGaveUp_);
    h.ecGaveUp_ = false; h.ecWorked_ = true;
    for (int i = 0; i < 9; ++i) h.ecStreamFailed(true);
    CHECK(!h.ecGaveUp_ && h.ecRetryAt_ <= sysinfo::testClock.count() + 120000);
    testSilentAccess = false;
    h.ecStreamFailed(false);
    CHECK(!h.ecGaveUp_);
    h.ecStreamFailed(true);
    CHECK(h.ecGaveUp_);
}

// ── the firmware targets stay fresh for the guard while nobody looks at Home ──
static void hiddenlimits() {
    static std::atomic<int> reads{}, target{80};
    testFirmware = [] { ++reads; return QHash<QString, int>{{"cpu_temp", target}}; };
    HomeTab h;  // never shown
    unlockGui();
    const auto settled = [&] { return until([&] { return !h.guardLimitsBusy_; }); };
    armLow(h);
    cpuTemp(60);
    // One minute of checks: at each of them the targets are young enough to count.
    for (int i = 0; i < 20; ++i) {
        h.checkFanGuard();
        CHECK(settled() && !h.fanRecovery_);
        CHECK(sysinfo::testClock.count() - h.fwLimitsAt_ < 12000);
        sysinfo::testClock += telemetry::Tick(3000);
    }
    CHECK(reads >= 4 && reads <= 8);
    cpuTemp(85);
    h.checkFanGuard();
    CHECK(h.fanRecovery_ && idle(h) && !h.fanRecovery_);
    // A profile change drops what was being read for the old profile.
    reset(h);
    armLow(h);
    cpuTemp(60);
    sysinfo::testClock += telemetry::Tick(20000);
    h.checkFanGuard();
    Q_EMIT pp::Watcher::instance().changed("balanced");
    CHECK(settled() && h.fwLimits_.isEmpty());
    // No fixed speed: nothing is read.
    reset(h);
    const int before = reads;
    sysinfo::testClock += telemetry::Tick(60000);
    h.checkFanGuard();
    CHECK(settled() && reads == before);
}

// ── what the user types and what the fans do are two things ─────────────────
static void draft() {
    HomeTab h;
    unlockGui();
    h.refreshDevice();
    auto &f = h.fans_[0];
    const auto isAuto = [&] { return f.autoBox->isChecked() && !f.target->isEnabled() && !f.set->isEnabled() && f.target->text().isEmpty(); };
    const auto manual = [&](const char *rpm) { return !f.autoBox->isChecked() && f.target->isEnabled() && f.set->isEnabled() && f.target->text() == rpm; };
    const auto now = [&](const char *target) { targets(target, "0"); h.refreshDevice(); };
    CHECK(isAuto());
    // Changed elsewhere, both ways.
    now("2300"); CHECK(manual("2300"));
    now("0"); CHECK(isAuto());
    // Auto unticked, nothing sent yet: the next readings leave it alone.
    f.autoBox->click();
    CHECK(manual("1000"));
    f.target->clearFocus();
    now("0"); CHECK(manual("1000"));
    // The hardware goes elsewhere meanwhile: that is what counts.
    now("2300"); CHECK(manual("2300"));
    now("0"); CHECK(isAuto());
    // Typed over a fixed speed; an unreadable target does not throw it away, Max does.
    now("2300");
    f.target->setFocus();
    f.target->selectAll();
    for (const char c : {'2', '6', '0', '0'}) {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_0 + c - '0', Qt::NoModifier, QString(QLatin1Char(c)));
        QApplication::sendEvent(f.target, &key);
    }
    f.target->clearFocus();
    now("2300"); CHECK(manual("2600"));
    now(""); CHECK(f.autoBox->checkState() == Qt::PartiallyChecked && !f.set->isEnabled());
    now("2300"); CHECK(manual("2600"));
    targets("5000", "5000"); h.refreshDevice(); CHECK(h.fansMaxMode());
    now("2300"); CHECK(manual("2300"));
    // Sent and refused: the speed the fan really has comes back.
    put("ignore", "fan1_target");
    f.target->setText("2600");
    f.set->click();
    CHECK(idle(h) && manual("2300"));
    // The drawing stands for the reading beside it.
    if (f.rotor) {
        CHECK(f.rotor->share_ > 0.3);
        put("fans/fan1_input", "");
        h.refreshDevice();
        CHECK(f.rpm->text() == "— RPM" && f.rotor->share_ == 0);
    }
}

// ── a charge limit that cannot be read is not 50 % ──────────────────────────
static void chargelimit() {
    HomeTab h;
    auto *box = h.chargeLimit_ = new QSpinBox(&h);
    box->setSuffix(" %");
    h.chargeLimitFile_ = root + "/limit";
    const auto shown = [&](const char *raw) { put("limit", raw); h.refreshDevice(); return box->text(); };
    CHECK(shown("") == "Unknown");
    CHECK(shown("80") == "80 %" && box->minimum() == 50);
    CHECK(shown("") == "Unknown");
    CHECK(shown("50") == "50 %");
    h.chargeLimitEdited_ = true;  // typing: the readings wait
    box->setValue(70);
    CHECK(shown("") == "70 %");
}

// ── an unreadable Full Speed is neither on nor off ──────────────────────────
static void unknownturbo() {
    put("platform-profile/platform-profile-0/profile", "custom");
    HomeTab h;
    unlockGui();
    put("fans/pwm1_enable", "0");
    h.refreshDevice();
    CHECK(h.fansMaxMode() && h.fullSpeedOn_ == true && h.fans_[0].maxBox->toolTip().contains("Full Speed"));
    put("fans/pwm1_enable", "7");
    h.refreshDevice();
    CHECK(!h.fansMaxMode() && !h.fullSpeedOn_ && !h.fans_[0].maxBox->toolTip().contains("Full Speed"));
    // A fixed speed clears what may be on, and leaves alone what is off.
    writes();
    h.setFanTarget("fan1_target", 3000);
    CHECK(idle(h) && writes() == QStringList({"fan_fullspeed=0", "fan1_target=3000"}) && h.fullSpeedOn_ == false);
    h.setFanTarget("fan1_target", 3100);
    CHECK(idle(h) && writes() == QStringList{"fan1_target=3100"});
}

// ── iGPU mode, Over Drive, Bring NVIDIA back ────────────────────────────────
static void panel() {
    HomeTab h;
    unlockGui();
    h.igpuLabel_ = new QLabel(&h);
    auto *ig = h.igpuMode_ = new QComboBox(&h);
    for (int i = 0; i < 3; ++i) ig->addItem(QString::number(i), i);
    auto *od = h.panelOd_ = new QCheckBox(&h);
    auto *back = h.dgpuBack_ = new QPushButton(&h);
    for (QWidget *w : {static_cast<QWidget *>(h.igpuLabel_), static_cast<QWidget *>(ig), static_cast<QWidget *>(od), static_cast<QWidget *>(back)}) w->hide();
    h.syncPanelLock();
    const auto asked = [](const char *op) { return get("requests.jsonl").count(QByteArray("\"op\":\"") + op + '"'); };
    const auto quiet = [&] { return until([&] { return !h.panelReadPending_ && privileged::activeOperations().isEmpty()
        && !ig->property("writePending").toBool() && !back->property("writePending").toBool() && !od->property("writePending").toBool(); }); };
    const auto state = [&](const char *json) { put("panel_extras.json", json); };
    // Presses the button on every message box that comes, and counts them.
    QTimer answer;
    int boxes = 0;
    auto press = QMessageBox::Close;
    QObject::connect(&answer, &QTimer::timeout, [&] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) return;
        ++boxes;
        auto *b = box->button(press) ? box->button(press) : box->button(QMessageBox::Ok);
        CHECK(b);
        if (press == QMessageBox::Retry) { put("dgpu_restore.json", R"({"ok":true})"); press = QMessageBox::Close; }
        b->click();
    });
    answer.start(20);

    // The first read fails: nothing is offered. The next time Home is shown it is tried again.
    state(R"({"ok":false,"error":"busy"})");
    h.readPanelExtras(true);
    CHECK(quiet() && ig->isHidden() && od->isHidden());
    state(R"({"ok":true,"od_supported":true,"od":false,"igpu_supported":true,"igpu_mode":0})");
    h.show();
    h.live_->stop();
    CHECK(quiet() && !ig->isHidden() && ig->currentIndex() == 0 && !od->isHidden() && !od->isChecked() && HomeTab::panelOdSupported() == true);
    // Changed elsewhere while Home was hidden, or while the machine slept.
    state(R"({"ok":true,"od_supported":true,"od":true,"igpu_supported":true,"igpu_mode":2})");
    h.hide(); h.show(); h.live_->stop();
    CHECK(quiet() && ig->currentIndex() == 2 && od->isChecked());
    CHECK(until([&] { return onscreen::visible(&h); }));
    h.onCameraPrepareForSleep(true);
    state(R"({"ok":true,"od_supported":true,"od":false,"igpu_supported":true,"igpu_mode":0})");
    h.onCameraPrepareForSleep(false);
    CHECK(quiet() && ig->currentIndex() == 0 && !od->isChecked());
    // Unreadable later: unknown, and the Scenes tab keeps its row.
    state(R"({"ok":true,"od_supported":false,"od":null,"igpu_supported":true,"igpu_mode":null})");
    h.readPanelExtras();
    CHECK(quiet() && ig->currentIndex() == -1 && od->checkState() == Qt::PartiallyChecked && HomeTab::panelOdSupported() == true);
    // Never a password for a read nobody asked for.
    testSilentAccess = false;
    h.readPanelExtras();
    CHECK(!h.panelReadPending_);
    testSilentAccess = true;
    state(R"({"ok":true,"od_supported":true,"od":false,"igpu_supported":true,"igpu_mode":0})");
    h.readPanelExtras();
    CHECK(quiet() && ig->currentIndex() == 0);

    // One write at a time, and a read that began before it does not undo it.
    put("delay", "150");
    put("set_igpu_mode.json", R"({"ok":true})");
    writes();
    h.readPanelExtras();
    state(R"({"ok":true,"od_supported":true,"od":false,"igpu_supported":true,"igpu_mode":2})");
    ig->setCurrentIndex(2);
    h.setIgpuMode(2, false);
    CHECK(!ig->isEnabled() && !back->isEnabled());
    ig->setCurrentIndex(1);
    h.setIgpuMode(1, false);
    CHECK(ig->currentIndex() == 0);
    h.syncPanelLock();
    CHECK(!ig->isEnabled());
    CHECK(quiet() && asked("set_igpu_mode") == 1 && ig->currentIndex() == 2 && ig->isEnabled() && back->isEnabled());
    // Refused: the mode that is in force stays.
    put("set_igpu_mode.json", R"({"ok":false,"error":"no"})");
    ig->setCurrentIndex(1);
    h.setIgpuMode(1, false);
    CHECK(quiet() && boxes == 1 && ig->currentIndex() == 2 && ig->isEnabled());

    // Back to Default, but the card does not come back: said, and tried again on request.
    int restored = 0;
    QObject::connect(&h, &HomeTab::dgpuRestored, [&] { ++restored; });
    put("set_igpu_mode.json", R"({"ok":true})");
    put("dgpu_restore.json", R"({"ok":false,"error":"PCI rescan was refused"})");
    boxes = 0;
    writes();
    ig->setCurrentIndex(0);
    h.setIgpuMode(0, false);
    CHECK(until([&] { return boxes == 1; }) && quiet() && restored == 0 && asked("dgpu_restore") == 1 && ig->currentIndex() == 0);
    press = QMessageBox::Retry;
    h.restoreDgpu(false);
    CHECK(until([&] { return restored == 1; }) && quiet() && boxes == 2 && asked("dgpu_restore") == 3 && back->isEnabled());
    // A refused Over Drive goes back to what it was.
    put("set_panel_od.json", R"({"ok":false,"error":"no"})");
    od->setChecked(true);
    h.setPanelOd(true);
    CHECK(!od->isEnabled() && until([&] { return boxes == 3; }) && quiet() && !od->isChecked() && od->isEnabled());
}

/// Misc: the drive under watch stays chosen, and a late reading of an observation does not replace a later one's report.
static void misc() {
    TestingPage page;
    unlockGui();
    page.show();
    auto *drives = page.nvmeDrive_;
    drives->clear();
    for (const char *name : {"nvme98", "nvme99"}) drives->addItem(name, name);
    drives->setCurrentIndex(1);
    page.updateControls();
    CHECK(drives->isEnabled());
    page.startNvmeWatch(false);
    CHECK(page.nvmeWatch_ && page.nvmeWatch_->name == "nvme99" && !drives->isEnabled());
    page.hide();
    page.show(); // reads the drives again
    CHECK(drives->currentData() == "nvme99" && !drives->isEnabled());
    page.endNvmeWatch();
    CHECK(until([&] { return !page.nvmeBusy_; }) && drives->isEnabled());

    const auto asked = [] { return get("requests.jsonl").count("limit_sources"); };
    const auto observe = [&] {
        page.startWatch();
        CHECK(page.watch_ && until([&] { return page.watch_->log().samples() > 0; }));
    };
    observe();
    CHECK(until([&] { return asked() == 1; }));
    put("delay", "2500");
    page.watch_->stop(); // its closing reading comes late
    CHECK(until([&] { return asked() == 2; }));
    put("delay", "0");
    observe();
    unlock::Manager::instance().unlocked_ = false; // no closing reading of its own
    page.watch_->stop();
    diag::Report later;
    later.code = "later";
    page.showReport(TestingPage::Limits, later);
    QElapsedTimer t;
    t.start();
    until([&] { return t.elapsed() > 4000; });
    CHECK(page.panes_[TestingPage::Limits].view->report().code == "later");
}

int homeGuardTest(int argc, char **argv) {
    const QByteArray test = argc > 2 ? argv[2] : "";
    QTemporaryDir dir;
    CHECK(dir.isValid());
    root = dir.path();
    qputenv("CENTURION_GUARD_TEST_ROOT", root.toUtf8());
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    QDir().mkpath(root + "/run/centurion");
    QFile::setPermissions(root + "/run", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    for (const auto &[var, sub] : {std::pair{"XDG_RUNTIME_DIR", "/run"}, {"XDG_CONFIG_HOME", "/config"}, {"XDG_STATE_HOME", "/state"},
                                   {"XDG_CACHE_HOME", "/cache"}, {"XDG_DATA_HOME", "/data"}, {"HOME", "/home"}})
        qputenv(var, (root + sub).toUtf8());
    pp::testClassDir = root + "/platform-profile";
    put("platform-profile/platform-profile-0/name", "lenovo-wmi-gamezone");
    put("platform-profile/platform-profile-0/choices", "low-power balanced performance custom");
    put("platform-profile/platform-profile-0/profile", "balanced");
    put("hwmon/hwmon0/name", "k10temp");
    cpuTemp(50);
    sysinfo::testHwmon = root + "/hwmon";
    testFanHwmon = root + "/fans";
    for (const char *n : {"1", "2"}) {
        const QString fan = QStringLiteral("fans/fan") + n;
        put(fan + "_target", "0");
        put(fan + "_input", "2000");
        put(fan + "_min", "1000");
        put(fan + "_max", "5000");
    }
    put("fans/pwm1_enable", "2");
    testDeviceReads = true;
    testSilentAccess = true;
    testNvidiaPci = QString("");
    testFirmware = [] { return QHash<QString, int>(); };
    testOverviewGpu = [] { return false; };
    testOverviewHelper = [](const QJsonObject &, const userhelper::Callback &) {};
    QApplication app(argc, argv);
    theme::load();
    theme::apply(app);
    static const struct { const char *name; void (*run)(); } SCENARIOS[] = {
        {"sensors", sensors}, {"recovery", recovery}, {"fans", fans}, {"fullspeed", fullspeed}, {"mux", mux},
        {"profile", profile}, {"toggles", toggles}, {"limiter", limiter}, {"window", window}, {"streams", streams},
        {"hiddenlimits", hiddenlimits}, {"draft", draft}, {"chargelimit", chargelimit}, {"unknownturbo", unknownturbo}, {"panel", panel}, {"misc", misc}, {"watch", watch}};
    for (const auto &s : SCENARIOS) if (test == s.name) { s.run(); std::fflush(nullptr); ::_exit(0); }
    std::fprintf(stderr, "no such scenario\n");
    return 1;
}
