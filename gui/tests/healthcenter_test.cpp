// Health Center checks (HC01 … HC55) over fixtures: a fake sysfs / procfs tree and hand-made records.
// No hardware, root or GPU is touched; no real command runs (Sources.commands is filled by hand, and the PipeWire
// sampler runs a fake pw-top).
#include "../src/healthcenter.h"
#include "../src/healthcenter_p.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>
#include <QTranslator>

#include <algorithm>
#include <cstring>
#include <functional>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { qCritical() << "FAILED" << #expr << "line" << __LINE__; return 1; } } while (false)

using diag::Level;
namespace hc = healthcenter;

static bool has(const diag::Report &r, Level l, const QString &needle) {
    for (const diag::Finding &f : r.findings) if (f.level == l && (f.title + f.detail).contains(needle)) return true;
    return false;
}

static void put(const QString &root, const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(root + path).absolutePath());
    QFile f(root + path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        qFatal("Unable to write Health Center fixture");
}

static diagsrc::LogLine line(qint64 t, const QString &boot, quint64 seq, const QString &level, const QString &kind, const QString &title,
                             const QString &text = {}, const QJsonObject &fields = {}) {
    diagsrc::LogLine l;
    l.time = QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    l.boot = boot;
    l.seq = seq;
    l.level = level;
    l.kind = kind;
    l.title = title;
    l.text = text.isEmpty() ? title : text;
    l.fields = fields;
    return l;
}

int main(int argc, char **argv) {
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    qputenv("XDG_DATA_HOME", tmp.path().toUtf8());
    qputenv("XDG_STATE_HOME", tmp.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    QCoreApplication app(argc, argv);
    // A tool's output is kept up to 1 MiB and the rest is read and dropped: 32 MiB of output must not be held
    // (measured first, while the process's peak memory is still low).
    {
        const QString big = tmp.path() + QStringLiteral("/big-output");
        put(QString(), big, "#!/bin/sh\nhead -c 33554432 /dev/zero | tr '\\0' x\n");
        CHECK(QFile::setPermissions(big, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        rusage before{}, after{};
        ::getrusage(RUSAGE_SELF, &before);
        const QString out = hc::command(big, {}, 20000);
        ::getrusage(RUSAGE_SELF, &after);
        CHECK(out.size() == (1 << 20) && out.count(QLatin1Char('x')) == out.size());
#ifndef __SANITIZE_ADDRESS__  // ASan's quarantine keeps the freed read chunks resident: the peak says nothing there
        CHECK(after.ru_maxrss - before.ru_maxrss < 16 * 1024);  // KiB: the whole output would need about 96 MiB
#endif
    }
    const QString root = tmp.path() + QStringLiteral("/root");
    const qint64 now = QDateTime(QDate(2026, 12, 1), QTime(12, 0)).toSecsSinceEpoch();
    const QString bootA = QStringLiteral("aaaaaaaa-1111-2222-3333-444444444444"), bootB = QStringLiteral("bbbbbbbb-1111-2222-3333-444444444444");

    // HC-01: the system pressure ring counts by its valid rows, not by its modification time.
    {
        auto row = [](qint64 seq, qint64 t, const QString &boot) {
            QByteArray r = QJsonDocument(QJsonObject{{"seq", seq}, {"t", t}, {"boot", boot}, {"psi", 1}}).toJson(QJsonDocument::Compact);
            r = r.leftJustified(511, ' ');
            return r + '\n';
        };
        QByteArray ring = row(0, now - 5, bootA) + row(1, now - 1, bootB) + QByteArray(511, 'x') + '\n' + row(7, now - 2, bootA);
        auto rows = hc::pressureRows(ring, bootA, now);
        CHECK(rows.size() == 1 && rows.lastKey() == now - 5);           // other boot, garbage and a wrong slot are left out
        CHECK(hc::pressureRows(ring, bootB, now).lastKey() == now - 1);
        CHECK(hc::pressureRows(row(0, now + 60, bootA), bootA, now).isEmpty());  // from the future
        CHECK(hc::pressureRows(row(0, now - 7 * 3600, bootA), bootA, now).isEmpty());
        CHECK(hc::pressureRows(ring, QString(), now).isEmpty());
    }

    // The fast freshness check agrees with the full scan: wrap-around 2159 → 0, an older boot,
    // rows in the wrong slot, future rows and the 30 / 31 s boundary.
    {
        constexpr qsizetype slots = 2160;
        auto row = [](qint64 seq, qint64 t, const QString &boot) {
            QByteArray r = QJsonDocument(QJsonObject{{"seq", seq}, {"t", t}, {"boot", boot}, {"psi", 1}}).toJson(QJsonDocument::Compact);
            return r.leftJustified(511, ' ') + '\n';
        };
        const auto full = [](const QByteArray &ring, const QString &boot, qint64 at) {
            const auto rows = hc::pressureRows(ring, boot, at);
            return !rows.isEmpty() && at - rows.lastKey() <= 30;
        };
        // seq 0 … last written every 10 s, newest at `newest`; slot = seq % slots.
        const auto build = [&](qint64 last, qint64 newest, const QString &boot) {
            QByteArray ring(qsizetype(std::min<qint64>(last + 1, slots)) * 512, ' ');
            for (qint64 seq = std::max<qint64>(0, last - slots + 1); seq <= last; ++seq)
                ring.replace((seq % slots) * 512, 512, row(seq, newest - (last - seq) * 10, boot));
            return ring;
        };
        int cases = 0;
        for (const qint64 last : {qint64(5), qint64(slots - 1), qint64(slots), qint64(slots + 1), qint64(3 * slots + 17)}) {
            auto ring = build(last, now, bootA);
            for (const qint64 age : {0, 1, 29, 30, 31, 45, 7 * 3600}) {
                CHECK(hc::pressureFresh(ring, bootA, now + age) == full(ring, bootA, now + age));
                CHECK(hc::pressureFresh(ring, bootA, now + age) == (age <= 30));
                ++cases;
            }
            CHECK(!hc::pressureFresh(ring, bootB, now) && !full(ring, bootB, now));     // previous boot only
            CHECK(!hc::pressureFresh(ring, bootA, now - 7 * 3600) && !full(ring, bootA, now - 7 * 3600)); // all rows in the future
            // The newest row in the wrong slot is ignored by both.
            const qsizetype slot = last % slots, other = (slot + 1) % (ring.size() / 512);
            if (other != slot) {
                auto moved = ring;
                moved.replace(other * 512, 512, row(last, now, bootA));
                moved.replace(slot * 512, 512, row(last + 7, now, bootA));
                for (const qint64 age : {0, 10, 30, 31, 41})
                    CHECK(hc::pressureFresh(moved, bootA, now + age) == full(moved, bootA, now + age));
            }
            cases += 2;
        }
        // Random rings and a moving hint: the verdict never differs from the full scan.
        quint32 seed = 12345;
        const auto rnd = [&seed](quint32 n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
        for (int i = 0; i < 400; ++i) {
            const qint64 last = rnd(3 * slots);
            auto ring = build(last, now, rnd(4) ? bootA : bootB);
            for (int k = 0; k < 6; ++k) {
                const qsizetype slot = rnd(ring.size() / 512);
                ring.replace(slot * 512, 512, row(rnd(3) ? qint64(slot + slots * rnd(3)) : qint64(rnd(9000)),
                                                  now - 60 + rnd(120), rnd(2) ? bootA : bootB));
            }
            const qint64 at = now + qint64(rnd(80)) - 20;
            CHECK(hc::pressureFresh(ring, bootA, at) == full(ring, bootA, at));
            ++cases;
        }
        // 60 successive ten-second polls with the producer one slot ahead each time.
        QElapsedTimer clock;
        qint64 fastNs = 0, fullNs = 0;
        for (int poll = 0; poll < 60; ++poll) {
            const auto ring = build(slots + poll, now + poll * 10, bootA);
            clock.start();
            const bool fast = hc::pressureFresh(ring, bootA, now + poll * 10 + 5);
            fastNs += clock.nsecsElapsed();
            clock.start();
            const bool all = full(ring, bootA, now + poll * 10 + 5);
            fullNs += clock.nsecsElapsed();
            CHECK(fast && all);
        }
        qInfo().noquote() << QStringLiteral("pressure freshness: %1 cases agree; 60 polls fast %2 µs, full %3 µs")
                                 .arg(cases).arg(fastNs / 1000).arg(fullNs / 1000);
    }

    // Every registered check builds a report with its own code from empty sources, and never says "no problem"
    // where nothing could be read: a smoke test over the whole registry.
    hc::Sources empty;
    empty.now = now;
    empty.root = root;
    empty.currentBoot = bootA;
    QStringList seen;
    for (const hc::Feature &f : hc::features()) {
        const QString code = QLatin1String(f.code);
        CHECK(!seen.contains(code));
        seen << code;
        const diag::Report r = hc::report(code, empty);
        if (r.code != code || r.findings.isEmpty()) { qCritical() << "FAILED report" << code; return 1; }
    }
    CHECK(seen.size() == 50);  // 55 proposals: 8, 48, 49, 50 and 54 are behaviours, not reports
    CHECK(hc::report(QStringLiteral("HC99"), empty).code.isEmpty());
    CHECK(hc::opsFor(QStringLiteral("HC03")) == QStringList{QStringLiteral("boots")});
    CHECK(hc::opsFor(QStringLiteral("HC07")).isEmpty());

    // Feature 9: grades.
    CHECK(hc::evidenceStrength(1.0, 10, 3, true, true).grade == QStringLiteral("Strong"));
    CHECK(hc::evidenceStrength(0.2, 1, 3600, false, false).grade == QStringLiteral("Weak"));

    // Configuration differences: scalars and lists as sets; "t" and "boot" are not settings.
    {
        const QJsonObject a{{"kernel", "6.17.1"}, {"pci", QJsonArray{"10de:28e0", "8086:7a70"}}, {"t", 1}};
        const QJsonObject b{{"kernel", "6.18.0"}, {"pci", QJsonArray{"8086:7a70", "10ec:8168"}}, {"t", 2}, {"boot", "x"}};
        const QStringList d = hc::configDiff(a, b);
        CHECK(d.size() == 2);
        CHECK(d.join(QLatin1Char('\n')).contains(QStringLiteral("6.17.1 → 6.18.0")));
        CHECK(d.join(QLatin1Char('\n')).contains(QStringLiteral("added 10ec:8168")));
        CHECK(d.join(QLatin1Char('\n')).contains(QStringLiteral("removed 10de:28e0")));
        CHECK(hc::configDiff(a, a).isEmpty());
    }

    // Least squares.
    {
        double s = 0, i = 0;
        CHECK(hc::linearFit({{0, 1}, {1, 3}, {2, 5}}, &s, &i) && std::abs(s - 2) < 1e-9 && std::abs(i - 1) < 1e-9);
        CHECK(!hc::linearFit({{1, 1}, {1, 2}, {1, 3}}, &s, &i));
        CHECK(!hc::linearFit({{0, 1}, {1, 2}}, &s, &i));
    }

    // Feature 49: related alerts are summed up inside the window; a higher severity is shown at once.
    {
        hc::AlertState st;
        CHECK(hc::alertDue(st, QStringLiteral("k"), 1, 1000));
        CHECK(!hc::alertDue(st, QStringLiteral("k"), 1, 1100));
        CHECK(!hc::alertDue(st, QStringLiteral("k"), 0, 1150));
        CHECK(st.suppressed == 2);
        CHECK(hc::alertDue(st, QStringLiteral("k"), 2, 1200));
        CHECK(!hc::alertDue(st, QStringLiteral("k"), 2, 1300));
        CHECK(hc::alertDue(st, QStringLiteral("k"), 1, 1200 + 301));
    }

    // Feature 1: a D3cold failure followed by a lost GPU in one boot, two minutes apart: one group, explained.
    hc::Sources src = empty;
    src.events << line(now - 3600, bootA, 1, QStringLiteral("error"), QStringLiteral("d3cold"), QStringLiteral("dGPU failed to leave D3cold"))
               << line(now - 3590, bootA, 2, QStringLiteral("critical"), QStringLiteral("xid"), QStringLiteral("Xid 79: GPU has fallen off the bus"),
                       QStringLiteral("NVRM: Xid (PCI:0000:01:00): 79, pid=1234, name=Xorg, GPU has fallen off the bus."), QJsonObject{{"code", 79}, {"pci", "0000:01:00"}})
               << line(now - 1800, bootB, 3, QStringLiteral("critical"), QStringLiteral("xid"), QStringLiteral("Xid 79: GPU has fallen off the bus"),
                       QStringLiteral("NVRM: Xid (PCI:0000:01:00): 79, pid=999, name=kwin_wayland, GPU has fallen off the bus."), QJsonObject{{"code", 79}, {"pci", "0000:01:00"}});
    {
        const auto cl = hc::clusters(src.events, 120);
        CHECK(cl.size() == 2);
        CHECK(cl.first().lines.size() == 2);
        const diag::Report r = hc::report(QStringLiteral("HC01"), src);
        CHECK(has(r, Level::Attention, QStringLiteral("D3cold")));
    }

    // Feature 7: the two Xid 79 lines differ only in pid and process name: one family. Feature 3: in two boots.
    {
        const diag::Report fam = hc::report(QStringLiteral("HC07"), src);
        CHECK(!fam.tables.isEmpty() && fam.tables.first().rows.size() == 2);
        src.bootsFetched = true;
        src.boots = QJsonArray{QJsonObject{{"boot", bootA}, {"start", double(now - 7200)}, {"duration", 3600.0}, {"state", "unclean"}},
                               QJsonObject{{"boot", bootB}, {"start", double(now - 3000)}, {"duration", 1500.0}, {"state", "running"}}};
        const diag::Report rec = hc::report(QStringLiteral("HC03"), src);
        CHECK(has(rec, Level::Attention, QStringLiteral("2 boots")));
        // Feature 12: both losses are recovery episodes that ended with the GPU lost.
        CHECK(has(hc::report(QStringLiteral("HC12"), src), Level::Attention, QStringLiteral("2 episode")));
    }

    // Feature 46/50: the unified view and its report carry the raw record and the note.
    {
        src.notes.insert(src.events.at(1).key(), QJsonObject{{"status", "Investigating"}, {"note", "reseated the GPU"}});
        const QString text = hc::unifiedIncident(src.events.at(1), src);
        CHECK(text.contains(QStringLiteral("fallen off the bus")) && text.contains(QStringLiteral("reseated the GPU")));
        const diag::Report r = hc::incidentExport(src.events.at(1), src);
        CHECK(r.code == QStringLiteral("HC50") && r.raw == text);
    }

    // Feature 6: a fix recorded before the second loss did not stop it.
    {
        hc::Sources f = src;
        f.current = QJsonObject{{"kernel", "6.18.0"}};
        f.notes = QJsonObject{{f.events.at(1).key(), QJsonObject{{"status", "Resolved"}, {"verify", QJsonObject{{"t", double(now - 2400)}, {"kernel", "6.18.0"}}}}}};
        CHECK(has(hc::report(QStringLiteral("HC06"), f), Level::Attention, QStringLiteral("seen again 1 time")));
        f.notes = QJsonObject{{f.events.at(1).key(), QJsonObject{{"status", "Monitoring"}, {"verify", QJsonObject{{"t", double(now - 1000)}, {"kernel", "6.17.0"}}}}}};
        CHECK(has(hc::report(QStringLiteral("HC06"), f), Level::Review, QStringLiteral("no longer in effect")));
    }

    // Feature 4: a reference that differs from now, with faults since.
    {
        hc::Sources f = src;
        f.stores.insert(QStringLiteral("stable-reference"), QJsonObject{{"t", double(now - 86400)}, {"kernel", "6.17.0"}, {"governor", "powersave"}});
        f.current = QJsonObject{{"kernel", "6.18.0"}, {"governor", "powersave"}, {"epp", "performance"}};
        const diag::Report r = hc::report(QStringLiteral("HC04"), f);
        CHECK(has(r, Level::Review, QStringLiteral("1 setting(s) differ")) || has(r, Level::Review, QStringLiteral("differ")));
        CHECK(r.tables.first().rows.size() == 1);  // "epp" is not in the reference: not compared
    }

    // Feature 5: a fake tree with a CPU sensor but no fan, no RAPL, no PSI.
    {
        put(root, QStringLiteral("/sys/class/hwmon/hwmon0/name"), "k10temp\n");
        put(root, QStringLiteral("/sys/class/hwmon/hwmon0/temp1_input"), "45000\n");
        put(root, QStringLiteral("/proc/sys/kernel/dmesg_restrict"), "0\n");
        hc::Sources c = empty;
        c.stores.insert(QStringLiteral("monitor"), QJsonObject{{"kernel_ok", true}});
        const hc::Coverage cov = hc::coverage(c);
        CHECK(cov.total >= 10 && cov.running >= 2 && cov.blocked.contains(QStringLiteral("Fan speed")) && !cov.blocked.contains(QStringLiteral("CPU temperature")));
        CHECK(!cov.blocked.contains(QStringLiteral("Boot history")));  // not requested here
        CHECK(has(hc::report(QStringLiteral("HC05"), c), Level::Unknown, QStringLiteral("checks can run")));
        CHECK(hc::overviewLine(c).contains(QStringLiteral("Diagnostic coverage")));
    }

    // Feature 44: an impossible reading is flagged; a frozen CPU sensor under changing power too.
    {
        put(root, QStringLiteral("/sys/class/hwmon/hwmon1/name"), "acpitz\n");
        put(root, QStringLiteral("/sys/class/hwmon/hwmon1/temp1_input"), "200000\n");
        hc::Sources s = empty;
        QJsonArray samples;
        for (int i = 0; i < 80; ++i) samples.append(QJsonObject{{"t", double(now - 800 + i * 10)}, {"cpu_c", 55.0}, {"pkg_w", 5.0 + (i % 2) * 30}});
        s.flight = QJsonObject{{"boot", bootA}, {"interval", 10}, {"samples", samples}};
        const diag::Report r = hc::report(QStringLiteral("HC44"), s);
        CHECK(has(r, Level::Review, QStringLiteral("impossible")));
        CHECK(has(r, Level::Review, QStringLiteral("cpu_c stayed at one value")));
    }

    // Sensor reliability: nothing read is not healthy, every stretch counts, a missing power reading is not 0 W.
    {
        hc::Sources none = empty;
        none.root = tmp.path() + QStringLiteral("/no-sensors");
        const auto check = [&](const QJsonArray &samples) {
            hc::Sources s = none;
            s.flight = QJsonObject{{"boot", bootA}, {"interval", 10}, {"samples", samples}};
            return hc::report(QStringLiteral("HC44"), s);
        };
        const auto sample = [](double temp, const QJsonValue &watts) {
            QJsonObject o{{"cpu_c", temp}};
            if (!watts.isUndefined()) o.insert(QStringLiteral("pkg_w"), watts);
            return o;
        };
        const QString frozen = QStringLiteral("cpu_c stayed at one value for 60 samples while package power moved by 20 W");
        const auto empty_ = check({});
        CHECK(has(empty_, Level::Unknown, QStringLiteral("No temperature sensor could be read")) && !has(empty_, Level::Ok, QString()));
        QJsonArray samples;
        for (int i = 0; i < 60; ++i) samples.append(sample(55, i % 2 ? 30 : 10));
        CHECK(has(check(samples), Level::Review, frozen));
        for (int i = 0; i < 61; ++i) samples.append(sample(60, 20));
        CHECK(has(check(samples), Level::Review, frozen));   // a longer steady stretch does not hide it
        samples = {};
        for (int i = 0; i < 60; ++i) samples.append(sample(55, 20));
        CHECK(has(check(samples), Level::Ok, QStringLiteral("plausible")));
        for (const QJsonValue &missing : {QJsonValue(QJsonValue::Undefined), QJsonValue()}) {
            samples.replace(0, sample(55, missing));
            const auto r = check(samples);
            CHECK(r.findings.size() == 1 && has(r, Level::Unknown, QStringLiteral("package power is missing in 1 of them")));
        }
    }

    // GPU power states: unreadable counters, one failure in both logs, and another device's failure.
    {
        hc::Sources s = empty;
        s.root = tmp.path() + QStringLiteral("/gpu-power");
        const QString gpu = QStringLiteral("/sys/bus/pci/devices/0000:01:00.0");
        put(s.root, gpu + QStringLiteral("/class"), "0x030000\n");
        put(s.root, QStringLiteral("/sys/bus/pci/devices/0000:02:00.0/class"), "0x010802\n");
        const auto r = hc::report(QStringLiteral("HC14"), s);
        CHECK(r.tables.first().rows.size() == 1 && r.tables.first().rows.first().mid(3, 3) == QStringList(3, QStringLiteral("—")));
        put(s.root, gpu + QStringLiteral("/power/runtime_active_time"), "60000\n");
        CHECK(hc::report(QStringLiteral("HC14"), s).tables.first().rows.first().at(3) != QStringLiteral("—"));

        const auto failure = [&](const QString &device, quint64 seq, const QString &boot, bool event) {
            const QString text = device + QStringLiteral(": Unable to change power state from D3cold to D0, device inaccessible");
            (event ? s.events : s.kernel) << line(now, boot, seq, QStringLiteral("critical"), event ? QStringLiteral("d3cold") : QString(), QStringLiteral("D3cold"), text);
        };
        for (const bool event : {true, false}) failure(QStringLiteral("nvme 0000:02:00.0"), 5, bootA, event);
        CHECK(has(hc::report(QStringLiteral("HC14"), s), Level::Ok, QStringLiteral("No failed power transition")));
        failure(QStringLiteral("vfio-pci 0000:01:00.0"), 6, bootA, true);
        failure(QStringLiteral("vfio-pci 0000:01:00.0"), 6, bootA.left(8), false);   // the short form of the same boot
        CHECK(has(hc::report(QStringLiteral("HC14"), s), Level::Review, QStringLiteral("1 failed or slow")));
        failure(QStringLiteral("vfio-pci 0000:01:00.0"), 6, bootB, false);           // the same number in another boot
        failure(QStringLiteral("nvidia 0000:03:00.0"), 7, bootA, false);             // a GPU that is gone now
        CHECK(has(hc::report(QStringLiteral("HC14"), s), Level::Review, QStringLiteral("3 failed or slow")));
    }

    // Feature 26: 2 GiB a day on a 100 GiB disk with 10 GiB left: about 5 days.
    {
        hc::Sources s = empty;
        QJsonArray samples;
        const double gib = 1073741824.0;
        for (int i = 0; i < 8; ++i)
            samples.append(QJsonObject{{"t", double(now - (7 - i) * 86400)}, {"fs", QJsonArray{QJsonObject{{"mount", "/"}, {"size", 100 * gib}, {"used", (76 + 2 * i) * gib}}}}});
        s.stores.insert(QStringLiteral("fs-usage"), QJsonObject{{"samples", samples}});
        CHECK(has(hc::report(QStringLiteral("HC26"), s), Level::Attention, QStringLiteral("about 5 days")));
    }

    // Feature 23: a process growing 100 MiB an hour for 12 hours; a restarted one (new start time) is another series.
    {
        hc::Sources s = empty;
        QJsonArray samples;
        for (int i = 0; i < 72; ++i)
            samples.append(QJsonObject{{"t", double(now - (71 - i) * 600)}, {"boot", "aaaaaaaa"},
                                       {"procs", QJsonArray{QJsonObject{{"pid", 42}, {"start", 100}, {"comm", "leaky"}, {"rss_kb", double(200 + i * 1000 / 6) * 1024}},
                                                            QJsonObject{{"pid", 43}, {"start", i < 36 ? 100 : 5000}, {"comm", "steady"}, {"rss_kb", 300.0 * 1024}}}}});
        s.stores.insert(QStringLiteral("rss-history"), QJsonObject{{"samples", samples}});
        const diag::Report r = hc::report(QStringLiteral("HC23"), s);
        CHECK(has(r, Level::Review, QStringLiteral("leaky grew")));
        CHECK(!has(r, Level::Review, QStringLiteral("steady")));
    }

    // Feature 23: a reused PID with a new start time is a new process. Joined, the two halves would read as
    // 12 hours of steady growth; each half alone is shorter than the 6-hour minimum.
    {
        hc::Sources s = empty;
        QJsonArray samples;
        for (int i = 0; i < 72; ++i)
            samples.append(QJsonObject{{"t", double(now - (71 - i) * 600)}, {"boot", "aaaaaaaa"},
                                       {"procs", QJsonArray{QJsonObject{{"pid", 44}, {"start", i < 36 ? 100 : 5000}, {"comm", "reused"},
                                                                        {"rss_kb", double(200 + i * 1000 / 6) * 1024}}}}});
        s.stores.insert(QStringLiteral("rss-history"), QJsonObject{{"samples", samples}});
        const diag::Report r = hc::report(QStringLiteral("HC23"), s);
        CHECK(!has(r, Level::Review, QStringLiteral("reused")));
        CHECK(r.tables.first().rows.isEmpty());
    }

    // Feature 23 sampler: a /proc entry whose stat cannot be read (another user's process under hidepid, or one
    // that exited) is skipped; the command name may contain ") " and the start time tells reused PIDs apart.
    {
        const QString proc = tmp.path() + QStringLiteral("/proc23");
        const auto stat = [](int pid, const QByteArray &comm, qint64 start, qint64 rssPages) {
            QByteArray fields = "S";
            for (int field = 4; field <= 24; ++field)
                fields += ' ' + QByteArray::number(field == 22 ? start : field == 24 ? rssPages : 0);
            return QByteArray::number(pid) + " (" + comm + ") " + fields + " 0 0\n";
        };
        put(proc, QStringLiteral("/proc/100/stat"), stat(100, "plain", 1234, 2560));
        put(proc, QStringLiteral("/proc/101/status"), "Name:\tother\n");  // a directory without a readable stat
        put(proc, QStringLiteral("/proc/102/stat"), stat(102, "odd) name", 777, 512));
        put(proc, QStringLiteral("/proc/self/stat"), stat(100, "plain", 1234, 2560));
        const qint64 pageKiB = std::max<qint64>(1, ::sysconf(_SC_PAGESIZE) / 1024);
        const QJsonArray p = hc::processSample(proc, 10);
        CHECK(p.size() == 2);
        CHECK(p.at(0).toObject().value(QStringLiteral("pid")).toInteger() == 100);
        CHECK(p.at(0).toObject().value(QStringLiteral("start")).toInteger() == 1234);
        CHECK(p.at(0).toObject().value(QStringLiteral("rss_kb")).toInteger() == 2560 * pageKiB);
        CHECK(p.at(1).toObject().value(QStringLiteral("comm")).toString() == QStringLiteral("odd) name"));
        CHECK(p.at(1).toObject().value(QStringLiteral("start")).toInteger() == 777);

        // The window and centurion-health-collector share rss-history: a lock, and one sample per 9 minutes.
        const QString path = hc::storePath(QStringLiteral("rss-history"));
        QFile::remove(path);
        const auto count = [] { return hc::loadStore(QStringLiteral("rss-history")).value(QStringLiteral("samples")).toArray().size(); };
        CHECK(hc::collectInBackground() && hc::setCollectInBackground(false) && !hc::collectInBackground() && hc::setCollectInBackground(true));
        CHECK(!hc::sampleProcesses(QString(), now, proc));
        CHECK(hc::sampleProcesses(bootA, now, proc) && hc::deleteCollected().isEmpty() && !QFileInfo::exists(hc::storePath("rss-history")));
        CHECK(hc::sampleProcesses(bootA, now, proc) && count() == 1);
        const QJsonObject first = hc::loadStore(QStringLiteral("rss-history")).value(QStringLiteral("samples")).toArray().first().toObject();
        CHECK(first.value(QStringLiteral("t")).toInteger() == now && first.value(QStringLiteral("boot")).toString() == bootA.left(8));
        CHECK(first.value(QStringLiteral("procs")).toArray() == p);
        CHECK(!hc::sampleProcesses(bootA, now + 300, proc) && count() == 1);   // the other writer's sample is recent
        CHECK(hc::sampleProcesses(bootA, now + hc::PROCESS_SAMPLE_SPACING_S, proc) && count() == 2);
        CHECK(hc::sampleProcesses(bootB, now + hc::PROCESS_SAMPLE_SPACING_S + 1, proc) && count() == 3);  // a new boot
        CHECK(hc::sampleProcesses(bootB, now - 3600, proc) && count() == 4);   // the clock went back: not a recent sample
        {
            QLockFile held(path + QStringLiteral(".lock"));
            CHECK(held.tryLock());
            CHECK(!hc::sampleProcesses(bootB, now + 7200, proc) && count() == 4);
        }
        CHECK(hc::sampleProcesses(bootB, now + 7200, proc) && count() == 5);
        put(QString(), path, "{ not json");
        CHECK(!hc::sampleProcesses(bootB, now + 9000, proc));
        QFile damaged(path);
        CHECK(damaged.open(QIODevice::ReadOnly) && damaged.readAll() == "{ not json");
        QFile::remove(path);
    }

    // Feature 21: a system-wide kill and a cgroup kill told apart.
    {
        hc::Sources s = empty;
        s.kernel << line(now - 100, bootA, 0, QStringLiteral("error"), QStringLiteral("kernel"), QString(),
                         QStringLiteral("oom-kill:constraint=CONSTRAINT_NONE,nodemask=(null),cpuset=/,mems_allowed=0,global_oom,task_memcg=/user.slice,task=firefox,pid=4242,uid=1000"))
                 << line(now - 100, bootA, 0, QStringLiteral("error"), QStringLiteral("kernel"), QString(),
                         QStringLiteral("Out of memory: Killed process 4242 (firefox) total-vm:9000kB, anon-rss:2048000kB, file-rss:0kB"))
                 << line(now - 50, bootA, 0, QStringLiteral("error"), QStringLiteral("kernel"), QString(),
                         QStringLiteral("Memory cgroup out of memory: Killed process 777 (node) total-vm:100kB, anon-rss:512000kB, file-rss:0kB"));
        const diag::Report r = hc::report(QStringLiteral("HC21"), s);
        CHECK(has(r, Level::Review, QStringLiteral("whole system ran out of memory 1 time")));
        CHECK(has(r, Level::Info, QStringLiteral("1 kill(s) were a cgroup")));
    }

    // Userspace OOM actions are separate from kernel kills and dry runs.
    {
        hc::Sources s = empty;
        s.commands.insert(QStringLiteral("oom-journal"),
            QStringLiteral(R"({"SYSLOG_IDENTIFIER":"systemd-oomd","MESSAGE":"Killed /user.slice/app.scope due to memory pressure for /user.slice"})" "\n"
                           R"({"SYSLOG_IDENTIFIER":"systemd-oomd","MESSAGE":"Dry run: would have killed /other.scope"})"));
        s.commands.insert(QStringLiteral("oom-earlyoom"),
            QStringLiteral(R"(Dec 15 06:32:42 host earlyoom[11]: sending SIGTERM to process 432 uid 1000 "firefox": oom_score 1, oom_score_adj 0, VmRSS 400 MiB)"));
        const auto r = hc::report(QStringLiteral("HC21"), s);
        CHECK(r.tables.first().rows.size() == 2);
        CHECK(has(r, Level::Review, QStringLiteral("2 memory pressure action")));
        CHECK(has(r, Level::Unknown, QStringLiteral("No readable kernel log")));
    }

    // 48h review 10: a journal that could not be read, or not whole, is told apart from a clean one.
    if (QTemporaryDir bin; bin.isValid()) {
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", bin.path().toUtf8() + ':' + path);
        const auto oom = [&](const char *script) {
            QFile file(bin.filePath(QStringLiteral("journalctl")));
            if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray("#!/bin/sh\n") + script) <= 0
                || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) qFatal("journalctl fixture");
            file.close();
            hc::Sources s = empty;
            s.kernel << line(now - 100, bootA, 0, QStringLiteral("info"), QStringLiteral("kernel"), QString(), QStringLiteral("usb 1-1: new device"));
            hc::readCommands(QStringLiteral("HC21"), s);
            return s;
        };
        const QString access = QStringLiteral("oom-journal-access"), journal = QStringLiteral("oom-journal");
        // This user may or may not read the journal here; a failed read only shows where they may.
        const auto clean = oom("exit 0\n");
        const bool readable = clean.commands.value(access) == QStringLiteral("yes");
        CHECK(clean.commands.value(journal).isEmpty());
        if (readable) CHECK(has(hc::report(QStringLiteral("HC21"), clean), Level::Ok, QStringLiteral("No out-of-memory kill")));
        const char *kill = R"(echo '{"SYSLOG_IDENTIFIER":"systemd-oomd","MESSAGE":"Killed /user.slice/app.scope due to memory pressure"}')" "\n";
        const auto killed = oom(kill);
        CHECK(has(hc::report(QStringLiteral("HC21"), killed), Level::Review, QStringLiteral("1 memory pressure action")));
        for (const QByteArray &script : {QByteArray("exit 1\n"), QByteArray("exec sleep 30\n"), QByteArray(kill) + "head -c 1200000 /dev/zero | tr '\\0' '\\n'\n"}) {
            const auto s = oom(script.constData());
            const auto r = hc::report(QStringLiteral("HC21"), s);
            CHECK(s.commands.value(access) == (readable ? QStringLiteral("read-failed") : clean.commands.value(access)));
            CHECK(!has(r, Level::Ok, QStringLiteral("No out-of-memory kill")) && r.verdict() != Level::Ok);
            // What was read before the cut still counts.
            CHECK(has(r, Level::Review, QStringLiteral("1 memory pressure action")) == script.startsWith(kill));
        }
        // The kernel log and the earlyoom log are read on their own.
        auto both = oom("exit 1\n");
        both.commands.insert(QStringLiteral("oom-earlyoom"), QStringLiteral(R"(Dec 15 06:32:42 host earlyoom[11]: sending SIGTERM to process 432 uid 1000 "firefox": oom_score 1, oom_score_adj 0, VmRSS 400 MiB)"));
        both.kernel << line(now - 100, bootA, 0, QStringLiteral("error"), QStringLiteral("kernel"), QString(),
                            QStringLiteral("Out of memory: Killed process 4242 (firefox) total-vm:9000kB, anon-rss:2048000kB, file-rss:0kB"));
        const auto r = hc::report(QStringLiteral("HC21"), both);
        CHECK(has(r, Level::Review, QStringLiteral("whole system ran out of memory 1 time")) && has(r, Level::Review, QStringLiteral("1 memory pressure action")));
        qputenv("PATH", path);
    }

    // HC-11: a journal this user cannot read is not a clean one. Only a readable journal and a quiet
    // kernel log give "No out-of-memory kill"; otherwise the report says what could not be checked.
    {
        hc::Sources s = empty;
        s.kernel << line(now - 100, bootA, 0, QStringLiteral("info"), QStringLiteral("kernel"), QString(), QStringLiteral("usb 1-1: new device"));
        const auto oom = [&](const QString &access) {
            if (access.isNull()) s.commands.remove(QStringLiteral("oom-journal-access"));
            else s.commands.insert(QStringLiteral("oom-journal-access"), access);
            return hc::report(QStringLiteral("HC21"), s);
        };
        diag::Report r = oom(QStringLiteral("yes"));
        CHECK(has(r, Level::Ok, QStringLiteral("No out-of-memory kill")) && !has(r, Level::Unknown, QStringLiteral("could not be checked")) && r.verdict() == Level::Ok);
        r = oom(QStringLiteral("no-permission"));
        CHECK(!has(r, Level::Ok, QStringLiteral("No out-of-memory kill")) && has(r, Level::Unknown, QStringLiteral("systemd-journal, adm or wheel")) && r.verdict() == Level::Unknown);
        r = oom(QStringLiteral("no-journalctl"));
        CHECK(!has(r, Level::Ok, QStringLiteral("No out-of-memory kill")) && has(r, Level::Unknown, QStringLiteral("journalctl is not installed")));
        r = oom(QString());
        CHECK(!has(r, Level::Ok, QStringLiteral("No out-of-memory kill")) && has(r, Level::Unknown, QStringLiteral("could not be checked")));
        // A kill found in the kernel log still counts when the journal is hidden.
        s.kernel << line(now - 50, bootA, 0, QStringLiteral("error"), QStringLiteral("kernel"), QString(),
                         QStringLiteral("Out of memory: Killed process 4242 (firefox) total-vm:9000kB, anon-rss:2048000kB, file-rss:0kB"));
        r = oom(QStringLiteral("no-permission"));
        CHECK(has(r, Level::Review, QStringLiteral("whole system ran out of memory 1 time")) && has(r, Level::Unknown, QStringLiteral("could not be checked")));
    }

    // Feature 13: a driver lost and a link that trained down after sleep.
    {
        const QJsonObject before{{"pci", QJsonObject{{"0000:01:00.0", QJsonObject{{"driver", "nvidia"}, {"link", "16.0 GT/s PCIe x8"}, {"id", "10de:28e0"}}},
                                                     {"0000:02:00.0", QJsonObject{{"driver", "nvme"}, {"id", "144d:a80a"}}}}}};
        const QJsonObject after{{"pci", QJsonObject{{"0000:01:00.0", QJsonObject{{"driver", "nvidia"}, {"link", "2.5 GT/s PCIe x8"}, {"id", "10de:28e0"}}},
                                                    {"0000:02:00.0", QJsonObject{{"driver", ""}, {"id", "144d:a80a"}}}}}};
        const QStringList d = hc::sleepDiff(before, after);
        CHECK(d.size() == 2);
        CHECK(hc::limitsDiff(QJsonObject{{"profile", "balanced"}}, QJsonObject{{"profile", "performance"}}).size() == 1);
    }

    // Feature 15: a holder that wakes the dGPU every 10 minutes is a regular repeat.
    {
        hc::Sources s = empty;
        QJsonArray wakes;
        for (int i = 0; i < 6; ++i) wakes.append(QJsonObject{{"t", double(now - i * 600)}, {"holders", "conky"}});
        wakes.append(QJsonObject{{"t", double(now - 50000)}, {"holders", ""}});
        s.stores.insert(QStringLiteral("dgpu"), QJsonObject{{"wakes", wakes}});
        CHECK(has(hc::report(QStringLiteral("HC15"), s), Level::Review, QStringLiteral("conky wakes the dGPU regularly")));
    }

    // Feature 42: a gauge jump is left out of the trend.
    {
        hc::Sources s = empty;
        QJsonArray cap;
        for (int i = 0; i < 30; ++i)
            cap.append(QJsonObject{{"d", QDate(2026, 10, 1).addDays(i).toString(Qt::ISODate)}, {"full", i == 15 ? 50.0 : 60.0 - i * 0.01}, {"design", 70.0}});
        s.stores.insert(QStringLiteral("battery"), QJsonObject{{"capacity", cap}});
        const diag::Report r = hc::report(QStringLiteral("HC42"), s);
        CHECK(has(r, Level::Info, QStringLiteral("sudden jump")));
        // A single outlier: only it is left out (the reading after it, back at the old level, is in the trend).
        CHECK(r.tables.first().rows.size() == 1);
        CHECK(has(r, Level::Info, QStringLiteral("29 readings")) || has(r, Level::Ok, QStringLiteral("29 readings")));
        // A step the next readings confirm: one jump, and the trend goes on from the new level.
        QJsonArray step;
        for (int i = 0; i < 30; ++i)
            step.append(QJsonObject{{"d", QDate(2026, 10, 1).addDays(i).toString(Qt::ISODate)}, {"full", i < 15 ? 60.0 : 55.0}, {"design", 70.0}});
        s.stores.insert(QStringLiteral("battery"), QJsonObject{{"capacity", step}});
        const diag::Report st = hc::report(QStringLiteral("HC42"), s);
        CHECK(st.tables.first().rows.size() == 1 && (has(st, Level::Info, QStringLiteral("29 readings")) || has(st, Level::Ok, QStringLiteral("29 readings"))));
    }

    // Feature 43: deep sleep drains less than s2idle with the dGPU awake.
    {
        hc::Sources s = empty;
        for (int i = 0; i < 3; ++i) {
            s.sleeps << QJsonObject{{"start", double(now - 100000 + i * 20000)}, {"end", double(now - 100000 + i * 20000 + 8 * 3600)}, {"mode", "deep"},
                                    {"energy_before", 60.0}, {"energy_after", 59.0}, {"full", 60.0}, {"dgpu_before", "suspended"}, {"status_before", "Discharging"},
                                    {"connected_devices", QJsonArray{}}};
            s.sleeps << QJsonObject{{"start", double(now - 40000 + i * 9000)}, {"end", double(now - 40000 + i * 9000 + 8 * 3600)}, {"mode", "s2idle"},
                                    {"energy_before", 60.0}, {"energy_after", 48.0}, {"full", 60.0}, {"dgpu_before", "active"}, {"status_before", "Discharging"},
                                    {"connected_devices", QJsonArray{"usb:1234:5678@1-2"}}};
            // Asleep on the adapter: no drain, not compared.
            s.sleeps << QJsonObject{{"start", double(now - 200000 + i * 9000)}, {"end", double(now - 200000 + i * 9000 + 8 * 3600)}, {"mode", "adapter"},
                                    {"energy_before", 60.0}, {"energy_after", 60.0}, {"full", 60.0}, {"status_before", "Charging"}};
        }
        const diag::Report drain = hc::report(QStringLiteral("HC43"), s);
        CHECK(has(drain, Level::Review, QStringLiteral("Mode: s2idle")));
        CHECK(has(drain, Level::Review, QStringLiteral("Connected devices: usb:1234:5678@1-2")));
        CHECK(!drain.tables.isEmpty());
        for (const QStringList &row : drain.tables.first().rows) CHECK(row.first() != QStringLiteral("Mode: adapter"));
    }

    // Sleeps that form no two groups of one kind are not a good comparison.
    {
        hc::Sources s = empty;
        const auto sleep = [&](const QString &mode, double after) {
            s.sleeps << QJsonObject{{"start", double(now - 40000)}, {"end", double(now - 40000 + 2 * 3600)}, {"mode", mode}, {"energy_before", 60.0},
                                    {"energy_after", after}, {"full", 60.0}, {"dgpu_before", "suspended"}, {"status_before", "Discharging"}};
        };
        const auto unknown = [&] {
            const auto r = hc::report(QStringLiteral("HC43"), s);
            return r.findings.size() == 1 && has(r, Level::Unknown, QStringLiteral("Too few sleeps to compare"));
        };
        sleep(QStringLiteral("deep"), 36);   // 20 % an hour
        CHECK(unknown());
        sleep(QStringLiteral("deep"), 36);
        sleep(QStringLiteral("s2idle"), 36);
        CHECK(unknown());                    // one sleep in the second mode
        sleep(QStringLiteral("s2idle"), 36);
        CHECK(has(hc::report(QStringLiteral("HC43"), s), Level::Ok, QStringLiteral("No group drains clearly more")));
    }

    // HC30: an unreadable compositor response does not mean the display is healthy.
    {
        hc::Sources s = empty;
        put(root, QStringLiteral("/sys/class/drm/card0-eDP-1/status"), "connected");
        put(root, QStringLiteral("/sys/class/drm/card0-eDP-1/edid"), QByteArray(128, 'X'));
        s.commands.insert(QStringLiteral("kscreen-doctor"), QStringLiteral("{\"outputs\":[{}]}"));
        const auto missing = hc::report(QStringLiteral("HC30"), s);
        CHECK(missing.tables.first().rows.first().at(3) == QStringLiteral("present"));
        CHECK(has(missing, Level::Unknown, QStringLiteral("could not be read")));
        CHECK(!has(missing, Level::Ok, QStringLiteral("consistent")));
        s.commands.insert(QStringLiteral("kscreen-doctor"),
            QStringLiteral(R"({"outputs":[{"connected":true,"name":"eDP-1","currentModeId":"2","hdr":true,"vrrPolicy":2,
                "scale":1.25,"modes":[{"id":"2","size":{"width":2560,"height":1600},"refreshRate":165}]}]})"));
        const auto valid = hc::report(QStringLiteral("HC30"), s);
        CHECK(valid.tables.at(1).rows.first().at(2) == QStringLiteral("2560×1600 @ 165 Hz"));
        CHECK(valid.tables.at(1).rows.first().at(4) == QStringLiteral("automatic"));
        CHECK(has(valid, Level::Ok, QStringLiteral("consistent")));
    }

    // HC34: one row per ID, even when multiple nodes share a display name.
    {
        hc::Sources s = empty;
        const QString header = QStringLiteral("S   ID  QUANT   RATE    WAIT    BUSY   W/Q   B/Q  ERR FORMAT           NAME\n");
        const auto row = [](int id, int errors, const QString &format, const QString &name) {
            return QStringLiteral("R %1 1024 48000 0.1ms 0.1ms 0.01 0.01 %2 %3 %4\n")
                .arg(id).arg(errors).arg(format, 16).arg(name);
        };
        s.commands.insert(QStringLiteral("pw-top"), header + row(30, 100, {}, QStringLiteral("Dummy-Driver")) + header
            + row(30, 4, QStringLiteral("S32LE 2 48000"), QStringLiteral("My audio node"))
            + row(31, 3, {}, QStringLiteral("+ My audio node")));
        const diag::Report live = hc::report(QStringLiteral("HC34"), s);
        CHECK(has(live, Level::Review, QStringLiteral("7 XRUN")));
        CHECK(live.tables.first().rows.size() == 2);
        CHECK(live.tables.first().rows.first().first() == QStringLiteral("My audio node"));

        s.commands.insert(QStringLiteral("pw-top"), header + QStringLiteral("truncated row"));
        s.stores.insert(QStringLiteral("audio-errors"), QJsonObject{{"samples", QJsonArray{QJsonObject{
            {"from", now - 420}, {"t", now - 120}, {"boot", bootA},
            {"changes", QJsonArray{QJsonObject{{"name", "My audio node"}, {"errors", 2}}}}}}}});
        CHECK(has(hc::report(QStringLiteral("HC34"), s), Level::Unknown, QStringLiteral("could not be read")));
        CHECK(has(hc::report(QStringLiteral("HC34"), s), Level::Review, QStringLiteral("counter")));
        CHECK(!has(hc::report(QStringLiteral("HC34"), s), Level::Ok, QStringLiteral("No XRUN")));
    }

    // Feature 51: another device at the same PCI address starts its own history.
    {
        hc::Sources s = empty;
        const auto dev = [](const char *id) { return QJsonArray{QJsonObject{{"bus", "pci"}, {"addr", "0000:02:00.0"}, {"id", id}, {"sub", "0:0"}, {"driver", "nvme"}}}; };
        s.stores.insert(QStringLiteral("driver-bindings"), QJsonObject{{"boots", QJsonArray{QJsonObject{{"boot", "x"}, {"t", double(now - 9000)}, {"devices", dev("144d:a80a")}},
                                                                                            QJsonObject{{"boot", "y"}, {"t", double(now - 100)}, {"devices", dev("15b7:5030")}}}}});
        const diag::Report r = hc::report(QStringLiteral("HC51"), s);
        CHECK(!r.tables.isEmpty() && r.tables.first().rows.size() == 1);
    }

    // Feature 39/41 folding: each sample once; per 5-W bin.
    {
        QJsonObject trend;
        const QJsonArray s{QJsonObject{{"t", double(now)}, {"pkg_w", 22.0}, {"cpu_c", 70.0}, {"ambient_c", 25.0}, {"fan", QJsonArray{3000}}},
                           QJsonObject{{"t", double(now + 10)}, {"pkg_w", 24.0}, {"cpu_c", 72.0}}};
        hc::foldThermal(trend, s);
        hc::foldThermal(trend, s);  // again: nothing new
        const QJsonObject bin = trend.value(QStringLiteral("days")).toObject().begin().value().toObject().value(QStringLiteral("20")).toObject();
        CHECK(bin.value(QStringLiteral("n")).toInt() == 2 && bin.value(QStringLiteral("c")).toDouble() == 142 && bin.value(QStringLiteral("fan")).toInt() == 3000);
        CHECK(bin.value(QStringLiteral("an")).toInt() == 1 && bin.value(QStringLiteral("a")).toDouble() == 45);
    }

    // Stores: saved owner-only and read back; an unreadable store is not overwritten.
    {
        CHECK(hc::saveStore(QStringLiteral("presets"), QJsonObject{{"items", QJsonArray{}}}).isEmpty());
        CHECK(hc::savePreset({QStringLiteral("Morning"), {QStringLiteral("HC05"), QStringLiteral("H01"), QStringLiteral("rm -rf")}}).isEmpty());
        const auto p = hc::presets();
        CHECK(p.size() == 1 && p.first().codes == (QStringList{QStringLiteral("HC05"), QStringLiteral("H01")}));
        CHECK(!hc::savePreset({QStringLiteral("x"), {QStringLiteral("nope")}}).isEmpty());
        CHECK(hc::deletePreset(QStringLiteral("Morning")).isEmpty() && hc::presets().isEmpty());
        put(QString(), hc::storePath(QStringLiteral("maintenance")), "{not json");
        CHECK(!hc::addMaintenance(QStringLiteral("fans"), QStringLiteral("2026-11-01"), QString()).isEmpty());
        QFile::remove(hc::storePath(QStringLiteral("maintenance")));
        CHECK(hc::addMaintenance(QStringLiteral("fans"), QStringLiteral("2026-11-01"), QStringLiteral("cleaned")).isEmpty());
        CHECK(!hc::addMaintenance(QStringLiteral("rocket"), QStringLiteral("2026-11-01"), QString()).isEmpty());
        CHECK(!hc::addMaintenance(QStringLiteral("fans"), QStringLiteral("yesterday"), QString()).isEmpty());
    }

    // WK-IO: each way a store can be unreadable, on its own. Missing reads "missing" and is created;
    // a valid empty object is accepted; 1-2 corrupt bytes, a non-object, a file over 8 MiB, a
    // symlink (even to a valid record), a directory and a FIFO read "invalid" and are never
    // overwritten: neither by saveStore nor by a sampler that writes through it. (A file that
    // changes while it is read also reads "invalid" (readRecord's before/after stat), but no
    // fixture can time that race.)
    {
        const QString name = QStringLiteral("wk-io");
        const QString path = hc::storePath(name);
        const auto state = [&] { QString st; hc::loadStore(name, &st); return st; };
        QFile::remove(path);
        CHECK(state() == QStringLiteral("missing"));
        CHECK(hc::saveStore(name, QJsonObject{{"a", 1}}).isEmpty());
        CHECK(state() == QStringLiteral("valid") && hc::loadStore(name).value(QStringLiteral("a")).toInt() == 1);
        put(QString(), path, "{}");
        CHECK(state() == QStringLiteral("valid") && hc::loadStore(name).isEmpty());
        CHECK(hc::saveStore(name, QJsonObject{{"a", 2}}).isEmpty());
        // A wrong schema is still a readable object: kept as valid, its fields read as empty.
        put(QString(), path, R"({"samples": 5, "schema": "x"})");
        CHECK(state() == QStringLiteral("valid") && hc::loadStore(name).value(QStringLiteral("samples")).toArray().isEmpty());
        const QString target = tmp.path() + QStringLiteral("/wk-io-target.json");
        put(QString(), target, R"({"a": 3})");
        const auto unchanged = [&](const char *what, const std::function<bool()> &make) {
            QFile::remove(path);
            QDir(path).removeRecursively();
            if (!make()) { std::fprintf(stderr, "wk-io %s: fixture not made\n", what); return false; }
            const QFileInfo before(path);
            QByteArray bytes;
            if (before.isFile() && !before.isSymLink()) { QFile f(path); if (f.open(QIODevice::ReadOnly)) bytes = f.readAll(); }
            const bool invalid = state() == QStringLiteral("invalid");
            const bool refused = !hc::saveStore(name, QJsonObject{{"a", 9}}).isEmpty();
            const QFileInfo after(path);
            bool same = after.exists() && after.isSymLink() == before.isSymLink() && after.isDir() == before.isDir();
            if (same && before.isFile() && !before.isSymLink()) { QFile f(path); same = f.open(QIODevice::ReadOnly) && f.readAll() == bytes; }
            if (!invalid || !refused || !same) std::fprintf(stderr, "wk-io %s: invalid=%d refused=%d same=%d\n", what, invalid, refused, same);
            return invalid && refused && same;
        };
        CHECK(unchanged("one byte", [&] { put(QString(), path, "{"); return true; }));
        CHECK(unchanged("two bytes", [&] { put(QString(), path, "{\""); return true; }));
        CHECK(unchanged("array", [&] { put(QString(), path, "[1, 2]"); return true; }));
        CHECK(unchanged("oversize", [&] { QFile f(path); return f.open(QIODevice::WriteOnly) && f.resize((8 << 20) + 1); }));
        CHECK(unchanged("symlink", [&] { return QFile::link(target, path); }));
        CHECK(unchanged("directory", [&] { return QDir().mkpath(path); }));
        CHECK(unchanged("fifo", [&] { return ::mkfifo(QFile::encodeName(path).constData(), 0600) == 0; }));
        {  // the symlink's target is not written through either
            QFile f(target);
            CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == QByteArray(R"({"a": 3})"));
        }
        // A sampler that writes through saveStore leaves a corrupt history byte for byte.
        const QString rss = hc::storePath(QStringLiteral("rss-history"));
        const QByteArray old = [&] { QFile f(rss); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }();
        put(QString(), rss, "{\"samp");
        CHECK(!hc::sampleProcesses(QStringLiteral("wkioboot"), now + 999999, root));
        {
            QFile f(rss);
            CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == QByteArray("{\"samp"));
        }
        if (old.isEmpty()) QFile::remove(rss); else put(QString(), rss, old);
        QFile::remove(path);
        QDir(path).removeRecursively();
    }

    // Scan findings: one boot under its 8-digit (older health.log lines) and its full form is one boot.
    {
        hc::Sources m = empty;
        m.events << line(now - 3000, QStringLiteral("aaaaaaaa"), 1, QStringLiteral("error"), QStringLiteral("nvme"), QStringLiteral("nvme0: I/O timeout"))
                 << line(now - 1000, bootA, 9, QStringLiteral("error"), QStringLiteral("nvme"), QStringLiteral("nvme0: I/O timeout"));
        CHECK(has(hc::report(QStringLiteral("HC03"), m), Level::Ok, QStringLiteral("No fault repeated")));
        m.events << line(now - 990, bootA, 10, QStringLiteral("error"), QStringLiteral("fs"), QStringLiteral("EXT4-fs error"));
        m.events.first() = line(now - 1010, QStringLiteral("aaaaaaaa"), 1, QStringLiteral("error"), QStringLiteral("nvme"), QStringLiteral("nvme0: I/O timeout"));
        CHECK(hc::clusters(m.events, 120).size() == 1);
    }
    // HC04: how long the reference boot ran is not a setting.
    {
        hc::Sources f = empty;
        f.stores.insert(QStringLiteral("stable-reference"), QJsonObject{{"t", double(now - 86400)}, {"boot", bootB}, {"hours", 9.5}, {"kernel", "6.18.0"}});
        f.current = QJsonObject{{"kernel", "6.18.0"}};
        CHECK(has(hc::report(QStringLiteral("HC04"), f), Level::Ok, QStringLiteral("matches")));
    }
    // HC05: a kernel log capture whose last attempt failed is not counted as running.
    {
        hc::Sources c = empty;
        c.stores.insert(QStringLiteral("monitor"), QJsonObject{{"kernel_ok", true}, {"kernelLog", QJsonObject{{"ok", double(now - 600)}, {"failed", double(now - 60)}, {"error", "kernel.log"}}}});
        CHECK(hc::coverage(c).blocked.contains(QStringLiteral("Kernel log")));
        c.stores.insert(QStringLiteral("monitor"), QJsonObject{{"kernel_ok", true}, {"kernelLog", QJsonObject{{"ok", double(now - 10)}, {"failed", double(now - 60)}}}});
        CHECK(!hc::coverage(c).blocked.contains(QStringLiteral("Kernel log")));
    }
    // HC47: only errors and critical events count as such.
    {
        hc::Sources c = empty;
        c.stores.insert(QStringLiteral("last-check"), QJsonObject{{"t", double(now - 3600)}, {"kernel", "6.18.0"}});
        c.current = QJsonObject{{"kernel", "6.18.0"}};
        c.events << line(now - 60, bootA, 1, QStringLiteral("info"), QStringLiteral("power"), QStringLiteral("AC adapter"));
        const diag::Report r = hc::report(QStringLiteral("HC47"), c);
        CHECK(has(r, Level::Ok, QStringLiteral("Nothing changed")) && r.tables.first().rows.isEmpty());
    }
    // HC40: a fan slot that never spins is not a stopped fan; samples across a gap are not compared.
    {
        hc::Sources s = empty;
        QJsonArray samples;
        for (int i = 0; i < 20; ++i)
            samples.append(QJsonObject{{"t", double(now - 400 + i * 10)}, {"cpu_c", 88.0}, {"fan", QJsonArray{3000, 0}}});
        s.flight = QJsonObject{{"boot", bootA}, {"interval", 10}, {"samples", samples}};
        s.flightPrev = QJsonObject{{"boot", bootB}, {"interval", 10}, {"samples", QJsonArray{QJsonObject{{"t", double(now - 90000)}, {"cpu_c", 40.0}, {"fan", QJsonArray{0, 0}}}}}};
        const diag::Report r = hc::report(QStringLiteral("HC40"), s);
        CHECK(!has(r, Level::Attention, QStringLiteral("0 rpm")));
        CHECK(!has(r, Level::Review, QStringLiteral("answered")) && !has(r, Level::Ok, QStringLiteral("answered")));
    }
    // HC22: a zram device that saves little is not followed by "compresses well".
    {
        put(root, QStringLiteral("/sys/block/zram0/mm_stat"), "125829120 100000000 104857600 0 104857600 0 0 0\n");
        put(root, QStringLiteral("/sys/block/zram0/comp_algorithm"), "lzo [lz4] zstd\n");
        hc::Sources z = empty;
        z.stores.insert(QStringLiteral("pressure-ring"), QJsonObject{{"samples", QJsonArray{QJsonObject{{"t", double(now - 600)}, {"pswpin", 0.0}, {"pswpout", 0.0}},
                                                                                           QJsonObject{{"t", double(now)}, {"pswpin", 10.0}, {"pswpout", 20.0}}}}});
        const diag::Report r = hc::report(QStringLiteral("HC22"), z);
        CHECK(has(r, Level::Review, QStringLiteral("saves little")) && !has(r, Level::Ok, QStringLiteral("compresses well")));
    }

    // HC10: a missing limit is saved as a language-neutral dash, not a translated word.
    CHECK(hc::limitsDiff(QJsonObject{}, QJsonObject{{"pl1", 45}}) == QStringList{QStringLiteral("pl1: — → 45")});

    // HC18 uses BatteryPage's millisecond timestamps and works with a barrel
    // adapter, even if there was no USB-C activity on the day of the drop.
    {
        hc::Sources s;
        s.root = root;
        s.now = now;
        const QJsonObject old{{"t", now * 1000 - 150000}, {"sec", 60}, {"wh", 0.25}};
        const QJsonObject percent{{"t", now * 1000 - 60000}, {"sec", 59}, {"pct", 5}};
        s.stores["battery"] = QJsonObject{{"ac_drain", QJsonArray{old, percent}}};
        const auto r = hc::report("HC18", s);
        CHECK(r.tables.first().rows.size() == 1);
        const auto row = r.tables.first().rows.first();
        CHECK(row.first() == "2026-12-01" && row.contains("0.25 Wh") && row.contains("5%"));
        CHECK(has(r, Level::Review, "Battery charge fell"));
        s.kernel.append(line(now, bootA, 1, "info", "power", "USB-C PD contract"));
        const auto together = hc::report("HC18", s);
        CHECK(together.tables.first().rows.size() == 1 && has(together, Level::Info, "adapter changes"));
        s.stores["battery"] = QJsonObject{{"ac_drain", QJsonArray{percent}}};
        const auto onlyPct = hc::report("HC18", s);
        CHECK(onlyPct.tables.first().rows.first().contains("5%"));
        CHECK(!onlyPct.toText().contains("0.00 Wh"));

        // Review 98a6bee, finding 18: the same USB-C record with a missing, a corrupt, a valid empty and a
        // real-drop battery.json. Only the last two may give a verdict; the first two are never green.
        hc::Sources u;
        u.root = root;
        u.now = now;
        u.kernel.append(line(now, bootA, 1, "info", "power", "USB-C PD contract"));
        auto verdict = [&](const QString &state, const QJsonObject &store) {
            u.stores["battery"] = store;
            u.storeState["battery"] = state;
            return hc::report("HC18", u);
        };
        const auto missing = verdict("missing", {});
        CHECK(!has(missing, Level::Ok, "No battery drop") && has(missing, Level::Info, "Not enough data"));
        const auto corrupt = verdict("invalid", {});
        CHECK(!has(corrupt, Level::Ok, "No battery drop") && has(corrupt, Level::Unknown, "could not be read"));
        CHECK(has(verdict("valid", {}), Level::Ok, "No battery drop"));
        CHECK(has(verdict("valid", QJsonObject{{"ac_drain", QJsonArray{percent}}}), Level::Review, "Battery charge fell"));
    }

    // HC17: power-profiles-daemon beside Centurion is a lead (Info), TLP a finding (Review).
    {
        put(root, QStringLiteral("/proc/4242/comm"), "power-profiles-\n");
        hc::Sources p = empty;
        diag::Report r = hc::report(QStringLiteral("HC17"), p);
        CHECK(has(r, Level::Info, QStringLiteral("power-profiles-daemon")) && !has(r, Level::Review, QStringLiteral("managed by")));
        put(root, QStringLiteral("/run/tlp/last_pwr"), "0\n");
        r = hc::report(QStringLiteral("HC17"), p);
        CHECK(has(r, Level::Review, QStringLiteral("TLP")));
        p.commands.insert(QStringLiteral("power-openrc"), QStringLiteral(" tlp [ stopped ]\n auto-cpufreq [ started ]\n"));
        r = hc::report(QStringLiteral("HC17"), p);
        CHECK(!has(r, Level::Review, QStringLiteral("TLP")));
        CHECK(has(r, Level::Review, QStringLiteral("auto-cpufreq")));
        QFile::remove(root + QStringLiteral("/run/tlp/last_pwr"));
        QFile::remove(root + QStringLiteral("/proc/4242/comm"));
    }
    // HC11: a CPU with a core throttle counter but no package counter: no package reading, not a made-up one.
    {
        hc::Sources s = empty;
        s.root = tmp.path() + QStringLiteral("/throttle");
        const QString dir = QStringLiteral("/sys/devices/system/cpu/cpu0/thermal_throttle/");
        put(s.root, dir + QStringLiteral("core_throttle_count"), "2\n");
        const auto package = [&] {
            const diag::Report r = hc::report(QStringLiteral("HC11"), s);
            for (const auto &row : r.tables.first().rows) if (row.first() == QStringLiteral("Thermal (package)")) return row.at(1);
            return QString();
        };
        CHECK(has(hc::report(QStringLiteral("HC11"), s), Level::Review, QStringLiteral("limit 2 time(s)")));
        CHECK(package().isEmpty());
        put(s.root, dir + QStringLiteral("package_throttle_count"), "0\n");
        CHECK(package() == QStringLiteral("0"));
        // intel_pstate: turbo that the firmware took away is told from no_turbo. A passive trip of 0 °C is none.
        const auto cell = [&](const char *name) {
            const diag::Report r = hc::report(QStringLiteral("HC11"), s);
            for (const auto &row : r.tables.first().rows) if (row.first() == QLatin1String(name)) return row.at(1);
            return QString();
        };
        CHECK(cell("Boost").isEmpty());
        put(s.root, QStringLiteral("/sys/devices/system/cpu/intel_pstate/no_turbo"), "1\n");
        CHECK(cell("Boost") == QStringLiteral("off") && !has(hc::report(QStringLiteral("HC11"), s), Level::Review, QStringLiteral("switched turbo off")));
        put(s.root, QStringLiteral("/run/centurion/debugfs.json"), "{\"firmware#turbo_off\": true}");
        CHECK(cell("Boost") == QStringLiteral("switched off by the firmware") && has(hc::report(QStringLiteral("HC11"), s), Level::Review, QStringLiteral("switched turbo off")));
        const QString zone = QStringLiteral("/sys/class/thermal/thermal_zone0/");
        put(s.root, zone + QStringLiteral("type"), "acpitz\n");
        put(s.root, zone + QStringLiteral("temp"), "45000\n");
        put(s.root, zone + QStringLiteral("trip_point_0_type"), "passive\n");
        put(s.root, zone + QStringLiteral("trip_point_0_temp"), "0\n");
        CHECK(cell("Thermal zone acpitz").isEmpty());
        put(s.root, zone + QStringLiteral("trip_point_0_temp"), "46000\n");
        CHECK(!cell("Thermal zone acpitz").isEmpty());
    }
    // HC-10: HC39 and HC41 say when they compare CPU temperatures without the room temperature, and use
    // the room temperature where the record has it (HC39 used to drop the ambient sums of each period).
    {
        const auto trend = [](bool withAmbient) {
            QJsonObject days;
            const QDate first(2026, 11, 2);  // a Monday: 28 days are four whole ISO weeks
            for (int i = 0; i < 28; ++i) {
                const double cpu = i < 14 ? 70 : 80;  // 10 °C warmer at the same power in the newest two weeks
                QJsonObject bin{{"n", 10}, {"c", cpu * 10}, {"rn", 20}, {"r", 3.0 * 20}};
                if (withAmbient) {  // ... because the room was 10 °C warmer: above ambient nothing changed
                    bin.insert(QStringLiteral("an"), 10); bin.insert(QStringLiteral("a"), 40.0 * 10);
                    bin.insert(QStringLiteral("arn"), 20); bin.insert(QStringLiteral("ar"), 1.5 * 20);
                }
                days.insert(first.addDays(i).toString(Qt::ISODate), QJsonObject{{"20", bin}});
            }
            return QJsonObject{{"days", days}};
        };
        const auto findingDetail = [](const diag::Report &r, Level l) {
            for (const diag::Finding &f : r.findings) if (f.level == l) return f.detail;
            return QStringLiteral("<none>");
        };
        hc::Sources t = empty;
        t.stores["thermal-trend"] = trend(false);
        diag::Report r39 = hc::report(QStringLiteral("HC39"), t);
        CHECK(has(r39, Level::Review, QStringLiteral("10.0 °C warmer")) && findingDetail(r39, Level::Review).contains(QStringLiteral("warmer room")));
        CHECK(!r39.tables.isEmpty() && r39.tables.first().rows.size() == 1 && r39.tables.first().rows.first().at(5) == QStringLiteral("CPU temperature"));
        CHECK(r39.limits.size() == 1 && r39.limits.first().contains(QStringLiteral("Ambient adjustment")));
        diag::Report r41 = hc::report(QStringLiteral("HC41"), t);
        CHECK(has(r41, Level::Ok, QStringLiteral("steady")) && findingDetail(r41, Level::Ok).contains(QStringLiteral("not above ambient")));
        CHECK(r41.limits.size() == 1);

        t.stores["thermal-trend"] = trend(true);
        r39 = hc::report(QStringLiteral("HC39"), t);
        CHECK(has(r39, Level::Ok, QStringLiteral("did not rise")) && findingDetail(r39, Level::Ok).isEmpty() && r39.count(Level::Review) == 0);
        CHECK(r39.tables.first().rows.size() == 1 && r39.tables.first().rows.first().at(5) == QStringLiteral("Above ambient"));
        CHECK(r39.limits.isEmpty());
        r41 = hc::report(QStringLiteral("HC41"), t);
        CHECK(has(r41, Level::Ok, QStringLiteral("steady")) && findingDetail(r41, Level::Ok).isEmpty() && r41.limits.isEmpty());
        CHECK(r41.tables.first().title == QStringLiteral("Weekly temperature above ambient per watt") && r41.tables.first().rows.size() == 4);
    }
    // HC28: an MCE event and the kernel line it was made from are one error.
    {
        hc::Sources m = empty;
        const QString text = QStringLiteral("mce: [Hardware Error]: Machine check events logged");
        m.events << line(now - 100, bootA, 3, QStringLiteral("error"), QStringLiteral("mce"), QStringLiteral("Machine check"), text);
        m.kernel << line(now - 100, bootA, 0, QStringLiteral("err"), QStringLiteral("kernel"), QString(), text);
        CHECK(has(hc::report(QStringLiteral("HC28"), m), Level::Review, QStringLiteral("1 machine check")));
    }

    // HC10: the window and centurion-health-collector share power-limits under a lock; only a change adds a row.
    {
        const QString lim = tmp.path() + QStringLiteral("/limits");
        const QString profile = QStringLiteral("/sys/firmware/acpi/platform_profile");
        put(lim, profile, "balanced\n");
        const QString path = hc::storePath(QStringLiteral("power-limits"));
        QFile::remove(path);
        const auto store = [] { return hc::loadStore(QStringLiteral("power-limits")); };
        const auto changes = [&] { return store().value(QStringLiteral("changes")).toArray(); };
        CHECK(hc::samplePowerLimits(bootA, now, lim) && changes().isEmpty());  // the first sample is the baseline
        CHECK(store().value(QStringLiteral("last")).toObject().value(QStringLiteral("profile")).toString() == QStringLiteral("balanced"));
        CHECK(!hc::samplePowerLimits(bootA, now + 300, lim));                  // unchanged: nothing is written
        put(lim, profile, "performance\n");
        {
            QLockFile held(path + QStringLiteral(".lock"));
            CHECK(held.tryLock());
            CHECK(!hc::samplePowerLimits(bootA, now + 600, lim) && changes().isEmpty());  // the other writer holds it
        }
        CHECK(hc::samplePowerLimits(bootA, now + 900, lim) && changes().size() == 1);
        const QJsonObject c = changes().first().toObject();
        CHECK(c.value(QStringLiteral("t")).toInteger() == now + 900 && c.value(QStringLiteral("boot")).toString() == bootA);
        CHECK(c.value(QStringLiteral("what")).toString() == QStringLiteral("profile: balanced → performance"));
        CHECK(!hc::samplePowerLimits(bootA, now + 1200, lim) && changes().size() == 1);
        put(QString(), path, "{ not json");
        put(lim, profile, "quiet\n");
        CHECK(!hc::samplePowerLimits(bootA, now + 1500, lim));
        QFile damaged(path);
        CHECK(damaged.open(QIODevice::ReadOnly) && damaged.readAll() == "{ not json");
        QFile::remove(path);
    }
    // HC34: the same for audio-errors, and one PipeWire sample per AUDIO_SAMPLE_SPACING_S for the same graph.
    {
        const QString pw = tmp.path() + QStringLiteral("/pw");
        CHECK(QDir().mkpath(pw));
        // A bound Unix socket stands for the PipeWire server, a script for pw-top.
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const QByteArray socketPath = QFile::encodeName(pw + QStringLiteral("/pipewire-0"));
        CHECK(fd >= 0 && size_t(socketPath.size()) < sizeof(addr.sun_path));
        std::memcpy(addr.sun_path, socketPath.constData(), size_t(socketPath.size()));
        CHECK(::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
        qputenv("PIPEWIRE_RUNTIME_DIR", pw.toUtf8());
        qunsetenv("PIPEWIRE_REMOTE");
        put(pw, QStringLiteral("/bin/pw-top"), "#!/bin/sh\nexec cat \"$(dirname \"$0\")/../top.txt\"\n");
        CHECK(QFile::setPermissions(pw + QStringLiteral("/bin/pw-top"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const QByteArray oldPath = qgetenv("PATH");
        qputenv("PATH", QFile::encodeName(pw + QStringLiteral("/bin:")) + oldPath);
        const auto top = [&](int errors) {
            put(pw, QStringLiteral("/top.txt"), "S ID QUANT RATE WAIT BUSY W/Q B/Q ERR NAME\nR 30 1024 48000 10.0us 20.0us 0.01 0.02 "
                                                    + QByteArray::number(errors) + " alsa_output.test\n");
        };
        const QString path = hc::storePath(QStringLiteral("audio-errors"));
        QFile::remove(path);
        const auto samples = [] { return hc::loadStore(QStringLiteral("audio-errors")).value(QStringLiteral("samples")).toArray(); };
        top(3);
        CHECK(hc::sampleAudioErrors(bootA, now) && samples().isEmpty());   // the first sample is the baseline
        top(5);
        CHECK(!hc::sampleAudioErrors(bootA, now + 100) && samples().isEmpty());  // the other writer sampled this graph
        CHECK(hc::sampleAudioErrors(bootA, now + hc::AUDIO_SAMPLE_SPACING_S) && samples().size() == 1);
        const QJsonObject s = samples().first().toObject();
        const QJsonObject change = s.value(QStringLiteral("changes")).toArray().first().toObject();
        CHECK(s.value(QStringLiteral("from")).toInteger() == now && s.value(QStringLiteral("t")).toInteger() == now + hc::AUDIO_SAMPLE_SPACING_S);
        CHECK(change.value(QStringLiteral("name")).toString() == QStringLiteral("alsa_output.test") && change.value(QStringLiteral("errors")).toInteger() == 2);
        {
            QLockFile held(path + QStringLiteral(".lock"));
            CHECK(held.tryLock());
            CHECK(!hc::sampleAudioErrors(bootA, now + 600) && samples().size() == 1);
        }
        CHECK(hc::sampleAudioErrors(bootB, now + 300) && samples().size() == 1);  // a new boot: a new baseline, not "too soon"
        CHECK(!hc::sampleAudioErrors(QString(), now + 900));
        qputenv("PATH", oldPath);
        qunsetenv("PIPEWIRE_RUNTIME_DIR");
        ::close(fd);
        QFile::remove(path);
    }

    // Sampler records (healthsampler work()): file systems, AER per boot, driver bindings per boot.
    {
        const QString sys = tmp.path() + QStringLiteral("/sampler");
        // File systems: a sample every six hours; an empty sample is not saved; another clock's sample is replaced.
        put(sys, QStringLiteral("/proc/self/mounts"), "tmpfs /run tmpfs rw 0 0\n");
        const QString fsPath = hc::storePath(QStringLiteral("fs-usage"));
        QFile::remove(fsPath);
        const auto fsCount = [] { return hc::loadStore(QStringLiteral("fs-usage")).value(QStringLiteral("samples")).toArray().size(); };
        CHECK(!hc::sampleFilesystems(now, sys) && !QFile::exists(fsPath));     // only tmpfs: nothing to record
        put(sys, QStringLiteral("/proc/self/mounts"), "/dev/fake / ext4 rw 0 0\n/dev/fake /again ext4 rw 0 0\ntmpfs /run tmpfs rw 0 0\n");
        CHECK(hc::sampleFilesystems(now, sys) && fsCount() == 1);
        const QJsonArray fsRows = hc::loadStore(QStringLiteral("fs-usage")).value(QStringLiteral("samples")).toArray().first().toObject().value(QStringLiteral("fs")).toArray();
        CHECK(fsRows.size() == 1 && fsRows.first().toObject().value(QStringLiteral("mount")).toString() == QStringLiteral("/"));
        CHECK(!hc::sampleFilesystems(now + 3600, sys) && fsCount() == 1);
        CHECK(hc::sampleFilesystems(now + 6 * 3600, sys) && fsCount() == 2);
        CHECK(hc::sampleFilesystems(now + 100, sys) && fsCount() == 3);         // the newest sample is from a later clock
        put(QString(), fsPath, "{ not json");
        CHECK(!hc::sampleFilesystems(now + 30 * 3600, sys));
        QFile::remove(fsPath);

        // AER: this boot with its running time; beyond 30 boots, this one and the 29 newest with a valid time.
        const QString dev = QStringLiteral("/sys/bus/pci/devices/0000:01:00.0");
        put(sys, QStringLiteral("/proc/uptime"), "7200.00 100.00\n");
        CHECK(!hc::sampleAer(bootA, now, sys));                                  // no AER counters
        put(sys, dev + QStringLiteral("/aer_dev_correctable"), "RxErr 5\nTOTAL_ERR_COR 5\n");
        put(sys, dev + QStringLiteral("/vendor"), "0x10de\n");
        put(sys, dev + QStringLiteral("/device"), "0x2860\n");
        CHECK(!hc::sampleAer(QString(), now, sys));
        QJsonObject old;
        for (int i = 1; i <= 31; ++i) old.insert(QStringLiteral("boot%1").arg(i, 2, 10, QLatin1Char('0')), QJsonObject{{"t", now - 10000 + i}, {"up", 1}});
        old.insert(QStringLiteral("future"), QJsonObject{{"t", now + 1000}, {"up", 1}});
        CHECK(hc::saveStore(QStringLiteral("aer-history"), QJsonObject{{"boots", old}}).isEmpty());
        CHECK(hc::sampleAer(bootA, now, sys));
        const QJsonObject aerBoots = hc::loadStore(QStringLiteral("aer-history")).value(QStringLiteral("boots")).toObject();
        const QJsonObject mine = aerBoots.value(bootA).toObject();
        CHECK(aerBoots.size() == 30 && !aerBoots.contains(QStringLiteral("boot01")) && !aerBoots.contains(QStringLiteral("boot02"))
              && aerBoots.contains(QStringLiteral("boot03")) && !aerBoots.contains(QStringLiteral("future")));
        CHECK(qAbs(mine.value(QStringLiteral("up")).toDouble() - 2.0) < 1e-9);
        CHECK(mine.value(QStringLiteral("devices")).toObject().value(QStringLiteral("0000:01:00.0")).toObject().value(QStringLiteral("cor")).toDouble() == 5);

        // HC27: the running time of this boot comes from /proc/uptime ("seconds idle"): 5 corrected errors in 2 h.
        hc::Sources a = empty;
        a.root = sys;
        a.stores.insert(QStringLiteral("aer-history"), QJsonObject{{"boots", QJsonObject{
            {QStringLiteral("boot03"), QJsonObject{{"t", now - 9000}, {"up", 2.0}, {"devices", QJsonObject{{"0000:01:00.0", QJsonObject{{"cor", 4.0}, {"id", "10de:2860"}}}}}}}}}});
        const diag::Report aerReport = hc::report(QStringLiteral("HC27"), a);
        CHECK(!aerReport.tables.isEmpty() && !aerReport.tables.first().rows.isEmpty());
        CHECK(aerReport.tables.first().rows.first().at(2) == QStringLiteral("2.50"));
        CHECK(!has(aerReport, Level::Review, QStringLiteral("more than in earlier boots")));
        QFile::remove(hc::storePath(QStringLiteral("aer-history")));

        // Driver bindings: one entry per boot, refreshed while it runs, the newest 20 boots.
        const QString gpu = QStringLiteral("/sys/bus/pci/devices/0000:01:00.0");
        put(sys, gpu + QStringLiteral("/class"), "0x030000\n");
        put(sys, QStringLiteral("/sys/bus/pci/drivers/nvidia/.keep"), "");
        CHECK(QFile::link(sys + QStringLiteral("/sys/bus/pci/drivers/nvidia"), sys + gpu + QStringLiteral("/driver")));
        QJsonArray older;
        for (int i = 0; i < 25; ++i) older.append(QJsonObject{{"boot", QStringLiteral("old%1").arg(i)}, {"t", now - 100000 + i}});
        CHECK(hc::saveStore(QStringLiteral("driver-bindings"), QJsonObject{{"boots", older}}).isEmpty());
        CHECK(!hc::sampleDriverBindings(QString(), now, sys));
        CHECK(hc::sampleDriverBindings(bootA, now, sys) && hc::sampleDriverBindings(bootA, now + 3600, sys));
        const QJsonArray bindings = hc::loadStore(QStringLiteral("driver-bindings")).value(QStringLiteral("boots")).toArray();
        const QJsonObject current = bindings.last().toObject();
        CHECK(bindings.size() == 20 && bindings.first().toObject().value(QStringLiteral("boot")).toString() == QStringLiteral("old6"));
        CHECK(current.value(QStringLiteral("boot")).toString() == bootA && current.value(QStringLiteral("t")).toInteger() == now + 3600);
        bool nvidia = false;
        for (const QJsonValue &v : current.value(QStringLiteral("devices")).toArray())
            nvidia = nvidia || (v.toObject().value(QStringLiteral("addr")).toString() == QStringLiteral("0000:01:00.0")
                                && v.toObject().value(QStringLiteral("driver")).toString() == QStringLiteral("nvidia"));
        CHECK(nvidia);
        QFile::remove(hc::storePath(QStringLiteral("driver-bindings")));
    }

    // A PCIe error counts as the GPU's by the address the GPU has here, not by the usual 01:00.
    {
        hc::Sources s = empty;
        s.root = tmp.filePath(QStringLiteral("gpu-slot"));
        const auto aer = [&](const QString &device) {
            s.events = {line(now - 60, bootA, 1, QStringLiteral("critical"), QStringLiteral("aer"), QStringLiteral("PCIe uncorrectable error"),
                             QStringLiteral("pcieport 0000:00:01.0: AER: Uncorrectable (Fatal) error message received from %1").arg(device))};
            return has(hc::report(QStringLiteral("HC12"), s), Level::Review, QStringLiteral("1 GPU recovery episode"));
        };
        CHECK(aer(QStringLiteral("0000:01:00.0")) && !aer(QStringLiteral("0000:64:00.0")));  // no GPU listed: the usual slot
        put(s.root, QStringLiteral("/sys/bus/pci/devices/0000:64:00.0/vendor"), "0x10de\n");
        put(s.root, QStringLiteral("/sys/bus/pci/devices/0000:64:00.0/class"), "0x030000\n");
        put(s.root, QStringLiteral("/sys/bus/pci/devices/0000:01:00.0/vendor"), "0x144d\n");
        put(s.root, QStringLiteral("/sys/bus/pci/devices/0000:01:00.0/class"), "0x010802\n");
        CHECK(aer(QStringLiteral("0000:64:00.0")) && !aer(QStringLiteral("0000:01:00.0")));
    }

    // What a check decides does not depend on the language: here no translation starts like a shorter one.
    {
        struct Marker : QTranslator {
            QString translate(const char *context, const char *source, const char *, int) const override {
                return qstrcmp(context, "healthcenter") ? QString() : QLatin1Char('<') + QString::fromUtf8(source) + QLatin1Char('>');
            }
            bool isEmpty() const override { return false; }
        } marker;
        hc::Sources s = empty;
        s.kernel << line(now - 100, bootA, 0, QStringLiteral("error"), QStringLiteral("kernel"), QString(),
                         QStringLiteral("oom-kill:constraint=CONSTRAINT_MEMCG,nodemask=(null),cpuset=/,mems_allowed=0,oom_memcg=/app.slice,task_memcg=/app.slice,task=node,pid=777,uid=1000"))
                 << line(now - 100, bootA, 0, QStringLiteral("error"), QStringLiteral("kernel"), QString(),
                         QStringLiteral("Out of memory: Killed process 777 (node) total-vm:100kB, anon-rss:512000kB, file-rss:0kB"));
        s.root = tmp.filePath(QStringLiteral("driver-versions"));
        put(s.root, QStringLiteral("/sys/module/nvidia/version"), "580.95.05\n");
        put(s.root, QStringLiteral("/usr/share/vulkan/icd.d/nvidia_icd.json"), R"({"ICD": {"library_path": "libGLX_nvidia.so.0"}})");
        const auto levels = [&s](const QString &code) { return hc::report(code, s).tables.first().levels; };
        const auto oom = levels(QStringLiteral("HC21")), driver = levels(QStringLiteral("HC19"));
        CHECK(oom == QList<Level>{Level::Info} && !driver.contains(Level::Attention));
        QCoreApplication::installTranslator(&marker);
        const auto oomMarked = levels(QStringLiteral("HC21")), driverMarked = levels(QStringLiteral("HC19"));
        QCoreApplication::removeTranslator(&marker);
        CHECK(oomMarked == oom && driverMarked == driver);
    }

    qInfo() << "healthcenter: all checks passed";
    return 0;
}
