// The real SceneEngine and ScenesTab against a fake helper and platform profile, one scenario per process
// (centurion-hometab-test --scenes NAME). Built with -fno-access-control: the scenarios read engine state directly.
// The test binary is its own pkexec (CENTURION_PRIVILEGED_FIXTURE): started with a helper path it plays the helper.
#include "../src/bundle.h"
#include "../src/cpustressbox.h"
#include "../src/diagsources.h"
#include "../src/dials.h"
#include "../src/mainwindow.h"
#include "../src/lightingaccess.h"
#include "../src/notify.h"
#include "../src/nvidiatab.h"
#include "../src/optimizetab.h"
#include "../src/fwattrtab.h"
#include "../src/platformprofile.h"
#include "../src/presetapprovals.h"
#include "../src/privileged.h"
#include "../src/reactivelighting.h"
#include "../src/ryzenadvanced.h"
#include "../src/ryzentab.h"
#include "../src/sceneicons.h"
#include "../src/scenes.h"
#include "../src/sceneoptionsdialog.h"
#include "../src/scenerulesdialog.h"
#include "../src/scenestab.h"
#include "../src/smutelemetrytab.h"
#include "../src/theme.h"
#include "../src/tray.h"
#include "../src/trayicons.h"
#include "../src/traymenu.h"
#include "../src/trialbar.h"
#include "../src/unlock.h"
#include "../src/userhelper.h"

#include <QDBusMessage>
#include <QtWidgets>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace sysinfo { extern QString testPower; }
namespace pp { extern QString testClassDir, testTlpRoot; }
extern QString fwattrTestWmiDevices, fwattrTestMachine;
extern QString ryzenTestDriver;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::fflush(nullptr); ::_exit(1); } } while (false)

static QString root;
// The window's Overview page refreshes itself in a longer test: no GPU, no helper (hometab_test.cpp).
extern std::function<bool()> testOverviewGpu;
extern std::optional<QString> testNvidiaPci;
extern std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;

static void put(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly) && f.write(data) == data.size());
}
static QByteArray get(const QString &path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }
static QString profileFile() { return root + "/platform-profile/platform-profile-0/profile"; }
static QString profile() { return QString::fromUtf8(get(profileFile())).trimmed(); }
static QString stateFile() { return root + "/run/centurion/scene.json"; }
static QJsonObject state() { return QJsonDocument::fromJson(get(stateFile())).object(); }
static void scene(const QString &name, const char *json) { put(scenes::dir() + '/' + name + ".json", json); }

static void wait(int ms) { QEventLoop l; QTimer::singleShot(ms, &l, &QEventLoop::quit); l.exec(); }
static void idle(const SceneEngine &e) {
    QElapsedTimer t;
    t.start();
    do wait(50); while (e.busy_ && t.elapsed() < 15000);
    CHECK(!e.busy_);
}
/// Until the tab's status line says `text`: a helper's answer takes longer on a loaded machine.
static void status(const QLabel *line, const char *text) {
    QElapsedTimer t;
    t.start();
    do wait(50); while (!line->text().contains(text) && t.elapsed() < 15000);
}
/// Outcome of a step of the last apply; empty = the step was not part of it.
static QString step(const SceneEngine &e, const char *name) {
    for (const auto &c : e.lastComponents().items()) if (c.step == name) return QString::fromStdString(c.state);
    return {};
}
static int lockFile(const char *name) {
    const int fd = ::open((root + "/run/centurion/" + name).toUtf8().constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    CHECK(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0);
    return fd;
}

struct NvidiaTabTestAccess {
    NvidiaTab &t;
    void kept() { t.managedTrialKept_ = true; }  // what checkTrialResult() sets for a journal that says "kept"
    void keepPressed() { t.keepPressedAt_ = TrialBar::nowMs(); }
};

/// Requests the fake `helper` received so far, oldest first.
static QList<QJsonObject> requests(const char *helper) {
    QList<QJsonObject> out;
    for (const auto &line : get(root + "/requests.jsonl").split('\n')) {
        const auto o = QJsonDocument::fromJson(line).object();
        if (o.value("helper").toString() == QLatin1String(helper)) out << o.value("request").toObject();
    }
    return out;
}
/// Calls `act` with every window that is modal while `open` runs, until `open` returns.
template <class Open, class Act> static void withDialog(Open open, Act act) {
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {  // deferred: `act` may open a window of its own, which needs this timer again
        QTimer::singleShot(0, &poll, [&] { if (auto *w = QApplication::activeModalWidget()) act(w); });
    });
    poll.start(20);
    open();
}
template <class T> static T *child(QWidget *parent, const char *text) {
    for (auto *w : parent->findChildren<T *>()) if (w->text() == QString::fromUtf8(text)) return w;
    return nullptr;
}
/// Marks what went through tr(): the rest of a page cannot be translated.
struct MarkTranslator : QTranslator {
    bool isEmpty() const override { return false; }
    QString translate(const char *, const char *source, const char *, int) const override { return QStringLiteral("¤") + QString::fromUtf8(source); }
};

/// The tray's notifier without a bus: what it was asked to show.
struct SentNotifier final : Notifier {
    struct Sent { QString title, body; bool picture; int buttons; };
    QList<Sent> sent;
    QList<uint> closed;
    void post(const QDBusMessage &m, std::function<void(const QString &, uint)> reply) override {
        const auto a = m.arguments();
        sent.append({a.at(3).toString(), a.at(4).toString(), a.at(6).toMap().contains("image-data"), int(a.at(5).toStringList().size() / 2)});
        reply(":1.1", uint(sent.size()));
    }
    void close(const QString &, uint id) override { closed << id; }
};

int sceneTestHelper(int, char **argv) {
    const QString dir = qEnvironmentVariable("CENTURION_SCENE_TEST_ROOT");
    if (dir.isEmpty()) return 1;  // another mode of this test binary: no helper there
    root = dir;
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) return 1;
    const auto request = QJsonDocument::fromJson(in.readLine()).object();
    const QString helper = QFileInfo(QString::fromLocal8Bit(argv[1])).fileName();
    QFile log(dir + "/requests.jsonl");
    if (log.open(QIODevice::Append))
        log.write(QJsonDocument(QJsonObject{{"helper", helper}, {"request", request}}).toJson(QJsonDocument::Compact) + '\n');
    QJsonObject reply{{"ok", true}};
    if (request.value("device").toString() == "kbd_backlight") reply = {{"ok", false}, {"error", "no such light"}};
    if (request.value("fan_table").toString() == "get") {
        ::usleep(300000);
        reply["levels"] = QJsonArray{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    }
    if (request.value("fan_fullspeed").toString() == "get") ::usleep(300000);
    if (helper == "legion-profile-helper" && request.contains("profile")) {
        put(profileFile(), request.value("profile").toString().toUtf8());
        reply["effective"] = request.value("profile");
        reply["verified"] = true;
    }
    // As tune-helper: a held session refuses a scene's preset until its owner releases it.
    const QString session = dir + "/tune-session";
    if (request.value("op").toString() == "release") QFile::remove(session);
    if (request.value("op").toString() == "apply_scene_preset" && QFile::exists(session))
        reply = {{"ok", false}, {"applied", false}, {"game_active", true}, {"error", "game mode is active"}};
    if (helper == "tune-helper" && request.value("op").toString() == "scene_command") {
        const QString approved = dir + "/approved/" + QString::fromLatin1(request.value("command").toString().toUtf8().toHex());
        if (request.value("approve").toBool()) put(approved, "1");
        else if (!QFile::exists(approved)) reply = {{"ok", false}, {"error", "not approved"}, {"scene_approval_required", true}};
    }
    // The simulated SMU: curve.json is what it runs with; curve-slow holds a write back until the test removes it.
    if (request.value("op").toString() == "read_curve")
        reply = {{"ok", true}, {"live_readback", true}, {"offsets", QJsonDocument::fromJson(get(dir + "/curve.json")).object()}};
    if (request.value("op").toString().startsWith("set_co"))
        for (int i = 0; i < 500 && QFile::exists(dir + "/curve-slow"); ++i) ::usleep(20000);
    // As unlock.rs: an approval covers the exact request without its routing flags.
    const auto record = [&](QJsonObject payload) {
        for (const char *flag : {"scene", "approve", "hold"}) payload.remove(QLatin1String(flag));
        const auto bytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        return dir + "/payloads/" + QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    };
    if (request.value("approve").toBool()) put(record(request), "1");
    if (request.value("op").toString() == "scene_approvals") {
        QJsonArray approved;
        for (const auto &payload : request.value("payloads").toArray()) approved << QFile::exists(record(payload.toObject()));
        reply["approved"] = approved;
        reply["pin_set"] = true;
    }
    std::puts(QJsonDocument(reply).toJson(QJsonDocument::Compact).constData());
    return 0;
}

int sceneEngineTest(int argc, char **argv) {
    const QByteArray test = argc > 2 ? argv[2] : "";
    if (qgetenv("CENTURION_UI") == "classic") theme::offerClassicLayout();
    QTemporaryDir dir;
    CHECK(dir.isValid());
    root = dir.path();
    QDir().mkpath(root + "/run/centurion");
    QFile::setPermissions(root + "/run", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("CENTURION_SCENE_TEST_ROOT", root.toUtf8());
    pp::testClassDir = root + "/platform-profile";
    pp::testTlpRoot = root;  // no TLP there
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    for (const auto &[var, sub] : {std::pair{"XDG_RUNTIME_DIR", "/run"}, {"XDG_CONFIG_HOME", "/config"}, {"XDG_STATE_HOME", "/state"},
                                   {"XDG_CACHE_HOME", "/cache"}, {"XDG_DATA_HOME", "/data"}, {"HOME", "/home"}})
        qputenv(var, (root + sub).toUtf8());
    put(root + "/platform-profile/platform-profile-0/name", "lenovo-wmi-gamezone");
    put(root + "/platform-profile/platform-profile-0/choices", "low-power balanced performance custom");
    put(profileFile(), "balanced");
    put(root + "/power/ACAD/type", "Mains");
    put(root + "/power/ACAD/online", "1");
    sysinfo::testPower = root + "/power";

    // The scenarios are about a machine without an NVIDIA card or a backlight, on no particular desktop. This one may
    // have all of it, and a scene here must not reach its screen.
    testNvidiaPci = QString();
    qunsetenv("XDG_CURRENT_DESKTOP");
    put(root + "/bin/centurion-display", "#!/bin/sh\nexit 1\n");
    CHECK(QFile::setPermissions(root + "/bin/centurion-display", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    qputenv("PATH", (root + "/bin:").toUtf8() + qgetenv("PATH"));
    CHECK(scenes::displayTool() == root + "/bin/centurion-display");

    testOverviewGpu = [] { return false; };
    testOverviewHelper = [](const QJsonObject &, const userhelper::Callback &) {};
    QApplication app(argc, argv);
    theme::load();
    theme::apply(app);
    scene("A", R"({"platform_profile":"balanced"})");
    scene("B", R"({"platform_profile":"performance"})");
    const QString automation = QFileInfo(scenes::dir()).path() + "/scenes.json";
    if (test == "rule" || test == "tab")
        put(automation, R"({"auto":true,"on_ac":"A","on_battery":"Gone","on_resume":true,"rules":[{"process":"foo","scene":"B","gamemode":false}]})");
    if (test == "source") put(automation, R"({"auto":true,"on_ac":"A","on_battery":"B"})");
    if (test == "limits" || test == "approvals") {  // before the window: its pages look for the firmware attributes
        // PL1 left sysfs and is written over WMI, as is the GPU's cTGP; dgpu_enable is never written.
        const QString attributes = qEnvironmentVariable("CENTURION_FWATTR_BASE");
        CHECK(!attributes.isEmpty() && !attributes.startsWith("/sys"));
        for (const auto &[file, value] : {std::pair{"current_value", "1"}, {"default_value", "1"}, {"min_value", "0"}, {"max_value", "1"},
                                          {"scalar_increment", "1"}, {"display_name", "dGPU"}})
            put(attributes + "/lenovo-wmi-other-0/attributes/dgpu_enable/" + file, value);
        fwattrTestWmiDevices = root + "/wmi";
        fwattrTestMachine = "scene|test";
        QDir().mkpath(fwattrTestWmiDevices + "/DC2A8805-3A8C-41BA-A6F7-092E0089CD3B");
        put(root + "/cache/centurion/fwattr-ranges.json", R"({"_machine":"scene|test","ppt_pl1_spl":{"wmae_verified":true,"min":15,"max":120,"default":55}})");
    }
    MarkTranslator mark;
    if (test == "translate") QCoreApplication::installTranslator(&mark);
    MainWindow window;
    SceneEngine &e = *window.scenes();
    unlock::Manager::instance().unlocked_ = true;
    unlock::Manager::instance().session_ = 1;
    QStringList messages;
    QObject::connect(&e, &SceneEngine::finished, [&](const QString &, bool, const QStringList &log) { messages << log.join(' '); });
    if (test == "stress") {
        // The CPU stress test's own preset gives way to a scene picked by hand; a real game's does not.
        scene("T", R"({"tuning":{"reset":true}})");
        put(root + "/tune-session", "1");
        CpuStressBox box(&window);
        e.apply("T");
        idle(e);
        CHECK(step(e, "Optimizations") == "skipped");
        CHECK(state().value("tuning_deferred").isObject());
        box.presetHeld_ = box.presetApplied_ = true;
        e.apply("T");
        idle(e);
        CHECK(!box.holdsPreset() && !box.presetApplied_);
        CHECK(!QFile::exists(root + "/tune-session"));
        CHECK(!step(e, "Optimizations").isEmpty() && step(e, "Optimizations") != "skipped" && step(e, "Optimizations") != "failed");
        // A brightness that cannot be confirmed (no backlight here) is reported without holding back the GPU curve.
        scene("L", R"({"gpu_curve":{"profile":"UV"},"display":{"brightness":80}})");
        e.apply("L");
        idle(e);
        CHECK(step(e, "Brightness readback") == "failed" && !e.ok_ && !e.recoveryNeeded_);
        CHECK(e.gpuDeferBlocker_.isEmpty());
        CHECK(state().value("gpu_pending").toString() == e.transactionId_);
        return 0;
    }
    wait(200);

    if (test == "lock") {  // SC-02, SC-06
        e.apply("A", "manual");
        idle(e);
        CHECK(!e.lastComponents().items().empty());
        const int fd = lockFile("scene-write.lock");
        QObject context;
        const auto lease = privileged::acquireCoSearchLease(&context);
        int calls = 0;
        QString outcome;
        CHECK(e.applyTracked("B", lease, [&](const QString &o, bool) { ++calls; outcome = o; }));
        wait(100);
        CHECK(messages.last().contains("waiting for another scene operation"));
        QElapsedTimer t;
        t.start();
        while (!calls && t.elapsed() < 10000) wait(50);
        CHECK(calls == 1 && outcome == "failed" && !e.trackedDone_ && !e.trackedCpuLease_ && !e.busy_);
        CHECK(e.lastOutcome() == "rejected" && e.lastComponents().items().empty());  // not the result of the apply before
        ::close(fd);
        privileged::releaseCpuCurveLease(lease);
        e.apply("A", "manual");
        idle(e);
        CHECK(calls == 1 && e.lastOutcome() != "rejected");  // an unrelated apply does not answer the old caller
    } else if (test == "coverify") {  // the read-only scene of CO Search, and the way back from it
        const QString name = scenes::coVerificationName();
        QString why;
        scenes::Scene own;
        own.name = name;
        CHECK(!scenes::save(own, &why) && why.contains("read-only") && !scenes::names().contains(name));
        const auto builtin = scenes::load(name);
        CHECK(builtin && scenes::builtin(name) && scenes::trackable(*builtin) && builtin->platformProfile == "performance");
        const auto before = scenes::captureBefore();
        CHECK(before.known && before.platformProfile == "balanced");
        QStringList announced;
        QObject::connect(&e, &SceneEngine::started, &window, [&](const QString &n) { announced << n; });
        QObject context;
        const auto lease = privileged::acquireCoSearchLease(&context);
        int calls = 0;
        bool good = false;
        const auto done = [&](const QString &, bool ok) { ++calls; good = ok; };
        CHECK(!e.applyTracked("", lease, done, false) && !e.applyTracked("", lease, done, true));  // no scene and nothing to put back
        CHECK(e.applyTracked(name, lease, done, false));
        idle(e);
        CHECK(calls == 1 && good && profile() == "performance" && announced == QStringList{name});
        CHECK(e.applyTracked("", lease, done, true, before));
        idle(e);
        CHECK(calls == 2 && good && profile() == "balanced" && announced == QStringList{name});
        CHECK(state().value("active").toString().isEmpty());
        // A scene that sets the profile itself wins over what was read before.
        CHECK(e.applyTracked("B", lease, done, true, before));
        idle(e);
        CHECK(calls == 3 && good && profile() == "performance");
        // One of that name from an older version stays the user's.
        scene("CO Verification", R"({"platform_profile":"low-power"})");
        CHECK(!scenes::builtin(name) && scenes::load(name)->platformProfile == "low-power");
        privileged::releaseCpuCurveLease(lease);
    } else if (test == "hooks") {  // SC-03, SC-04, SC-19
        scene("A", R"({"platform_profile":"balanced","studio":{"exit":"/bin/true x"}})");
        scene("B", R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"recover":true}})");
        e.apply("A", "dbus");
        idle(e);
        e.apply("B", "manual");
        idle(e);
        CHECK(step(e, "Hook · exit") == "approval_required" && step(e, "GPU curve") == "deferred_pending");
        CHECK(step(e, "Power recovery") == "not_needed" && profile() == "performance" && e.lastOutcome() == "partial");
        put(profileFile(), "balanced");
        scene("B", R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"recover":true,"after":"/nonexistent-program"}})");
        e.apply("B", "manual");
        idle(e);
        CHECK(step(e, "Hook · after") == "failed" && step(e, "GPU curve") == "deferred_pending");
        CHECK(step(e, "Power recovery") == "not_needed" && profile() == "performance");
        scene("B", R"({"platform_profile":"performance","studio":{"failure":"/bin/true f"}})");
        e.apply("B", "manual");
        idle(e);
        CHECK(e.ok_ && step(e, "Hook · failure") == "not_needed" && e.lastOutcome() != "partial");
        // A failing "before" command still stops the scene and runs its recovery.
        put(profileFile(), "balanced");
        scene("B", R"({"platform_profile":"performance","studio":{"recover":true,"before":"/nonexistent-program"}})");
        e.apply("B", "manual");
        idle(e);
        CHECK(!e.ok_ && step(e, "Hook · before") == "failed" && step(e, "Power recovery") != "not_needed");
    } else if (test == "game") {  // SC-07, SC-09
        scene("B", R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"command":"/bin/true c","studio":{"before":"/bin/true b"}})");
        put(stateFile(), R"({"active":"A","game_scene":"A","scene_generation":"g"})");
        e.apply("B", "manual");
        idle(e);
        CHECK(e.ok_ && step(e, "Hook · before") == "returned_ok" && step(e, "Command") == "returned_ok" && profile() == "performance");
        put(stateFile(), "{}");
        e.nextAuto_ = true;
        e.applyScene("B", "automatic");
        e.apply("A", "manual");
        CHECK(e.pending_ == "A");
        const int fd = lockFile("gamemode-start.lock");
        idle(e);
        CHECK(e.pending_.isEmpty() && messages.last().contains("'A' not applied: a game started"));
        ::close(fd);
    } else if (test == "amd") {  // SC-08
        scene("B", R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"amd":"X"}})");
        e.apply("B", "tray");
        idle(e);
        CHECK(step(e, "AMD GPU") == "skipped" && step(e, "GPU curve") == "deferred_pending");
    } else if (test == "gputrial") {  // a trial apply (30 s) outlasts the delay of the scene's GPU curve (20 s)
        if (!window.nvidia_) window.nvidia_ = new NvidiaTab(&window);
        auto *trial = window.nvidia_->findChild<TrialBar *>();
        CHECK(trial);
        scene("B", R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"}})");
        const auto last = [&] { return state().value("gpu_pending").toString(); };
        for (const bool keep : {false, true}) {
            e.apply("B", "manual");
            idle(e);
            CHECK(step(e, "GPU curve") == "deferred_pending" && !last().isEmpty());
            const QString id = last();
            trial->arm([] {});
            for (int i = 0; i < 12; ++i) e.gpuDeferredFire();
            // Still this scene's: neither dropped nor written over the trial.
            CHECK(last() == id && e.gpuDefer_->isActive() && step(e, "GPU curve") == "deferred_pending");
            child<QPushButton>(trial, keep ? "Keep" : "Revert now")->click();
            // The tab learns "kept" from the root trial journal, not from the countdown bar.
            if (keep) NvidiaTabTestAccess{*window.nvidia_}.kept();
            e.gpuDeferredFire();
            // This machine has no NVIDIA card, so the scene's curve ends at that check, unless the trial was kept.
            CHECK(last().isEmpty() && step(e, "GPU curve") == "deferred_skipped");
            CHECK(messages.last().contains("you kept the GPU settings") == keep);
        }
        // Keep before the delay is over: the trial never held the curve back, and still wins over it. The next
        // scene is the later choice: it writes its curve again.
        for (const bool keep : {true, false}) {
            QThread::msleep(5);
            e.apply("B", "manual");
            idle(e);
            CHECK(step(e, "GPU curve") == "deferred_pending");
            if (keep) NvidiaTabTestAccess{*window.nvidia_}.keepPressed();
            e.gpuDeferredFire();
            CHECK(last().isEmpty() && step(e, "GPU curve") == "deferred_skipped");
            CHECK(messages.last().contains("you kept the GPU settings") == keep);
        }
    } else if (test == "gpusleep") {  // D06-01: a GPU that sleeps does not hold back thermal control and rules
        put(root + "/gpu/power/runtime_status", "suspended\n");
        testNvidiaPci = root + "/gpu";
        scene("B", R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"adaptive":true}})");
        const auto pending = [&] { return state().value("gpu_pending").toString(); };
        const auto look = [&](int n) { for (int i = 0; i < n; ++i) { e.gpuDefer_->stop(); e.gpuDeferredFire(); } };  // as its timer does
        e.apply("B", "manual");
        idle(e);
        CHECK(e.operationActive() && !e.policyAllowed());  // the 20 s before the first look
        look(1);
        CHECK(e.gpuDefer_->isActive() && !pending().isEmpty() && !e.operationActive() && e.policyAllowed());
        // A thermal step changes the power profile only: the curve still waits, now for the new apply.
        scenes::Scene delta;
        delta.name = "B";
        delta.platformProfile = "balanced";
        const QString before = e.transactionId_;
        e.nextAuto_ = true;
        e.nextTrigger_ = "thermal adjustment";
        e.start(delta, before);
        idle(e);
        CHECK(profile() == "balanced" && e.transactionId_ != before && pending() == e.transactionId_ && e.gpuDefer_->isActive());
        CHECK(step(e, "GPU curve") == "deferred_pending" && e.gpuDeferProfile_ == "UV" && e.policyAllowed());
        look(60);
        CHECK(!e.gpuDefer_->isActive() && pending().isEmpty() && step(e, "GPU curve") == "deferred_skipped");
        CHECK(state().value("partial").toBool() && e.policyAllowed());
        // A step that failed or was skipped still holds them back.
        scene("B", R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"adaptive":true,"amd":"X"}})");
        e.apply("B", "manual");
        idle(e);
        look(61);
        CHECK(step(e, "GPU curve") == "deferred_skipped" && !e.operationActive() && !e.policyAllowed());
    } else if (test == "policy") {  // SC-05
        scene("B", R"({"platform_profile":"performance","studio":{"adaptive":true}})");
        e.apply("B", "manual");
        idle(e);
        CHECK(e.policyTimer_->isActive());
        const auto external = [&](const char *generation, const char *active, bool complete) {
            auto o = state();
            o["scene_generation"] = generation;
            o["active"] = active;
            o["external_result"] = QJsonObject{{"generation", complete ? generation : "older"}, {"ok", true}};
            put(stateFile(), QJsonDocument(o).toJson());
            e.externalStateChanged();
        };
        external("game", "A", true);
        CHECK(!e.policyTimer_->isActive());
        external("unfinished", "B", false);  // nobody reported this apply as done
        CHECK(!e.policyTimer_->isActive());
        external("post", "B", true);
        CHECK(e.policyTimer_->isActive() && e.active() == "B" && e.activeStudio_.value("adaptive").toBool());
        SceneEngine restarted(&window);
        CHECK(restarted.policyTimer_->isActive() && restarted.activeStudio_.value("adaptive").toBool());
        // K-01: a scene that is partial only because of window-only options keeps its thermal control ...
        scene("B", R"({"platform_profile":"performance","studio":{"adaptive":true,"after":"/bin/true a"}})");
        const auto partial = [&](const char *generation, const QJsonValue &windowOnly) {
            auto o = state();
            o["partial"] = true;
            o["partial_window_only"] = windowOnly;
            put(stateFile(), QJsonDocument(o).toJson());
            external(generation, "B", true);
        };
        partial("failed", QJsonValue::Null);  // ... but not one with a failed step
        CHECK(!e.policyTimer_->isActive() && !e.policyAllowed());
        partial("window", "window");
        CHECK(e.policyTimer_->isActive() && e.policyAllowed() && e.activeStudio_.value("adaptive").toBool());
        partial("later", "window");  // the mark of an older apply does not count
        CHECK(!e.policyTimer_->isActive() && !e.policyAllowed());
        // A thermal step writes only the power profile: the scene stays partial, and its mark follows the new apply.
        partial("again", "again");
        scenes::Scene delta;
        delta.name = "B";
        delta.platformProfile = "balanced";
        e.nextAuto_ = true;
        e.nextTrigger_ = "thermal adjustment";
        e.start(delta, "again");
        idle(e);
        CHECK(profile() == "balanced" && state().value("scene_generation").toString() != "again");
        CHECK(state().value("partial").toBool() && state().value("partial_window_only") == state().value("scene_generation"));
        CHECK(e.policyTimer_->isActive() && e.policyAllowed());
    } else if (test == "history") {  // review of 63aefef: SC-01, SC-05
        scene("DAILY", R"({"platform_profile":"balanced"})");
        scene("TEMP", R"({"platform_profile":"low-power"})");
        scene("RENDER", R"({"platform_profile":"performance"})");
        const auto automatic = [&](const char *name, const char *trigger) {
            e.nextAuto_ = true;
            e.applyScene(name, trigger, e.activeGeneration_);
            idle(e);
            CHECK(e.active() == name);
        };
        // Push and Return while a workload scene is active: the way back to DAILY is still there.
        e.apply("DAILY", "manual");
        idle(e);
        automatic("RENDER", "workload enter");
        CHECK(e.workloadBase_ == "DAILY");
        e.pushScene("TEMP");
        idle(e);
        CHECK(e.active() == "TEMP" && e.workloadBase_.isEmpty());
        e.popScene();
        idle(e);
        CHECK(e.active() == "RENDER" && e.stack_.isEmpty() && e.workloadBase_ == "DAILY" && e.policyTimer_->isActive());
        e.acceptMetrics(e.activeGeneration_, -1, -1, 80, 0, false);  // a GPU that fell asleep counts as 0 % (scenepolicy::gpuLoad)
        CHECK(e.dwell_.isValid() && e.dwellKey_ == "workload restoreDAILY");
        // TLP that sets the power profile stops the policy: both would write it in turn.
        put(root + "/etc/tlp.conf", "PLATFORM_PROFILE_ON_AC=performance\n");
        e.acceptMetrics(e.activeGeneration_, -1, -1, 80, 0, false);
        CHECK(!e.dwell_.isValid());
        CHECK(QFile::remove(root + "/etc/tlp.conf"));
        automatic("DAILY", "workload restore");
        CHECK(e.workloadBase_.isEmpty());
        // A failed automatic return with a manual history: Return goes where the message says, then on to the manual one.
        e.pushScene("TEMP");
        idle(e);
        automatic("RENDER", "workload enter");
        scene("TEMP", R"({"platform_profile":"low-power","kbd_backlight":2})");  // the fake helper has no such light
        automatic("TEMP", "workload restore");
        CHECK(messages.last().contains("Automatic return to 'TEMP' did not complete; Return tries again"));
        CHECK(e.stack_.size() == 1 && e.workloadBase_ == "TEMP");
        scene("TEMP", R"({"platform_profile":"low-power"})");
        e.popScene();
        idle(e);
        CHECK(e.active() == "TEMP" && e.lastTrigger() == "workload restore" && e.workloadBase_.isEmpty() && e.stack_.size() == 1);
        e.popScene();
        idle(e);
        CHECK(e.active() == "DAILY" && e.stack_.isEmpty());
    } else if (test == "rule") {  // SC-10
        e.apply("A", "manual");
        idle(e);
        e.ac_ = true;
        e.rulePending_ = true;
        e.rulePendingBase_ = "A";
        e.nextAuto_ = true;
        e.applyScene("B", "automatic process rule", state().value("scene_generation").toString());
        idle(e);
        CHECK(e.ruleOwner_.held() && profile() == "performance");
        // A wake applies the rule's scene again and keeps the way back.
        e.auto_.enabled = e.auto_.onResume = e.auto_.rulesEnabled = true;
        e.auto_.onAc = "A";
        e.auto_.rules = {{"game", "B", false}};
        put(profileFile(), "balanced");
        e.resumePassesLeft_ = 2;
        e.resumePass();
        idle(e);
        CHECK(e.ruleOwner_.held() && e.ruleOwner_.base == "A" && e.active() == "B" && profile() == "performance");
    } else if (test == "fullrule") {  // rules use every saved scene, and return to the scene before
        using scenerules::Hold;
        scene("DAILY", R"({"platform_profile":"custom","studio":{"exit":"/bin/true leave-daily","after":"/bin/true daily"}})");
        scene("GAME", R"({"firmware":{"ppt_pl1_spl":80},"studio":{"parent":"DAILY","restore":"/bin/true never"}})");
        scene("COOL", R"({"platform_profile":"performance","studio":{"adaptive":true}})");
        e.auto_.rulesEnabled = true;  // the power-source switch stays off
        e.auto_.rules = {{"game", "GAME", false}, {"cool", "COOL", false}};
        e.ac_ = true;
        const auto tick = [&](const QSet<QString> &seen, int rounds = 3) {
            for (int i = 0; i < rounds; ++i) {
                ++e.ruleObservationEpoch_;
                e.ruleProcessPending_ = false;
                e.ruleProcesses_ = seen;
                e.ruleProcessSample_.start();
                const auto generation = state().value("scene_generation").toString();
                if (generation != e.ruleSampleGeneration_) {  // this tick only sorts the change out
                    e.ruleTick();
                    ++e.ruleObservationEpoch_;
                    e.ruleProcessPending_ = false;
                    e.ruleProcesses_ = seen;
                    e.ruleProcessSample_.start();
                }
                e.ruleTick();
                idle(e);
            }
        };
        const QString guard = root + "/state/centurion/login-guard.json";
        // No scene is active and there is no AC scene: nothing to return to.
        tick({"game"});
        CHECK(e.active().isEmpty() && e.ruleStatus().hold == Hold::NoScene);
        // Then the AC scene is the way back, even with the power-source switch off.
        e.auto_.onAc = "A";
        tick({"cool"});
        CHECK(e.active() == "COOL" && e.ruleOwner_.base == "A");
        tick({}, 2);
        CHECK(e.active() == "COOL");  // three looks end a rule
        tick({}, 1);
        CHECK(e.active() == "A" && !e.ruleOwner_.held() && profile() == "balanced");
        e.auto_.onAc.clear();
        // A full scene (Custom, firmware limits, a parent): applied whole, and the scene before it comes back whole.
        e.apply("DAILY", "manual");
        idle(e);
        tick({"game"}, 1);
        CHECK(e.active() == "DAILY");  // one look is not enough
        tick({"game"}, 1);
        CHECK(e.active() == "GAME" && e.ruleOwner_.base == "DAILY" && profile() == "custom");
        CHECK(e.lastTrigger() == "automatic process rule" && !step(e, "Hook · exit").isEmpty() && !step(e, "Live verification").isEmpty());
        CHECK(e.ruleStatus().active && e.ruleStatusText().contains("returns to DAILY"));
        // The firmware limit does not exist here, so the scene is partial: the rule keeps its way back.
        CHECK(scenes::activeScenePartial());
        auto owner = state().value("rule_owner").toObject();
        CHECK(owner.value("scene") == "GAME" && owner.value("base") == "DAILY" && owner.value("generation") == state().value("scene_generation"));
        CHECK(get(guard).contains("applying"));  // it writes limits: a crash now must not repeat at every login
        {   // The window restarts while the app runs.
            SceneEngine restarted(&window);
            CHECK(restarted.ruleOwner_.scene == "GAME" && restarted.ruleOwner_.base == "DAILY");
        }
        tick({"game"});
        CHECK(e.active() == "GAME");
        tick({});
        CHECK(e.active() == "DAILY" && profile() == "custom" && e.lastTrigger() == "automatic process rule: return");
        CHECK(!step(e, "Hook · restore").isEmpty() || scenes::load("DAILY")->studio.value("restore").isUndefined());
        CHECK(!state().contains("rule_owner") && !get(guard).contains("applying"));
        // It starts from a partial scene, too.
        auto partial = state();
        partial["partial"] = true;
        put(stateFile(), QJsonDocument(partial).toJson());
        tick({"game"});
        CHECK(e.active() == "GAME");
        // Another rule wins: the way back stays the same.
        e.auto_.rules.move(1, 0);
        tick({"game", "cool"});
        CHECK(e.active() == "COOL" && e.ruleOwner_.base == "DAILY");
        // Temperature control lowers the profile during a rule: the rule goes on, and its return waits until it is cooler.
        CHECK(e.policyAllowed());
        scenes::Scene delta;
        delta.name = "COOL";
        delta.platformProfile = "balanced";
        e.adaptiveProfile_ = "balanced";
        e.nextAuto_ = true;
        e.nextTrigger_ = "thermal adjustment";
        e.start(delta, state().value("scene_generation").toString());
        idle(e);
        CHECK(state().value("rule_owner").toObject().value("base") == "DAILY" && e.adaptiveProfile_ == "balanced");
        tick({});
        CHECK(e.active() == "COOL" && e.ruleStatus().hold == Hold::Cooling);
        e.adaptiveProfile_.clear();
        tick({}, 1);
        CHECK(e.active() == "DAILY");
        // Somebody applies another scene during a rule: it stays, until the app was closed and opened again.
        tick({"game"});
        CHECK(e.active() == "GAME");
        e.apply("B", "tray");
        idle(e);
        tick({"game"}, 4);
        CHECK(e.active() == "B" && !e.ruleOwner_.held() && e.ruleStatus().hold == Hold::ByHand);
        tick({});
        CHECK(e.active() == "B" && e.ruleStatus().hold == Hold::None);
        tick({"game"});
        CHECK(e.active() == "GAME" && e.ruleOwner_.base == "B");
        // Unplugged: the rule goes on while its app runs, returns when it closes, and no other rule starts.
        put(root + "/power/ACAD/online", "0");
        e.ac_ = false;
        tick({"game"});
        CHECK(e.active() == "GAME");
        tick({});
        CHECK(e.active() == "B");
        tick({"game"});
        CHECK(e.active() == "B" && e.ruleStatus().hold == Hold::Battery);
        put(root + "/power/ACAD/online", "1");
        e.ac_ = true;
        // Rules switched off: back at once.
        tick({"game"});
        CHECK(e.active() == "GAME");
        e.auto_.rulesEnabled = false;
        e.ruleTick();
        idle(e);
        CHECK(e.active() == "B" && e.ruleStatus().hold == Hold::Off);
        // Switching with the power source turned on during a rule: the AC scene becomes the way back.
        e.auto_.rulesEnabled = true;
        tick({"game"});
        CHECK(e.active() == "GAME");
        auto on = e.autoConfig();
        on.enabled = true;
        on.onAc = "A";
        CHECK(e.setAuto(on));
        idle(e);
        CHECK(e.active() == "GAME" && state().value("rule_owner").toObject().value("base") == "A");
        // The scene to return to is gone: the AC scene takes its place.
        e.ruleOwner_.base = "GONE";
        tick({});
        CHECK(e.active() == "A");
        // Without a crash guard record the rule is not applied. (guardIsRule_: the login window does not hold it back.)
        CHECK(QFile::remove(guard) && QDir().mkpath(guard));
        tick({"game"});
        CHECK(e.active() == "A" && e.ruleStatus().hold == Hold::Unusable);
        // An unusable scene says why.
        scene("GAME", R"({"studio":{"parent":"NOWHERE"}})");
        tick({"game"});
        CHECK(e.active() == "A" && e.ruleStatus().hold == Hold::Unusable && !e.ruleStatus().detail.isEmpty());
        // Older files have no switch of their own for the rules, and could hold a name with a blank behind it.
        put(automation, R"({"auto":true,"rules":[{"process":"firefox ","scene":"B"}]})");
        CHECK(scenes::loadAuto().rulesEnabled && scenes::loadAuto().rules.first().process == "firefox");
        put(automation, R"({"auto":true,"rules_on":false})");
        CHECK(!scenes::loadAuto().rulesEnabled);
    } else if (test == "inherit") {  // SC-11, SC-12, SC-32
        scene("P", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":55},"studio":{"mode":"2560x1600@165"}})");
        scene("K", R"({"platform_profile":"balanced","display":{"refresh":60},"studio":{"parent":"P"}})");
        auto r = scenes::resolve(*scenes::load("K"));
        CHECK(r && r->refresh == 60 && !r->studio.contains("mode") && r->firmware.isEmpty() && r->platformProfile == "balanced");
        scene("K", R"({"studio":{"parent":"P"}})");
        r = scenes::resolve(*scenes::load("K"));
        CHECK(r && r->studio.value("mode").toString() == "2560x1600@165" && r->firmware.value("ppt_pl1_spl") == 55);
        e.apply("A", "manual");
        idle(e);
        e.pushScene("B");
        idle(e);
        CHECK(QFile::remove(scenes::dir() + "/A.json"));
        e.popScene();
        idle(e);
        CHECK(e.stack_.isEmpty() && messages.last().contains("no longer exists"));
        QSettings(scenes::dir() + "/.cards.ini", QSettings::IniFormat).setValue("locks/A", true);
        scenes::Scene fresh;
        fresh.name = "A";
        QString error;
        CHECK(scenes::save(fresh, &error) && !scenes::locked("A"));
    } else if (test == "tab") {  // SC-13, SC-14, SC-28, SC-30, SC-34
        // The login scene is applied 4 s after the start: let it finish, or it lands in the middle of the checks.
        QElapsedTimer login;
        login.start();
        while (messages.isEmpty() && login.elapsed() < 15000) wait(50);
        idle(e);
        CHECK(!messages.isEmpty());
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        wait(100);
        tab.resume_->click();
        CHECK(e.autoConfig().onBattery == "Gone" && !e.autoConfig().onResume);
        tab.ratesAsked_ = true;
        for (const auto &[stored, rates] : {std::pair{59.94, QList<double>{60.0, 59.94, 165.0}}, {60.0, {59.94, 60.0}}}) {
            put(scenes::dir() + "/C.json", QStringLiteral(R"({"display":{"refresh":%1}})").arg(stored).toUtf8());
            tab.rates_ = rates;
            tab.setEditor(*scenes::load("C"));
            CHECK(tab.fromEditor().refresh == stored && !tab.hasUnappliedChanges());
        }
        tab.rates_ = {60.0, 165.0};  // K-04
        put(scenes::dir() + "/C.json", R"({"display":{"refresh":59.94}})");
        tab.setEditor(*scenes::load("C"));
        CHECK(tab.refresh_->count() == 3 && tab.refresh_->currentText() == "59.94 Hz");  // within half a hertz: that panel mode, named by the stored rate
        tab.rates_ = {165.0};
        tab.setEditor(*scenes::load("C"));
        CHECK(tab.refresh_->currentText().startsWith("59.94 Hz  (not offered"));
        // SC-30: the editor is reloaded while the helper still reads the fan curve.
        tab.captureFanTable({});
        status(tab.status_, "Fan curve captured");
        CHECK(tab.fanTable_.size() == 10 && tab.status_->text().contains("Fan curve captured"));
        tab.setEditor(*scenes::load("C"));
        tab.captureFanTable({});
        tab.setEditor(*scenes::load("C"));
        status(tab.status_, "Capture again");
        CHECK(tab.fanTable_.isEmpty() && tab.status_->text().contains("Capture again"));
        // An edit of the field while it is read, or a newer capture, wins over the reading.
        tab.fanTable_ = {5, 5, 5, 5, 5, 5, 5, 5, 5, 5};
        tab.updateDirty();
        tab.setStatus({});
        tab.captureFanTable({});
        tab.fanClear_->click();
        wait(1500);
        CHECK(tab.fanTable_.isEmpty() && !tab.status_->text().contains("captured"));
        put(root + "/bin/centurion-display", "#!/bin/sh\nsleep 0.3\necho '{\"ok\":true,\"percent\":40,\"device\":\"test\"}'\n");
        tab.captureScreenBrightness();
        tab.screenBright_->setValue(70);
        wait(1500);
        CHECK(tab.screenBright_->value() == 70);
        tab.captureScreenBrightness();
        status(tab.status_, "40 % captured");
        CHECK(tab.screenBright_->value() == 40);
        put(root + "/bin/centurion-display", "#!/bin/sh\nexit 1\n");
        // A CPU profile survives a computer without a CPU page.
        scene("C", R"({"cpu_curve":{"profile":"UV"}})");
        auto *cpu = std::exchange(tab.cpu_, nullptr);
        tab.setEditor(*scenes::load("C"));
        tab.command_->setText("/bin/true cpu");
        CHECK(tab.saveCurrent() && scenes::load("C")->cpu == scenes::Choice({scenes::Choice::Profile, "UV"}));
        tab.cpu_ = cpu;
        tab.setEditor(*scenes::load("C"));
        // SC-28: Push with edits that cannot be saved says why, and applies nothing.
        tab.command_->setText("/bin/true pushed");
        unlock::Manager::instance().unlocked_ = false;
        child<QPushButton>(&tab, "Push")->click();
        CHECK(tab.status_->text().contains("Unlock") && !e.busy_ && e.stack_.isEmpty());
        unlock::Manager::instance().unlocked_ = true;
        QSettings(scenes::dir() + "/.cards.ini", QSettings::IniFormat).setValue("locks/C", true);
        child<QPushButton>(&tab, "Push")->click();
        CHECK(tab.status_->text().contains("lock", Qt::CaseInsensitive) && !e.busy_ && e.stack_.isEmpty());
        QSettings(scenes::dir() + "/.cards.ini", QSettings::IniFormat).remove("locks/C");
        // Deleted outside with unsaved edits: said on the page, and Save brings the scene back.
        tab.reloadList("C");
        tab.command_->setText("/bin/true edited");
        CHECK(QFile::remove(scenes::dir() + "/C.json"));
        tab.hide();
        tab.show();
        CHECK(!QApplication::activeModalWidget() && tab.fromEditor().command == "/bin/true edited");
        CHECK(tab.status_->text().contains("deleted outside"));
        CHECK(tab.saveCurrent() && scenes::load("C") && scenes::load("C")->command == "/bin/true edited");
        CHECK(tab.onAc_->findData("C") >= 0 && tab.onBattery_->findData("C") >= 0);
        // SC-41: reload clean editors; protect dirty ones from an external overwrite.
        scene("C", R"({"command":"/bin/true external"})");
        tab.hide();
        tab.show();
        CHECK(tab.fromEditor().command == "/bin/true external" && !tab.hasUnappliedChanges());
        tab.command_->setText("/bin/true draft");
        scene("C", R"({"command":"/bin/true newer"})");
        tab.hide();
        tab.show();
        CHECK(tab.fromEditor().command == "/bin/true draft" && tab.hasUnappliedChanges());
        CHECK(!tab.saveCurrent() && scenes::load("C")->command == "/bin/true newer");
        // Changed on disk while the clean editor is open: Apply and Push do not run what the editor does not show.
        tab.setEditor(*scenes::load("C"));
        scene("C", R"({"platform_profile":"performance"})");
        const auto generation = state().value("scene_generation");
        const auto answer = [&](const char *button, const std::function<void()> &act) {
            int asked = 0;
            withDialog(act, [&](QWidget *w) {
                auto *box = qobject_cast<QMessageBox *>(w);
                CHECK(box && box->text().contains("changed on disk"));
                ++asked;
                for (auto *b : box->buttons()) if (b->text().remove('&') == button) { b->click(); return; }
                CHECK(false);
            });
            CHECK(asked == 1 && !e.busy_ && state().value("scene_generation") == generation);
        };
        answer("Cancel", [&] { child<QPushButton>(&tab, "Push")->click(); });
        CHECK(tab.fromEditor().command == "/bin/true newer");
        answer("Reload", [&] { tab.applyCurrent(); });
        CHECK(tab.fromEditor().platformProfile == "performance" && !tab.hasUnappliedChanges());
        tab.applyCurrent();
        idle(e);
        CHECK(e.active() == "C" && profile() == "performance");
    } else if (test == "import") {  // SC-15, SC-16
        scene("Game (1)", R"({"platform_profile":"balanced"})");
        put(automation, R"({"auto":false,"rules_on":true,"on_ac":"A"})");  // rules alone act on their own, too
        const QString file = root + "/export.json";
        QString error;
        CHECK(!bundle::exportTo(file, &error).isEmpty());
        CHECK(get(file).contains("\"A\"") && !get(file).contains("Game (1)"));  // the list never shows that name
        put(root + "/import.json", get(file).replace("\"B\"", "\"v1.2\""));
        // What a game start does on its own is asked too, and stays off by default.
        auto bundled = QJsonDocument::fromJson(get(root + "/import.json")).object();
        bundled["game_launch"] = QJsonObject{{"game_scene", "A"}, {"undervolt_cpu", true}, {"undervolt_gpu", true}, {"game_preset", "Kept"}};
        put(root + "/import.json", QJsonDocument(bundled).toJson());
        QFile::remove(OptimizeTab::configFile());
        CHECK(QFile::remove(scenes::dir() + "/A.json") && QFile::remove(automation));
        bool asked = false, askedGame = false;
        QTimer answer;
        QObject::connect(&answer, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            asked |= box->text().contains("switches scenes automatically");
            askedGame |= box->text().contains("when a game starts");
            QPushButton *button = box->defaultButton();
            for (auto *b : box->buttons())
                if (!button && box->buttonRole(b) != QMessageBox::RejectRole) button = qobject_cast<QPushButton *>(b);
            CHECK(button);
            button->click();
        });
        answer.start(20);
        QString result;
        bundle::importFrom(root + "/import.json", &window, [&](const QString &r, bool ok) { result = ok ? r : QString(); });
        QElapsedTimer t;
        t.start();
        while (result.isEmpty() && t.elapsed() < 5000) wait(20);
        CHECK(asked && QFile::exists(scenes::dir() + "/A.json") && !QFile::exists(scenes::dir() + "/v1.2.json"));
        const auto imported = QJsonDocument::fromJson(get(automation)).object();
        CHECK(imported.value("on_ac").toString() == "A" && !imported.value("auto").toBool() && imported.value("rules_on") == false);
        const auto game = QJsonDocument::fromJson(get(OptimizeTab::configFile())).object();
        CHECK(askedGame && game.value("undervolt_cpu") == false && game.value("undervolt_gpu") == false && !game.contains("game_scene")
              && game.value("game_preset") == "Kept");
    } else if (test == "regression") {  // SC-35–38, SC-41–43
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        tab.openScene("A");
        CHECK(tab.loaded_.name == "A");
        tab.command_->setText("/bin/true draft");
        const auto draft = tab.fromEditor();
        const QString file = root + "/bundle.json";
        put(file, "invalid");
        tab.importSettings(file);
        CHECK(tab.hasUnappliedChanges() && tab.fromEditor() == draft);
        CHECK(tab.status_->text().contains("Import failed"));
        put(file, R"({"format":"centurion-bundle","version":1})");
        tab.importSettings(file);
        CHECK(tab.fromEditor() == draft && tab.hasUnappliedChanges());

        put(file, R"({"format":"centurion-bundle","version":1,"scenes":{"A":{"command":"/bin/true imported"}}})");
        withDialog([&] { tab.importSettings(file); }, [&](QWidget *w) {
            auto *box = qobject_cast<QMessageBox *>(w);
            CHECK(box);
            box->button(QMessageBox::Cancel)->click();
        });
        CHECK(tab.fromEditor() == draft && scenes::load("A")->command.isEmpty());
        withDialog([&] { tab.importSettings(file); }, [&](QWidget *w) {
            auto *box = qobject_cast<QMessageBox *>(w);
            CHECK(box);
            for (auto *b : box->buttons())
                if (b->text() == "Overwrite existing" || b->text() == "Import with commands") { b->click(); return; }
            CHECK(false);
        });
        CHECK(tab.fromEditor() == draft && tab.hasUnappliedChanges());
        CHECK(scenes::load("A")->command == "/bin/true imported" && !tab.saveCurrent());

        // Copy keeps the draft and both automation selectors immediately know it.
        withDialog([&] { tab.newScene(true); }, [&](QWidget *w) {
            auto *input = qobject_cast<QInputDialog *>(w);
            CHECK(input);
            input->setTextValue("Copy A");
            input->accept();
        });
        CHECK(scenes::load("Copy A")->command == draft.command);
        CHECK(tab.onAc_->findData("Copy A") >= 0 && tab.onBattery_->findData("Copy A") >= 0);

        scenes::Auto a;
        a.onAc = "Copy A";
        a.onBattery = "Copy A";
        a.rules = {{"example", "Copy A", false}};
        CHECK(e.setAuto(a));
        tab.reloadAuto();
        // File removal is refused after the confirmation, but the original
        // automation still refers to the scene and the disk and engine agree.
        withDialog([&] { tab.deleteScene(); }, [&](QWidget *w) {
            auto *box = qobject_cast<QMessageBox *>(w);
            CHECK(box);
            QSettings(scenes::dir() + "/.cards.ini", QSettings::IniFormat).setValue("locks/Copy A", true);
            box->button(QMessageBox::Yes)->click();
        });
        CHECK(scenes::load("Copy A") && e.autoConfig() == a && scenes::loadAuto() == a);
        CHECK(tab.onAc_->currentData() == a.onAc && tab.onBattery_->currentData() == a.onBattery);
        CHECK(tab.status_->text().contains("Could not delete"));
        QSettings(scenes::dir() + "/.cards.ini", QSettings::IniFormat).remove("locks/Copy A");
        // A scene built on it while the question is open keeps it.
        withDialog([&] { tab.deleteScene(); }, [&](QWidget *w) {
            auto *box = qobject_cast<QMessageBox *>(w);
            CHECK(box);
            scene("Late child", R"({"studio":{"parent":"Copy A"}})");
            box->button(QMessageBox::Yes)->click();
        });
        CHECK(scenes::load("Copy A") && scenes::resolve(*scenes::load("Late child")) && e.autoConfig() == a);
        CHECK(tab.status_->text().contains("changed meanwhile"));
        CHECK(QFile::remove(scenes::dir() + "/Late child.json"));

        {
            QObject owner;
            CHECK(privileged::acquireCoSearchLease(&owner));
            tab.auto_->click();
            CHECK(!tab.auto_->isChecked() && !tab.resume_->isEnabled() && e.autoConfig() == a);
            CHECK(tab.status_->text().contains("Could not save"));
        }
        CHECK(!privileged::coSearchActive());

        // The fixture initially exits 1. A broken interpreter additionally
        // exercises QProcess::FailedToStart, then another visit can recover.
        const auto settled = [&] {
            QElapsedTimer t;
            t.start();
            while (tab.ratesAsked_ && t.elapsed() < 12000) wait(20);
            CHECK(!tab.ratesAsked_);
        };
        settled();
        const QString display = scenes::displayTool();
        const auto script = [&](const QByteArray &contents) {
            put(display, contents);
            CHECK(QFile::setPermissions(display, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        };
        script("#!/nonexistent-centurion-display-interpreter\n");
        tab.queryRates();
        settled();
        script("#!/bin/sh\nprintf '%s\n' '{\"ok\":true,\"rates\":[60,165]}'\n");
        tab.hide();
        tab.show();
        settled();
        CHECK(tab.rates_ == QList<double>({60.0, 165.0}));
        script("#!/bin/sh\nprintf '%s\n' '{\"ok\":true,\"rates\":[120,240]}'\n");
        tab.queryRates();
        tab.queryRates();  // overlapping requests must settle
        settled();
        wait(100);
        settled();
        CHECK(tab.rates_ == QList<double>({120.0, 240.0}));
        script("#!/bin/sh\nexec sleep 30\n");
        tab.queryRates();
        settled();  // timeout kills the child, and frees the in-flight flag
        script("#!/bin/sh\nprintf '%s\n' '{\"ok\":true,\"rates\":[60,240]}'\n");
        tab.queryRates();
        settled();
        CHECK(tab.rates_ == QList<double>({60.0, 240.0}));
    } else if (test == "rules") {  // SC-25, SC-26, SC-27
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        const auto edit = [&](auto fill) {
            int warnings = 0;
            withDialog([&] { tab.editRules(); }, [&](QWidget *w) {
                if (auto *box = qobject_cast<QMessageBox *>(w)) { ++warnings; box->accept(); return; }
                if (w->objectName() != "sceneAppRules") return;
                if (warnings) { static_cast<QDialog *>(w)->reject(); return; }
                fill(w);
                w->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
            });
            return warnings;
        };
        const auto baseline = [](QWidget *w) {
            for (auto *combo : w->findChildren<QComboBox *>()) if (!w->findChild<QTableWidget *>()->isAncestorOf(combo)) return combo;
            return static_cast<QComboBox *>(nullptr);
        };
        // The window opens with one empty rule row; it neither blocks Save nor becomes a rule.
        CHECK(e.autoConfig().onAc.isEmpty());
        CHECK(edit([&](QWidget *w) {
            CHECK(w->findChild<QTableWidget *>()->rowCount() == 1);
            baseline(w)->setCurrentIndex(baseline(w)->findData("B"));
        }) == 0);
        CHECK(e.autoConfig().onAc == "B" && e.autoConfig().rules.isEmpty() && scenes::loadAuto().onAc == "B");
        // A row that was started is still checked.
        CHECK(edit([&](QWidget *w) {
            baseline(w)->setCurrentIndex(baseline(w)->findData("A"));
            auto *table = w->findChild<QTableWidget *>();
            static_cast<QComboBox *>(table->cellWidget(0, 0))->setCurrentIndex(1);
            static_cast<QComboBox *>(table->cellWidget(0, 1))->setEditText("game");
        }) == 1);
        CHECK(e.autoConfig().onAc == "B");
        // Every saved scene can be chosen, no AC scene is needed, and a blank behind the name is dropped.
        scene("FULL", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":55},"studio":{"parent":"A"}})");
        CHECK(edit([&](QWidget *w) {
            baseline(w)->setCurrentIndex(0);
            auto *table = w->findChild<QTableWidget *>();
            static_cast<QComboBox *>(table->cellWidget(0, 0))->setCurrentIndex(1);
            static_cast<QComboBox *>(table->cellWidget(0, 1))->setEditText("firefox ");
            auto *target = static_cast<QComboBox *>(table->cellWidget(0, 2));
            CHECK(target->findData("FULL") > 0);
            target->setCurrentIndex(target->findData("FULL"));
        }) == 0);
        CHECK(e.autoConfig().rules == QList<scenes::Rule>({{"firefox", "FULL", false}}) && e.autoConfig().onAc.isEmpty());
        // The Custom profile firmware limits need may come from the parent scene.
        scene("P", R"({"platform_profile":"custom"})");
        scene("K", R"({"firmware":{"ppt_pl1_spl":55},"studio":{"parent":"P"}})");
        scene("N", R"({"firmware":{"ppt_pl1_spl":55}})");
        tab.setEditor(*scenes::load("N"));
        CHECK(tab.status_->text().contains("need the Custom power profile"));
        tab.setStatus({});
        tab.setEditor(*scenes::load("K"));
        CHECK(!tab.status_->text().contains("need the Custom power profile"));
    } else if (test == "ruleswindow") {  // the same rules in the Experimental window
        scene("DAILY", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":80}})");
        scene("GAME", R"({"display":{"brightness":90,"refresh":165},"studio":{"parent":"DAILY","after":"/bin/true"}})");
        scene("GLOW", R"({"platform_profile":"balanced","zone4":{"effect":"wave"},"lighting":{"brightness":5}})");
        scene("LIVE", R"({"platform_profile":"balanced","studio":{"effect":"fire","mode":"1920x1080@60"}})");
        const auto get_ = [](const char *name) { return *scenes::resolve(*scenes::load(name)); };
        // What the scene before does not set stays as the rule left it.
        CHECK(scenechecks::staysAfter(get_("GAME"), get_("DAILY")) == QStringList({"Screen brightness", "Refresh rate"}));
        CHECK(scenechecks::staysAfter(get_("GAME"), get_("LIVE")) == QStringList{"Screen brightness"});  // a mode sets the rate, and limits need Custom
        CHECK(scenechecks::staysAfter(get_("GLOW"), get_("LIVE")).isEmpty());                            // one keyboard, whoever lights it
        CHECK(scenechecks::staysAfter(get_("GLOW"), get_("A")) == QStringList{"Keyboard lighting"});
        e.apply("DAILY", "manual");
        idle(e);
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        int step_ = 0;
        const auto edit = [&](auto fill) {
            withDialog([&] { tab.editRules(); }, [&](QWidget *w) {
                auto *dialog = qobject_cast<SceneRulesDialog *>(w);
                if (!dialog || std::exchange(step_, 1)) return;
                fill(*dialog);
                wait(50);
                dialog->findChild<QPushButton *>("btnAccent")->click();
                CHECK(!dialog->isVisible());
            });
            step_ = 0;
        };
        edit([&](SceneRulesDialog &d) {
            auto *save = d.findChild<QPushButton *>("btnAccent");
            auto *problem = d.findChild<QLabel *>("ruleProblem");
            CHECK(d.rows_.isEmpty() && save->isEnabled() && !d.enable_->isChecked());
            d.findChild<QPushButton *>("addRule")->click();
            CHECK(d.rows_.size() == 1 && d.enable_->isChecked());  // the first rule is meant to act
            CHECK(!save->isEnabled() && problem->text() == "Rule 1 needs an app.");
            auto *row = d.rows_.first();
            row->app->setEditText("firefox ");
            Q_EMIT row->app->lineEdit()->editingFinished();
            CHECK(row->app->currentText() == "firefox" && problem->text() == "Rule 1 needs a scene.");
            for (const char *name : {"A", "B", "DAILY", "GAME", "GLOW", "LIVE"}) CHECK(row->scene->findData(name) > 0);
            row->scene->setCurrentIndex(row->scene->findData("GAME"));
            CHECK(save->isEnabled() && row->notes->text().contains("because DAILY does not set it: Screen brightness, Refresh rate."));
            CHECK(row->notes->text().contains("commands"));
            // A second rule for the same app never acts.
            d.findChild<QPushButton *>("addRule")->click();
            auto *second = d.rows_.last();
            second->app->setEditText("firefox");
            second->scene->setCurrentIndex(second->scene->findData("B"));
            CHECK(!save->isEnabled() && problem->text().contains("rule 1 already covers it"));
            second->app->setEditText("a-name-longer-than-15");
            Q_EMIT second->app->lineEdit()->editingFinished();
            CHECK(second->app->currentText() == "a-name-longer-t" && second->notes->text().contains("Shortened"));
            CHECK(save->isEnabled());
            second->up->click();
            CHECK(d.rows_.first() == second && !second->up->isEnabled() && second->number->text() == "1");
            // What runs now.
            d.processes_ = QSet<QString>{"firefox", "a-name-longer-t"};
            d.showMatches();
            CHECK(second->status->text() == "Matches" && row->status->text() == "Matches · rule 1 wins");
            d.processes_ = QSet<QString>{"firefox"};
            d.showMatches();
            CHECK(second->status->text() == "Not running" && row->status->text() == "Matches");
        });
        CHECK(e.autoConfig().rulesEnabled && !e.autoConfig().enabled && e.autoConfig().onAc.isEmpty());
        CHECK(e.autoConfig().rules == QList<scenes::Rule>({{"a-name-longer-t", "B", false}, {"firefox", "GAME", false}}));
        // A scene that was deleted meanwhile; its card can be removed.
        CHECK(QFile::remove(scenes::dir() + "/GAME.json"));
        edit([&](SceneRulesDialog &d) {
            CHECK(d.rows_.size() == 2 && !d.findChild<QPushButton *>("btnAccent")->isEnabled());
            d.remove(d.rows_.last());
            CHECK(d.findChild<QPushButton *>("btnAccent")->isEnabled());
        });
        CHECK(e.autoConfig().rules.size() == 1);
    } else if (test == "log") {  // SC-20, SC-29
        e.liveTransaction_ = "late";
        e.liveScene_ = "B";
        e.endLiveWatch("deferred_failed", "stream lost");
        CHECK(messages.last().contains("stream lost"));
        const auto saved = [] { return get(diagsrc::savedLogPath(diagsrc::SavedLog::SceneTransactions)); };
        const auto record = QJsonDocument::fromJson(saved().trimmed()).object();
        CHECK(record.value("transaction_id").toString() == "late" && record.value("outcome").toString() == "deferred_failed");
        CHECK(record.value("components").toArray().first().toObject().value("detail").toString() == "stream lost");
        // SC-39/40: a late failure marks only the published owning generation.
        const auto originalState = get(stateFile());
        put(stateFile(), R"({"active":"B","scene_generation":"owned","published":"owned","partial":false,"gpu_pending":"owned"})");
        e.liveTransaction_ = "stale";
        e.endLiveWatch("deferred_failed", "stale failure");
        CHECK(!state().value("partial").toBool());
        e.liveTransaction_ = "owned";
        e.endLiveWatch("deferred_failed", "owned failure");
        CHECK(state().value("partial").toBool() && state().value("gpu_pending").toString() == "owned");
        e.liveTransaction_ = "success";
        e.endLiveWatch("deferred_returned_unverified", "Streaming");
        e.liveTransaction_ = "superseded";
        e.endLiveWatch("deferred_superseded", "Replaced");
        CHECK(saved().contains("deferred_returned_unverified") && saved().contains("deferred_superseded"));
        // Exercise the controller connections without authorizing a hardware
        // stream: model a pending screen request whose user selects Off.
        {
            LightingAccess access;
            ReactiveLighting live(access);
            auto *previous = window.reactiveLighting_;
            window.reactiveLighting_ = &live;
            const auto oldId = e.transactionId_;
            const auto oldScene = e.current_;
            e.transactionId_ = "owned";
            e.current_ = "B";
            live.pending_ = lighting::LiveMode::Screen;
            e.watchLiveEffect("screen");
            CHECK(e.liveTransaction_ == "owned");
            live.pending_ = lighting::LiveMode::Off;
            Q_EMIT live.changed();
            CHECK(e.liveTransaction_.isEmpty() && step(e, "Reactive") == "deferred_superseded");
            e.transactionId_ = oldId;
            e.current_ = oldScene;
            window.reactiveLighting_ = previous;
        }
        if (originalState.isEmpty()) QFile::remove(stateFile());
        else put(stateFile(), originalState);

        // A transaction longer than the live list: its saved record is shown whole.
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        QJsonArray parts;
        for (int i = 0; i < 210; ++i) parts.append(QJsonObject{{"step", QStringLiteral("S%1").arg(i)}, {"state", "failed"}, {"detail", "saved"}});
        const QJsonObject pending{{"t", QDateTime::currentSecsSinceEpoch()}, {"scene", "B"}, {"transaction_id", "late-log"}, {"outcome", "deferred_pending"},
                                  {"components", QJsonArray{QJsonObject{{"step", "Reactive"}, {"state", "deferred_pending"}}}}};
        CHECK(diagsrc::appendSavedLog(diagsrc::SavedLog::SceneTransactions, QJsonDocument(pending).toJson(QJsonDocument::Compact) + '\n', 512LL << 10));
        e.liveTransaction_ = "late-log";
        e.liveScene_ = "B";
        e.endLiveWatch("deferred_failed", "late archived failure");
        const QJsonObject whole{{"t", QDateTime::currentSecsSinceEpoch()}, {"scene", "B"}, {"transaction_id", "long"}, {"outcome", "partial"}, {"components", parts}};
        CHECK(diagsrc::appendSavedLog(diagsrc::SavedLog::SceneTransactions, QJsonDocument(whole).toJson(QJsonDocument::Compact) + '\n', 512LL << 10));
        Q_EMIT e.transactionState("long", "B", {}, "started", {});
        for (int i = 0; i < 210; ++i) Q_EMIT e.transactionState("long", "B", QStringLiteral("S%1").arg(i), "failed", "live");
        CHECK(tab.state_->history_.size() == 200);
        QElapsedTimer t;
        t.start();
        int rows = 0;
        withDialog([&] { child<QPushButton>(&tab, "Execution Log…")->click(); }, [&](QWidget *w) {
            CHECK(w->objectName() == "sceneExecution" && t.elapsed() < 10000);
            auto *tree = w->findChild<QTreeWidget *>();
            for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                auto *group = tree->topLevelItem(i);
                if (group->toolTip(0) != "long") continue;
                group->setExpanded(true);
                if (!group->childCount() || group->child(0)->text(3) != "saved") return;  // the file is still being read
                rows = group->childCount();
                bool latePartial = false;
                for (int j = 0; j < tree->topLevelItemCount(); ++j) {
                    const auto *late = tree->topLevelItem(j);
                    if (late->toolTip(0) == "late-log")
                        latePartial = late->text(2) == scenes::outcomeLabel("partial");
                }
                CHECK(latePartial);
                static_cast<QDialog *>(w)->reject();
                return;
            }
        });
        CHECK(rows == 210);
    } else if (test == "limits") {  // SC-17, SC-23
        // A limit that reads 0 where 1 is the least shows as 1: nobody changed it, so it is no pending change.
        const QString zero = qEnvironmentVariable("CENTURION_FWATTR_BASE") + "/lenovo-wmi-other-0/attributes/ppt_zero_test";
        for (const auto &[file, value] : {std::pair{"current_value", "0"}, {"default_value", "50"}, {"min_value", "1"}, {"max_value", "100"},
                                          {"scalar_increment", "1"}, {"display_name", "Zero"}})
            put(zero + '/' + file, value);
        {
            FwattrTab firmware;
            bool found = false;
            for (const auto &row : firmware.rows_) if (row.info.name == "ppt_zero_test") {
                found = true;
                CHECK(row.info.current == 0 && row.spin->value() == 1 && !FwattrTab::touched(row));
                row.spin->setValue(5);
                CHECK(FwattrTab::touched(row));
            }
            CHECK(found);
        }
        // Capture keeps what the scene has where nothing can be read now, and says so; 0 is no value.
        const QString boost = qEnvironmentVariable("CENTURION_FWATTR_BASE") + "/lenovo-wmi-other-0/attributes/ppt_pl2_sppt";
        for (const auto &[file, value] : {std::pair{"current_value", "70"}, {"default_value", "50"}, {"min_value", "1"}, {"max_value", "100"},
                                          {"scalar_increment", "1"}, {"display_name", "PL2"}})
            put(boost + '/' + file, value);
        {
            scene("S", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":55,"ppt_pl2_sppt":60,"gpu_nv_ctgp":80,"ppt_zero_test":50}})");
            ScenesTab tab(&window, new SceneTabState(&e));
            tab.setEditor(*scenes::load("S"));
            tab.captureFirmware();
            CHECK((tab.firmware_ == QMap<QString, int>{{"ppt_pl1_spl", 55}, {"ppt_pl2_sppt", 70}, {"gpu_nv_ctgp", 80}, {"ppt_zero_test", 50}}));
            const QString said = tab.status_->text();
            CHECK(said.contains("Captured 1 ") && said.contains("saved value kept: ") && said.contains("GPU cTGP") && said.contains("not captured: GPU Dynamic Boost"));
            // The fan boost is still being read: the user's choice stands.
            tab.fan_->setCurrentIndex(tab.fan_->findData(1));
            wait(1500);
            CHECK(tab.fromEditor().fanFullSpeed == 1);
            CHECK(QFile::remove(scenes::dir() + "/S.json"));
        }
        CHECK(QDir(boost).removeRecursively());
        CHECK(QDir(zero).removeRecursively());
        scene("B", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":55,"gpu_nv_ctgp":80},"studio":{"recover":true}})");
        e.apply("B", "manual");
        idle(e);
        CHECK(profile() == "custom");
        QList<QJsonObject> sent;
        for (const auto &request : requests("legion-gpu-helper"))
            if (request.value("op").toString() == "apply") sent << request.value("values").toObject();
        CHECK(!sent.isEmpty() && sent.first() == QJsonObject({{"spl", 55}}));  // CPU limits alone, whatever the GPU does
        if (QDir("/proc/driver/nvidia/gpus").isEmpty())
            CHECK(sent.size() == 1 && step(e, "Firmware limits") == "partial" && messages.last().contains("1 GPU value(s) skipped"));
        for (const auto &[limits, partial] : {std::pair(R"("dgpu_enable":0,"gpu_mode":1)", false), std::pair(R"("dgpu_enable":0,"unknown_limit":1)", true)}) {
            scene("B", QStringLiteral(R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":55,%1}})").arg(QLatin1String(limits)).toUtf8().constData());
            e.apply("B", "manual");
            idle(e);
            CHECK((step(e, "Firmware limits") == "partial") == partial && step(e, "Firmware limits") != "failed");
        }
        put(profileFile(), "balanced");
        scene("B", R"({"platform_profile":"custom","firmware":{"dgpu_enable":0,"unknown_limit":1},"studio":{"recover":true},"display":{"brightness":50}})");
        const auto preview = e.preview(*scenes::load("B")).join('\n');
        CHECK(preview.contains("1 read-only value(s) will be skipped") && preview.contains("1 value(s) not present"));
        CHECK(preview.contains("If a step fails: restore the power profile (Balanced)") && preview.contains("restore the previous screen brightness"));
        QStringList steps;
        for (const auto &row : e.orderedPreview(*scenes::load("B"))) steps << row.first();
        CHECK(steps.contains("Power recovery") && steps.contains("Brightness recovery"));
    } else if (test == "light") {  // SC-21
        put(automation, R"({"auto":true,"on_ac":"B"})");
        scene("B", R"({"platform_profile":"performance","kbd_backlight":2})");
        e.nextAuto_ = true;
        e.applyScene("B", "automatic");
        idle(e);
        CHECK(step(e, "Keyboard light") == "failed" && e.lastOutcome() == "partial");
        CHECK(profile() == "performance" && e.verify_->isActive());  // the later power profile check still runs
    } else if (test == "ryzen") {  // SC-24
        if (!window.ryzen_) window.ryzen_ = new RyzenTab;
        put(ryzen::profilesDir() + "/Deep.json", R"({"curve_optimizer_all":-40,"coall":-40})");
        scene("B", R"({"cpu_curve":{"profile":"Deep"}})");
        CHECK(ryzen::ExtremeThreshold > -40);
        int asked = 0;
        const auto apply = [&](QMessageBox::StandardButton answer) {
            withDialog([&] { e.apply("B", "manual"); idle(e); }, [&](QWidget *w) {
                auto *box = qobject_cast<QMessageBox *>(w);
                CHECK(box && box->text().contains("-40"));
                ++asked;
                CHECK(!e.busy_);
                ::close(lockFile("scene-write.lock"));  // other scene writers are not held back by the question
                box->button(answer)->click();
            });
        };
        apply(QMessageBox::No);
        CHECK(asked == 1 && e.lastOutcome() == "rejected" && requests("ryzen-co-helper").isEmpty());
        apply(QMessageBox::Yes);
        CHECK(asked == 2 && step(e, "CPU curve") == "returned_ok");
        const auto sent = requests("ryzen-co-helper").last().value("params").toObject();
        CHECK(sent.value("value").toInt() == -40 && sent.value("allow_extreme").toBool());
    } else if (test.startsWith("curve")) {  // RYZ-01 .. RYZ-05: the Curve Optimizer page on a simulated SMU with two CCDs
        ryzenTestDriver = root + "/codename";
        put(ryzenTestDriver, "23");
        // What the SMU runs with: `value` on every core, `own` on CCD0/S0. CCD1/S7 has no physical core.
        const auto curve = [](int value, int own) {
            QJsonArray cores;
            for (int i = 0; i < 15; ++i) cores << QJsonObject{{"ccd", i / 8}, {"slot", i % 8}, {"coper", i ? value : own}};
            const QJsonObject offsets{{"coall", value == own ? QJsonValue(value) : QJsonValue()}, {"cores", cores}};
            put(root + "/curve.json", QJsonDocument(offsets).toJson());
        };
        const auto until = [](auto done) {
            QElapsedTimer t;
            t.start();
            while (!done() && t.elapsed() < 15000) wait(20);
            CHECK(done());
        };
        curve(-10, -20);
        qputenv("CENTURION_RYZEN_CCDS", "2");
        RyzenTab tab;
        tab.resize(1400, 900);
        tab.show();
        const auto refresh = [&] {
            tab.liveReadToken_.clear();
            tab.requestLiveOffsets();
            until([&] { return !tab.liveReadToken_.isEmpty(); });
        };
        const auto slot = [&](int ccd, int s) -> const RyzenTab::Slot & { return tab.slots_[ccd * 8 + s]; };
        const auto writes = [] {
            QList<QJsonObject> out;
            for (const auto &r : requests("ryzen-co-helper")) if (r.value("op").toString().startsWith("set_co")) out << r;
            return out;
        };
        // Saves as `name`; the answer to "all-core or per-core?" is `choice`. Returns the questions and messages on the way.
        const auto save = [&](const char *name, const char *choice) {
            QStringList asked;
            withDialog([&] { tab.saveProfile(); }, [&](QWidget *w) {
                if (auto *input = qobject_cast<QInputDialog *>(w)) { input->setTextValue(name); input->accept(); }
                else if (auto *box = qobject_cast<QMessageBox *>(w)) {
                    asked << box->text();
                    if (auto *b = child<QPushButton>(box, choice)) b->click();
                    else box->button(QMessageBox::Ok)->click();
                }
            });
            return asked;
        };
        const auto saved = [](const char *name) { return QJsonDocument::fromJson(get(ryzen::profilesDir() + '/' + name + ".json")).object(); };
        refresh();
        CHECK(slot(0, 0).entry->text() == "-20" && slot(1, 6).entry->text() == "-10" && slot(1, 7).entry->text().isEmpty());
        if (test == "curvemode") {  // RYZ-01
            slot(1, 2).entry->setText("-15");
            slot(1, 3).disable->setChecked(true);
            tab.setCoreMode(false);
            CHECK(tab.currentState().value("cores").toArray().size() == 8);  // hidden: not part of an apply or a profile
            tab.setCoreMode(true);
            CHECK(slot(1, 2).entry->text() == "-15" && slot(1, 3).disable->isChecked() && slot(1, 4).entry->text() == "-10");
            CHECK(tab.applyPerCore());
            until([&] { return !tab.busy_; });
            QMap<int, int> sent;
            for (const auto &v : writes().last().value("params").toObject().value("entries").toArray())
                sent.insert(v.toObject().value("ccd").toInt() * 8 + v.toObject().value("core").toInt(), v.toObject().value("coper").toInt());
            CHECK(sent.size() == 14 && sent.value(10) == -15 && !sent.contains(11));
            // CCD0 Only puts CCD1 back to 0: the values kept for it are not what the processor runs with.
            until([&] { return !tab.liveReadPending_ && !tab.liveReadInFlight_; });
            refresh();
            CHECK(save("Mine", "Per-core").isEmpty());
            CHECK(tab.applyPerCore());
            until([&] { return !tab.busy_; });
            CHECK(tab.liveNote_->isHidden());
            tab.setCoreMode(false);
            CHECK(tab.applyPerCore());
            until([&] { return !tab.busy_; });
            tab.setCoreMode(true);
            CHECK(slot(1, 2).entry->text() == "-10" && !tab.liveNote_->isHidden());
        } else if (test == "curvedisable") {  // RYZ-02
            slot(0, 0).disable->setChecked(true);
            slot(1, 7).disable->setChecked(true);
            CHECK(slot(0, 0).entry->text().isEmpty());
            refresh();
            CHECK(slot(0, 0).entry->text() == "-20" && !slot(0, 0).disable->isChecked() && slot(0, 0).entry->isEnabled());
            CHECK(slot(1, 7).disable->isChecked() && slot(1, 7).entry->text().isEmpty());  // no such core: nothing to show
            CHECK(!tab.slotsEdited_);
            CHECK(tab.applyPerCore());
            until([&] { return !tab.busy_; });
            const auto first = writes().last().value("params").toObject().value("entries").toArray().first().toObject();
            CHECK(first.value("ccd").toInt() == 0 && first.value("core").toInt() == 0 && first.value("coper").toInt() == -20);
        } else if (test == "curvesave") {  // RYZ-03, RYZ-05
            curve(-10, -10);
            refresh();
            slot(1, 7).disable->setChecked(true);  // no physical core: both ways to write give the same curve
            CHECK(save("Same", "All-core").isEmpty() && saved("Same").value("coall").toInt() == -10);
            slot(0, 3).disable->setChecked(true);  // per-core leaves this core at 0, all-core does not
            auto asked = save("Differs", "All-core");
            CHECK(asked.size() == 1 && asked[0].contains("differs from the per-core offsets"));
            CHECK(saved("Differs").value("coall").toInt() == -10 && saved("Differs").value("cores").toArray().isEmpty());
            CHECK(save("Differs2", "Per-core").size() == 1);
            CHECK(saved("Differs2").value("coall").isNull() && saved("Differs2").value("cores").toArray().size() == 16);
            // Nothing to apply: not saved. Advanced targets alone are something.
            tab.clearCores();
            tab.coall_->clear();
            asked = save("Empty", "OK");
            CHECK(asked.size() == 1 && saved("Empty").isEmpty() && !tab.savedProfileNames().contains("Empty"));
            slot(0, 3).disable->setChecked(true);
            CHECK(save("Empty", "OK").size() == 1 && saved("Empty").isEmpty());
            for (const bool offsets : {true, false}) {
                tab.advanced_->load({{"igpu", -5}}, offsets);
                const char *name = offsets ? "Targets" : "TargetsOnly";
                CHECK(save(name, "OK").isEmpty() && saved(name).value("advanced").toObject().value("igpu").toInt() == -5);
            }
        } else if (test == "curverace") {  // RYZ-04
            put(root + "/curve-slow", "1");
            const auto finish = [&] {
                QFile::remove(root + "/curve-slow");
                until([&] { return !tab.busy_; });
            };
            slot(0, 1).entry->setText("-12");
            CHECK(tab.applyPerCore());
            slot(0, 1).entry->setText("-14");
            CHECK(tab.liveNote_->isHidden());
            finish();
            CHECK(slot(0, 1).entry->text() == "-14" && tab.slotsEdited_ && !tab.liveNote_->isHidden());
            // Applied again without an edit on the way: the fields are the curve.
            CHECK(tab.applyPerCore());
            until([&] { return !tab.busy_; });
            until([&] { return !tab.liveReadPending_ && !tab.liveReadInFlight_; });
            CHECK(tab.liveNote_->isHidden());
            // A profile applied from the tray.
            put(ryzen::profilesDir() + "/Tray.json", R"({"coall":-8,"cores":[]})");
            auto *page = std::exchange(window.ryzen_, &tab);
            tab.setParent(&window);
            for (const bool edit : {true, false}) {
                put(root + "/curve-slow", "1");
                CHECK(tab.applyNamedProfile("Tray"));
                if (edit) tab.coall_->setText("-9");
                finish();
                CHECK(tab.liveNote_->isHidden() == !edit);
            }
            tab.setParent(nullptr);
            window.ryzen_ = page;
        } else {
            CHECK(false);
        }
    } else if (test == "pmversion") {  // RYZ-07
        SmuTelemetryTab tab;
        tab.build();
        QJsonArray cores;
        for (int i = 0; i < 16; ++i) cores << QJsonObject{};
        tab.showSample({{"version", "0x00621202"}, {"sample_ms", 1767000000000LL}, {"cores", cores}});
        CHECK(tab.rawInfo_->text().contains("0x00621202") && tab.version_->text().contains("0x00621202") && tab.status_->text().isEmpty());
        // The values on both pages stay those of the last sample, so they keep its version; the failed read names its own.
        tab.showSample({{"version", "0x00621299"}, {"error", "unsupported_version"}});
        for (auto *label : {tab.rawInfo_, tab.version_}) CHECK(label->text().contains("0x00621202") && !label->text().contains("0x00621299"));
        for (auto *label : {tab.rawStatus_, tab.status_}) CHECK(label->text().contains("0x00621299") && label->text().contains("(PM table 0x00621202)"));
        // Same version, another failure: nothing to tell apart.
        tab.showSample({{"version", "0x00621202"}, {"error", "stale_read"}});
        CHECK(tab.status_->text().count("0x00621202") == 1);
    } else if (test == "approvals") {
        if (!window.ryzen_) window.ryzen_ = new RyzenTab;
        const auto collect = [&] {
            presetapprovals::Report report;
            bool answered = false;
            window.collectApprovals([&](const presetapprovals::Report &r) { report = r; answered = true; });
            QElapsedTimer t;
            t.start();
            while (!answered && t.elapsed() < 15000) wait(20);
            CHECK(answered);
            return report;
        };
        using presetapprovals::Waiting;
        const auto find = [](const presetapprovals::Report &report, Waiting::Kind kind, const char *name) {
            for (const auto &w : report.waiting) if (w.kind == kind && w.name == QLatin1String(name)) return w.reason + '|' + w.usedBy;
            return QString();
        };
        put(ryzen::profilesDir() + "/UV.json", R"({"coall":-10,"advanced":{"tctl":80,"igpu":-5}})");
        put(OptimizeTab::presetsDir() + "/Mine.json", R"({"values":{"vm.swappiness":10}})");
        scene("B", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":55},"cpu_curve":{"profile":"UV"},"fan_table":[1,2,3,4,5,6,7,8,9,10],
            "command":"/bin/true c","studio":{"before":"/bin/true b","after":"/bin/true a","exit":"/bin/true x"}})");
        scene("K", R"({"studio":{"parent":"B"}})");  // what a child inherits needs the same approvals
        scene("T", R"({"tuning":{"profile":"Mine"}})");
        scene("G", R"({"gpu_curve":{"profile":"UV"}})");
        const auto curve = e.approvalRequests(*scenes::load("G"), {});
        CHECK(curve.size() == 1 && curve.first().step == "GPU curve"
              && curve.first().payload == QJsonObject({{"op", "apply_named_profile"}, {"name", "UV"}}));
        const auto needed = e.approvalRequests(*scenes::resolve(*scenes::load("B")), FwattrTab::discover());
        QStringList steps;
        for (const auto &request : needed) steps << request.step;
        CHECK(steps == QStringList({"Firmware limits", "CPU curve", "CPU curve", "Fan curve", "Command",
                                    "Hook · before", "Hook · after", "Hook · exit"}));
        const QJsonObject failure{{"ok", false}, {"rolled_back", false}, {"failure_stage", "restore_previous"},
            {"previous_preset", "A"}, {"restored", QJsonObject{{"per_key", QJsonArray{QJsonObject{{"key","pci.latency_timer"}, {"deferred", 1}}}},
                {"errors", QJsonArray{QJsonObject{{"key","vm.swappiness"},{"error","original refused"}}}}}},
            {"rollback_errors", QJsonArray{QJsonObject{{"key","cpu.epp"},{"error","rollback refused"}}}}};
        const auto details = window.optimize_->issueDetails({{"op","apply_preset"},{"preset","B"},{"replace",true}}, failure);
        CHECK(details.contains("Previous preset: A") && details.contains("Requested preset: B"));
        CHECK(details.contains("original refused") && details.contains("rollback refused") && details.contains("pci.latency_timer"));
        CHECK(details.contains("Rollback incomplete") && details.contains("Back to stock"));
        QString stopped;
        window.optimize_->approveNext(0, {{"Mine", OptimizeTab::presetObject("Mine")}}, {},
            [&](const QString &why) { stopped = why; });
        CHECK(stopped.contains("unlock session ended"));
        auto report = collect();
        CHECK(find(report, Waiting::Scene, "A").isEmpty());  // a power profile needs no approval
        CHECK(find(report, Waiting::Scene, "B").contains("Firmware limits") && find(report, Waiting::Scene, "B").contains("Fan curve"));
        CHECK(!find(report, Waiting::Scene, "K").isEmpty());
        CHECK(find(report, Waiting::CpuTrial, "B").contains("igpu") && !find(report, Waiting::CpuTrial, "B").contains("tctl"));
        CHECK(find(report, Waiting::Preset, "Mine").startsWith("Never approved"));
        for (const auto &w : report.waiting) CHECK(w.kind != Waiting::Preset || w.name == "Mine");  // unused built-ins stay out
        CHECK(!report.notes.isEmpty());  // no tune-helper here: said, not hidden
        // Applying the scene by hand sends exactly the requests that were asked about, so nothing but the trial is left.
        e.apply("B", "manual");
        idle(e);
        report = collect();
        if (!find(report, Waiting::Scene, "B").isEmpty()) std::fprintf(stderr, "still waiting: %s\n", qPrintable(find(report, Waiting::Scene, "B")));
        CHECK(find(report, Waiting::Scene, "B").isEmpty() && find(report, Waiting::Scene, "K").isEmpty());
        CHECK(!find(report, Waiting::CpuTrial, "B").isEmpty());
        // One changed value waits again.
        scene("B", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":60},"cpu_curve":{"profile":"UV"},"command":"/bin/true c"})");
        const auto changed = find(collect(), Waiting::Scene, "B");
        CHECK(changed.contains("Firmware limits") && !changed.contains("CPU curve") && !changed.contains("Command"));
        // Locked, the same scene by hand approves nothing, and neither does the GPU curve it leaves waiting.
        CHECK(find(report, Waiting::Scene, "G").contains("GPU curve"));
        e.apply("G", "manual");
        CHECK(e.approveSteps_);
        idle(e);
        CHECK(e.gpuDeferApprove_);
        unlock::Manager::instance().setUnlocked(false);
        CHECK(!e.gpuDeferApprove_);
        e.apply("B", "manual");
        CHECK(!e.approveSteps_);
        idle(e);
        CHECK(find(collect(), Waiting::Scene, "B").contains("Firmware limits"));
        unlock::Manager::instance().unlocked_ = true;
        unlock::Manager::instance().session_ = 1;
        // The GPU profile of a game start is listed only while a game start would apply it, and until it was applied by hand.
        CHECK(find(collect(), Waiting::GameGpu, "GAMING").isEmpty());
        put(root + "/config/fixture-nvcurve/GAMING.json", "{}");
        put(OptimizeTab::configFile(), R"({"undervolt_gpu":true,"game_scene":"B"})");
        CHECK(find(collect(), Waiting::GameGpu, "GAMING").isEmpty());
        put(OptimizeTab::configFile(), R"({"undervolt_gpu":true})");
        report = collect();
        CHECK(!find(report, Waiting::GameGpu, "GAMING").isEmpty());
        // The count on the Presets page takes in everything but the presets, which the page counts itself.
        CHECK(window.optimize_->otherApprovals() == std::count_if(report.waiting.cbegin(), report.waiting.cend(), [](const Waiting &w) { return w.kind != Waiting::Preset && w.kind != Waiting::Startup; }));
        CHECK(window.optimize_->otherApprovals() > 1);
        // The window: opens once, lists the rows and names the page of the chosen one.
        window.showApprovalList();
        window.showApprovalList();
        const auto dialogs = window.findChildren<QDialog *>("presetApprovalList");
        CHECK(dialogs.size() == 1);
        auto *table = dialogs.first()->findChild<QTreeWidget *>();
        QElapsedTimer t;
        t.start();
        while (!table->topLevelItemCount() && t.elapsed() < 15000) wait(20);
        CHECK(table->topLevelItemCount() == collect().waiting.size());
        auto *open = dialogs.first()->findChild<QPushButton *>("presetApprovalOpen");
        for (int i = 0; i < table->topLevelItemCount(); ++i) {
            table->setCurrentItem(table->topLevelItem(i));
            const auto kind = table->topLevelItem(i)->data(0, Qt::UserRole).toInt();
            CHECK(open->text() == (kind == Waiting::Scene ? "Open Scenes" : kind == Waiting::CpuTrial ? "Open CPU Curve"
                                  : kind == Waiting::GameGpu ? "Open GPU Curve" : "Open Optimizations"));
        }
    } else if (test == "optionswindow") {  // Scene options of the Experimental interface
        scene("DAILY", R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":80},"fan_table":[1,1,2,2,3,4,5,6,7,8]})");
        scene("SILENT", R"({"platform_profile":"low-power","display":{"brightness":40}})");
        // Every kind of value a window could spoil: an unknown icon, a mode that is not offered, an own colour, parent and layers.
        scene("RICH", R"({"display":{"refresh":60},"studio":{"parent":"DAILY","layers":["SILENT"],"icon":"unknown","color":"#123456","exactColor":true,
            "mode":"3840x2160@120","scale":1.1,"hdr":"on","effect":"gone","before":"no-such-program x","after":"echo a | cat","adaptive":true,"cpuLimit":90,"gpuLimit":80,"osd":true,"seconds":7}})");
        // The table's keys are the keys of the result, and it names where each comes from.
        QMap<QString, QString> origin;
        const auto rich = scenes::resolve(*scenes::load("RICH"), nullptr, &origin);
        CHECK(rich && origin.keys() == scenes::settings(*rich).keys());
        CHECK(origin.value("display/brightness") == "SILENT" && origin.value("platform_profile") == "SILENT" && !origin.contains("firmware/ppt_pl1_spl") && !origin.contains("fan_table"));
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        tab.display_ = QJsonDocument::fromJson(R"({"ok":true,"modes":[{"width":2560,"height":1600,"refresh":60.0,"current":false},
            {"width":2560,"height":1600,"refresh":165.0156,"current":true}],"hdr":null,"color_profile":false})").object();
        const auto open = [&](const char *name, auto use) {
            tab.reloadList(name);
            bool done = false;
            withDialog([&] { tab.editStudio(); }, [&](QWidget *w) {
                auto *dialog = qobject_cast<SceneOptionsDialog *>(w);
                if (!dialog || std::exchange(done, true)) return;
                wait(50);
                use(*dialog);
            });
            CHECK(done);
        };
        const auto stored = scenes::load("RICH")->studio;
        open("RICH", [&](SceneOptionsDialog &d) {
            // Nothing shifts between the tabs.
            QSet<int> tops;
            for (int i = 0; i < d.tabs_->count(); ++i) {
                d.tabs_->setCurrentIndex(i);
                wait(30);
                tops.insert(d.tabs_->widget(i)->findChild<QWidget *>("sceneFields")->mapTo(&d, QPoint()).y());
            }
            CHECK(tops.size() == 1);
            auto *mode = d.findChild<QComboBox *>("mode");
            CHECK(mode && mode->count() == 4 && mode->currentText() == "3840x2160@120 (not offered now)" && mode->itemData(1).toString() == "2560x1600@165.0156" && mode->itemText(1).contains("(now)"));
            CHECK(d.findChild<QLabel *>("modeNote")->text().contains("60 Hz"));
            CHECK(d.findChild<QComboBox *>("hdr")->isEnabled() && !d.findChild<QComboBox *>("colorProfile")->isEnabled());  // a stored choice can be removed
            CHECK(d.commandNotes_["before"]->text() == "Program not found: no-such-program" && d.commandNotes_["after"]->text().startsWith("No shell"));
            CHECK(d.works_->text().startsWith("Has no effect"));  // the profile comes from a layer
            CHECK(d.result_->topLevelItemCount() == scenechecks::ordered(origin.keys()).size() && d.result_->topLevelItemCount() == 7);
            CHECK(d.ok_->isEnabled());
            d.ok_->click();
        });
        CHECK(tab.studio_ == stored && tab.fromEditor() == tab.loaded_);
        open("RICH", [&](SceneOptionsDialog &d) {
            d.setOrder({"SILENT", "DAILY"});
            CHECK(d.studio().value("parent").toString() == "SILENT" && d.studio().value("layers").toArray() == QJsonArray{"DAILY"});
            CHECK(d.works_->text().contains("temperature"));  // Custom now
            d.setOrder({"SILENT"});
            CHECK(!d.studio().contains("layers"));
            d.setOrder({"SILENT", "LOST"});
            CHECK(!d.ok_->isEnabled() && d.layersProblem_->text() == "Missing scene: LOST");
            d.setOrder({"DAILY", "SILENT"});
            CHECK(d.studio() == stored && d.ok_->isEnabled());
            d.tones_.at(2)->click();
            CHECK(!d.studio().contains("exactColor") && d.studio().value("color").toString() == sceneicons::tones().at(2));
            auto *menu = d.add_->menu();
            Q_EMIT menu->aboutToShow();
            QStringList offered;
            for (auto *a : menu->actions()) offered << a->text();
            CHECK(offered.contains("A") && !offered.contains("RICH") && !offered.contains("DAILY"));
            d.reject();
        });
        CHECK(tab.studio_ == stored);
        // Without a reply of the display tool the mode is typed, and checked.
        tab.display_ = {};
        open("DAILY", [&](SceneOptionsDialog &d) {
            Q_EMIT d.add_->menu()->aboutToShow();
            for (auto *a : d.add_->menu()->actions()) CHECK(a->text() != "RICH");  // it is built on this one: a circle
            const auto type = [&](const char *text) { d.modeEdit_->setText(text); Q_EMIT d.modeEdit_->textEdited(text); };
            CHECK(d.modeEdit_);
            type("1920x1080");
            CHECK(!d.ok_->isEnabled() && d.modeNote_->text().startsWith("Use WIDTHxHEIGHT@HZ"));
            type("1920x1080@60");
            CHECK(d.ok_->isEnabled() && d.works_->text().contains("Custom"));
            // The editor was reloaded meanwhile: nothing is stored and the window stays open.
            ++tab.editorRevision_;
            QTimer::singleShot(100, &d, [&d] { if (auto *box = d.findChild<QMessageBox *>()) box->accept(); });
            d.ok_->click();
            CHECK(d.isVisible());
            d.reject();
        });
        CHECK(!tab.studio_.contains("mode"));
        QSettings(scenes::dir() + "/.cards.ini", QSettings::IniFormat).setValue("locks/DAILY", true);
        open("DAILY", [&](SceneOptionsDialog &d) {
            CHECK(!d.ok_->isEnabled() && !d.modeEdit_->isEnabled());
            d.reject();
        });
    } else if (test == "options") {  // SC-22, SC-31, K-02
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        tab.setEditor(*scenes::load("A"));
        int warnings = 0;
        withDialog([&] { tab.editStudio(); }, [&](QWidget *w) {
            if (auto *box = qobject_cast<QMessageBox *>(w)) { ++warnings; box->accept(); return; }
            auto *dialog = static_cast<QDialog *>(w);
            if (warnings) { CHECK(dialog->isVisible()); dialog->reject(); return; }  // still open after the message
            QWidget *workload = nullptr;
            for (auto *form : dialog->findChildren<QFormLayout *>())
                for (int row = 0; row < form->rowCount(); ++row) {
                    auto *label = form->itemAt(row, QFormLayout::LabelRole);
                    if (label && qobject_cast<QLabel *>(label->widget()) && static_cast<QLabel *>(label->widget())->text() == "High load scene")
                        workload = form->itemAt(row, QFormLayout::FieldRole)->widget();
                }
            CHECK(workload && workload->isEnabledTo(dialog) == scenes::gpuLoadReadable());
            bool explained = false;
            for (auto *label : dialog->findChildren<QLabel *>()) explained |= label->text().startsWith("Not available here");
            CHECK(explained != scenes::gpuLoadReadable());
            tab.setEditor(*scenes::load("B"));
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        CHECK(warnings == 1);
        // The game scene's note names what the launcher leaves out: the inherited effect, but never the parent's command.
        scene("P", R"({"platform_profile":"performance","studio":{"before":"/bin/true","effect":"fire"}})");
        scene("K", R"({"studio":{"parent":"P","after":"/bin/true","adaptive":true}})");
        CHECK(scenes::windowOnly(*scenes::resolve(*scenes::load("K"))) == QStringList({"effect", "after"}));
        auto *optimize = window.optimize();
        optimize->onDescribe(QJsonDocument::fromJson(R"({"ok":true,"state":{},"boot":{},"tunables":[
            {"key":"vm.swappiness","group":"Memory","home":"","label":"Swappiness","kind":"int","available":true,"current":"60","min":0,"max":200}]})").object());
        CHECK(optimize->gameScene_ && optimize->gameSceneNote_);
        optimize->fillGameScenes();
        const auto choose = [&](const char *name) {
            optimize->gameScene_->setCurrentIndex(optimize->gameScene_->findData(name));
            Q_EMIT optimize->gameScene_->activated(optimize->gameScene_->currentIndex());
            return optimize->gameSceneNote_->text();
        };
        CHECK(choose("K").contains("window: live lighting effect, command after success.") && !optimize->gameSceneNote_->isHidden());
        CHECK(choose("A").isEmpty() && optimize->gameSceneNote_->isHidden());
    } else if (test == "translate") {  // SC-33, K-03
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        scene("B", R"({"platform_profile":"performance","studio":{"recover":true,"after":"/bin/true a"},"command":"/bin/true c"})");
        QStringList plain;
        const auto check = [&](const QString &text) {
            if (text.contains(QRegularExpression("[A-Za-z]{3}")) && !text.contains(QStringLiteral("¤"))) plain << text;
        };
        for (auto *w : tab.findChildren<QWidget *>()) {
            check(w->toolTip());
            if (auto *label = qobject_cast<QLabel *>(w)) check(label->text());
            if (auto *button = qobject_cast<QAbstractButton *>(w)) check(button->text());
            if (auto *edit = qobject_cast<QLineEdit *>(w)) check(edit->placeholderText());
        }
        for (const auto &line : e.preview(*scenes::load("B"))) check(line);
        e.apply("B", "manual");
        idle(e);
        for (const auto &line : std::as_const(e.log_)) check(line);
        for (const auto &c : e.lastComponents().items()) check(scenes::stepLabel(QString::fromStdString(c.step)));
        for (const auto &text : std::as_const(plain)) std::fprintf(stderr, "not translatable: %s\n", qPrintable(text));
        CHECK(plain.isEmpty() && !e.log_.isEmpty());
        CHECK(step(e, "Power profile") == "returned_ok" || step(e, "Power profile") == "verified");
    } else if (test == "values") {
        // Preset values as the store, the verification and its receipt write them (48h review 5).
        const auto same = [](const char *a, const char *b) {
            const auto x = QJsonDocument::fromJson(a).object(), y = QJsonDocument::fromJson(b).object();
            CHECK(!x.isEmpty() && !y.isEmpty() && sameVerificationValues(x, y) == sameVerificationValues(y, x));
            return sameVerificationValues(x, y);
        };
        CHECK(same(R"({"a":60})", R"({"a":60})") && same(R"({"a":60})", R"({"a":"60"})") && same(R"({"a":-1})", R"({"a":"-1"})"));
        CHECK(same(R"({"a":true})", R"({"a":"1"})") && same(R"({"a":false})", R"({"a":"0"})") && same(R"({"a":"bbr"})", R"({"a":"bbr"})"));
        CHECK(!same(R"({"a":60})", R"({"a":61})") && !same(R"({"a":60})", R"({"a":"61"})") && !same(R"({"a":60})", R"({"a":"60x"})"));
        CHECK(!same(R"({"a":60})", R"({"a":60,"b":1})") && !same(R"({"a":60})", R"({"b":60})"));
        CHECK(!same(R"({"a":true})", R"({"a":"true"})") && !same(R"({"a":true})", R"({"a":"0"})") && !same(R"({"a":true})", R"({"a":1})"));
        CHECK(!same(R"({"a":60.5})", R"({"a":"60.5"})") && !same(R"({"a":0})", R"({"a":null})") && !same(R"({"a":[1]})", R"({"a":1})"));
    } else if (test == "source") {  // 48h review 8: a source change that a CO search held back
        const auto online = [](const char *value) { put(root + "/power/ACAD/online", value); };
        const auto hold = [&](int ms) {
            QElapsedTimer t;
            for (t.start(); t.elapsed() < ms; wait(100)) e.pollPower(false);
            idle(e);
        };
        CHECK(e.auto_.enabled && e.ac_ == true && !e.sourcePending_);
        const std::unique_ptr<QObject> search(new QObject);
        // A change that does not last is no change.
        online("0"); hold(1000); online("1"); hold(300);
        CHECK(e.ac_ == true && !e.candidate_);
        auto lease = privileged::acquireCoSearchLease(search.get());
        CHECK(lease);
        online("0"); hold(4500);
        CHECK(e.ac_ == false && e.sourcePending_ && e.active().isEmpty());
        // Unreadable when the search ends: the change is neither lost nor applied blindly.
        CHECK(privileged::releaseCpuCurveLease(lease));
        online("busy"); hold(500);
        CHECK(e.sourcePending_ && e.active().isEmpty());
        // Short AC pulse, then battery again: only a source that held for its whole time is applied.
        online("1"); hold(700); online("0"); hold(2500);
        CHECK(e.sourcePending_ && e.active().isEmpty());
        hold(2200);
        CHECK(!e.sourcePending_ && e.active() == "B");
        // A manual pick after the search wins over the change held back during it.
        lease = privileged::acquireCoSearchLease(search.get());
        online("1"); hold(2400);
        CHECK(lease && e.ac_ == true && e.sourcePending_ && e.active() == "B");
        CHECK(privileged::releaseCpuCurveLease(lease));
        e.apply("B", "manual"); idle(e);
        CHECK(!e.sourcePending_);
        hold(2400);
        CHECK(e.active() == "B");
        // So does a pause; resuming then follows the source of that moment.
        e.sourcePending_ = true;
        CHECK(e.setPaused(true) && !e.sourcePending_);
        hold(2400);
        CHECK(e.active() == "B" && e.setPaused(false));
        idle(e);
        CHECK(e.active() == "A");
        // A CPU curve trial holds the change back too; it follows once the trial is over.
        if (!window.ryzen_) window.ryzen_ = new RyzenTab;
        auto *trial = window.ryzen()->findChild<TrialBar *>();
        CHECK(trial);
        trial->arm([] {});
        online("0"); hold(4500);
        CHECK(e.ac_ == false && e.sourcePending_ && e.active() == "A");
        trial->timer_->stop();  // the trial is over (there is no helper here to answer Keep or Revert)
        CHECK(!window.ryzen()->trialActive());
        hold(4500);
        CHECK(!e.sourcePending_ && e.active() == "B");
        online("1"); hold(2400);
        CHECK(e.active() == "A");
        e.flips_.clear();
        // The flap breaker still counts a change made during a search: battery scene until it is quiet.
        e.flips_ = {e.clock_.elapsed(), e.clock_.elapsed(), e.clock_.elapsed()};
        lease = privileged::acquireCoSearchLease(search.get());
        online("0"); hold(4300);
        CHECK(lease && e.flapHold_ && e.sourcePending_ && e.active() == "A");
        CHECK(privileged::releaseCpuCurveLease(lease));
        hold(4300);
        CHECK(e.active() == "B");
    } else if (test == "tray") {  // one message per change, with the picture of the scene or the power mode
        idle(e);
        Tray tray(&window);
        auto *n = new SentNotifier;
        tray.notifier_ = n;
        auto &watcher = pp::Watcher::instance();
        const auto outside = [&](const char *mode) { put(profileFile(), mode); watcher.check(); };
        watcher.check();
        tray.powerShown_ = "balanced";
        // Fn+Q through three modes: one message, for the last.
        outside("performance"); outside("custom"); outside("low-power");
        CHECK(n->sent.isEmpty());
        wait(1000);
        CHECK(n->sent.size() == 1 && n->sent[0].title == "Power mode: Power Saver" && n->sent[0].body == "Previously: Balanced" && n->sent[0].picture);
        // Round and back to the same mode: nothing changed.
        outside("performance"); outside("low-power");
        wait(1000);
        CHECK(n->sent.size() == 1);
        // A scene that changes the mode is one message, the scene's; the next change is compared with what it left.
        e.apply("B", "manual");
        idle(e);
        wait(1000);
        CHECK(profile() == "performance" && n->sent.size() == 2);
        CHECK(n->sent[1].title == "Scene: B" && n->sent[1].body == "Performance" && n->sent[1].picture && !n->sent[1].buttons);
        // centurion-gamemode applies a scene: it holds the same lock.
        const int fd = lockFile("scene-write.lock");
        outside("balanced");
        wait(1000);
        ::close(fd);
        CHECK(n->sent.size() == 2);
        outside("performance");
        wait(1000);
        CHECK(n->sent.size() == 3 && n->sent[2].body == "Previously: Balanced");
        // Scene messages share a topic: a new one closes the last, whatever the scenes are called.
        e.lastOutcome_ = "partial";
        Q_EMIT e.finished("A", true, {"✗ Fans: refused"});
        CHECK(n->sent.size() == 4 && n->sent[3].body == "Fans: refused" && n->sent[3].buttons == 1 && n->closed.contains(2));
        // The menu: "Applying…" first, then the answer.
        tray.rebuild();
        QAction *entry = nullptr;
        for (auto *menu : tray.menu_->findChildren<QMenu *>())
            for (auto *a : menu->actions()) if ((a->text() == "A" || a->text().endsWith("  A")) && !a->icon().isNull()) entry = a;
        CHECK(entry);
        entry->trigger();
        idle(e);
        CHECK(n->sent.size() == 6 && n->sent[4].body == "Applying…" && n->sent[5].body == "Balanced");
        // Switched off in Health → Notifications.
        QSettings(root + "/config/centurion/gui.ini", QSettings::IniFormat).setValue("notify/off", QStringList{"power"});
        outside("custom");
        wait(1000);
        CHECK(n->sent.size() == 6);
        // The desktop always gets a menu: without one a right click does nothing on Plasma.
        CHECK(tray.contextMenu() == tray.menu_ && !tray.menu_->isEmpty() && !tray.card_);
        if (theme::experimentalEnabled()) {  // on Plasma an empty one, and the entries on a card of our own
            const QByteArray desktop = qgetenv("XDG_CURRENT_DESKTOP");
            qputenv("XDG_CURRENT_DESKTOP", "KDE");
            Tray own(&window);
            qputenv("XDG_CURRENT_DESKTOP", desktop);
            CHECK(own.card_ && own.contextMenu() == own.shell_ && own.shell_->isEmpty() && !own.menu_->isEmpty());
            const auto press = [&own](int k) { QKeyEvent key(QEvent::KeyPress, k, Qt::NoModifier); QApplication::sendEvent(own.card_, &key); };
            const auto rightClick = [&own] { wait(450); Q_EMIT own.shell_->aboutToShow(); wait(50); };
            rightClick();
            CHECK(own.card_->isVisible() && own.card_->drawn() && own.shell_->isEmpty());
            QAction *scenesPage = nullptr;
            for (auto *a : own.menu_->actions()) if (a->menu() && a->text() == "Scene") scenesPage = a;
            CHECK(scenesPage && scenesPage->property(TrayMenu::VALUE) == e.active());
            own.card_->activate(scenesPage);
            CHECK(own.card_->isVisible() && own.card_->title_->text() == "Scene" && own.card_->path_.size() == 1);
            press(Qt::Key_Left);
            CHECK(own.card_->isVisible() && own.card_->path_.isEmpty());
            // Closing before the watchdog fires must not leave it armed for a later popup.
            own.cardCheck_.start();
            press(Qt::Key_Escape);
            CHECK(own.card_ && !own.card_->isVisible() && !own.cardCheck_.isActive());
            // Every entry on every page has a picture.
            const auto pictured = [](const auto &self, const QMenu *menu) -> bool {
                for (const auto *a : menu->actions())
                    if (!a->isSeparator() && (a->icon().isNull() || (a->menu() && !self(self, a->menu())))) return false;
                return true;
            };
            CHECK(pictured(pictured, own.menu_));
            QMenu effects;
            LightingAccess access;  // the window has none without the keyboard
            ReactiveLighting live(access);
            live.addMenuActions(&effects);
            const auto known = [](const auto &self, const QMenu *menu) -> bool {
                for (const auto *a : menu->actions())
                    if (!a->isSeparator() && (!trayicons::find(trayicons::EFFECTS, a->data().toString()) || (a->menu() && !self(self, a->menu())))) return false;
                return true;
            };
            CHECK(!effects.isEmpty() && known(known, &effects));
            for (const char *name : {"Gaming X3D", "Intel gaming hybrid", "Competitive", "Low latency desktop", "Intel compile throughput", "CO validation",
                                     "Quiet battery", "Auto Desktop", "Auto Gaming", "Auto Power saving", "Auto Throughput"})
                CHECK(trayicons::preset(name).name[0]);
            CHECK(!trayicons::preset("My own").name[0]);
            // An entry acts, the card stays on its page and shows what changed. The entries are new ones by then.
            rightClick();
            own.card_->activate(own.card_->model_->actions().first());
            const auto pauseRow = [&own]() -> QAbstractButton * {
                for (auto *w : own.card_->rows_)
                    if (auto *row = qobject_cast<QAbstractButton *>(w); row && row->text() == "Pause scenes") return row;
                return nullptr;
            };
            const QPointer<QAbstractButton> row = pauseRow();
            CHECK(row);
            const bool paused = e.paused();
            for (const bool now : {!paused, paused}) {
                row->click();
                wait(300);
                CHECK(own.card_->isVisible() && own.card_->title_->text() == "Scene" && e.paused() == now && row && row == pauseRow());
                QAction *entry = nullptr;
                for (auto *a : own.card_->page()->actions()) if (a->text() == "Pause scenes") entry = a;
                CHECK(entry && entry->isChecked() == now);
            }
            // The scene that is active moves with a change from outside.
            e.apply("A", "manual");
            idle(e);
            wait(300);
            CHECK(own.card_->isVisible() && own.card_->page()->menuAction()->property(TrayMenu::VALUE) == e.active());
            // It starts at the icon and opens to the right; where the screen ends, it moves left and stays whole.
            const QRect screen = QGuiApplication::primaryScreen()->availableGeometry();
            own.cardCheck_.start();
            own.card_->popup({screen.left() + 100, screen.bottom() - 10});
            CHECK(own.card_ && !own.cardCheck_.isActive());
            CHECK(own.card_->geometry().left() == screen.left() + 100 - TrayPopup::ICON_HALF && own.card_->geometry().bottom() < screen.bottom() - 10);
            own.card_->popup({screen.right() - 20, screen.bottom() - 10});
            CHECK(screen.contains(own.card_->geometry()) && own.card_->geometry().right() > screen.right() - 20);
            // A question on top blocks the card, which would lie over it and take every click: it closes.
            {
                QMessageBox question;
                QTimer::singleShot(100, &question, &QDialog::accept);
                bool closed = false;
                QTimer::singleShot(50, &question, [&] {
                    CHECK(own.card_);
                    closed = !own.card_->isVisible();
                });
                question.exec();
                CHECK(closed && own.card_ && !own.cardCheck_.isActive());
                wait(450);
                own.card_->popup({screen.right() - 20, screen.bottom() - 10});
                CHECK(own.card_->isVisible());
            }
            // A window needs the place: its entry closes the card.
            QAction *show = nullptr;
            for (auto *a : own.menu_->actions()) if (a->text() == "Show window" || a->text() == "Hide window") show = a;
            CHECK(show);
            show->disconnect(&own);
            own.card_->activate(show);
            CHECK(!own.card_->isVisible());
            // A card that never comes up: the desktop has the entries at the next right click.
            own.cardCheck_.start();
            own.cardRefresh_.start();
            own.openCard();  // a queued right click must be harmless after fallback
            own.giveMenuToDesktop();
            own.giveMenuToDesktop();  // fallback is idempotent
            wait(50);
            CHECK(!own.card_ && !own.cardCheck_.isActive() && !own.cardRefresh_.isActive());
            CHECK(own.contextMenu() == own.menu_ && !own.menu_->isEmpty());
            Q_EMIT own.contextMenu()->aboutToShow();
            CHECK(!own.menu_->isEmpty() && !own.menuOpen());
        }
    } else if (test == "grid") {  // the scenes as tiles
        for (const char *name : {"C", "D", "E", "F", "G"}) scene(name, R"({"platform_profile":"custom","studio":{"icon":"🎮","color":"#00ff00","effect":"wave"}})");
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.resize(1200, 760);
        tab.show();
        wait(100);
        auto *list = tab.list_;
        CHECK(list->count() == 7);
        const auto rect = [&](int i) { return list->visualItemRect(list->item(i)); };
        if (theme::experimentalEnabled()) {
            // The selected scene stands in the middle, larger than its neighbours, which mirror each other.
            const int middle = list->currentRow(), n = list->count();
            const QRect centre = rect(middle), before = rect((middle + n - 1) % n), after = rect((middle + 1) % n);
            CHECK(std::abs(centre.center().x() - list->viewport()->rect().center().x()) <= 2);
            CHECK(before.width() < centre.width() && std::abs(before.width() - after.width()) <= 1);
            // Rejected options stand behind one key of Last Apply, with their reasons in full.
            auto *key = tab.findChild<QPushButton *>("applyExceptions");
            CHECK(key && key->isHidden());
            const QString reason = QString(300, 'x') + " <refused>";
            tab.state_->lastApply_ = "-";
            tab.state_->stepsHead_ = "<b>C</b> · 10:56 · manual";
            tab.state_->steps_ = {{"Fan curve", "verified", "Confirmed by readback", {}}, {"Optimizations", "partial", "Partial or skipped changes", reason}};
            tab.syncLastApply();
            CHECK(!key->isHidden() && key->text().contains("1") && key->toolTip().contains("Optimizations") && !key->toolTip().contains("Fan curve"));
            const auto popup = [&]() -> QString {
                key->click();
                auto *open = QApplication::activePopupWidget();
                auto *text = open ? open->findChild<QLabel *>("applyDetails") : nullptr;
                const QString shown = text ? text->text() : QString();
                if (open) open->close();
                return shown;
            };
            CHECK(popup().contains(reason.toHtmlEscaped()));
            tab.state_->steps_.clear();
            tab.state_->rejected_ = "CO search is running";
            tab.syncLastApply();
            CHECK(!key->isHidden() && popup().contains("CO search is running"));
            tab.state_->rejected_.clear();
            tab.syncLastApply();
            CHECK(key->isHidden());
            // Last Apply: the ring on top in the middle, the key to the rejected options at the bottom edge.
            tab.state_->steps_ = {{"Fan curve", "verified", "Confirmed by readback", {}}, {"Optimizations", "partial", "Partial or skipped changes", reason}};
            tab.syncLastApply();
            wait(100);
            const auto *card = key->parentWidget();
            const QWidget *ring = nullptr;
            for (const auto *w : card->findChildren<QWidget *>()) if (dynamic_cast<const dials::Ring *>(w)) ring = w;
            CHECK(ring && std::abs(ring->geometry().center().x() - card->rect().center().x()) <= 1);
            for (const auto *w : card->findChildren<QLabel *>())
                if (w->isVisible()) CHECK(w->y() > ring->geometry().bottom() && w->geometry().bottom() < key->y());
            CHECK(card->contentsRect().bottom() - key->geometry().bottom() <= 2 * theme::GAP_L);
            // The panels beside it: fields and keys at the same places, rows at the same heights.
            const auto at = [&](const QWidget *w) { return QRect(w->mapTo(&tab, QPoint(0, 0)), w->size()); };
            const auto inside = [&](const QWidget *w) {
                const QWidget *box = w;
                while (!qobject_cast<const QGroupBox *>(box)) box = box->parentWidget();
                return at(w).translated(-at(box).topLeft());
            };
            const QRect profile = inside(tab.profile_), command = inside(tab.command_), clear = inside(tab.fwClear_);
            const auto *shortcutClear = tab.shortcut_->parentWidget()->findChildren<QPushButton *>().last();
            CHECK(profile.left() == command.left() && std::abs(profile.right() - command.right()) <= 1);
            CHECK(clear.width() == inside(shortcutClear).width() && std::abs(clear.right() - inside(shortcutClear).right()) <= 1);
            CHECK(std::abs(inside(tab.fwSummary_).right() - inside(tab.shortcut_).right()) <= 1);
            const int pitch = inside(tab.fwSummary_).center().y() - profile.center().y();
            CHECK(std::abs(inside(tab.shortcutNote_->parentWidget()).center().y() - inside(tab.shortcut_).center().y() - pitch) <= 2);
            CHECK(std::abs((centre.center().x() - before.center().x()) - (after.center().x() - centre.center().x())) <= 2);
        } else {
            int columns = 1;
            while (columns < 7 && rect(columns).top() == rect(0).top()) ++columns;
            CHECK(columns >= 2 && columns <= 4 && rect(columns).left() == rect(0).left() && rect(columns).top() == rect(0).bottom() + 1);
            CHECK(rect(columns - 1).right() < list->viewport()->width() && rect(columns - 1).right() > list->viewport()->width() - columns - 2);
        }
        CHECK(list->item(2)->text() == "C" && list->item(2)->toolTip() == "C\nCustom · RGB");
        // Search finds a scene by what it sets, as before.
        tab.sceneSearch_->setText("rgb");
        CHECK(list->item(1)->isHidden() && !list->item(2)->isHidden());
        tab.sceneSearch_->clear();
        // The order of the tiles is kept.
        CHECK(list->model()->moveRow({}, 6, {}, 0));
        CHECK(scenes::cardOrder().first() == "G");
        tab.reloadList();
        CHECK(list->item(0)->text() == "G");
        // Automation and the lock are badges, and words in the tooltip.
        auto automatic = e.autoConfig();
        automatic.enabled = true;
        automatic.onAc = "G";
        e.setAuto(automatic);
        idle(e);
        QSettings(scenes::dir() + "/.cards.ini", QSettings::IniFormat).setValue("locks/G", true);
        tab.reloadList();
        CHECK(list->item(0)->toolTip().contains("On AC power · Locked") && list->item(0)->text() == "G");
        // Scene options offers the pictures by name and stores the character older versions know.
        withDialog([&] { tab.reloadList("D"); tab.editStudio(); }, [&](QWidget *w) {
            if (auto *dialog = qobject_cast<SceneOptionsDialog *>(w)) {
                const auto all = sceneicons::icons();
                CHECK(dialog->icons_.size() == all.size() && dialog->icons_.at(all.indexOf("🎮"))->isChecked());
                dialog->icons_.at(all.indexOf("search"))->click();
                dialog->ok_->click();
                return;
            }
            for (auto *box : w->findChildren<QComboBox *>()) {
                if (box->currentData().toString() != "🎮") continue;
                CHECK(box->currentText() == "Gamepad" && box->count() == sceneicons::icons().size() + 1 && !box->itemIcon(1).isNull());
                box->setCurrentIndex(box->findData("search"));
            }
            w->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        CHECK(tab.fromEditor().studio.value("icon").toString() == "search");
    } else CHECK(false);
    std::puts("scenes: ok");
    std::fflush(nullptr);
    ::_exit(0);
}
