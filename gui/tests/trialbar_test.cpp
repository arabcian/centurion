// TrialBar decisions with a fake CLOCK_BOOTTIME (findings 01 and 04).
#include "../src/nvml.h"
#include "../src/trialbar.h"
#include <QApplication>
#include <QCheckBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static qint64 fakeNow = 1'000'000;

static void tick(TrialBar &bar) { QMetaObject::invokeMethod(bar.findChild<QTimer *>(), "timeout"); }

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir home;
    qputenv("XDG_CONFIG_HOME", home.path().toUtf8());
    QApplication app(argc, argv);
    TrialBar::setClockForTest([] { return fakeNow; });

    // The power cap bit an idle GPU carries is not a limit; a busy GPU or one at its limit is held by it.
    CHECK(throttleText(heldReasons(0x04, 3u, 12'000u, 80'000u)).isEmpty());
    CHECK(throttleText(heldReasons(0x05, 90u, 20'000u, 80'000u)).isEmpty());
    CHECK(throttleText(heldReasons(0x04, 99u, 60'000u, 80'000u)) == QStringLiteral("power"));
    CHECK(throttleText(heldReasons(0x04, 20u, 79'000u, 80'000u)) == QStringLiteral("power"));
    CHECK(throttleText(heldReasons(0x04, std::nullopt, std::nullopt, std::nullopt)) == QStringLiteral("power"));
    CHECK(throttleText(heldReasons(0x24, 0u, 10'000u, 80'000u)) == QStringLiteral("thermal"));

    // 01 stock mode: unticking during a trial reverts exactly once; it is not a Keep.
    {
        TrialBar bar(QStringLiteral("test/stock"));
        auto *box = bar.findChild<QCheckBox *>();
        box->setChecked(true);
        int reverts = 0;
        bar.offer([&] { ++reverts; });
        CHECK(bar.running());
        box->setChecked(false);
        CHECK(!bar.running());
        CHECK(reverts == 1);
        fakeNow += 60'000; tick(bar);
        CHECK(reverts == 1);
    }
    // 01 helper mode: unticking requests Revert, once.
    {
        TrialBar bar(QStringLiteral("test/helper"), TrialBar::Mode::Helper);
        auto *box = bar.findChild<QCheckBox *>();
        box->setChecked(true);
        QList<TrialBar::Decision> got;
        bar.offerManaged(fakeNow + 30'000, [&](TrialBar::Decision d) { got << d; });
        box->setChecked(false);
        CHECK(got.size() == 1 && got.first() == TrialBar::Decision::Revert);
        fakeNow += 60'000; tick(bar);
        CHECK(got.size() == 1);
    }
    // 01 Keep and time-out racing: only one decision is processed.
    {
        TrialBar bar(QStringLiteral("test/race"));
        bar.findChild<QCheckBox *>()->setChecked(true);
        int reverts = 0;
        bar.offer([&] { ++reverts; });
        QPushButton *keep = nullptr;
        for (auto *b : bar.findChildren<QPushButton *>()) if (b->text() == QStringLiteral("Keep")) keep = b;
        CHECK(keep);
        if (keep) keep->click();
        fakeNow += 31'000; tick(bar);
        CHECK(reverts == 0);
        CHECK(!bar.running() && bar.kept());
        bar.offer([&] { ++reverts; });
        CHECK(!bar.kept());
    }
    // Locked meanwhile: Keep waits for the PIN and the countdown goes on. Without the PIN, or too late, the old value comes back.
    {
        std::function<void()> afterPin;
        TrialBar::setKeepGate([&](QWidget *, std::function<void()> then) { afterPin = std::move(then); });
        TrialBar bar(QStringLiteral("test/locked"));
        bar.findChild<QCheckBox *>()->setChecked(true);
        int reverts = 0;
        const auto keep = [&] { for (auto *b : bar.findChildren<QPushButton *>()) if (b->text() == QStringLiteral("Keep")) b->click(); };
        bar.offer([&] { ++reverts; });
        keep();
        CHECK(bar.running() && !bar.kept());
        afterPin();
        CHECK(!bar.running() && bar.kept() && reverts == 0);
        bar.offer([&] { ++reverts; });
        keep();
        fakeNow += 31'000; tick(bar);
        CHECK(reverts == 1 && !bar.kept());
        bar.offer([&] { ++reverts; });
        afterPin();  // the PIN was for the trial that is over
        CHECK(bar.running() && !bar.kept());
        TrialBar::setKeepGate({});
    }
    // 04: 35 s pass while the GUI delivers a single tick (frozen event loop or suspend): revert at once.
    {
        TrialBar bar(QStringLiteral("test/clock"));
        bar.findChild<QCheckBox *>()->setChecked(true);
        int reverts = 0;
        bar.offer([&] { ++reverts; });
        fakeNow += 35'000;
        tick(bar);
        CHECK(reverts == 1);
        CHECK(!bar.running());
        tick(bar);
        CHECK(reverts == 1);
    }
    // 04: ticks that arrive faster than real time do not shorten the trial either.
    {
        TrialBar bar(QStringLiteral("test/fast"));
        bar.findChild<QCheckBox *>()->setChecked(true);
        int reverts = 0;
        bar.offer([&] { ++reverts; });
        for (int i = 0; i < 40; ++i) tick(bar);
        CHECK(reverts == 0);
        CHECK(bar.running());
    }
    // In an action bar the tick and its neighbour make room while a trial or its result is shown.
    {
        TrialBar bar(QStringLiteral("test/bar"));
        QWidget beside(&bar);
        bar.fitBar(&beside);
        auto *box = bar.findChild<QCheckBox *>();
        box->setChecked(true);
        bar.offer([] {});
        CHECK(box->isHidden() && beside.isHidden());
        bar.cancel();
        CHECK(!box->isHidden() && !beside.isHidden());
    }
    // A revert that failed is armed again, even when "Trial apply" was unticked meanwhile.
    {
        TrialBar bar(QStringLiteral("test/rearm"));
        bar.findChild<QCheckBox *>()->setChecked(false);
        int reverts = 0;
        bar.offer([&] { ++reverts; });
        CHECK(!bar.running());
        bar.arm([&] { ++reverts; });
        CHECK(bar.running());
        fakeNow += 31'000; tick(bar);
        CHECK(reverts == 1 && !bar.running());
    }
    if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    std::puts("trialbar: ok");
    return 0;
}
