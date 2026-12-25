// The real SceneEngine and ScenesTab against a fake helper and platform profile, one scenario per process
// (centurion-hometab-test --scenes NAME). Built with -fno-access-control: the scenarios read engine state directly.
// The test binary is its own pkexec (CENTURION_PRIVILEGED_FIXTURE): started with a helper path it plays the helper.
#include "../src/bundle.h"
#include "../src/cpustressbox.h"
#include "../src/diagsources.h"
#include "../src/mainwindow.h"
#include "../src/notify.h"
#include "../src/optimizetab.h"
#include "../src/fwattrtab.h"
#include "../src/platformprofile.h"
#include "../src/presetapprovals.h"
#include "../src/privileged.h"
#include "../src/ryzentab.h"
#include "../src/sceneicons.h"
#include "../src/scenes.h"
#include "../src/scenestab.h"
#include "../src/theme.h"
#include "../src/tray.h"
#include "../src/unlock.h"
#include "../src/userhelper.h"

#include <QDBusMessage>
#include <QtWidgets>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace sysinfo { extern QString testPower; }
namespace pp { extern QString testClassDir; }
extern QString fwattrTestWmiDevices;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::fflush(nullptr); ::_exit(1); } } while (false)

static QString root;
// The window's Overview page refreshes itself in a longer test: no GPU, no helper (hometab_test.cpp).
extern std::function<bool()> testOverviewGpu;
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
    QTemporaryDir dir;
    CHECK(dir.isValid());
    root = dir.path();
    QDir().mkpath(root + "/run/centurion");
    QFile::setPermissions(root + "/run", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("CENTURION_SCENE_TEST_ROOT", root.toUtf8());
    pp::testClassDir = root + "/platform-profile";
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
        QDir().mkpath(fwattrTestWmiDevices + "/DC2A8805-3A8C-41BA-A6F7-092E0089CD3B");
        put(root + "/cache/centurion/fwattr-ranges.json", R"({"ppt_pl1_spl":{"wmae_verified":true,"min":15,"max":120,"default":55}})");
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
        CHECK(tab.refresh_->currentText().startsWith("60 Hz"));  // within half a hertz: that panel mode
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
    } else if (test == "import") {  // SC-15, SC-16
        scene("Game (1)", R"({"platform_profile":"balanced"})");
        put(automation, R"({"auto":false,"rules_on":true,"on_ac":"A"})");  // rules alone act on their own, too
        const QString file = root + "/export.json";
        QString error;
        CHECK(!bundle::exportTo(file, &error).isEmpty());
        CHECK(get(file).contains("\"A\"") && !get(file).contains("Game (1)"));  // the list never shows that name
        put(root + "/import.json", get(file).replace("\"B\"", "\"v1.2\""));
        CHECK(QFile::remove(scenes::dir() + "/A.json") && QFile::remove(automation));
        bool asked = false;
        QTimer answer;
        QObject::connect(&answer, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            asked |= box->text().contains("switches scenes automatically");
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
    } else if (test == "log") {  // SC-20, SC-29
        e.liveTransaction_ = "late";
        e.liveScene_ = "B";
        e.endLiveWatch("deferred_failed", "stream lost");
        CHECK(messages.last().contains("stream lost"));
        const auto saved = [] { return get(diagsrc::savedLogPath(diagsrc::SavedLog::SceneTransactions)); };
        const auto record = QJsonDocument::fromJson(saved().trimmed()).object();
        CHECK(record.value("transaction_id").toString() == "late" && record.value("outcome").toString() == "deferred_failed");
        CHECK(record.value("components").toArray().first().toObject().value("detail").toString() == "stream lost");
        // A transaction longer than the live list: its saved record is shown whole.
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.show();
        QJsonArray parts;
        for (int i = 0; i < 210; ++i) parts.append(QJsonObject{{"step", QStringLiteral("S%1").arg(i)}, {"state", "failed"}, {"detail", "saved"}});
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
                static_cast<QDialog *>(w)->reject();
                return;
            }
        });
        CHECK(rows == 210);
    } else if (test == "limits") {  // SC-17, SC-23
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
        const auto needed = e.approvalRequests(*scenes::resolve(*scenes::load("B")), FwattrTab::discover());
        QStringList steps;
        for (const auto &request : needed) steps << request.step;
        CHECK(steps == QStringList({"Firmware limits", "CPU curve", "CPU curve", "Fan curve", "Command",
                                    "Hook · before", "Hook · after", "Hook · exit"}));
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
            CHECK(open->text() == (kind == Waiting::Scene ? "Open Scenes" : kind == Waiting::CpuTrial ? "Open CPU Curve" : "Open Optimizations"));
        }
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
            for (auto *a : menu->actions()) if (a->text().endsWith("  A") && !a->icon().isNull()) entry = a;
        CHECK(entry);
        entry->trigger();
        idle(e);
        CHECK(n->sent.size() == 6 && n->sent[4].body == "Applying…" && n->sent[5].body == "Balanced");
        // Switched off in Health → Notifications.
        QSettings(root + "/config/centurion/gui.ini", QSettings::IniFormat).setValue("notify/off", QStringList{"power"});
        outside("custom");
        wait(1000);
        CHECK(n->sent.size() == 6);
    } else if (test == "grid") {  // the scenes as tiles
        for (const char *name : {"C", "D", "E", "F", "G"}) scene(name, R"({"platform_profile":"custom","studio":{"icon":"🎮","color":"#00ff00","effect":"wave"}})");
        ScenesTab tab(&window, new SceneTabState(&e));
        tab.resize(1200, 760);
        tab.show();
        wait(100);
        auto *list = tab.list_;
        CHECK(list->count() == 7);
        const auto rect = [&](int i) { return list->visualItemRect(list->item(i)); };
        int columns = 1;
        while (columns < 7 && rect(columns).top() == rect(0).top()) ++columns;
        CHECK(columns >= 2 && columns <= 4 && rect(columns).left() == rect(0).left() && rect(columns).top() == rect(0).bottom() + 1);
        CHECK(rect(columns - 1).right() < list->viewport()->width() && rect(columns - 1).right() > list->viewport()->width() - columns - 2);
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
