// A failed trial revert on the real IntelTab keeps the trial armed. Root helpers are the
// privileged:: stand-ins below: nothing is written anywhere.
#include "../src/diagreportview.h"
#include "../src/inteltab.h"
#include "../src/privileged.h"
#include "../src/systemdiagnostics.h"
#include "../src/trialbar.h"
#include <QApplication>
#include <QCheckBox>
#include <QJsonDocument>
#include <QPushButton>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>
#include <utility>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)

namespace {
QString pendingOp;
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
    TrialBar *trial() { return t.trial_; }
    void revertNow() { t.trial_->findChildren<QPushButton *>().last()->click(); }
};

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid()) return 90;
    for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"})
        qputenv(name, home.path().toUtf8());
    QApplication app(argc, argv);
    IntelTab tab;
    IntelTabTestAccess a{tab};
    const privileged::Result ok{true, {{"ok", true}}, {}}, failed{true, {{"ok", false}}, {}},
        cancelled{false, {}, QStringLiteral("dismissed")};

    // Without a trial, a failed manual reset starts none.
    tab.applyReset();
    reply(failed);
    if (pendingReply) reply(ok);  // status read
    CHECK(!tab.trialActive());

    a.trial()->findChild<QCheckBox *>()->setChecked(true);
    a.apply();
    reply(ok);
    CHECK(tab.trialActive());
    // A cancelled password prompt, then a refused reset: the trial stays armed.
    a.revertNow();
    CHECK(pendingOp == QStringLiteral("reset") && !tab.trialActive());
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
    return EXIT_SUCCESS;
}
