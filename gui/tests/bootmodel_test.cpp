#include "../src/bootmodel.h"
#include <QCoreApplication>
#include <QTimeZone>
#include <cstdio>
#include <cstdlib>

using namespace bootmodel;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failed; } } while (0)

static QJsonObject boot(const QString &id, qint64 start, const QString &state, qint64 duration = -1, const QString &cpu = {}) {
    QJsonObject o{{"boot", id}, {"start", start}, {"state", state}, {"event_total", 0}};
    if (duration >= 0) o["duration"] = duration;
    if (!cpu.isEmpty()) o["curves"] = QJsonObject{{"cpu_co", cpu}};
    return o;
}
static qint64 at(const char *text) { return QDateTime::fromString(QLatin1String(text), QStringLiteral("yyyy-MM-dd HH:mm")).toSecsSinceEpoch(); }

int main(int argc, char **argv) {
    qputenv("TZ", "Europe/Berlin");
    QCoreApplication app(argc, argv);
    const QLocale en(QStringLiteral("en"));

    // Names.
    CHECK(curveName("profile:GAMING #798a048f") == "GAMING");
    CHECK(curveName("reset") == "Stock" && curveName("stock") == "Stock");
    CHECK(curveName("custom") == "Unsaved edits" && curveName("unknown") == "Unknown" && curveName("") == "Unknown");
    CHECK(curveName("all-core -15 #0a1b2c3d") == QStringLiteral("All cores −15"));
    CHECK(curveName("all-core 5") == "All cores +5" && curveName("all-core x") == "all-core x");
    CHECK(curveName("uvsearch 12") == "Search running" && curveName("future state") == "future state");
    CHECK(curveName("profile:A #12") == "A #12");  // part of the name, not a fingerprint

    // The same name with other values reads apart; a name with one set of values stays short.
    const Boot a = parse(boot("a", 1000, "clean", 60, "profile:X #aaaaaaaa → profile:Y #bbbbbbbb"));
    const Boot b = parse(boot("b", 2000, "clean", 60, "profile:X #cccc1234"));
    const auto twice = ambiguousNames({a, b});
    CHECK(shownName("cpu_co", "profile:X #cccc1234", twice) == QStringLiteral("X · 1234"));
    CHECK(shownName("cpu_co", "profile:Y #bbbbbbbb", twice) == "Y");
    CHECK(changesWords(a) == "1 change" && changesWords(b).isEmpty());

    // The helper keeps eight states; the real last one comes from curve_values.
    QStringList eight;
    for (int i = 0; i < 8; ++i) eight << QStringLiteral("profile:P%1").arg(i);
    QJsonObject long_ = boot("l", 3000, "unclean", 100, eight.join(QStringLiteral(" → ")));
    long_["curve_values"] = QJsonObject{{"cpu_co", QJsonObject{{"state", "all-core -18"}, {"fp", "01234567"}}}};
    const Boot l = parse(long_);
    CHECK(l.cut.value("cpu_co") && l.last.value("cpu_co") == "all-core -18 #01234567");
    CHECK(trail(l, "cpu_co").size() == 9 && trail(l, "cpu_co").last().gap && changesWords(l) == "7+ changes");
    CHECK(trail(l, "cpu_co", 4).size() == 4 && trail(l, "cpu_co", 4).last().state == "all-core -18 #01234567");
    long_["curve_values"] = QJsonObject{{"cpu_co", QJsonObject{{"state", "profile:P7"}}}};
    CHECK(!parse(long_).cut.value("cpu_co") && trail(parse(long_), "cpu_co").size() == 8);

    // Lengths.
    CHECK(lasted(40) == "40 s" && lasted(240) == "4 min" && lasted(6 * 3600 + 57 * 60) == "6 h 57 min" && lasted(65 * 3600) == "2 d 17 h");
    CHECK(outcome(parse(boot("u", 1, "weird"))) == "How this boot ended was not recorded.");
    CHECK(outcome(parse(boot("u", 1, "unclean", 940 * 60))).contains("15 h 40 min"));

    // Sums: only boots with a known end count, a boot without a length has none to average.
    const QList<Boot> some = parseAll({boot("1", 500, "running", 10), boot("2", 400, "unclean", 100), boot("3", 300, "clean", 300), boot("4", 200, "unknown"), boot("5", 100, "clean")});
    const Totals t = totals(some);
    CHECK(t.recorded == 5 && t.clean == 2 && t.unclean == 1 && t.since == 100);
    CHECK(t.average == 200 && t.longest == 2 && t.lastUnclean == 1);
    CHECK(!totals({}).cleanShare() && !totals({}).average && totals({}).longest == -1);

    // One session of days does not set the scale.
    QList<Boot> many;
    for (int i = 0; i < 40; ++i) many << parse(boot(QString::number(i), i * 100000 + 1, "clean", 3600 + i));
    many << parse(boot("x", 9999999, "clean", 65 * 3600));
    CHECK(usualLongest(many) < 4000 && usualLongest({}) == 1);

    // Suspects: half or more, two at least, and something to compare with.
    QJsonArray crashes;
    for (int i = 0; i < 5; ++i) crashes << boot(QStringLiteral("c%1").arg(i), 1000 + i, i < 3 ? "unclean" : "clean", 60, "all-core -18");
    CHECK(suspects(parseAll(crashes)).isEmpty());
    crashes << boot("d", 5000, "clean", 60, "profile:GAMING");
    auto found = suspects(parseAll(crashes));
    CHECK(found.size() == 1 && found.first().bad == 3 && found.first().ended == 5 && found.first().ids.size() == 3);
    CHECK(warning(found)->strong == QStringLiteral("“All cores −18” ended in a crash, hang or power loss 3 out of 5 times."));
    for (int i = 0; i < 2; ++i) crashes << boot(QStringLiteral("s%1").arg(i), 6000 + i, "unclean", 60);
    found = suspects(parseAll(crashes));
    CHECK(found.size() == 2 && warning(found)->strong.startsWith("2 of 2 boots without any curve"));
    CHECK(!warning({}));

    // Days: a session over midnight has two parts, one that ends at midnight sharp has one.
    auto p = pieces(parseAll({boot("n", at("2026-12-20 08:24"), "unclean", 15 * 3600 + 40 * 60)}));
    CHECK(p.size() == 2 && p[0].day == QDate(2026, 12, 20) && std::abs(p[0].from - 8.4) < 1e-6 && p[0].to == 24 && p[0].first && !p[0].last);
    CHECK(p[1].day == QDate(2026, 12, 21) && p[1].from == 0 && std::abs(p[1].to - 4 / 60.0) < 1e-6 && p[1].last);
    p = pieces(parseAll({boot("m", at("2026-12-20 20:00"), "clean", 4 * 3600)}));
    CHECK(p.size() == 1 && p[0].last && p[0].to == 24);
    p = pieces(parseAll({boot("o", at("2026-12-20 20:00"), "unknown")}));
    CHECK(p.size() == 1 && p[0].from == p[0].to);
    // Clocks go forward on 29 March 2026 and back on 25 October 2026: the wall clock counts.
    p = pieces(parseAll({boot("f", at("2026-03-29 01:00"), "clean", 2 * 3600)}));
    CHECK(p.size() == 1 && std::abs(p[0].to - 4) < 1e-6);
    p = pieces(parseAll({boot("w", at("2026-10-24 23:00"), "clean", 26 * 3600)}));
    CHECK(p.size() == 2 && p[1].to == 24);
    CHECK(span(parse(boot("n", at("2026-12-20 08:24"), "unclean", 15 * 3600 + 40 * 60)), en) == QStringLiteral("Sunday 20 December, 08:24 – 00:04"));
    CHECK(span(parse(boot("n", at("2026-12-14 08:00"), "clean", 65 * 3600)), en) == QStringLiteral("Monday 14 December, 08:00 – 17 December 01:00"));
    CHECK(dayName(QDate(2026, 12, 24), QDate(2026, 12, 24), en) == "Today" && dayName(QDate(2026, 12, 23), QDate(2026, 12, 24), en) == "Wednesday");
    CHECK(dayName(QDate(2026, 12, 17), QDate(2026, 12, 24), en) == "Thursday 17 Dec" && dayName(QDate(2025, 12, 30), QDate(2026, 1, 9), en) == "30 Dec 2025");

    // Crash records.
    CHECK(recordTitle("Panic#2 Part1\n\n<4>[  123.456789]\n<0>[  123.5][ T12] Kernel panic - not syncing: Fatal\nmore") == "Kernel panic - not syncing: Fatal");
    CHECK(recordTitle("\n\n") == "Record without readable text");

    // Flight recorder: a missing reading and a long pause break the line.
    const QJsonArray flight{QJsonObject{{"t", 100}, {"cpu_c", 50}, {"fan", QJsonArray{1000, 2000}}}, QJsonObject{{"t", 105}}, QJsonObject{{"t", 110}, {"cpu_c", 52}}, QJsonObject{{"t", 115}, {"cpu_c", 53}}, QJsonObject{{"t", 140}, {"cpu_c", 60}}};
    const auto r = readings(flight, "cpu_c", 5);
    CHECK(r.size() == 4 && !r[0].gap && r[1].gap && !r[2].gap && r[3].gap && r[0].seconds == -40 && r[3].seconds == 0);
    CHECK(readings(flight, "fan", 5).size() == 1 && readings(flight, "fan", 5).first().value == 2000 && readings({}, "x", 5).isEmpty());

    // Differences.
    QJsonObject x = boot("x", 1000, "clean", 60, "profile:A"), y = boot("y", 2000, "clean", 120, "profile:B");
    x["events"] = QJsonObject{{"aer:warn", 2}}; x["event_total"] = 2;
    x["versions"] = QJsonObject{{"kernel", "6.1"}, {"bios", "Q1"}}; y["versions"] = QJsonObject{{"kernel", "6.2"}};
    const auto differ = [](const QList<Change> &all, const QString &label) { for (const auto &c : all) if (c.label == label) return c.changed; return false; };
    const auto all = changes(x, y);
    CHECK(differ(all, "Kernel") && !differ(all, "BIOS") && differ(all, "CPU") && differ(all, "aer:warn") && !differ(all, "End"));
    y["state"] = "unclean";
    CHECK(!differ(changes(x, y), "All") && differ(changes(x, y), "End"));

    if (!failed) std::puts("bootmodel: ok");
    return failed ? 1 : 0;
}
