// Unit test for the autotune report formatting (autotunereport.cpp). Plain asserts, like int64spinbox_test.cpp.
#include "../src/autotunereport.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QTranslator>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace autotunereport;

// Marks every translated text, so data that must stay as it is shows up unmarked.
struct Marker : QTranslator {
    QString translate(const char *context, const char *source, const char *, int) const override {
        return qstrcmp(context, "AutotuneReport") ? QString() : QLatin1Char('~') + QString::fromUtf8(source);
    }
    bool isEmpty() const override { return false; }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QJsonObject rep = QJsonDocument::fromJson(R"json({
        "decisions": [
            {"key": "blk.read_ahead_kb", "value": 1024, "source": "joint", "seen": true, "alone": [0.2, 0.05], "in_context": [0.12, 0.04], "n": 5, "risk": 0},
            {"key": "cpu.epp_boost", "value": "1", "source": "pinned", "seen": null, "alone": null, "in_context": null, "n": null, "risk": 0},
            {"key": "vm.swappiness", "value": 10, "source": "estimate", "seen": false, "alone": null, "in_context": null, "n": null, "risk": -0.1}
        ],
        "scores": {"thp": [{"value": "(leave)", "u": 0}, {"value": "always", "u": -0.3}, {"value": 512, "u": 0.25}]}
    })json").object();

    // Left out for the goal and not possible here are two things; an older report knows only the second.
    const QJsonObject skips = QJsonDocument::fromJson(R"json({"skipped": [{"key": "a", "why": "no"}, {"key": "b", "why": "x", "code": "irrelevant"}]})json").object();
    CHECK(leftOut(skips, true).keys() == QStringList{"b"} && leftOut(skips, false).keys() == QStringList{"a"} && leftOut(rep, true).isEmpty());

    const auto d = decisionsByKey(rep);
    CHECK(d.size() == 3);
    CHECK(badge(d["blk.read_ahead_kb"]["source"].toString()) == "Joint");
    CHECK(badge("structural") == "Rule" && badge("measured") == "Measured" && badge("retired") == "Retired");
    CHECK(badge("researched") == "Researched" && badge("future") == "future");
    CHECK(confidence(d["blk.read_ahead_kb"]) == "+0.120 ± 0.040 · n 5");
    CHECK(confidence(d["cpu.epp_boost"]).isEmpty());
    CHECK(confidence(d["vm.swappiness"]) == "unseen");
    CHECK(confidence(QJsonObject{{"seen_unknown", true}}) == "Observability unknown");
    CHECK(confidence(QJsonObject{{"alone", QJsonArray{-0.05, 0.01}}}) == "-0.050 ± 0.010");
    CHECK(confidence(QJsonObject{{"alone", QJsonArray{QJsonValue(), 0.01}}}).isEmpty());
    CHECK(confidence(QJsonObject{{"alone", QJsonArray{0.2, -0.01}}}).isEmpty());
    CHECK(scoreTrace(QJsonArray{QJsonObject{{"value", 5}}}).isEmpty());
    CHECK(scoreTrace(rep["scores"]["thp"].toArray()) == "(leave) 0.00 → always -0.30 → 512 0.25");
    const QJsonObject withDiff = QJsonDocument::fromJson(R"json({"diff_vs_last": [
        {"key": "vm.swappiness", "from": 60, "value": 10, "why": "new data"},
        {"key": "blk.nomerges", "from": null, "value": 2, "why": "weights, context"}]})json").object();
    const auto ch = changedSinceLast(withDiff);
    CHECK(ch.size() == 2);
    CHECK(ch.value("vm.swappiness") == "was 60 (new data)");
    CHECK(ch.value("blk.nomerges") == "was not set (weights, context)");
    CHECK(changedSinceLast(rep).isEmpty());
    // A report from before the field: no decisions, the dialog keeps its old layout.
    CHECK(decisionsByKey(QJsonObject{{"rationale", QJsonObject{}}}).isEmpty());

    // A game's A/B figure: with its interval, without one (a single launch of a side), and without data.
    CHECK(frameReduction(QJsonObject{{"reduction", 3.14}, {"ci95", QJsonArray{0.4, 5.72}}}) == QStringLiteral("3.1% (0.4 … 5.7)"));
    CHECK(frameReduction(QJsonObject{{"reduction", -2.0}, {"ci95", QJsonValue::Null}}) == "-2.0% (needs two launches of each)");
    CHECK(frameReduction(QJsonObject{}) == "Unknown");

    // Labels are translated at call time; keys, values, reasons and unknown sources are not.
    CHECK(objectiveName("power") == "power" && objectiveName("other") == "other");
    Marker marker;
    app.installTranslator(&marker);
    CHECK(badge("joint") == "~Joint" && badge("future") == "future");
    CHECK(confidence(d["vm.swappiness"]) == "~unseen");
    CHECK(changedSinceLast(withDiff).value("vm.swappiness") == "~was 60 (new data)");
    CHECK(changedSinceLast(withDiff).value("blk.nomerges") == "~was ~not set (weights, context)");
    CHECK(objectiveName("power") == "~power" && objectiveName("other") == "other");
    const QJsonArray fx{QJsonObject{{"value", 1}, {"fx", QJsonObject{{"power", 0.5}}}}, QJsonObject{{"value", 2}, {"fx", QJsonObject{{"latency", 0.4}}}}};
    CHECK(tradeoff(fx[0].toObject()) == "~power +0.50");
    CHECK(decidingObjective(fx, QJsonObject{{"power", 1}}, QJsonObject{{"latency", 1}}) == "power");  // a key, not a label

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::puts("autotunereport: ok");
    return failures ? 1 : 0;
}
