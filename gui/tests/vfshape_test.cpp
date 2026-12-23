// vfshape: GPU Curve voltage parsing, SM probe summary, anomaly flags and undervolt plans. Pure functions only; no GPU, profile directory or helper.
#include "../src/vfshape.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)

using namespace vfshape;
static constexpr int MAX_OFFSET = 1000;  // nvidiatab.cpp

// 127 points, 450–1080 mV in 5 mV steps; 210 MHz idle point, then 15 MHz steps up to a 2790 MHz top.
static QVector<qint64> volts127() { QVector<qint64> v; for (int i = 0; i < 127; ++i) v.append(450000 + i * 5000); return v; }
static QVector<QPointF> base127() {
    QVector<QPointF> b;
    for (int i = 0; i < 127; ++i) b.append(QPointF(450 + i * 5, i ? std::min(2790, 915 + 15 * i) : 210));
    return b;
}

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
    const auto base = base127();
    const auto volts = volts127();
    const int start = 38;
    // 2400 MHz is point 99 of the reference (945 mV); every row below it is a real point.
    const auto steps = undervoltSteps(base, volts, start, 2400, MAX_OFFSET);
    CHECK(steps.size() == 62 && steps[0].point == 99 && steps[0].savedUv == 0 && steps[0].offset == 0 && steps[0].power == 1);
    for (int i = 1; i < steps.size(); ++i) {
        CHECK(steps[i].point == 99 - i && steps[i].savedUv == i * 5000 && steps[i].offset == i * 15);
        CHECK(steps[i].power < steps[i-1].power);
    }
    CHECK(std::abs(steps[10].power - (895.0 * 895) / (945.0 * 945)) < 1e-12);  // 50 mV lower: V²
    // The helper's offset limit ends the list; a clock between two points starts at the one that reaches it.
    CHECK(undervoltSteps(base, volts, start, 2400, 100).size() == 7);
    const auto between = undervoltSteps(base, volts, start, 2395, MAX_OFFSET);
    CHECK(between[0].point == 99 && between[0].offset == -5 && between[1].offset == 10);
    // Above the curve is an overclock, below its first shifted point there is nothing to save.
    CHECK(undervoltSteps(base, volts, start, 2791, MAX_OFFSET).isEmpty());
    CHECK(undervoltSteps(base, volts, start, 1400, MAX_OFFSET).isEmpty());
    CHECK(undervoltSteps(base, volts, start, int(base[start].y()), MAX_OFFSET).size() == 1);
    CHECK(undervoltSteps({}, {}, 0, 2400, MAX_OFFSET).isEmpty());
    CHECK(undervoltSteps(base, QVector<qint64>(5), start, 2400, MAX_OFFSET).isEmpty());

    for (const auto &step : steps) {
        const auto plan = undervolted(base, start, step, 2400);
        CHECK(plan.size() == base.size());
        for (int i = 0; i < start; ++i) CHECK(plan[i] == base[i]);  // idle points
        for (int i = start; i < plan.size(); ++i) {
            CHECK(plan[i].x() == base[i].x() && plan[i].y() <= 2400 && plan[i].y() >= plan[i-1].y());
            if (i < step.point) CHECK(plan[i].y() >= base[i].y() && plan[i].y() <= base[i].y() + step.offset);
            else CHECK(plan[i].y() == 2400);
        }
    }
    // The points below the target keep the whole offset (power-limited load runs there), and nothing jumps.
    const auto plan = undervolted(base, start, steps[10], 2400);
    for (int i = start + 11; i <= steps[10].point; ++i) CHECK(plan[i].y() == base[i].y() + 150);
    for (int i = 0; i < plan.size() - 1; ++i) CHECK(i == steps[10].point - 1 || anomaly(plan, base, i) == Anomaly::None);
    return EXIT_SUCCESS;
}

int main() {
    for (auto test : {voltage, probe, anomalies, undervolt})
        if (test() != EXIT_SUCCESS) return EXIT_FAILURE;
    return EXIT_SUCCESS;
}
