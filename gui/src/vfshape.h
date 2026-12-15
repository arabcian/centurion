#pragma once
// Pure GPU Curve helpers shared by NvidiaTab, VfCurveWidget and their tests.
#include <QByteArray>
#include <QJsonObject>
#include <QPointF>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QVector>
#include <algorithm>
#include <climits>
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

enum Mode { Undervolt = 0, Flatten = 1, Smooth = 2 };
struct Shape {
    QVector<QPointF> points;
    int anchor = 0;
    int changed = 0;
    bool valid = true;
    bool deep = false;
};
/// Preview of an undervolt target / smart flatten (target from the point nearest `uv`,
/// eased over `width` transition points) or a smoothing pass (`width` %) over the
/// interior of each selected run. Inputs are not modified.
inline Shape shape(int mode, const QVector<QPointF> &original, const QVector<QPointF> &base,
                   const QVector<qint64> &volts, const QSet<int> &selected, qint64 uv, int goal,
                   int width, int compensation, int minOffset, int maxOffset) {
    Shape s;
    s.points = original;
    const int n = int(original.size());
    if (!n || base.size() != n || volts.size() != n) { s.valid = false; return s; }
    auto &result = s.points;
    s.anchor = int(std::min_element(volts.cbegin(), volts.cend(), [uv](qint64 a, qint64 b) {
        return std::abs(a - uv) < std::abs(b - uv);
    }) - volts.cbegin());
    const int anchor = s.anchor;
    if (mode == Smooth) {
        // One symmetric pass from immutable inputs. Preserve endpoints of each run.
        for (int i = 1; i + 1 < n; ++i) {
            if (!selected.contains(i-1) || !selected.contains(i) || !selected.contains(i+1)) continue;
            const double span = double(volts[i+1] - volts[i-1]);
            if (span <= 0) continue;
            const double t = (volts[i] - volts[i-1]) / span;
            const double line = std::lerp(original[i-1].y(), original[i+1].y(), t);
            result[i].setY(std::round(std::lerp(original[i].y(), line, width / 100.)));
        }
    } else {
        const int start = std::max(0, anchor - width - 1);
        for (int i = 0; i < anchor; ++i) {
            if (i <= start) {
                if (original[i].y() > goal) s.valid = false;
                continue;
            }
            const double t = double(volts[i] - volts[start]) / std::max<qint64>(1, volts[anchor] - volts[start]);
            const double eased = t * t * (3 - 2 * t);
            result[i].setY(std::round(std::lerp(original[start].y(), double(goal), eased)));
        }
        for (int i = anchor; i < n; ++i) result[i].setY(goal);
        if (goal + compensation > 4000) s.valid = false;
    }
    for (int i = 0; i < n; ++i) {
        if (original[i] != result[i]) ++s.changed;
        const double delta = result[i].y() - base[i].y();
        if (delta < minOffset || delta > maxOffset || result[i].y() < 0) s.valid = false;
        if (delta < -1000) s.deep = true;
    }
    return s;
}

/// A saved profile's curve on `base`, before clock caps; empty when the profile does not fit.
inline QVector<QPointF> projectProfile(const QJsonObject &data, const QVector<QPointF> &base,
                                       const QVector<int> &ids, int minOffset, int maxOffset) {
    if (base.isEmpty() || ids.size() != base.size()) return {};
    // Same acceptance as profiles::native and apply: missing or null deltas are none,
    // flatten fields come together and flatten_mhz is 210–4000.
    const auto curve = data.value(QStringLiteral("curve_deltas"));
    if (!curve.isObject() && !curve.isUndefined() && !curve.isNull()) return {};
    const auto given = [&](const char *key) {
        const auto field = data.value(QLatin1String(key));
        return !field.isUndefined() && !field.isNull();
    };
    if (given("flatten_mhz") != given("flatten_from")) return {};
    for (const auto &key : {QStringLiteral("flatten_mhz"), QStringLiteral("flatten_from")}) {
        const auto field = data.value(key);
        if (!field.isUndefined() && !field.isNull() && field.toInt(-1) < 0) return {};
    }
    const auto deltas = curve.toObject();
    const int flat = data.value(QStringLiteral("flatten_mhz")).toInt();
    const int from = data.value(QStringLiteral("flatten_from")).toInt(-1);
    if (given("flatten_mhz") && (flat < 210 || flat > 4000 || from < 0 || from > ids.last())) return {};
    QVector<QPointF> result = base;
    for (auto it = deltas.begin(); it != deltas.end(); ++it) {
        bool ok;
        const int point = it.key().toInt(&ok);
        if (!ok || !ids.contains(point) || QString::number(point) != it.key()) return {};
    }
    for (int i = 0; i < ids.size(); ++i) {
        const auto v = deltas.value(QString::number(ids[i]));
        bool ok = true;
        const qint64 delta = v.isUndefined() ? 0 : v.isString() ? v.toString().toLongLong(&ok) : v.toInteger(LLONG_MAX);
        if (!ok || delta < -2000000 || delta > 1000000) return {};
        const int y = flat && ids[i] >= from ? flat : int(base[i].y()) + int(std::floor(double(delta) / 1000));
        if (y < 0 || y - base[i].y() < minOffset || y - base[i].y() > maxOffset) return {};
        result[i].setY(y);
    }
    return result;
}

}  // namespace vfshape
