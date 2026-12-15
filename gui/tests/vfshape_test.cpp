// vfshape: GPU Curve voltage parsing, SM probe summary, anomaly flags, draft shaping
// and profile projection. Pure functions only; no GPU, profile directory or helper.
#include "../src/vfshape.h"
#include <QJsonDocument>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)

using namespace vfshape;
static constexpr int MIN_OFFSET = -2000, MAX_OFFSET = 1000;  // nvidiatab.cpp

// 127 points, 450–1080 mV in 5 mV steps; 210 MHz idle point, then 15 MHz steps up to a 2790 MHz top.
static QVector<qint64> volts127() { QVector<qint64> v; for (int i = 0; i < 127; ++i) v.append(450000 + i * 5000); return v; }
static QVector<QPointF> base127() {
    QVector<QPointF> b;
    for (int i = 0; i < 127; ++i) b.append(QPointF(450 + i * 5, i ? std::min(2790, 915 + 15 * i) : 210));
    return b;
}
static QVector<int> ids127() { QVector<int> ids; for (int i = 0; i < 127; ++i) ids.append(i); return ids; }
static QJsonObject json(const char *text) { return QJsonDocument::fromJson(text).object(); }

static int voltage() {
    const char *smi = "==============NVSMI LOG==============\n\nAttached GPUs : 1\nGPU 00000000:01:00.0\n"
                      "    Voltage\n        Graphics                          : 875.000 mV\n";
    CHECK(graphicsMillivolts(QString::fromLatin1(smi)) == 875.0);
    CHECK(graphicsMillivolts(QStringLiteral("    Voltage\n        Graphics : N/A\n")) == std::nullopt);
    CHECK(graphicsMillivolts(QStringLiteral("        Graphics : 0.000 mV\n")) == std::nullopt);
    CHECK(graphicsMillivolts(QStringLiteral("        Graphics : 87x5 mV\n")) == std::nullopt);
    CHECK(graphicsMillivolts(QStringLiteral("        Graphics : 9999.000 mV\n")) == std::nullopt);
    CHECK(graphicsMillivolts(QStringLiteral("        Memory : 875.000 mV\n")) == std::nullopt);
    CHECK(graphicsMillivolts(QString()) == std::nullopt);
    return EXIT_SUCCESS;
}

static int probe() {
    // 3 of 4 samples ≥ 5 % below the reported clock: 75 %, possible stretching.
    auto p = summarizeProbe("2000 1880.00\n2000 1890.00\n2000 1900.00\n2000 1990.00\n");
    CHECK(p.valid() && p.stretching() && p.large == 3);
    CHECK(std::abs(p.median - 5.25) < 1e-9);  // gaps 6, 5.5, 5, 0.5
    p = summarizeProbe("2000 1880\n2000 1890\n2000 1990\n2000 1995\n");
    CHECK(p.valid() && !p.stretching());
    p = summarizeProbe("2000 1880\n2000 1880\n2000 1880\n");
    CHECK(!p.valid() && !p.stretching());
    p = summarizeProbe("2000 1880\ngarbage\n0 1880\n2000 -1\n2000 20000\n2000\n2000 1880\n2000 1880\n");
    CHECK(p.gaps.size() == 3 && !p.valid());
    p = summarizeProbe("2000 1900\n2000 1800\n2000 2000\n2000 1950\n2000 1700\n");
    CHECK(std::abs(p.median - 5) < 1e-9);  // odd count: middle gap
    return EXIT_SUCCESS;
}

static int anomalies() {
    const auto base = base127();
    for (int i = 0; i < base.size(); ++i) CHECK(anomaly(base, base, i) == Anomaly::None);  // natural 210→930 jump
    auto draft = base;
    for (auto &p : draft) p.setY(p.y() - 45);  // uniform offset
    for (int i = 0; i < base.size(); ++i) CHECK(anomaly(draft, base, i) == Anomaly::None);
    // Driver quantisation: offsets wandering by 7.5/15 MHz between neighbours stay quiet.
    draft = base;
    for (int i = 0; i < draft.size(); ++i) draft[i].setY(base[i].y() + (i % 3 ? -15 : 0) + (i % 2 ? 7.5 : 0));
    for (int i = 0; i < base.size(); ++i) CHECK(anomaly(draft, base, i) == Anomaly::None);
    draft = base; draft[60].setY(draft[59].y() - 30);
    CHECK(anomaly(draft, base, 60) == Anomaly::Reversal);
    draft = base; draft[60].setY(draft[59].y() + 120);
    CHECK(anomaly(draft, base, 60) == Anomaly::AbruptRise);
    draft = base; for (int i = 60; i < draft.size(); ++i) draft[i].setY(base[i].y() - 200);
    CHECK(anomaly(draft, base, 59) == Anomaly::SharpTransition || anomaly(draft, base, 60) != Anomaly::None);
    CHECK(anomaly(draft, base, 0) == Anomaly::None && anomaly(draft, base, 127) == Anomaly::None);
    CHECK(anomaly(draft, QVector<QPointF>(), 60) == Anomaly::None);  // missing reference
    return EXIT_SUCCESS;
}

static int undervolt() {
    const auto base = base127(), original = base;
    const auto volts = volts127();
    // 900 mV is point 90 (base 2265 MHz). Width 0: points before it keep their clocks.
    auto s = shape(Undervolt, original, base, volts, {}, 900000, 2400, 0, 0, MIN_OFFSET, MAX_OFFSET);
    CHECK(s.valid && !s.deep && s.anchor == 90 && s.changed == 36);  // point 99 is already 2400
    for (int i = 0; i < 90; ++i) CHECK(s.points[i] == original[i]);
    for (int i = 90; i < 127; ++i) CHECK(s.points[i].y() == 2400 && s.points[i].x() == original[i].x());
    // Between two real points the nearest wins; a tie keeps the lower one.
    CHECK(shape(Undervolt, original, base, volts, {}, 902400, 2400, 0, 0, MIN_OFFSET, MAX_OFFSET).anchor == 90);
    CHECK(shape(Undervolt, original, base, volts, {}, 902600, 2400, 0, 0, MIN_OFFSET, MAX_OFFSET).anchor == 91);
    CHECK(shape(Undervolt, original, base, volts, {}, 902500, 2400, 0, 0, MIN_OFFSET, MAX_OFFSET).anchor == 90);
    CHECK(shape(Undervolt, original, base, volts, {}, 0, 2400, 0, 0, MIN_OFFSET, MAX_OFFSET).anchor == 0);
    CHECK(shape(Undervolt, original, base, volts, {}, 9000000, 2790, 0, 0, MIN_OFFSET, MAX_OFFSET).anchor == 126);
    for (const int width : {1, 8, 126}) {
        s = shape(Flatten, original, base, volts, {}, 900000, 2400, width, 0, MIN_OFFSET, MAX_OFFSET);
        const int start = std::max(0, 90 - width - 1);
        CHECK(s.valid);
        for (int i = 0; i <= start; ++i) CHECK(s.points[i] == original[i]);       // kept points
        for (int i = start + 1; i < 90; ++i) {                                     // eased, rising, joins the target
            CHECK(s.points[i].y() >= s.points[i-1].y() && s.points[i].y() <= 2400);
        }
        CHECK(s.points[90].y() == 2400);
    }
    // Earlier peak above the target: rejected. Inside the transition it is replaced.
    auto peaked = original; peaked[50].setY(2500);
    CHECK(!shape(Undervolt, peaked, base, volts, {}, 900000, 2400, 0, 0, MIN_OFFSET, MAX_OFFSET).valid);
    peaked = original; peaked[85].setY(2420);
    CHECK(shape(Flatten, peaked, base, volts, {}, 900000, 2400, 8, 0, MIN_OFFSET, MAX_OFFSET).valid);
    // Offset limits, compensated cap and deep offsets.
    CHECK(!shape(Undervolt, original, base, volts, {}, 900000, 3400, 0, 0, MIN_OFFSET, MAX_OFFSET).valid);
    QVector<QPointF> high(127, QPointF(0, 3000));
    for (int i = 0; i < 127; ++i) high[i].setX(base[i].x());
    CHECK(shape(Undervolt, high, high, volts, {}, 900000, 3600, 0, 400, MIN_OFFSET, MAX_OFFSET).valid);
    CHECK(!shape(Undervolt, high, high, volts, {}, 900000, 3600, 0, 401, MIN_OFFSET, MAX_OFFSET).valid);
    s = shape(Undervolt, original, base, volts, {}, 600000, 1400, 0, 0, MIN_OFFSET, MAX_OFFSET);
    CHECK(s.anchor == 30 && s.valid && s.deep);  // 2790 → 1400 at the top: −1390 MHz
    CHECK(!shape(Undervolt, original, base, QVector<qint64>(5), {}, 900000, 2400, 0, 0, MIN_OFFSET, MAX_OFFSET).valid);
    return EXIT_SUCCESS;
}

static int smooth() {
    const auto base = base127();
    const auto volts = volts127();
    auto original = base;
    for (int i = 12; i <= 18; ++i) original[i].setY(original[i].y() + 60);  // a bump
    for (int i = 42; i <= 43; ++i) original[i].setY(original[i].y() - 60);  // a dip
    QSet<int> runs;
    for (int i = 10; i <= 20; ++i) runs.insert(i);
    for (int i = 40; i <= 45; ++i) runs.insert(i);
    const auto s = shape(Smooth, original, base, volts, runs, 0, 0, 100, 0, MIN_OFFSET, MAX_OFFSET);
    CHECK(s.valid && s.changed > 0);
    for (int i = 0; i < 127; ++i) {
        if (!runs.contains(i) || i == 10 || i == 20 || i == 40 || i == 45) CHECK(s.points[i] == original[i]);
    }
    CHECK(s.points[12].y() < original[12].y() && s.points[42].y() > original[42].y());
    // Selection order does not matter: one pass over immutable inputs.
    QSet<int> reversed;
    for (int i = 45; i >= 40; --i) reversed.insert(i);
    for (int i = 20; i >= 10; --i) reversed.insert(i);
    CHECK(shape(Smooth, original, base, volts, reversed, 0, 0, 100, 0, MIN_OFFSET, MAX_OFFSET).points == s.points);
    // Uneven voltage steps: interpolate by voltage, not by index.
    auto uneven = volts; uneven[61] = uneven[60] + 1000;
    auto kink = base; kink[61].setY(kink[61].y() + 30);
    const auto u = shape(Smooth, kink, base, uneven, {60, 61, 62}, 0, 0, 100, 0, MIN_OFFSET, MAX_OFFSET);
    CHECK(u.points[61].y() == std::round(base[60].y() + (base[62].y() - base[60].y()) * 1000.0 / 10000.0));
    // Two points, disjoint points, a straight or flat range: nothing to change.
    CHECK(shape(Smooth, original, base, volts, {12, 13}, 0, 0, 100, 0, MIN_OFFSET, MAX_OFFSET).changed == 0);
    CHECK(shape(Smooth, original, base, volts, {12, 14, 16}, 0, 0, 100, 0, MIN_OFFSET, MAX_OFFSET).changed == 0);
    CHECK(shape(Smooth, base, base, volts, {60, 61, 62, 63}, 0, 0, 100, 0, MIN_OFFSET, MAX_OFFSET).changed == 0);
    auto flat = base;
    for (int i = 100; i < 127; ++i) flat[i].setY(2400);
    QSet<int> top;
    for (int i = 100; i < 127; ++i) top.insert(i);
    CHECK(shape(Smooth, flat, base, volts, top, 0, 0, 100, 0, MIN_OFFSET, MAX_OFFSET).changed == 0);
    // 1 % moves the bump less than 100 %, and never past it.
    const auto light = shape(Smooth, original, base, volts, runs, 0, 0, 1, 0, MIN_OFFSET, MAX_OFFSET);
    for (int i = 0; i < 127; ++i)
        CHECK(std::abs(light.points[i].y() - original[i].y()) <= std::abs(s.points[i].y() - original[i].y()));
    return EXIT_SUCCESS;
}

static int profiles() {
    const auto base = base127();
    const auto ids = ids127();
    auto p = projectProfile(json(R"({"name":"a","curve_deltas":{"95":-50000,"96":"-60000","97":-45500.0}})"), base, ids, MIN_OFFSET, MAX_OFFSET);
    CHECK(p.size() == 127 && p[95].y() == base[95].y() - 50 && p[96].y() == base[96].y() - 60);
    CHECK(p[97].y() == base[97].y() - 46);  // floor, as the editor loads it
    for (int i = 0; i < 95; ++i) CHECK(p[i] == base[i]);
    // Empty and missing deltas mean no offsets, as profiles::native loads them.
    CHECK(projectProfile(json(R"({"name":"a","curve_deltas":{}})"), base, ids, MIN_OFFSET, MAX_OFFSET) == base);
    CHECK(projectProfile(json(R"({"name":"a","curve_deltas":null})"), base, ids, MIN_OFFSET, MAX_OFFSET) == base);
    CHECK(projectProfile(json(R"({"name":"a","mem_offset_mhz":500})"), base, ids, MIN_OFFSET, MAX_OFFSET) == base);
    // An older profile: obsolete keys and caps do not change the curve.
    CHECK(projectProfile(json(R"({"name":"a","curve_deltas":{"95":-50000},"vram_p0_offset_mhz":500,
                                  "gpu_locked_max_mhz":2400,"gpu_clock_cap_mhz":2400,"gpu_clock_comp_mhz":90})"),
                         base, ids, MIN_OFFSET, MAX_OFFSET)[95].y() == base[95].y() - 50);
    // Flatten: every point from flatten_from up runs at flatten_mhz.
    p = projectProfile(json(R"({"name":"a","curve_deltas":{"50":-15000},"flatten_from":100,"flatten_mhz":2400})"), base, ids, MIN_OFFSET, MAX_OFFSET);
    CHECK(p.size() == 127 && p[50].y() == base[50].y() - 15 && p[99] == base[99]);
    for (int i = 100; i < 127; ++i) CHECK(p[i].y() == 2400);
    // Rejected like the helper rejects them.
    for (const char *bad : {R"({"curve_deltas":{"500":1000}})", R"({"curve_deltas":{"095":1000}})",
                            R"({"curve_deltas":{" 95":1000}})", R"({"curve_deltas":{"x":1000}})",
                            R"({"curve_deltas":{"95":1.5}})", R"({"curve_deltas":{"95":"1e3"}})",
                            R"({"curve_deltas":{"95":true}})", R"({"curve_deltas":{"95":-2000001}})",
                            R"({"curve_deltas":[1,2]})", R"({"curve_deltas":{"95":1001000}})",
                            R"({"curve_deltas":{},"flatten_from":100})", R"({"curve_deltas":{},"flatten_mhz":2400})",
                            R"({"curve_deltas":{},"flatten_from":100,"flatten_mhz":0})",
                            R"({"curve_deltas":{},"flatten_from":100,"flatten_mhz":209})",
                            R"({"curve_deltas":{},"flatten_from":100,"flatten_mhz":4001})",
                            R"({"curve_deltas":{},"flatten_from":-1,"flatten_mhz":2400})",
                            R"({"curve_deltas":{},"flatten_from":127,"flatten_mhz":2400})",
                            R"({"curve_deltas":{},"flatten_from":"100","flatten_mhz":2400})"})
        CHECK(projectProfile(json(bad), base, ids, MIN_OFFSET, MAX_OFFSET).isEmpty());
    CHECK(projectProfile(json(R"({"curve_deltas":{}})"), {}, {}, MIN_OFFSET, MAX_OFFSET).isEmpty());
    // flatten_from between active IDs selects the next one up, like the editor and the helper.
    QVector<int> sparse = ids; for (int &id : sparse) id *= 2;
    p = projectProfile(json(R"({"curve_deltas":{},"flatten_from":201,"flatten_mhz":2400})"), base, sparse, MIN_OFFSET, MAX_OFFSET);
    CHECK(p.size() == 127 && p[100] == base[100] && p[101].y() == 2400);
    return EXIT_SUCCESS;
}

int main() {
    for (auto test : {voltage, probe, anomalies, undervolt, smooth, profiles})
        if (test() != EXIT_SUCCESS) return EXIT_FAILURE;
    return EXIT_SUCCESS;
}
