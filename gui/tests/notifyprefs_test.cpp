// Unit tests for the notification gate and preference persistence.
#include "../src/guisettings.h"
#include "../src/notifyprefs.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace notifyprefs;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QString none;
    CHECK(guisettings::open().fileName() == guisettings::file());  // opened by name and by path: one file
    Prefs p;  // defaults: everything shown, nothing deferred

    CHECK(decide(p, KERNEL, ERROR_LEVEL, false) == Verdict::Show);
    CHECK(decide(p, NETWORK, none, false) == Verdict::Show);
    CHECK(ALL_CATEGORIES.size() == 8);

    // A switched-off category is hidden, whatever the game state; the others are unaffected.
    p.off = {BACKUP};
    CHECK(decide(p, BACKUP, none, false) == Verdict::Hide);
    CHECK(decide(p, BACKUP, none, true) == Verdict::Hide);
    CHECK(decide(p, CURVE, none, false) == Verdict::Show);

    // Kernel alerts: "critical only" hides errors, keeps critical ones; it does not touch other categories.
    p = Prefs{};
    p.criticalOnly = true;
    CHECK(decide(p, KERNEL, ERROR_LEVEL, false) == Verdict::Hide);
    CHECK(decide(p, KERNEL, CRITICAL_LEVEL, false) == Verdict::Show);
    CHECK(decide(p, SMART, none, false) == Verdict::Show);

    // Deferral holds alerts only while a game runs.
    p = Prefs{};
    p.deferGame = true;
    CHECK(decide(p, HEAT, none, true) == Verdict::Defer);
    CHECK(decide(p, HEAT, none, false) == Verdict::Show);

    // Switched off wins over deferral.
    p.off = {HEAT};
    CHECK(decide(p, HEAT, none, true) == Verdict::Hide);

    // A file in place of the configuration directory blocks writes even as root.
    QTemporaryDir config;
    CHECK(config.isValid());
    if (config.isValid()) {
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(config.path()));
        QFile blocker(config.filePath("centurion"));
        if (blocker.open(QIODevice::WriteOnly)) {
            blocker.close();
            CHECK(!save({{BACKUP}, true, true}));
            const auto unchanged = load();
            CHECK(unchanged.off.isEmpty() && !unchanged.criticalOnly && !unchanged.deferGame);
            CHECK(blocker.remove());
            CHECK(save({{BACKUP}, true, true}));
            const auto persisted = load();
            CHECK(persisted.off == QStringList{BACKUP} && persisted.criticalOnly && persisted.deferGame);
        } else {
            CHECK(false);
        }
    }

    {   // The same for the sandbox of --simulate, as main() sets it up.
        QTemporaryDir sandbox;
        CHECK(sandbox.isValid() && qputenv("XDG_CONFIG_HOME", QFile::encodeName(sandbox.path())));
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, sandbox.path());
        CHECK(guisettings::open().fileName() == guisettings::file());
        CHECK(guisettings::file() == sandbox.path() + "/centurion/gui.ini");
    }

    if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    std::printf("notifyprefs: all checks passed\n");
    return 0;
}
