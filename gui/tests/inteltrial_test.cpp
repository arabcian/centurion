// Trial, profile and status handling on the real IntelTab: what a request holds and what is shown. Root helpers are the
// privileged:: stand-ins below: nothing is written anywhere.
#include "../src/diagreportview.h"
#include "../src/inteltab.h"
#include "../src/privileged.h"
#include "../src/systemdiagnostics.h"
#include "../src/trialbar.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <cstdlib>
#include <utility>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)

namespace {
QString pendingOp;
bool pendingHold = false;
QJsonObject pendingRequest;
QString dialogs;  // texts of the message boxes shown; each is answered with its default (No / OK)
privileged::Callback pendingReply;
void reply(privileged::Result r) { std::exchange(pendingReply, {})(r); }
}
namespace privileged {
QString helperPath(const QString &) { return QStringLiteral("/nonexistent-centurion-test/helper"); }
QString pkexecPath() { return {}; }
QString Result::message() const { return error; }
QStringList activeOperations() { return {}; }
QStringList operationHistory() { return {}; }
bool resourceActive(const QString &) { return false; }
bool coSearchActive() { return false; }
void dropKeptPassword() {}
void run(const QString &, const QJsonObject &payload, QObject *, Callback cb, int) {
    pendingOp = payload.value(QStringLiteral("op")).toString();
    pendingRequest = payload;
    pendingHold = payload.value(QStringLiteral("hold")).toBool();
    pendingReply = std::move(cb);
}
void run(const QString &, const QByteArray &payload, QObject *context, Callback cb, int timeout) {
    run(QString(), QJsonDocument::fromJson(payload).object(), context, std::move(cb), timeout);
}
void runUntilExit(const QString &h, const QJsonObject &payload, QObject *ctx, Callback cb, int timeout,
                  std::function<void()>, std::uint64_t) { run(h, payload, ctx, std::move(cb), timeout); }
}  // namespace privileged
namespace smart { bool silentHelperAccess() { return true; } }

// The voltage-domain report is not opened here; the real ones pull in every diagnostics source.
DiagReportView::DiagReportView(QWidget *parent) : QWidget(parent) {}
void DiagReportView::setReport(const diag::Report &) {}
diag::Finding &diag::Report::add(diag::Level, const QString &, const QString &, const QString &) { return findings.emplaceBack(); }
diag::Table systemdiagnostics::cpuTopology(const QString &) { return {}; }

struct IntelTabTestAccess {
    IntelTab &t;
    void apply() { t.runOp({{"op", "apply"}}); }
    void pressApply() { t.applySelected(); }
    void saveBoot() { t.saveBoot(); }
    static bool bootConfig(const QString &path, QJsonObject &cfg) { QString e; return IntelTab::readBootConfig(path, cfg, e) == e.isEmpty() && e.isEmpty(); }
    void import(const QString &path) { t.importThrottleStopFile(path, 0); }
    void setCore(bool on) { t.volt_[0].on->setChecked(on); }
    bool linked() { return t.link_->isChecked(); }
    void tickGroups(bool on) { t.groupsOn_->setChecked(on); }
    QString logText() { return t.log_->toPlainText(); }
    void clearLog() { t.log_->clear(); }
    QString info() { return t.info_->text(); }
    QComboBox *profiles() { return t.profileCombo_; }
    bool loadSaved(const QString &name) { return t.loadProfile(name); }
    void reload() { t.reloadProfiles(); }
    TrialBar *trial() { return t.trial_; }
    void read(bool quiet = false) { t.readStatus(quiet); }
    bool keysOn() { return std::any_of(t.buttons_.cbegin(), t.buttons_.cend(), [](auto *b) { return b->isEnabled(); }); }
    void tick() { t.tjOn_->setChecked(true); t.pl1_.on->setChecked(true); }
    void load(const QJsonObject &p) { t.setProfile(p); }
    QJsonObject profile() { return t.currentProfile(); }
    bool shutdown() { return t.prepareForShutdown(); }
    void revertNow() { t.trial_->findChildren<QPushButton *>().last()->click(); }
};

namespace {
QJsonObject plane(double mv) { return {{"mv", mv}, {"status", 0}}; }
QJsonObject term(double watts, double seconds) { return {{"watts", watts}, {"seconds", seconds}, {"enabled", true}}; }

/// A Coffee Lake-like reading; `more` replaces whole sections.
privileged::Result status(const QJsonObject &more = {}) {
    QJsonObject s{{"ok", true}, {"uv_floor_mv", -200},
        {"voltage", QJsonObject{{"core", plane(0)}, {"cache", plane(0)}, {"gpu", plane(0)}, {"uncore", plane(0)}, {"analogio", plane(0)}}},
        {"power", QJsonObject{{"pl1", term(65, 28)}, {"pl2", term(90, 0.002)}, {"locked", false}}},
        {"hwp", QJsonObject{{"min_pct", 10}, {"max_pct", 100}}},
        {"uncore", QJsonObject{{"min_khz", 800000}, {"max_khz", 4000000}, {"initial_min_khz", 800000}, {"initial_max_khz", 4000000}}},
        {"turbo_ratio", QJsonObject{{"programmable", true}, {"base", 26}, {"stock_max", 50}, {"current_max", 50},
            {"stock", QJsonArray{50, 49, 48, 47, 0, 0, 0, 0}}, {"current", QJsonArray{50, 49, 48, 47, 0, 0, 0, 0}}}}};
    for (auto it = more.begin(); it != more.end(); ++it) s[it.key()] = it.value();
    return {true, s, {}};
}
QJsonObject power(const QJsonObject &profile, const char *key) { return profile.value("power").toObject().value(QLatin1String(key)).toObject(); }

int profiles() {
    QTimer closer;
    closer.setInterval(0);
    QObject::connect(&closer, &QTimer::timeout, [] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) { dialogs += box->text(); box->close(); }
    });
    closer.start();
    IntelTab tab;
    IntelTabTestAccess a{tab};
    const auto read = [&](const QJsonObject &more = {}) { a.read(); reply(status(more)); };
    const auto sent = [&] { pendingRequest = {}; dialogs.clear(); a.pressApply(); return !pendingRequest.isEmpty(); };

    // INT-11: a plane the CPU has not confirmed yet stays in the profile, and nothing is applied before the first read.
    const QJsonObject memss{{"voltage", QJsonObject{{"memss", -20}, {"ngu", -10}}}};
    a.load(memss);
    CHECK(a.profile().value("voltage").toObject().value("memss").toDouble() == -20);
    CHECK(!sent() && !dialogs.isEmpty());
    pendingRequest = {};
    a.saveBoot();
    CHECK(pendingRequest.isEmpty());
    QJsonObject arl;
    for (const char *k : {"core", "cache", "gpu", "memss", "ngu"}) arl[QLatin1String(k)] = plane(0);
    read({{"voltage", arl}});
    CHECK(a.profile().value("voltage").toObject().value("ngu").toDouble() == -10);
    // On a CPU without them they go, and that is said.
    read();
    CHECK(!a.profile().value("voltage").toObject().contains("memss"));
    CHECK(a.logText().contains("voltage.memss"));

    // INT-02: each imported plane keeps its own value.
    QTemporaryDir dir;
    const auto write = [&dir](const char *name, const QByteArray &text) {
        QFile f(dir.filePath(QLatin1String(name)));
        return f.open(QIODevice::WriteOnly) && f.write(text) == text.size() ? f.fileName() : QString();
    };
    a.load({});
    CHECK(a.linked());
    a.import(write("ts.ini", "[ThrottleStop]\nFIVRVoltage00=0xF8000000\nFIVRVoltage20=0xFC000000\n"));
    QJsonObject v = a.profile().value("voltage").toObject();
    CHECK(v.value("core").toDouble() == -62.5 && v.value("cache").toDouble() == -31.3);
    CHECK(!a.linked());

    // INT-01: the Apply button asks for the ticked planes only.
    a.load({{"voltage", QJsonObject{{"core", -50}, {"cache", -50}}}});
    CHECK(sent() && pendingOp == "apply" && pendingRequest.value("selected_only").toBool());
    // INT-03: a rollback that failed is shown, and stays shown after the next reading.
    reply({true, {{"ok", false}, {"state", "unknown"}, {"note", "locked note"},
                  {"rollback", QJsonArray{QJsonObject{{"what", "voltage.core"}, {"ok", false}, {"message", "readback differs"}}}}}, {}});
    CHECK(a.logText().contains("voltage.core") && a.logText().contains("readback differs") && a.logText().contains("locked note"));
    CHECK(a.info().contains("Hardware state unknown"));
    reply(status());
    CHECK(a.info().contains("Hardware state unknown"));
    tab.applyReset();
    reply({true, {{"ok", true}}, {}});
    reply(status());
    CHECK(!a.info().contains("Hardware state unknown"));

    // INT-04: limits the firmware has locked are not taken from a profile.
    const QJsonObject limits{{"power", QJsonObject{{"pl1", QJsonObject{{"watts", 42}, {"seconds", 51}}}}}};
    read({{"power", QJsonObject{{"pl1", term(65, 28)}, {"pl2", term(90, 0.002)}, {"locked", true}}}});
    a.clearLog();
    a.load(limits);
    CHECK(power(a.profile(), "pl1").isEmpty() && a.logText().contains("power.pl1"));
    read();

    // INT-05: a side the profile leaves out is not written.
    a.load({{"hwp", QJsonObject{{"min_pct", 70}, {"max_pct", 90}}}, {"uncore", QJsonObject{{"min_khz", 2000000}, {"max_khz", 3000000}}}});
    a.load({{"hwp", QJsonObject{{"max_pct", 55}}}, {"uncore", QJsonObject{{"max_khz", 2500000}}}});
    CHECK(a.profile().value("hwp").toObject() == (QJsonObject{{"max_pct", 55}}));
    CHECK(a.profile().value("uncore").toObject() == (QJsonObject{{"max_khz", 2500000}}));
    read();
    CHECK(a.profile().value("uncore").toObject() == (QJsonObject{{"max_khz", 2500000}}));

    // INT-07: the table is as long as the profile's; unticking offers the CPU's groups again.
    a.load({{"turbo_ratios", QJsonArray{49, 48, 46, 45}}});
    CHECK(a.profile().value("turbo_ratios").toArray() == (QJsonArray{49, 48, 46, 45}));
    a.load({{"turbo_ratios", QJsonArray{49, 48}}});
    read();
    CHECK(a.profile().value("turbo_ratios").toArray() == (QJsonArray{49, 48}));
    a.tickGroups(false);
    a.tickGroups(true);
    CHECK(a.profile().value("turbo_ratios").toArray().size() == 4);

    // INT-08: without a window the CPU keeps its own.
    a.load(limits);
    CHECK(power(a.profile(), "pl1").value("seconds").toDouble() == 51);
    a.load({{"power", QJsonObject{{"pl1", QJsonObject{{"watts", 40}}}}}});
    CHECK(power(a.profile(), "pl1") == (QJsonObject{{"watts", 40}}));

    // INT-09: rules and conditions without controls survive; a new profile does not inherit them.
    const auto cond = [](const char *domain, double w) { return QJsonObject{{"domain", QLatin1String(domain)}, {"gt", true}, {"watts", w}}; };
    QJsonObject second = cond("core", 5);
    second["and"] = true;
    const QJsonArray rules{
        QJsonObject{{"mode", "force"}, {"load_hint", "odd_hint"}, {"normal_hint", "power"}, {"power", QJsonArray{cond("package", 20), second}}},
        QJsonObject{{"mode", "switch"}, {"load_hint", "performance"}, {"normal_hint", "power"}, {"load", QJsonObject{{"multi", true}, {"threshold", 0.5}}}}};
    a.load({{"hwphint", rules}});
    CHECK(a.profile().value("hwphint").toArray() == rules);
    // INT-15: such a profile is not for Apply.
    CHECK(!sent() && dialogs.contains("daemon"));
    a.load({{"hwphint", QJsonArray{rules[1]}}});
    CHECK(a.profile().value("hwphint").toArray() == QJsonArray{rules[1]});
    a.load({{"tjoffset", 5}, {"hwphint", rules}});
    CHECK(sent());
    a.clearLog();
    reply({true, {{"ok", true}}, {}});
    CHECK(a.logText().contains("hwphint"));
    reply(status());

    // INT-10: one failed plane read leaves the draft; a plane the CPU does not have goes without taking Core along.
    a.load({{"voltage", QJsonObject{{"core", -65}, {"cache", -65}}}});
    QJsonObject planes = status().json.value("voltage").toObject();
    planes["cache"] = QJsonObject{{"error", "mailbox timeout"}};
    read({{"voltage", planes}});
    v = a.profile().value("voltage").toObject();
    CHECK(v.value("core").toDouble() == -65 && v.value("cache").toDouble() == -65);
    planes["cache"] = QJsonObject{{"mv", 0}, {"status", 2}};
    read({{"voltage", planes}});
    v = a.profile().value("voltage").toObject();
    CHECK(v.value("core").toDouble() == -65 && !v.contains("cache"));
    read();

    // INT-06: no lock during a trial.
    QJsonObject locking = limits;
    locking["lock_power"] = true;
    a.load(locking);
    a.trial()->findChild<QCheckBox *>()->setChecked(true);
    CHECK(!sent() && dialogs.contains("trial"));
    a.trial()->findChild<QCheckBox *>()->setChecked(false);

    // INT-12: a boot file that is there but unreadable is an error, never an empty configuration.
    QJsonObject cfg;
    CHECK(a.bootConfig(dir.filePath("none.json"), cfg) && cfg.isEmpty());
    CHECK(a.bootConfig(write("ok.json", "{\"ac\":null,\"battery\":{\"tjoffset\":3}}"), cfg) && cfg.value("battery").isObject());
    CHECK(a.bootConfig(write("old.json", "{\"tjoffset\":3}"), cfg) && cfg.value("ac").isObject() && cfg.value("battery").isObject());
    CHECK(!a.bootConfig(write("cut.json", "{\"ac\":null,\"batt"), cfg));
    CHECK(!a.bootConfig(write("list.json", "[]"), cfg));
    CHECK(!a.bootConfig(dir.path(), cfg));  // cannot be opened as a file

    // INT-13: a test that failed or left the offset changed is never green.
    QPushButton *probe = nullptr;
    for (auto *b : tab.findChildren<QPushButton *>()) if (b->text() == "Test UV lock") probe = b;
    CHECK(probe);
    for (const QJsonObject &r : {QJsonObject{{"ok", false}, {"error", "probe error"}, {"restored", false}},
                                 QJsonObject{{"ok", true}, {"uv_locked", false}, {"message", "probe text"}, {"restored", false}},
                                 QJsonObject{{"ok", true}, {"uv_locked", true}, {"message", "probe text"}, {"restored", true}}}) {
        probe->setEnabled(true);  // the page is locked here
        probe->click();
        a.clearLog();
        reply({true, r, r.value("error").toString()});
        CHECK(a.logText().contains("probe") && !a.logText().contains("OK"));
        reply(status());
        CHECK(a.info().contains("Hardware state unknown"));
    }

    // INT-14: the reset names what else goes back.
    read({{"stock", QJsonObject{{"pl1", QJsonObject{{"watts", 45}, {"seconds", 28}}}}}});
    CHECK(tab.resetScope().contains("power limits") && tab.resetScope().contains("PL1: 65.0 W"));
    return EXIT_SUCCESS;
}
}  // namespace

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid()) return 90;
    for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"})
        qputenv(name, home.path().toUtf8());
    QApplication app(argc, argv);
    CHECK(QDir().mkpath(inteluv::profilesDir()));
    for (const char *name : {"First", "Second"}) {
        QFile f(inteluv::profilesDir() + QStringLiteral("/%1.json").arg(QLatin1String(name)));
        CHECK(f.open(QIODevice::WriteOnly) && f.write("{}") == 2);
    }
    IntelTab tab;
    IntelTabTestAccess a{tab};
    const privileged::Result ok{true, {{"ok", true}}, {}}, failed{true, {{"ok", false}}, {}},
        cancelled{false, {}, QStringLiteral("dismissed")};

    // A saved profile is not shown as loaded until one is, and a reset ends that.
    CHECK(a.profiles()->count() == 2 && a.profiles()->currentIndex() == -1);
    a.reload();
    CHECK(a.profiles()->currentIndex() == -1);
    CHECK(a.loadSaved(QStringLiteral("Second")));
    a.reload();
    CHECK(a.profiles()->currentData().toString() == QStringLiteral("Second"));
    tab.applyReset();
    reply(ok);
    if (pendingReply) reply(ok);  // status read
    CHECK(a.profiles()->currentIndex() == -1);

    // Without a trial, a failed manual reset starts none.
    tab.applyReset();
    CHECK(pendingHold);  // the boot service must not write its profile over a reset the user asked for
    reply(failed);
    if (pendingReply) reply(ok);  // status read
    CHECK(!tab.trialActive());

    // A read that fails keeps the values being edited.
    a.load({{"tjoffset", 5}, {"power", QJsonObject{{"pl1", QJsonObject{{"watts", 40}, {"seconds", 28}}}}}});
    const QJsonObject edited = a.profile();
    a.read();
    reply(failed);
    CHECK(a.profile() == edited);
    // Limits that are not ticked follow the CPU, so ticking one changes nothing by itself.
    a.load({});
    a.read();
    reply({true, {{"ok", true}, {"temp", QJsonObject{{"tjmax", 100}, {"offset", 7}, {"max_offset", 63}}},
                  {"power", QJsonObject{{"pl1", QJsonObject{{"watts", 65}, {"seconds", 28}, {"enabled", true}}}}}}, {}});
    a.tick();
    CHECK(a.profile().value("tjoffset").toInt() == 7);
    CHECK(a.profile().value("power").toObject().value("pl1").toObject().value("watts").toDouble() == 65);

    a.trial()->findChild<QCheckBox *>()->setChecked(true);
    a.apply();
    reply(ok);
    CHECK(tab.trialActive());
    // A cancelled password prompt, then a refused reset: the trial stays armed.
    a.revertNow();
    CHECK(pendingOp == QStringLiteral("reset") && !pendingHold && !tab.trialActive());
    reply(cancelled);
    CHECK(tab.trialActive());
    a.revertNow();
    CHECK(pendingOp == QStringLiteral("reset"));
    reply(failed);
    CHECK(tab.trialActive());
    if (pendingReply) reply(ok);
    // The reset that works ends it.
    a.revertNow();
    CHECK(pendingOp == QStringLiteral("reset"));
    reply(ok);
    CHECK(!tab.trialActive());
    if (pendingReply) reply(ok);  // status read

    // A quit signal ends a running trial and waits for the reset.
    a.apply();
    reply(ok);
    CHECK(tab.trialActive());
    pendingOp.clear();
    CHECK(!a.shutdown() && pendingOp == QStringLiteral("reset") && !pendingHold);
    reply(ok);
    if (pendingReply) reply(ok);  // status read
    CHECK(a.shutdown());

    // The read on every visit does not grey the keys out and light them up again; one that was asked for, and a slow one, do.
    CHECK(a.keysOn());
    a.read(true);
    CHECK(pendingReply && a.keysOn());
    a.apply();  // refused all the same
    CHECK(pendingOp == QStringLiteral("status"));
    QElapsedTimer slow;
    for (slow.start(); slow.elapsed() < 1500 && a.keysOn();) QApplication::processEvents(QEventLoop::AllEvents, 20);
    CHECK(!a.keysOn() && slow.elapsed() > 500);
    reply(ok);
    CHECK(a.keysOn());
    a.read();
    CHECK(!a.keysOn());
    reply(ok);

    // hwphint rules after the first have no widgets and are kept.
    const QJsonObject rule{{"mode", "switch"}, {"load_hint", "performance"}, {"normal_hint", "balance_performance"},
                           {"load", QJsonObject{{"multi", true}, {"threshold", 0.8}}}};
    QJsonObject second = rule;
    second["load_hint"] = "balance_power";
    a.load({{"hwphint", QJsonArray{rule, second}}});
    CHECK(a.profile().value("hwphint").toArray().size() == 2);
    CHECK(a.profile().value("hwphint").toArray().at(1).toObject() == second);
    a.load({});
    CHECK(a.profile().value("hwphint").toArray().isEmpty());
    a.trial()->findChild<QCheckBox *>()->setChecked(false);
    return profiles();
}
