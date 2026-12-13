// NetPage against a fake netguard-helper (a shell script written into the helper directory): the
// connection and port tables are built only while their tab is shown, from the data already received,
// and keep the selection, the sort order and the firewall's exposure summary.
// Plain asserts (no QtTest dependency); runs on the offscreen platform.
#include "../src/blocklog.h"
#include "../src/netfirewall.h"
#include "../src/netpage.h"
#include "../src/privileged.h"
#include "../src/systools.h"
#include "../src/unlock.h"
#include "../src/userhelper.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <cstdio>
#include <functional>

// The page is shown unlocked; the PIN flow is not part of this test.
namespace unlock {
Manager::Manager() : idleTimer_(this) { unlocked_ = true; session_ = 1; }
Manager &Manager::instance() { static Manager m; return m; }
bool Manager::eventFilter(QObject *, QEvent *) { return false; }
void Manager::requestUnlock(QWidget *) {}
void Manager::lock(bool) {}
void Manager::changePin(QWidget *) {}
}
namespace systools { QString installCommand(const QString &tool) { return tool; } }
namespace userhelper {
void runProgram(const QString &, const QStringList &, const QJsonObject &, QObject *context, Callback cb, int) {
    QMetaObject::invokeMethod(context, [cb] { cb({}); }, Qt::QueuedConnection);  // no Wi-Fi here
}
}

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static bool waitFor(const std::function<bool()> &done, int ms = 15000) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

static QJsonObject conn(int i, bool listen = false) {
    return {{"proto", listen && i % 2 ? "udp" : "tcp"}, {"state", listen ? (i % 2 ? "UNCONN" : "LISTEN") : "ESTAB"},
            {"local", listen ? "0.0.0.0" : "192.0.2.10"}, {"lport", listen ? 8000 + i : 40000 + i},
            {"remote", listen ? "" : QStringLiteral("198.51.100.%1").arg(i % 250 + 1)}, {"rport", listen ? 0 : 443},
            {"uid", 1000}, {"pid", 100 + i}, {"name", QStringLiteral("app%1").arg(i)}, {"exe", QStringLiteral("/usr/bin/app%1").arg(i)},
            {"wine", false}, {"bl", false}, {"family", 2}, {"socket_inode", 5000 + i},
            {"fw", "open"}, {"fw_conditional", false}, {"fw_default", listen}};
}

int main(int argc, char **argv) {
    QTemporaryDir state;
    qputenv("XDG_STATE_HOME", state.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", state.path().toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    // The fake helper answers "list" with list.json (failing while list.fail exists, after a pause while
    // list.slow exists) and counts its calls.
    const QString dir = privileged::helperPath(QString());
    QDir().mkpath(dir);
    const auto file = [&](const QString &name) { return dir + QLatin1Char('/') + name; };
    for (const char *name : {"list.fail", "list.slow", "list.calls"}) QFile::remove(file(QLatin1String(name)));
    {
        QFile script(file(QStringLiteral("netguard-helper")));
        CHECK(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
        script.write("#!/bin/sh\nreq=$(cat)\nd=$(dirname \"$0\")\ncase \"$req\" in\n"
                     "*'\"op\":\"list\"'*) echo x >> \"$d/list.calls\"; [ -f \"$d/list.slow\" ] && sleep 2; [ -f \"$d/list.fail\" ] && exit 1; cat \"$d/list.json\";;\n"
                     "*'\"op\":\"status\"'*) echo '{\"ok\":true,\"running\":false,\"whitelist\":[],\"block_apps\":[],\"blacklist\":[],\"labels\":{}}';;\n"
                     "*) echo '{\"ok\":false,\"error\":\"unsupported\"}';;\nesac\n");
        script.close();
        script.setPermissions(script.permissions() | QFile::ExeOwner);
    }
    const auto setConns = [&](int connected, int listening, bool duplicate = false) {
        QJsonArray conns;
        for (int i = 0; i < connected; ++i) conns.append(conn(i));
        for (int i = 0; i < listening; ++i) conns.append(conn(i, true));
        if (duplicate) conns.append(conn(0));
        QFile f(file(QStringLiteral("list.json")));
        f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        f.write(QJsonDocument(QJsonObject{{"ok", true}, {"root", false}, {"conns", conns}}).toJson(QJsonDocument::Compact) + '\n');
    };
    const auto calls = [&] { QFile f(file(QStringLiteral("list.calls"))); return f.open(QIODevice::ReadOnly) ? f.readAll().count('x') : 0; };
    const auto touch = [&](const char *name, bool on) {
        if (!on) { QFile::remove(file(QLatin1String(name))); return; }
        QFile f(file(QLatin1String(name))); f.open(QIODevice::WriteOnly);
    };
    setConns(200, 3);

    BlockLog log;
    auto *page = new NetPage(&log);
    page->resize(1100, 750);
    QTabWidget *tabs = nullptr;
    for (auto *t : page->findChildren<QTabWidget *>())
        for (int i = 0; i < t->count(); ++i) if (t->tabText(i) == QStringLiteral("Open Ports")) tabs = t;
    QTreeWidget *connsTree = nullptr, *portsTree = nullptr;
    for (auto *t : page->findChildren<QTreeWidget *>()) {
        if (t->headerItem()->text(0) == QStringLiteral("Program") && t->columnCount() == 10) portsTree = t;
        if (t->columnCount() == 7 && t->headerItem()->text(3) == QStringLiteral("Local")) connsTree = t;
    }
    auto *firewall = page->findChild<FirewallTab *>();
    CHECK(tabs && connsTree && portsTree && firewall);
    if (!tabs || !connsTree || !portsTree || !firewall) return 1;
    int portsTab = -1;
    for (int i = 0; i < tabs->count(); ++i) if (tabs->tabText(i) == QStringLiteral("Open Ports")) portsTab = i;

    // Connections tab: its rows are built; the hidden ports table gets no rows, the firewall still learns
    // which listeners rely on the default policy.
    page->show();
    CHECK(waitFor([&] { return connsTree->topLevelItemCount() == 203; }));
    CHECK(portsTree->topLevelItemCount() == 0);
    CHECK(firewall->exposed().size() == 3);
    QLabel *connInfo = nullptr;
    for (auto *l : page->findChildren<QLabel *>()) if (l->text().contains(QStringLiteral(" shown · "))) connInfo = l;
    CHECK(connInfo);

    // Selection and sort order survive the next refresh.
    connsTree->sortByColumn(1, Qt::DescendingOrder);
    QTreeWidgetItem *pick = nullptr;
    for (int i = 0; i < connsTree->topLevelItemCount(); ++i)
        if (connsTree->topLevelItem(i)->text(1) == QStringLiteral("150")) pick = connsTree->topLevelItem(i);
    CHECK(pick);
    if (pick) connsTree->setCurrentItem(pick);
    const int before = calls();
    CHECK(waitFor([&] { return calls() >= before + 1; }));
    waitFor([] { return false; }, 300);
    CHECK(connsTree->currentItem() && connsTree->currentItem()->text(1) == QStringLiteral("150") && connsTree->currentItem()->isSelected());
    CHECK(connsTree->header()->sortIndicatorSection() == 1 && connsTree->header()->sortIndicatorOrder() == Qt::DescendingOrder);
    CHECK(connsTree->topLevelItem(0)->text(1) == QStringLiteral("299"));

    // Switching to Open Ports draws the data already received, before the next answer.
    touch("list.slow", true);
    waitFor([] { return false; }, 100);
    const int beforeSwitch = calls();
    tabs->setCurrentIndex(portsTab);
    QCoreApplication::processEvents();
    CHECK(portsTree->topLevelItemCount() == 3);
    // New data while the ports are shown: they follow it, the hidden connection rows wait.
    setConns(150, 2);
    touch("list.slow", false);
    CHECK(waitFor([&] { return portsTree->topLevelItemCount() == 2; }));
    CHECK(calls() > beforeSwitch);
    CHECK(connsTree->topLevelItemCount() == 203);
    CHECK(firewall->exposed().size() == 2);
    touch("list.slow", true);
    tabs->setCurrentIndex(0);
    QCoreApplication::processEvents();
    CHECK(connsTree->topLevelItemCount() == 152);
    touch("list.slow", false);

    // A failed refresh keeps the rows and says so.
    touch("list.fail", true);
    CHECK(waitFor([&] { return connInfo && connInfo->text().contains(QStringLiteral("Refresh failed")); }));
    CHECK(connsTree->topLevelItemCount() == 152);
    touch("list.fail", false);
    CHECK(waitFor([&] { return connInfo && !connInfo->text().contains(QStringLiteral("Refresh failed")); }));

    // A selected key that appears twice is not restored.
    for (int i = 0; i < connsTree->topLevelItemCount(); ++i)
        if (connsTree->topLevelItem(i)->text(1) == QStringLiteral("100")) connsTree->setCurrentItem(connsTree->topLevelItem(i));
    CHECK(connsTree->currentItem() && connsTree->currentItem()->text(1) == QStringLiteral("100"));
    setConns(150, 2, true);
    CHECK(waitFor([&] { return connsTree->topLevelItemCount() == 153; }));
    CHECK(!connsTree->currentItem() || !connsTree->currentItem()->isSelected());

    delete page;
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
