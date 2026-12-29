// A failed trial revert on the real IntelTab keeps the trial armed. Root helpers are the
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
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPushButton>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>
#include <utility>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)

namespace {
QString pendingOp;
bool pendingHold = false;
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
void run(const QString &, const QJsonObject &payload, QObject *, Callback cb, int) {
    pendingOp = payload.value(QStringLiteral("op")).toString();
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
    QComboBox *profiles() { return t.profileCombo_; }
    bool loadSaved(const QString &name) { return t.loadProfile(name); }
    void reload() { t.reloadProfiles(); }
    TrialBar *trial() { return t.trial_; }
    void read() { t.readStatus(); }
    void tick() { t.tjOn_->setChecked(true); t.pl1_.on->setChecked(true); }
    void load(const QJsonObject &p) { t.setProfile(p); }
    QJsonObject profile() { return t.currentProfile(); }
    bool shutdown() { return t.prepareForShutdown(); }
    void revertNow() { t.trial_->findChildren<QPushButton *>().last()->click(); }
};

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
    return EXIT_SUCCESS;
}
