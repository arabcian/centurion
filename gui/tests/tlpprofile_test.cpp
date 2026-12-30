// pp::tlpManagesProfile(): TLP counts as a platform-profile manager only when its effective
// configuration assigns a profile; being installed is not enough. Plain asserts, QtCore only.
#include "../src/platformprofile.h"
#include "../src/profileverify.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void put(const QString &root, const QString &rel, const QByteArray &body) {
    QDir().mkpath(QFileInfo(root + rel).absolutePath());
    QFile f(root + rel);
    CHECK(f.open(QIODevice::WriteOnly));
    f.write(body);
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    {   QTemporaryDir d; const QString r = d.path();
        CHECK(!pp::tlpManagesProfile(r));                                   // not installed
        put(r, "/etc/tlp.conf", "PLATFORM_PROFILE_ON_AC=performance\n");
        CHECK(pp::tlpManagesProfile(r));                                    // configured
    }
    {   QTemporaryDir d; const QString r = d.path();
        put(r, "/usr/share/tlp/defaults.conf", "PLATFORM_PROFILE_ON_AC=\"\"\n");
        put(r, "/etc/tlp.conf", "#PLATFORM_PROFILE_ON_AC=performance\nPLATFORM_PROFILE_ON_BAT=\n");
        CHECK(!pp::tlpManagesProfile(r));                                   // installed, no profile set
    }
    {   QTemporaryDir d; const QString r = d.path();
        put(r, "/usr/share/tlp/defaults.conf", "PLATFORM_PROFILE_ON_AC=balanced\n");
        put(r, "/etc/tlp.conf", "PLATFORM_PROFILE_ON_AC=\"\"\n");
        CHECK(!pp::tlpManagesProfile(r));                                   // user override clears it
        put(r, "/etc/tlp.d/50-x.conf", "PLATFORM_PROFILE_ON_SAV='low-power' # battery saver\n");
        CHECK(pp::tlpManagesProfile(r));                                    // drop-in sets another key
    }
    {   QTemporaryDir d; const QString r = d.path();                    // the 16AFR10H layout: defaults + override
        put(r, "/usr/share/tlp/defaults.conf", "TLP_ENABLE=1\nPLATFORM_PROFILE_ON_AC=performance\nPLATFORM_PROFILE_ON_BAT=balanced\n");
        put(r, "/etc/tlp.conf", "PLATFORM_PROFILE_ON_AC=quiet\nPLATFORM_PROFILE_ON_BAT=quiet\n");
        CHECK(pp::tlpManagesProfile(r));
        put(r, "/etc/tlp.d/99-off.conf", "TLP_ENABLE=0\n");
        CHECK(!pp::tlpManagesProfile(r));                                   // TLP disabled: applies nothing
    }
    {   // Extreme under the kernel's word "performance" (Linux before 7.0), and the cases that keep their names.
        const QStringList old{"low-power", "balanced", "balanced-performance", "performance", "custom"};
        const QString gz = QStringLiteral("lenovo-wmi-gamezone");
        CHECK(pp::extremeAsPerformance(gz, old));
        CHECK(!pp::extremeAsPerformance(gz, {"low-power", "balanced", "performance", "max-power"}));
        CHECK(!pp::extremeAsPerformance(gz, {"low-power", "balanced", "performance"}));
        CHECK(!pp::extremeAsPerformance(QStringLiteral("ideapad-laptop"), old));
        CHECK(pp::meaningOf("performance", true) == "max-power" && pp::meaningOf("balanced-performance", true) == "performance");
        CHECK(pp::meaningOf("balanced", true) == "balanced" && pp::meaningOf("performance", false) == "performance");
    }
    {   using profileverify::Action; using profileverify::decide;
        const QString bal = QStringLiteral("balanced"), perf = QStringLiteral("performance"), custom = QStringLiteral("custom");
        CHECK(decide(std::nullopt, perf, false) == Action::Nothing);           // unreadable: never write
        CHECK(decide(QString(), perf, false) == Action::Nothing);
        CHECK(decide(perf, perf, true) == Action::Nothing);                     // already right
        CHECK(decide(perf, QString(), false) == Action::Nothing);               // scene sets no profile
        CHECK(decide(custom, perf, false) == Action::KeepCustom);              // external Custom survives
        CHECK(decide(custom, perf, true) == Action::KeepCustom);
        CHECK(decide(bal, perf, true) == Action::KeepTlp);                     // TLP's change stands
        CHECK(decide(bal, perf, false) == Action::Reapply);
        CHECK(decide(bal, custom, false) == Action::Reapply);                  // scene owns Custom: firmware left it
    }
    return failures ? 1 : 0;
}
