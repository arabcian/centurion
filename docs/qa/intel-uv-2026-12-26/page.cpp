// The real Intel Undervolt page, offscreen, with the real intel-uv-helper on the simulated CPU (no pkexec, no
// hardware). page.py sends one JSON command per line and gets the page's state back. See run.sh.
#include <QtWidgets>
#include <cstdio>
#include <iostream>
#include <optional>
#include <string>
#include "diagreportview.h"
#include "privileged.h"
#include "systemdiagnostics.h"
#include "theme.h"
#include "trialbar.h"
#include "inteltab.h"
#define private public
#include "unlock.h"
#undef private

static QStringList questions, ops;
static QJsonObject forced;  // answers the next operation instead of the helper
static qint64 clockMs = 1000000;

namespace privileged {
QString helperPath(const QString &) { return qEnvironmentVariable("HELPER"); }
QString pkexecPath() { return {}; }
QString Result::message() const { const QString e = json.value("error").toString(); return e.isEmpty() ? error : e; }
QStringList activeOperations() { return {}; }
QStringList operationHistory() { return {}; }
bool resourceActive(const QString &) { return false; }
bool coSearchActive() { return false; }
void run(const QString &, const QJsonObject &payload, QObject *context, Callback cb, int) {
    ops << QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    if (!forced.isEmpty() && forced.value("op") == payload.value("op")) {
        Result r; r.reached = !forced.contains("unreached"); r.error = forced.value("unreached").toString(); r.json = forced.value("reply").toObject();
        forced = {};
        QTimer::singleShot(0, context, [cb, r] { cb(r); });
        return;
    }
    auto *p = new QProcess(context);
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("LD_PRELOAD", env.value("SIM_SO"));
    p->setProcessEnvironment(env);
    QObject::connect(p, &QProcess::finished, context, [p, cb] {
        Result r; r.reached = true; r.json = QJsonDocument::fromJson(p->readAllStandardOutput().trimmed().split('\n').last()).object();
        p->deleteLater();
        cb(r);
    });
    p->start(qEnvironmentVariable("HELPER"), QStringList());
    p->write(QJsonDocument(payload).toJson(QJsonDocument::Compact) + '\n');
    p->closeWriteChannel();
}
void run(const QString &h, const QByteArray &payload, QObject *context, Callback cb, int timeout) {
    run(h, QJsonDocument::fromJson(payload).object(), context, std::move(cb), timeout);
}
void runUntilExit(const QString &h, const QJsonObject &payload, QObject *ctx, Callback cb, int timeout, std::function<void()>, std::uint64_t) {
    run(h, payload, ctx, std::move(cb), timeout);
}
}  // namespace privileged
namespace smart { bool silentHelperAccess() { return true; } }
DiagReportView::DiagReportView(QWidget *parent) : QWidget(parent) {}
void DiagReportView::setReport(const diag::Report &) {}
diag::Finding &diag::Report::add(diag::Level, const QString &, const QString &, const QString &) { return findings.emplaceBack(); }
diag::Table systemdiagnostics::cpuTopology(const QString &) { return {}; }

struct IntelTabTestAccess {
    IntelTab &t;
    void read() { t.readStatus(); }
    void monitor(bool on) { t.monOn_->setChecked(on); }
    void load(const QJsonObject &p) { t.setProfile(p); }
    QJsonObject profile() { return t.currentProfile(); }
    TrialBar *trial() { return t.trial_; }
    void tick(const QString &n, bool on) {
        const QHash<QString, QCheckBox *> boxes{{"pl1", t.pl1_.on}, {"pl2", t.pl2_.on}, {"tcc", t.tjOn_}, {"turbo", t.turboOn_}, {"groups", t.groupsOn_},
            {"pl4", t.pl4On_}, {"pp0", t.pp0On_}, {"cstate", t.cstOn_}, {"perf", t.perfOn_}, {"uncore", t.uncOn_}, {"link", t.link_}};
        if (auto *b = boxes.value(n)) { if (b->isEnabled()) b->setChecked(on); return; }
        for (auto *rows : {&t.volt_, &t.icc_})
            for (auto &r : *rows) if ((rows == &t.volt_ ? "volt." : "icc.") + r.key == n && !r.on->isHidden()) r.on->setChecked(on);
    }
    QJsonObject state() {
        QJsonObject rows;
        for (auto &r : t.volt_) rows["volt." + r.key] = QJsonObject{{"shown", !r.on->isHidden()}, {"on", r.on->isChecked()}, {"value", r.val->value()}, {"min", r.val->minimum()}, {"now", r.cur->text()}};
        for (auto &r : t.icc_) rows["icc." + r.key] = QJsonObject{{"on", r.on->isChecked()}, {"value", r.val->value()}, {"now", r.cur->text()}};
        for (auto [k, r] : {std::pair{"pl1", &t.pl1_}, std::pair{"pl2", &t.pl2_}})
            rows[k] = QJsonObject{{"enabled", r->on->isEnabled()}, {"on", r->on->isChecked()}, {"value", r->w->value()}, {"seconds", r->s->value()}, {"now", r->cur->text()}};
        rows["tcc"] = QJsonObject{{"enabled", t.tjOn_->isEnabled()}, {"on", t.tjOn_->isChecked()}, {"value", t.tj_->value()}, {"now", t.tjCur_->text()}};
        rows["cstate"] = QJsonObject{{"enabled", t.cstOn_->isEnabled()}, {"on", t.cstOn_->isChecked()}, {"value", t.cst_->value()}, {"now", t.cstCur_->text()}};
        return {{"rows", rows}, {"profile", t.currentProfile()}, {"trial", t.trialActive()}, {"info", t.info_->text()}, {"log", t.log_->toPlainText()},
                {"boot", t.bootLbl_->text()}, {"monitor", t.monLbl_->text()}, {"ops", QJsonArray::fromStringList(ops)}, {"questions", QJsonArray::fromStringList(questions)}};
    }
};

static void spin(const std::function<bool()> &done, int ms = 15000) {
    QElapsedTimer t; t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 20);
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QTranslator tr;
    if (tr.load(qEnvironmentVariable("QM"))) app.installTranslator(&tr);
    if (qEnvironmentVariableIsSet("THEMED")) theme::apply(app);
    TrialBar::setClockForTest([] { return clockMs; });
    // Every question is answered with Yes (the page's own default is No).
    QTimer yes;
    QObject::connect(&yes, &QTimer::timeout, [] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            questions << box->windowTitle();
            if (auto *b = box->button(QMessageBox::Yes)) b->click(); else box->accept();
        }
    });
    yes.start(10);
    unlock::Manager::instance().setUnlocked(true);
    IntelTab tab;
    IntelTabTestAccess a{tab};
    tab.resize(1500, 1000);
    auto idle = [&] { int calm = 0; spin([&] { calm = tab.operationActive() ? 0 : calm + 1; return calm > 4; }); };
    for (std::string line; std::getline(std::cin, line);) {
        const QJsonObject c = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const QString cmd = c.value("cmd").toString();
        ops.clear(); questions.clear();
        if (c.contains("force")) forced = c.value("force").toObject();
        if (cmd == "show") tab.show();
        else if (cmd == "hide") tab.hide();
        else if (cmd == "read") a.read();
        else if (cmd == "load") a.load(c.value("profile").toObject());
        else if (cmd == "tick") a.tick(c.value("name").toString(), c.value("on").toBool(true));
        else if (cmd == "trial") a.trial()->findChild<QCheckBox *>()->setChecked(c.value("on").toBool(true));
        else if (cmd == "monitor") a.monitor(c.value("on").toBool(true));
        else if (cmd == "clock") clockMs += c.value("ms").toInt();
        else if (cmd == "tray_reset") tab.applyReset();
        else if (cmd == "click") {
            QPushButton *hit = nullptr;
            for (auto *b : tab.findChildren<QPushButton *>()) if (b->text().contains(c.value("text").toString()) && b->isEnabled() && !b->isHidden()) { hit = b; if (b->text() == c.value("text").toString()) break; }
            if (hit) hit->click(); else questions << "NO BUTTON " + c.value("text").toString();
        } else if (cmd == "shot") {
            spin([] { return false; }, 200);
            QPixmap image(tab.size() * 2);
            image.setDevicePixelRatio(2);
            image.fill(QColor(0x14, 0x18, 0x1f));
            tab.render(&image, QPoint(), QRegion(), QWidget::DrawChildren);
            image.save(c.value("path").toString());
        }
        if (c.contains("wait_ms")) spin([] { return false; }, c.value("wait_ms").toInt());
        idle();
        std::puts(QJsonDocument(a.state()).toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
    }
    return 0;
}
