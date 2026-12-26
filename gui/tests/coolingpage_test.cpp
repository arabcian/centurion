// Cooling page: the verdict wording, and the page against a fake `centurion-cooltest` on PATH
// (status table, progress while running, result and error handling).
//   cmake -DCENTURION_BUILD_TESTS=ON .. && make centurion-cooling-test && ctest
// Plain asserts (no QtTest dependency); runs on the offscreen platform.
#include "../src/coolingpage.h"
#include "../src/privileged.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QTimer>
#include <QProgressBar>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <cstdio>

// This fixture drives a fake cooling helper without a CO Search session.
namespace privileged {
bool coSearchActive() { return false; }
}

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QJsonObject obj(const char *json) { return QJsonDocument::fromJson(json).object(); }

template <class F> static bool waitFor(F cond, int ms = 8000) {
    QElapsedTimer t;
    t.start();
    while (!cond()) {
        if (t.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

static QLabel *banner(CoolingPage &p) {
    for (QLabel *l : p.findChildren<QLabel *>()) if (l->objectName() == QLatin1String("coolBanner")) return l;
    return nullptr;
}

static const char *STATUS_WARN = R"({"ok":true,"key":"k1","has_sensor":true,"fans":1,"limit_c":85.0,
 "context":{"profile":"custom","power":"ac","limits":{"ppt_pl1_spl":80,"ppt_pl2_sppt":110,"ppt_pl3_fppt":120,"cpu_temp":85},"threads":32},
 "baseline":{"t":1700000000,"secs":240,"steady_temp":84.5,"fan_rpm":4800.0,"mhz":4300.0,"start_temp":45.0,"noisy":false,"baseline":true},
 "runs":[{"t":1700000000,"secs":240,"steady_temp":84.5,"fan_rpm":4800.0,"mhz":4300.0,"start_temp":45.0,"noisy":false,"baseline":true},
         {"t":1710000000,"secs":240,"steady_temp":84.8,"fan_rpm":5200.0,"mhz":3800.0,"start_temp":46.0,"noisy":false,"baseline":false}],
 "assessment":{"level":"warn","d_temp":0.3,"d_clock_pct":11.6,"d_fan_pct":8.3,"pinned":true,
   "reasons":[{"code":"pinned","value":85.0},{"code":"clock_down","value":11.6}]}})";

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    // ── verdict wording ────────────────────────────────────────────────────────
    {
        const QString w = CoolingPage::verdictText(obj(STATUS_WARN)["assessment"].toObject(), 85);
        CHECK(w.contains(QStringLiteral("clearly weaker")));
        CHECK(w.contains(QStringLiteral("clock 12 % lower")));          // 11.6 rounded
        CHECK(w.contains(QStringLiteral("temperature target")) && w.contains(QStringLiteral("85")));
        CHECK(!w.contains(QStringLiteral("fan curve")));                 // no fan figure, no fan caveat
        const QString noisy = CoolingPage::verdictText(obj(R"({"level":"inconclusive","reasons":[{"code":"noisy","value":0}]})"), 95);
        CHECK(noisy.contains(QStringLiteral("Other programs")));
        const QString warm = CoolingPage::verdictText(obj(R"({"level":"inconclusive","reasons":[{"code":"warm_start","value":7.2}]})"), 95);
        CHECK(warm.contains(QStringLiteral("7 °C warmer")));
        const QString ok = CoolingPage::verdictText(obj(R"({"level":"ok","d_temp":0.4,"pinned":false,"reasons":[]})"), 95);
        CHECK(ok.contains(QStringLiteral("as good as the baseline")));
        const QString better = CoolingPage::verdictText(obj(R"({"level":"better","d_temp":-9.0,"pinned":false,"reasons":[{"code":"better","value":-9.0}]})"), 95);
        CHECK(better.contains(QStringLiteral("-9.0")) && better.contains(QStringLiteral("baseline")));
        const QString fan = CoolingPage::verdictText(obj(R"({"level":"watch","d_temp":4.5,"pinned":false,"reasons":[{"code":"temp_up","value":4.5},{"code":"fan_up","value":16}]})"), 95);
        CHECK(fan.contains(QStringLiteral("4.5 °C hotter")) && fan.contains(QStringLiteral("fan curve")));
        const QString split = CoolingPage::verdictText(obj(R"({"level":"watch","d_temp":0.5,"pinned":false,"reasons":[{"code":"fan_split","value":22}]})"), 95);
        CHECK(split.contains(QStringLiteral("22 points further apart")));

        // Fan max test: the peaks against their baseline.
        bool warn = false;
        const QString peaks = CoolingPage::fanMaxText(obj(R"({"ok":true,"baseline":false,"peaks":{"a":3600,"b":3900},"base_peaks":{"a":4000,"b":4000},"drops_pct":{"a":10.0,"b":2.5},"warn":true,"warn_pct":8.0})"), &warn);
        CHECK(warn);
        CHECK(peaks.contains(QStringLiteral("3600 rpm")) && peaks.contains(QStringLiteral("fan 1 peaks 10 % under")) && !peaks.contains(QStringLiteral("fan 2 peaks")));
        const QString calm = CoolingPage::fanMaxText(obj(R"({"ok":true,"baseline":false,"peaks":{"a":3900},"drops_pct":{"a":2.5},"warn":false,"warn_pct":8.0})"), &warn);
        CHECK(!warn && calm.contains(QStringLiteral("No fan peaks more than 8 %")));
        const QString first = CoolingPage::fanMaxText(obj(R"({"ok":true,"baseline":true,"peaks":{"a":4000,"b":3900}})"), &warn);
        CHECK(!warn && first.contains(QStringLiteral("baseline")));
        CHECK(CoolingPage::fanMaxText(obj(R"({"ok":false,"error":"no fans"})"), &warn).contains(QStringLiteral("no fans")));
    }

    // ── overdue reminder: the newest clean run, and when to remind ─────────────
    {
        constexpr qint64 DAY = 86400, NOW = 200 * DAY;
        const QByteArray store = R"({"version":1,"runs":[
            {"t":10,"noisy":false},{"t":50,"noisy":true},{"t":30,"noisy":false}]})";
        CHECK(coolingreminder::lastCleanRun(store) == 30);       // a noisy run does not count
        CHECK(coolingreminder::lastCleanRun("") == 0);           // no store yet
        CHECK(!coolingreminder::reminderDue(0, 0, NOW, 120));    // no clean run: nothing to be overdue
        CHECK(!coolingreminder::reminderDue(NOW - 10 * DAY, 0, NOW, 120));  // not yet 120 days old
        CHECK(coolingreminder::reminderDue(NOW - 130 * DAY, 0, NOW, 120));  // overdue, never reminded
        CHECK(!coolingreminder::reminderDue(NOW - 130 * DAY, NOW - 3 * DAY, NOW, 120));  // reminded 3 days ago
        CHECK(coolingreminder::reminderDue(NOW - 130 * DAY, NOW - 8 * DAY, NOW, 120));   // a week has passed
        CHECK(!coolingreminder::reminderDue(NOW - 130 * DAY, 0, NOW, 0));                // 0 = off
    }

    // ── the page against a fake tool ───────────────────────────────────────────
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const QString script = dir.filePath(QStringLiteral("centurion-cooltest"));
    {
        QFile f(script);
        CHECK(f.open(QIODevice::WriteOnly));
        QByteArray s = "#!/bin/sh\ncase \"$1\" in\n status) [ -f \"$(dirname \"$0\")/slowstatus\" ] && sleep 0.45; cat <<'EOF'\n" + QByteArray(STATUS_WARN).simplified() + "\nEOF\n ;;\n"
            " run) echo '{\"phase\":\"cooldown\",\"total\":120}'\n"
            "      echo '{\"phase\":\"load\",\"elapsed\":60.0,\"total\":240,\"temp\":81.0,\"fan\":4100.0,\"mhz\":4100.0}'\n"
            "      sleep 1\n"
            "      echo '{\"ok\":false,\"error\":\"stopped for safety: test\"}' ; exit 1 ;;\n"
            " forget|baseline) echo '{\"ok\":true}' ;;\n"
            " fans) if [ -f \"$(dirname \"$0\")/fans.json\" ]; then cat \"$(dirname \"$0\")/fans.json\"; else echo '{\"ok\":true,\"fans\":[{\"id\":\"a\",\"rpm\":2000}]}'; fi ;;\n"
            " fanmax) echo \"$@\" >> \"$(dirname \"$0\")/fanmax.log\"; echo '{\"ok\":true,\"baseline\":true,\"peaks\":{\"a\":2000}}' ;;\nesac\n";
        f.write(s);
        f.setPermissions(f.permissions() | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther);
    }
    qputenv("PATH", (dir.path() + QLatin1Char(':') + QString::fromLocal8Bit(qgetenv("PATH"))).toLocal8Bit());

    CoolingPage page;
    page.show();
    auto *table = page.findChild<QTreeWidget *>();
    CHECK(table != nullptr);
    CHECK(waitFor([&] { return table->topLevelItemCount() == 2; }));
    if (table->topLevelItemCount() == 2) {
        // Newest first; the baseline row says so, the other is compared with it.
        CHECK(table->topLevelItem(0)->text(1) == QStringLiteral("84.8 °C"));
        CHECK(table->topLevelItem(0)->text(5) == QStringLiteral("+0.3 °C"));
        CHECK(table->topLevelItem(1)->text(5) == QStringLiteral("baseline"));
        CHECK(table->topLevelItem(0)->text(3) == QStringLiteral("3.80 GHz"));
    }
    QLabel *b = banner(page);
    CHECK(b && b->isVisible() && b->text().contains(QStringLiteral("clearly weaker")));
    QPushButton *run = nullptr, *cancel = nullptr;
    for (QPushButton *p : page.findChildren<QPushButton *>()) {
        if (p->text() == QStringLiteral("Run cooling test")) run = p;
        if (p->text() == QStringLiteral("Cancel")) cancel = p;
    }
    CHECK(run && cancel && run->isEnabled() && !cancel->isVisible());

    // A run that fails: progress is shown while it goes, the reason afterwards, and the page is usable again.
    if (run) {
        run->click();
        auto *bar = page.findChild<QProgressBar *>();
        CHECK(waitFor([&] { return bar && bar->isVisible() && bar->maximum() == 240 && bar->value() == 60; }));
        CHECK(cancel->isVisible() && !run->isEnabled());
        CHECK(waitFor([&] { return run->isEnabled(); }));
        CHECK(!cancel->isVisible());
        CHECK(waitFor([&] { QLabel *x = banner(page); return x && x->text().contains(QStringLiteral("stopped for safety")); }));
    }

    // ── fan max test (finding 08): no reference unless every fan is confirmed at maximum ──
    {
        const QString log = dir.filePath(QStringLiteral("fanmax.log"));
        struct Fake {
            bool grant = true, reach = false, requested = false, stuck = false, gone = false;
            QList<QPair<QString, int>> targets{{QStringLiteral("fan1_target"), 0}};
            QStringList set;
        } fake;
        int maxRequests = 0;
        FanControls fc{
            [&] { return fake.targets; },
            [&] { return fake.requested && fake.reach; },
            [] { return false; },
            [&] { ++maxRequests; if (!fake.grant) return false; fake.requested = true; return true; },
            [&] { return fake.requested && fake.reach; },
            [&] {
                fake.requested = false;
                for (auto &t : fake.targets) t.second = 0;
                if (fake.stuck) fake.targets.last().second = 5000;
                if (fake.gone) fake.targets.removeLast();
            },
            [&](const QString &key, int rpm) {
                fake.set << key + QLatin1Char('=') + QString::number(rpm);
                for (auto &t : fake.targets) if (t.first == key) t.second = rpm;
            },
        };
        CoolingPage fanPage;
        fanPage.show();
        fanPage.setFanControls(fc);
        QPushButton *fanBtn = nullptr;
        for (QPushButton *p : fanPage.findChildren<QPushButton *>()) if (p->text() == QStringLiteral("Fan max test…")) fanBtn = p;
        CHECK(fanBtn && waitFor([&] { return fanBtn->isEnabled(); }));
        auto runFanTest = [&](int ms) {
            QTimer::singleShot(300, [] {
                if (auto *m = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) m->button(QMessageBox::Yes)->click();
            });
            fanBtn->click();
            return waitFor([&] { return !fanPage.operationActive() && fanBtn->isEnabled(); }, ms);
        };
        if (fanBtn) {
            // Locked GUI: the maximum request is refused.
            fake = {}; fake.grant = false;
            CHECK(runFanTest(20000));
            CHECK(waitFor([&] { QLabel *x = banner(fanPage); return x && x->text().contains(QStringLiteral("could not be set to maximum")); }));
            CHECK(!QFile::exists(log));
            // Delayed or refused write: the targets never read back at maximum.
            fake = {};
            CHECK(runFanTest(30000));
            CHECK(waitFor([&] { QLabel *x = banner(fanPage); return x && x->text().contains(QStringLiteral("did not reach")); }));
            CHECK(!QFile::exists(log));
            // Confirmed: the peaks go to the tool with the key the test started under.
            fake = {}; fake.reach = true;
            CHECK(runFanTest(60000));
            QFile f(log);
            CHECK(f.open(QIODevice::ReadOnly));
            const QByteArray args = f.readAll();
            CHECK(args.contains("--key k1") && args.contains("--peaks-json {\"a\":2000}"));

            // 48h review 1: a status reply that arrives after Cancel belongs to the stopped run. It must not
            // start the test (no maximum request) nor touch the page.
            const auto logSize = [&] { return QFileInfo(log).size(); };
            const qint64 before = logSize();
            QPushButton *fanCancel = nullptr;
            for (QPushButton *p : fanPage.findChildren<QPushButton *>()) if (p->text() == QStringLiteral("Cancel")) fanCancel = p;
            QFile slow(dir.filePath(QStringLiteral("slowstatus")));
            CHECK(slow.open(QIODevice::WriteOnly)); slow.close();
            fake = {}; fake.reach = true; maxRequests = 0;
            QTimer::singleShot(500, [&] { if (fanCancel) fanCancel->click(); });
            CHECK(runFanTest(10000));
            QElapsedTimer settle; settle.start();
            while (settle.elapsed() < 7000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            CHECK(maxRequests == 0 && !fake.requested);
            CHECK(!fanPage.operationActive() && fanBtn->isEnabled());
            CHECK(logSize() == before);
            QFile::remove(slow.fileName());

            // Maximum confirmed, then lost during the measurement: no reference.
            fake = {}; fake.reach = true;
            QTimer::singleShot(9000, [&] { fake.reach = false; });
            CHECK(runFanTest(60000));
            CHECK(waitFor([&] { QLabel *x = banner(fanPage); return x && x->text().contains(QStringLiteral("Maximum fan target was lost")); }));
            CHECK(logSize() == before);

            // What was set before could not be read: the test does not start, there would be nothing to go back to.
            const int requestsBefore = maxRequests;
            fake = {}; fake.reach = true; fake.targets = {{QStringLiteral("fan1_target"), -1}};
            CHECK(runFanTest(10000));
            CHECK(waitFor([&] { QLabel *x = banner(fanPage); return x && x->text().contains(QStringLiteral("previous fan targets could not be verified")); }));
            CHECK(maxRequests == requestsBefore);
            // Fixed targets return only after every fan reads back as Auto.
            fake = {}; fake.reach = true; fake.targets = {{QStringLiteral("fan1_target"), 1500}, {QStringLiteral("fan2_target"), 0}};
            CHECK(runFanTest(60000));
            CHECK(fake.set == QStringList{QStringLiteral("fan1_target=1500")});
            // One never does, or a fan is gone: no fixed target is written on top, and the page says so.
            for (const bool gone : {false, true}) {
                fake = {}; fake.reach = true; fake.targets = {{QStringLiteral("fan1_target"), 1500}, {QStringLiteral("fan2_target"), 1500}};
                fake.stuck = !gone; fake.gone = gone;
                CHECK(runFanTest(60000));
                CHECK(fake.set.isEmpty());
                CHECK(waitFor([&] { QLabel *x = banner(fanPage); return x && x->text().contains(QStringLiteral("could not be confirmed back")); }));
            }

            const qint64 stored = logSize();
            // The fan sensors differ from the ones the status reported: no reference.
            QFile fansJson(dir.filePath(QStringLiteral("fans.json")));
            CHECK(fansJson.open(QIODevice::WriteOnly));
            fansJson.write(R"({"ok":true,"fans":[{"id":"a","rpm":2000},{"id":"b","rpm":1900}]})");
            fansJson.close();
            fake = {}; fake.reach = true;
            CHECK(runFanTest(30000));
            CHECK(waitFor([&] { QLabel *x = banner(fanPage); return x && x->text().contains(QStringLiteral("fan sensors changed")); }));
            CHECK(logSize() == stored);
            QFile::remove(fansJson.fileName());
        }
    }
    return failures ? 1 : 0;
}
