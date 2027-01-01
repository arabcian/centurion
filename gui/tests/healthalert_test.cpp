// The Health Center's start-up alert. Part of centurion-hometab-test (--health-alert).
#include "../src/healthtab.h"
#include "../src/userhelper.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>

// The Overview's readers, replaced for the tests (hometab_test.cpp).
extern std::function<std::optional<QJsonObject>()> testHistoryReader;
extern std::function<bool()> testOverviewGpu;
extern std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

struct HealthAlertTest {
    /// What the app announces when it starts and finds errors 1 and 2, then sees error 3.
    static QStringList alerts(qint64 seenMs) {
        HealthTab tab;
        QStringList texts;
        QObject::connect(&tab, &HealthTab::alert, &tab, [&](const QString &, const QString &, const QString &, const QString &text) { texts << text; });
        const auto reply = [&](std::initializer_list<int> sequence) {
            QJsonArray events;
            for (int seq : sequence)
                events.append(QJsonObject{{"seq", seq}, {"ts_us", seq * 1000}, {"level", "error"}, {"kind", "pcie"},
                                          {"title", QString("fault %1").arg(seq)}, {"text", QString("text %1").arg(seq)}});
            tab.onReply({{"ok", true}, {"boot_id", "01234567-89ab-cdef-0123-456789abcdef"}, {"last_seq", *(sequence.end() - 1)}, {"events", events}}, false);
        };
        tab.savedBoot_.clear();
        tab.seenMs_ = seenMs;
        reply({1, 2});
        CHECK(!tab.first_);
        reply({3});
        return texts;
    }

    static void run() {
        testHistoryReader = [] { return std::optional<QJsonObject>{}; };
        testOverviewGpu = [] { return false; };
        testOverviewHelper = [](QJsonObject, userhelper::Callback) {};
        QTemporaryDir root;
        qputenv("XDG_CONFIG_HOME", root.path().toUtf8());
        qputenv("XDG_STATE_HOME", root.filePath("state").toUtf8());
        // Reviewed errors stay quiet at the start; a later one is announced all the same.
        CHECK(alerts(QDateTime::currentMSecsSinceEpoch()) == QStringList{"fault 3"});
        const QStringList open = alerts(0);
        CHECK(!open.isEmpty() && open.first().startsWith("2 hardware or driver error(s) since start-up"));
    }
};

void healthAlertTest() { HealthAlertTest::run(); }
