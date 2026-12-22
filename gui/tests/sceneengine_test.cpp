// The real SceneEngine and ScenesTab against a fake helper and platform profile, one scenario per process
// (centurion-hometab-test --scenes NAME). Built with -fno-access-control: the scenarios read engine state directly.
// The test binary is its own pkexec (CENTURION_PRIVILEGED_FIXTURE): started with a helper path it plays the helper.
#include "../src/bundle.h"
#include "../src/mainwindow.h"
#include "../src/platformprofile.h"
#include "../src/privileged.h"
#include "../src/scenes.h"
#include "../src/scenestab.h"
#include "../src/theme.h"
#include "../src/unlock.h"

#include <QtWidgets>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace sysinfo { extern QString testPower; }
namespace pp { extern QString testClassDir; }
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::fflush(nullptr); ::_exit(1); } } while (false)

static QString root;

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

int sceneTestHelper(int, char **argv) {
    const QString dir = qEnvironmentVariable("CENTURION_SCENE_TEST_ROOT");
    if (dir.isEmpty()) return 1;  // another mode of this test binary: no helper there
    root = dir;
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) return 1;
    const auto request = QJsonDocument::fromJson(in.readLine()).object();
    const QString helper = QFileInfo(QString::fromLocal8Bit(argv[1])).fileName();
    QJsonObject reply{{"ok", true}};
    if (helper == "legion-profile-helper" && request.contains("profile")) {
        put(profileFile(), request.value("profile").toString().toUtf8());
        reply["effective"] = request.value("profile");
        reply["verified"] = true;
    }
    if (helper == "tune-helper" && request.value("op").toString() == "scene_command") {
        const QString approved = dir + "/approved/" + QString::fromLatin1(request.value("command").toString().toUtf8().toHex());
        if (request.value("approve").toBool()) put(approved, "1");
        else if (!QFile::exists(approved)) reply = {{"ok", false}, {"error", "not approved"}, {"scene_approval_required", true}};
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

    QApplication app(argc, argv);
    theme::load();
    theme::apply(app);
    scene("A", R"({"platform_profile":"balanced"})");
    scene("B", R"({"platform_profile":"performance"})");
    const QString automation = QFileInfo(scenes::dir()).path() + "/scenes.json";
    if (test == "rule" || test == "tab")
        put(automation, R"({"auto":true,"on_ac":"A","on_battery":"Gone","on_resume":true,"rules":[{"process":"foo","scene":"B","gamemode":false}]})");
    MainWindow window;
    SceneEngine &e = *window.scenes();
    unlock::Manager::instance().unlocked_ = true;
    unlock::Manager::instance().session_ = 1;
    QStringList messages;
    QObject::connect(&e, &SceneEngine::finished, [&](const QString &, bool, const QStringList &log) { messages << log.join(' '); });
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
    } else if (test == "rule") {  // SC-10
        e.apply("A", "manual");
        idle(e);
        e.ac_ = true;
        e.rulePending_ = true;
        e.rulePendingBase_ = "A";
        e.rulePendingBaseProfile_ = "balanced";
        e.rulePendingProfile_ = "performance";
        e.nextAuto_ = true;
        e.applyScene("B", "automatic process rule", state().value("scene_generation").toString());
        idle(e);
        CHECK(!e.ruleOwner_.isEmpty() && profile() == "performance");
        e.resumePassesLeft_ = 2;
        e.resumePass();
        idle(e);
        CHECK(!e.ruleOwner_.isEmpty() && e.active() == "B" && profile() == "performance");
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
        const auto revision = tab.editorRevision_;
        tab.captureDiscarded();
        CHECK(tab.status_->text().contains("Capture again") && revision == tab.editorRevision_);
        unlock::Manager::instance().unlocked_ = false;
        CHECK(!tab.saveCurrent() && tab.status_->text().contains("Unlock"));
        unlock::Manager::instance().unlocked_ = true;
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
        put(automation, R"({"auto":true,"on_ac":"A"})");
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
        bundle::importFrom(root + "/import.json", &window, [&](const QString &r) { result = r; });
        QElapsedTimer t;
        t.start();
        while (result.isEmpty() && t.elapsed() < 5000) wait(20);
        CHECK(asked && QFile::exists(scenes::dir() + "/A.json") && !QFile::exists(scenes::dir() + "/v1.2.json"));
        const auto imported = QJsonDocument::fromJson(get(automation)).object();
        CHECK(imported.value("on_ac").toString() == "A" && !imported.value("auto").toBool());
    } else CHECK(false);
    std::puts("scenes: ok");
    std::fflush(nullptr);
    ::_exit(0);
}
