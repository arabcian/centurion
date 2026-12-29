#pragma once
// Slow gradients between dark tones have only a few 8-bit steps to go through, and each step is a visible band.
// Here they are worked out in 16 bits and rounded against a fixed pattern of thresholds, a different one per channel:
// two neighbouring steps mix in the right share at every point, so no edge is left. Noise added after the rounding
// (the old way) only covers the edges with grain.
#include <QBrush>
#include <QColor>
#include <QGradient>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPixmapCache>
#include <QRgba64>
#include <QTransform>

#include "theme.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <vector>

namespace dither {

inline constexpr int SIDE = 128;  // a power of two

/// Thresholds in (0, 1), each used equally often, neighbours far apart (interleaved gradient noise, ranked).
/// Rows are stored twice over, so SIDE values can be read from any column. What is rounded one after the other at one
/// pixel (the backdrop, a panel's colour, its opacity) needs patterns that do not follow from each other: the same
/// one shifted does, so each of the three runs in a direction of its own.
enum class Pattern { Ground, Colour, Opacity };
template <Pattern PATTERN>
inline const float *thresholds(int y, int channel = 0) {
    static const auto table = [] {
        std::vector<float> noise(SIDE * SIDE), out(2 * SIDE * SIDE);
        const auto part = [](double v) { return v - std::floor(v); };
        for (int i = 0; i < SIDE * SIDE; ++i) {
            const int x = i % SIDE, row = i / SIDE;
            const double along = PATTERN == Pattern::Ground ? x : PATTERN == Pattern::Colour ? SIDE - 1 - x : row;
            const double across = PATTERN == Pattern::Opacity ? x : row;
            noise[size_t(i)] = float(part(52.9829189 * part(0.06711056 * along + 0.00583715 * across)));
        }
        std::vector<int> order(noise.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return noise[size_t(a)] < noise[size_t(b)]; });
        for (size_t rank = 0; rank < order.size(); ++rank) {
            const size_t row = size_t(order[rank] / SIDE), column = size_t(order[rank] % SIDE);
            out[row * 2 * SIDE + column] = out[row * 2 * SIDE + column + SIDE] = (float(rank) + 0.5f) / float(order.size());
        }
        return out;
    }();
    // Each channel reads another corner of the table: together they would only make the grain coarser.
    return table.data() + size_t((y + channel * 37) & (SIDE - 1)) * 2 * SIDE + size_t(channel * 53 % SIDE);
}

/// SIDE pixels between two rows, rounded. The highest sample is 255 and every threshold is below 1: no channel can
/// leave its byte.
inline void blend(QRgb *__restrict out, const std::array<const float *, 3> &a, const std::array<const float *, 3> &b,
                  const std::array<const float *, 3> &noise, float t) {
    int level[3][SIDE];
    for (size_t c = 0; c < 3; ++c) {
        const float *__restrict from = a[c], *__restrict to = b[c], *__restrict n = noise[c];
        int *__restrict sum = level[c];
        for (int x = 0; x < SIDE; ++x) sum[x] = int(from[x] + (to[x] - from[x]) * t + n[x]);
    }
    for (int x = 0; x < SIDE; ++x) out[x] = 0xff000000u | QRgb(level[0][x]) << 16 | QRgb(level[1][x]) << 8 | QRgb(level[2][x]);
}

/// `small` (Format_RGBX64) enlarged to `size`, smoothly, as an 8-bit picture without steps.
inline QImage enlarge(const QImage &small, const QSize &size) {
    QImage full(size, QImage::Format_RGB32);
    if (full.isNull() || small.isNull()) return full;
    const int w = size.width(), h = size.height(), sw = small.width(), sh = small.height();
    const auto locate = [](int at, int count, int of) {  // the source sample before `at`, and how far past it
        const float s = std::clamp((float(at) + 0.5f) * float(of) / float(count) - 0.5f, 0.0f, float(of - 1));
        const int first = std::min(int(s), std::max(0, of - 2));
        return std::pair(first, s - float(first));
    };
    std::vector<std::pair<int, float>> columns(static_cast<size_t>(w));
    for (int x = 0; x < w; ++x) columns[size_t(x)] = locate(x, w, sw);
    using Row = std::array<std::vector<float>, 3>;
    Row upper, lower;
    for (Row *row : {&upper, &lower}) for (auto &channel : *row) channel.resize(size_t(w + SIDE));
    const auto read = [&](Row &row, int y) {
        const auto *line = reinterpret_cast<const QRgba64 *>(small.constScanLine(std::min(y, sh - 1)));
        constexpr float SCALE = 255.0f / 65535.0f;
        for (int x = 0; x < w; ++x) {
            const auto [first, t] = columns[size_t(x)];
            const QRgba64 a = line[first], b = line[std::min(first + 1, sw - 1)];
            row[0][size_t(x)] = SCALE * (float(a.red()) + (float(b.red()) - float(a.red())) * t);
            row[1][size_t(x)] = SCALE * (float(a.green()) + (float(b.green()) - float(a.green())) * t);
            row[2][size_t(x)] = SCALE * (float(a.blue()) + (float(b.blue()) - float(a.blue())) * t);
        }
    };
    // Whole blocks of SIDE pixels, also past the right edge: a fixed count is what the compiler turns into vector code.
    std::vector<QRgb> block(static_cast<size_t>(w + SIDE));
    int held = -1;
    for (int y = 0; y < h; ++y) {
        const auto [first, t] = locate(y, h, sh);
        if (first != held) {
            if (held >= 0 && first == held + 1) std::swap(upper, lower);
            else read(upper, first);
            read(lower, first + 1);
            held = first;
        }
        const float *nr = thresholds<Pattern::Ground>(y, 0), *ng = thresholds<Pattern::Ground>(y, 1), *nb = thresholds<Pattern::Ground>(y, 2);
        for (int from = 0; from < w; from += SIDE)
            blend(block.data() + from, {upper[0].data() + from, upper[1].data() + from, upper[2].data() + from},
                  {lower[0].data() + from, lower[1].data() + from, lower[2].data() + from}, {nr, ng, nb}, t);
        std::copy_n(block.data(), w, reinterpret_cast<QRgb *>(full.scanLine(y)));
    }
    return full;
}

/// A translucent 16-bit picture (Format_RGBA64_Premultiplied) rounded for a surface of about the brightness `ground`
/// (0…255). The painter rounds once more when it lays the picture over that surface, so the opacity is spread by as
/// much as moves the result by one step. Over a light surface the colour follows the opacity: apart, the two could
/// add up to more than a byte holds. `first`: the row of the whole picture `deep` starts at, so a part of it gets
/// the same pattern.
inline QImage flatten(const QImage &deep, double ground, int first = 0) {
    QImage out(deep.size(), QImage::Format_ARGB32_Premultiplied);
    const bool light = ground > 127;
    const float reach = float(127.5 / std::max(light ? 8.0 : 32.0, light ? 255 - ground : ground));  // more would show on lines under a chart's fill
    constexpr float SCALE = 255.0f / 65535.0f;
    for (int y = 0; y < deep.height(); ++y) {
        const auto *from = reinterpret_cast<const QRgba64 *>(deep.constScanLine(y));
        auto *to = reinterpret_cast<QRgb *>(out.scanLine(y));
        const int row = y + first;
        const float *nr = thresholds<Pattern::Colour>(row, 0), *ng = thresholds<Pattern::Colour>(row, 1), *nb = thresholds<Pattern::Colour>(row, 2),
                    *na = thresholds<Pattern::Opacity>(row);
        for (int x = 0; x < deep.width(); ++x) {
            const QRgba64 c = from[x];
            const int n = x & (SIDE - 1);
            const float a = float(c.alpha()) * SCALE;
            if (a <= 0) { to[x] = 0; continue; }
            const float spread = std::min({reach, a, 255.0f - a});
            const int alpha = std::clamp(int(a + (2 * na[n] - 1) * spread + 0.5f), 0, 255);
            if (light) {
                const float part = float(alpha) / float(c.alpha());
                to[x] = qRgba(std::min(alpha, int(float(c.red()) * part + nr[n])), std::min(alpha, int(float(c.green()) * part + ng[n])),
                              std::min(alpha, int(float(c.blue()) * part + nb[n])), alpha);
                continue;
            }
            to[x] = qRgba(int(float(c.red()) * SCALE + nr[n]), int(float(c.green()) * SCALE + ng[n]), int(float(c.blue()) * SCALE + nb[n]), alpha);
        }
    }
    return out;
}

/// Fills `shape` with a gradient from `top` at `y0` to `bottom` at `y1`, without steps.
inline void fill(QPainter &p, const QPainterPath &shape, double y0, double y1, const QColor &top, const QColor &bottom, double ground) {
    if (!theme::richGraphics()) {
        p.fillPath(shape, QColor((top.red() + bottom.red()) / 2, (top.green() + bottom.green()) / 2,
                                 (top.blue() + bottom.blue()) / 2, (top.alpha() + bottom.alpha()) / 2));
        return;
    }
    const QTransform at = p.deviceTransform();
    const double scale = at.m22();
    const int height = int(std::ceil((y1 - y0) * scale));
    if (height < 1 || height > 16384 || at.type() > QTransform::TxScale || scale <= 0) {
        QLinearGradient plain(0, y0, 0, y1);
        plain.setColorAt(0, top);
        plain.setColorAt(1, bottom);
        p.fillPath(shape, plain);
        return;
    }
    const QString key = QStringLiteral("dither/%1/%2/%3/%4").arg(top.rgba(), 0, 16).arg(bottom.rgba(), 0, 16).arg(height).arg(int(ground));
    QPixmap strip;
    if (!QPixmapCache::find(key, &strip)) {
        QImage deep(SIDE, height, QImage::Format_RGBA64_Premultiplied);
        const QRgba64 a = qPremultiply(top.rgba64()), b = qPremultiply(bottom.rgba64());
        for (int y = 0; y < height; ++y) {
            const double t = (y + 0.5) / height;
            const auto mid = [t](quint16 from, quint16 to) { return quint16(std::lround(from + (double(to) - from) * t)); };
            const QRgba64 row = qRgba64(mid(a.red(), b.red()), mid(a.green(), b.green()), mid(a.blue(), b.blue()), mid(a.alpha(), b.alpha()));
            std::fill_n(reinterpret_cast<QRgba64 *>(deep.scanLine(y)), SIDE, row);
        }
        strip = QPixmap::fromImage(flatten(deep, ground));
        QPixmapCache::insert(key, strip);
    }
    // Pixel on pixel, also at a fractional screen scale: a resampled pattern would be steps again.
    const QPointF origin = at.map(QPointF(0, y0));
    QBrush brush(strip);
    brush.setTransform(QTransform::fromTranslate(std::round(origin.x()), std::round(origin.y())) * at.inverted());
    p.fillPath(shape, brush);
}

/// The same for any other gradient: `box` is filled with it, within `shape`. Only the rows that `dirty`, the
/// rectangle of the paint event, needs are worked out.
inline void fill(QPainter &p, const QPainterPath &shape, const QRectF &box, const QBrush &gradient, double ground, const QRect &dirty) {
    if (!theme::richGraphics()) return;  // light on a panel: decoration only
    const QTransform at = p.deviceTransform();
    const QRect whole = at.mapRect(box).toAlignedRect();
    if (whole.isEmpty() || at.type() > QTransform::TxScale || qint64(whole.width()) * whole.height() > 4'000'000) {
        p.save();
        p.setClipPath(shape, Qt::IntersectClip);
        p.fillRect(box, gradient);
        p.restore();
        return;
    }
    // Two rows more on each side: a fractional screen scale repaints a little past the rectangle.
    const QRect needed = whole.intersected(at.mapRect(QRectF(dirty)).toAlignedRect().adjusted(-2, -2, 2, 2));
    if (needed.isEmpty()) return;
    const QRect pixels(whole.x(), needed.y(), whole.width(), needed.height());
    QImage deep(pixels.size(), QImage::Format_RGBA64_Premultiplied);
    deep.fill(Qt::transparent);
    QPainter q(&deep);
    q.setTransform(at * QTransform::fromTranslate(-pixels.x(), -pixels.y()));
    q.fillRect(box, gradient);
    q.end();
    QBrush brush(flatten(deep, ground, pixels.y() - whole.y()));
    brush.setTransform(QTransform::fromTranslate(pixels.x(), pixels.y()) * at.inverted());
    QPainterPath edge;
    edge.addRect(at.inverted().mapRect(QRectF(whole)));  // the same path for every part: a cut one has other corner pixels
    p.fillPath(shape.intersected(edge), brush);
}

}  // namespace dither
