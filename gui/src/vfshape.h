#pragma once
// Pure GPU Curve helpers shared by NvidiaTab, VfCurveWidget and their tests.
#include <QByteArray>
#include <QPointF>
#include <QRegularExpression>
#include <QString>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <optional>

namespace vfshape {

/// Graphics voltage from `nvidia-smi -q -d VOLTAGE`; N/A, zero and garbage give nothing.
inline std::optional<double> graphicsMillivolts(const QString &text) {
    static const QRegularExpression graphics(QStringLiteral(
        R"((?:^|\n)\s*Graphics\s*:\s*([0-9]+(?:\.[0-9]+)?)\s*mV\b)"));
    const double mv = graphics.match(text).captured(1).toDouble();
    if (mv < 100 || mv > 2000) return std::nullopt;
    return mv;
}

/// Summary of the probe's "reported effective" MHz lines.
struct Probe {
    QVector<double> gaps;  // 100 × (reported − effective) / reported
    int large = 0;         // gaps ≥ 5 %
    double median = 0;
    bool valid() const { return gaps.size() >= 4; }
    bool stretching() const { return valid() && large * 4 >= gaps.size() * 3; }
};
inline Probe summarizeProbe(const QByteArray &output) {
    Probe probe;
    for (const auto &line : output.split('\n')) {
        const auto pair = line.simplified().split(' ');
        if (pair.size() != 2) continue;
        const double reported = pair[0].toDouble(), effective = pair[1].toDouble();
        if (!(reported > 0 && effective > 0 && effective <= 10000)) continue;
        const double gap = 100 * (reported - effective) / reported;
        probe.gaps.append(gap);
        if (gap >= 5) ++probe.large;
    }
    if (probe.gaps.isEmpty()) return probe;
    auto sorted = probe.gaps;
    std::sort(sorted.begin(), sorted.end());
    probe.median = (sorted[sorted.size() / 2] + sorted[(sorted.size() - 1) / 2]) / 2;
    return probe;
}

enum class Anomaly { None, Reversal, AbruptRise, SharpTransition };
/// Unusual draft change at point i relative to the base curve.
inline Anomaly anomaly(const QVector<QPointF> &pts, const QVector<QPointF> &base, int i) {
    if (i <= 0 || i >= pts.size() || base.size() != pts.size()) return Anomaly::None;
    const double step = pts[i].y() - pts[i-1].y();
    const double stock = base[i].y() - base[i-1].y();
    if (step < -15 && step < stock - 15) return Anomaly::Reversal;
    if (step > std::max(90.0, stock + 75)) return Anomaly::AbruptRise;
    if (i + 1 < pts.size()) {
        const double next = pts[i+1].y() - pts[i].y();
        const double refNext = base[i+1].y() - base[i].y();
        if (std::abs((step - stock) - (next - refNext)) > 120) return Anomaly::SharpTransition;
    }
    return Anomaly::None;
}

/// One voltage at which the curve can hold a chosen clock: a real point of the curve, lowest saving first.
struct UndervoltStep {
    int point = 0;
    qint64 savedUv = 0;    // below the voltage the reference curve needs for that clock
    int offset = 0;        // MHz over the reference at this point
    double power = 1;      // dynamic power at the same clock, as a share of the reference (V²)
};
/// Every step for `clock` from point `start` up; the first one is the reference's own voltage. Empty when the
/// reference curve never reaches the clock (that would be an overclock, not an undervolt) or the input does not fit.
inline QVector<UndervoltStep> undervoltSteps(const QVector<QPointF> &base, const QVector<qint64> &volts,
                                             int start, int clock, int maxOffset) {
    QVector<UndervoltStep> steps;
    if (base.isEmpty() || base.size() != volts.size() || start < 0) return steps;
    int stock = start;
    while (stock < base.size() && base[stock].y() < clock) ++stock;
    if (stock == base.size() || volts[stock] <= 0 || (stock == start && base[start].y() > clock)) return steps;
    for (int i = stock; i >= start; --i) {
        const int offset = clock - int(base[i].y());
        if (offset > maxOffset) break;
        const double ratio = double(volts[i]) / double(volts[stock]);
        steps.append({i, volts[stock] - volts[i], offset, ratio * ratio});
    }
    return steps;
}
/// The curve of one step: the reference moved up by the step's offset, as Core offset does it, and flat at `clock`
/// from the step's point on. Points below `start` (idle) stay; the offset builds up over the first points after it,
/// so there is no jump there.
inline QVector<QPointF> undervolted(const QVector<QPointF> &base, int start, const UndervoltStep &step, int clock) {
    QVector<QPointF> out = base;
    const int ramp = std::clamp(step.point - start + 1, 1, 12);
    for (int i = std::max(0, start); i < out.size(); ++i) {
        const int offset = step.offset * std::min(i - start + 1, ramp) / ramp;
        out[i].setY(i >= step.point ? clock : std::min(clock, int(base[i].y()) + offset));
    }
    return out;
}

}  // namespace vfshape
