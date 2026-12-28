// The numbers behind the weight graph of the Optimize page: estimates, how they stand beside measurements, the total.
// The rows are samples in the helper's format, not the helper's table.
#include "../src/weightgraph.h"

#include <QJsonDocument>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace weightgraph;
static QJsonObject json(const char *text) { return QJsonDocument::fromJson(text).object(); }
static bool near(std::optional<double> a, double b) { return a && std::abs(*a - b) < 1e-9; }

static const QJsonObject SIZE = json(R"({"stock":"1024","off":{"value":"0","text":"x"},"moves":[
    {"dir":"up","to":"4096","effects":{"throughput":2,"footprint":-1}},{"dir":"down","to":"256","effects":{"latency":1}}]})");
static const QJsonObject CHOICE = json(R"({"stock":"madvise","off":null,"basis":"docs","source":"https://example.org/x","moves":[
    {"dir":"to","to":"always","effects":{"latency":2,"power":-1}}]})");

static void estimates() {
    CHECK(near(estimate(SIZE, "9", "4096", true).steps[1], 2) && near(estimate(SIZE, "9", "4096", true).steps[3], -1));
    CHECK(near(estimate(SIZE, "9", "2048", true).steps[1], 1));       // half the way on a log2 scale
    CHECK(near(estimate(SIZE, "9", "1000000", true).steps[1], 2));    // no growth past the step
    CHECK(near(estimate(SIZE, "9", "512", true).steps[0], 0.5));
    CHECK(near(estimate(SIZE, "9", "256", true).steps[1], 0) && !estimate(SIZE, "9", "256", true).steps[5]);  // spoken about elsewhere: no effect; never: no word
    const Estimate stock = estimate(SIZE, "9", "1024", true);
    CHECK(stock.known && near(stock.steps[1], 0) && !stock.steps[5]);
    CHECK(!estimate(SIZE, "9", "0", true).known && !estimate(SIZE, "9", "-1", true).known);  // "off" and "automatic" are other things
    CHECK(!estimate(SIZE, "9", "2048", false).known);                 // a choice that is not listed
    CHECK(!estimate(CHOICE, {}, "never", false).known && estimate(CHOICE, {}, "madvise", false).known);
    CHECK(!estimate({}, "1", "1", true).known && !estimate(SIZE, "9", {}, true).known);

    const QJsonObject own = json(R"({"stock":null,"moves":[{"dir":"up","to":"64","effects":{"storage":3}}]})");
    CHECK(near(estimate(own, "16", "64", true).steps[5], 3) && near(estimate(own, "16", "16", true).steps[5], 0));
    CHECK(!estimate(own, "16", "32", true).known);                    // the default depends on the machine: only what is listed
    const QJsonObject limit = json(R"({"stock":"0","moves":[{"dir":"to","to":"20","effects":{"latency":2}},{"dir":"to","to":"100","effects":{"latency":1}}]})");
    CHECK(near(estimate(limit, {}, "100", true).steps[0], 1) && !estimate(limit, {}, "10", true).known);  // a "to" value holds for itself only
    const QJsonObject zero = json(R"({"stock":"0","moves":[{"dir":"up","to":"3","effects":{"power":2}},{"dir":"down","to":"-3","effects":{"power":-2}}]})");
    CHECK(near(estimate(zero, {}, "1", true).steps[2], 1) && near(estimate(zero, {}, "-1", true).steps[2], -1));
    const QJsonObject two = json(R"({"stock":"1","moves":[{"dir":"up","to":"16","effects":{"power":-1}},{"dir":"up","to":"4","effects":{"power":3}}]})");
    CHECK(near(estimate(two, {}, "2", true).steps[2], 1.5) && near(estimate(two, {}, "8", true).steps[2], 1) && near(estimate(two, {}, "64", true).steps[2], -1));
}

static void besideMeasurements() {
    Side now, then;
    now.stock = true;
    now.estimate = estimate(CHOICE, {}, "madvise", false);
    then.estimate = estimate(CHOICE, {}, "always", false);
    Graph g = graph(now, then);
    CHECK(g[0].then && !g[0].then->measured && g[0].then->verdict.arrows == 2 && !g[0].unknown && word(g[1], true) == QStringLiteral("–"));

    // The plan's example: latency +2 and power -1 under the weights of the Gaming goal in osman's window.
    const QList<double> weights{1.20, 0.60, 0.58, 0.20, 0.50, 0.80, 0.60, 0.55, 1.00};
    const auto sum = total(g, true, weights);
    CHECK(sum && std::abs(sum->worth - 0.0786) < 1e-9 && sum->estimated && !sum->partly);
    CHECK(total(graph(now, std::nullopt), false, weights)->worth == 0);
    CHECK(std::abs(total(g, true, weights, 0.25)->worth - 0.0786 / 4) < 1e-9);  // an effect that shows seldom counts less

    // A measurement takes the place of the estimate on its axis only.
    then.measured[0] = effectwords::Effect{-0.05, 0.001};
    g = graph(now, then);
    CHECK(g[0].then->measured && g[0].then->verdict.arrows == -2 && !g[2].then->measured);
    CHECK(!word(g[0], true).startsWith(QStringLiteral("≈")) && word(g[2], true).startsWith(QStringLiteral("≈")));

    // Measured now, only guessed for the waiting value: no guess is drawn beside the measurement.
    Side was;
    was.measured[0] = effectwords::Effect{0.05, 0.001};
    was.estimate = now.estimate;
    then.measured[0].reset();
    g = graph(was, then);
    CHECK(g[0].now && !g[0].then && g[0].unknown && g[2].then && total(g, true, weights)->partly);

    // An unlisted choice: no bar and "unknown" on every axis, no total.
    then.estimate = estimate(CHOICE, {}, "never", false);
    g = graph(now, then);
    for (const Axis &a : g) CHECK(!a.then && a.unknown);
    CHECK(!total(g, true, weights));
}

static void totals() {
    const QList<double> even{1, 1, 1, 1, 1, 1};
    const auto side = [](const char *value) { Side s; s.estimate = estimate(SIZE, {}, value, true); return s; };
    // From more throughput (+2, memory -1) to less latency (+1): what was won before is lost again.
    const auto back = total(graph(side("4096"), side("256")), true, even);
    CHECK(back && std::abs(back->worth - (0.03 - 0.08 + 0.03)) < 1e-9 && !back->partly);
    // Nobody knows what runs now, so nobody knows what the change is worth. The waiting value still has its bars.
    const Graph g = graph(side("0"), side("4096"));
    CHECK(g[1].then && !g[1].unknown && !total(g, true, even));
}

static void otherStock() {
    // The distribution ships 4096: that is stock here, and going back to the kernel's default costs something.
    CHECK(near(against(SIZE, "4096", "4096", true).steps[1], 0) && near(against(SIZE, "4096", "1024", true).steps[1], -2));
    CHECK(near(against(SIZE, "1024", "4096", true).steps[1], 2));
    CHECK(near(against(SIZE, "0", "4096", true).steps[1], 2));        // stock is not described: counted from the kernel's default
}

static void forecasts() {
    const effectwords::Effects zeros{effectwords::Effect{}, effectwords::Effect{}, effectwords::Effect{}, effectwords::Effect{}};
    effectwords::Effects some = zeros;
    some[1] = effectwords::Effect{0.05, 0.01};
    // The helper answers 0 ± 0 for what it does not know: that is no measurement.
    CHECK(!forecastOf(zeros, 0, 1) && !forecastOf(some, 1, 0) && !forecastOf(some, 1, 4) && !forecastOf(some, 1, 5));
    CHECK(!forecastOf(some, 0, 1) && forecastOf(some, 1, 1));
}

static void together() {
    const Estimate a = difference(estimate(SIZE, {}, "1024", true), estimate(SIZE, {}, "4096", true));
    const Estimate b = difference(estimate(SIZE, {}, "4096", true), estimate(SIZE, {}, "1024", true));
    const Estimate c = difference(estimate(SIZE, {}, "1024", true), estimate(SIZE, {}, "2048", true));
    const auto s = strongest({{"c", c}, {"a", a}, {"b", b}});
    CHECK(s[1].good && s[1].good->key == QLatin1String("a") && s[1].good->step == 2);  // the strongest one, not 3
    CHECK(s[1].bad && s[1].bad->key == QLatin1String("b") && !s[0].good && !s[5].bad);
    CHECK(!difference(estimate(SIZE, {}, "0", true), a).known);
    CHECK(size(3) == 0.15 && size(-1) == -0.03 && std::abs(size(1.5) - 0.055) < 1e-12);
}

int main() {
    estimates();
    besideMeasurements();
    totals();
    otherStock();
    forecasts();
    together();
    if (!failures) std::puts("PASS: weight graph");
    return failures ? 1 : 0;
}
