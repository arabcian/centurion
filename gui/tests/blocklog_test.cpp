// BlockLog: the network guard block log read apart from the Network page. Hits of one batch add up
// before the 1,000-row cap, half-written and broken lines, rotation, and tray alerts (none for the
// history found at start-up, one for new blocks, also with no page built).
// Plain asserts (no QtTest dependency).
#include "../src/blocklog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>
#include <functional>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QByteArray line(const QString &exe, const QString &dst, int port, qint64 ts = 1765600000, const char *host = "") {
    return QStringLiteral("{\"ts\":%1,\"exe\":\"%2\",\"dst\":\"%3\",\"dport\":%4,\"proto\":\"tcp\",\"host\":\"%5\"}\n")
        .arg(ts).arg(exe, dst).arg(port).arg(QLatin1String(host)).toUtf8();
}
static void append(const QString &path, const QByteArray &data) {
    QFile f(path);
    if (!f.open(QIODevice::Append)) std::abort();
    f.write(data);
}
static bool waitFor(const std::function<bool()> &done, int ms) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return done();
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("netguard.log"));
    const QString a = QStringLiteral("/usr/bin/a|TCP 1.1.1.1:443");

    // History at start-up: A, 1,500 other destinations, A again, one broken line and a half-written one.
    QByteArray history = line("/usr/bin/a", "1.1.1.1", 443, 1765600000, "one.one");
    for (int i = 0; i < 1500; ++i) history += line("/usr/bin/b", QStringLiteral("10.0.%1.%2").arg(i / 256).arg(i % 256), 80);
    history += "not json\n" + line("", "2.2.2.2", 1) + line("/usr/bin/a", "1.1.1.1", 443, 1765600099, "other");
    history += line("/usr/bin/c", "3.3.3.3", 53).chopped(1);  // no newline yet
    append(path, history);

    QList<QPair<QString, QString>> alerts;
    int resets = 0;
    QList<QStringList> updates;
    BlockLog log(nullptr, path);
    QObject::connect(&log, &BlockLog::alert, [&](const QString &t, const QString &m) { alerts.append({t, m}); });
    QObject::connect(&log, &BlockLog::reset, [&] { ++resets; });
    QObject::connect(&log, &BlockLog::updated, [&](const QStringList &k) { updates.append(k); });

    CHECK(alerts.isEmpty());  // the history found at start-up
    CHECK(log.rows().size() == BlockLog::MAX_ROWS);
    CHECK(log.rows().value(a).hits == 2);
    CHECK(log.rows().value(a).host == "one.one");  // the first sighting's DNS name stays
    CHECK(log.rows().value(a).when == QDateTime::fromSecsSinceEpoch(1765600099).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));  // newest sighting
    const QStringList order = log.keysOldestFirst();
    CHECK(order.last() == a);
    CHECK(!log.rows().contains(QStringLiteral("/usr/bin/b|TCP 10.0.0.0:80")));  // fell out of the newest 1,000
    CHECK(log.rows().contains(QStringLiteral("/usr/bin/b|TCP 10.0.5.219:80")));  // the newest b
    CHECK(!log.rows().contains(QStringLiteral("/usr/bin/c|TCP 3.3.3.3:53")));

    // The half-written line completes; the next read adds it and one more A (hits merge with the kept row).
    append(path, "\n" + line("/usr/bin/a", "1.1.1.1", 443));
    log.read(true);
    CHECK(log.rows().value(a).hits == 3);
    CHECK(log.rows().value(QStringLiteral("/usr/bin/c|TCP 3.3.3.3:53")).hits == 1);
    CHECK(!updates.isEmpty() && updates.last() == (QStringList{QStringLiteral("/usr/bin/c|TCP 3.3.3.3:53"), a}));
    CHECK(log.rows().size() == BlockLog::MAX_ROWS);
    CHECK(alerts.size() == 1 && alerts.last().second == QStringLiteral("Blocked c → TCP 3.3.3.3:53 (+1 more)"));

    // Nothing new: no update, no alert.
    const auto before = updates.size();
    log.read(true);
    CHECK(updates.size() == before && alerts.size() == 1);

    // Rotation: a shorter file starts over.
    {
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(line("/usr/bin/d", "4.4.4.4", 22));
    }
    log.read(false);
    CHECK(resets == 1);
    CHECK(log.rows().size() == 1 && log.rows().value(QStringLiteral("/usr/bin/d|TCP 4.4.4.4:22")).hits == 1);
    CHECK(alerts.size() == 1);

    // A missing file empties the rows once.
    QFile::remove(path);
    log.read(false);
    log.read(false);
    CHECK(resets == 2 && log.rows().isEmpty());

    // Tray: with no page at all, a new block reaches an alert through inotify and the settle timer.
    append(path, line("/usr/bin/e", "5.5.5.5", 25));
    QTemporaryDir dir2;
    const QString path2 = dir2.filePath(QStringLiteral("netguard.log"));
    append(path2, line("/usr/bin/old", "6.6.6.6", 1));
    QList<QString> trayAlerts;
    BlockLog tray(nullptr, path2);
    QObject::connect(&tray, &BlockLog::alert, [&](const QString &, const QString &m) { trayAlerts.append(m); });
    QCoreApplication::processEvents();
    append(path2, line("/usr/bin/new", "7.7.7.7", 443));
    CHECK(waitFor([&] { return !trayAlerts.isEmpty(); }, 5000));
    CHECK(trayAlerts == QList<QString>{QStringLiteral("Blocked new → TCP 7.7.7.7:443")});
    // A second block within the alert gap is recorded but not announced.
    append(path2, line("/usr/bin/new2", "8.8.8.8", 443));
    CHECK(waitFor([&] { return tray.rows().contains(QStringLiteral("/usr/bin/new2|TCP 8.8.8.8:443")); }, 5000));
    CHECK(trayAlerts.size() == 1);

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
