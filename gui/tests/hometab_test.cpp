#include "historybarrier.h"
#include "../src/firstrunwizard.h"
#include "../src/guisettings.h"
#include "../src/mainwindow.h"
#include "../src/refreshrate.h"
#include "../src/healthtab.h"
#include "../src/testingpage.h"
#include "../src/unlock.h"
#include "../src/backuppage.h"
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QTableWidget>
#include "../src/notifyprefs.h"
#include "../src/optimizestudio.h"
#include <QPlainTextEdit>
#include "../src/optimizetab.h"
#include "../src/knobrow.h"
#include "../src/int64spinbox.h"
#include "../src/launcherwatch.h"
#include "../src/smartwatch.h"
#include <QCheckBox>
#include <QSpinBox>
#include <QToolTip>
#include <QElapsedTimer>
#include <QHelpEvent>
#include "../src/scenes.h"
#include "../src/smartpage.h"
#include "../src/sysadmin.h"
#include "../src/overviewpage.h"
#include "../src/userhelper.h"
#include <QDialog>
#include <QGridLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QPushButton>
#include <QTreeWidget>
#include "../src/dgpupage.h"
#include "../src/dgpuusage.h"
#include "../src/batterypage.h"
#include "../src/healthcenter.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <future>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../src/quickpanel.h"
#include "../src/hometab.h"
#include "../src/fancurvedialog.h"
#include "../src/lampcanvas.h"
#include "../src/pindialog.h"
#include "lamplayout319.h"
#include "../src/dbusapi.h"
#include <QDBusConnectionInterface>
#include <QDBusPendingReply>
#include "../src/experimentalui.h"
#include "../src/livetiles.h"
#include <climits>
#include "../src/telemetryservice.h"
#include <QApplication>
#include <QComboBox>
#include <QGroupBox>
#include <QSettings>
#include <QTabWidget>
#include <QTabBar>
#include <QAction>
#include <QListWidget>
#include "../src/theme.h"
#include <QLabel>
#include <QMessageBox>
#include <QMenu>
#include <QShortcut>
#include <QSemaphore>
#include <QDoubleSpinBox>
#include <QTemporaryDir>
#include <QFile>
#include <QThread>
#include <QThreadPool>
#include <atomic>
#include <cstdio>
#include <QScopeGuard>
#include <functional>
#include <utility>

namespace pp { extern QString testClassDir; }

namespace sysinfo {
QString testHwmon, testPower, testPowercap, testDrm;
std::function<void()> testChipCheck;
qint64 testSuspend = 0;
telemetry::Tick testClock{10000};
std::function<PresentationReading(PresentationMetric)> testReader;
}
std::function<QString()> testCharge;
QString testFanHwmon;
bool testDeviceReads = false;             // read the fan files too (homeguard_test.cpp)
std::optional<bool> testSilentAccess;     // unset = as on this machine
std::optional<QString> testNvidiaPci;     // unset = this machine's; empty = no NVIDIA GPU
std::function<QHash<QString, int>()> testFirmware;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); std::abort(); } } while (false)

static void until(auto ready, int line = __builtin_LINE()) {
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        if (timer.elapsed() >= 4000) { std::fprintf(stderr, "FAIL %d: still waiting\n", line); std::abort(); }
        QApplication::processEvents();
        QThread::msleep(1);
    }
}

QString testDgpuPath;
std::function<DgpuPage::Report()> testDgpuSweep;
std::function<void(const QJsonObject &)> testDgpuUsage;

std::function<std::optional<QJsonObject>()> testHistoryReader;
std::function<bool()> testOverviewGpu;
std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;

static void historyDialogTest() {
    SmartPage page; // never show the drive page or start its helper
    auto *open = page.findChild<QPushButton *>("openDriveHistory");
    CHECK(open);
    QSemaphore heartbeat;
    std::atomic<bool> responsive{};
    std::atomic<int> reads{};
    testHistoryReader = [&]() -> std::optional<QJsonObject> {
        ++reads;
        QTimer::singleShot(0, &page, [&] { heartbeat.release(); });
        responsive = heartbeat.tryAcquire(1, 1500);
        QJsonArray samples;
        for (int i = 90; i >= 0; --i)
            samples.append(QJsonObject{{"d", QDate::currentDate().addDays(-i).toString(Qt::ISODate)},
                                      {"media_errors", 9007199254740993LL}, {"temp_c", 0}, {"written_tb", 2.25}});
        QJsonObject disk{{"model", "Fixture"}, {"samples", samples}};
        return QJsonObject{{"disks", QJsonObject{{"disk|1000|0123456789ab", disk}}}};
    };
    int days30 = -1, days90 = -1;
    QTimer inspect;
    QObject::connect(&inspect, &QTimer::timeout, &page, [&] {
        auto *dlg = page.findChild<QDialog *>("recordedDriveHistory");
        if (!dlg) return;
        auto *table = dlg->findChild<QTreeWidget *>();
        if (!table || !table->topLevelItemCount()) return;
        inspect.stop();
        CHECK(table->topLevelItemCount() == 91);
        auto *item = table->topLevelItem(0);
        CHECK(item->text(1) == "0" && item->text(2) == "—");
        CHECK(item->text(5) == "9007199254740993" && item->text(7) == "2.25");
        for (auto *box : dlg->findChildren<QComboBox *>()) {
            if (box->findData(30) < 0) continue;
            box->setCurrentIndex(box->findData(30));
            days30 = table->topLevelItemCount();
            box->setCurrentIndex(box->findData(90));
            days90 = table->topLevelItemCount();
        }
        dlg->reject();
    });
    inspect.start(5);
    open->click();
    until([&] { return !inspect.isActive(); });
    CHECK(responsive && reads == 1 && days30 == 30 && days90 == 90);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Closing a queued dialog cancels the read; closing an active one drops its result.
    auto *pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(1);
    for (bool queued : {true, false}) {
        QSemaphore started, release;
        auto block = [&] { started.release(); CHECK(release.tryAcquire(1, 4000)); };
        testHistoryReader = [&]() -> std::optional<QJsonObject> {
            ++reads;
            if (!queued) block();
            return QJsonObject{};
        };
        if (queued) {
            pool->start(block);
            CHECK(started.tryAcquire(1, 3000));
        }
        open->click();
        if (!queued) CHECK(started.tryAcquire(1, 3000));
        auto *dlg = page.findChild<QDialog *>("recordedDriveHistory");
        CHECK(dlg && !open->isEnabled());
        dlg->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        release.release();
        CHECK(pool->waitForDone(3000));
        until([&] { return open->isEnabled(); });
        CHECK(!page.findChild<QDialog *>("recordedDriveHistory"));
        CHECK(reads == (queued ? 1 : 2));
    }
    testHistoryReader = {};
}

// The CPU temperature is shared with the other pages and reused for 1.5 s, so the page's tick once a second can get one that is
// already a second old. It ran out before the next tick, and the line said "unavailable" for half a second, every two seconds.
static void steadyTemperatureTest() {
    std::atomic<qint64> now{100000}, taken{100000};
    sysinfo::testReader = [&](sysinfo::PresentationMetric metric) {
        sysinfo::PresentationReading r;
        if (metric != sysinfo::PresentationMetric::CpuTemp) return r;
        if (now - taken >= 1500) taken = now.load();
        r.quality = telemetry::Quality::Fresh;
        r.captured = telemetry::Tick(taken.load());
        r.ttl = telemetry::Tick(1500);
        r.values["cpu_temp_c"] = 65;
        return r;
    };
    OverviewPage page;
    page.show();
    QStringList said;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 4200) {
        now = 100000 + t.elapsed();
        sysinfo::testClock = telemetry::Tick(now.load());
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        for (const auto *l : page.findChildren<QLabel *>())
            if (l->text().startsWith("Current CPU temperature") && (said.isEmpty() || said.last() != l->text())) said << l->text();
    }
    if (said.size() != 1) std::fprintf(stderr, "%s\n", qPrintable(said.join(" | ")));
    CHECK(said == QStringList{"Current CPU temperature: 65.0 °C"});
    page.hide();
    QThreadPool::globalInstance()->waitForDone();
    QApplication::processEvents();
    sysinfo::testReader = {};
}

// The same line, with each late answer on its own: no timing, the test moves the clock and the page's tick.
static void lateTemperatureTest() {
    // Drawing uses the same pool: one thread for it while a reading is held.
    auto *pool = QThreadPool::globalInstance();
    const int threads = pool->maxThreadCount();
    pool->setMaxThreadCount(threads + 1);
    const auto start = sysinfo::testClock;
    enum Answer { Good, Late, Missing };
    std::atomic<Answer> answer{Good};
    std::atomic<bool> held{};
    std::atomic<qint64> now{start.count()};
    QSemaphore release;
    sysinfo::testReader = [&](sysinfo::PresentationMetric metric) {
        sysinfo::PresentationReading r;
        if (metric != sysinfo::PresentationMetric::CpuTemp) return r;
        if (held) CHECK(release.tryAcquire(1, 20000));
        if (answer == Missing) return r;
        r.quality = telemetry::Quality::Fresh;
        r.ttl = telemetry::Tick(1500);
        r.captured = telemetry::Tick(now.load()) - (answer == Late ? r.ttl : telemetry::Tick(0));
        r.values["cpu_temp_c"] = 65;
        return r;
    };
    OverviewPage page;
    page.show();
    QTimer *tick = nullptr;
    for (auto *t : page.findChildren<QTimer *>()) if (t->isActive() && t->interval() == 1000) tick = t;
    CHECK(tick);
    tick->stop();
    const auto ask = [&](int later) {
        now += later;
        sysinfo::testClock = telemetry::Tick(now.load());
        CHECK(QMetaObject::invokeMethod(tick, "timeout"));
        if (!held) pool->waitForDone();
        QApplication::processEvents();
    };
    const auto says = [&](const char *what) {
        for (const auto *l : page.findChildren<QLabel *>()) if (l->text() == QLatin1String("Current CPU temperature: ") + QString::fromUtf8(what)) return true;
        return false;
    };
    const char *good = "65.0 °C", *none = "unavailable";
    ask(0);
    CHECK(says(good));
    // It ran out while the next one is on its way.
    held = true;
    ask(1400);
    ask(200);
    CHECK(says(good));
    // That one never comes: the old number does not stay.
    ask(1400);
    CHECK(says(none));
    held = false;
    release.release();
    pool->waitForDone();
    QApplication::processEvents();
    ask(0);
    CHECK(says(good));
    // It ran out on the way here, once; then every time.
    answer = Late;
    ask(1600);
    CHECK(says(good));
    ask(1400);
    CHECK(says(none));
    // The sensor is gone: said as soon as the last reading ran out.
    answer = Good;
    ask(0);
    CHECK(says(good));
    answer = Missing;
    ask(1000);
    CHECK(says(good));
    ask(600);
    CHECK(says(none));
    page.hide();
    QApplication::processEvents();
    sysinfo::testReader = {};
    pool->setMaxThreadCount(threads);
}

static void overviewTest() {
    QTemporaryDir root;
    CHECK(root.isValid() && qputenv("XDG_CONFIG_HOME", root.path().toUtf8()));
    sysinfo::testPower = root.filePath("power");
    CHECK(QDir().mkpath(sysinfo::testPower + "/BAT0"));
    QFile type(sysinfo::testPower + "/BAT0/type");
    CHECK(type.open(QIODevice::WriteOnly) && type.write("Battery") == 7);
    type.close();
    OverviewPage page;
    QSemaphore heartbeat;
    std::atomic<int> scans{};
    std::atomic<bool> responsive{};
    testOverviewGpu = [&] {
        if (++scans == 1) {
            QTimer::singleShot(0, &page, [&] { heartbeat.release(); });
            responsive = heartbeat.tryAcquire(1, 1500);
        }
        return false;
    };
    int helpers = 0;
    userhelper::Callback reply;
    // The folders chosen on the Backup page, which keeps them in the group "backup".
    {
        QSettings st(guisettings::file(), QSettings::IniFormat);
        st.beginGroup(QStringLiteral("backup"));
        st.setValue(QStringLiteral("config_dir"), QStringLiteral("/mnt/chosen/config"));
        st.setValue(QStringLiteral("system_dir"), QStringLiteral("/mnt/chosen/system"));
    }
    testOverviewHelper = [&](QJsonObject req, userhelper::Callback cb) {
        CHECK(req["backup_dirs"].toArray() == QJsonArray({"/mnt/chosen/config", "/mnt/chosen/system"}));
        CHECK(QThread::currentThread() == page.thread());
        CHECK(req["battery"] == true && req["dgpu"] == false && req["op"] == "overview");
        CHECK(!reply);
        ++helpers;
        reply = std::move(cb);
    };
    page.refresh();
    until([&] { return bool(reply); });
    CHECK(responsive && scans == 1 && helpers == 1);
    for (int i = 0; i < 20; ++i) page.refresh();
    QJsonArray cards{QJsonObject{{"id", "disk"}, {"level", 0}, {"disks", 1}}};
    std::exchange(reply, {})({{"ok", true}, {"cards", cards}});
    CHECK(page.cards().isEmpty());
    until([&] { return bool(reply); });
    CHECK(scans == 2 && helpers == 2);
    std::exchange(reply, {})({{"ok", true}, {"cards", cards}});
    CHECK(page.cards() == cards);
    page.refresh();
    until([&] { return bool(reply); });
    std::exchange(reply, {})({{"ok", false}, {"error", "helper timed out"}});
    CHECK(page.cards() == cards);
    // HC-UI-03: a failed reading keeps the previous cards, and each of them says so; a good one clears it.
    const auto staleNotes = [&page] {
        int n = 0;
        auto *g = page.findChild<QScrollArea *>()->widget()->findChild<QGridLayout *>();
        for (int i = 0; g && i < g->count(); ++i)
            if (auto *l = g->itemAt(i)->widget()->findChild<QLabel *>("healthCardStale"); l && l->text().contains(" · ")) ++n;
        return n;
    };
    CHECK(staleNotes() == 1);
    auto respond = [&](QJsonArray data) {
        page.refresh();
        until([&] { return bool(reply); });
        std::exchange(reply, {})({{"ok", true}, {"cards", data}});
    };
    respond({});
    CHECK(page.cards() == cards);
    respond({cards.first(), cards.first()});
    CHECK(page.cards() == cards);
    respond({QJsonObject{{"id", "disk"}, {"level", 99}}});
    CHECK(page.cards() == cards);

    cards.append(QJsonObject{{"id", "kernel"}, {"level", 0}});
    cards.append(QJsonObject{{"id", "sleep"}, {"level", 2}, {"dgpu_errors", 1}});
    respond(cards);
    CHECK(page.worst() == 2 && page.cards().at(1).toObject()["level"] == -1);
    CHECK(staleNotes() == 0);
    auto *filter = page.findChild<QComboBox *>("healthAreaFilter");
    auto *scroll = page.findChild<QScrollArea *>();
    CHECK(filter && scroll && scroll->widget());
    auto *grid = scroll->widget()->findChild<QGridLayout *>();
    CHECK(grid && grid->count() == 3);
    filter->setCurrentIndex(1);
    CHECK(grid->count() == 1 && page.cards().size() == 3);
    filter->setCurrentIndex(2);
    CHECK(grid->count() == 1);
    page.setKernelAvailable(true);
    CHECK(grid->count() == 0 && page.cards() == cards && page.worst() == 2);
    filter->setCurrentIndex(0);
    CHECK(grid->count() == 3 && scans == 7 && helpers == 7);

    // A reply from an earlier visit cannot alter the cards or finish a newer check.
    page.show();
    until([&] { return bool(reply); });
    auto late = std::exchange(reply, {});
    page.hide();
    page.show();
    until([&] { return bool(reply); });
    const QJsonArray different{QJsonObject{{"id", "disk"}, {"level", 0}, {"disks", 2}}};
    late({{"ok", true}, {"cards", different}});
    CHECK(page.cards() == cards);
    std::exchange(reply, {})({{"ok", true}, {"cards", different}});
    CHECK(page.cards() == different && scans == 9 && helpers == 9);
    page.hide();

    {
        OverviewPage gone;
        gone.refresh();
        until([&] { return bool(reply); });
    }
    std::exchange(reply, {})({{"ok", true}, {"cards", different}});
    CHECK(scans == 10 && helpers == 10);

    auto *pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(1);
    QSemaphore started, release;
    pool->start([&] { started.release(); CHECK(release.tryAcquire(1, 4000)); });
    CHECK(started.tryAcquire(1, 3000));
    {
        OverviewPage gone;
        gone.refresh();
    }
    release.release();
    CHECK(pool->waitForDone(3000));
    QApplication::processEvents();
    CHECK(scans == 10 && helpers == 10);

    const QString marker = QStringLiteral("health/unclean_seen");
    const auto readMarker = [&] {
        return QSettings(root.filePath("centurion/gui.ini"), QSettings::IniFormat).value(marker);
    };
    const auto reviewButton = [&] {
        return grid->itemAt(0)->widget()->findChild<QPushButton *>("healthMarkReviewed");
    };
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QJsonObject warning{{"id", "unclean"}, {"level", 1}, {"unclean", 1}};
    const QList<QJsonValue> invalidTimes{QJsonValue(QJsonValue::Undefined), QJsonValue(0), QJsonValue(-1),
                                        QJsonValue(1000.5), QJsonValue(now + 3600)};
    for (const auto &stamp : invalidTimes) {
        auto card = warning;
        if (!stamp.isUndefined()) card.insert(QStringLiteral("newest"), stamp);
        respond({card});
        auto *button = reviewButton();
        CHECK(button && !button->isEnabled());
        CHECK(grid->itemAt(0)->widget()->findChild<QLabel *>("healthReviewUnavailable"));
        button->click();
        CHECK(!readMarker().isValid() && !page.cards().first().toObject()["acknowledged"].toBool());
    }

    auto datedWarning = warning;
    datedWarning.insert(QStringLiteral("newest"), now - 120);
    respond({datedWarning});
    auto *button = reviewButton();
    CHECK(button && button->isEnabled());
    QTimer::singleShot(0, &page, [] {
        auto *confirm = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        CHECK(confirm && confirm->button(QMessageBox::Yes));
        confirm->button(QMessageBox::Yes)->click();
    });
    button->click();
    CHECK(readMarker().toLongLong() == now - 120);
    CHECK(page.cards().first().toObject()["acknowledged"].toBool());
    {
        OverviewPage reopened;
        reopened.refresh();
        until([&] { return bool(reply); });
        std::exchange(reply, {})({{"ok", true}, {"cards", QJsonArray{datedWarning}}});
        CHECK(reopened.cards().first().toObject()["acknowledged"].toBool());
    }
    datedWarning.insert(QStringLiteral("newest"), now - 60);
    respond({datedWarning});
    CHECK(reviewButton()->isEnabled() && !page.cards().first().toObject()["acknowledged"].toBool());

    // A review can be taken back; readings that drift a little every day do not reopen it, a worse one does.
    const auto accept = [&] {
        QTimer::singleShot(0, &page, [] {
            auto *confirm = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            CHECK(confirm);
            confirm->button(QMessageBox::Yes)->click();
        });
        reviewButton()->click();
    };
    const auto undoButton = [&] { return grid->itemAt(0)->widget()->findChild<QPushButton *>("healthUndoReview"); };
    const auto reviewed = [&](const QJsonObject &card) {
        respond({card});
        return page.cards().first().toObject()["acknowledged"].toBool();
    };
    CHECK(!undoButton());
    accept();
    CHECK(readMarker().toLongLong() == now - 60 && undoButton());
    CHECK(!reply);
    undoButton()->click();
    CHECK(readMarker().toLongLong() == now - 120);  // the boot reviewed before this one stays reviewed
    respond({datedWarning});
    CHECK(reviewButton() && !undoButton());

    const auto worn = [](double health, const char *date, int level = 1) {
        return QJsonObject{{"id", "battery"}, {"level", level}, {"health", health}, {"full_wh", 60.0}, {"date", date}};
    };
    respond({worn(74.6, "2026-12-20")});
    accept();
    CHECK(reviewed(worn(74.6, "2026-12-20")) && reviewed(worn(74.2, "2026-12-21")) && reviewed(worn(75.3, "2026-12-22")));
    CHECK(!reviewed(worn(73.5, "2026-12-23")) && !reviewed(worn(74.6, "2026-12-23", 2)));
    const auto drive = [](int errors, const char *date) {
        return QJsonObject{{"id", "disk"}, {"level", 1}, {"disks", 1}, {"caution", 1}, {"media_errors", errors}, {"life_used", 3}, {"date", date}};
    };
    respond({drive(2, "2026-12-20")});
    accept();
    CHECK(reviewed(drive(2, "2026-12-21")) && !reviewed(drive(3, "2026-12-22")));
    const auto slept = [](qint64 error, double drain, int sleeps) {
        return QJsonObject{{"id", "sleep"}, {"level", 2}, {"sleeps", sleeps}, {"per_hour", drain}, {"dgpu_errors", 1}, {"newest", sleeps}, {"error_at", error}};
    };
    respond({slept(100, 1.0, 3)});
    accept();
    CHECK(reviewed(slept(100, 1.2, 4)) && !reviewed(slept(100, 1.8, 5)) && !reviewed(slept(200, 1.0, 6)));

    const auto bodyFor = [&](const QJsonObject &card) {
        respond({card});
        const auto *label = grid->itemAt(0)->widget()->findChild<QLabel *>("healthCardBody");
        CHECK(label);
        return label->text();
    };
    QJsonObject cooling{{"id", "cooling"}, {"level", 0}, {"verdict", "ok"}};
    CHECK(bodyFor(cooling).contains(QStringLiteral("(Unknown)")));
    cooling["t"] = 0;
    CHECK(bodyFor(cooling).contains(QStringLiteral("(Unknown)")));
    cooling["t"] = 1.5;
    CHECK(bodyFor(cooling).contains(QStringLiteral("(Unknown)")));
    cooling["t"] = now - 3600;
    CHECK(bodyFor(cooling).contains(QDateTime::fromSecsSinceEpoch(now - 3600).date().toString(Qt::ISODate)));

    QJsonObject battery{{"id", "battery"}, {"level", 0}, {"health", 95}, {"full_wh", 58.0}};
    CHECK(bodyFor(battery).contains(QStringLiteral("measured Unknown")));
    battery["date"] = QStringLiteral("1970-01-01");
    CHECK(bodyFor(battery).contains(QStringLiteral("measured 1970-01-01")));  // explicit date, not a timestamp sentinel
    QJsonObject disk{{"id", "disk"}, {"level", 0}, {"disks", 1}, {"date", "2026-02-30"}};
    CHECK(bodyFor(disk).contains(QStringLiteral("checked Unknown")));
    disk["date"] = QStringLiteral("2026-02-28");
    CHECK(bodyFor(disk).contains(QStringLiteral("checked 2026-02-28")));

    QJsonObject backup{{"id", "backup"}, {"level", 0}, {"newest_verified", true}};
    CHECK(bodyFor(backup).contains(QStringLiteral("Last backup date unknown. Archive verified. Verification date unknown.")));
    backup["age_days"] = 0;
    backup["verified"] = QJsonObject{{"when", "2026-01-02T12:34:56+03:00"}};
    CHECK(bodyFor(backup).contains(QStringLiteral("Last backup 0 day(s) ago. It was verified on 2026-01-02 12:34.")));
    backup["verified"] = QJsonObject{{"when", "2026-01-02"}};
    CHECK(bodyFor(backup).endsWith(QStringLiteral("It was verified on 2026-01-02.")));
    backup["newest_verified"] = false;
    backup["verified"] = QJsonObject{{"name", "archive.tar.gz"}, {"when", "invalid"}, {"ok", false}};
    CHECK(bodyFor(backup).contains(QStringLiteral("verification of archive.tar.gz FAILED (Unknown)")));
    // Reproduce startup preloading while another stacked page is visible.
    // The next show must lay the cards out at the final viewport width even
    // when the helper returns exactly the same data (no subsequent rebuild).
    {
        QStackedWidget host;
        auto *other = new QWidget;
        auto *overview = new OverviewPage;
        host.addWidget(other);
        host.addWidget(overview);
        host.resize(1650, 850);
        host.show();
        QApplication::processEvents();

        const QJsonArray areas{
            QJsonObject{{"id", "cooling"}, {"level", -1}},
            QJsonObject{{"id", "dgpu"}, {"level", -1}},
            QJsonObject{{"id", "sleep"}, {"level", -1}},
            QJsonObject{{"id", "kernel"}, {"level", 0}},
            QJsonObject{{"id", "unclean"}, {"level", 0}, {"boots", 82}, {"reviewed", 8}},
            QJsonObject{{"id", "battery"}, {"level", 0}, {"health", 100}, {"full_wh", 99.9}, {"date", "2026-12-23"}},
            QJsonObject{{"id", "disk"}, {"level", 0}, {"disks", 2}, {"name", "Fixture NVMe SSD"}, {"date", "2026-12-23"}},
            QJsonObject{{"id", "backup"}, {"level", 0}, {"age_days", 2}, {"newest_verified", false},
                        {"verified", QJsonObject{{"name", "centurion-config-2026-12-14_214921-system-gentoo.tar.gz"},
                                                 {"when", "2026-12-14T21:49:00"}, {"ok", true}}}}
        };
        overview->setKernelAvailable(true);
        overview->refresh();
        until([&] { return bool(reply); });
        std::exchange(reply, {})({{"ok", true}, {"cards", areas}});
        auto *areaScroll = overview->findChild<QScrollArea *>();
        CHECK(areaScroll && areaScroll->widget());
        auto *areaGrid = areaScroll->widget()->findChild<QGridLayout *>();
        CHECK(areaGrid && areaGrid->count() == 8 && !overview->isVisible());
        const QJsonArray beforeShow = overview->cards();
        for (int r = 0; r < areaGrid->rowCount(); ++r) CHECK(areaGrid->rowMinimumHeight(r) == 0);

        const auto usedColumns = [&] {
            int used = 0;
            for (int i = 0; i < areaGrid->count(); ++i) {
                int row, column, rowSpan, columnSpan;
                areaGrid->getItemPosition(i, &row, &column, &rowSpan, &columnSpan);
                used = std::max(used, column + columnSpan);
            }
            return used;
        };
        const int wideColumns = 5;  // two on each side of the emblem
        host.setCurrentWidget(overview);
        until([&] { return bool(reply); });
        std::exchange(reply, {})({{"ok", true}, {"cards", areas}});
        CHECK(overview->cards() == beforeShow && beforeShow.size() == areas.size());
        until([&] {
            return areaScroll->viewport()->width() >= 1100 && usedColumns() == wideColumns &&
                   areaGrid->rowMinimumHeight(0) > 0 && areaGrid->rowMinimumHeight(0) == areaGrid->rowMinimumHeight(1);
        });
        {
            auto *emblem = overview->findChild<QFrame *>("healthEmblem");
            auto *sensor = overview->findChild<QLabel *>("healthTemperature");
            CHECK(emblem && sensor);
            CHECK(qAbs(emblem->x() * 2 + emblem->width() - emblem->parentWidget()->width()) <= 1);
            const QRect before = emblem->geometry();
            const QString original = sensor->text();
            // Find a width where only the longer message wraps with this font.
            const QString normal = QStringLiteral("Current CPU temperature: 65.4 °C");
            const QString missing = QStringLiteral("Current CPU temperature: unavailable");
            const int width = sensor->fontMetrics().horizontalAdvance(normal) + 1;
            sensor->setText(normal);
            emblem->layout()->activate();
            const int height = sensor->heightForWidth(width);
            const QRect row = sensor->geometry();
            for (const auto &text : {missing, QStringLiteral("Current CPU temperature: 100.0 °C"), QString()}) {
                sensor->setText(text);
                emblem->layout()->activate();
                CHECK(sensor->heightForWidth(width) == height);
                CHECK(sensor->geometry() == row && emblem->geometry() == before);
            }
            sensor->setText(original);
        }
        const int firstHeight = areaGrid->rowMinimumHeight(0);
        host.resize(1651, 850);
        QApplication::processEvents();
        QApplication::processEvents();
        CHECK(usedColumns() == wideColumns);
        CHECK(qAbs(areaGrid->rowMinimumHeight(0) - firstHeight) <= overview->fontMetrics().height());

        // A viewport can change even if OverviewPage itself does not (e.g.
        // a scrollbar or a parent layout). Exercise that path independently.
        const QSize before = overview->size();
        areaScroll->viewport()->setFixedWidth(650);
        until([&] { return usedColumns() == 2 && areaGrid->rowMinimumHeight(3) > 0; });
        CHECK(overview->size() == before);
        areaScroll->viewport()->setFixedWidth(1650);
        until([&] { return usedColumns() == wideColumns && areaGrid->rowMinimumHeight(3) == 0; });

        auto *areaFilter = overview->findChild<QComboBox *>("healthAreaFilter");
        CHECK(areaFilter);
        areaFilter->setCurrentIndex(1);  // no area needs review in this fixture
        CHECK(areaGrid->count() == 0);
        for (int r = 0; r < areaGrid->rowCount(); ++r) CHECK(areaGrid->rowMinimumHeight(r) == 0);
        areaFilter->setCurrentIndex(0);
        until([&] { return areaGrid->count() == 8 && usedColumns() == wideColumns && areaGrid->rowMinimumHeight(0) > 0; });
        host.hide();
    }
    testOverviewHelper = {};
    testOverviewHelper = [](QJsonObject, userhelper::Callback) {};
    testOverviewGpu = [] { return false; };
    steadyTemperatureTest();
    lateTemperatureTest();
    testOverviewHelper = {};
    testOverviewGpu = {};
}

struct DgpuPageTest {
    static void run() {
        auto *pool = QThreadPool::globalInstance();
        pool->setMaxThreadCount(1);
        QSemaphore started, release;
        std::atomic<int> calls{};
        testDgpuSweep = [&] {
            const int n = ++calls;
            started.release();
            CHECK(release.tryAcquire(1, 20000));
            DgpuPage::Report r;
            r.verdict = QString::number(n);
            r.rows.append({"fake", "state", r.verdict, 0});
            return r;
        };
        DgpuPage page;
        page.show();
        CHECK(started.tryAcquire(1, 20000));
        page.refresh(true);
        page.hide();
        testDgpuUsage({{"error", "hidden"}});
        const bool ignoredUsage = page.usageRows_.isEmpty();
        page.show();
        auto oldUsage = std::move(testDgpuUsage);
        testDgpuUsage = {};
        page.hide();
        page.show();
        CHECK(!testDgpuUsage);
        oldUsage({{"error", "previous session"}});
        CHECK(page.usageRows_.isEmpty() && testDgpuUsage);
        release.release();
        CHECK(pool->waitForDone(20000));
        QApplication::processEvents();
        const bool ignoredReport = page.last_.verdict.isEmpty();
        const bool reran = started.tryAcquire(1, 1000);
        CHECK(ignoredUsage && ignoredReport && reran);
        release.release();
        until([&] { return !page.busy_; });
        CHECK(calls == 2 && page.last_.verdict == "2");
        testDgpuUsage({{"error", "visible"}});
        CHECK(!page.usageRows_.isEmpty());
        // Opened again: the usage rows are there from the first moment, so nothing under them jumps when they are read again.
        const QString drawn = page.shown_;
        page.hide();
        page.show();
        CHECK(started.tryAcquire(1, 20000));
        release.release();
        until([&] { return !page.busy_; });
        CHECK(!page.shown_.isEmpty() && page.shown_.contains("visible") && drawn.contains("visible"));
        testDgpuUsage({{"error", "visible"}});

        QSemaphore busy, unblock;
        pool->start([&] { busy.release(); CHECK(unblock.tryAcquire(1, 20000)); });
        CHECK(busy.tryAcquire(1, 20000));
        page.refresh(false);
        page.hide();
        unblock.release();
        CHECK(pool->waitForDone(20000));
        QApplication::processEvents();
        CHECK(calls == 3 && !page.busy_);
        testDgpuSweep = {};
        testDgpuUsage = {};
    }
};

struct SensorBatchTest {
    static void run() {
        using M = sysinfo::PresentationMetric;
        using Values = QMap<QString, double>;
        using Text = QMap<QString, QString>;
        auto *pool = QThreadPool::globalInstance();
        pool->setMaxThreadCount(1);
        DbusApi api(nullptr);
        std::array<std::atomic<int>, 6> calls{};
        sysinfo::testReader = [&](M m) {
            ++calls.at(int(m));
            sysinfo::PresentationReading r;
            r.captured = sysinfo::testClock;
            r.quality = telemetry::Quality::Fresh;
            r.ttl = telemetry::Tick(1500);
            if (m == M::CpuTemp) {
                r.text = "0 °C";
                r.values["cpu_temp_c"] = 0;
            }
            return r;
        };
        int delivered = 0, rejected = 0, timedOut = 0;
        auto submit = [&](bool numeric) {
            api.requestSensors(numeric, [&, numeric](auto error, const QVariant &result) {
                if (error == QDBusError::LimitsExceeded) { ++rejected; return; }
                if (error == QDBusError::Timeout) { ++timedOut; return; }
                CHECK(error == QDBusError::NoError);
                if (numeric) CHECK(result.value<Values>().value("cpu_temp_c", -1) == 0);
                else CHECK(result.value<Text>().value("cpu") == "0 °C");
                ++delivered;
            });
        };
        for (int i = 0; i < 33; ++i) submit(i % 2);
        CHECK(rejected == 1);
        until([&] { return delivered == 32; });
        for (auto &n : calls) CHECK(n == 1);

        // The GUI has not dispatched timers when the worker resumes.
        QSemaphore started, release;
        pool->start([&] { started.release(); CHECK(release.tryAcquire(1, 4000)); });
        CHECK(started.tryAcquire(1, 3000));
        submit(false);
        submit(true);
        sysinfo::testClock += telemetry::Tick(5000);
        release.release();
        CHECK(pool->waitForDone(3000));
        until([&] { return timedOut == 2; });
        for (auto &n : calls) CHECK(n == 1);
        submit(true);
        until([&] { return delivered == 33; });
        CHECK(pool->waitForDone(3000));
        for (auto &n : calls) CHECK(n == 2);
        CHECK(api.sensorRequests_.isEmpty());

        // A disconnected client must free all its slots without cancelling
        // the remaining client's batch. Inject the same signal as Qt D-Bus.
        auto leave = [&](const QString &client) {
            CHECK(QMetaObject::invokeMethod(&api.sensorClients_, "serviceUnregistered", Q_ARG(QString, client)));
        };
        int stale = 0, kept = 0;
        auto discarded = [&](auto, const auto &) { ++stale; };
        auto remaining = [&](auto error, const QVariant &) {
            CHECK(error == QDBusError::NoError);
            ++kept;
        };
        for (int i = 0; i < 31; ++i) api.requestSensors(i % 2, discarded, ":1.51");
        api.requestSensors(true, remaining, ":1.52");
        leave(":1.51");
        CHECK(api.sensorRequests_.size() == 1);
        api.requestSensors(false, remaining, ":1.53");
        until([&] { return kept == 2; });
        CHECK(stale == 0 && api.sensorClients_.watchedServices().isEmpty());
        for (auto &n : calls) CHECK(n == 3);

        // No listeners left before the queued physical work starts.
        pool->start([&] { started.release(); CHECK(release.tryAcquire(1, 4000)); });
        CHECK(started.tryAcquire(1, 3000));
        api.requestSensors(false, discarded, ":1.54");
        leave(":1.54");
        CHECK(api.sensorRequests_.isEmpty());
        release.release();
        CHECK(pool->waitForDone(3000));
        for (auto &n : calls) CHECK(n == 3);
        api.requestSensors(true, remaining, ":1.55");
        until([&] { return kept == 3; });
        CHECK(stale == 0 && api.sensorClients_.watchedServices().isEmpty());
        for (auto &n : calls) CHECK(n == 4);
        sysinfo::testReader = {};
    }

    // Independent client connections on a real (private) session bus against the exported API.
    static void clients() {
        using M = sysinfo::PresentationMetric;
        auto *pool = QThreadPool::globalInstance();
        pool->setMaxThreadCount(1);
        QSemaphore gate;
        std::atomic<int> reads{};
        std::atomic<bool> hold{true};
        sysinfo::testReader = [&](M m) {
            sysinfo::PresentationReading r;
            if (m == M::CpuTemp) {
                ++reads;
                if (hold) CHECK(gate.tryAcquire(1, 15000));
                r.text = "0 °C";
                r.values["cpu_temp_c"] = 0;
            }
            r.captured = sysinfo::testClock;
            r.quality = telemetry::Quality::Fresh;
            r.ttl = telemetry::Tick(1500);
            return r;
        };
        DbusApi api(nullptr);
        CHECK(api.registerOnBus());
        // Hold connections only by name: disconnectFromBus() closes a connection
        // only once no QDBusConnection object refers to it any more.
        auto open = [](const char *name) { return QDBusConnection::connectToBus(QDBusConnection::SessionBus, QLatin1String(name)).baseService(); };
        auto call = [](const char *name, bool numeric) {
            return QDBusConnection(QLatin1String(name)).asyncCall(QDBusMessage::createMethodCall(QStringLiteral("com.centurion.Centurion"),
                QStringLiteral("/com/centurion/Centurion"), QStringLiteral("com.centurion.Centurion"),
                numeric ? QStringLiteral("SensorValues") : QStringLiteral("Sensors")), 30000);
        };
        auto wait = [](auto ready, int ms) {
            QElapsedTimer t;
            t.start();
            while (!ready() && t.elapsed() < ms) { QApplication::processEvents(); QThread::msleep(1); }
            return ready();
        };
        // Blocking bus query: the GUI thread does not dispatch queued calls meanwhile.
        auto registered = [](const QString &name) {
            const QDBusMessage r = QDBusConnection::sessionBus().call(QDBusMessage::createMethodCall(
                QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                QStringLiteral("org.freedesktop.DBus"), QStringLiteral("NameHasOwner")) << name, QDBus::Block);
            return r.type() == QDBusMessage::ReplyMessage && r.arguments().value(0).toBool();
        };

        // 1. 31 calls from one client and 1 from another fill the 32 slots; a third client is refused.
        open("c1"); open("c2"); open("c3");
        QList<QDBusPendingCall> first;
        for (int i = 0; i < 31; ++i) first << call("c1", i % 2);
        auto second = call("c2", true);
        CHECK(wait([&] { return api.sensorRequests_.size() == 32; }, 4000));
        auto refused = call("c3", false);
        CHECK(wait([&] { return refused.isFinished(); }, 4000));
        CHECK(refused.isError() && refused.error().type() == QDBusError::LimitsExceeded);
        // 2. The first client disconnects: its slots are freed, the batch keeps running for the other.
        QDBusConnection::disconnectFromBus(QStringLiteral("c1"));
        CHECK(wait([&] { return api.sensorRequests_.size() == 1; }, 4000));
        auto third = call("c3", false);
        CHECK(wait([&] { return api.sensorRequests_.size() == 2; }, 4000));
        CHECK(!second.isFinished() && !third.isFinished());
        gate.release();
        CHECK(wait([&] { return second.isFinished() && third.isFinished(); }, 4000));
        CHECK(!second.isError() && !third.isError());
        CHECK((QDBusPendingReply<QMap<QString, double>>(second).value().value("cpu_temp_c", -1) == 0));
        CHECK((QDBusPendingReply<QMap<QString, QString>>(third).value().value("cpu") == "0 °C"));
        CHECK(reads == 1);
        std::puts("sensorclients: 31+1 slots, disconnect frees them, other client answered");

        // 3. The last client leaves while the read is in flight: demand dropped, the read is not cut.
        sysinfo::testClock += telemetry::Tick(2000);
        open("c4");
        auto fourth = call("c4", true);
        CHECK(wait([&] { return api.sensorRequests_.size() == 1 && reads == 2; }, 4000));
        QDBusConnection::disconnectFromBus(QStringLiteral("c4"));
        CHECK(wait([&] { return api.sensorRequests_.isEmpty() && !api.sensorBatch_; }, 4000));
        gate.release();
        hold = false;
        auto fifth = call("c2", false);
        CHECK(wait([&] { return fifth.isFinished(); }, 4000));
        CHECK(!fifth.isError());
        std::puts("sensorclients: last client gone, started read completed, next call answered");

        // 4. Five-second deadline: Timeout to the caller, the late result goes nowhere, the next call works.
        CHECK(pool->waitForDone(4000));
        sysinfo::testClock += telemetry::Tick(2000);
        hold = true;
        QElapsedTimer slow;
        slow.start();
        auto sixth = call("c2", true);
        CHECK(wait([&] { return sixth.isFinished(); }, 9000));
        const auto waited = slow.elapsed();
        CHECK(sixth.isError() && sixth.error().type() == QDBusError::Timeout);
        CHECK(waited >= 4900 && waited < 7000);
        CHECK(api.sensorRequests_.isEmpty());
        gate.release();
        hold = false;
        CHECK(pool->waitForDone(4000));
        auto seventh = call("c2", false);
        CHECK(wait([&] { return seventh.isFinished(); }, 4000));
        CHECK(!seventh.isError());
        std::printf("sensorclients: timeout after %lld ms, late read dropped, next call answered\n", static_cast<long long>(waited));

        // 5. A caller that leaves before the GUI thread handles its call (fire-and-forget scripts).
        sysinfo::testClock += telemetry::Tick(2000);
        hold = true;
        const QString u7 = open("c7");
        call("c7", true);
        // The bus delivers c7's messages in order: once this returns, the Sensors call is queued here.
        QDBusConnection(QLatin1String("c7")).call(QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
            QStringLiteral("org.freedesktop.DBus"), QStringLiteral("GetId")), QDBus::Block);
        QDBusConnection::disconnectFromBus(QStringLiteral("c7"));
        for (int i = 0; i < 400 && registered(u7); ++i) QThread::msleep(5);
        CHECK(!registered(u7));
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 1000) { QApplication::processEvents(); QThread::msleep(1); }
        const bool released = api.sensorRequests_.isEmpty();
        gate.release();
        hold = false;
        CHECK(pool->waitForDone(4000));
        std::printf("sensorclients: caller gone before dispatch, request released within 1 s: %s\n", released ? "yes" : "NO");
        CHECK(released);
        sysinfo::testReader = {};
    }
};

struct HomeTabTest {
    using M = sysinfo::PresentationMetric;
    using Phase = HomeTab::LivePhase;
    // Home → Live Sensors: ten tiles whose readings differ widely in length.
    // Every width must give the fewest balanced rows, each row flush with both
    // edges and equally wide tiles, and no reading may be cut off or run into its trace.
    static void liveTiles() {
        CHECK((livetiles::rowSizes(10, 5) == QList<int>{5, 5}));
        CHECK((livetiles::rowSizes(10, 4) == QList<int>{4, 3, 3}));
        CHECK((livetiles::rowSizes(10, 3) == QList<int>{3, 3, 2, 2}));
        CHECK((livetiles::rowSizes(10, 2) == QList<int>{2, 2, 2, 2, 2}));
        CHECK((livetiles::rowSizes(10, 1) == QList<int>(10, 1)));
        CHECK(livetiles::rowSizes(0, 4).isEmpty());

        const QStringList readings{
            "72 °C", "88°C  ·  awake", "48 °C", "Fan 1 2450 RPM · Fan 2 2610 RPM · Fan 4 1880 RPM",
            "NVMe 1 41 °C · NVMe 2 74 °C", "38.2 W", "package 24.5 W", "CCD0 9.1 W · CCD1 7.4 W",
            "USB-C 1: 100 W PD · USB-C 2: none",
            "Discharging · 76% · 18.4 W · about 3 h 12 min remaining at the current draw"};
        livetiles::TileGrid grid;
        QList<QLabel *> values;
        QList<livetiles::Sparkline *> sparks;
        for (int i = 0; i < readings.size(); ++i) {
            auto *value = new QLabel(readings.at(i));
            values.append(value);
            auto *caption = new QLabel(i == 7 ? QStringLiteral("CCD başına CPU güç ayarları") : QStringLiteral("Sensor %1").arg(i + 1));
            caption->setWordWrap(true);
            sparks.append(grid.add(caption, value));
            if (i != 7 && i != 8) for (double v : {40., 42., 45.}) { sysinfo::testClock += telemetry::Tick(2000); sparks.last()->push(v); }  // CCD, USB-C: text only
        }
        grid.show();
        auto settled = [&](int width, int height) {
            grid.resize(width, height);
            for (int i = 0; i < 4; ++i) QApplication::processEvents();
        };
        auto rows = [&] {
            QMap<int, QList<QFrame *>> byY;
            for (auto *v : std::as_const(values)) byY[v->parentWidget()->y()].append(static_cast<QFrame *>(v->parentWidget()));
            QList<QList<QFrame *>> out;
            for (auto &r : byY) {
                std::sort(r.begin(), r.end(), [](QFrame *a, QFrame *b) { return a->x() < b->x(); });
                out.append(r);
            }
            return out;
        };
        {   // A trace beside a number keeps its place while the number gets shorter and longer again.
            livetiles::TileGrid beside;
            auto *number = new QLabel(QStringLiteral("148.8 W"));
            auto *trace = beside.add(new QLabel(QStringLiteral("CPU power")), number, new QLabel(QStringLiteral("package")), QStringLiteral("boost"));
            for (double v : {40., 42., 45.}) { sysinfo::testClock += telemetry::Tick(2000); trace->push(v); }
            beside.resize(200, 120);
            beside.show();
            for (int i = 0; i < 4; ++i) QApplication::processEvents();
            const QRect place = trace->geometry();
            CHECK(trace->isVisible() && place.width() > 40);
            for (const char *text : {"9.1 W", "48.0 W", "148.8 W"}) {
                number->setText(QString::fromLatin1(text));
                for (int i = 0; i < 4; ++i) QApplication::processEvents();
                CHECK(trace->geometry() == place);
            }
        }
        QSet<int> seen;
        settled(1700, 900);
        // A long caption that fits on one line must not push text-only values below their neighbours.
        CHECK(values.at(7)->y() == values.at(8)->y() && values.at(8)->y() == values.at(9)->y());
        for (int width = 1700; width >= 330; width -= 7) {
            settled(width, 900);
            const auto r = rows();
            QList<int> sizes;
            for (const auto &row : r) sizes.append(int(row.size()));
            CHECK(sizes == livetiles::rowSizes(10, sizes.first()));
            seen.insert(sizes.first());
            for (const auto &row : r) {
                CHECK(row.first()->x() == 0 && row.last()->geometry().right() == grid.width() - 1);
                int lo = INT_MAX, hi = 0;
                for (auto *f : row) { lo = std::min(lo, f->width()); hi = std::max(hi, f->width()); }
                CHECK(hi - lo <= 1);
            }
            // The last row reaches the grid's bottom edge: spare height goes to the tiles.
            if (grid.minimumSizeHint().height() <= grid.height())
                CHECK(r.last().first()->geometry().bottom() == grid.height() - 1);
            for (int i = 0; i < values.size(); ++i) {
                QLabel *value = values.at(i);
                CHECK(value->heightForWidth(value->width()) <= value->height());
                // Spare height (text-only tile, hidden trace) must not push the reading
                // down: it stays directly under the caption, level with its neighbours.
                if (value->height() > value->heightForWidth(value->width())) CHECK(value->alignment() & Qt::AlignTop);
                if (sparks.at(i)->isVisible()) {
                    CHECK(sparks.at(i)->y() >= value->geometry().bottom());
                    CHECK(sparks.at(i)->width() >= value->width() - 2);
                }
            }
            CHECK(!sparks.at(7)->isVisible() && !sparks.at(8)->isVisible());
        }
        CHECK(seen.contains(5) && seen.contains(4) && seen.contains(3) && seen.contains(2));

        // Minimum heights follow the current width only: sweeping back up must
        // give the same minimums as on the way down, never a stale taller one.
        auto tallest = [&] {
            int most = 0;
            for (auto *v : std::as_const(values)) most = std::max(most, v->parentWidget()->minimumHeight());
            return most;
        };
        QMap<int, int> down;
        for (int width = 1700; width >= 330; width -= 37) { settled(width, 300); down[width] = tallest(); }
        int narrowest = 0, widest = INT_MAX;
        for (int width = 330 + (1700 - 330) % 37; width <= 1700; width += 37) {
            settled(width, 300);
            CHECK(tallest() == down.value(width));
            narrowest = std::max(narrowest, tallest());
            widest = std::min(widest, tallest());
        }
        CHECK(widest < narrowest);

        // A missing reading keeps the trace without its end point; the next one starts a new piece of it.
        sparks.first()->push(std::nullopt);
        CHECK(!sparks.first()->isHidden() && sparks.first()->values_.size() == 3 && sparks.first()->gap_);
        sysinfo::testClock += telemetry::Tick(2000); sparks.first()->push(46.);
        CHECK(sparks.first()->values_.size() == 4 && !sparks.first()->gap_ && sparks.first()->breaks_.last());
        sparks.first()->push(47., sysinfo::testClock.count());  // the same acquisition again
        CHECK(sparks.first()->values_.size() == 4);
        for (int i = 0; i < 70; ++i) { sysinfo::testClock += telemetry::Tick(2000); sparks.first()->push(i); }
        CHECK(sparks.first()->values_.size() == 60 && sparks.first()->values_.last() == 69.);
        // The trace covers the same time at every refresh interval.
        sparks.first()->setStep(500);
        for (int i = 0; i < 300; ++i) { sysinfo::testClock += telemetry::Tick(500); sparks.first()->push(i); }
        CHECK(sparks.first()->values_.size() == 240);
        sparks.first()->setStep(10000);
        for (int i = 0; i < 20; ++i) { sysinfo::testClock += telemetry::Tick(10000); sparks.first()->push(i); }
        CHECK(sparks.first()->values_.size() == 12);
        sysinfo::testClock += telemetry::Tick(121000);  // everything left the time axis: the tile gives the place back
        sparks.first()->push(std::nullopt);
        CHECK(sparks.first()->values_.isEmpty() && sparks.first()->isHidden());
        sparks.first()->push(40.);
        CHECK(!sparks.first()->isHidden());

        // The dial repaints when its picture changes (a tick, the colour, the peak or the limit), not on every reading.
        struct Paints final : QObject {
            int count = 0;
            bool eventFilter(QObject *, QEvent *e) override { count += e->type() == QEvent::Paint; return false; }
        } paints;
        livetiles::CrestDial dial(livetiles::Sparkline::Series::Cpu, new QLabel(QStringLiteral("—")));
        dial.resize(250, 150);
        dial.show();
        const auto painted = [&](auto change) {
            for (int i = 0; i < 8; ++i) QApplication::processEvents();
            paints.count = 0;
            change();
            for (int i = 0; i < 8; ++i) QApplication::processEvents();
            return paints.count > 0;
        };
        for (int i = 0; i < 8; ++i) QApplication::processEvents();
        dial.installEventFilter(&paints);
        CHECK(painted([&] { dial.setValue(70.); }));
        CHECK(!painted([&] { dial.setValue(70.); }));
        CHECK(painted([&] { dial.setValue(60.); }));    // fewer ticks, the same peak
        CHECK(!painted([&] { dial.setValue(60.1); }));  // between the same two ticks
        CHECK(painted([&] { dial.setValue(70.5); }));   // a new peak
        CHECK(painted([&] { dial.setLimit(72.); }));    // at the limit now: another colour
        CHECK(!painted([&] { dial.setLimit(72.); }));
        CHECK(painted([&] { dial.setValue(std::nullopt); }));
        dial.setValue(70.2);
        const QImage hot = dial.grab().toImage();
        dial.setValue(69.99);                           // the same ticks, one step cooler
        CHECK(dial.grab().toImage() != hot);

        // A card repainted in part, as for a new point of its trace, looks as if it had been painted whole. Qt itself
        // rounds a few pixels of the rim differently each time; light from another row would change thousands.
        for (const double scale : {1.0, 1.25, 1.5}) {
            livetiles::SensorCard card(QStringLiteral("Processor"), "cpu", livetiles::Sparkline::Series::Cpu, new QLabel(QStringLiteral("61 °C")));
            card.dial()->setValue(61.);
            card.resize(420, 400);
            card.ensurePolished();
            QImage whole(card.size() * scale, QImage::Format_ARGB32_Premultiplied);
            whole.setDevicePixelRatio(scale);
            whole.fill(QColor(theme::BG1));
            QImage unlit = whole;
            card.render(&whole, {}, QRegion(), QWidget::DrawChildren);
            CHECK(!theme::richGraphics() || dials::light() || whole != unlit);
            for (const QRect &part : {QRect(0, 300, 420, 100), QRect(0, 0, 420, 40), QRect(40, 120, 80, 60)}) {
                QImage pieced = whole;
                {
                    QPainter p(&pieced);
                    p.fillRect(part, QColor(theme::BG1));
                }
                card.render(&pieced, part.topLeft(), part, QWidget::DrawChildren);
                int other = 0;
                for (int y = 0; y < whole.height(); ++y)
                    for (int x = 0; x < whole.width(); ++x) other += pieced.pixel(x, y) != whole.pixel(x, y);
                CHECK(other < 50);
            }
        }

        // Ryzen red: the plain reading, the zone past the limit and the alarm are three different colours in every
        // palette, the red is readable there, and a palette change reaches the dial.
        const auto apart = [](const QColor &a, const QColor &b) {
            return std::abs(a.red() - b.red()) + std::abs(a.green() - b.green()) + std::abs(a.blue() - b.blue());
        };
        const QString before = theme::currentTheme();
        dial.setRedInk(theme::RYZEN);
        dial.setLimit(89.);
        dial.setValue(60.);
        for (const auto &entry : theme::themes()) {
            if (!theme::applyLivePalette(*qApp, entry.first)) continue;
            const QColor red(theme::RYZEN);
            CHECK(theme::contrastRatio(red, QColor(theme::BG2)) >= 4.0);
            CHECK(dial.calm() && dial.glow() == red);
            CHECK(apart(red, QColor(theme::WARN)) >= 60);
        }
        CHECK(theme::applyLivePalette(*qApp, before));
        dial.setValue(84.);
        CHECK(!dial.calm() && dial.glow() == QColor(theme::WARN));
        dial.setValue(89.);
        CHECK(!dial.calm() && dial.glow() == QColor(theme::DANGER));
    }
    static void dashboard() {
        QTemporaryDir prefs;
        CHECK(prefs.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, prefs.path());
            QSettings settings(QSettings::IniFormat, QSettings::UserScope, "centurion", "gui");
        settings.setValue("home/experimentalPanelOrder", QStringList{"power", "monitoring", "hardware", "devices"});
        settings.setValue("home/showMonitoring", false);
        settings.setValue("ui/home_details", 1);
        theme::load();
        theme::apply(*qApp);
        testCharge = [] { return QString(); };
        // Use the real Device grid with a three-fan fixture, even on non-Legion hosts.
        testFanHwmon = prefs.path();
        for (const auto *name : {"fan1_target", "fan2_target", "fan4_target", "pwm1_enable"}) {
            QFile file(prefs.filePath(QString::fromLatin1(name)));
            CHECK(file.open(QIODevice::WriteOnly));
            file.write("0");
        }
        // Five profiles, the most a Legion offers: their keys make the profile card the widest of the three.
        const QString profiles = prefs.filePath(QStringLiteral("platform-profile"));
        CHECK(QDir().mkpath(profiles + QStringLiteral("/platform-profile-0")));
        for (const auto &[name, value] : {std::pair{"name", "lenovo-wmi-gamezone"}, {"profile", "balanced"},
                                          {"choices", "low-power balanced performance max-power custom"}}) {
            QFile file(profiles + QStringLiteral("/platform-profile-0/") + QString::fromLatin1(name));
            CHECK(file.open(QIODevice::WriteOnly));
            file.write(value);
        }
        // And a sleeping NVIDIA GPU, so that there are three cards on every machine.
        const QString gpu = prefs.filePath(QStringLiteral("gpu"));
        CHECK(QDir().mkpath(gpu + QStringLiteral("/power")));
        {
            QFile file(gpu + QStringLiteral("/power/runtime_status"));
            CHECK(file.open(QIODevice::WriteOnly));
            file.write("suspended");
        }
        const auto machineGpu = std::exchange(testNvidiaPci, gpu);
        const auto restoreGpu = qScopeGuard([&] { testNvidiaPci = machineGpu; });
        const QString machineProfiles = std::exchange(pp::testClassDir, profiles);
        const auto restoreProfiles = qScopeGuard([&] { pp::testClassDir = machineProfiles; });
        HomeTab home;
        CHECK(home.buttons_.size() == 5 && home.gpuCard_);
        home.livePhase_ = Phase::ReadingDevices;  // keep the fixture independent of worker results
        // Preferences → Drawing: starts at what is saved (rich by default) and saves the other one; "No" keeps the window as drawn.
        {
            auto *drawing = home.findChild<QComboBox *>("graphicsSelector");
            CHECK(drawing && drawing->count() == 2 && theme::savedRichGraphics() && drawing->currentData().toBool());
            const bool drawn = theme::richGraphics();
            const auto choose = [&](bool rich) {
                QTimer::singleShot(0, [] {
                    if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) box->button(QMessageBox::No)->click();
                });
                drawing->setCurrentIndex(drawing->findData(rich));
                Q_EMIT drawing->activated(drawing->currentIndex());
                QCoreApplication::processEvents();
            };
            choose(false);
            CHECK(!theme::savedRichGraphics() && settings.value("ui/graphics") == "plain" && theme::richGraphics() == drawn);
            choose(true);
            CHECK(theme::savedRichGraphics() && theme::richGraphics() == drawn);
        }
        auto *host = home.findChild<QWidget *>("homeWorkspace");
        auto *details = home.findChild<QFrame *>("homeDetailCard");
        auto *tabs = home.findChild<QTabWidget *>("homeDetailTabs");
        auto *power = home.findChild<QGroupBox *>("homePowerCard");
        CHECK(power && power->title() == HomeTab::tr("Power Profile") && power == home.grid_->parentWidget());
        // A chosen refresh interval is stored and reaches running timers; a paused page stays paused.
        {
            QTimer other;
            refreshrate::follow(&other, refreshrate::Group::Graphics, 2000);
            auto *spin = home.findChild<QDoubleSpinBox *>("refreshHome");
            CHECK(spin && spin->value() == 2. && spin->singleStep() == .1 && home.live_->interval() == 2000);
            const bool running = home.live_->isActive();
            spin->stepDown();
            CHECK(home.live_->interval() == 1900 && home.live_->isActive() == running && other.interval() == 2000);
            CHECK(QSettings(QSettings::IniFormat, QSettings::UserScope, "centurion", "gui").value("ui/refresh_home_ms").toInt() == 1900);
            spin->setValue(.1);
            CHECK(home.live_->interval() == 500);
            spin->setValue(2.);
            CHECK(home.live_->interval() == 2000 && !other.isActive());
        }
        auto *live = home.livePanel_;
        CHECK(host && details && tabs && live && live->parentWidget() == host);
        CHECK(tabs->count() == 2 && tabs->currentIndex() == 0);
        CHECK(tabs->tabText(0) == HomeTab::tr("Device") && tabs->tabText(1) == HomeTab::tr("Hardware && Firmware"));
        CHECK(!home.temperaturePlot_);
        // Only the current theme has its preview from the start; the others are drawn on the way to the list.
        for (auto *themes : home.findChildren<QComboBox *>()) {
            const int current = themes->findData(theme::currentTheme());
            if (current < 0 || themes->count() < 10) continue;
            const auto preview = [&](int i) { return themes->itemIcon(i).pixmap(QSize(38, 18)).toImage(); };
            const auto expected = [&](int i) {
                return theme::themePreviewIcon(themes->itemData(i).toString()).pixmap(QSize(38, 18)).toImage();
            };
            const int other = current ? 0 : 1;
            CHECK(preview(current) == expected(current) && preview(other) != expected(other));
            QEvent enter(QEvent::Enter);
            QApplication::sendEvent(themes, &enter);
            for (int i = 0; i < themes->count(); ++i) CHECK(preview(i) == expected(i));
        }
        tabs->widget(1)->setMinimumWidth(390);  // also exercise stacking on hosts with little inventory
        // As on a Legion with every switch: the page fits without a scroll bar when wide, and needs one when narrow.
        if (qApp->arguments().contains("--tall")) tabs->widget(0)->setMinimumHeight(380);
        auto settle = [] { for (int i = 0; i < 8; ++i) QApplication::processEvents(); };
        home.resize(1600, 960);
        home.show();
        home.live_->stop();
        settle();
        for (auto &sensor : home.liveRows_) {
            home.showReading(sensor, sensor.unit.isEmpty() ? QStringLiteral("42") : QStringLiteral("42") + sensor.unit);
            if (sensor.spark) sensor.spark->push(42.);  // rows inside the processor cards have no trace
        }
        settle();
        // Equal cards on top (processor | profile | graphics), then the tiles, then the device card, all full width.
        const auto top = [&] {
            QList<QWidget *> cards{home.cpuCard_, power, home.gpuCard_};
            cards.removeAll(nullptr);
            return cards;
        };
        CHECK(home.cpuCard_);
        const auto wide = [&] {
            const auto cards = top();
            for (int i = 0; i < cards.size(); ++i) {
                CHECK(cards[i]->isVisible() && cards[i]->y() == 0 && cards[i]->height() == power->height());
                CHECK(std::abs(cards[i]->width() - power->width()) <= 2);
                if (i) CHECK(cards[i]->x() > cards[i - 1]->geometry().right());
            }
            CHECK(cards.first()->x() == 0 && cards.last()->geometry().right() == live->geometry().right());
            CHECK(live->isVisible() && live->width() == host->width() && live->y() > power->geometry().bottom());
            CHECK(details->width() == host->width() && details->y() > live->geometry().bottom());
            CHECK(details->y() - live->geometry().bottom() == live->y() - power->geometry().bottom());
        };
        wide();
        CHECK(home.fans_.size() == 3 && home.fullSpeed_ && home.maxAllBtn_);
        // The speeds have their full room before the first reading, whatever the font makes of an empty label.
        for (const auto &fan : home.fans_) CHECK(fan.rpm->height() > 0 && fan.rpm->minimumSize() == fan.rpm->maximumSize());
        // The fan guard keeps the EC stream (GPU temperature) while a fixed speed below the maximum is set.
        home.lowManualFans_ = {QStringLiteral("fan1_target")};
        CHECK(home.keepEcStream());
        home.lowManualFans_.clear();
        CHECK(!home.keepEcStream());
        // Temperatures that stay unreadable end the fixed speed as well; one missed reading does not.
        for (int i = 0; i < 4; ++i) CHECK(!home.fanGuardBlind(false));
        CHECK(!home.fanGuardBlind(true));
        for (int i = 0; i < 4; ++i) CHECK(!home.fanGuardBlind(false));
        CHECK(home.fanGuardBlind(false) && !home.fanGuardBlind(false));
        home.fanGuardMisses_ = 0;
        // Just above the one-row cutoff, switch modes without issuing any hardware command.
        int required = 840;
        for (auto *card : top())
            required = std::max(required, int(top().size()) * (card->minimumSizeHint().width() + theme::GAP_S));
        // At no width on the way there are the three unequal: the profile has a row of its own until they fit.
        // A machine with much to list (fans, drives) makes the page scroll here: the bar's width counts as well.
        const int around = home.width() - host->width() + home.findChild<QScrollArea *>()->verticalScrollBar()->sizeHint().width();
        // The profile keys stay the same widgets and all in view, in both directions; around 900 px they were once rebuilt for ever.
        for (int step = 0; step <= 160; ++step) {
            const int width = step <= 80 ? 1020 - 2 * step : 860 + 2 * (step - 80);
            home.resize(width, 700);
            settle();
            const QList<QWidget *> keys(home.buttons_.cbegin(), home.buttons_.cend());
            settle();
            CHECK(keys.size() == 5 && keys == QList<QWidget *>(home.buttons_.cbegin(), home.buttons_.cend()));
            for (auto *key : keys)
                CHECK(key->isVisible() && key->width() >= 40 && key->height() >= 30
                      && power->rect().contains(QRect(key->mapTo(power, QPoint()), key->size())));
        }
        for (int width = 800; width < required + 20; width += 20) {
            home.resize(around + width, 960);
            settle();
            if (power->y() == 0) wide();
            else CHECK(power->width() == host->width() && power->y() > home.cpuCard_->geometry().bottom());
        }
        home.resize(around + required + 20, 960);
        settle();
        home.resize(home.width() + required + 20 - host->width(), 960);  // a scroll bar may have taken some of it
        settle();
        wide();
        auto checkModes = [&] {
            const auto powerRect = power->geometry(), deviceRect = details->geometry();
            const auto deviceMinimum = details->minimumSizeHint();
            const auto actionRect = home.maxAllBtn_->parentWidget()->geometry();
            const auto turboRect = home.fullSpeed_->geometry();
            auto check = [&](bool on, bool ec, QPushButton *action, const QString &rpm) {
                for (const auto &fan : home.fans_) fan.rpm->setText(rpm);
                home.setMaxMode(on, ec);
                settle();
                CHECK(details->minimumSizeHint() == deviceMinimum);
                CHECK(power->geometry() == powerRect && details->geometry() == deviceRect);
                CHECK(home.fullSpeed_->geometry() == turboRect);
                CHECK(home.maxAllBtn_->isVisible() == !on);
                CHECK(home.maxBannerBtn_->isVisible() == (on && !ec));
                CHECK(home.fullSpeedOffBtn_->isVisible() == (on && ec));
                CHECK(action->parentWidget()->geometry() == actionRect);
                CHECK(action->size() == actionRect.size() && action->width() >= action->minimumSizeHint().width());
                CHECK(action->height() <= std::max({home.maxAllBtn_->sizeHint().height(),
                    home.maxBannerBtn_->sizeHint().height(), home.fullSpeedOffBtn_->sizeHint().height()}));
                CHECK(home.maxBannerText_->toolTip().isEmpty() == !on);
                CHECK(home.maxBannerText_->accessibleName().isEmpty() == !on);
                CHECK(!home.maxBannerText_->geometry().intersects(actionRect));
            };
            check(true, false, home.maxBannerBtn_, "6500 RPM");
            check(true, true, home.fullSpeedOffBtn_, "10000 RPM");
            check(false, false, home.maxAllBtn_, "0 RPM");
            // An unverified Auto and a long message move nothing either; the message is whole in its tooltip.
            const QString note(400, QLatin1Char('n'));
            home.fanRecovery_ = true;
            home.setMaxMode(false, false);
            home.showStatus(note, 0);
            settle();
            CHECK(home.fanRetryBtn_->isVisible() && home.fanRetryBtn_->width() >= home.fanRetryBtn_->minimumSizeHint().width());
            CHECK(home.fanRetryBtn_->parentWidget()->geometry() == actionRect && home.status_->toolTip() == note);
            CHECK(power->geometry() == powerRect && details->geometry() == deviceRect);
            home.fanRecovery_ = false;
            home.setMaxMode(false, false);
            home.showStatus(QString(), 0);
            settle();
        };
        checkModes();
        home.resize(1440, 810);
        settle();
        wide();
        checkModes();
        home.resize(1600, 960);
        settle();
        tabs->setCurrentIndex(1);
        settle();
        CHECK(home.status_->isVisible());
        wide();
        home.resize(660, 780);
        settle();
        // Too narrow for three: the profile gets a row of its own under the sensor cards.
        CHECK(live->width() == host->width() && power->width() == live->width() && details->width() == live->width());
        CHECK(home.cpuCard_->y() == 0 && power->y() > home.cpuCard_->geometry().bottom());
        CHECK(live->y() > power->geometry().bottom() && details->y() > live->geometry().bottom());
        tabs->setCurrentIndex(0);
        settle();
        checkModes();
        tabs->setCurrentIndex(1);
        home.resize(1599, 960);
        settle();
        wide();
        const auto action = [&](const QString &name) -> QAction * {
            for (auto *a : home.findChildren<QAction *>()) if (a->text() == name) return a;
            return nullptr;
        };
        auto *sensors = action(HomeTab::tr("Live Sensors"));
        auto *hardware = action(HomeTab::tr("Hardware && Firmware"));
        auto *reset = action(HomeTab::tr("Reset dashboard layout"));
        auto *monitor = action(HomeTab::tr("Monitoring"));
        CHECK(sensors && hardware && reset && monitor);
        sensors->trigger();
        hardware->trigger();
        settle();
        CHECK(!live->isVisible() && !home.cpuCard_->isVisible() && !tabs->isTabVisible(1));
        CHECK(power->y() == 0 && power->width() == host->width());
        reset->trigger();
        settle();
        CHECK(tabs->isTabVisible(1) && tabs->currentIndex() == 0);
        wide();
        auto *reorder = action(HomeTab::tr("Reorder panels…"));
        CHECK(reorder);
        QTimer::singleShot(0, &home, [&home] {
            auto *dialog = home.findChild<QDialog *>("reorderDashboardPanels");
            CHECK(dialog);
            auto *list = dialog->findChild<QListWidget *>();
            CHECK(list && list->count() == 2);
            CHECK(list->item(0)->text() == HomeTab::tr("Power Profile") && list->item(1)->text() == HomeTab::tr("Device"));
            list->insertItem(0, list->takeItem(1));
            dialog->accept();
        });
        reorder->trigger();
        settle();
        CHECK(details->y() == 0 && power->y() > details->geometry().bottom() && live->y() > power->geometry().bottom());
        reset->trigger();
        settle();
        wide();
        monitor->trigger();
        settle();
        CHECK(home.temperaturePlot_ && home.temperaturePlot_->isVisible() && !host->isAncestorOf(home.temperaturePlot_));
        home.temperaturePlot_->window()->close();
        settle();
        CHECK(!home.temperaturePlot_->isVisible());
        auto *plot = home.temperaturePlot_;
        monitor->trigger();
        settle();
        CHECK(home.temperaturePlot_ == plot && plot->isVisible());
        plot->window()->close();
        wide();
    }
    static void quickPanel() {
        QTemporaryDir root;
        CHECK(root.isValid());
        sysinfo::testHwmon = root.path();
        sysinfo::testPower = root.path();
        CHECK(QDir().mkdir(root.filePath("BAT0")));
        for (const auto &name : {"type", "capacity"}) {
            QFile f(root.filePath(QStringLiteral("BAT0/") + name));
            CHECK(f.open(QIODevice::WriteOnly));
            f.write(QString(name) == "type" ? "Battery" : "76");
        }
        HomeTab home(HomeTab::Isolated{});
        QuickPanel panel(&home);
        for (auto **label : {&panel.cpu_, &panel.gpu_, &panel.power_, &panel.battery_})
            *label = new QLabel("—", &panel);
        panel.limiter_ = new QLabel(&panel);
        panel.liveTimer_.setInterval(60000);
        auto *pool = QThreadPool::globalInstance();
        pool->setMaxThreadCount(1);
        QSemaphore busy, release;
        pool->start([&] { busy.release(); CHECK(release.tryAcquire(1, 5000)); });
        CHECK(busy.tryAcquire(1, 3000));
        std::atomic<int> calls{};
        sysinfo::testReader = [&](M) { ++calls; return sysinfo::PresentationReading{}; };
        panel.popup({});
        panel.hide();
        release.release();
        CHECK(pool->waitForDone(3000));
        QApplication::processEvents();
        CHECK(!panel.liveTimer_.isActive() && calls == 0);
        CHECK(panel.cpu_->text() == "—");

        // Hold all three acquisitions while the tray joins Home's poll.
        pool->setMaxThreadCount(4);
        QSemaphore gate;
        std::atomic<int> cpu{}, battery{}, package{};
        sysinfo::testReader = [&](M metric) {
            sysinfo::PresentationReading r;
            r.quality = telemetry::Quality::Fresh;
            r.captured = sysinfo::testClock;
            r.ttl = telemetry::Tick(1000);
            if (metric == M::CpuTemp) {
                ++cpu;
                r.values["cpu_temp_c"] = 0;
                r.text = "0 °C";
            } else if (metric == M::Battery) {
                ++battery;
                r.values["battery_percent"] = 76;
                r.values["battery_power_w"] = 4.5;
                r.text = "76%";
            } else {
                CHECK(metric == M::PackagePower);
                ++package;
                r.text = "package 10.0 W";
                r.packageWatts = 10.0;
            }
            CHECK(gate.tryAcquire(1, 5000));
            return r;
        };
        home.live_ = new QTimer(&home);
        home.live_->setInterval(60000);
        home.livePanel_ = new QGroupBox(&home);
        home.fwLimitsAt_ = sysinfo::testClock.count();
        home.fwLimits_["ppt_pl1_spl"] = 10;
        for (auto metric : {M::CpuTemp, M::Battery, M::PackagePower}) {
            const QString unit = metric == M::PackagePower ? "W" : "";
            home.liveRows_.append({new QLabel(&home), new QLabel(&home), {}, metric,
                                   new livetiles::Sparkline(&home), unit, false});
        }
        auto idle = [&] { return home.livePhase_ == Phase::Idle && !panel.liveBusy_; };
        home.show();
        until([&] { return cpu == 1 && battery == 1 && package == 1; });
        panel.popup({});
        panel.hide();
        panel.popup({});
        gate.release(3);
        until(idle);
        CHECK(cpu == 1 && battery == 1 && package == 1);
        CHECK(panel.cpu_->text() == "0 °C" && panel.power_->text() == "10.0 W");
        CHECK(panel.battery_->text() == "76 %" && panel.battery_->toolTip() == "4.5 W");
        CHECK(home.liveRows_.last().value->text() == "package 10.0 W");
        CHECK(home.limiterText().contains("PL1"));

        sysinfo::testClock += telemetry::Tick(2000);
        home.refreshLive();
        panel.refreshLive();
        until([&] { return cpu == 2 && battery == 2 && package == 2; });
        panel.hide();
        gate.release(3);
        until(idle);
        CHECK(cpu == 2 && battery == 2 && package == 2);
        CHECK(home.liveRows_.last().spark->values_.size() == 2);
        home.hide();
        panel.popup({});
        CHECK(panel.cpu_->text() == "—" && !panel.limiter_->isVisible());
        CHECK(panel.power_->text() == "—" && panel.power_->toolTip().isEmpty());
        CHECK(panel.battery_->text() == "—" && panel.battery_->toolTip().isEmpty());
        until([&] { return cpu == 3 && battery == 3 && package == 3; });
        sysinfo::testClock += telemetry::Tick(1000);
        gate.release(3);
        until(idle);
        CHECK(panel.cpu_->text() == "—");
        panel.hide();
        CHECK(pool->waitForDone(3000));
        sysinfo::testReader = {};
    }

    static void battery(bool dashboard) {
        QTemporaryDir root;
        CHECK(root.isValid());
        sysinfo::testPower = root.filePath("power_supply");
        CHECK(QDir().mkdir(sysinfo::testPower));
        const QString path = root.filePath("power_supply/BAT0");
        auto write = [&](const QString &key, const QByteArray &bytes) {
            QFile f(path + '/' + key);
            CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
        };
        auto install = [&](const QByteArray &scope) {
            CHECK(QDir().mkdir(path));
            write("type", "Battery");
            write("scope", scope);
            write("capacity", "76");
        };
        install("System");
        if (!dashboard) {
            CHECK(sysinfo::battery() == "76%");
            CHECK(QDir().rename(path, root.filePath("old")));
            install("Device");
            sysinfo::testClock += telemetry::Tick(2000);
            CHECK(!sysinfo::battery());
            CHECK(!sysinfo::batteryPresent());
            return;
        }

        HomeTab home(HomeTab::Isolated{});
        home.live_ = new QTimer(&home);
        home.live_->setInterval(60000);
        home.livePanel_ = new QGroupBox(&home);
        home.fwLimitsAt_ = sysinfo::testClock.count();
        auto *value = new QLabel(&home);
        home.liveRows_.append({new QLabel(&home), value, {}, M::Battery, nullptr, {}, false});
        auto poll = [&](int ms) {
            sysinfo::testClock += telemetry::Tick(ms);
            home.refreshLive();
            until([&] { return home.livePhase_ == Phase::Idle; });
        };
        home.show();
        poll(0);
        CHECK(value->text() == "76%");
        write("capacity", "");
        poll(2000);
        CHECK(value->text() == "76%"); // transient failure on the same battery
        CHECK(QDir().rename(path, root.filePath("old")));
        install("System");
        write("capacity", "43");
        poll(500);
        CHECK(value->text() == "—"); // unavailable slot, different battery
        poll(1500);
        CHECK(value->text() == "43%");
        sysinfo::testSuspend += 500000000;
        poll(500);
        CHECK(value->text() == "—");
        home.hide();
    }

    static void run() {
        auto *pool = QThreadPool::globalInstance();
        pool->setMaxThreadCount(4);
        HomeTab home(HomeTab::Isolated{});
        home.live_ = new QTimer(&home);
        home.live_->setInterval(60000);
        home.livePanel_ = new QGroupBox(&home);
        auto *spark = new livetiles::Sparkline(&home);
        auto *plot = home.temperaturePlot_ = new experimentalui::TemperaturePlot(&home);
        auto *value = new QLabel(&home);
        home.liveRows_.append({new QLabel(&home), value, {}, M::CpuTemp, spark, "°C", false});
        std::atomic<int> firmwareReads{};
        testFirmware = [&] {
            ++firmwareReads;
            return QHash<QString, int>{{"cpu_temp", 90}};
        };
        QSemaphore telemetryGate, deviceGate;
        std::atomic<int> calls{}, scans{}, active{}, peak{};
        sysinfo::PresentationReading sample;
        sample.quality = telemetry::Quality::Fresh;
        sample.captured = sysinfo::testClock;
        sample.ttl = telemetry::Tick(1500);
        sample.text = "94 °C";
        sample.values["cpu_temp_c"] = 94;
        sysinfo::testReader = [&](M metric) {
            CHECK(metric == M::CpuTemp);
            ++calls;
            CHECK(telemetryGate.tryAcquire(1, 5000));
            return sample;
        };
        // The second stage of a sweep: a row without a metric, read on the worker.
        auto *second = new QLabel(&home);
        home.liveRows_.append({new QLabel(&home), second, [&] {
            const int n = ++active;
            peak = std::max(n, peak.load());
            ++scans;
            CHECK(deviceGate.tryAcquire(1, 5000));
            --active;
            return QStringLiteral("second");
        }, {}, nullptr, {}, false});
        auto idle = [&] { return home.livePhase_ == Phase::Idle; };
        home.show();
        until([&] { return calls == 1; });
        QObject other;
        int deliveries = 0;
        TelemetryService::instance().request({M::CpuTemp}, &other, [&](auto r) {
            CHECK(r.value(int(M::CpuTemp)).freshCpuTempC() == 94);
            ++deliveries;
        });
        home.hide();
        home.show();
        telemetryGate.release();
        until([&] { return scans == 1 && deliveries == 1; });
        CHECK(calls == 1);
        for (int i = 0; i < 4; ++i) {
            home.hide();
            home.show();
            CHECK(home.livePhase_ == Phase::ReadingDevices);
        }
        deviceGate.release();
        until([&] { return calls == 2; });
        CHECK(plot->samples_.isEmpty() && value->text().isEmpty());
        telemetryGate.release(20);
        until([&] { return scans == 2; });
        deviceGate.release();
        until(idle);
        CHECK(peak == 1 && scans == 2);
        CHECK(firmwareReads == 1); // hidden during the first device call
        CHECK(plot->samples_.size() == 1 && plot->samples_.last().cpu == 94);
        CHECK(spark->values_ == QList<double>{94} && home.limiterTone_ == "warn");
        home.refreshLive();
        until([&] { return scans == 3; });
        sysinfo::testClock += sample.ttl;
        deviceGate.release(4);
        until(idle);
        auto missing = [&] {
            CHECK(!plot->samples_.last().cpu && spark->values_.size() == 1);
            CHECK(home.limiterText_.isEmpty());
        };
        missing();
        sample.captured = sysinfo::testClock;
        sample.values.clear();
        home.refreshLive();
        until(idle);
        missing();
        sample.values["cpu_temp_c"] = std::numeric_limits<double>::quiet_NaN();
        home.refreshLive();
        until(idle);
        missing();
        sample.values["cpu_temp_c"] = 0.;
        sample.text = "0 °C";
        home.refreshLive();
        until(idle);
        CHECK(plot->samples_.last().cpu == 0. && spark->values_.size() == 2 && spark->values_.last() == 0.);
        CHECK(!home.limiterText_.isEmpty() && home.limiterTone_ == "muted");

        // A slow second stage must also retire the previous limiter verdict.
        home.refreshLive();
        until([&] { return scans == 7; });
        sysinfo::testClock += telemetry::Tick(6000);
        deviceGate.release(20);
        until(idle);
        CHECK(!plot->samples_.last().cpu && spark->values_.size() == 2);
        CHECK(home.limiterText_.isEmpty());

        // A new session with no CPU row must not receive the old callback,
        // even though the other subscriber still gets the shared reading.
        CHECK(telemetryGate.tryAcquire(telemetryGate.available()));
        sample.captured = sysinfo::testClock;
        sample.text = "70 °C";
        sample.values["cpu_temp_c"] = 70;
        const auto oldText = value->text();
        home.refreshLive();
        until([&] { return calls == 8; });
        TelemetryService::instance().request({M::CpuTemp}, &other, [&](auto r) {
            CHECK(r.value(int(M::CpuTemp)).freshCpuTempC() == 70);
            ++deliveries;
        });
        home.hide();
        home.liveRows_.clear();
        home.show();
        telemetryGate.release();
        until([&] { return deliveries == 2 && idle(); });
        CHECK(value->text() == oldText && calls == 8 && scans == 7);

        // Hold the only pool thread until after hide. Exercise each source
        // without requesting telemetry, so only the second stage is queued.
        home.hide();
        plot->hide();
        std::atomic<int> getters{};
        home.liveRows_.append({new QLabel(&home), value, [&] {
            ++getters;
            return QStringLiteral("local");
        }, {}, nullptr, {}, false});
        sysinfo::testClock += telemetry::Tick(15000);
        pool->setMaxThreadCount(1);
        QSemaphore busy, unblock;
        pool->start([&] { busy.release(); CHECK(unblock.tryAcquire(1, 5000)); });
        CHECK(busy.tryAcquire(1, 3000));
        home.show();
        until([&] { return home.livePhase_ == Phase::ReadingDevices; });
        home.hide();
        unblock.release();
        until(idle);
        CHECK(getters == 0 && firmwareReads == 1);
        home.show();
        until(idle);
        CHECK(getters == 1 && firmwareReads == 2);
        CHECK(value->text() == "local");
        home.hide();
        pool->waitForDone();
        testFirmware = {};
        sysinfo::testReader = {};
        deviceReads();
    }

    // The device rows are read beside the sweep: one read at a time, one more for any number of requests meanwhile,
    // and an answer older than a write, a direct read or a suspend is not shown.
    static void deviceReads() {
        HomeTab home(HomeTab::Isolated{});
        auto *combo = home.charge_ = new QComboBox(&home);
        combo->addItem("Standard", "Standard");
        combo->addItem("Fast", "Fast");
        combo->setCurrentIndex(1);
        QSemaphore gate;
        std::atomic<int> reads{}, active{}, peak{};
        std::atomic<bool> readable{true};
        testCharge = [&] {
            const int n = ++active;
            peak = std::max(n, peak.load());
            ++reads;
            CHECK(gate.tryAcquire(1, 5000));
            --active;
            return readable ? QStringLiteral("[Standard] Fast") : QString();
        };
        const auto done = [&] { return !home.deviceReadBusy_; };
        const auto begin = [&] {
            const int n = reads;
            combo->setCurrentIndex(1);
            home.refreshDeviceAsync();
            until([&] { return reads == n + 1; });
        };
        for (int i = 0; i < 100; ++i) home.refreshDeviceAsync();
        until([&] { return reads == 1; });
        CHECK(home.deviceReadBusy_ && combo->currentIndex() == 1);
        gate.release(10);
        until(done);
        CHECK(reads == 2 && peak == 1 && combo->currentIndex() == 0);
        CHECK(gate.tryAcquire(gate.available()));

        begin(); ++home.deviceGen_; gate.release(); until(done);          // a write since
        CHECK(combo->currentIndex() == 1);
        begin(); ++home.deviceReadEpoch_; gate.release(); until(done);    // a direct read since
        CHECK(combo->currentIndex() == 1);
        begin(); sysinfo::testSuspend += 500000000; gate.release(); until(done);
        CHECK(combo->currentIndex() == 1);
        begin(); sysinfo::testClock += telemetry::Tick(7000); gate.release(); until(done);
        CHECK(combo->currentIndex() == 1);
        begin(); gate.release(); until(done);
        CHECK(combo->currentIndex() == 0);
        readable = false;                                                 // unreadable is not the last known mode
        begin(); gate.release(); until(done);
        CHECK(combo->currentIndex() == -1);
        testCharge = {};
    }
};

static void testPackagePower() {
    QTemporaryDir root;
    CHECK(root.isValid());
    sysinfo::testPowercap = root.filePath("powercap");
    const QString zone = root.filePath("powercap/intel-rapl:0");
    auto write = [&](const QString &file, const QByteArray &bytes) {
        QFile f(zone + '/' + file);
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    };
    auto install = [&] {
        CHECK(QDir().mkpath(zone));
        write("name", "package-0");
    };
    auto sample = [&](qint64 energy) {
        write("energy_uj", QByteArray::number(energy));
        sysinfo::testClock += telemetry::Tick(1000);
        return sysinfo::cpuPackagePower().value_or(QString());
    };
    install();
    CHECK(sample(0) == "package …");
    CHECK(sample(10000000) == "package 10.0 W");
    CHECK(QDir().rename(zone, root.filePath("old")));
    install();
    CHECK(sample(900000000) == "package …");
    CHECK(sample(910000000) == "package 10.0 W");
    sysinfo::testSuspend += 500000000;
    CHECK(sample(950000000) == "package …");
    CHECK(QFile::rename(zone + "/energy_uj", zone + "/old"));
    CHECK(sample(990000000) == "package …");
    CHECK(sample(990000000) == "package 0.0 W");
    // An immediate second display consumer gets the same sample and
    // cannot advance the shared delta baseline.
    write("energy_uj", "999000000");
    CHECK(sysinfo::cpuPackagePower() == "package 0.0 W");
    sysinfo::testClock += telemetry::Tick(1000);
    write("energy_uj", "");
    CHECK(!sysinfo::cpuPackagePower());
    CHECK(sample(1000000000) == "package …");
    CHECK(sample(1000) == "package …"); // counter reset
    CHECK(sample(10001000) == "package 10.0 W");
}

static void testSensorLifetime() {
    DbusApi api(nullptr);
    QTemporaryDir root;
    CHECK(root.isValid());
    sysinfo::testHwmon = root.filePath("hwmon");
    CHECK(QDir().mkdir(sysinfo::testHwmon));
    const QString chip = root.filePath("hwmon/hwmon0");
    auto write = [](const QString &path, const QByteArray &bytes) {
        QFile file(path);
        CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    };
    auto install = [&](const QByteArray &temperature) {
        CHECK(QDir().mkdir(chip));
        write(chip + "/name", "k10temp");
        write(chip + "/temp1_input", temperature);
    };
    auto snapshot = [] {
        auto cpu = sysinfo::presentationReading(sysinfo::PresentationMetric::CpuTemp);
        return sysinfo::PresentationSnapshot{{{"cpu", cpu}}};
    };
    install("94000");
    auto initial = snapshot();
    CHECK(initial.values().value("cpu_temp_c", -1) == 94);
    CHECK(initial.text().value("cpu") == "94 °C");
    CHECK(api.SensorValues().value("cpu_temp_c", -1) == 94 && api.Sensors().value("cpu") == "94 °C");
    CHECK(QDir().rename(chip, root.filePath("removed")));
    CHECK(initial.text().isEmpty() && initial.values().isEmpty());
    CHECK(snapshot().values().isEmpty());
    CHECK(api.SensorValues().isEmpty() && api.Sensors().isEmpty());
    install("32000");
    CHECK(initial.values().isEmpty() && snapshot().text().isEmpty());
    sysinfo::testClock += telemetry::Tick(1500);
    auto second = snapshot();
    CHECK(second.values().value("cpu_temp_c", -1) == 32);
    write(chip + "/temp1_input", "51000");
    sysinfo::testClock += telemetry::Tick(500);
    sysinfo::testSuspend += 500000000;
    CHECK(second.values().isEmpty() && snapshot().text().isEmpty());
    CHECK(api.SensorValues().isEmpty() && api.Sensors().isEmpty());
    sysinfo::testClock += telemetry::Tick(1500);
    auto resumed = snapshot();
    CHECK(resumed.values().value("cpu_temp_c", -1) == 51);
    CHECK(QFile::rename(chip + "/temp1_input", chip + "/old"));
    write(chip + "/temp1_input", "0");
    CHECK(resumed.text().isEmpty() && snapshot().values().isEmpty());
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(snapshot().values().value("cpu_temp_c", -1) == 0);
    sysinfo::testDrm = root.filePath("drm");
    const QString card = root.filePath("drm/card0");
    auto installCard = [&](const QByteArray &vendor) {
        CHECK(QDir().mkpath(card + "/device/power"));
        CHECK(QDir().mkpath(card + "/gt/gt0"));
        write(card + "/device/vendor", vendor);
        write(card + "/device/power/runtime_status", "active");
        write(card + "/gt/gt0/rps_act_freq_mhz", "720");
    };
    installCard("0x8086");
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(sysinfo::igpu() == "720MHz");
    write(card + "/device/power/runtime_status", "suspended");
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(!sysinfo::igpu());
    CHECK(QDir().rename(card, root.filePath("previous-card")));
    installCard("0x1002");
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(!sysinfo::igpu());
    CHECK(api.SensorValues().value("cpu_temp_c", -1) == 0 && api.Sensors().value("cpu") == "0 °C");
}

struct BatteryHistoryTest {
    static void minute() {
        QTemporaryDir root;
        CHECK(root.isValid());
        CHECK(qputenv("XDG_STATE_HOME", root.path().toUtf8()));
        CHECK(qputenv("XDG_RUNTIME_DIR", root.path().toUtf8()));
        CHECK(qputenv("CENTURION_PGO_TRAIN", "1"));
        sysinfo::testPower = root.filePath("power");
        QDir dir(sysinfo::testPower);
        CHECK(dir.mkpath("AC") && dir.mkpath("BAT0") && dir.mkpath("../centurion"));
        auto put = [&](QString name, QByteArray bytes) {
            QFile f(dir.filePath(name));
            CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
        };
        auto battery = [&](QByteArray energy) {
            put("BAT0/type", "Battery");
            put("BAT0/status", "Discharging");
            put("BAT0/energy_full", "70000000");
            put("BAT0/energy_now", energy);
        };
        put("AC/type", "Mains");
        put("AC/online", "1");
        put("../centurion/scene.json", R"({"active":"First"})");
        battery("60000000");
        const auto pipe = QFile::encodeName(dir.filePath("BAT0/capacity"));
        CHECK(::mkfifo(pipe.constData(), 0600) == 0);
        BatteryPage page;
        QSemaphore heartbeat;
        auto sensor = std::async(std::launch::async, [&] {
            int writer = -1;
            for (int i = 0; i < 2000 && writer < 0; ++i) {
                writer = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
                if (writer < 0) QThread::msleep(1);
            }
            CHECK(writer >= 0);
            QTimer::singleShot(0, &page, [&] { heartbeat.release(); });
            const bool responsive = heartbeat.tryAcquire(1, 1500);
            CHECK(::write(writer, "99", 2) == 2);
            ::close(writer);
            return responsive;
        });
        page.tick(true);
        page.tick(); // no second capacity reader while the first is blocked
        until([&] { return !page.historyPending_; });
        CHECK(sensor.get());
        CHECK(QFile::remove(pipe));
        CHECK(page.isHidden() && page.prevValid_ && page.acValid_);
        CHECK(page.data_["capacity"].toArray().size() == 1);
        CHECK(page.data_["capacity"].toArray().first().toObject()["full"] == 70);
        CHECK(page.prevScene_ == "First");
        put("BAT0/capacity", "99");

        auto *pool = QThreadPool::globalInstance();
        pool->setMaxThreadCount(1);
        auto queued = [&](auto change) {
            QSemaphore busy, release;
            pool->start([&] { busy.release(); CHECK(release.tryAcquire(1, 4000)); });
            CHECK(busy.tryAcquire(1, 3000));
            page.tick();
            CHECK(page.historyPending_);
            change();
            release.release();
            until([&] { return !page.historyPending_; });
        };
        auto advance = [&](qint64 ms) {
            page.prevMono_ -= ms;
            page.prevWall_ -= ms;
            page.acMono_ -= ms;
            page.acWall_ -= ms;
        };
        auto sample = [&] {
            page.tick();
            until([&] { return !page.historyPending_; });
        };
        advance(60000);
        queued([&] {
            put("../centurion/scene.json", R"({"active":"Second"})");
            put("BAT0/energy_now", "59000000");
        });
        CHECK(page.data_["scenes"].toObject()["First"].toObject()["wh"] == 1);
        CHECK(page.prevScene_ == "Second" && page.data_["ac_drain"].toArray().last().toObject()["wh"] == 1);
        const auto days = page.data_["ac_days"].toObject();
        CHECK(days.size() == 1 && days.begin().value().toObject()["full"].toDouble() >= 60);

        // Unknown AC closes the confirmed prefix. It adds no time on
        // either side of the gap, even if Discharging is still readable.
        CHECK(dir.rename("AC", "../adapter"));
        put("BAT0/present", "0");
        CHECK(!scenes::onAc(true).has_value());
        advance(60000);
        sample();
        CHECK(!page.acValid_ && !page.drain_.open);
        const auto drains = page.data_["ac_drain"].toArray();
        CHECK(drains.size() == 1 && drains.first().toObject()["wh"] == 1);
        CHECK(drains.first().toObject()["scene"] == "First");
        CHECK(dir.rename("../adapter", "AC"));
        put("BAT0/present", "1");
        advance(60000);
        sample();
        CHECK(page.data_["ac_days"].toObject() == days && page.drain_.open);

        // A different device under the same path must start a new interval.
        const auto scenesBefore = page.data_["scenes"];
        advance(60000);
        queued([&] {
            CHECK(dir.rename("BAT0", "../old") && dir.mkdir("BAT0"));
            battery("40000000");
        });
        CHECK(page.prevWh_ == 40 && page.data_["scenes"] == scenesBefore);
        CHECK(page.drain_.open && page.drain_.wh == 0 && page.drain_.sec == 0);
        advance(60000);
        queued([&] { sysinfo::testSuspend += 2000000000LL; });
        CHECK(!page.prevValid_ && !page.acValid_ && !page.drain_.open);
        sample();
        CHECK(page.prevValid_ && page.data_["scenes"] == scenesBefore);
        advance(601000);
        put("BAT0/energy_now", "39000000");
        sample();
        CHECK(page.data_["scenes"] == scenesBefore && page.drain_.wh == 0);
        advance(60000);
        page.prevWall_ -= 6000;
        page.acWall_ -= 6000;
        sample();
        CHECK(page.data_["scenes"] == scenesBefore && page.drain_.sec == 0);

        // Long_Life on AC: the firmware can keep reporting Not charging throughout
        // a gaming session. Capture the first drop even if the timer fires early.
        put("BAT0/status", "Not charging");
        put("../centurion/scene.json", R"({"active":"Gaming"})");
        auto reading = [&](QByteArray capacity, QByteArray energy) {
            put("BAT0/capacity", capacity);
            put("BAT0/energy_now", energy);
            advance(59000);
            sample();
        };
        auto records = [&] { return page.data_["ac_drain"].toArray(); };
        reading("78", "77930000");
        reading("78", "77930000");
        CHECK(records() == drains);
        reading("77", "76930000");
        CHECK(records().size() == 2);
        const auto firstLoss = records().last().toObject();
        CHECK(firstLoss["pct"] == 1 && firstLoss["wh"] == 1 && firstLoss["scene"] == "Gaming");
        until([&] { return !page.writer_.busy(); });
        healthcenter::Sources duringGame;
        duringGame.root = root.path();
        duringGame.stores["battery"] = healthcenter::loadStore("battery");
        CHECK(duringGame.stores["battery"].toObject()["ac_drain"].toArray() == records());
        const auto report = healthcenter::report("HC18", duringGame);
        CHECK(report.verdict() == diag::Level::Review && report.toText().contains("1%"));
        reading("73", "72930000");
        CHECK(records().size() == 2 && records().last().toObject()["pct"] == 5);
        CHECK(records().last().toObject()["wh"] == 5 && records().last().toObject()["t"] == firstLoss["t"]);
        CHECK(page.data_["scenes"] == scenesBefore);
        reading("73", "72930000");
        put("BAT0/status", "Charging");
        reading("78", "77930000");
        CHECK(records().size() == 2);

        // No energy counter: keep percentage points without fabricating Wh.
        put("BAT0/status", "Full");
        reading("77", "");
        CHECK(records().size() == 3 && records().last().toObject()["pct"] == 1);
        CHECK(!records().last().toObject().contains("wh"));
        reading("76", "");
        CHECK(records().size() == 3 && records().last().toObject()["pct"] == 2);
        page.refreshDrains();
        CHECK(page.drains_->topLevelItem(0)->text(2) == "2%");
        const auto beforeGap = records();
        // Voltage sag alone must not create a new drop on a charge-only battery.
        put("BAT0/charge_now", "5000000");
        put("BAT0/voltage_now", "15000000");
        reading("76", "");
        put("BAT0/voltage_now", "14500000");
        reading("76", "");
        CHECK(records() == beforeGap);
        put("AC/online", "0");
        reading("75", "");
        put("AC/online", "1");
        reading("74", "");
        CHECK(dir.rename("AC", "../adapter"));
        reading("73", "");
        CHECK(dir.rename("../adapter", "AC"));
        reading("72", "71930000");
        advance(601000);
        reading("71", "70930000");
        CHECK(records() == beforeGap);
        reading("71", "70830000");
        CHECK(records().size() == 4 && records().last().toObject()["wh"] == 0.1);

        // Review 98a6bee, finding 16: sub-threshold steps add up from the start of the stretch.
        auto stretch = [&](const char *scene, QByteArray capacity, QByteArray energy) {
            put("../centurion/scene.json", QByteArray("{\"active\":\"") + scene + "\"}");
            reading(capacity, energy);  // same values, new scene: a fresh stretch, no loss
        };
        stretch("Small", "71", "70830000");
        for (int i = 1; i <= 10; ++i) reading("71", QByteArray::number(70830000 - 9000 * i));
        CHECK(records().size() == 5 && records().last().toObject()["wh"] == 0.09 && records().last().toObject()["scene"] == "Small");
        stretch("Control", "71", "70740000");
        for (int i = 1; i <= 10; ++i) reading("71", QByteArray::number(70740000 - 10000 * i));
        CHECK(records().size() == 6 && records().last().toObject()["wh"] == 0.1);
        // Oscillation around a level is noise, not a loss.
        stretch("Noise", "71", "70640000");
        for (int i = 1; i <= 10; ++i) reading("71", QByteArray::number(i % 2 ? 70645000 : 70640000));
        CHECK(records().size() == 6);
        // Finding 17: a percent drop the energy counter contradicts is suspect until the next reading confirms it.
        stretch("Mixed", "80", "60000000");
        reading("79", "60001000");
        CHECK(records().size() == 6);
        reading("79", "59990000");
        CHECK(records().size() == 7 && records().last().toObject()["pct"] == 1);
        stretch("Rebound", "80", "60000000");
        reading("79", "60000000");
        reading("80", "60000000");
        CHECK(records().size() == 7);

        // Late discovery, disappearance and a different canonical PCI path.
        CHECK(!page.usage_);
        for (const auto *name : {"gpu0", "gpu1"}) {
            testDgpuPath = root.filePath(name);
            CHECK(QDir().mkpath(testDgpuPath + "/power"));
            for (const auto *attr : {"runtime_active_time", "runtime_suspended_time", "runtime_status"}) {
                QFile f(testDgpuPath + "/power/" + attr);
                CHECK(f.open(QIODevice::WriteOnly));
                CHECK(f.write(QString(attr) == "runtime_status" ? "suspended" : "0") > 0);
            }
            sample();
            CHECK(page.usage_ && page.usage_->device().path == testDgpuPath);
            CHECK(QDir().rename(testDgpuPath, testDgpuPath + "-removed"));
            testDgpuPath.clear();
            sample();
        }

        // A finished worker may still have a callback in the GUI queue.
        auto *gone = new BatteryPage;
        put("BAT0/energy_full", "80000000");
        gone->tick(true);
        CHECK(pool->waitForDone(3000));
        delete gone;
        QApplication::processEvents();
        until([&] { return !page.writer_.busy(); });
        QFile saved(BatteryPage::file());
        CHECK(saved.open(QIODevice::ReadOnly));
        const auto cap = QJsonDocument::fromJson(saved.readAll()).object()["capacity"].toArray();
        CHECK(cap.size() == 1 && cap.first().toObject()["full"] == 70);
    }

    static void live() {
        QTemporaryDir root;
        CHECK(root.isValid());
        CHECK(qputenv("XDG_STATE_HOME", root.path().toUtf8()));
        CHECK(qputenv("CENTURION_PGO_TRAIN", "1"));
        sysinfo::testPower = root.path();
        CHECK(QDir().mkdir(root.filePath("BAT0")));
        QFile type(root.filePath("BAT0/type"));
        CHECK(type.open(QIODevice::WriteOnly) && type.write("Battery") == 7);
        type.close();
        QFile modes(root.filePath("BAT0/charge_types"));
        CHECK(modes.open(QIODevice::WriteOnly));
        modes.write("[Standard] Long_Life");
        modes.close();
        const auto pipe = QFile::encodeName(root.filePath("BAT0/capacity"));
        CHECK(::mkfifo(pipe.constData(), 0600) == 0);
        BatteryPage page;
        QSemaphore opened, heartbeat;
        auto sensor = std::async(std::launch::async, [&] {
            const int writer = ::open(pipe.constData(), O_WRONLY | O_CLOEXEC);
            CHECK(writer >= 0);
            opened.release();
            const bool responsive = heartbeat.tryAcquire(1, 1500);
            CHECK(::write(writer, "76", 2) == 2);
            ::close(writer);
            return responsive;
        });
        page.show();
        until([&] { return opened.available() == 1; });
        QTimer::singleShot(0, &page, [&] { heartbeat.release(); });
        until([&] { return sensor.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
        CHECK(sensor.get());
        until([&] { return page.now_->text().contains("76%") && !page.advicePending_; });
        CHECK(page.chargeFile_ == modes.fileName());
        page.hide();
        CHECK(!page.nowTimer_->isActive());
        CHECK(!page.display_);
        // USB event logging continues while hidden, but must not block the GUI.
        CHECK(QDir().mkdir(root.filePath("ucsi-source-psy:0")));
        QFile online(root.filePath("ucsi-source-psy:0/online"));
        CHECK(online.open(QIODevice::WriteOnly) && online.write("0") == 1);
        online.close();
        QSemaphore eventLoop;
        auto usb = std::async(std::launch::async, [&] {
            const int writer = ::open(pipe.constData(), O_WRONLY | O_CLOEXEC);
            CHECK(writer >= 0);
            const bool responsive = eventLoop.tryAcquire(1, 1500);
            CHECK(::write(writer, "74", 2) == 2);
            ::close(writer);
            return responsive;
        });
        page.sampleUsbPower();
        page.sampleUsbPower(); // already in flight
        QTimer::singleShot(0, &page, [&] { eventLoop.release(); });
        until([&] { return usb.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
        CHECK(usb.get());
        until([&] { return !page.lastUsbState_.isEmpty(); });
        const auto events = page.data_["usb_power_events"].toArray();
        CHECK(events.size() == 1 && events.first().toObject()["battery"].toString().contains("74%"));
        // No writer on the capacity pipe: another read would block.
        page.sampleUsbPower();
        until([&] { return !page.usbPending_; });
        CHECK(page.data_["usb_power_events"].toArray().size() == 1);
        CHECK(QFile::remove(root.filePath("BAT0/capacity")));

        // A hidden page drops its subscription without cancelling another
        // view's active read. The old callback cannot publish into the label.
        using M = sysinfo::PresentationMetric;
        std::atomic<int> calls{};
        QSemaphore gate;
        sysinfo::testReader = [&](M metric) {
            CHECK(metric == M::Battery);
            auto state = std::make_shared<sysinfo::BatteryState>();
            state->present = true;
            state->capacity = 0;
            state->energyWh = 0;
            state->fullWh = 52;
            sysinfo::PresentationReading reading;
            reading.quality = telemetry::Quality::Fresh;
            reading.captured = sysinfo::testClock;
            reading.ttl = telemetry::Tick(2000);
            reading.batteryDetails = state;
            ++calls;
            CHECK(gate.tryAcquire(1, 4000));
            return reading;
        };
        page.show();
        until([&] { return calls == 1; });
        page.requestDisplay();
        QObject other;
        bool delivered = false;
        TelemetryService::instance().request({M::Battery}, &other, [&](auto results) {
            const auto r = results.value(int(M::Battery));
            CHECK(r.fresh() && r.batteryDetails && r.batteryDetails->capacity == 0);
            delivered = true;
        });
        page.hide();
        const auto hiddenText = page.now_->text();
        gate.release();
        until([&] { return delivered; });
        CHECK(!page.display_ && page.now_->text() == hiddenText && calls == 1);

        page.show();
        until([&] { return calls == 2; });
        gate.release();
        until([&] { return !page.displayPending_; });
        CHECK(page.display_ && page.now_->text().contains("0%"));
        CHECK(page.now_->text().contains("0.0 / 52.0 Wh"));
        page.requestDisplay();
        until([&] { return calls == 3; });
        sysinfo::testClock += telemetry::Tick(2000);
        gate.release();
        until([&] { return !page.displayPending_; });
        CHECK(!page.display_ && !page.now_->text().contains('%'));
        page.hide();

        auto *pool = QThreadPool::globalInstance();
        CHECK(pool->waitForDone(3000));
        QApplication::processEvents();
        pool->setMaxThreadCount(1);
        QSemaphore busy, unblock;
        pool->start([&] { busy.release(); CHECK(unblock.tryAcquire(1, 4000)); });
        CHECK(busy.tryAcquire(1, 3000));
        page.show();
        page.hide();
        unblock.release();
        CHECK(pool->waitForDone(3000));
        QApplication::processEvents();
        CHECK(calls == 3 && !page.advicePending_);
        sysinfo::testReader = {};
    }

    // Audit: a slow disk (each history write takes 500 ms). GUI cost of save() and shutdown wait.
    static void slowDisk() {
        QTemporaryDir root;
        CHECK(root.isValid() && qputenv("XDG_STATE_HOME", root.path().toUtf8()));
        CHECK(qputenv("CENTURION_PGO_TRAIN", "1"));
        historytest::beforeWrite = [] { QThread::msleep(500); };
        for (int dirty : {0, 1}) {
            for (int round = 0; round < 3; ++round) {
                auto page = std::make_unique<BatteryPage>();
                page->data_["capacity"] = QJsonArray{QJsonObject{{"full", 71}}};
                QElapsedTimer t;
                t.start();
                page->save();
                const double submit = t.nsecsElapsed() / 1e6;
                if (dirty) page->accountCharger(60, false);
                t.restart();
                page.reset();
                std::printf("slowdisk: dirty-after-submit=%d save() on GUI %.3f ms, shutdown wait %lld ms\n",
                            dirty, submit, static_cast<long long>(t.elapsed()));
            }
        }
        {
            auto page = std::make_unique<BatteryPage>();
            QElapsedTimer t;
            t.start();
            page.reset();
            std::printf("slowdisk: idle page shutdown %lld ms\n", static_cast<long long>(t.elapsed()));
        }
        historytest::beforeWrite = {};
    }

    static void writer() {
        QTemporaryDir root;
        CHECK(root.isValid() && qputenv("XDG_STATE_HOME", root.path().toUtf8()));
        CHECK(qputenv("CENTURION_PGO_TRAIN", "1"));
        for (bool block : {false, true}) {
            BatteryPage page;
            CHECK(historytest::probe(block, [&] { page.save(); }));
        }
        for (bool closeImmediately : {false, true}) {
            {
                BatteryPage page;
                page.data_["scenes"] = QJsonObject{{"old", QJsonObject{}}};
                page.data_["capacity"] = QJsonArray{QJsonObject{{"full", 71}}};
                historytest::duringWrite([&] { page.save(); }, [&] {
                    page.resetScenes();
                    page.accountCharger(60, false);
                });
                if (!closeImmediately) until([&] { return !page.writer_.busy(); });
            }
            QFile file(BatteryPage::file());
            CHECK(file.open(QIODevice::ReadOnly));
            const auto data = QJsonDocument::fromJson(file.readAll()).object();
            CHECK(!data.contains("scenes"));
            CHECK(data["capacity"].toArray().size() == 1);
            const auto today = QDate::currentDate().toString(Qt::ISODate);
            CHECK(data["ac_days"].toObject()[today].toObject()["ac"].toInt() == (closeImmediately ? 120 : 60));
        }
    }

    static void run(bool retry) {
        QTemporaryDir root;
        CHECK(root.isValid());
        CHECK(qputenv("XDG_STATE_HOME", root.path().toUtf8()));
        CHECK(qputenv("CENTURION_PGO_TRAIN", "1"));
        const QString dir = root.filePath("centurion");
        const QString path = BatteryPage::file();
        if (retry) {
            BatteryPage page;
            QFile blocker(dir);
            CHECK(blocker.open(QIODevice::WriteOnly));
            blocker.close();
            page.data_["marker"] = 42;
            page.save();
            until([&] { return !page.writer_.busy(); });
            CHECK(page.dirty_ > 0 && !page.historyWarning_->isHidden());
            CHECK(blocker.remove());
            sysinfo::testPower = root.path();
            page.tick();
            until([&] { return !page.historyPending_; });
            until([&] { return !page.writer_.busy(); });
            CHECK(page.dirty_ == 0 && page.historyWarning_->isHidden());
            QFile saved(path);
            CHECK(saved.open(QIODevice::ReadOnly));
            CHECK(QJsonDocument::fromJson(saved.readAll()).object()["marker"].toInt() == 42);
            return;
        }
        CHECK(QDir().mkdir(dir));
        for (const QByteArray &bytes : {QByteArray("{\"capacity\":["), QByteArray("[]"),
                                       QByteArray("{\"capacity\":{}}"), QByteArray("{\"scenes\":[]}"),
                                       QByteArray(1 << 20, ' ') + "{}"}) {
            QFile history(path);
            CHECK(history.open(QIODevice::WriteOnly));
            CHECK(history.write(bytes) == bytes.size());
            history.close();
            {
                BatteryPage page;
                CHECK(!page.historyWarning_->isHidden());
                page.data_["marker"] = 42;
                page.save();
            }
            CHECK(history.open(QIODevice::ReadOnly));
            CHECK(history.readAll() == bytes);
        }

        QFile history(path);
        CHECK(history.open(QIODevice::WriteOnly));
        const QByteArray original = R"({"capacity":[],"other":42})";
        CHECK(history.write(original) == original.size());
        history.close();
        {
            BatteryPage page;
            CHECK(page.historyWarning_->isHidden());
            page.data_["oversize"] = QString(1 << 20, 'x');
            page.save();
            until([&] { return !page.writer_.busy(); });
            CHECK(page.dirty_ > 0);
            CHECK(history.open(QIODevice::ReadOnly));
            CHECK(history.readAll() == original);
            history.close();
            page.data_.remove("oversize");
            page.data_["retry"] = true;
        }
        CHECK(history.open(QIODevice::ReadOnly));
        const auto saved = QJsonDocument::fromJson(history.readAll()).object();
        CHECK(saved["retry"].toBool() && saved["other"].toInt() == 42);
    }
};

// Two CPU readers contend on the k10temp name lock while another chip's
// name read is stalled. The loser must use k10temp once that lock frees,
// not wait behind the stalled chip.
static void testHwmonContended() {
    QTemporaryDir root;
    CHECK(root.isValid());
    sysinfo::testHwmon = root.path();
    auto put = [&](const QString &name, const QByteArray &bytes) {
        QFile f(root.filePath(name));
        CHECK(QDir().mkpath(QFileInfo(f).absolutePath()));
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    };
    put("hwmon0/power1_input", "2000000");
    put("hwmon0/temp1_input", "18000");
    put("hwmon1/temp1_input", "43000");
    const auto stalled = QFile::encodeName(root.filePath("hwmon0/name"));
    const auto cpu = QFile::encodeName(root.filePath("hwmon1/name"));
    CHECK(::mkfifo(stalled.constData(), 0600) == 0 && ::mkfifo(cpu.constData(), 0600) == 0);
    auto openWriter = [](const QByteArray &pipe) {
        int fd = -1;
        until([&] { fd = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK | O_CLOEXEC); return fd >= 0; });
        return fd;
    };
    auto rail = std::async(std::launch::async, sysinfo::power);
    const int railWriter = openWriter(stalled);  // rail now holds hwmon0's name lock
    auto direct = std::async(std::launch::async, sysinfo::cpuTempC);
    const int cpuWriter = openWriter(cpu);  // direct now holds hwmon1's name lock
    auto live = std::async(std::launch::async, sysinfo::cpuTemp);
    CHECK(live.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
    CHECK(::write(cpuWriter, "k10temp", 7) == 7);
    ::close(cpuWriter);
    const auto d = direct.wait_for(std::chrono::seconds(1));
    const auto l = live.wait_for(std::chrono::seconds(1));
    CHECK(::write(railWriter, "rail", 4) == 4);
    ::close(railWriter);
    rail.get();
    CHECK(direct.get() == 43 && live.get().value_or("").contains("43"));
    CHECK(d == std::future_status::ready && l == std::future_status::ready);
}

static void testHwmonParallel(bool metadata) {
    QTemporaryDir root, retired;
    CHECK(root.isValid() && retired.isValid());
    sysinfo::testHwmon = root.path();
    auto put = [&](const QString &name, const QByteArray &bytes) {
        QFile f(root.filePath(name));
        CHECK(QDir().mkpath(QFileInfo(f).absolutePath()));
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    };
    put("hwmon0/power1_input", "2000000");
    put("hwmon0/temp1_input", "18000");
    put("hwmon1/name", "k10temp");
    put("hwmon1/temp1_input", "43000");
    put("hwmon2/name", "fixture");
    put("hwmon2/fan1_input", "800");
    if (metadata) {
        put("hwmon0/name", "rail");
        CHECK(sysinfo::cpuTempC() == 43);
        QSemaphore entered, resume;
        std::atomic<bool> first{true};
        sysinfo::testChipCheck = [&] {
            if (!first.exchange(false)) return;
            entered.release();
            CHECK(resume.tryAcquire(1, 4000));
        };
        auto delayed = std::async(std::launch::async, sysinfo::cpuTempC);
        CHECK(entered.tryAcquire(1, 2000));
        CHECK(QDir().rename(root.filePath("hwmon1"), retired.filePath("old")));
        put("hwmon1/name", "k10temp");
        put("hwmon1/temp1_input", "56000");
        auto fans = std::async(std::launch::async, sysinfo::fans);
        const auto ready = fans.wait_for(std::chrono::seconds(1));
        resume.release();
        CHECK(fans.get().value_or("").contains("800"));
        CHECK(delayed.get() == 56);
        sysinfo::testChipCheck = {};
        CHECK(ready == std::future_status::ready);
        return;
    }
    // A rail with a temperature input is a possible CPU chip until its
    // name arrives. A separate CPU should still be usable meanwhile.
    const auto pipe = QFile::encodeName(root.filePath("hwmon0/name"));
    CHECK(::mkfifo(pipe.constData(), 0600) == 0);
    auto rail = std::async(std::launch::async, sysinfo::power);
    int writer = -1;
    until([&] {
        writer = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        return writer >= 0;
    });
    auto direct = std::async(std::launch::async, sysinfo::cpuTempC);
    auto live = std::async(std::launch::async, sysinfo::cpuTemp);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    const auto d = direct.wait_until(deadline), l = live.wait_until(deadline);
    CHECK(QDir().rename(root.filePath("hwmon0"), retired.filePath("old")));
    put("hwmon0/name", "amdgpu");
    put("hwmon0/device/class", "0x030000");
    // Unknown GPU runtime state. No writer, so any sensor access hangs.
    CHECK(::mkfifo(QFile::encodeName(root.filePath("hwmon0/power1_input")).constData(), 0600) == 0);
    CHECK(::write(writer, "rail", 4) == 4);
    ::close(writer);
    CHECK(!rail.get());
    CHECK(direct.get() == 43 && live.get().value_or("").contains("43"));
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(!sysinfo::power());
    CHECK(d == std::future_status::ready && l == std::future_status::ready);

    // When the busy chip is the only CPU, join its lookup instead of
    // reporting a missing temperature or opening the pipe a second time.
    CHECK(QDir().rename(root.filePath("hwmon0"), retired.filePath("gpu")));
    CHECK(QDir().rename(root.filePath("hwmon1"), retired.filePath("cpu")));
    put("hwmon0/power1_input", "2000000");
    put("hwmon0/temp1_input", "0");
    CHECK(::mkfifo(pipe.constData(), 0600) == 0);
    sysinfo::testClock += telemetry::Tick(1500);
    rail = std::async(std::launch::async, sysinfo::power);
    until([&] {
        writer = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        return writer >= 0;
    });
    direct = std::async(std::launch::async, sysinfo::cpuTempC);
    const auto waiting = direct.wait_for(std::chrono::milliseconds(50));
    CHECK(::write(writer, "k10temp", 7) == 7);
    ::close(writer);
    CHECK(rail.get().value_or("").contains("k10temp"));
    CHECK(waiting == std::future_status::timeout && direct.get() == 0.);
}

static void testHwmonNames() {
    QTemporaryDir root;
    CHECK(root.isValid());
    sysinfo::testHwmon = root.path();
    auto put = [&](QString path, QByteArray bytes) {
        QFile f(root.filePath(path));
        CHECK(QDir().mkpath(QFileInfo(f).absolutePath()));
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    };
    put("hwmon0/power1_input", "2000000");
    put("hwmon1/name", "k10temp");
    put("hwmon1/temp1_input", "43000");
    put("hwmon2/name", "fixture");
    put("hwmon2/fan1_input", "800");
    const auto pipe = QFile::encodeName(root.filePath("hwmon0/name"));
    CHECK(::mkfifo(pipe.constData(), 0600) == 0);
    auto rail = std::async(std::launch::async, sysinfo::power);
    int writer = -1;
    until([&] {
        writer = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        return writer >= 0;
    });
    auto cpu = std::async(std::launch::async, sysinfo::cpuTempC);
    auto display = std::async(std::launch::async, sysinfo::cpuTemp);
    auto fans = std::async(std::launch::async, sysinfo::fans);
    const auto untilTime = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    const bool directReady = cpu.wait_until(untilTime) == std::future_status::ready;
    const bool liveReady = display.wait_until(untilTime) == std::future_status::ready;
    const bool fansReady = fans.wait_until(untilTime) == std::future_status::ready;
    CHECK(::write(writer, "rail", 4) == 4);
    ::close(writer);
    CHECK(rail.get().value_or("").contains("rail 2"));
    CHECK(cpu.get() == 43 && display.get().value_or("").contains("43"));
    CHECK(fans.get().value_or("").contains("800"));
    CHECK(directReady && liveReady && fansReady);

    // Expire only the reading. A second name open would block.
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(sysinfo::power().value_or("").contains("rail 2"));
    QTemporaryDir retired;
    CHECK(retired.isValid() && QDir().rename(root.filePath("hwmon0"), retired.filePath("old")));
    put("hwmon0/power1_input", "3000000");
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(!sysinfo::power());
    put("hwmon0/name", "other");
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(sysinfo::power().value_or("").contains("other 3"));
}

static void testHwmonLocks() {
    QTemporaryDir root;
    CHECK(root.isValid());
    sysinfo::testHwmon = root.path();
    auto put = [&](const QString &name, QByteArray bytes) {
        QFile f(root.filePath(name));
        CHECK(QDir().mkpath(QFileInfo(f).absolutePath()));
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    };
    put("hwmon0/name", "nvme");
    put("hwmon0/temp1_input", "41000");
    put("hwmon1/name", "k10temp");
    put("hwmon1/temp1_input", "77000");
    put("hwmon1/temp1_label", "Tccd1");
    put("hwmon1/temp2_input", "0");
    put("hwmon1/temp2_label", "Tctl");
    put("hwmon2/name", "fixture");
    put("hwmon2/fan1_input", "1200");
    put("hwmon3/name", "amdgpu");
    put("hwmon3/device/class", "0x030000");
    put("hwmon3/device/power/runtime_status", "suspended");
    put("hwmon3/temp1_input", "55000");
    // No writers: opening any of these would stall until the test timeout.
    const auto gpuLabel = QFile::encodeName(root.filePath("hwmon3/temp1_label"));
    CHECK(::mkfifo(gpuLabel.constData(), 0600) == 0);
    CHECK(::mkfifo(QFile::encodeName(root.filePath("hwmon2/fan1_label")).constData(), 0600) == 0);

    const auto pipe = QFile::encodeName(root.filePath("hwmon0/temp1_label"));
    CHECK(::mkfifo(pipe.constData(), 0600) == 0);
    auto nvme = std::async(std::launch::async, sysinfo::storage);
    int writer = -1;
    until([&] {
        writer = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        return writer >= 0;
    });
    auto cpu = std::async(std::launch::async, sysinfo::cpuTempC);
    auto fans = std::async(std::launch::async, sysinfo::fans);
    auto display = std::async(std::launch::async, sysinfo::cpuTemp);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    const bool directReady = cpu.wait_until(deadline) == std::future_status::ready;
    const bool fansReady = fans.wait_until(deadline) == std::future_status::ready;
    const bool displayReady = display.wait_until(deadline) == std::future_status::ready;
    CHECK(::write(writer, "Composite", 9) == 9);
    ::close(writer);
    CHECK(nvme.get().value_or("").contains("41"));
    CHECK(cpu.get() == 0.);
    CHECK(fans.get().value_or("").contains("1200"));
    CHECK(display.get().value_or("").contains("CCD1 77"));
    CHECK(directReady && fansReady && displayReady);

    // No second writer: inventory must reuse the NVMe label. GPU label
    // access must be deferred until runtime PM allows it.
    const auto sensors = sysinfo::temperatureSensors();
    CHECK(sensors.size() == 4 && sensors.first().name == "Composite");
    CHECK(!sensors.last().celsius && sensors.last().name == "temp1");
    CHECK(QFile::remove(gpuLabel));
    put("hwmon3/temp1_label", "edge");
    put("hwmon3/device/power/runtime_status", "active");
    const auto awake = sysinfo::temperatureSensors();
    CHECK(awake.last().name == "edge" && awake.last().celsius == 55.);
}

static void testDiscoveryLocks() {
    QTemporaryDir root;
    CHECK(root.isValid());
    sysinfo::testPower = root.path();
    CHECK(QDir().mkdir(root.filePath("BAT0")));
    CHECK(QDir().mkdir(root.filePath("ucsi-source-psy-0")));
    const auto pipe = QFile::encodeName(root.filePath("BAT0/type"));
    CHECK(::mkfifo(pipe.constData(), 0600) == 0);
    // A reader blocked in the battery filter must not hold up USB-C
    // discovery, even though both look in the same power_supply directory.
    auto battery = std::async(std::launch::async, sysinfo::batteryPresent);
    int writer = -1;
    until([&] {
        writer = ::open(pipe.constData(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        return writer >= 0;
    });
    auto ports = std::async(std::launch::async, sysinfo::usbcInputs);
    const auto status = ports.wait_for(std::chrono::seconds(1));
    CHECK(::write(writer, "Battery", 7) == 7);
    ::close(writer);
    CHECK(battery.get());
    CHECK(ports.get() == "none");
    CHECK(status == std::future_status::ready);
}

static void setupWizardTest() {
    QTemporaryDir root;
    CHECK(root.isValid());
    for (const char *var : {"HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR"})
        CHECK(qputenv(var, root.path().toUtf8()));
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.path());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, root.path());
    qputenv("CENTURION_PGO_TRAIN", "1");
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent-centurion-wizard");
    sysinfo::testPower = root.path();
    testCharge = [] { return QString(); };
    theme::load();
    theme::apply(*qApp);
    auto write = [](const QString &path, const QByteArray &bytes) {
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    };
    const auto file = OptimizeTab::configFile();
    const auto config = QByteArray(R"({"game_preset":"Test","undervolt_cpu":true,"field_ab":true,"extra":43})");
    CHECK(QDir().mkpath(scenes::dir()));
    write(file, config);
    scenes::Scene scene;
    scene.name = "Travel";
    scene.platformProfile = "balanced";
    CHECK(scenes::save(scene));
    scenes::Auto initial;
    initial.paused = true;
    initial.rules.append({"game", "Travel", false});
    CHECK(scenes::saveAuto(initial));
    notifyprefs::save({{"heat","future"}, true, false});
    MainWindow win;
    CHECK(win.minimumSize() == QSize(900, 600));
    // Opening favorites is read-only, even with a disabled page and an old ID.
    QSettings favorites(QSettings::IniFormat, QSettings::UserScope, "centurion", "gui");
    const QString favoriteKey = QStringLiteral("ui/navigation_favorites_v1");
    const QStringList savedIds{"page/Health", "health/page:overview", "page/Obsolete"};
    favorites.setValue(favoriteKey, savedIds);
    favorites.sync();
    QTabWidget *tabs = nullptr;
    for (auto *candidate : win.findChildren<QTabWidget *>())
        if (candidate->indexOf(win.health()) >= 0) { tabs = candidate; break; }
    CHECK(tabs);
    const int healthIndex = tabs->indexOf(win.health());
    const auto checkFavorites = [&](bool healthEnabled) {
        tabs->setTabEnabled(healthIndex, healthEnabled);
        QTimer::singleShot(0, &win, [&] {
            auto *menu = win.findChild<QMenu *>("navigationFavoritesMenu");
            CHECK(menu);
            bool pageFound = false, obsoleteFound = false, healthFound = false;
            for (const auto *action : menu->actions()) {
                if (action->text().endsWith("page/Obsolete")) obsoleteFound = !action->isEnabled();
                if (action->text().endsWith("health/page:overview")) healthFound = !action->isEnabled();
                if (action->text().endsWith("page/Health") && !action->isEnabled()) pageFound = !healthEnabled;
                if (action->text() == tabs->tabText(healthIndex) && action->isEnabled()) pageFound = healthEnabled;
            }
            CHECK(pageFound && obsoleteFound && (healthEnabled || healthFound));
            menu->close();
        });
        Q_EMIT win.home()->navigationPreferencesRequested();
        favorites.sync();
        CHECK(favorites.value(favoriteKey).toStringList() == savedIds);
    };
    checkFavorites(false);
    checkFavorites(true);
    CHECK(!win.health()->openNavigationTarget("page:obsolete"));
    favorites.remove(favoriteKey);

    const auto schedule = win.health()->backup()->schedule();
    const auto open = [&] {
        auto *wizard = new FirstRunWizard(&win);
        wizard->setAttribute(Qt::WA_DeleteOnClose, false);
        wizard->show();
        CHECK(wizard->pageIds().size() == 7);
        return wizard;
    };
    auto *w = open();
    auto check = [&](const char *name) { auto *b = w->findChild<QCheckBox *>(name); CHECK(b); return b; };
    auto combo = [&](const char *name) { auto *c = w->findChild<QComboBox *>(name); CHECK(c); return c; };
    auto spin = [&](const char *name) { auto *s = w->findChild<QSpinBox *>(name); CHECK(s); return s; };
    auto next = [&] { const auto page = w->currentId(); w->next(); CHECK(w->currentId() == page + 1); };
    auto finish = [&] { w->button(QWizard::FinishButton)->click(); };
    auto summary = [&] { return w->findChild<QLabel *>("setupSummary")->text(); };
    next(); next();
    spin("setupBackupDays")->setValue(3);
    spin("setupKeep")->setValue(4);
    next();
    check("setupAuto")->setChecked(true);
    w->next();
    CHECK(w->currentId() == 3); // both targets empty
    combo("setupBattery")->setCurrentIndex(1);
    check("setupResume")->setChecked(true);
    next();
    combo("setupGameScene")->setCurrentIndex(1);
    check("setupDetect")->setChecked(true);
    next();
    CHECK(!check("setupAlert_heat")->isChecked());
    check("setupSmart")->setChecked(true);
    check("setupDefer")->setChecked(true);
    next();
    CHECK(summary().contains("Travel") && summary().contains("SMART"));
    w->back(); w->back();
    CHECK(combo("setupGameScene")->currentData() == "Travel");
    next(); next();
    w->reject();
    delete w;
    CHECK(!win.scenes()->autoConfig().enabled && !smart::automaticSamplingEnabled());
    CHECK(!notifyprefs::load().deferGame && win.health()->backup()->schedule().days == schedule.days);
    CHECK(OptimizeTab::gameLaunch().scene.isEmpty() && !win.launchers()->enabled());

    w = open();
    next(); next();
    spin("setupBackupDays")->setValue(3);
    spin("setupKeep")->setValue(4);
    spin("setupReminder")->setValue(0);
    next();
    check("setupAuto")->setChecked(true);
    combo("setupBattery")->setCurrentIndex(1);
    check("setupResume")->setChecked(true);
    next();
    combo("setupGameScene")->setCurrentIndex(1);
    check("setupDetect")->setChecked(true);
    next();
    check("setupSmart")->setChecked(true);
    check("setupDefer")->setChecked(true);
    check("setupAlert_network")->setChecked(false);
    next();
    CHECK(combo("setupDestination")->findData("page:cooling") >= 0);
    write(file, "{broken");
    finish();
    CHECK(w->isVisible() && !w->findChild<QLabel *>("setupError")->text().isEmpty());
    CHECK(!win.scenes()->autoConfig().enabled);
    QFile f(file);
    CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == "{broken");
    f.close();
    write(file, config);
    finish();
    CHECK(w->result() == QDialog::Accepted);
    delete w;
    const auto saved = scenes::loadAuto();
    CHECK(saved.enabled && saved.onResume && saved.onBattery == "Travel" && saved.onAc.isEmpty());
    CHECK(saved.paused && saved.rules == initial.rules);
    const auto result = win.health()->backup()->schedule();
    CHECK(result.days == 3 && result.keep == 4 && result.reminder == 0);
    const auto prefs = notifyprefs::load();
    CHECK(prefs.deferGame && prefs.criticalOnly && prefs.off.contains("network") && prefs.off.contains("future"));
    CHECK(win.launchers()->enabled() && smart::automaticSamplingEnabled());
    CHECK(f.open(QIODevice::ReadOnly));
    const auto json = QJsonDocument::fromJson(f.readAll()).object();
    CHECK(json["game_scene"] == "Travel" && json["extra"] == 43 && json["undervolt_cpu"] == true && json["field_ab"] == true);

    w = open();
    next(); next(); next();
    CHECK(combo("setupBattery")->currentData() == "Travel" && check("setupResume")->isChecked());
    next(); next(); next();
    CHECK(summary() == FirstRunWizard::tr("No pending changes."));
    finish();
    CHECK(w->result() == QDialog::Accepted);
    delete w;
    scene.name = "Default";
    scene.shortcut = "Ctrl+Alt+F9";
    CHECK(scenes::save(scene));
    w = open();
    next(); next(); next();
    CHECK(!w->findChild<QPushButton *>("setupCapture")->isEnabled());
    CHECK(w->findChild<QKeySequenceEdit *>()->keySequence() == QKeySequence("Ctrl+Alt+F9"));
    check("setupAuto")->setChecked(false);
    next(); next(); next();
    finish();
    CHECK(w->result() == QDialog::Accepted);
    delete w;
    const auto disabled = scenes::loadAuto();
    CHECK(!disabled.enabled && disabled.paused && disabled.rules == initial.rules);
    CHECK(disabled.onBattery == "Travel" && disabled.onResume);
    CHECK(scenes::load("Default")->shortcut == "Ctrl+Alt+F9");
    QThreadPool::globalInstance()->waitForDone();
}

// Back and forward beside the key that applies: through what was open on the page and to the page before it. A waiting change stays.
static void optimizeHistoryTest() {
    QTemporaryDir root;
    CHECK(root.isValid());
    for (const char *var : {"HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR"})
        CHECK(qputenv(var, root.path().toUtf8()));
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.path());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, root.path());
    qputenv("CENTURION_PGO_TRAIN", "1");
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent-centurion-history");
    sysinfo::testPower = root.path();
    testCharge = [] { return QString(); };
    testFirmware = [] { return QHash<QString, int>(); };
    testHistoryReader = [] { return std::optional<QJsonObject>{}; };
    testOverviewGpu = [] { return false; };
    testOverviewHelper = [](const QJsonObject &, const userhelper::Callback &) {};
    theme::load();
    theme::apply(*qApp);
    QFile f(root.filePath(QStringLiteral("describe.json")));
    CHECK(f.open(QIODevice::WriteOnly));
    f.write(R"({"ok":true,"state":{},"boot":{},"tunables":[
        {"key":"cpu.governor","group":"CPU","home":"","label":"Governor","kind":"choice","available":true,"current":"powersave",
         "options":[{"value":"powersave","label":"powersave"},{"value":"performance","label":"performance"}]},
        {"key":"vm.swappiness","group":"Memory","home":"","label":"Swappiness","kind":"int","available":true,"current":"60","min":0,"max":200}]})");
    f.close();
    qputenv("CENTURION_TUNE_FAKE", f.fileName().toLocal8Bit());
    CHECK(QDir().mkpath(OptimizeTab::presetsDir()));
    for (const char *name : {"Mine", "Other"}) {
        QFile preset(OptimizeTab::presetsDir() + QStringLiteral("/%1.json").arg(QLatin1String(name)));
        CHECK(preset.open(QIODevice::WriteOnly));
        preset.write(R"({"values":{"vm.swappiness":35}})");
    }
    MainWindow win;
    win.resize(1700, 900);
    win.show();
    OptimizeTab *tab = win.optimize();
    QTabWidget *tabs = nullptr;
    for (auto *candidate : win.findChildren<QTabWidget *>()) if (candidate->indexOf(tab) >= 0) tabs = candidate;
    CHECK(tabs);
    const auto settle = [] { for (int i = 0; i < 8; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 20); };
    const auto arrow = [&](const char *says) {
        QPushButton *found = nullptr;
        for (auto *b : tab->findChildren<QPushButton *>()) if (b->toolTip().startsWith(QLatin1String(says))) { CHECK(!found); found = b; }
        CHECK(found);
        return found;
    };
    settle();
    tabs->setCurrentIndex(0);
    settle();
    auto *back = arrow("Back to the page"), *forward = arrow("Forward again");
    tabs->setCurrentWidget(tab);
    QElapsedTimer waited;
    waited.start();
    while (tab->place().isEmpty() && waited.elapsed() < 3000) settle();
    settle();
    const QJsonObject cpu = tab->place();
    CHECK(!cpu.isEmpty() && back->isVisible() && forward->isVisible() && back->isEnabled() && !forward->isEnabled());
    const auto go = [&](QPushButton *key) { CHECK(key->isEnabled()); key->click(); settle(); };
    // At both sides of the key that applies.
    QPushButton *apply = nullptr;
    for (auto *b : tab->findChildren<QPushButton *>(QStringLiteral("btnAccent")))
        if (b->isVisible() && b->parentWidget() == back->parentWidget()) apply = b;
    CHECK(apply);
    const auto x = [&](QWidget *w) { return w->mapTo(tab, QPoint()).x(); };
    CHECK(x(back) + back->width() <= x(apply) && x(apply) + apply->width() <= x(forward));
    CHECK(std::abs(x(apply) + apply->width() / 2 - tab->width() / 2) <= 2);  // the key itself stays on the axis
    const auto page = tab->findChild<optimizestudio::Page *>();
    CHECK(page);
    const auto press = [tab](const char *name) {
        for (auto *key : tab->findChildren<QPushButton *>(QStringLiteral("groupKey"))) if (key->isVisible() && key->text() == QLatin1String(name)) { key->click(); return; }
        CHECK(!"no such key");
    };
    QTabBar *views = nullptr;
    for (auto *bar : tab->findChildren<QTabBar *>()) if (bar->isVisible() && bar->count() == 4 && bar->tabText(0) == QStringLiteral("Settings")) views = bar;
    CHECK(views);
    page->stage(QStringLiteral("cpu.governor"), QStringLiteral("performance"));
    settle();
    const QList<std::function<void()>> steps{[=] { press("Memory"); }, [=] { press("Boot Options"); }, [=] { views->setCurrentIndex(1); }, [=] { press("Calibration"); },
             [=] { views->setCurrentIndex(2); press("Mine"); }, [=] { press("Other"); }, [=] { views->setCurrentIndex(3); }, [=] { press("Autotune"); },
                                                [=] { page->reveal(QStringLiteral("vm.swappiness")); }};
    const auto waiting = [&] {
        for (auto *b : tab->findChildren<QPushButton *>()) if (b->isVisible() && b->text().startsWith(QStringLiteral("Apply 1 "))) return true;
        return false;
    };
    CHECK(waiting());
    QList<QJsonObject> been{cpu};
    for (const auto &step : steps) {
        step();
        settle();
        CHECK(tab->place() != been.constLast() && !forward->isEnabled());
        been << tab->place();
    }
    CHECK(been.size() >= 4);
    for (qsizetype i = been.size() - 2; i >= 0; --i) { go(back); CHECK(tab->place() == been.at(i) && forward->isEnabled()); }
    CHECK(waiting());  // neither lost nor written
    go(back);
    CHECK(tabs->currentIndex() == 0);
    for (auto *key : win.findChildren<QShortcut *>(Qt::FindDirectChildrenOnly)) if (key->key() == QKeySequence(QStringLiteral("Alt+Right"))) Q_EMIT key->activated();
    settle();
    CHECK(tabs->currentWidget() == tab && tab->place() == cpu);
    for (qsizetype i = 1; i < been.size(); ++i) { go(forward); CHECK(tab->place() == been.at(i)); }
    CHECK(!forward->isEnabled());
    // Another way from the middle: what was ahead is gone.
    go(back);
    go(back);
    CHECK(forward->isEnabled());
    steps.last()();
    settle();
    CHECK(!forward->isEnabled() && back->isEnabled());
    // One jump to a setting from another page is one step.
    tabs->setCurrentIndex(0);
    settle();
    tabs->setCurrentWidget(tab);
    tab->navigateSetting(QStringLiteral("cpu.governor"));
    settle();
    CHECK(tab->place() != been.at(1));
    go(back);
    CHECK(tabs->currentIndex() == 0);
    if (const QString shot = qEnvironmentVariable("CENTURION_HISTORY_SHOT"); !shot.isEmpty()) {
        tabs->setCurrentWidget(tab);
        settle();
        CHECK(win.grab().save(shot));
    }
    QThreadPool::globalInstance()->waitForDone();
}

// What was not written stands in the panel at the right, one press away from its setting; a risky value is asked for there
// before it is tried, and what the helper will do with a waiting value is said before Apply.
static void optimizeRiskTest(QFile &f) {
    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(R"j({"ok":true,"state":{},"boot":{},"tunables":[
        {"key":"vm.swappiness","group":"Memory","home":"","label":"Swappiness","kind":"int","available":true,"current":"60","min":0,"max":200,"risk":0},
        {"key":"vm.max_map_count","group":"Memory","home":"","label":"Max map count","kind":"int","available":true,"current":"50","min":0,"max":100,"risk":1,"limits":{"min":10,"max":90,"by":"kernel"}},
        {"key":"cpu.boost","group":"CPU","home":"","label":"Boost","kind":"bool","available":true,"current":"1","risk":2,"risk_why":"heat"},
        {"key":"cpu.governor","group":"CPU","home":"","label":"Governor","kind":"choice","available":true,"current":"powersave","risk":3,"risk_why":"data",
         "options":[{"value":"powersave","label":"powersave"},{"value":"performance","label":"performance"}]},
        {"key":"net.somaxconn","group":"Network","home":"network","label":"somaxconn","kind":"int","available":true,"current":"4096","min":1,"max":65535,"risk":0}]})j");
    f.close();
    OptimizeTab tab;
    tab.resize(1700, 1000);
    tab.show();
    const auto settle = [] { for (int i = 0; i < 8; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); } };
    settle();
    auto *page = tab.findChild<optimizestudio::Page *>();
    CHECK(page);
    const auto button = [&](const char *name) {
        QPushButton *found = nullptr;
        for (auto *b : tab.findChildren<QPushButton *>()) if (b->isVisible() && b->text() == QString::fromUtf8(name)) found = b;
        return found;
    };
    const auto label = [&](const char *part) {
        QLabel *found = nullptr;
        for (auto *l : tab.findChildren<QLabel *>()) if (l->isVisible() && l->text().contains(QString::fromUtf8(part))) found = l;
        return found;
    };
    const auto press = [&](QLabel *l) { CHECK(l); Q_EMIT l->linkActivated(QStringLiteral("issues")); settle(); };
    const auto open = [&] {
        for (auto *row : tab.findChildren<knobs::Row *>()) if (row->isVisible() && row->face().chosen) return row->face().title;
        return QString();
    };
    const auto frame = [&] {
        QStringList at;
        for (auto *panel : tab.findChildren<QFrame *>(QStringLiteral("tunePanel")))
            if (panel->isVisible()) at << QStringLiteral("%1,%2 %3x%4").arg(panel->mapTo(&tab, QPoint()).x()).arg(panel->mapTo(&tab, QPoint()).y()).arg(panel->width()).arg(panel->height());
        return at;
    };
    const QStringList first = frame();
    QStringList asked;
    QObject::connect(&tab, &OptimizeTab::settingRequested, &tab, [&](const QString &key) { asked << key; });

    // The limit of the kernel is the limit of the field.
    CHECK(page->reveal(QStringLiteral("vm.max_map_count")));
    settle();
    CHECK(label("10 – 90") && label("The limit comes from the kernel."));

    // The result of an operation: one press to the list, one from the list to the setting.
    const QJsonObject reply{{"ok", true}, {"applied", true}, {"partial", true}, {"results", QJsonArray{
        QJsonObject{{"key", "vm.swappiness"}, {"ok", false}, {"code", "out_of_range"}, {"tried", 250}, {"limit", QJsonObject{{"min", 0}, {"max", 200}}}, {"by", "kernel"}},
        QJsonObject{{"key", "net.somaxconn"}, {"ok", false}, {"code", "busy"}, {"tried", 9}},
        QJsonObject{{"key", "vm.max_map_count"}, {"ok", true}, {"code", "rounded"}, {"tried", 41}, {"now", 40}}}}};
    const auto results = [&] {
        page->keepResults({{"op", "apply"}, {"values", QJsonObject{{"vm.swappiness", 250}}}}, reply);
        page->say(QStringLiteral("said"), nullptr, 0);
        page->pointToResults(QStringLiteral("apply"), true);
        settle();
        press(label("Show why"));
    };
    results();
    CHECK(frame() == first);  // the panel stays where it is
    CHECK(label("Allowed here: 0 to 200. The limit comes from the kernel.") && label("Applied. The kernel rounds it to 40.") && label("The device was busy"));
    press(label("Swap tendency"));
    CHECK(open() == QStringLiteral("Swap tendency") && !label("The device was busy") && asked.isEmpty());
    // The nearest valid value waits in the editor. Nothing is written.
    results();
    press(label("Use the nearest valid value: 200"));
    CHECK(open() == QStringLiteral("Swap tendency") && button("Apply 1 change(s)") && !tab.busy());
    // One that belongs to System tools is asked for there.
    results();
    press(label("Try again"));
    CHECK(asked == QStringList{QStringLiteral("net.somaxconn")});

    // What the helper says of a waiting value before it is written.
    CHECK(page->reveal(QStringLiteral("vm.swappiness")));
    page->showChecked({{"ok", true}, {"results", QJsonArray{QJsonObject{{"key", "vm.swappiness"}, {"ok", true}, {"code", "rounded"}, {"tried", 200}, {"now", 192}}}}});
    settle();
    CHECK(label("It will be applied as 192, because the kernel rounds it."));
    page->showChecked({});
    settle();
    CHECK(!label("It will be applied as 192, because the kernel rounds it."));
    button("Discard")->click();
    settle();

    // Risky ones: the panel names each and what can happen; the one that can cost data needs its own tick.
    page->stage(QStringLiteral("vm.max_map_count"), QStringLiteral("60"));
    page->stage(QStringLiteral("cpu.governor"), QStringLiteral("performance"));
    settle();
    button("Apply 2 change(s)")->click();
    settle();
    auto *go = tab.findChild<QPushButton *>(QStringLiteral("tryRisky"));
    CHECK(frame() == first && go && go->isVisible() && label("Can cost data") && label("written first and stay") && !button("Apply 2 change(s)")->isEnabled() && !tab.busy());
    QCheckBox *tick = nullptr;
    for (auto *box : tab.findChildren<QCheckBox *>()) if (box->property("setting") == QStringLiteral("cpu.governor")) tick = box;
    CHECK(tick && tick->isVisible() && !tick->isChecked());
    button("Cancel")->click();
    settle();
    CHECK(!label("Can cost data") && button("Apply 2 change(s)")->isEnabled());
    // Only the critical one waits: without its tick there is nothing to try.
    page->stage(QStringLiteral("vm.max_map_count"), QStringLiteral("50"));
    settle();
    button("Apply 1 change(s)")->click();
    settle();
    go = tab.findChild<QPushButton *>(QStringLiteral("tryRisky"));
    for (auto *box : tab.findChildren<QCheckBox *>()) if (box->property("setting") == QStringLiteral("cpu.governor")) tick = box;
    CHECK(go && !go->isEnabled());
    tick->setChecked(true);
    CHECK(go->isEnabled());
    // Another value waits now: what was asked about is gone.
    page->stage(QStringLiteral("cpu.boost"), QStringLiteral("0"));
    settle();
    CHECK(!label("Can cost data") && !tab.busy());
    for (auto *b : tab.findChildren<QPushButton *>()) if (b->isVisible() && b->text() == QStringLiteral("Discard") && b->isEnabled()) { b->click(); break; }
    settle();

    // From elsewhere: the page comes up and asks.
    int raised = 0;
    QObject::connect(&tab, &OptimizeTab::attentionRequested, &tab, [&] { ++raised; });
    page->askToTry({{QStringLiteral("cpu.boost"), QStringLiteral("0")}}, {});
    settle();
    CHECK(raised == 0 && label("limit") && tab.findChild<QPushButton *>(QStringLiteral("tryRisky"))->isEnabled());
    button("Cancel")->click();
    tab.hide();
    page->askToTry({{QStringLiteral("cpu.boost"), QStringLiteral("0")}}, {});
    CHECK(raised == 1);
    settle();
    QList<QWidget *> owned;
    for (const char *home : {"network", "storage", "kernel"}) owned << tab.homePage(QString::fromLatin1(home));
    qDeleteAll(owned);
}

// Optimize builds a page's row widgets when the page is first shown. A row on a page nobody opened
// has no widgets; the selector buttons and the setting search, which check or find rows on every
// page, build all pages first.
static void optimizeLazyTest() {
    QTemporaryDir root;
    CHECK(root.isValid());
    qputenv("XDG_CONFIG_HOME", root.path().toLocal8Bit());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.path());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, root.path());
    const QString describe = root.filePath(QStringLiteral("describe.json"));
    QFile f(describe);
    CHECK(f.open(QIODevice::WriteOnly));
    f.write(R"({"ok":true,"state":{},"boot":{},"tunables":[
        {"key":"cpu.governor","group":"CPU","home":"","label":"Governor","kind":"choice","available":true,"current":"powersave",
         "options":[{"value":"powersave","label":"powersave"},{"value":"performance","label":"performance"}]},
        {"key":"vm.swappiness","group":"Memory","home":"","label":"Swappiness","kind":"int","available":true,"current":"60","min":0,"max":200},
        {"key":"vm.max_map_count","group":"Memory","home":"","label":"Max map count","kind":"int","available":true,"current":"","min":0,"max":100},
        {"key":"net.somaxconn","group":"Network","home":"network","label":"somaxconn","kind":"int","available":true,"current":"4096","min":1,"max":65535}]})");
    f.close();
    qputenv("CENTURION_TUNE_FAKE", describe.toLocal8Bit());
    // The panel at the right says what the presets set.
    theme::load();
    theme::apply(*qApp);
    const auto rows = [] {
        QStringList keys;
        for (QWidget *w : QApplication::allWidgets())
            if (auto *row = qobject_cast<knobs::Row *>(w); row && row->kind() == knobs::Columns::Tuning) keys << row->face().title;
        keys.sort();
        return keys;
    };
    CHECK(QDir().mkpath(OptimizeTab::presetsDir()));
    for (const auto &[name, value] : {std::pair{"Mine", "60"}, std::pair{"Other", "35"}, std::pair{"Third", "35"}}) {
        QFile preset(OptimizeTab::presetsDir() + QStringLiteral("/%1.json").arg(QLatin1String(name)));
        CHECK(preset.open(QIODevice::WriteOnly));
        preset.write(QByteArray(R"({"values":{"vm.swappiness":)") + value + "}}");
    }
    {
        OptimizeTab tab;
        CHECK(rows().isEmpty());  // nothing shown yet
        tab.resize(1700, 900);
        tab.show();
        QCoreApplication::processEvents();
        CHECK(rows() == QStringList{QStringLiteral("Frequency governor")});  // the current group: CPU
        auto *search = tab.findChild<QLineEdit *>(QStringLiteral("optimizeSettingSearch"));
        CHECK(search);
        search->setText(QStringLiteral("swappiness"));
        QElapsedTimer waited;
        waited.start();
        while (!rows().contains(QStringLiteral("Swap tendency")) && waited.elapsed() < 3000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        knobs::Row *found = nullptr;
        for (auto *row : tab.findChildren<knobs::Row *>()) if (row->isVisible()) { CHECK(!found); found = row; }
        CHECK(found && found->face().title == QStringLiteral("Swap tendency"));
        CHECK(!found->face().live.isEmpty());
        // The running value has a column of its own wherever there is room, also before anything is edited.
        for (const int width : {1000, 1200, 1700}) {
            const auto c = knobs::Columns::setting(width);
            CHECK(c.now() >= 90 && c.now() + c.editor == c.value && c.stock > 0);
            CHECK(width - 2 * knobs::PAD - c.stock - c.value - c.undo - c.effects >= 220);  // the name stays readable
        }
        CHECK(knobs::Columns::setting(800).now() == 0 && knobs::Columns::setting(1700, knobs::Columns::Launch).now() == 0);
        QWidget *editor = nullptr;
        for (auto *spin : found->findChildren<QAbstractSpinBox *>()) editor = spin;
        CHECK(editor);
        Q_EMIT found->picked(true);
        QCoreApplication::processEvents();
        QStringList said;
        for (auto *l : tab.findChildren<QLabel *>()) if (l->isVisible()) said << l->text();
        CHECK(said.contains(QStringLiteral("Value in the presets")) && said.contains(QStringLiteral("Other, Third")));
        CHECK(std::any_of(said.cbegin(), said.cend(), [](const QString &t) { return t.endsWith(QStringLiteral("Mine")); }));  // built-in presets come first
        CHECK(said.contains(QStringLiteral("0 – 200")));
        // The key names as many settings as Apply takes: none while nothing differs, then the changed one.
        const auto counted = [&] {
            for (auto *b : tab.findChildren<QPushButton *>()) if (b->isVisible() && b->text().startsWith(QStringLiteral("Apply 1 "))) return true;
            return false;
        };
        CHECK(!counted());
        auto *number = qobject_cast<Int64SpinBox *>(editor);
        CHECK(number);
        number->setValue(35);
        QCoreApplication::processEvents();
        CHECK(counted());
        number->setValue(60);
        QCoreApplication::processEvents();
        CHECK(!counted());
        // The panel is filled again in one step: it stays where it was scrolled to, and every line has its place at once.
        tab.resize(1700, 520);
        for (int i = 0; i < 5; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QScrollArea *side = nullptr;
        for (auto *area : tab.findChildren<QScrollArea *>())
            for (auto *l : area->findChildren<QLabel *>()) if (l->isVisible() && l->text() == QStringLiteral("Value in the presets")) side = area;
        CHECK(side && side->verticalScrollBar()->maximum() > 100);
        side->verticalScrollBar()->setValue(100);
        for (const int value : {35, 60}) {
            number->setValue(value);
            QCoreApplication::processEvents();
            CHECK(side->verticalScrollBar()->value() == 100 && side->updatesEnabled());
            int lines = 0, lowest = 0;
            for (auto *l : side->widget()->findChildren<QLabel *>(Qt::FindDirectChildrenOnly)) if (l->isVisible()) { ++lines; lowest = std::max(lowest, l->geometry().bottom()); }
            CHECK(lines > 5 && lowest > side->viewport()->height());
        }
        tab.resize(1700, 900);
        QCoreApplication::processEvents();
        // Back to stock with the key of the row: the key goes, and the focus stays in this row.
        number->setValue(35);
        QCoreApplication::processEvents();
        auto *undo = found->findChild<QPushButton *>(QStringLiteral("knobUndo"));
        CHECK(undo && undo->isVisible());
        undo->setFocus();
        undo->click();
        QCoreApplication::processEvents();
        CHECK(number->value() == 60 && undo->isHidden() && found->isAncestorOf(tab.window()->focusWidget()));
        // A list: rows come and go above, a cleared one is filled again, and the picture stays; another subject starts at the top.
        {
            knobs::List list;
            list.resize(400, 200);
            QList<QWidget *> all;
            const auto fill = [&] { all.clear(); for (int i = 0; i < 20; ++i) { auto *b = new QWidget(list.host()); b->setFocusPolicy(Qt::StrongFocus); b->setFixedHeight(40); b->hide(); all << b; } };
            fill();
            list.setSubject(QStringLiteral("a"));
            list.arrange(all);
            list.show();
            QCoreApplication::processEvents();
            list.verticalScrollBar()->setValue(410);
            all.at(12)->setFocus();
            auto fewer = all;
            fewer.removeAt(12);
            fewer.removeAt(2);
            list.arrange(fewer);
            QCoreApplication::processEvents();
            CHECK(list.verticalScrollBar()->value() == 370);  // one row less above
            list.arrange(all);
            CHECK(list.verticalScrollBar()->value() == 410);
            list.clear();
            fill();
            list.arrange(all);
            QCoreApplication::processEvents();
            CHECK(list.verticalScrollBar()->value() == 410);
            list.setSubject(QStringLiteral("b"));
            list.arrange(all.mid(1));
            CHECK(list.verticalScrollBar()->value() == 0);
        }
        // One frame: the three panels and the names of the columns stand at one place in every view and on every page of it.
        search->clear();
        const auto settle = [] { for (int i = 0; i < 5; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 20); };
        const auto frame = [&tab] {
            QStringList at;
            for (auto *panel : tab.findChildren<QFrame *>(QStringLiteral("tunePanel")))
                if (panel->isVisible()) at << QStringLiteral("%1,%2 %3x%4").arg(panel->mapTo(&tab, QPoint()).x()).arg(panel->mapTo(&tab, QPoint()).y()).arg(panel->width()).arg(panel->height());
            auto *field = tab.findChild<QLineEdit *>(QStringLiteral("optimizeSettingSearch"));
            return at << QString::number(field->mapTo(&tab, QPoint()).y()) << QString::number(field->width());
        };
        QTabBar *views = nullptr;
        for (auto *bar : tab.findChildren<QTabBar *>()) if (bar->isVisible() && bar->count() == 4 && bar->tabText(0) == QStringLiteral("Settings")) views = bar;
        CHECK(views);
        settle();
        const QStringList first = frame();
        CHECK(first.size() == 5);  // three panels, then the row over them
        int namesAt = -1;
        const auto same = [&](const QString &where) {
            settle();
            if (frame() != first) std::fprintf(stderr, "%s: %s, not %s\n", qPrintable(where), qPrintable(frame().join(QStringLiteral(" | "))), qPrintable(first.join(QStringLiteral(" | "))));
            CHECK(frame() == first);
            for (auto *w : tab.findChildren<QWidget *>())
                if (dynamic_cast<knobs::Heads *>(w) && w->isVisible()) {
                    const int y = w->mapTo(&tab, QPoint()).y();
                    if (namesAt < 0) namesAt = y;
                    CHECK(y == namesAt);
                }
        };
        const auto open = [&](const char *name) {
            for (auto *key : tab.findChildren<QPushButton *>(QStringLiteral("groupKey")))
                if (key->isVisible() && key->text() == QLatin1String(name)) { key->click(); same(QString::fromLatin1(name)); return; }
            CHECK(!"no such key");
        };
        same(QStringLiteral("Settings"));
        open("Game Launch");
        // Its drop-downs are as wide as their column, whatever choices they hold.
        QSet<int> widths;
        for (auto *row : tab.findChildren<knobs::Row *>()) if (row->isVisible() && row->kind() == knobs::Columns::Launch) for (auto *box : row->findChildren<QComboBox *>()) widths << box->width();
        CHECK(widths.size() == 1);
        open("Boot Options");
        open("CPU");
        for (int i = 1; i < views->count(); ++i) {
            views->setCurrentIndex(i);
            same(views->tabText(i));
            if (i == 1) { open("Game measurements"); open("Calibration"); open("Gaming"); }
        }
        QList<QWidget *> owned;  // all of them first: a new page reads the boot line of the others
        for (const char *home : {"network", "storage", "kernel"}) owned << tab.homePage(QString::fromLatin1(home));
        qDeleteAll(owned);
    }
    // What the first design of the page had left out: each is reachable where its subject stands.
    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(R"({"ok":true,"state":{"active":true,"keys":["vm.swappiness"]},"boot":{"preset":"Gone","values":{"vm.swappiness":35}},
        "conflicts":[{"kind":"swap","message":"Disk swap first"},{"kind":"power","message":"EPP mismatch"}],"tunables":[
        {"key":"vm.swappiness","group":"Memory","home":"","label":"Swappiness","kind":"int","available":true,"current":"35","min":0,"max":200},
        {"key":"vm.max_map_count","group":"Memory","home":"","label":"Max map count","kind":"int","available":false,"current":"","min":0,"max":100}]})");
    f.close();
    {
        OptimizeTab tab;
        tab.resize(1700, 900);
        tab.show();
        const auto settle = [] { for (int i = 0; i < 8; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); } };
        settle();
        auto *page = tab.findChild<optimizestudio::Page *>();
        CHECK(page);
        const auto button = [&](const char *name) {
            QPushButton *found = nullptr;
            for (auto *b : tab.findChildren<QPushButton *>()) if (b->isVisible() && b->text() == QString::fromUtf8(name)) found = b;
            return found;
        };
        const auto level = [&](int i) {  // Essential, Changed, All
            QComboBox *levels = nullptr;
            for (auto *box : tab.findChildren<QComboBox *>()) if (box->isVisible() && box->count() == 3 && box->itemText(2) == QLatin1String("All")) levels = box;
            CHECK(levels);
            levels->setCurrentIndex(i);
            Q_EMIT levels->activated(i);
        };
        const auto label = [&](const char *part) {
            QLabel *found = nullptr;
            for (auto *l : tab.findChildren<QLabel *>()) if (l->isVisible() && l->text().contains(QString::fromUtf8(part))) found = l;
            return found;
        };
        const auto press = [&](QLabel *l) { CHECK(l); Q_EMIT l->linkActivated(QStringLiteral("x")); settle(); };
        auto *conflicts = label("conflicts");
        CHECK(conflicts);
        Q_EMIT conflicts->linkActivated(QStringLiteral("conflicts"));
        settle();
        auto *issues = page->findChild<QDialog *>("optimizationIssues");
        CHECK(issues && issues->isVisible());
        auto *body = issues->findChild<QPlainTextEdit *>();
        CHECK(body && body->toPlainText().contains("Disk swap first") && body->toPlainText().contains("EPP mismatch"));
        issues->close();
        settle();
        // The values can be read again without knowing the F5 key.
        CHECK(label("Read the values again"));
        // Settings this computer does not have are counted, and shown when they are asked for.
        level(2);
        settle();
        CHECK(!label("Not on this kernel or hardware"));
        press(label("Show them"));
        CHECK(label("Not on this kernel or hardware"));
        press(label("Hide them"));
        CHECK(!label("Not on this kernel or hardware"));
        // What another program changed can be accepted.
        page->setDrift({QStringLiteral("vm.swappiness")}, {});
        level(1);
        settle();
        CHECK(label("Changed by another program afterwards"));
        press(label("Leave it and hide the notice"));
        CHECK(!label("Changed by another program afterwards") && label("Away from stock"));
        // A quick search: its other balances can still be worked out, and the whole report opens.
        const auto report = [](const char *more) {
            return QJsonDocument::fromJson(QByteArray(R"({"ok":true,"goal":"gaming","goal_label":"Gaming","name":"Autotune Gaming","rationale":{"vm.swappiness":"why","run":"why"},
                "preset":{"values":{"vm.swappiness":10},"run":{"nice":-5,"affinity":"none","timerslack_ns":1}},"decisions":[{"key":"vm.swappiness","source":"measured"}])") + more + "}").object();
        };
        const QJsonObject quick = report(R"(,"explore_available":true)"), deep = report(R"j(,"alternatives":[{"label":"Leaner memory (x)","weights":{"memory":2.0},"changes":[{"key":"vm.swappiness","from":"10","value":"20"}],"predicted":{}}],
            "sensitivity":[{"key":"vm.swappiness","value":"10","flips":["power -30 % -> 60","latency +30 % -> (leave)"]}],"sensitivity_untried":["memory"])j");
        CHECK(!quick.isEmpty() && !deep.isEmpty());
        auto bad = quick;
        bad["preset"] = QJsonObject{{"values", QJsonObject{{"vm.swappiness", 250}, {"vm.max_map_count", 55}, {"old.setting", 17}}}};
        page->showReport(bad);
        settle();
        CHECK(!label("Every setting of this proposal is in place already."));
        press(label("Show excluded values"));
        // In the panel at the right, each with its reason. No window comes up.
        CHECK(!page->findChild<QDialog *>("optimizationIssues") || !page->findChild<QDialog *>("optimizationIssues")->isVisible());
        CHECK(label("Asked for: 250") && label("Allowed here: 0 to 200") && label("old.setting") && label("does not know this setting") && label("this computer does not have it"));
        button("Close")->click();
        settle();
        CHECK(!label("Asked for: 250"));
        page->showReport(quick);
        settle();
        CHECK(button("Full report…") && label("launch boost: priority (nice) -5 · precise timers"));
        CHECK(!label("Close calls") && !button("Use these weights"));
        page->showReport(deep);
        settle();
        CHECK(!button("Explore…"));
        press(label("Close calls"));
        CHECK(label("less") && label("left alone") && label("Not tried: the weights of"));
        CHECK(!button("Use these weights"));  // the proposal has the weights already
        button("Less memory")->click();
        settle();
        CHECK(button("Use these weights"));
        // Values written at boot that belong to no preset of the list can still be stopped.
        for (auto *bar : tab.findChildren<QTabBar *>()) if (bar->isVisible() && bar->count() == 4 && bar->tabText(0) == QStringLiteral("Settings")) bar->setCurrentIndex(2);
        settle();
        CHECK(button("Written at every boot"));
        CHECK(label("No preset is loaded"));  // none runs, so none is shown
        auto *filter = tab.findChild<QLineEdit *>("optimizeSettingSearch");
        CHECK(filter);
        page->openPreset("Mine");
        settle();
        CHECK(button("Apply 1 change(s)"));
        CHECK(!button("Apply anyway…"));  // the usual Apply leaves out what cannot be written
        filter->setText("NoSuchOptimizationPreset");
        settle();
        CHECK(!button("Apply 1 change(s)") && !button("Approve…"));
        filter->setText("Mine");
        settle();
        CHECK(button("Apply 1 change(s)"));
        bool checked = false;
        QObject::connect(&tab, &OptimizeTab::presetApprovalCheckRequested, &tab, [&] { checked = true; });
        press(label("Check the approvals again"));
        CHECK(checked && label("Checking preset approvals"));
        tab.setPresetApprovalCheck(false, false);
        settle();
        CHECK(label("Some approvals could not be checked"));
        QList<QWidget *> owned;
        for (const char *home : {"network", "storage", "kernel"}) owned << tab.homePage(QString::fromLatin1(home));
        qDeleteAll(owned);
    }
    // A setting for all with narrower ones beside it: "mixed" is a choice that hands it over to them, never a value to write.
    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(R"j({"ok":true,"state":{"active":true,"keys":["pci.aspm_links","irq.affinity"],"originals":{"irq.affinity":"all"}},"boot":{},
        "shadows":[{"global":"irq.affinity","when":null,"keys":["irq.nvme"]}],"refines":[{"global":"cpu.boost","keys":["cpu.boost_ccd0","cpu.boost_ccd1"]}],"tunables":[
        {"key":"cpu.boost","group":"CPU","home":"","label":"Boost","kind":"bool","available":true,"current":"mixed"},
        {"key":"cpu.boost_ccd0","group":"CPU","home":"","label":"Boost CCD0","kind":"bool","available":true,"current":"1"},
        {"key":"cpu.boost_ccd1","group":"CPU","home":"","label":"Boost CCD1","kind":"bool","available":true,"current":"0"},
        {"key":"irq.affinity","group":"CPU","home":"","label":"IRQ","kind":"choice","available":true,"current":"ccd1","options":[{"value":"all","label":"all"},{"value":"ccd1","label":"ccd1"}]},
        {"key":"irq.nvme","group":"CPU","home":"","label":"IRQ NVMe","kind":"choice","available":true,"current":"ccd1","options":[{"value":"all","label":"all"},{"value":"ccd1","label":"ccd1"}]},
        {"key":"pci.aspm_links","group":"CPU","home":"","label":"ASPM","kind":"choice","available":true,"current":"stock (per driver)","options":[{"value":"l1","label":"l1"},{"value":"l1ss","label":"l1ss"}]},
        {"key":"vm.max_map_count","group":"CPU","home":"","label":"Max map count","kind":"int","available":true,"current":"mixed","min":0,"max":100}]})j");
    f.close();
    {
        QFile preset(OptimizeTab::presetsDir() + QStringLiteral("/Auto.json"));
        CHECK(preset.open(QIODevice::WriteOnly));
        preset.write(R"j({"values":{"cpu.boost":"mixed","cpu.boost_ccd1":"1","irq.affinity":"mixed","pci.aspm_links":"stock (per driver)"}})j");
    }
    {
        OptimizeTab tab;
        tab.resize(1700, 1000);
        tab.show();
        const auto settle = [] { for (int i = 0; i < 8; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); } };
        settle();
        auto *page = tab.findChild<optimizestudio::Page *>();
        CHECK(page);
        const auto button = [&](const char *name) {
            QPushButton *found = nullptr;
            for (auto *b : tab.findChildren<QPushButton *>()) if (b->isVisible() && b->text() == QString::fromUtf8(name)) found = b;
            return found;
        };
        const auto level = [&](int i) {  // Essential, Changed, All
            QComboBox *levels = nullptr;
            for (auto *box : tab.findChildren<QComboBox *>()) if (box->isVisible() && box->count() == 3 && box->itemText(2) == QLatin1String("All")) levels = box;
            CHECK(levels);
            levels->setCurrentIndex(i);
            Q_EMIT levels->activated(i);
        };
        const auto label = [&](const char *part) {
            QLabel *found = nullptr;
            for (auto *l : tab.findChildren<QLabel *>()) if (l->isVisible() && l->text().contains(QString::fromUtf8(part))) found = l;
            return found;
        };
        level(2);
        settle();
        const auto combo = [&](const char *key) {
            CHECK(page->reveal(QString::fromLatin1(key)));
            settle();
            QComboBox *found = nullptr;
            for (auto *row : tab.findChildren<knobs::Row *>()) if (row->isVisible() && row->face().chosen) found = row->findChild<QComboBox *>();
            CHECK(found);
            return found;
        };
        const auto choose = [&](QComboBox *box, const char *value) {
            const int i = box->findData(QString::fromLatin1(value));
            CHECK(i >= 0);
            box->setCurrentIndex(i);
            Q_EMIT box->activated(i);
            settle();
        };
        // The CCDs disagree: that is what the setting for all says, and its parts can be turned.
        QComboBox *boost = combo("cpu.boost");
        CHECK(boost->currentData().toString() == QStringLiteral("mixed") && boost->currentText() == QStringLiteral("Mixed · one by one"));
        CHECK(label("One by one") && button("Nothing to apply") == nullptr);
        CHECK(combo("cpu.boost_ccd0")->isEnabled());
        choose(combo("cpu.boost_ccd1"), "1");
        CHECK(button("Apply 1 change(s)"));
        choose(boost, "0");
        CHECK(button("Apply 2 change(s)"));
        choose(boost, "mixed");  // takes the value for all back, what waits for a part stays
        CHECK(button("Apply 1 change(s)"));
        choose(combo("cpu.boost_ccd1"), "0");
        CHECK(!button("Apply 1 change(s)"));
        // One that covers its parts frees them.
        CHECK(combo("irq.nvme")->isEnabled());  // written once and not waiting: it covers nothing
        QComboBox *irq = combo("irq.affinity");
        choose(irq, "all");
        CHECK(!combo("irq.nvme")->isEnabled());
        choose(irq, "mixed");
        CHECK(!button("Apply 1 change(s)"));  // nothing to write by itself
        CHECK(combo("irq.nvme")->isEnabled());
        choose(combo("irq.nvme"), "all");
        CHECK(button("Apply 1 change(s)"));
        button("Discard")->click();
        settle();
        CHECK(combo("irq.affinity")->currentData().toString() == QStringLiteral("ccd1") && combo("irq.nvme")->isEnabled());
        // Held, and every device had a value of its own: only the way back is known, and it is offered.
        QComboBox *aspm = combo("pci.aspm_links");
        CHECK(aspm->findData(QStringLiteral("mixed")) < 0 && aspm->findData(QStringLiteral("@stock")) >= 0);
        choose(aspm, "@stock");
        CHECK(button("Apply 1 change(s)"));
        button("Discard")->click();
        settle();
        // A number box shows the word until a number is chosen.
        CHECK(page->reveal(QStringLiteral("vm.max_map_count")));
        settle();
        Int64SpinBox *number = nullptr;
        for (auto *box : tab.findChildren<Int64SpinBox *>()) if (box->isVisible()) number = box;
        CHECK(number && number->hasWord());
        number->setValue(7);
        settle();
        CHECK(button("Apply 1 change(s)"));
        button("Discard")->click();
        settle();
        CHECK(number->hasWord());
        // A preset saved with such words is valid: they are left out, the part it names stays.
        for (auto *bar : tab.findChildren<QTabBar *>()) if (bar->isVisible() && bar->count() == 4 && bar->tabText(0) == QStringLiteral("Settings")) bar->setCurrentIndex(2);
        page->openPreset(QStringLiteral("Auto"));
        settle();
        CHECK(!label("mixed") && !label("stock (per driver)"));
        // Autotune: what the user switched off stays off for its goal, whatever is opened or worked out in between.
        const auto proposal = [](const char *goal, const char *boost0, const char *irqs) {
            return QJsonObject{{"ok", true}, {"goal", goal}, {"name", QStringLiteral("Autotune %1").arg(QLatin1String(goal))},
                {"preset", QJsonObject{{"values", QJsonObject{{"cpu.boost_ccd0", boost0}, {"cpu.boost_ccd1", "1"}, {"irq.affinity", irqs}, {"pci.aspm_links", "l1"}}}}}};
        };
        const auto taken = [&] {
            int n = 0;
            for (auto *row : tab.findChildren<knobs::ChangeRow *>()) n += row->isVisible() && row->face().take.value_or(false);
            return n;
        };
        const auto flip = [&] {
            for (auto *row : tab.findChildren<knobs::ChangeRow *>()) if (row->isVisible() && row->face().take.value_or(false)) {
                QKeyEvent press(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
                QCoreApplication::sendEvent(row, &press);
                settle();
                return;
            }
            CHECK(!"nothing to switch off");
        };
        const auto goal = [&](const char *name) {
            for (auto *key : tab.findChildren<QPushButton *>(QStringLiteral("groupKey"))) if (key->isVisible() && key->text() == QLatin1String(name)) { key->click(); settle(); return; }
            CHECK(!"no such goal");
        };
        page->showReport(proposal("gaming", "0", "all"));
        settle();
        const int all = taken();
        CHECK(all >= 2);
        flip();
        CHECK(taken() == all - 1);
        goal("Desktop");
        goal("Gaming");
        CHECK(taken() == all - 1);
        page->showReport(proposal("gaming", "0", "all"));
        settle();
        CHECK(taken() == all - 1);
        // What the goal is for, what each change is for and what was left out for it. The report above has none of the fields.
        CHECK(!label("What this goal is for") && !label("Left out for this goal"));
        QJsonObject told = proposal("gaming", "0", "all");
        told["workloads"] = QJsonArray{QJsonObject{{"key", "game"}, {"label", "Games"}, {"relation", "direct"}}, QJsonObject{{"key", "storage"}, {"label", "File transfers"}, {"relation", "indirect"}}};
        told["decisions"] = QJsonArray{QJsonObject{{"key", "irq.affinity"}, {"source", "structural"}, {"relation", "direct"}, {"workloads", QJsonArray{"game", "storage"}}}};
        told["skipped"] = QJsonArray{QJsonObject{{"key", "vm.max_map_count"}, {"why", "Nothing this goal is for notices this setting."}, {"code", "irrelevant"}, {"value", 9}, {"note", "Unlike the others."}},
                                     QJsonObject{{"key", "vm.swappiness"}, {"why", "gone"}}};
        page->showReport(told);
        settle();
        CHECK(label("What this goal is for") && label("On the side: File transfers") && label("Left out for this goal, and why · 1") && label("Not possible here, and why · 1"));
        bool named = false;
        for (auto *row : tab.findChildren<knobs::ChangeRow *>()) named = named || (row->isVisible() && row->face().key == QLatin1String("irq.affinity") && row->face().use == QLatin1String("Games"));
        CHECK(named);
        // A press on a value chooses it, in the proposal and beside it; a press on the name opens the setting.
        const auto changeRow = [&](const char *key) {
            knobs::ChangeRow *found = nullptr;
            for (auto *row : tab.findChildren<knobs::ChangeRow *>()) if (row->isVisible() && row->face().key == QLatin1String(key)) found = row;
            CHECK(found);
            return found;
        };
        const auto press = [&](knobs::ChangeRow *row, double x) {
            const QPointF at(x, row->height() / 2.0);
            for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                QMouseEvent e(type, at, row->mapToGlobal(at), Qt::LeftButton, type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(row, &e);
            }
            settle();
        };
        const auto pressValue = [&](const char *key, bool proposed) {
            knobs::ChangeRow *row = changeRow(key);
            // The new value starts behind the old one and the arrow.
            const auto c = knobs::Columns::change_(row->width(), true, true);
            const double from = knobs::PAD + c.take + c.title;
            press(row, proposed ? from + QFontMetricsF(row->font()).horizontalAdvance(row->face().from + QStringLiteral("  →  ")) + 18 : from + 3);
        };
        const auto applies = [&] {
            for (auto *b : tab.findChildren<QPushButton *>()) if (b->isVisible() && b->text().startsWith(QLatin1String("Apply "))) return b->text().section(QLatin1Char(' '), 1, 1).toInt();
            return 0;
        };
        const int before = applies(), on = taken();
        const bool was = changeRow("irq.affinity")->face().take.value();
        pressValue("irq.affinity", !was);
        CHECK(taken() == on + (was ? -1 : 1) && changeRow("irq.affinity")->face().take == !was);
        pressValue("irq.affinity", !was);  // it is chosen already
        CHECK(changeRow("irq.affinity")->face().take == !was);
        pressValue("irq.affinity", was);
        CHECK(taken() == on && applies() == before);
        Q_EMIT label("Left out for this goal, and why · 1")->linkActivated(QStringLiteral("unneeded"));
        settle();
        CHECK(changeRow("vm.max_map_count")->face().take == false);
        pressValue("vm.max_map_count", true);
        CHECK(changeRow("vm.max_map_count")->face().take == true && applies() == before + 1);
        page->showReport(told);  // still offered, so still chosen
        settle();
        CHECK(applies() == before + 1);
        Q_EMIT label("Left out for this goal, and why · 1")->linkActivated(QStringLiteral("unneeded"));
        settle();
        pressValue("vm.max_map_count", false);
        CHECK(changeRow("vm.max_map_count")->face().take == false && applies() == before);
        // The researched values left to the user, and the weighed ones that were left out.
        for (const auto &[list, title] : {std::pair("hand", "You can try by hand · 1"), std::pair("weighed", "Estimates weighed and left out · 1")}) {
            QJsonObject more = told;
            const QJsonArray rows{QJsonObject{{"key", "cpu.boost"}, {"to", "1"}, {"u", 0.1}, {"verdict", "small"}, {"effects", QJsonObject{{"latency", 1}}}}};
            if (qstrcmp(list, "hand") == 0) more["advice"] = rows; else more["estimates"] = QJsonObject{{"rows", rows}};
            page->showReport(more);
            settle();
            Q_EMIT label(title)->linkActivated(QString::fromLatin1(list));
            settle();
            CHECK(changeRow("cpu.boost")->face().take == false && changeRow("cpu.boost")->face().estimated);
            pressValue("cpu.boost", true);
            CHECK(changeRow("cpu.boost")->face().take == true);
            pressValue("cpu.boost", false);
            CHECK(changeRow("cpu.boost")->face().take == false && applies() == before);
        }
        page->showReport(told);
        settle();
        Q_EMIT label("Left out for this goal, and why · 1")->linkActivated(QStringLiteral("unneeded"));
        settle();
        pressValue("vm.max_map_count", true);
        page->showReport(proposal("gaming", "0", "all"));  // no longer offered
        settle();
        CHECK(applies() == before);
        page->showReport(told);
        settle();
        Q_EMIT label("Left out for this goal, and why · 1")->linkActivated(QStringLiteral("unneeded"));
        settle();
        press(changeRow("vm.max_map_count"), knobs::PAD + 50);  // opens the setting
        CHECK(label("Unlike the others."));
        for (auto *bar : tab.findChildren<QTabBar *>()) if (bar->isVisible() && bar->count() == 4 && bar->tabText(0) == QStringLiteral("Settings")) bar->setCurrentIndex(1);
        settle();
        page->showReport(proposal("gaming", "0", "all"));
        settle();
        // A changed weight makes the proposal old, and the page says so.
        CHECK(!label("Changed since this proposal"));
        QSettings().setValue(QStringLiteral("autotune/weights/gaming"), QByteArray(R"({"latency":2.5})"));
        page->optionsChanged();
        settle();
        CHECK(label("Changed since this proposal") && label("Yours: "));
        QSettings().remove(QStringLiteral("autotune/weights/gaming"));
        page->optionsChanged();
        settle();
        CHECK(!label("Changed since this proposal") && label("The usual weights of this goal"));
        QList<QWidget *> owned;
        for (const char *home : {"network", "storage", "kernel"}) owned << tab.homePage(QString::fromLatin1(home));
        qDeleteAll(owned);
    }
    optimizeRiskTest(f);
    qunsetenv("CENTURION_TUNE_FAKE");
}

/// A systemctl that cannot start ends the restart with an error, once.
static void pipewireRestartTest() {
    QTemporaryDir bin;
    QFile f(bin.filePath("systemctl"));
    CHECK(f.open(QIODevice::WriteOnly) && f.write("#!/nonexistent-interpreter\n") > 0);
    f.close();
    CHECK(f.setPermissions(f.permissions() | QFileDevice::ExeOwner));
    const QByteArray path = qgetenv("PATH");
    qputenv("PATH", bin.path().toUtf8());
    QObject context;
    QStringList told;
    sysadmin::run(QJsonObject{{"op", "pipewire_restart"}}, &context, [&](bool ok, const QString &message) { told << (ok ? "ok" : message); });
    for (int i = 0; i < 200 && (told.isEmpty() || i < 10); ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    qputenv("PATH", path);
    CHECK(told.size() == 1 && told.first().startsWith("systemctl could not be started: "));
}

// Experimental: the fan curve editor, the PIN window and the shared keyboard drawing.
/// The Misc page is built, locked and unlocked with each graphics setting (CENTURION_GRAPHICS).
static void miscPageTest() {
    TestingPage page;
    page.show();
    CHECK(!page.isEnabled());
    CHECK(!page.grab().isNull());
    auto &lock = unlock::Manager::instance();
    for (const bool unlocked : {true, false}) {
        Q_EMIT lock.changed(unlocked);
        CHECK(page.isEnabled() == unlocked);
        CHECK(!page.grab().isNull());
    }
}

static void studioWidgetsTest() {
    using Curve = QVector<int>;
    CHECK(fancurve::valid({1, 1, 2, 2, 3, 3, 4, 4, 6, 8}));
    CHECK(!fancurve::valid({1, 1, 2, 2, 3, 3, 4, 2, 6, 8}) && !fancurve::valid({1, 2, 3}) && !fancurve::valid({1, 1, 1, 1, 1, 1, 1, 1, 1, 1}));
    CHECK(fancurve::valid(fancurve::legal({9, 1, 0, 20, 3, 3, 3, 3, 3, 3})));
    CHECK(fancurve::fromText(QStringLiteral("[1, 1, 2, 2, 3, 3, 4, 4, 6, 8]")) == Curve({1, 1, 2, 2, 3, 3, 4, 4, 6, 8}));
    CHECK(fancurve::fromText(QStringLiteral("1 1 2 2 3 3 4 4 6")).isEmpty() && fancurve::fromText(QStringLiteral("not a curve")).isEmpty());

    FanCurveWidget chart;
    chart.resize(700, 320);
    const Curve held{1, 1, 2, 2, 3, 3, 4, 4, 6, 8};
    chart.setLevels(held);
    CHECK(!chart.canUndo() && !chart.canRedo());
    const auto type = [&](int key) {
        QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(&chart, &down);
    };
    type(Qt::Key_Home);
    type(Qt::Key_Up);
    CHECK(chart.levels().first() == 2 && fancurve::valid(chart.levels()) && chart.canUndo());
    type(Qt::Key_PageUp);
    CHECK(chart.levels() == chart.shifted(0) && fancurve::valid(chart.levels()) && chart.levels() != held);
    while (chart.canUndo()) chart.undo();
    CHECK(chart.levels() == held && chart.canRedo());
    chart.redo();
    CHECK(chart.levels().first() == 2);
    chart.setDraft(held);
    CHECK(chart.canUndo() && !chart.canRedo());
    CHECK(fancurve::valid(chart.shifted(-20)) && fancurve::valid(chart.shifted(20)));
    chart.setReadOnly(true);
    type(Qt::Key_Up);
    CHECK(chart.levels() == held);

    // An older four-digit PIN still unlocks, a new one needs six digits; both wait for the button, because a PIN
    // may be longer. A new PIN is asked twice in the same window.
    const auto enter = [](const QStringList &pins, bool create) {
        QTimer::singleShot(50, qApp, [pins] {
            QWidget *window = QApplication::activeModalWidget();
            CHECK(window);
            const auto boxes = window->findChildren<QLineEdit *>(QStringLiteral("pinField"));
            CHECK(boxes.size() == pins.size());
            CHECK(boxes.first() == window->focusWidget());
            for (int i = 0; i < pins.size(); ++i)
                for (const QChar c : pins[i]) {
                    QKeyEvent down(QEvent::KeyPress, Qt::Key_0 + c.digitValue(), Qt::NoModifier, QString(c));
                    QApplication::sendEvent(boxes[i], &down);
                }
            QPushButton *go = nullptr;
            for (auto *button : window->findChildren<QPushButton *>()) if (button->isDefault()) go = button;
            CHECK(go && window->isVisible());
            if (go->isEnabled()) { go->click(); return; }
            // What was refused stays open.
            if (window->isVisible()) QTimer::singleShot(0, window, [window] { static_cast<QDialog *>(window)->reject(); });
        });
        return pindialog::ask(nullptr, {}, create);
    };
    CHECK(enter({QStringLiteral("2580")}, false) == QStringLiteral("2580"));
    CHECK(enter({QStringLiteral("258")}, false).isEmpty() && enter({QStringLiteral("25803")}, false).isEmpty());
    CHECK(enter({QStringLiteral("2580"), QStringLiteral("2580")}, true).isEmpty());
    CHECK(enter({QStringLiteral("258014"), QStringLiteral("258015")}, true).isEmpty());
    CHECK(enter({QStringLiteral("258014"), QStringLiteral("258014")}, true) == QStringLiteral("258014"));

    // A keyboard whose colours changed in part looks like one that was drawn at once, and a hidden one keeps no drawing.
    const auto layout = lighting::streamLayout(lamps319());
    QVector<QRgb> first(layout.lamps.size()), second;
    for (qsizetype i = 0; i < first.size(); ++i) first[i] = QColor::fromHsv(int(i * 7 % 360), 220, 255).rgb();
    second = first;
    for (int i = 20; i < 26; ++i) second[i] = qRgb(255, 0, 0);
    LampCanvas live, whole;
    for (LampCanvas *canvas : {&live, &whole}) {
        canvas->setAttribute(Qt::WA_DontShowOnScreen);
        canvas->resize(900, 480);
        canvas->setLampLayout(layout);
        canvas->show();
    }
    whole.setColors(second);
    live.setColors(first);
    QImage kept(live.size(), QImage::Format_ARGB32_Premultiplied);
    kept.fill(Qt::black);
    live.render(&kept, {}, {}, {});
    struct Region : QObject {
        QRegion painted;
        bool eventFilter(QObject *, QEvent *e) override {
            if (e->type() == QEvent::Paint) painted += static_cast<QPaintEvent *>(e)->region();
            return false;
        }
    } region;
    QApplication::processEvents();
    live.installEventFilter(&region);
    live.setColors(second);
    QApplication::processEvents();
    const QRegion part = region.painted;
    CHECK(!part.isEmpty() && part.boundingRect().width() < live.width() / 2);  // only around the changed keys
    live.render(&kept, part.boundingRect().topLeft(), part, {});
    QImage expected(whole.size(), QImage::Format_ARGB32_Premultiplied);
    expected.fill(Qt::black);
    whole.render(&expected, {}, {}, {});
    qsizetype off = 0;
    for (int y = 0; y < kept.height(); ++y)
        for (int x = 0; x < kept.width(); ++x) {
            const QRgb a = kept.pixel(x, y), b = expected.pixel(x, y);
            off += std::abs(qRed(a) - qRed(b)) + std::abs(qGreen(a) - qGreen(b)) + std::abs(qBlue(a) - qBlue(b)) > 12;
        }
    CHECK(off == 0);

    // The table under the fan chart is whole before any fan has reported, and has no edge that shifts its columns.
    theme::apply(*qApp);
    FanCurveDialog fan(QStringLiteral("legion-profile-helper"), QStringLiteral("custom"));
    fan.setAttribute(Qt::WA_DeleteOnClose, false);
    fan.show();
    QApplication::processEvents();
    const auto *steps = fan.findChild<QTableWidget *>(QStringLiteral("flatTable"));
    CHECK(steps && steps->rowCount() && steps->frameWidth() == 0);
    CHECK(steps->viewport()->height() >= steps->rowViewportPosition(steps->rowCount() - 1) + steps->rowHeight(steps->rowCount() - 1));
}

int sceneTestHelper(int argc, char **argv);  // sceneengine_test.cpp
int sceneEngineTest(int argc, char **argv);

void healthAlertTest();  // healthalert_test.cpp
void healthNavigationTest();  // healthnavigation_test.cpp
void systemInfoTest();
int homeGuardHelper(char **argv);  // homeguard_test.cpp
int homeGuardTest(int argc, char **argv);
int firmwareHelper(char **);
int firmwareTest(int, char **);

int main(int argc, char **argv) {
    if (argc > 1 && qEnvironmentVariableIsSet("CENTURION_GUARD_TEST_ROOT") && QByteArray(argv[1]).startsWith(CENTURION_HELPER_DIR "/")) return homeGuardHelper(argv);
    if (argc > 1 && QByteArray(argv[1]) == "--guard") return homeGuardTest(argc, argv);
    if (argc > 1 && qEnvironmentVariableIsSet("CENTURION_FIRMWARE_TEST_ROOT") && QByteArray(argv[1]).startsWith(CENTURION_HELPER_DIR "/")) return firmwareHelper(argv);
    if (argc > 1 && QByteArray(argv[1]) == "--firmware") return firmwareTest(argc, argv);
    if (argc > 1 && QByteArray(argv[1]).startsWith(CENTURION_HELPER_DIR "/")) return sceneTestHelper(argc, argv);
    if (argc > 1 && QByteArray(argv[1]) == "--scenes") return sceneEngineTest(argc, argv);
    // The settings of whoever runs this (refresh rates, theme) are not part of any test here.
    QTemporaryDir settings;
    CHECK(settings.isValid() && qputenv("XDG_CONFIG_HOME", settings.path().toUtf8()));
    QApplication app(argc, argv);
    const auto lifetime = [] {
        testSensorLifetime();
        sysinfo::testClock += telemetry::Tick(2000); // expire the previous D-Bus snapshot’s empty battery slot
        HomeTabTest::battery(false);
        testPackagePower();
    };
    const auto home = [] {
        HomeTabTest::run();
        HomeTabTest::battery(true);
    };
    const std::pair<const char *, std::function<void()>> tests[] = {
        {"--setup-wizard", setupWizardTest},
        {"--studio-widgets", studioWidgetsTest},
        {"--misc-page", miscPageTest},
        {"--pipewire-restart", pipewireRestartTest},
        {"--optimize-lazy", optimizeLazyTest},
        {"--optimize-history", optimizeHistoryTest},
        {"--dashboard", HomeTabTest::dashboard},
        {"--drive-dialog", historyDialogTest},
        {"--overview", overviewTest},
        {"--health-alert", healthAlertTest},
        {"--health-nav", healthNavigationTest},
        {"--system-info", systemInfoTest},
        {"--sensor-batch", SensorBatchTest::run},
        {"--sensor-clients", SensorBatchTest::clients},
        {"--dgpu", DgpuPageTest::run},
        {"--minute", BatteryHistoryTest::minute},
        {"--battery-live", BatteryHistoryTest::live},
        {"--history", [] { BatteryHistoryTest::run(false); }},
        {"--writer", BatteryHistoryTest::writer},
        {"--slow-disk", BatteryHistoryTest::slowDisk},
        {"--retry", [] { BatteryHistoryTest::run(true); }},
        {"--hwmon-parallel", [] { testHwmonParallel(false); }},
        {"--hwmon-metadata", [] { testHwmonParallel(true); }},
        {"--hwmon-contended", testHwmonContended},
        {"--hwmon-names", testHwmonNames},
        {"--hwmon-locks", testHwmonLocks},
        {"--locks", testDiscoveryLocks},
        {"--quick-panel", HomeTabTest::quickPanel},
        {"--live-tiles", HomeTabTest::liveTiles},
        {"--sensor-lifetime", lifetime},
    };
    const QString wanted = app.arguments().value(1);
    if (wanted.isEmpty()) return home(), 0;
    for (const auto &[name, test] : tests) if (wanted == QLatin1String(name)) return test(), 0;
    qCritical("unknown test %s", qPrintable(wanted));
    return 2;
}
