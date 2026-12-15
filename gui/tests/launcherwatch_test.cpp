// LauncherWatch: Heroic detection with real processes. A game needs two sweeps to start and two to end,
// centurion-gamemode PRE and POST run exactly once each, a wrapped game is skipped, and switching off or
// deleting the watch while a sweep runs is safe.
// Plain asserts (no QtTest dependency). Takes about 30 s: the sweeps run on the real 5 s timer.
#include "../src/launcherwatch.h"
#include "../src/optimizetab.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <cstdio>
#include <functional>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QString configPath;
QString OptimizeTab::configFile() { return configPath; }  // the only piece of OptimizeTab the watch uses

static bool waitFor(const std::function<bool()> &done, int ms) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return done();
}
static QStringList calls(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}
/// A `sleep 120` under `name` (its comm) with extra environment.
static QProcess *spawn(const QString &binary, const QStringList &env) {
    auto *p = new QProcess;
    QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
    for (const QString &kv : env) e.insert(kv.section(QLatin1Char('='), 0, 0), kv.section(QLatin1Char('='), 1));
    p->setProcessEnvironment(e);
    p->start(binary, {QStringLiteral("120")});
    p->waitForStarted();
    return p;
}

int main(int argc, char **argv) {
    QTemporaryDir dir;
    const QString log = dir.filePath(QStringLiteral("gamemode.log"));
    configPath = dir.filePath(QStringLiteral("tune.json"));
    // Fake centurion-gamemode: records "<verb> <game>".
    {
        QFile tool(dir.filePath(QStringLiteral("centurion-gamemode")));
        CHECK(tool.open(QIODevice::WriteOnly));
        tool.write(QStringLiteral("#!/bin/sh\necho \"$1 $CENTURION_GAME\" >> '%1'\n").arg(log).toUtf8());
        tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    qputenv("PATH", dir.path().toUtf8() + ':' + qgetenv("PATH"));
    QFile::copy(QStringLiteral("/bin/sleep"), dir.filePath(QStringLiteral("heroic")));  // comm "heroic"
    QFile::setPermissions(dir.filePath(QStringLiteral("heroic")), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    QCoreApplication app(argc, argv);

    // Not configured: no timer, no sweep.
    {
        LauncherWatch off;
        CHECK(!LauncherWatch::configured() && !off.enabled());
    }
    // Switching off and deleting while the first sweep may run.
    {
        auto *w = new LauncherWatch;
        w->setEnabled(true);
        w->setEnabled(false);
        w->setEnabled(true);
        delete w;
    }

    QProcess *launcher = spawn(dir.filePath(QStringLiteral("heroic")), {});
    QProcess *game = spawn(QStringLiteral("/bin/sleep"), {QStringLiteral("HEROIC_APP_NAME=Test Game")});
    QProcess *wrapped = spawn(QStringLiteral("/bin/sleep"), {QStringLiteral("HEROIC_APP_NAME=Wrapped"), QStringLiteral("CENTURION_WRAPPED=1")});

    LauncherWatch watch;
    QStringList started, ended;
    QObject::connect(&watch, &LauncherWatch::gameStarted, [&](const QString &n, const QString &s) { started << n + QLatin1Char('/') + s; });
    QObject::connect(&watch, &LauncherWatch::gameEnded, [&](const QString &n, const QString &s) { ended << n + QLatin1Char('/') + s; });
    QElapsedTimer t;
    t.start();
    watch.setEnabled(true);
    // First sweep (launcher + games, one process list), then the 5 s sweep: started after two.
    CHECK(waitFor([&] { return !started.isEmpty(); }, 15000));
    CHECK(t.elapsed() >= 4000);
    CHECK(started == QStringList{QStringLiteral("Test Game/Heroic")});
    CHECK(waitFor([&] { return calls(log).size() == 1; }, 5000));
    CHECK(calls(log) == QStringList{QStringLiteral("PRE Test Game")});

    // The game ends: two sweeps without it, then POST once.
    game->kill();
    game->waitForFinished();
    t.restart();
    CHECK(waitFor([&] { return !ended.isEmpty(); }, 15000));
    CHECK(t.elapsed() >= 4000);
    CHECK(ended == QStringList{QStringLiteral("Test Game/Heroic")});
    CHECK(waitFor([&] { return calls(log).size() == 2; }, 5000));
    waitFor([] { return false; }, 6000);  // one more sweep: nothing new
    CHECK(calls(log) == (QStringList{QStringLiteral("PRE Test Game"), QStringLiteral("POST Test Game")}));
    CHECK(started.size() == 1 && ended.size() == 1);

    for (QProcess *p : {launcher, wrapped}) { p->kill(); p->waitForFinished(); delete p; }
    delete game;
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
