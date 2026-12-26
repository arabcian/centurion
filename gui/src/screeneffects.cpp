#include "screeneffects.h"

#include "lightingframes.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace lighting {
namespace {

constexpr double Tau = 2 * std::numbers::pi;
constexpr int Columns = SceneState::Columns, Rows = SceneState::Rows;

double unit(double v) { return std::clamp(v, 0.0, 1.0); }
double bump(double d, double width) { return std::exp(-(d / width) * (d / width)); }
double wrap(double v) { return v - std::floor(v); }
double follow(double seconds, double time) { return 1 - std::exp(-seconds / time); }

QColor hsv(double hue, double saturation, double value) {
    return QColor::fromHsvF(float(wrap(hue)), float(unit(saturation)), float(unit(value)));
}

QColor mix(const QColor &a, const QColor &b, double w) {
    w = unit(w);
    return QColor::fromRgbF(float(std::lerp(a.redF(), b.redF(), w)), float(std::lerp(a.greenF(), b.greenF(), w)),
                            float(std::lerp(a.blueF(), b.blueF(), w)));
}

QColor scaled(const QColor &c, double by) {
    by = unit(by);
    return QColor::fromRgbF(float(c.redF() * by), float(c.greenF() * by), float(c.blueF() * by));
}

// Additive light, saturating at white.
QColor plus(const QColor &a, const QColor &b) {
    return QColor::fromRgbF(std::min(1.f, a.redF() + b.redF()), std::min(1.f, a.greenF() + b.greenF()),
                            std::min(1.f, a.blueF() + b.blueF()));
}

// A screen colour as an LED can show it: full saturation for anything with a tint, `spare` hue for a grey one.
QColor jewel(QRgb color, double value, double spare = 0.6) {
    float h, s, v;
    QColor(color).getHsvF(&h, &s, &v);
    if (h < 0 || s < 0.12f) return hsv(spare, 0.55, value);
    return hsv(h, 1 - std::pow(1 - double(s), 3), value);
}

double random(unsigned n, unsigned salt) {
    quint32 x = n * 0x9e3779b1u ^ salt * 0x85ebca6bu;
    x ^= x >> 15;
    x *= 0x2c1b3c6du;
    x ^= x >> 12;
    x *= 0x297a2d39u;
    x ^= x >> 15;
    return x / 4294967296.0;
}

const SceneState::Cell &cellAt(const SceneState &s, double x, double y) {
    return s.cells[std::clamp(int(y * Rows), 0, Rows - 1) * Columns + std::clamp(int(x * Columns), 0, Columns - 1)];
}

QRgb pixelAt(const QImage &pixels, double x, double y) {
    const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(std::clamp(int(y * 36), 0, 35)));
    return line[std::clamp(int(x * 64), 0, 63)];
}

// Cells (average colour, brightness, how much changed), the leading colours and the place of the movement.
void look(const QImage &pixels, SceneState &s, double seconds) {
    const bool fresh = s.previous.isNull() || pixels != s.previous;
    const bool first = s.previous.isNull();
    std::array<double, 12> weight{}, red{}, green{}, blue{};
    double sum = 0, mx = 0, my = 0;
    for (int cy = 0; cy < Rows; ++cy) {
        for (int cx = 0; cx < Columns; ++cx) {
            auto &cell = s.cells[cy * Columns + cx];
            int r = 0, g = 0, b = 0, change = 0, light = 0;
            for (int y = cy * 4; y < cy * 4 + 4; ++y) {
                const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
                const auto *before = first ? line : reinterpret_cast<const QRgb *>(s.previous.constScanLine(y));
                for (int x = cx * 4; x < cx * 4 + 4; ++x) {
                    r += qRed(line[x]), g += qGreen(line[x]), b += qBlue(line[x]);
                    light += qGray(line[x]);
                    change += std::abs(qRed(line[x]) - qRed(before[x])) + std::abs(qGreen(line[x]) - qGreen(before[x]))
                        + std::abs(qBlue(line[x]) - qBlue(before[x]));
                }
            }
            cell.color = qRgb(r / 16, g / 16, b / 16);
            const double now = light / (16 * 255.0);
            cell.jump = fresh && !first ? now - cell.light : 0;
            cell.light = now;
            // Movement stays for a moment, so the last picture of a change is still seen.
            const double moved = fresh ? unit((change / (16 * 3.0) - 6) / 48) : 0;
            cell.motion = std::max(moved, cell.motion * std::exp(-seconds / 0.25));
            sum += cell.motion;
            mx += cell.motion * (cx + 0.5) / Columns;
            my += cell.motion * (cy + 0.5) / Rows;
            int hue, saturation, value;
            QColor(cell.color).getHsv(&hue, &saturation, &value);
            if (hue >= 0 && saturation > 40) {
                const int bin = ((hue + 15) / 30) % 12;
                const double w = saturation / 255.0 * value / 255.0 + 0.001;
                weight[bin] += w, red[bin] += w * qRed(cell.color), green[bin] += w * qGreen(cell.color), blue[bin] += w * qBlue(cell.color);
            }
        }
    }
    s.previous = pixels;
    s.energy += (unit(sum / SceneState::Cells * 4) - s.energy) * follow(seconds, 0.3);
    if (sum > 0.3) {
        const QPointF to(mx / sum, my / sum);
        s.focus += (to - s.focus) * follow(seconds, 0.12);
    }
    // The four strongest hue families; a picture with fewer gets neighbours of its strongest, never one flat colour.
    std::array<int, 12> order{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return weight[a] > weight[b]; });
    const int lead = order[0];
    double total = 0;
    std::array<double, 4> share{};
    std::array<QColor, 4> found{};
    for (int i = 0; i < 4; ++i) {
        const int bin = order[i];
        if (weight[bin] > 0.02 && weight[bin] > 0.08 * weight[lead]) {
            found[i] = jewel(qRgb(int(red[bin] / weight[bin]), int(green[bin] / weight[bin]), int(blue[bin] / weight[bin])), 1);
            share[i] = std::max(0.14, weight[bin]);
        } else {
            const double base = i && found[0].hsvHueF() >= 0 ? found[0].hsvHueF() : 0.58;
            found[i] = hsv(base + 0.09 * i, 0.9, 1);
            share[i] = i < 2 ? 0.3 : 0;
        }
        total += share[i];
    }
    const double k = s.started ? follow(seconds, 0.4) : 1;
    for (int i = 0; i < 4; ++i) {
        s.share[i] += (share[i] / total - s.share[i]) * k;
        s.palette[i] = mix(s.started ? QColor(s.palette[i]) : found[i], found[i], k).rgb();
    }
    s.started = true;
}

double meanLight(const SceneState &s) {
    double sum = 0;
    for (const auto &cell : s.cells) sum += cell.light;
    return sum / SceneState::Cells;
}

struct Lamp {
    double x, y;   // 0..1 over the field
    double u;      // x in units of the field's height, so circles stay round
    int index;
};

// The leading colours flow across the keyboard as a river, each as wide as its share of the picture.
QColor river(const Lamp &l, const SceneState &s) {
    const double at = wrap(l.x - s.phase + 0.11 * std::sin(5 * l.y + 7 * s.phase) + 0.05 * std::sin(13 * l.x + 3 * s.time));
    double start = 0;
    for (int i = 0; i < 4; ++i) {
        const double end = start + s.share[i];
        if (at < end || i == 3) {
            const QColor here(s.palette[i]);
            // Blend into the next stream at the edge, and keep a dark bank between them.
            const double edge = unit((end - at) / 0.06);
            const int next = s.share[(i + 1) % 4] > 0.01 ? (i + 1) % 4 : 0;
            return scaled(mix(QColor(s.palette[next]), here, edge), 0.55 + 0.45 * unit(std::min(at - start, end - at) / 0.07)
                              + 0.12 * std::sin(19 * l.x - 9 * s.time + 4 * l.y));
        }
        start = end;
    }
    return Qt::black;
}

// A comet hunts the movement on the screen (the pointer, a fighter, a ball) and drags a rainbow tail.
QColor comet(const Lamp &l, const SceneState &s, double aspect) {
    QColor out = hsv(0.66, 0.9, 0.05);
    for (int i = 0; i < s.items.size(); ++i) {
        const auto &p = s.items[i];
        const double fade = unit(1 - p.age / 1.1);
        const double d = std::hypot(l.u - p.x * aspect, l.y - p.y);
        const double light = bump(d, 0.07 + 0.2 * fade) * fade;
        if (light < 0.02) continue;
        float h, sat, v;
        QColor(p.color).getHsvF(&h, &sat, &v);
        QColor c = hsv(h + 0.45 * p.age, sat, light);
        if (i == s.items.size() - 1) c = mix(c, Qt::white, 0.7 * bump(d, 0.12));
        out = plus(out, c);
    }
    return out;
}

void stepComet(SceneState &s, double seconds) {
    // A quiet screen lets the comet wander in a slow figure of eight.
    const QPointF wander(0.5 + 0.42 * std::sin(0.9 * s.time), 0.5 + 0.38 * std::sin(1.8 * s.time));
    const QPointF to = s.energy > 0.04 ? s.focus : wander;
    const QPointF last = s.items.isEmpty() ? to : QPointF(s.items.last().x, s.items.last().y);
    const QPointF next = last + (to - last) * follow(seconds, 0.16);
    for (auto &p : s.items) p.age += seconds;
    s.items.removeIf([](const SceneState::Item &p) { return p.age > 1.1; });
    const QRgb color = jewel(cellAt(s, to.x(), to.y()).color, 1, 0.09 * s.time).rgb();
    // Points along the way keep the tail whole when the comet jumps.
    const int steps = std::clamp(int(std::hypot(next.x() - last.x(), next.y() - last.y()) / 0.04), 1, 6);
    for (int i = 1; i <= steps; ++i) {
        const QPointF at = last + (next - last) * (double(i) / steps);
        s.items.append({at.x(), at.y(), seconds * (steps - i) / steps, 0, 0, color});
    }
    while (s.items.size() > 40) s.items.removeFirst();
}

// Whatever changes on the screen throws paint of its colour on the keys; the splats lie on each other and dry.
void stepSplash(SceneState &s, double seconds) {
    s.owed = std::min(2.0, s.owed + seconds * 3.5);
    for (auto &p : s.items) p.age += seconds;
    s.items.removeIf([](const SceneState::Item &p) { return p.age > 0.5; });
    while (s.owed >= 1) {
        // One of the busiest patches, a different one every time.
        int best = -1;
        double score = 0.15;
        for (int i = 0; i < SceneState::Cells; ++i) {
            const double v = s.cells[i].motion * (0.3 + random(i, s.count));
            if (v > score) score = v, best = i;
        }
        if (best < 0) return;
        s.owed -= 1;
        ++s.count;
        const double x = (best % Columns + 0.5) / Columns, y = (best / Columns + 0.5) / Rows;
        s.items.append({x, y, 0, 0.3 + 0.35 * random(s.count, 3), Tau * random(s.count, 4),
                        jewel(s.cells[best].color, 1, random(s.count, 5)).rgb()});
    }
}

QColor splash(const Lamp &l, SceneState &s, double aspect, double seconds) {
    QColor &paint = s.canvas[l.index];
    paint = scaled(paint, std::pow(0.5, seconds / 3.5));
    for (const auto &p : s.items) {
        const double dx = l.u - p.x * aspect, dy = l.y - p.y;
        const double angle = std::atan2(dy, dx);
        const double reach = p.size * unit(0.35 + p.age / 0.2) * (1 + 0.3 * std::sin(3 * angle + p.seed) + 0.25 * std::sin(7 * angle - 2 * p.seed));
        if (std::hypot(dx, dy) < reach) paint = QColor(p.color);
    }
    return paint;
}

// Hollow bubbles rise from the front strip, each in the colour of the picture above its spot.
void stepBubbles(SceneState &s, const QImage &pixels, double seconds) {
    for (auto &p : s.items) {
        p.age += seconds;
        p.y -= (0.35 + 0.5 * p.size) * seconds * (1 + 1.5 * s.energy);
    }
    s.items.removeIf([](const SceneState::Item &p) { return p.y < -p.size - 0.1; });
    s.owed += seconds * (2.2 + 5 * s.energy);
    for (; s.owed >= 1; s.owed -= 1) {
        ++s.count;
        const double x = random(s.count, 11);
        QColor c = jewel(pixelAt(pixels, x, 0.15 + 0.7 * random(s.count, 12)), 1, 0.45 + 0.4 * random(s.count, 13));
        c = hsv(c.hsvHueF() + 0.16 * (random(s.count, 14) - 0.5), c.hsvSaturationF(), 1);
        if (s.items.size() < 24) s.items.append({x, 1.15, 0, 0.13 + 0.2 * random(s.count, 15), random(s.count, 16), c.rgb()});
    }
}

QColor bubbles(const Lamp &l, const SceneState &s, double aspect) {
    QColor out = scaled(QColor(s.palette[0]), 0.08);
    for (const auto &p : s.items) {
        const double sway = 0.08 * std::sin(3 * p.age + Tau * p.seed);
        const double d = std::hypot(l.u - p.x * aspect - sway, l.y - p.y);
        if (d > p.size + 0.15) continue;
        out = mix(out, QColor(p.color), bump(d - p.size, 0.07) + 0.2 * (d < p.size));
        out = mix(out, Qt::white, 0.8 * bump(std::hypot(l.u - p.x * aspect - sway + 0.4 * p.size, l.y - p.y + 0.4 * p.size), 0.06));
    }
    return out;
}

// A split-flap board: a tile whose part of the picture changes folds shut with a white edge and opens in the new colour.
void stepMosaic(SceneState &s, const QImage &pixels, double seconds) {
    for (int i = 0; i < 21; ++i) {
        const int cx = i % 7, cy = i / 7;
        auto &tile = s.tiles[i];
        int r = 0, g = 0, b = 0, n = 0;
        for (int y = cy * 12; y < cy * 12 + 12; y += 2)
            for (int x = cx * 64 / 7; x < (cx + 1) * 64 / 7; x += 2, ++n) {
                const QRgb p = pixelAt(pixels, (x + 0.5) / 64, (y + 0.5) / 36);
                r += qRed(p), g += qGreen(p), b += qBlue(p);
            }
        const double light = qGray(r / n, g / n, b / n) / 255.0;
        const QRgb now = jewel(qRgb(r / n, g / n, b / n), 0.25 + 0.75 * std::sqrt(light), 0.55 + 0.05 * cx).rgb();
        if (!tile.shown) tile.shown = tile.next = now;
        const int apart = std::abs(qRed(now) - qRed(tile.next)) + std::abs(qGreen(now) - qGreen(tile.next))
            + std::abs(qBlue(now) - qBlue(tile.next));
        if (tile.flip >= 1 && apart > 70) {
            tile.next = now;
            tile.flip = -0.05 * cx - 0.03 * cy;  // the board turns in a cascade from the left
        }
        if (tile.flip < 1) {
            tile.flip = std::min(1.0, tile.flip + seconds / 0.55);
            if (tile.flip >= 1) tile.shown = tile.next;
        }
    }
}

QColor mosaic(const Lamp &l, const SceneState &s) {
    const double x = std::min(l.x * 7, 6.999), y = std::min(l.y * 3, 2.999);
    const auto &tile = s.tiles[int(y) * 7 + int(x)];
    const double turn = unit(tile.flip);
    const double open = std::abs(1 - 2 * turn);  // 1 flat, 0 edge on
    const double off = std::abs(y - int(y) - 0.5) * 2;
    QColor c(turn < 0.5 ? tile.shown : tile.next);
    if (off > open + 0.15) c = scaled(c, 0.06);
    else if (turn > 0 && turn < 1) c = mix(c, Qt::white, 1.4 * bump(off - open, 0.3) * (1 - open));
    // Neighbours differ a little, so the board reads as tiles even when the picture is one colour.
    return (int(x) + int(y)) % 2 ? scaled(c, 0.62) : c;
}

// A radar beam turns around the middle and paints the picture it passes; the paint fades like phosphor.
QColor radar(const Lamp &l, SceneState &s, const QImage &pixels, double aspect, double seconds) {
    const double angle = wrap(std::atan2(l.y - 0.5, (l.u - aspect / 2) * 0.45) / Tau);
    const double since = wrap(s.phase - angle);  // turns since the beam was here
    if (since <= seconds / 2.4 + 0.02) s.canvas[l.index] = jewel(pixelAt(pixels, l.x, l.y), 1, 0.38 + 0.2 * l.x);
    const QColor after = scaled(s.canvas[l.index], std::exp(-since * 1.5));
    return mix(after, QColor(150, 255, 190), bump(since, 0.035));
}

// Three mirrors: the middle of the picture, folded into six slices that turn slowly, faster when something moves.
QColor prism(const Lamp &l, const SceneState &s, const QImage &pixels, double aspect) {
    const double dx = (l.u - aspect / 2) * 0.55, dy = l.y - 0.5;
    const double r = std::hypot(dx, dy);
    double slice = wrap((std::atan2(dy, dx) + s.phase) / (Tau / 6));
    slice = std::abs(2 * slice - 1);
    const double a = slice * Tau / 6 + 0.4 * s.phase;
    const double sx = 0.5 + 0.55 * r * std::cos(a), sy = 0.5 + 0.55 * r * std::sin(a);
    float h, sat, v;
    jewel(pixelAt(pixels, sx, sy), 1, 0.7 + 0.5 * slice).getHsvF(&h, &sat, &v);
    const double facet = 0.5 + 0.5 * std::cos(Tau * (1.6 * r - 0.35 * s.phase));
    return hsv(h + 0.2 * slice + 0.25 * r, std::max(double(sat), 0.85), 0.2 + 0.8 * facet * facet);
}

// A heat camera: brightness becomes black, blue, violet, red, orange, yellow, white; a ring marks the hottest spot.
QColor thermalColor(double t) {
    static const QColor stops[] = {QColor(0, 0, 12), QColor(10, 10, 150), QColor(140, 0, 190), QColor(230, 0, 40),
                                   QColor(255, 120, 0), QColor(255, 225, 0), QColor(255, 255, 220)};
    const double at = unit(t) * 6;
    const int i = std::min(5, int(at));
    return mix(stops[i], stops[i + 1], at - i);
}

QColor thermal(const Lamp &l, SceneState &s, const QImage &pixels, double aspect, double seconds) {
    double &heat = s.heat[l.index];
    const double now = qGray(pixelAt(pixels, l.x, l.y)) / 255.0 + 0.35 * cellAt(s, l.x, l.y).motion;
    heat += (now - heat) * follow(seconds, now > heat ? 0.08 : 0.45);
    QColor out = thermalColor(std::pow(unit(heat), 0.85) * 0.95);
    const double d = std::hypot(l.u - s.focus.x() * aspect, l.y - s.focus.y());
    return mix(out, QColor(0, 255, 170), bump(d - 0.22 - 0.06 * std::sin(7 * s.time), 0.05) * unit(s.energy * 4));
}

// A tank of water: a bright picture fills it, a dark one drains it, movement makes waves with foam on them.
QColor tide(const Lamp &l, const SceneState &s) {
    const double wave = (0.05 + 0.22 * s.energy) * std::sin(3.2 * l.u - 5 * s.phase)
        + (0.03 + 0.1 * s.energy) * std::sin(7.5 * l.u + 8 * s.phase);
    const double surface = 1 - s.level + wave;
    const double depth = l.y - surface;
    const QColor water(s.palette[0]), deep(s.palette[1]);
    if (depth < -0.08) return scaled(QColor(s.palette[2]), 0.05 + 0.1 * unit(l.y));
    QColor c = mix(water, deep, unit(depth * 1.4));
    c = scaled(c, 1 - 0.4 * unit(depth) + 0.3 * bump(std::sin(5 * l.u + 9 * l.y - 6 * s.phase), 0.3));
    return mix(c, QColor(210, 250, 255), bump(depth, 0.09));
}

// Lightning strikes where the picture flashes: muzzle fire, explosions, a window that opens bright.
void stepBolt(SceneState &s, double seconds) {
    for (auto &p : s.items) p.age += seconds;
    s.items.removeIf([](const SceneState::Item &p) { return p.age > 0.7; });
    s.flashWait -= seconds;
    s.owed += seconds * 1.6 * s.energy;  // lesser strikes while something moves
    int best = -1;
    double jump = 0.16;
    for (int i = 0; i < SceneState::Cells; ++i)
        if (s.cells[i].jump > jump) jump = s.cells[i].jump, best = i;
    if (best < 0 && s.owed >= 1) best = int(s.focus.y() * (Rows - 1)) * Columns + int(s.focus.x() * (Columns - 1));
    if (best < 0 || s.flashWait > 0) return;
    s.flashWait = 0.28;
    s.owed = 0;
    ++s.count;
    s.items.append({(best % Columns + 0.5) / Columns, 0, 0, unit(0.6 + jump), Tau * random(s.count, 21),
                    jewel(s.cells[best].color, 1, 0.62 + 0.3 * random(s.count, 22)).rgb()});
}

QColor bolt(const Lamp &l, const SceneState &s, const QImage &pixels, double aspect) {
    QColor out = scaled(jewel(pixelAt(pixels, l.x, l.y), 1, 0.66), 0.1);
    for (const auto &p : s.items) {
        const double fade = std::exp(-std::max(0.0, p.age - 0.12) / 0.18);
        // The path zigzags from the rear edge to the front; a branch leaves it half way down.
        const double path = p.x * aspect + 0.22 * std::asin(std::sin(7 * l.y + p.seed)) + 0.08 * std::sin(19 * l.y + 2 * p.seed);
        double d = std::abs(l.u - path);
        if (l.y > 0.45) d = std::min(d, 1.6 * std::abs(l.u - path - (l.y - 0.45) * (std::sin(p.seed) < 0 ? -1.6 : 1.6)));
        out = plus(out, scaled(QColor(p.color), (bump(d, 0.3) * 0.75 + 0.12) * fade * p.size));
        out = mix(out, Qt::white, bump(d, 0.09) * fade * p.size);
    }
    return out;
}

// Fireflies gather at the colourful lights of the picture and blink, each to its own time.
void stepFireflies(SceneState &s, double seconds) {
    std::array<int, SceneState::Cells> order{};
    for (int i = 0; i < SceneState::Cells; ++i) order[i] = i;
    std::array<double, SceneState::Cells> glow{};
    for (int i = 0; i < SceneState::Cells; ++i) {
        const QColor c(s.cells[i].color);
        glow[i] = c.valueF() * (0.3 + c.hsvSaturationF()) + 0.5 * s.cells[i].motion + 0.05 * random(i, 31);
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return glow[a] > glow[b]; });
    constexpr int Flies = 16;
    if (s.items.isEmpty())
        for (int i = 0; i < Flies; ++i) s.items.append({random(i, 32), random(i, 33), 0, 0, random(i, 34), 0});
    // Each fly takes a bright spot of its own, well apart from the others'.
    std::array<QPointF, Flies> homes{};
    int taken = 0;
    for (int i = 0; i < SceneState::Cells && taken < Flies; ++i) {
        const QPointF at((order[i] % Columns + 0.5) / Columns, (order[i] / Columns + 0.5) / Rows);
        if (std::any_of(homes.begin(), homes.begin() + taken,
                        [&](const QPointF &h) { return std::hypot(h.x() - at.x(), 0.6 * (h.y() - at.y())) < 0.2; })) continue;
        homes[taken++] = at;
    }
    for (int i = 0; i < s.items.size(); ++i) {
        auto &fly = s.items[i];
        const QPointF home = i < taken ? homes[i] : QPointF(random(i, 32), random(i, 33));
        const double a = s.time * (0.7 + fly.seed) + Tau * fly.seed;
        const double k = follow(seconds, 0.7);
        fly.x += (home.x() + 0.07 * std::sin(1.7 * a) - fly.x) * k;
        fly.y += (home.y() + 0.14 * std::sin(2.3 * a) - fly.y) * k;
        QColor c = jewel(cellAt(s, home.x(), home.y()).color, 1, 0.14 + 0.25 * fly.seed);
        c = hsv(c.hsvHueF() + 0.22 * (fly.seed - 0.5), c.hsvSaturationF(), 1);  // no two quite alike
        fly.color = (fly.color ? mix(QColor(fly.color), c, k) : c).rgb();
        fly.size = std::pow(0.5 + 0.5 * std::sin(a * 2.4), 2);
    }
}

QColor fireflies(const Lamp &l, const SceneState &s, double aspect) {
    QColor out(2, 3, 16);
    for (const auto &fly : s.items) {
        const double d = std::hypot(l.u - fly.x * aspect, l.y - fly.y);
        if (d < 0.6) out = plus(out, scaled(QColor(fly.color), bump(d, 0.13 + 0.11 * fly.size) * (0.4 + 0.6 * fly.size)));
    }
    return out;
}

// The leading colours wound into a three-armed whirlpool that spins faster the more the picture moves.
QColor vortex(const Lamp &l, const SceneState &s, double aspect) {
    const double dx = (l.u - aspect / 2) * 0.6, dy = l.y - 0.5;
    const double r = std::hypot(dx, dy);
    const double turn = 3 * std::atan2(dy, dx) / Tau + 2.2 * r - s.phase;
    const int arm = int(wrap(turn / 3) * 3);
    const double crest = std::pow(0.5 + 0.5 * std::cos(Tau * turn), 2);
    const QColor c = s.share[arm] > 0.01 ? QColor(s.palette[arm]) : hsv(QColor(s.palette[0]).hsvHueF() + 0.3, 0.9, 1);
    return mix(scaled(c, 0.04 + 0.96 * crest), Qt::white, bump(r, 0.14));
}

// The picture's colours breathe with the sound: every beat bursts from the middle.
QColor pulse(const Lamp &l, const QImage &pixels, const SceneSound &sound, double aspect) {
    const double r = std::hypot((l.u - aspect / 2) * 0.55, l.y - 0.5);
    const double light = 0.45 + sound.kick * unit(1.15 - r) + 0.45 * sound.bass * bump(r, 0.35) + 0.25 * sound.mid;
    const QColor c = jewel(pixelAt(pixels, l.x, l.y), 1, 0.55 + 0.35 * l.x);
    return mix(scaled(c, light), Qt::white, 0.5 * sound.kick * bump(r - 0.8 * (1 - sound.kick), 0.12));
}

// An equaliser painted with the picture: bass in the middle, treble at the ends, pale caps falling after.
void stepBars(SceneState &s, const SceneSound &sound, double seconds) {
    for (int i = 0; i < 16; ++i) {
        const double from = std::abs(i - 7.5) / 7.5 * 2;  // 0 bass, 1 mids, 2 treble
        const double band = from < 1 ? std::lerp(sound.bass, sound.mid, from) : std::lerp(sound.mid, sound.treble, from - 1);
        // Neighbouring bars differ, and move, so one band does not stand as a flat block.
        const double target = unit(band * (1.35 + 0.45 * std::sin(2.7 * i + 5 * s.time)) + 0.35 * sound.kick * (1 - from / 2));
        s.bars[i] = std::max(target, s.bars[i] - 2.4 * seconds);
        s.caps[i] = std::max(s.bars[i], s.caps[i] - 0.8 * seconds);
    }
}

QColor bars(const Lamp &l, const SceneState &s, const QImage &pixels, bool strip) {
    const int i = std::clamp(int(l.x * 16), 0, 15);
    const QColor c = jewel(pixelAt(pixels, l.x, 0.5), 1, 0.95 - 0.8 * std::abs(l.x - 0.5) * 2);
    if (strip) return scaled(c, 0.12 + 0.88 * s.bars[i]);
    const double height = 1 - l.y;
    QColor out = scaled(c, height <= s.bars[i] * 1.1 ? 1 - 0.3 * height : 0.05);
    if (s.caps[i] > 0.12) out = mix(out, mix(c, Qt::white, 0.6), bump(height - s.caps[i], 0.09));
    return out;
}

// Each beat (or, without sound, a sudden change) sends a ring out from the most colourful spot of the picture.
void stepShock(SceneState &s, const SceneSound &sound, double seconds) {
    for (auto &p : s.items) p.age += seconds;
    s.items.removeIf([](const SceneState::Item &p) { return p.age > 1.2; });
    s.flashWait -= seconds;
    const bool beat = sound.beats != s.beats;
    s.beats = sound.beats;
    if (!beat && !(s.energy > 0.35 && s.flashWait <= 0)) return;
    s.flashWait = 0.8;
    int best = 0;
    double score = -1;
    for (int i = 0; i < SceneState::Cells; ++i) {
        const QColor c(s.cells[i].color);
        const double v = c.valueF() * (0.2 + c.hsvSaturationF()) + s.cells[i].motion + 0.25 * random(i, s.count);
        if (v > score) score = v, best = i;
    }
    ++s.count;
    s.items.append({(best % Columns + 0.5) / Columns, (best / Columns + 0.5) / Rows, 0, 0, 0,
                    jewel(s.cells[best].color, 1, random(s.count, 41)).rgb()});
    while (s.items.size() > 5) s.items.removeFirst();
}

QColor shock(const Lamp &l, const SceneState &s, const QImage &pixels, double aspect) {
    QColor out = scaled(jewel(pixelAt(pixels, l.x, l.y), 1, 0.7), 0.1);
    for (const auto &p : s.items) {
        const double d = std::hypot(l.u - p.x * aspect, l.y - p.y), front = 2.6 * p.age;
        const double fade = unit(1 - p.age / 1.2);
        if (d < front) out = plus(out, scaled(jewel(pixelAt(pixels, l.x, l.y), 1, 0.7), 0.45 * fade * std::exp(-(front - d) / 0.35)));
        out = mix(out, mix(QColor(p.color), Qt::white, 0.4 * bump(d - front, 0.05)), bump(d - front, 0.17) * fade);
    }
    return out;
}

} // namespace

bool sceneEffect(LiveMode mode) { return mode >= LiveMode::ColourRiver && mode <= LiveMode::ScreenShockwave; }

bool hearsSound(LiveMode mode) {
    return mode == LiveMode::ScreenPulse || mode == LiveMode::ScreenBars || mode == LiveMode::ScreenShockwave;
}

QVector<QRgb> sceneColors(const LampLayout &layout, const QImage &pixels, LiveMode mode, SceneState &s,
                          const SceneSound &sound, double seconds) {
    seconds = std::clamp(seconds, 0.0, 0.5);
    s.time += seconds;
    look(pixels, s, seconds);
    const int count = layout.lamps.size();
    if (s.canvas.size() != count) s.canvas.fill(Qt::black, count);
    if (s.heat.size() != count) s.heat.fill(0, count);
    const double aspect = std::max(1.0, layout.placeAspect());
    s.level += (0.12 + 0.95 * std::pow(meanLight(s), 0.7) - s.level) * follow(seconds, 0.35);
    s.level = std::min(s.level, 0.95);
    switch (mode) {
    case LiveMode::ColourRiver: s.phase = wrap(s.phase + seconds * (0.08 + 0.45 * s.energy)); break;
    case LiveMode::MotionComet: stepComet(s, seconds); break;
    case LiveMode::PaintSplash: stepSplash(s, seconds); break;
    case LiveMode::RisingBubbles: stepBubbles(s, pixels, seconds); break;
    case LiveMode::FlipMosaic: stepMosaic(s, pixels, seconds); break;
    case LiveMode::RadarSweep: s.phase = wrap(s.phase + seconds / 2.4); break;
    case LiveMode::MirrorPrism: s.phase += seconds * (0.35 + 1.8 * s.energy); break;
    case LiveMode::WaterTank: s.phase += seconds * (0.25 + 0.7 * s.energy); break;
    case LiveMode::FlashBolt: stepBolt(s, seconds); break;
    case LiveMode::Fireflies: stepFireflies(s, seconds); break;
    case LiveMode::ColourVortex: s.phase = wrap(s.phase + seconds * (0.3 + 1.3 * s.energy)); break;
    case LiveMode::ScreenBars: stepBars(s, sound, seconds); break;
    case LiveMode::ScreenShockwave: stepShock(s, sound, seconds); break;
    default: break;
    }
    QVector<QRgb> out(count);
    for (int i = 0; i < count; ++i) {
        const QPointF p = layout.place(i);
        const Lamp l{p.x(), p.y(), p.x() * aspect, i};
        const bool strip = !layout.roles.isEmpty() && !layout.keys[i];
        QColor c;
        switch (mode) {
        case LiveMode::ColourRiver: c = river(l, s); break;
        case LiveMode::MotionComet: c = comet(l, s, aspect); break;
        case LiveMode::PaintSplash: c = splash(l, s, aspect, seconds); break;
        case LiveMode::RisingBubbles: c = bubbles(l, s, aspect); break;
        case LiveMode::FlipMosaic: c = mosaic(l, s); break;
        case LiveMode::RadarSweep: c = radar(l, s, pixels, aspect, seconds); break;
        case LiveMode::MirrorPrism: c = prism(l, s, pixels, aspect); break;
        case LiveMode::HeatCamera: c = thermal(l, s, pixels, aspect, seconds); break;
        case LiveMode::WaterTank: c = tide(l, s); break;
        case LiveMode::FlashBolt: c = bolt(l, s, pixels, aspect); break;
        case LiveMode::Fireflies: c = fireflies(l, s, aspect); break;
        case LiveMode::ColourVortex: c = vortex(l, s, aspect); break;
        case LiveMode::ScreenPulse: c = pulse(l, pixels, sound, aspect); break;
        case LiveMode::ScreenBars: c = bars(l, s, pixels, strip); break;
        case LiveMode::ScreenShockwave: c = shock(l, s, pixels, aspect); break;
        default: c = Qt::black; break;
        }
        // The LED curve of the stream lifts dim colours a lot (dark would look lit): take that out beforehand.
        out[i] = scaled(c, c.valueF()).rgb();
    }
    return out;
}

} // namespace lighting
