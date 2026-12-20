// Offscreen QA harness for the Health Center handoff (docs/HEALTH_CENTER_UI_CLAUDE_TR.md).
// Not part of the repository: linked against the centurion-hometab-test objects (CENTURION_HOME_TEST).
// Row "06late" needs src/privileged.cpp compiled again with -DCENTURION_PRIVILEGED_FIXTURE and linked in
// place of the test's privileged.cpp.o; run it with HC_FAKE_LOG=<file>. The other rows use the plain objects.
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QToolButton>
#include <QTranslator>
#include <QTreeWidget>
#include <QTest>
#include <atomic>
#include <cstdio>
#include <functional>
#include <optional>

#include "dgpupage.h"
#include "userhelper.h"
#include "sysinfo.h"
#include "theme.h"
#include "lazywidget.h"
#include "privileged.h"
#include "runtimehealth.h"
#include "diagnosticspage.h"
#include "batterypage.h"
#include "toolcatalog.h"
#include <QVBoxLayout>
#include <QRegularExpression>
#include "advanceddiagnostics.h"
#define private public
#define protected public
#include "healthtab.h"
#include "overviewpage.h"
#include "advancedhealth.h"
#include "diagreportview.h"
#undef private
#undef protected

namespace sysinfo {
QString testHwmon, testPower, testPowercap, testDrm;
std::function<void()> testChipCheck;
qint64 testSuspend = 0;
telemetry::Tick testClock{10000};
std::function<PresentationReading(PresentationMetric)> testReader;
}
QString testFanHwmon;
std::function<QString()> testCharge;
std::function<QHash<QString, int>()> testFirmware;
QString testDgpuPath;
std::function<DgpuPage::Report()> testDgpuSweep;
std::function<void(const QJsonObject &)> testDgpuUsage;
std::function<std::optional<QJsonObject>()> testHistoryReader;
std::function<bool()> testOverviewGpu;
std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;

static int fails = 0, passes = 0;
static void check(bool ok, const QString &what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
    std::fflush(stdout);
    ok ? ++passes : ++fails;
}
static void note(const QString &s) { std::printf("NOTE  %s\n", qPrintable(s)); std::fflush(stdout); }
static void spin(int ms) {
    QElapsedTimer t; t.start();
    while (t.elapsed() < ms) { QApplication::processEvents(QEventLoop::AllEvents, 20); QThread::msleep(2); }
}
static bool until(const std::function<bool()> &f, int ms = 4000) {
    QElapsedTimer t; t.start();
    while (!f()) { if (t.elapsed() > ms) return false; QApplication::processEvents(QEventLoop::AllEvents, 20); QThread::msleep(2); }
    return true;
}
static void typeText(QWidget *w, const QString &text) {
    for (const QChar ch : text) {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, QString(ch));
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_unknown, Qt::NoModifier, QString(ch));
        QApplication::sendEvent(w, &press); QApplication::sendEvent(w, &release);
        QApplication::processEvents();
    }
}
static QSettings gs() { return QSettings(QSettings::IniFormat, QSettings::UserScope, "centurion", "gui"); }
static void resetSettings(const QMap<QString, QVariant> &values = {}) {
    QSettings s = gs(); s.clear();
    for (auto it = values.cbegin(); it != values.cend(); ++it) s.setValue(it.key(), it.value());
    s.sync();
}
static int builtLazy(QWidget *root) {
    int n = 0;
    for (auto *w : root->findChildren<QWidget *>())
        if (auto *l = dynamic_cast<LazyWidget *>(w); l && l->layout()->count() > 0) ++n;
    return n;
}
static QString shot(QWidget *w, const QString &name) {
    const QString dir = qEnvironmentVariable("HC_SHOTS");
    if (dir.isEmpty()) return {};
    QDir().mkpath(dir);
    const QString path = dir + "/" + name + ".png";
    w->grab().save(path);
    return path;
}

struct Fixture {
    QTemporaryDir root;
    Fixture() {
        qputenv("XDG_CONFIG_HOME", root.filePath("config").toUtf8());
        qputenv("XDG_DATA_HOME", root.filePath("data").toUtf8());
        qputenv("XDG_CACHE_HOME", root.filePath("cache").toUtf8());
        qputenv("XDG_STATE_HOME", root.filePath("state").toUtf8());
        QDir().mkpath(root.filePath("runtime"));
        QFile::setPermissions(root.filePath("runtime"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        qputenv("XDG_RUNTIME_DIR", root.filePath("runtime").toUtf8());
        sysinfo::testHwmon = root.filePath("hwmon");
        sysinfo::testPower = root.filePath("power");
        sysinfo::testPowercap = root.filePath("powercap");
        sysinfo::testDrm = root.filePath("drm");
        for (auto d : {"hwmon", "power", "powercap", "drm"}) QDir().mkpath(root.filePath(d));
        // Fake dGPU sysfs: runtime-suspended. Only reads are allowed; any write would change the file.
        const QString gpu = root.filePath("dgpu");
        QDir().mkpath(gpu + "/power");
        QFile f(gpu + "/power/runtime_status"); f.open(QIODevice::WriteOnly); f.write("suspended\n"); f.close();
        QFile c(gpu + "/power/control"); c.open(QIODevice::WriteOnly); c.write("auto\n"); c.close();
        testDgpuPath = gpu;
        testDgpuSweep = [] { return DgpuPage::Report{}; };
        testDgpuUsage = [](const QJsonObject &) {};
        testHistoryReader = [] { return std::optional<QJsonObject>{}; };
        testOverviewGpu = [] { return true; };
        testOverviewHelper = [](QJsonObject, userhelper::Callback cb) { cb({{"ok", false}, {"error", "fixture: no helper"}}); };
        testCharge = [] { return QString(); };
        testFirmware = [] { return QHash<QString, int>{}; };
    }
    QString dgpuStatus() const {
        QFile f(testDgpuPath + "/power/runtime_status"); f.open(QIODevice::ReadOnly); return QString::fromLatin1(f.readAll()).trimmed();
    }
};

static HealthTab *makeTab(int w = 1844, int h = 852) {
    auto *tab = new HealthTab;
    tab->resize(w, h);
    tab->show();
    QApplication::processEvents();
    spin(150);
    return tab;
}
static QString navKey(HealthTab *t) {
    auto *item = t->navigation_->currentItem();
    return item ? item->data(0, Qt::UserRole).toString() : QString();
}
static QString where(HealthTab *t) {
    QWidget *page = t->pages_->currentWidget();
    QString s = t->pageItems_.value(page) ? t->pageItems_.value(page)->data(0, Qt::UserRole).toString() : QStringLiteral("?");
    if (page == t->diagnostics_) s += "/" + t->diagnostics_->currentKey();
    if (page == t->toolDirectory_) {
        if (t->toolMode_->currentIndex() == 1) { auto *tool = t->toolOf(t->toolPages_->currentWidget()); s += "/tool:" + (tool ? tool->key : "?"); }
        else s += "/catalog";
    }
    return s;
}
static QTreeWidgetItem *group(HealthTab *t, int i) { return t->navigation_->topLevelItem(i); }

// ---------------------------------------------------------------- row 02
static void row02() {
    note("ROW 02: clean profile, navigation groups");
    resetSettings();
    HealthTab *t = makeTab();
    QStringList groups, visibleStart;
    for (int i = 0; i < t->navigation_->topLevelItemCount(); ++i) {
        auto *g = group(t, i);
        QStringList kids;
        for (int k = 0; k < g->childCount(); ++k) if (!g->child(k)->isHidden()) kids << g->child(k)->data(0, Qt::UserRole).toString();
        groups << QString("%1[%2%3]{%4}").arg(g->text(0), g->isExpanded() ? "open" : "closed", g->isHidden() ? ",hidden" : "", kids.join(','));
    }
    note("groups: " + groups.join(" "));
    auto *start = group(t, 0);
    for (int k = 0; k < start->childCount(); ++k) visibleStart << start->child(k)->data(0, Qt::UserRole).toString();
    check(start->isExpanded() && visibleStart == QStringList({"overview", "diagnostics", "monitor", "tools"}),
          "Start group open with overview, diagnostics, monitor, tools: " + visibleStart.join(','));
    bool othersClosed = true;
    for (int i = 1; i < 4; ++i) othersClosed &= !group(t, i)->isExpanded();
    check(othersClosed, "Hardware / Maintenance / Advanced start collapsed");
    check(where(t) == "overview", "clean profile opens System Overview: " + where(t));
    // Hardware-dependent pages: battery / dGPU only when present.
    QStringList hw;
    for (int k = 0; k < group(t, 1)->childCount(); ++k) hw << group(t, 1)->child(k)->data(0, Qt::UserRole).toString();
    note("hardware pages (fixture: no battery, fake dGPU sysfs set): " + hw.join(','));
    check(!hw.contains("battery") && BatteryPage::present() == false, "no battery listed without a battery");
    check(hw.contains("dgpu") == DgpuPage::present(), QString("dGPU page listed iff present (present=%1)").arg(DgpuPage::present()));
    const int lazyBefore = builtLazy(t);
    const QString pageBefore = where(t);
    // Mouse: click each collapsed group header twice (open, close).
    t->navigation_->scrollToTop();
    for (int i = 1; i < 4; ++i) {
        auto *g = group(t, i);
        for (int pass = 0; pass < 2; ++pass) {
            const QRect r = t->navigation_->visualItemRect(g);
            QTest::mouseClick(t->navigation_->viewport(), Qt::LeftButton, {}, r.center());
            spin(30);
            check(g->isExpanded() == (pass == 0), QString("mouse click toggles group '%1' -> %2").arg(g->text(0), g->isExpanded() ? "open" : "closed"));
        }
    }
    check(builtLazy(t) == lazyBefore && where(t) == pageBefore,
          QString("mouse group toggles build no page / run no tool (lazy built %1 -> %2, page %3)").arg(lazyBefore).arg(builtLazy(t)).arg(where(t)));
    // Keyboard: put focus on a group header without selecting a page, then Right/Left/Space/Enter.
    t->navigation_->setFocus();
    for (int i = 1; i < 4; ++i) {
        auto *g = group(t, i);
        {
            QSignalBlocker b(t->navigation_);
            t->navigation_->setCurrentItem(g);
        }
        QTest::keyClick(t->navigation_, Qt::Key_Right); spin(20);
        const bool opened = g->isExpanded();
        QTest::keyClick(t->navigation_, Qt::Key_Left); spin(20);
        const bool closed = !g->isExpanded();
        QTest::keyClick(t->navigation_, Qt::Key_Space); spin(20);
        const bool space = g->isExpanded();
        QTest::keyClick(t->navigation_, Qt::Key_Return); spin(20);
        note(QString("keyboard on '%1': Right opens=%2 Left closes=%3 Space toggles=%4 Enter after Space -> expanded=%5")
                 .arg(g->text(0)).arg(opened).arg(closed).arg(space).arg(g->isExpanded()));
        check(opened && closed, "keyboard Right/Left opens and closes " + g->text(0));
        g->setExpanded(false);
    }
    check(builtLazy(t) == lazyBefore && t->pages_->currentWidget() == t->overview_,
          QString("keyboard group toggles build no page (lazy built %1 -> %2, page %3)").arg(lazyBefore).arg(builtLazy(t)).arg(where(t)));
    // Arrow Down from an opened group header moves onto its first page: that is a page selection.
    {
        auto *g = group(t, 3);
        g->setExpanded(true);
        { QSignalBlocker b(t->navigation_); t->navigation_->setCurrentItem(g); }
        QTest::keyClick(t->navigation_, Qt::Key_Down); spin(50);
        note(QString("Down from the open 'Advanced' header selects page '%1' (lazy built %2 -> %3)")
                 .arg(where(t)).arg(lazyBefore).arg(builtLazy(t)));
    }
    delete t;
}

// ---------------------------------------------------------------- row 04
static void row04() {
    note("ROW 04: health/page keys");
    const QList<QPair<QString, int>> keys{{"runtimehealth", DiagnosticsPage::Runtime}, {"boot", DiagnosticsPage::Boots},
                                         {"evidence", DiagnosticsPage::ThisBoot}, {"investigations", DiagnosticsPage::Findings},
                                         {"diagnostics", DiagnosticsPage::Findings}};
    for (const auto &[key, tab] : keys) {
        resetSettings({{"health/page", key}});
        HealthTab *t = makeTab();
        const int idx = t->diagnostics_->findChild<QTabWidget *>("healthDiagnostics")->currentIndex();
        check(t->pages_->currentWidget() == t->diagnostics_ && idx == tab,
              QString("health/page=%1 -> page %2, tab %3 '%4'").arg(key, where(t)).arg(idx).arg(t->diagnostics_->tabTitle(idx)));
        delete t;
    }
    resetSettings();
    HealthTab *t = makeTab();
    int diagPages = 0;
    QStringList legacyInRail;
    for (auto it = t->pageItems_.cbegin(); it != t->pageItems_.cend(); ++it) {
        const QString k = it.value()->data(0, Qt::UserRole).toString();
        if (k == "diagnostics") ++diagPages;
        if (DiagnosticsPage::tabForKey(k) >= 0) legacyInRail << k;
    }
    check(diagPages == 1 && legacyInRail.isEmpty(), QString("one Diagnostics page in the rail (diagnostics=%1, legacy=%2)").arg(diagPages).arg(legacyInRail.join(',')));
    QStringList targets;
    for (const auto &e : t->navigationEntries()) if (e.target.startsWith("page:")) targets << e.target + "=" + e.label;
    note("navigation entries (quick navigator): " + targets.join(" | "));
    // Legacy favourite "health/page:runtimehealth" is opened through openNavigationTarget("page:runtimehealth").
    { const bool ok = t->openNavigationTarget("page:runtimehealth"); const QString w = where(t);
      check(ok && w == "diagnostics/runtimehealth", "legacy favourite page:runtimehealth opens " + w); }
    for (const QString k : {"boot", "evidence", "investigations"}) {
        const bool ok = t->openNavigationTarget("page:" + k); const QString w = where(t);
        check(ok && w == "diagnostics/" + k, "target page:" + k + " -> " + w);
    }
    check(gs().value("health/page").toString() == "investigations", "saved health/page after navigation: " + gs().value("health/page").toString());
    delete t;
}

// ---------------------------------------------------------------- row 05
static void altKey(HealthTab *t, Qt::Key k) {
    QWidget *target = QApplication::focusWidget();
    if (!target || !t->isAncestorOf(target)) target = t->navigation_;
    QTest::keyClick(target, k, Qt::AltModifier);
    spin(40);
}
static void row05() {
    note("ROW 05: back / forward history");
    resetSettings();
    HealthTab *t = makeTab();
    t->activateWindow();
    QStringList path{where(t)};
    t->showDiagnostics(DiagnosticsPage::Findings); spin(30); path << where(t);
    t->diagnostics_->findChild<QTabWidget *>("healthDiagnostics")->setCurrentIndex(DiagnosticsPage::ThisBoot); spin(30); path << where(t);
    t->diagnostics_->findChild<QTabWidget *>("healthDiagnostics")->setCurrentIndex(DiagnosticsPage::Runtime); spin(30); path << where(t);
    const QString toolKey = t->tools_.value(0).key;
    t->navigateTo("tool:" + toolKey); spin(60); path << where(t);
    t->navigateTo("page:monitor"); spin(30); path << where(t);
    note("visited: " + path.join(" -> "));
    note("history_: " + t->history_.join(" , "));
    check(!t->history_.contains("page:tools"), "no catalog step recorded between a tool and its neighbours");
    QStringList back{where(t)};
    for (int i = 0; i < path.size() - 1; ++i) { altKey(t, Qt::Key_Left); back << where(t); }
    QStringList expected = path; std::reverse(expected.begin(), expected.end());
    check(back == expected, "Alt+Left replays: " + back.join(" <- "));
    QStringList fwd{where(t)};
    for (int i = 0; i < path.size() - 1; ++i) { altKey(t, Qt::Key_Right); fwd << where(t); }
    check(fwd == path, "Alt+Right replays: " + fwd.join(" -> "));
    // Filter active: hide the target first.
    altKey(t, Qt::Key_Left); altKey(t, Qt::Key_Left);  // tool, runtime
    t->navSearch_->setFocus();
    QTest::keyClicks(t->navSearch_, "zzzz-nothing");
    spin(80);
    const QString before = where(t);
    altKey(t, Qt::Key_Left);
    const QString after = where(t);
    auto *item = t->navigation_->currentItem();
    check(after != before && item && !item->isHidden(),
          QString("Alt+Left with an active rail filter reaches %1 (item visible=%2, filter now '%3')")
              .arg(after).arg(item && !item->isHidden()).arg(t->navSearch_->text()));
    // Restart: a tool was the last page.
    t->navigateTo("tool:" + toolKey); spin(60);
    const QString savedPage = gs().value("health/page").toString();
    delete t;
    t = makeTab();
    check(t->toolMode_->currentIndex() == 0 && builtLazy(t->toolPages_) == 0,
          QString("restart after tool (health/page=%1) opens %2 without building any tool").arg(savedPage, where(t)));
    delete t;
}

// ---------------------------------------------------------------- row 09 / 10
static QList<QToolButton *> pins(HealthTab *t) {
    QList<QToolButton *> r;
    for (auto *b : t->toolCatalog_->findChildren<QToolButton *>("healthCatalogPin")) r << b;
    return r;
}
static void row09() {
    note("ROW 09: catalog browsing, stars, warnings, CO Search lock");
    resetSettings();
    Fixture *fx = nullptr; Q_UNUSED(fx);
    HealthTab *t = makeTab();
    t->navigateTo("page:tools"); spin(200);
    const int lazy = builtLazy(t->toolPages_);
    check(lazy == 0, QString("opening the catalog builds no tool (built %1)").arg(lazy));
    auto cats = t->toolCatalog_->findChildren<QPushButton *>("healthToolCategory");
    note(QString("catalog: %1 tools in %2 collapsed categories, %3 cards visible").arg(t->tools_.size()).arg(cats.size())
             .arg(t->toolCatalog_->findChildren<QFrame *>("healthCatalogTool").size()));
    for (int i = 0; i < 3 && i < cats.size(); ++i) {
        t->toolCatalog_->findChildren<QPushButton *>("healthToolCategory").value(i)->click(); spin(80);
    }
    check(builtLazy(t->toolPages_) == 0 && t->toolMode_->currentIndex() == 0,
          QString("expanding 3 categories opens no tool (%1 cards now)").arg(t->toolCatalog_->findChildren<QFrame *>("healthCatalogTool").size()));
    auto p = pins(t);
    note(QString("%1 stars visible").arg(p.size()));
    if (!p.isEmpty()) {
        p.first()->click(); spin(60);
        check(t->toolMode_->currentIndex() == 0 && builtLazy(t->toolPages_) == 0 && gs().value("health/pinned_tools").toStringList().size() == 1,
              "star pins without opening: " + gs().value("health/pinned_tools").toStringList().join(','));
    }
    t->toolSearch_->setFocus();
    QTest::keyClicks(t->toolSearch_, "usb"); spin(400);
    check(builtLazy(t->toolPages_) == 0, "typing a search builds no tool");
    // Warnings before opening: badges in each card tooltip.
    QStringList badged;
    for (const auto &tool : t->tools_) {
        const auto info = toolcatalog::tool(tool.key);
        const auto b = toolcatalog::badges(info.flags);
        if (!b.isEmpty()) badged << tool.key + ":" + b.join('/');
    }
    note("tools with warning badges: " + badged.join(" ; "));
    int cardsWithTip = 0, cardsMissing = 0;
    for (auto *card : t->toolCatalog_->findChildren<QFrame *>()) {
        if (card->objectName() != "healthCatalogTool" && card->objectName() != "healthFeaturedTool") continue;
        const QString name = card->accessibleName().mid(QString("Open ").size());
        for (const auto &tool : t->tools_) if (tool.label == name) {
            const auto b = toolcatalog::badges(toolcatalog::tool(tool.key).flags);
            bool all = true; for (const auto &x : b) all &= card->toolTip().contains(x);
            QStringList visible; for (auto *l : card->findChildren<QLabel *>()) visible << l->text();
            bool shown = true; for (const auto &x : b) shown &= visible.join('\n').contains(x);
            if (!b.isEmpty()) (all && shown ? cardsWithTip : cardsMissing)++;
        }
    }
    check(cardsMissing == 0, QString("visible cards show their warning badges before opening (%1 ok, %2 missing)").arg(cardsWithTip).arg(cardsMissing));
    t->toolSearch_->clear(); spin(300);
    // CO Search lock.
    QObject leaseOwner;
    const auto lease = privileged::acquireCoSearchLease(&leaseOwner);
    spin(50);
    note(QString("CO Search lease acquired=%1 active=%2").arg(lease != 0).arg(privileged::coSearchActive()));
    QStringList locked, open;
    for (const QString k : {"cooling", "backup", "testing"}) (t->pageByKey(k) && !t->pageByKey(k)->isEnabled() ? locked : open) << k;
    for (const QString k : {"CPU", "Kernel tuning", "Firmware updates"}) {
        const auto *tool = t->toolByKey(k);
        if (!tool) { open << k + "(absent)"; continue; }
        (!tool->page->isEnabled() ? locked : open) << k;
    }
    check(lease && open.isEmpty(), "locked during CO Search: " + locked.join(',') + (open.isEmpty() ? "" : " | NOT locked: " + open.join(',')));
    if (t->toolByKey("CPU")) {
        t->navigateTo("tool:CPU"); spin(80);
        check(t->coSearchNotice_->isVisible(), "notice shown on a locked tool: " + t->coSearchNotice_->text());
    }
    t->navigateTo("page:cooling"); spin(50);
    check(t->coSearchNotice_->isVisible(), "notice shown on the locked Cooling page");
    privileged::releaseCpuCurveLease(lease); spin(50);
    check(!privileged::coSearchActive() && t->pageByKey("cooling")->isEnabled(), "lock released after CO Search");
    delete t;
}

static void row10() {
    note("ROW 10: catalog filters and search");
    resetSettings();
    HealthTab *t = makeTab();
    t->navigateTo("page:tools"); spin(200);
    auto *scope = t->findChild<QComboBox *>("healthToolScope");
    auto *area = t->findChild<QComboBox *>("healthToolAreaFilter");
    auto count = [&t] { return t->toolCatalog_->findChildren<QFrame *>("healthCatalogTool").size(); };
    const int all = count();
    area->setCurrentIndex(1); spin(60);
    const int inArea = count();
    scope->setCurrentIndex(scope->findData("pinned")); spin(60);
    const bool none = count() == 0;
    const QString emptyText = [t] { QStringList s; for (auto *l : t->toolCatalog_->findChildren<QLabel *>()) if (l->text().startsWith("No tool") || l->text().startsWith("Select the star")) s << l->text(); return s.join('|'); }();
    note(QString("all=%1 area[%2]=%3 area+favorites=%4 message='%5' clearVisible=%6")
             .arg(all).arg(area->currentText()).arg(inArea).arg(count()).arg(emptyText).arg(t->resetTools_->isVisible()));
    check(none && t->resetTools_->isVisible(), "combined scope + category with no results offers Clear filters");
    t->resetTools_->click(); spin(60);
    check(scope->currentIndex() == 0 && area->currentIndex() == 0 && count() == all, "Clear filters resets scope and category");
    // Category kept while the search is cleared.
    area->setCurrentIndex(1); spin(60);
    t->toolSearch_->setFocus();
    QTest::keyClicks(t->toolSearch_, "qqqqqq"); spin(400);
    const int zero = count();
    t->toolSearch_->clear(); spin(400);
    check(zero == 0 && area->currentIndex() == 1 && count() == inArea, "clearing the search keeps the chosen category");
    // Category preference across restart.
    delete t; t = makeTab(); t->navigateTo("page:tools"); spin(200);
    area = t->findChild<QComboBox *>("healthToolAreaFilter");
    note(QString("category after restart: index %1 '%2'").arg(area->currentIndex()).arg(area->currentText()));
    // Collapsed groups open automatically while filtering.
    const int collapsedCount = count();  // default: every category collapsed
    t->toolSearch_->setFocus();
    QTest::keyClicks(t->toolSearch_, "usb"); spin(400);
    check(collapsedCount == 0 && count() > 0, QString("filtered results open collapsed groups (collapsed %1, matches %2)").arg(collapsedCount).arg(count()));
    check(QApplication::focusWidget() == t->toolSearch_ && t->toolSearch_->text() == "usb", "focus stays in the search while typing");
    t->toolSearch_->clear(); spin(300);
    // Ctrl+Shift+F from another page.
    t->navigateTo("page:monitor"); spin(50);
    t->navigation_->setFocus();
    QTest::keyClick(t->navigation_, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier); spin(80);
    check(where(t) == "tools/catalog" && QApplication::focusWidget() == t->toolSearch_, "Ctrl+Shift+F opens the catalog with focus in search: " + where(t));
    for (const QString q : {"runtime diagnostics", "Xid 79", "IRQ", "sıcaklık", "güç", "ısınma", "canlı ölçüm", "SSD"}) {
        t->toolSearch_->selectAll();
        typeText(t->toolSearch_, q); spin(400);
        QStringList pages, tools;
        for (auto *b : t->toolCatalog_->findChildren<QPushButton *>()) if (b->objectName().isEmpty() && !b->text().isEmpty()) pages << b->text();
        for (auto *c : t->toolCatalog_->findChildren<QFrame *>("healthCatalogTool")) tools << c->accessibleName().mid(5);
        note(QString("search '%1' -> pages [%2] tools [%3]%4").arg(q, pages.join(", "), tools.join(", "), t->toolTerms_->isVisible() ? " terms: " + t->toolTerms_->text() : ""));
        check(QApplication::focusWidget() == t->toolSearch_ && t->toolSearch_->text() == q, "focus kept after search '" + q + "'");
    }
    // Rail search finds Live measurements.
    t->toolSearch_->clear();
    for (const QString q : {"Live measurements", "runtime", "Canlı"}) {
        t->navSearch_->setText(q); spin(80);
        QStringList hits;
        for (int i = 0; i < t->toolResults_->childCount(); ++i) if (!t->toolResults_->child(i)->isHidden()) hits << t->toolResults_->child(i)->data(0, Qt::UserRole).toString();
        note(QString("rail search '%1' -> shortcuts [%2] (group visible=%3)").arg(q, hits.join(", ")).arg(!t->toolResults_->isHidden()));
        if (q != "Canlı") check(hits.contains("page:runtimehealth"), "rail search '" + q + "' finds Live measurements");
    }
    t->navSearch_->clear();
    // Favourites and recent.
    resetSettings();
    delete t; t = makeTab(); t->navigateTo("page:tools"); spin(150);
    const QString a = t->tools_.value(1).key, b = t->tools_.value(2).key;
    t->navigateTo("tool:" + a); spin(80); t->navigateTo("tool:" + b); spin(80);
    t->navigateTo("page:tools"); spin(150);
    scope = t->findChild<QComboBox *>("healthToolScope");
    scope->setCurrentIndex(scope->findData("recent")); spin(80);
    QStringList recent; for (auto *c : t->toolCatalog_->findChildren<QFrame *>("healthCatalogTool")) recent << c->accessibleName().mid(5);
    note("recent filter shows: " + recent.join(", ") + " | settings: " + gs().value("health/recent_tools").toStringList().join(','));
    check(recent.size() == 2, "Recent lists the two opened tools");
    QStringList keys;
    for (auto *c : t->toolCatalog_->findChildren<QFrame *>("healthCatalogTool")) keys << c->accessibleName();
    QStringList labels{t->tools_.value(2).label, t->tools_.value(1).label};
    check(recent.size() == 2 && keys.at(0).contains(labels.at(0)) && keys.at(1).contains(labels.at(1)), "Recent lists the newest first: " + keys.join(" / "));
    QStringList heads;
    for (auto *l : t->toolCatalog_->findChildren<QLabel *>()) if (l->font().bold()) heads << l->text();
    check(heads.contains("Recently used"), "Recent has its own heading: " + heads.join(", "));
    delete t;
}

// ---------------------------------------------------------------- row 03
static void row03() {
    note("ROW 03: System Overview cards");
    resetSettings({{"health/unclean_seen", 2000}});
    userhelper::Callback reply;
    testOverviewHelper = [&](QJsonObject, userhelper::Callback cb) { reply = std::move(cb); };
    auto *page = new OverviewPage;
    page->resize(1765, 765); page->show(); spin(50);
    page->refresh();
    if (!until([&] { return bool(reply); })) { check(false, "overview helper request"); return; }
    QJsonArray cards{
        QJsonObject{{"id", "disk"}, {"level", 0}, {"disks", 1}},
        QJsonObject{{"id", "kernel"}, {"level", -1}},
        QJsonObject{{"id", "thermal"}, {"level", 1}},
        QJsonObject{{"id", "unclean"}, {"level", 2}, {"unclean", 1}, {"newest", 1500}},
        QJsonObject{{"id", "sleep"}, {"level", 2}, {"dgpu_errors", 1}},
    };
    std::exchange(reply, {})({{"ok", true}, {"cards", cards}});
    spin(100);
    QStringList order;
    for (QFrame *card : page->cards_) {
        QStringList labels; for (auto *l : card->findChildren<QLabel *>()) if (l->isVisibleTo(card)) labels << l->text().left(40);
        auto *toggle = card->findChild<QToolButton *>();
        order << QString("%1 {toggle=%2}").arg(labels.mid(0, 2).join(" / ")).arg(toggle ? "yes" : "no");
    }
    note("card order: " + order.join(" || "));
    const QString first = page->cards_.value(0) ? page->cards_.value(0)->findChildren<QLabel *>().value(0)->text() : QString();
    // unclean was reviewed (newest <= unclean_seen) -> acknowledged; sleep (2) unreviewed is first, thermal (1) second.
    auto cardOpen = [&](int i) { auto *c = page->cards_.value(i); return c && !c->findChild<QToolButton *>(); };
    check(cardOpen(0) && cardOpen(1) && !cardOpen(2), "unreviewed warnings first and open, other cards collapsed");
    auto *rev = [&]() -> QFrame * { for (auto *c : page->cards_) for (auto *l : c->findChildren<QLabel *>()) if (l->text().startsWith("Reviewed")) return c; return nullptr; }();
    QString revTag; if (rev) for (auto *l : rev->findChildren<QLabel *>()) if (l->text().startsWith("Reviewed")) revTag = l->text();
    check(revTag.contains("·"), "reviewed card keeps its severity: '" + revTag + "'");
    // Expand a collapsed card with its arrow.
    if (auto *c = page->cards_.value(3)) if (auto *tg = c->findChild<QToolButton *>()) {
        QTest::mouseClick(tg, Qt::LeftButton); spin(30);
        bool vis = false; for (auto *b : c->findChildren<QPushButton *>()) vis |= b->isVisible();
        check(vis, "arrow opens a collapsed card: " + tg->accessibleName());
        tg->setFocus(); QTest::keyClick(tg, Qt::Key_Space); spin(30);
        bool hidden = true; for (auto *b : c->findChildren<QPushButton *>()) hidden &= !b->isVisible();
        check(hidden, "keyboard Space closes it again");
    }
    const QString summaryOk = page->summary_->text();
    shot(page, "overview-cards");
    // Next read fails.
    page->refresh();
    until([&] { return bool(reply); });
    std::exchange(reply, {})({{"ok", false}, {"error", "fixture failure"}});
    spin(50);
    note(QString("after failed read: summary='%1' status='%2' cards=%3").arg(page->summary_->text(), page->status_->text()).arg(page->cards_.size()));
    check(page->summary_->text().startsWith("Showing previous results from") && page->status_->text().contains("fixture failure"),
          "failed read marks previous results");
    shot(page, "overview-failed");
    // Empty data is not healthy.
    page->refresh();
    until([&] { return bool(reply); });
    std::exchange(reply, {})({{"ok", true}, {"cards", QJsonArray{}}});
    spin(50);
    check(page->summary_->text() != "No unreviewed issues in checked areas" && page->worst() != 0,
          QString("empty reply not shown as healthy: '%1' worst=%2").arg(page->summary_->text()).arg(page->worst()));
    // First read empty on a fresh page.
    spin(200); reply = {};
    auto *fresh = new OverviewPage; fresh->show();
    until([&] { return bool(reply); });
    std::exchange(reply, {})({{"ok", true}, {"cards", QJsonArray{}}}); spin(50);
    check(fresh->summary_->text() == "Health check unavailable" && fresh->worst() != 0, "fresh empty reply: '" + fresh->summary_->text() + "'");
    Q_UNUSED(summaryOk); Q_UNUSED(first);
    delete fresh; delete page;
    testOverviewHelper = [](QJsonObject, userhelper::Callback cb) { cb({{"ok", false}, {"error", "fixture: no helper"}}); };
}

static void row09b() {
    note("ROW 09b: open locked tools during CO Search");
    resetSettings();
    HealthTab *t = makeTab();
    QObject owner;
    const auto lease = privileged::acquireCoSearchLease(&owner);
    spin(50);
    for (const QString k : {"Firmware updates", "CPU"}) {
        t->navigateTo("tool:" + k); spin(2500);
        const auto *tool = t->toolByKey(k);
        note(QString("opened '%1' while CO Search active=%2: page enabled=%3 notice=%4 built=%5")
                 .arg(k).arg(privileged::coSearchActive()).arg(tool && tool->page->isEnabled()).arg(t->coSearchNotice_->isVisible()).arg(builtLazy(t->toolPages_)));
    }
    privileged::releaseCpuCurveLease(lease);
    delete t;
}

// ---------------------------------------------------------------- row 06
static void row06() {
    note("ROW 06: symptoms from the Overview and from Diagnostics (helpers absent)");
    resetSettings();
    HealthTab *t = makeTab();
    t->showDiagnostics(DiagnosticsPage::Findings); spin(200);
    auto *adv = t->findChild<AdvancedHealthPage *>();
    if (!adv) { check(false, "Guided checks page built"); return; }
    t->navigateTo("page:overview"); spin(50);
    auto text = [adv] { return adv->view_->report().toText(); };
    for (const auto &c : advanceddiagnostics::triageCategories()) {
        Q_EMIT t->overview_->triage(c.key);
        until([adv] { return !adv->busy_; }, 20000); spin(50);
        const QString fromOverview = text(), msgO = adv->message_->text();
        const QString whereO = where(t);
        QPushButton *button = nullptr;
        for (auto *b : adv->symptoms_->findChildren<QPushButton *>())
            if (b->text().remove('&') == QCoreApplication::translate("advanceddiagnostics", c.shortLabel)) button = b;
        if (!button) { check(false, "symptom button for " + c.key); continue; }
        button->click();
        until([adv] { return !adv->busy_; }, 20000); spin(50);
        const QString fromDiag = text();
        auto norm = [](QString s) { s.remove(QRegularExpression("\\d{1,2}:\\d{2}(:\\d{2})?")); return s; };
        QStringList unreachable; for (const QString &line : fromDiag.split('\n')) if (line.contains("helper", Qt::CaseInsensitive) || line.contains("pkexec") || line.contains("Could not", Qt::CaseInsensitive) || line.contains("Unreachable", Qt::CaseInsensitive) || line.contains("not read", Qt::CaseInsensitive)) unreachable << line.trimmed().left(90);
        check(norm(fromOverview) == norm(fromDiag) && whereO == "diagnostics/investigations",
              QString("symptom '%1' (%2): same report from Overview and Diagnostics (%3 chars), opened at %4").arg(c.key, c.checks.join(','))
                  .arg(fromDiag.size()).arg(whereO));
        check(!unreachable.isEmpty(), QString("symptom '%1' names unreadable sources: %2").arg(c.key, unreachable.mid(0, 2).join(" | ")));
        note("message: " + msgO);
    }
    // Second selection while a check is running.
    const auto cats = advanceddiagnostics::triageCategories();
    adv->startTriage(cats.value(0).key);
    const bool busy = adv->busy_;
    adv->startTriage(cats.value(1).key);
    const QString msg = adv->message_->text();
    const QString chosen = adv->category_->currentData().toString();
    check(!busy || (msg.contains("still running") && chosen == cats.value(0).key),
          QString("second symptom while running (busy=%1): category stays '%2', message '%3'").arg(busy).arg(chosen, msg));
    until([adv] { return !adv->busy_; }, 20000);
    delete t;
}

// ---------------------------------------------------------------- row 08 / 14
static void row08() {
    note("ROW 08: Live measurements");
    resetSettings();
    QTabWidget host;
    auto *page = runtimeHealthPage();
    host.addTab(page, "Live"); host.addTab(new QWidget, "Other");
    host.resize(1400, 800); host.show(); spin(80);
    auto *picker = page->findChild<QComboBox *>("healthMeasurement");
    QCheckBox *live = nullptr; QPushButton *now = nullptr, *more = nullptr;
    for (auto *c : page->findChildren<QCheckBox *>()) live = c;
    for (auto *b : page->findChildren<QPushButton *>()) { if (b->text() == "Measure now") now = b; if (b->text() == "More actions") more = b; }
    auto *report = page->findChild<QPlainTextEdit *>();
    if (!picker || !live || !now || !report) { check(false, "live page widgets found"); return; }
    QList<qint64> stamps; QElapsedTimer clock; clock.start();
    QObject::connect(report, &QPlainTextEdit::textChanged, [&] { if (!report->toPlainText().isEmpty()) stamps << clock.elapsed(); });
    for (int i = 0; i < picker->count(); ++i) {
        picker->setCurrentIndex(i); spin(600);
        QStringList acts; if (more && more->menu()) for (auto *a : more->menu()->actions()) if (a->isVisible()) acts << a->text();
        note(QString("topic %1 '%2': report empty=%3, Every 5 s visible=%4, More actions visible=%5 [%6]")
                 .arg(i).arg(picker->itemText(i)).arg(report->toPlainText().isEmpty()).arg(live->isVisibleTo(page))
                 .arg(more && more->isVisibleTo(page)).arg(acts.join(" / ")));
        check(report->toPlainText().isEmpty(), "selecting topic " + QString::number(i) + " starts no measurement");
        if (i == 3 || i == 4) check(!live->isVisibleTo(page), "no auto option on topic " + QString::number(i));
    }
    picker->setCurrentIndex(0); spin(100);
    stamps.clear(); clock.restart();
    live->setChecked(true);
    spin(16500);
    QStringList gaps; for (int i = 1; i < stamps.size(); ++i) gaps << QString::number(stamps[i] - stamps[i - 1]);
    note(QString("auto: first update at %1 ms, updates=%2, gaps=%3").arg(stamps.value(0, -1)).arg(stamps.size()).arg(gaps.join(',')));
    check(stamps.size() >= 3 && stamps.value(0) < 1500, "auto measurement starts at once and repeats");
    host.setCurrentIndex(1); stamps.clear(); spin(11000);
    check(stamps.isEmpty(), QString("no auto refresh while another tab is shown (updates=%1)").arg(stamps.size()));
    host.setCurrentIndex(0); spin(200);
    picker->setCurrentIndex(1); spin(100);
    check(!live->isChecked(), "changing topic switches auto measurement off");
    // Stale reply: pw-top fake sleeps 3 s, then switch topic.
    picker->setCurrentIndex(6); spin(50);
    now->click(); spin(200);
    picker->setCurrentIndex(0); spin(4000);
    check(!report->toPlainText().contains("FAKE-PW-TOP"), "late PipeWire reply not written to Storage topic");
    picker->setCurrentIndex(6); spin(100);
    note("topic 6 after return: '" + report->toPlainText().left(120).replace('\n', ' ') + "'");
}
static void row14() {
    note("ROW 14: More actions per measurement");
    QWidget host; auto *page = runtimeHealthPage(&host);
    new QVBoxLayout(&host); host.layout()->addWidget(page); host.resize(1200, 700); host.show(); spin(50);
    auto *picker = page->findChild<QComboBox *>("healthMeasurement");
    QPushButton *more = nullptr; for (auto *b : page->findChildren<QPushButton *>()) if (b->text() == "More actions") more = b;
    const QList<QStringList> expected{{"Measure SSD writes", "Enter SSD counters…", "Trace writes (4 s)"}, {}, {"Trace latency and timers (4 s)"},
                                      {"Save kernel baseline"}, {"Trace USB runtime power (10 s)"}, {"Measure Wi-Fi packet loss…"}, {}};
    for (int i = 0; i < picker->count(); ++i) {
        picker->setCurrentIndex(i); spin(30);
        QStringList acts; for (auto *a : more->menu()->actions()) if (a->isVisible()) acts << a->text();
        const bool vis = more->isVisibleTo(page);
        check((vis ? acts : QStringList()) == expected[i] && vis == !expected[i].isEmpty(),
              QString("topic %1 '%2' More actions %3 [%4]").arg(i).arg(picker->itemText(i), vis ? "shown" : "hidden", acts.join(" / ")));
    }
}

// ---------------------------------------------------------------- row 15 (screenshots)
static void shots() {
    note("ROW 15: screenshots " + qEnvironmentVariable("HC_TAG"));
    const QString tag = qEnvironmentVariable("HC_TAG");
    const QSize size(qEnvironmentVariableIntValue("HC_W"), qEnvironmentVariableIntValue("HC_H"));
    userhelper::Callback reply;
    testOverviewHelper = [&](QJsonObject, userhelper::Callback cb) { reply = std::move(cb); };
    HealthTab *t = makeTab(size.width(), size.height());
    t->overview_->refresh(); until([&] { return bool(reply); });
    QJsonArray cards{QJsonObject{{"id", "disk"}, {"level", 0}, {"disks", 1}}, QJsonObject{{"id", "kernel"}, {"level", -1}},
                     QJsonObject{{"id", "thermal"}, {"level", 1}}, QJsonObject{{"id", "sleep"}, {"level", 2}, {"dgpu_errors", 1}}};
    std::exchange(reply, {})({{"ok", true}, {"cards", cards}}); spin(200);
    shot(t, tag + "-overview");
    t->navigateTo("page:tools"); spin(300); shot(t, tag + "-tools");
    for (const QString k : {"investigations", "evidence", "runtimehealth", "boot"}) { t->navigateTo("page:" + k); spin(300); shot(t, tag + "-" + k); }
    // Text that does not fit: labels whose text is elided by their width.
    int clipped = 0; QStringList where;
    for (const QString k : {"overview", "tools", "investigations", "evidence", "runtimehealth", "boot"}) {
        t->navigateTo("page:" + k); spin(200);
        for (auto *b : t->findChildren<QAbstractButton *>()) {
            if (!b->isVisible() || b->text().isEmpty()) continue;
            const int need = b->fontMetrics().horizontalAdvance(QString(b->text()).remove('&')) + 12;
            if (b->width() < need && !qobject_cast<QToolButton *>(b) && b->objectName() != "healthToolCategory") { ++clipped; where << k + ":" + b->text(); }
        }
    }
    note(QString("buttons narrower than their text: %1 %2").arg(clipped).arg(where.mid(0, 12).join(" | ")));
    delete t;
}


// ---------------------------------------------------------------- row 06, late answers
// Built with CENTURION_PRIVILEGED_FIXTURE: privileged::run starts this binary as
// "pkexec <helper>"; main() answers as a fake health-reader after HC_FAKE_DELAY_MS
// (HC_FAKE_SLOW_OP: only that op is slow). Each op is logged to HC_FAKE_LOG.
static QStringList fakeLog() {
    QFile f(qEnvironmentVariable("HC_FAKE_LOG"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
}
static void clearFakeLog() { QFile::remove(qEnvironmentVariable("HC_FAKE_LOG")); }
static QStringList triageOps(const QString &key) {
    QStringList ops;
    for (const auto &c : advanceddiagnostics::triageCategories())
        if (c.key == key) for (const QString &code : c.checks) for (const QString &op : investigations::opsFor(code)) if (!ops.contains(op)) ops << op;
    return ops;
}
static void row06late() {
    note("ROW 06 (late answers): fake health-reader with delayed replies");
    const auto cats = advanceddiagnostics::triageCategories();
    QString first, second;
    for (const auto &c : cats) if (!triageOps(c.key).isEmpty()) { if (first.isEmpty()) first = c.key; else if (second.isEmpty()) second = c.key; }
    if (first.isEmpty() || second.isEmpty()) { check(false, "two symptoms that read through health-reader"); return; }
    note("symptoms: " + first + " " + triageOps(first).join(',') + " / " + second + " " + triageOps(second).join(','));

    // A: slow answers. The page waits, refuses a second symptom, then shows the first one's report.
    resetSettings(); clearFakeLog();
    qputenv("HC_FAKE_DELAY_MS", "1500"); qunsetenv("HC_FAKE_SLOW_OP");
    HealthTab *t = makeTab();
    t->showDiagnostics(DiagnosticsPage::Findings); spin(200);
    auto *adv = t->findChild<AdvancedHealthPage *>();
    if (!adv) { check(false, "Guided checks page built"); delete t; return; }
    QElapsedTimer clock; clock.start();
    adv->startTriage(first); spin(400);
    check(adv->busy_ && adv->message_->text().contains("through health-reader"),
          "A: waiting for the helper: busy=" + QString::number(adv->busy_) + " message '" + adv->message_->text() + "'");
    adv->startTriage(second);
    check(adv->category_->currentData().toString() == first && adv->message_->text().contains("still running"),
          "A: second symptom refused while waiting: category '" + adv->category_->currentData().toString() + "'");
    t->navigateTo("page:overview"); spin(50);
    Q_EMIT t->overview_->triage(second); spin(100);
    check(where(t) == "diagnostics/investigations" && adv->category_->currentData().toString() == first,
          "A: symptom from Overview while waiting: at " + where(t) + ", category '" + adv->category_->currentData().toString() + "'");
    until([adv] { return !adv->busy_; }, 20000); spin(50);
    const int ms = clock.elapsed();
    const QStringList ops = fakeLog();
    check(!adv->busy_ && ops == triageOps(first) && ms >= 1500 * ops.size(),
          QString("A: late answers used: ops %1 in %2 ms").arg(ops.join(',')).arg(ms));
    check(adv->message_->text().isEmpty() && !adv->view_->report().toText().isEmpty()
              && adv->category_->currentData().toString() == first,
          "A: report shown for the first symptom, no failure message ('" + adv->message_->text() + "')");
    // After the answer, a new symptom is accepted.
    clearFakeLog(); qputenv("HC_FAKE_DELAY_MS", "0");
    adv->startTriage(second);
    until([adv] { return !adv->busy_; }, 20000); spin(50);
    check(adv->category_->currentData().toString() == second && fakeLog() == triageOps(second),
          "A: next symptom runs after the answer: " + fakeLog().join(','));

    // B: answer arrives while another page is shown: the report is there on return.
    clearFakeLog(); qputenv("HC_FAKE_DELAY_MS", "1200");
    adv->startTriage(first); spin(100);
    t->navigateTo("page:tools"); spin(50);
    until([adv] { return !adv->busy_; }, 20000); spin(50);
    t->showDiagnostics(DiagnosticsPage::Findings); spin(100);
    check(!adv->busy_ && adv->category_->currentData().toString() == first && !adv->view_->report().toText().isEmpty()
              && adv->message_->text().isEmpty(),
          "B: answer that arrived on another page is shown on return, at " + where(t));

    // C: the window goes away before the answer: no callback into a deleted page.
    clearFakeLog(); qputenv("HC_FAKE_DELAY_MS", "1500");
    adv->startTriage(second); spin(200);
    QPointer<AdvancedHealthPage> gone(adv);
    delete t;
    spin(1500 * triageOps(second).size() + 1500);
    check(!gone && fakeLog().size() == 1, "C: tab deleted while waiting: no crash, later ops not started (" + fakeLog().join(',') + ")");

    // D: one op never answers in time. The page reports it as unavailable and the late exit changes nothing.
    resetSettings(); clearFakeLog();
    const QString slow = triageOps(first).value(0);
    qputenv("HC_FAKE_DELAY_MS", "33000"); qputenv("HC_FAKE_SLOW_OP", slow.toUtf8());
    t = makeTab();
    t->showDiagnostics(DiagnosticsPage::Findings); spin(200);
    adv = t->findChild<AdvancedHealthPage *>();
    clock.restart();
    adv->startTriage(first);
    until([adv] { return !adv->busy_; }, 45000); spin(50);
    const QString msg = adv->message_->text();
    check(!adv->busy_ && clock.elapsed() >= 29000 && msg.contains(slow + ":") && msg.contains("did not finish in time") && !msg.contains(".."),
          QString("D: timeout after %1 ms: '%2'").arg(clock.elapsed()).arg(msg.left(160)));
    check(adv->view_->report().toText().contains("Unknown"), "D: report says Unknown where the slow op was needed");
    const QString report = adv->view_->report().toText();
    spin(6000);  // the fake helper exits ~33 s after start
    check(!adv->busy_ && adv->message_->text() == msg && adv->view_->report().toText() == report,
          "D: the helper's late exit does not change the page");
    qunsetenv("HC_FAKE_SLOW_OP"); qputenv("HC_FAKE_DELAY_MS", "0");
    delete t;
}

int main(int argc, char **argv) {
    if (argc == 2 && QByteArray(argv[1]).endsWith("health-reader")) {  // fake health-reader
        QByteArray in; char buf[4096]; size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, stdin)) > 0) in.append(buf, int(n));
        const QString op = QJsonDocument::fromJson(in).object().value("op").toString();
        QFile log(qEnvironmentVariable("HC_FAKE_LOG"));
        if (log.open(QIODevice::Append)) { log.write(op.toUtf8() + "\n"); log.close(); }
        const QString slowOp = qEnvironmentVariable("HC_FAKE_SLOW_OP");
        if (slowOp.isEmpty() || slowOp == op) QThread::msleep(qEnvironmentVariableIntValue("HC_FAKE_DELAY_MS"));
        std::printf("{\"ok\":true,\"helper_version\":\"fixture\",\"fake_op\":\"%s\"}\n", qPrintable(op));
        return 0;
    }
    Fixture fx;  // before QApplication: XDG paths
    if (!qEnvironmentVariable("HC_THEME").isEmpty()) { QSettings s = gs(); s.setValue("theme", qEnvironmentVariable("HC_THEME")); s.sync(); }
    QApplication app(argc, argv);
    theme::load();
    theme::apply(app);
    QTranslator tr;
    if (qEnvironmentVariable("CENTURION_LANG") == "tr" && tr.load(qEnvironmentVariable("HC_QM"))) app.installTranslator(&tr);
    const QString what = argc > 1 ? argv[1] : "all";
    auto want = [&](const char *k) { return what == "all" || what == k; };
    if (what == "shots") { shots(); return 0; }
    if (want("02")) row02();
    if (want("03")) row03();
    if (want("04")) row04();
    if (want("05")) row05();
    if (want("09")) row09();
    if (want("10")) row10();
    if (want("14")) row14();
    if (want("08")) row08();
    if (want("06")) row06();
    if (what == "09b") row09b();
    if (what == "06late") row06late();
    check(fx.dgpuStatus() == "suspended", "fake dGPU runtime_status still 'suspended'");
    std::printf("SUMMARY pass=%d fail=%d\n", passes, fails);
    return fails ? 1 : 0;
}
