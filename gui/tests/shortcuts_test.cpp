// Unit test for the portal trigger strings of scene shortcuts (shortcuts.h). Plain asserts.
#include "../src/shortcuts.h"
#include "../src/copilotkey.h"

#include <QGuiApplication>
#include <QTemporaryDir>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QString t(const char *portable) { return portalTrigger(QKeySequence::fromString(QLatin1String(portable), QKeySequence::PortableText)); }

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    CHECK(t("Ctrl+Alt+1") == QLatin1String("CTRL+ALT+1"));
    CHECK(t("Meta+F5") == QLatin1String("LOGO+F5"));
    CHECK(t("Ctrl+Shift+G") == QLatin1String("CTRL+SHIFT+g"));          // letters are lower-case keysyms
    CHECK(t("Alt+PgUp") == QLatin1String("ALT+Prior"));
    CHECK(t("Ctrl+Space") == QLatin1String("CTRL+space"));
    CHECK(t("Ctrl+,") == QLatin1String("CTRL+comma"));
    CHECK(t("Ctrl+Alt+1, Ctrl+Alt+2") == QLatin1String("CTRL+ALT+1"));  // only the first combination
    CHECK(t("").isEmpty());
    CHECK(GlobalShortcuts::idFor("Gaming X3D") == QLatin1String("scene:Gaming X3D"));

    // Copilot key: the combination the keyboard sends, and the keymap files that keep it F23.
    CHECK(t(copilotkey::SEQUENCE) == QLatin1String("SHIFT+LOGO+F23"));
    CHECK(QKeySequence::fromString(QLatin1String(copilotkey::SEQUENCE), QKeySequence::PortableText).toString(QKeySequence::PortableText)
          == QLatin1String(copilotkey::SEQUENCE));
    {
        using copilotkey::Keymap;
        QTemporaryDir tmp;
        const QString dir = tmp.filePath(QStringLiteral("xkb"));
        QString error;
        CHECK(copilotkey::keymap(dir) == Keymap::Missing);
        CHECK(copilotkey::install(dir, &error) && error.isEmpty());
        CHECK(copilotkey::keymap(dir) == Keymap::Ready);
        CHECK(QFile::remove(copilotkey::symbolsFile(dir)) && copilotkey::keymap(dir) == Keymap::Missing);

        const auto rules = [&](const char *text) {
            QFile f(copilotkey::rulesFile(dir));
            CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(text) > 0);
        };
        const char own[] = "! include %S/evdev\n! option = symbols\n  my:opt = +my(opt)\n";
        rules(own);
        CHECK(copilotkey::keymap(dir) == Keymap::OtherRules);
        CHECK(copilotkey::install(dir, &error));
        QFile kept(copilotkey::rulesFile(dir));
        CHECK(kept.open(QIODevice::ReadOnly) && kept.readAll() == own);   // the user's rules are never replaced
        rules("! include %S/evdev\n! model = symbols\n  * = +copilot(f23)\n");
        CHECK(copilotkey::keymap(dir) == Keymap::Ready);
    }

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::puts("shortcuts: all checks passed");
    return failures ? 1 : 0;
}
