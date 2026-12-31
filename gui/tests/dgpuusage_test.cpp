#include "historybarrier.h"
// Unit test for the long-awake warning of DgpuUsage (dgpuusage.cpp). Plain asserts, like the other tests.
// A fake sysfs device and a temporary XDG_STATE_HOME; time is driven by the caller.
#include "../src/dgpuusage.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QThreadPool>
#include <QSemaphore>
#include <QTemporaryDir>
#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

struct DgpuWriteTest {
    static void wait(DgpuUsage &u, bool dirty) {
        QElapsedTimer timer;
        timer.start();
        while (u.writer_.busy() && timer.elapsed() < 4000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        CHECK(!u.writer_.busy());
        CHECK((u.dirty_ > 0) == dirty);
    }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir state, dev;
    if (!state.isValid() || !qputenv("XDG_STATE_HOME", state.path().toUtf8())) return 1;
    if (!dev.isValid() || !QDir().mkpath(dev.path() + QStringLiteral("/power"))) return 1;
    auto setFile = [&](const char *name, const QByteArray &v) {
        QFile f(dev.path() + QLatin1String("/power/") + QLatin1String(name));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(v);
    };

    // A blocked save must retry on the next sample, not ten samples later.
    const QString parent = state.filePath("centurion");
    auto record = [](DgpuUsage &u, int i) {
        u.account({0, 1000LL * i, "suspended"}, true, 50, 1700000000000LL + i * 1000, i * 1000);
    };
    if (app.arguments().contains("--writer")) {
        for (bool block : {false, true}) {
            DgpuUsage u(dev.path(), {});
            for (int i = 0; i < 10; ++i) record(u, i);
            CHECK(historytest::probe(block, [&] { record(u, 10); }));
        }
        for (bool closeImmediately : {false, true}) {
            CHECK(QFile::remove(DgpuUsage::file()));
            {
                DgpuUsage u(dev.path(), {});
                for (int i = 0; i < 10; ++i) record(u, i);
                historytest::duringWrite([&] { record(u, 10); }, [&] { record(u, 11); });
                if (!closeImmediately) DgpuWriteTest::wait(u, true);
            }
            QFile saved(DgpuUsage::file());
            CHECK(saved.open(QIODevice::ReadOnly));
            CHECK(saved.readAll().contains("\"asleep_ms\":11000"));
        }
        return failures ? 1 : 0;
    }
    {
        DgpuUsage u(dev.path(), {});
        QFile blocker(parent);
        CHECK(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        for (int i = 0; i <= 10; ++i) record(u, i);
        DgpuWriteTest::wait(u, true);
        CHECK(blocker.remove());
        record(u, 11);
        DgpuWriteTest::wait(u, false);
        QFile saved(DgpuUsage::file());
        CHECK(saved.open(QIODevice::ReadOnly));
        if (saved.isOpen()) CHECK(saved.readAll().contains("\"asleep_ms\":11000"));
        CHECK((saved.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther)) == 0);  // it names processes
    }
    CHECK(QDir().mkpath(parent));
    for (const QByteArray &bytes : {QByteArray("{"), QByteArray("[]"), QByteArray("{\"days\":[]}"),
                                   QByteArray("{\"wakes\":{}}"), QByteArray("{\"power\":[]}"),
                                   QByteArray(1 << 20, ' ') + "{}"}) {
        QFile f(DgpuUsage::file());
        CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
        f.close();
        {
            DgpuUsage u(dev.path(), {});
            record(u, 0);
            record(u, 1);
        }
        CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == bytes);
    }
    CHECK(QFile::remove(DgpuUsage::file()));

    // Destroy the monitor before the queued /proc scan can start.
    auto *pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(1);
    QSemaphore busy, release, scans;
    pool->start([&] { busy.release(); release.tryAcquire(1, 4000); });
    CHECK(busy.tryAcquire(1, 2000));
    {
        DgpuUsage u(dev.path(), [&](const QString &) { scans.release(); return QString(); });
        record(u, 0);
        u.account({1000, 0, "active"}, true, 49, 1700000001000LL, 1000);
    }
    release.release();
    CHECK(pool->waitForDone(3000));
    app.processEvents();
    CHECK(scans.available() == 0);
    CHECK(QFile::remove(DgpuUsage::file()));

    // Both occupants have increasing counters and the same pathname.
    // They must not form an interval or a continuous awake warning.
    {
        int warnings = 0;
        DgpuUsage u(dev.path(), {});
        QObject::connect(&u, &DgpuUsage::longAwake, [&](qint64, const QString &) { ++warnings; });
        auto active = [&](int sec) {
            setFile("runtime_status", "active");
            setFile("runtime_active_time", QByteArray::number(sec * 1000));
            setFile("runtime_suspended_time", "0");
            u.sample(true, 50 - sec / 60, 1700000000000LL + sec * 1000, sec * 1000);
        };
        active(0);
        QTemporaryDir retired;
        if (!retired.isValid() || !QDir().rename(dev.path(), retired.filePath("old"))) return 1;
        CHECK(QDir().mkpath(dev.filePath("power")));
        active(600);
        CHECK(warnings == 0);
    }
    CHECK(!QFile::exists(DgpuUsage::file()));

    std::vector<qint64> minutes;  // one entry per longAwake
    QString holders;
    DgpuUsage usage(dev.path(), [](const QString &) { return QStringLiteral("ffmpeg"); });
    QObject::connect(&usage, &DgpuUsage::longAwake, [&](qint64 m, const QString &h) { minutes.push_back(m); holders = h; });

    // Seconds on a clock that moves only when the test says so: wall and monotonic time advance together,
    // so no system suspend is seen between samples.
    const qint64 base = 1700000000000;
    auto at = [&](qint64 sec, bool battery, const char *status) {
        setFile("runtime_status", status);
        setFile("runtime_active_time", QByteArray::number(sec * 1000));
        setFile("runtime_suspended_time", QByteArray::number(sec * 1000));
        usage.sample(battery, -1, base + sec * 1000, sec * 1000);
    };

    // Awake on battery from 60 s: nine minutes is not yet a warning, ten is, once, with the wake's holder.
    at(0, true, "suspended");
    for (qint64 s = 60; s <= 600; s += 60) at(s, true, "active");
    CHECK(minutes.empty());
    CHECK(pool->waitForDone(3000));  // the holder scan of the wake finishes on a worker thread
    app.processEvents();
    at(660, true, "active");
    CHECK(minutes.size() == 1 && minutes[0] == 10);
    CHECK(holders == QLatin1String("ffmpeg"));
    for (qint64 s = 720; s <= 1200; s += 60) at(s, true, "active");  // the same stretch: no second warning
    CHECK(minutes.size() == 1);

    // A suspend ends the stretch; the next awake stretch is warned about on its own.
    at(1260, true, "suspended");
    for (qint64 s = 1320; s <= 1920; s += 60) at(s, true, "active");
    CHECK(minutes.size() == 2);

    // Plugged in ends the stretch too: a battery stretch counts from its own start.
    at(1980, false, "active");
    for (qint64 s = 2040; s <= 2580; s += 60) at(s, true, "active");
    CHECK(minutes.size() == 2);
    at(2640, true, "active");
    CHECK(minutes.size() == 3);

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
