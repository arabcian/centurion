// Automatic process rules: priority, unknown observations and GameMode filters.
#include "../src/scenerules.h"

#include <QList>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

struct R { QString process, scene; bool gameMode = false; };
using S = std::optional<QSet<QString>>;
static QString L(const char *s) { return QString::fromLatin1(s); }

int main() {
    const QList<R> rules{{L("blender"), L("Render")}, {QString(), L("Game"), true}, {L("steam"), L("Store")}};
    const S none = QSet<QString>{}, steam = QSet<QString>{L("steam")}, both = QSet<QString>{L("steam"), L("blender")};
    auto d = scenerules::decide(rules, both, none);
    CHECK(d.known && d.scene == L("Render"));                          // first match wins over a later one
    d = scenerules::decide(rules, steam, QSet<QString>{L("game")});
    CHECK(d.known && d.scene == L("Game"));                            // any GameMode client, higher than steam
    d = scenerules::decide(rules, steam, none);
    CHECK(d.known && d.scene == L("Store"));
    d = scenerules::decide(rules, none, none);
    CHECK(d.known && d.scene.isEmpty());                               // nothing matches: baseline
    d = scenerules::decide(rules, steam, std::nullopt);
    CHECK(!d.known && d.blockedByGame);                                // unknown GameMode: steam must not win
    d = scenerules::decide(rules, std::nullopt, none);
    CHECK(!d.known && !d.blockedByGame);                               // unknown processes: no baseline either
    d = scenerules::decide(rules, both, std::nullopt);
    CHECK(d.known && d.scene == L("Render"));                          // a known higher-priority match needs no GameMode sample
    const QList<R> filtered{{L("cs2"), L("Comp"), true}};
    CHECK(scenerules::decide(filtered, none, QSet<QString>{L("other")}).scene.isEmpty());
    CHECK(scenerules::decide(filtered, none, QSet<QString>{L("cs2")}).scene == L("Comp"));
    CHECK(scenerules::decide(QList<R>{}, std::nullopt, std::nullopt).known); // no rules: nothing to observe
    return failures ? 1 : 0;
}
