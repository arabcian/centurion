// Unit test for Health → Curve stability → Memory test (memtest.cpp). Plain asserts, like sleepadvice_test.cpp.
#include "../src/memtest.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace memtest;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);

    CHECK(availableKib("MemTotal:       32000000 kB\nMemFree:         1000000 kB\nMemAvailable:   20480000 kB\n") == 20480000);
    CHECK(availableKib("MemTotal: 1 kB\n") == -1);

    // 50 % of 20 GiB available for 10 min.
    Plan s = plan(Tool::Stressapptest, 20 * 1024 * 1024, 50, 600, 8 << 20);
    CHECK(s.error.isEmpty() && s.mib == 10240 && !s.clamped);
    CHECK(s.args == (QStringList{"-M", "10240", "-s", "600"}));
    // memtester is held to the memlock limit; the default 8 MiB is too little to start.
    Plan m = plan(Tool::Memtester, 20 * 1024 * 1024, 50, 600, 8 << 20);
    CHECK(m.clamped && m.error == QLatin1String("memlock") && m.args.isEmpty());
    Plan m2 = plan(Tool::Memtester, 20 * 1024 * 1024, 50, 600, qint64(4) << 30);
    CHECK(m2.clamped && m2.mib == 4096 && m2.args == QStringList{"4096M"});
    Plan m3 = plan(Tool::Memtester, 20 * 1024 * 1024, 50, 600, -1);
    CHECK(!m3.clamped && m3.mib == 10240);
    CHECK(plan(Tool::Stressapptest, 100 * 1024, 50, 60, -1).error == QLatin1String("memory"));
    CHECK(!plan(Tool::None, 20 * 1024 * 1024, 50, 60, -1).error.isEmpty());

    // memtester: a FAILURE line fails the run; reaching the deadline without one passes.
    Run r;
    feed(r, Tool::Memtester, QStringLiteral("  Stuck Address       : ok"));
    CHECK(r.errors == 0);
    CHECK(verdict(r, Tool::Memtester, 0, true, true, false, 0) == Verdict::Pass);   // killed by us at the deadline
    CHECK(verdict(r, Tool::Memtester, 0, true, false, true, 0) == Verdict::Incomplete);
    CHECK(verdict(r, Tool::Memtester, 1, false, false, false, 0) == Verdict::Incomplete);  // could not allocate
    CHECK(verdict(r, Tool::Memtester, 0, true, true, false, 1) == Verdict::Fail);    // a machine check during the run
    feed(r, Tool::Memtester, QStringLiteral("  Random Value        : FAILURE: 0x1234 != 0x1235 at offset 0x00ab."));
    CHECK(r.errors == 1 && verdict(r, Tool::Memtester, 0, true, false, true, 0) == Verdict::Fail);
    Run u;
    feed(u, Tool::Memtester, QStringLiteral("insufficient permission.\nTrying again, unlocked:"));
    CHECK(u.unlocked);
    CHECK(verdict(Run{}, Tool::Memtester, 4, false, false, false, 0) == Verdict::Fail);

    // stressapptest: its own Status line decides; no Status line (killed, crashed) is incomplete.
    Run a;
    feed(a, Tool::Stressapptest, QStringLiteral("Stats: Found 0 hardware incidents"));
    feed(a, Tool::Stressapptest, QStringLiteral("Status: PASS - please verify no corrections are recorded in your system log"));
    CHECK(a.statusPass && verdict(a, Tool::Stressapptest, 0, false, false, false, 0) == Verdict::Pass);
    CHECK(verdict(Run{}, Tool::Stressapptest, 0, true, false, false, 0) == Verdict::Incomplete);
    Run b;
    feed(b, Tool::Stressapptest, QStringLiteral("Log: Hardware Error: miscompare on CPU 3(0x8) at 0x7f... : read:0x0 expected:0x1"));
    feed(b, Tool::Stressapptest, QStringLiteral("Stats: Found 3 hardware incidents"));
    feed(b, Tool::Stressapptest, QStringLiteral("Status: FAIL - test discovered HW problems"));
    CHECK(b.errors == 3 && verdict(b, Tool::Stressapptest, 1, false, false, false, 0) == Verdict::Fail);

    // The record keeps the newest KEEP results.
    QTemporaryDir dir;
    qputenv("XDG_STATE_HOME", dir.path().toUtf8());
    CHECK(load().isEmpty());
    for (int i = 0; i < KEEP + 3; ++i) CHECK(store(QJsonObject{{"t", i}}));
    const QJsonArray all = load();
    CHECK(all.size() == KEEP && all.first().toObject().value("t").toInt() == 3 && all.last().toObject().value("t").toInt() == KEEP + 2);

    // A run is on file from its start: the result replaces it, a machine that went down leaves it behind.
    CHECK(store({{"id", 100}, {"boot", "old"}, {"verdict", "running"}}) && store({{"id", 100}, {"verdict", "pass"}}));
    CHECK(load().size() == KEEP && load().last().toObject().value("verdict").toString() == "pass");
    CHECK(settle("new").isEmpty());
    CHECK(store({{"id", 101}, {"boot", "old"}, {"verdict", "running"}}) && settle("new").size() == 1);
    CHECK(load().last().toObject().value("verdict").toString() == "crashed" && settle("new").isEmpty());
    CHECK(store({{"id", 102}, {"boot", "new"}, {"verdict", "running"}}) && settle("new").isEmpty());
    CHECK(load().last().toObject().value("verdict").toString() == "incomplete");

    // A history that is there but cannot be read is not replaced.
    {
        QFile f(stateFile());
        CHECK(f.open(QIODevice::WriteOnly) && f.write("[{\"id\":") == 7);
    }
    CHECK(load().isEmpty() && !store({{"id", 1}, {"verdict", "pass"}}) && settle("x").isEmpty());
    QFile left(stateFile());
    CHECK(left.open(QIODevice::ReadOnly) && left.readAll() == "[{\"id\":");
    left.close();
    CHECK(left.remove() && store({{"id", 1}, {"verdict", "pass"}}) && load().size() == 1);

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    // Review f86c9e9: built-in DRAM pattern test.
    {
        Plan b = plan(Tool::Builtin, 20 * 1024 * 1024, 50, 60, 8 << 20);
        CHECK(b.error.isEmpty() && b.mib == 8192 && b.args == (QStringList{"dram", "8192", "60"}));
        CHECK(plan(Tool::Builtin, 120 * 1024, 90, 60, -1).error == QLatin1String("memory"));  // 108 MiB by percent, but half of available = 60 MiB < MIN_MIB
        Run err;
        feed(err,Tool::Builtin,QStringLiteral("DRAM cache flush: true"));
        feed(err,Tool::Builtin,QStringLiteral("Hardware Error: data pass=2 worker=1 offset=64"));
        feed(err,Tool::Builtin,QStringLiteral("Status: PASS"));
        CHECK(err.flushActive && err.firstIncident.contains("offset=64"));
        CHECK(verdict(err,Tool::Builtin,0,false,false,false,0)==Verdict::Fail);
        Run ok; feed(ok, Tool::Builtin, QStringLiteral("Status: PASS (4 sweeps)"));
        CHECK(verdict(ok, Tool::Builtin, 0, false, false, false, 0) == Verdict::Pass);
        CHECK(verdict(ok, Tool::Builtin, 0, false, false, true, 0) == Verdict::Incomplete);   // cancelled
        CHECK(verdict(ok, Tool::Builtin, 0, false, false, false, 1) == Verdict::Fail);        // MCE
        Run none;  // missing PASS line
        CHECK(verdict(none, Tool::Builtin, 0, false, false, false, 0) == Verdict::Incomplete);
        CHECK(verdict(none, Tool::Builtin, 0, false, true, false, 0) == Verdict::Incomplete); // stopped at deadline
        Run bad; feed(bad, Tool::Builtin, QStringLiteral("Hardware Error: word 12, pass 3"));
        CHECK(bad.errors == 1 && verdict(bad, Tool::Builtin, 1, false, false, false, 0) == Verdict::Fail);
    }
    return failures ? 1 : 0;
}
