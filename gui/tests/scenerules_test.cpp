// Automatic process rules: priority, unknown observations and GameMode filters.
#include "../src/scenerules.h"

#include <QList>
#include <QMap>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

struct R { QString process, scene; bool gameMode = false; };
using S = std::optional<QSet<QString>>;
static QString L(const char *s) { return QString::fromLatin1(s); }

static void powerSource() {
    QMap<QString, QString> data{{"mouse/type", "Battery"}, {"mouse/scope", "Device"},
                                {"empty/type", "Battery"}, {"empty/present", "0"}};
    QStringList entries{"mouse", "empty"};
    const auto read = [&data](const QString &key) -> std::optional<QString> {
        const auto it = data.constFind(key);
        if (it == data.cend()) return std::nullopt;
        return it.value();
    };
    CHECK(!scenerules::onAc(entries, read).has_value());
    entries << "BAT0";
    data["BAT0/type"] = "Battery";
    data["BAT0/status"] = "Unknown";
    CHECK(!scenerules::onAc(entries, read).has_value());
    data["BAT0/status"] = "Discharging";
    CHECK(scenerules::onAc(entries, read) == false);
    entries << "AC";
    data["AC/type"] = "Mains";
    CHECK(!scenerules::onAc(entries, read).has_value());
    data["AC/online"] = "";
    CHECK(!scenerules::onAc(entries, read).has_value());
    CHECK(scenerules::onAc(entries, read, true) == false);
    entries << "PD";
    data["PD/type"] = "USB";
    data["PD/online"] = "1";
    CHECK(scenerules::onAc(entries, read) == true);
    data["AC/online"] = "0";
    data["PD/online"] = "0";
    CHECK(scenerules::onAc(entries, read) == false);
}

// Every row of next(): what a rule does, given the scene in effect and the first match.
static void moves() {
    using namespace scenerules;
    const Owner none, own{L("GAME"), L("DAILY")};
    const auto move = [](const Owner &o, const char *active, const char *target, const char *fallback = "", const char *declined = "", bool ac = true) {
        return next(o, {L(active), L(target), L(fallback), L(declined), ac});
    };
    CHECK(move(own, "OTHER", "GAME").what == Do::Forget);                 // somebody applied another scene
    CHECK(move(own, "GAME", "GAME").what == Do::Nothing);
    CHECK(move(own, "GAME", "GAME", "", "", false).what == Do::Nothing);  // unplugged while the app runs
    auto m = move(own, "GAME", "");
    CHECK(m.what == Do::Return && m.scene == L("DAILY"));
    CHECK(move(own, "GAME", "DAILY").what == Do::Return);
    CHECK(move(own, "GAME", "WORK", "", "WORK").what == Do::Return);
    CHECK(move(own, "GAME", "WORK", "", "", false).what == Do::Return);   // no new rule on battery
    m = move(own, "GAME", "WORK");
    CHECK(m.what == Do::Apply && m.scene == L("WORK") && m.base == L("DAILY"));  // the way back stays
    CHECK(move({L("GAME"), L("GAME")}, "GAME", "").what == Do::Forget);   // nowhere else to go
    m = move(none, "DAILY", "");
    CHECK(m.what == Do::Nothing && m.why == Hold::None);
    CHECK(move(none, "GAME", "GAME").what == Do::Nothing);                // already active: not owned, no return
    CHECK(move(none, "DAILY", "GAME", "", "", false).why == Hold::Battery);
    m = move(none, "DAILY", "GAME", "", "GAME");
    CHECK(m.what == Do::Nothing && m.why == Hold::ByHand);
    CHECK(move(none, "", "GAME").why == Hold::NoScene);
    m = move(none, "", "GAME", "AC");
    CHECK(m.what == Do::Apply && m.base == L("AC"));
    m = move(none, "DAILY", "GAME", "AC");
    CHECK(m.what == Do::Apply && m.scene == L("GAME") && m.base == L("DAILY"));  // back to what was active, not to the AC scene
}

int main() {
    powerSource();
    moves();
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
