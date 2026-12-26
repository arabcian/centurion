#include "screeneffects.h"

#include "lightingframes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

namespace lighting {
namespace {

constexpr double Tau = 2 * std::numbers::pi;

/// A light, 0..1 per colour as the eye sees it. More than 1 burns towards white.
struct Light {
    double r = 0, g = 0, b = 0;
    constexpr Light operator+(const Light &o) const { return {r + o.r, g + o.g, b + o.b}; }
    constexpr Light operator*(double k) const { return {r * k, g * k, b * k}; }
    Light &operator+=(const Light &o) { return *this = *this + o; }
    double peak() const { return std::max({r, g, b}); }
    double chroma() const { return peak() - std::min({r, g, b}); }
    double luma() const { return 0.3 * r + 0.59 * g + 0.11 * b; }
};
constexpr Light White{1, 1, 1};

Light mix(const Light &a, const Light &b, double t) { return a * (1 - t) + b * t; }
// The brighter of two lights, colour by colour.
Light lighten(const Light &a, const Light &b) { return {std::max(a.r, b.r), std::max(a.g, b.g), std::max(a.b, b.b)}; }
// `top` covers `bottom` as far as it is lit.
Light cover(const Light &top, const Light &bottom) { return top + bottom * std::pow(1 - std::min(1.0, top.peak()), 2); }

double unit(double v) { return std::clamp(v, 0.0, 1.0); }
double smooth(double v) { v = unit(v); return v * v * (3 - 2 * v); }
double bump(double distance, double width) { distance /= width; return std::exp(-distance * distance); }
double wrap(double turns) { return turns - std::floor(turns); }
double fade(double age, double time) { return std::exp(-std::max(0.0, age) / time); }
// The share of the way to a target covered in `seconds` by something that needs about `time` for it.
double follow(double seconds, double time) { return 1 - std::exp(-seconds / time); }

// A repeatable random value in [0, 1).
double chance(unsigned a, unsigned b = 0) {
    quint32 x = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u) * 0x85ebca6bu;
    x ^= x >> 15;
    x *= 0x2c1b3c6du;
    x ^= x >> 12;
    x *= 0x297a2d39u;
    x ^= x >> 15;
    return x / 4294967296.0;
}
// Smooth noise, 0..1, one hill or valley per unit.
double noise(double x, double y) {
    const double left = std::floor(x), top = std::floor(y), fx = smooth(x - left), fy = smooth(y - top);
    const auto at = [&](int dx, int dy) { return chance(unsigned(int(left) + dx + 4096), unsigned(int(top) + dy + 4096)); };
    return std::lerp(std::lerp(at(0, 0), at(1, 0), fx), std::lerp(at(0, 1), at(1, 1), fx), fy);
}

// A full colour of the wheel: 0 red, 1/3 green, 2/3 blue.
Light hue(double turns) {
    const double h = wrap(turns) * 6;
    return {unit(std::abs(h - 3) - 1), unit(2 - std::abs(h - 2)), unit(2 - std::abs(h - 4))};
}
double hueOf(const Light &c) {
    const double high = c.peak(), span = c.chroma();
    if (span < 1e-6) return 0;
    const double h = high == c.r ? (c.g - c.b) / span : high == c.g ? 2 + (c.b - c.r) / span : 4 + (c.r - c.g) / span;
    return wrap(h / 6);
}
// A pale colour looks white on an LED: whatever has a tint gets it in full. A grey one takes the `spare` hue.
Light vivid(const Light &c, double spare) {
    const double saturation = c.chroma() / std::max(c.peak(), 1e-6);
    if (saturation < 0.12 || c.peak() < 0.02) return hue(spare);
    return mix(White, hue(hueOf(c)), std::max(0.82, 1 - std::pow(1 - saturation, 3.5)));
}
// The same for effects that show the picture itself: what is grey there stays pale, in a shade of the `spare` hue.
Light natural(const Light &c, double spare) {
    return c.chroma() < 0.12 * c.peak() || c.peak() < 0.02 ? mix(White, hue(spare), 0.5) : vivid(c, spare);
}
// Colours from the first stop (0) to the last one (1).
template <size_t N> Light ramp(const std::array<Light, N> &stops, double at) {
    at = unit(at) * (N - 1);
    const size_t i = std::min(size_t(at), N - 2);
    return mix(stops[i], stops[i + 1], at - i);
}

// Takes out what is over. A plain loop: std::erase_if asks for unrolling, which a PGO build refuses with a warning at
// every link.
template <class T, class Over> void discard(std::vector<T> &list, Over over) {
    auto kept = list.begin();
    for (const T &item : list)
        if (!over(item)) *kept++ = item;
    list.erase(kept, list.end());
}

/// Where a light sits. The key rows lie at y = 0 (rear) to 1 (front), the light strips just outside them; x is 0..1
/// from left to right, `u` the same in units of the rows' depth, so that circles stay round.
struct Spot {
    double x, y, u;
    int id;
    bool key;
    double distance(double toX, double toY, double aspect) const { return std::hypot(u - toX * aspect, y - toY); }
};
constexpr double Rear = -0.2, Front = 1.2;

/// The lights an effect draws. A key is one; a light strip is four blocks of one colour each, because a block goes to the
/// keyboard in one report: so the strips move with the keys instead of frames behind them.
struct Board {
    std::vector<Spot> spots;
    std::vector<std::pair<int, int>> lamps;  // the first spot of a lamp and how many it shows the mean of
    double aspect = 1;

    explicit Board(const LampLayout &layout) {
        const int count = int(layout.lamps.size());
        if (count == 4) {
            // Four zones: each shows the mean of its quarter, so that small shapes still count.
            aspect = 3.2;
            for (int zone = 0; zone < 4; ++zone) {
                lamps.emplace_back(int(spots.size()), 24);
                const double middle = 0.125 + 0.75 * layout.lamps[zone].x();
                for (int i = 0; i < 24; ++i) add(middle + (i % 6 - 2.5) / 24, (i / 6) / 3.0, true);
            }
            return;
        }
        aspect = std::max(1.0, layout.placeAspect());
        std::array<std::vector<int>, 3> blocks{std::vector<int>(4, -1), std::vector<int>(4, -1), std::vector<int>(1, -1)};  // rear, front, logo
        for (int lamp = 0; lamp < count; ++lamp) {
            const QPointF p = layout.place(lamp);
            if (layout.roles.isEmpty() || layout.keys[lamp]) {
                lamps.emplace_back(add(p.x(), p.y(), true), 1);
                continue;
            }
            const LampRole role = layout.role(lamp);
            auto &strip = blocks[role == LampRole::Rear ? 0 : role == LampRole::Front ? 1 : 2];
            const int part = std::min(int(strip.size()) - 1, int(p.x() * strip.size()));
            if (strip[part] < 0) strip[part] = add((part + 0.5) / strip.size(), role == LampRole::Rear ? Rear : role == LampRole::Front ? Front : 0.5, false);
            lamps.emplace_back(strip[part], 1);
        }
    }

private:
    int add(double x, double y, bool key) {
        spots.push_back({x, y, x * aspect, int(spots.size()), key});
        return int(spots.size()) - 1;
    }
};

/// What the effects know about the picture.
struct Picture {
    static constexpr int Columns = 16, Rows = 9, Cells = Columns * Rows;
    struct Cell {
        Light color;
        double light = 0;
        double motion = 0;  // how much it changed, fading within a moment
        double jump = 0;    // how much brighter it became in this frame
        double x = 0, y = 0;
        /// How much there is to see: colour and movement.
        double pull() const { return color.peak() * (0.25 + color.chroma()) + 0.8 * motion; }
    };
    QImage pixels, previous;
    std::array<Cell, Cells> cells{};
    std::array<double, 12> hues{};  // the share of each hue family, the strongest is 1
    std::array<Light, 4> leads{};   // the picture's leading colours...
    std::array<double, 4> shares{}; // ...and how much of it they fill; 0 when it has fewer
    std::array<int, 4> families{-1, -1, -1, -1};
    double darkest = 0, middle = 0.5, brightest = 1;  // the light of its dark, middle and bright parts
    double energy = 0;              // how much moves, 0..1
    QPointF focus{0.5, 0.5};        // where it moves
    bool fresh = false, cut = false;
    double time = 0, seconds = 0;
    SceneSound sound;
    double aspect = 1;

    Light pixel(int x, int y) const {
        const QRgb p = reinterpret_cast<const QRgb *>(pixels.constScanLine(std::clamp(y, 0, 35)))[std::clamp(x, 0, 63)];
        return Light{double(qRed(p)), double(qGreen(p)), double(qBlue(p))} * (1 / 255.0);
    }
    /// The colour around a place, a key wide. Colourful pixels count for more, so an accent is not lost in grey.
    Light at(double x, double y, int reach = 1) const { return at(x, y, reach, reach); }
    Light at(double x, double y, int reachX, int reachY) const {
        const int cx = int(std::lround(unit(x) * 63)), cy = int(std::lround(unit(y) * 35));
        Light sum;
        double weight = 0;
        for (int dy = -reachY; dy <= reachY; ++dy)
            for (int dx = -reachX; dx <= reachX; ++dx) {
                const Light p = pixel(cx + dx, cy + dy);
                const double w = 0.12 + p.chroma();
                sum += p * w;
                weight += w;
            }
        return sum * (1 / weight);
    }
    double motionAt(double x, double y) const {
        x = std::clamp(x * Columns - 0.5, 0.0, Columns - 1.001);
        y = std::clamp(y * Rows - 0.5, 0.0, Rows - 1.001);
        const int i = int(y) * Columns + int(x);
        const double fx = x - int(x), fy = y - int(y);
        return std::lerp(std::lerp(cells[i].motion, cells[i + 1].motion, fx), std::lerp(cells[i + Columns].motion, cells[i + Columns + 1].motion, fx), fy);
    }
    const Cell &cell(double x, double y) const {
        return cells[std::clamp(int(y * Rows), 0, Rows - 1) * Columns + std::clamp(int(x * Columns), 0, Columns - 1)];
    }
    /// A light level between the picture's dark (0) and bright (1) parts. A flat picture has neither: there it is the
    /// level itself.
    double exposed(double light) const {
        const double span = brightest - darkest;
        return std::lerp(std::sqrt(unit(light)), unit((light - darkest) / std::max(0.05, span)), smooth(span / 0.2));
    }
    /// The n-th leading colour. A picture with fewer gets the missing ones from the first, turned by the effect's own step.
    Light lead(int n, double home, const std::array<double, 4> &steps) const {
        if (shares[n] > 0) return leads[n];
        return hue((shares[0] > 0 ? hueOf(leads[0]) : home) + steps[n]);
    }

    void look(const QImage &now, const SceneSound &heard, double elapsed) {
        const bool first = pixels.isNull();
        fresh = first || now != pixels;
        previous = std::exchange(pixels, now);
        if (first) previous = now;
        sound = heard;
        seconds = std::clamp(elapsed, 0.0, 0.5);
        time += seconds;
        if (first) time = 0;
        double moved = 0, mx = 0, my = 0, changed = 0;
        std::array<double, 12> weight{};
        std::array<Light, 12> sum{};
        std::array<double, Cells> levels{};
        for (int i = 0; i < Cells; ++i) {
            auto &cell = cells[i];
            cell.x = (i % Columns + 0.5) / Columns;
            cell.y = (i / Columns + 0.5) / Rows;
            Light color;
            double change = 0;
            for (int y = i / Columns * 4; y < i / Columns * 4 + 4; ++y) {
                const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
                const auto *before = reinterpret_cast<const QRgb *>(previous.constScanLine(y));
                for (int x = i % Columns * 4; x < i % Columns * 4 + 4; ++x) {
                    color += Light{double(qRed(line[x])), double(qGreen(line[x])), double(qBlue(line[x]))};
                    change += std::max({std::abs(qRed(line[x]) - qRed(before[x])), std::abs(qGreen(line[x]) - qGreen(before[x])),
                                        std::abs(qBlue(line[x]) - qBlue(before[x]))});
                }
            }
            cell.color = color * (1 / (16 * 255.0));
            const double light = cell.color.luma();
            cell.jump = first || !fresh ? 0 : light - cell.light;
            cell.light = levels[i] = light;
            const double now16 = fresh ? unit((change / 16 - 5) / 60) : 0;
            cell.motion = std::max(now16, cell.motion * fade(seconds, 0.25));
            changed += now16 > 0.35;
            moved += cell.motion;
            mx += cell.motion * cell.x;
            my += cell.motion * cell.y;
            if (const double chroma = cell.color.chroma(); chroma > 0.05) {
                const int family = int(std::lround(hueOf(cell.color) * 12)) % 12;
                weight[family] += chroma;
                sum[family] += cell.color * chroma;
            }
        }
        cut = !first && changed > 0.5 * Cells;
        energy += (unit(moved / Cells * 4) - energy) * follow(seconds, 0.3);
        if (moved > 0.3) focus += (QPointF(mx, my) / moved - focus) * follow(seconds, 0.12);
        std::sort(levels.begin(), levels.end());
        const double k = first || cut ? 1 : follow(seconds, 0.5);
        darkest = std::lerp(darkest, levels[Cells / 12], k);
        middle = std::lerp(middle, levels[Cells / 2], k);
        brightest = std::lerp(brightest, levels[Cells * 11 / 12], k);
        // The leading hues, each at least two families away from the others. Those already chosen stay unless another is
        // clearly stronger.
        const double strongest = std::max(*std::max_element(weight.begin(), weight.end()), 1e-6);
        for (int family = 0; family < 12; ++family) hues[family] += (weight[family] / strongest - hues[family]) * k;
        const auto standing = std::exchange(families, {-1, -1, -1, -1});
        for (int n = 0; n < 4; ++n) {
            int best = -1;
            double most = std::max(0.25, 0.05 * strongest);
            for (int family = 0; family < 12; ++family) {
                bool apart = true;
                for (int other = 0; other < n; ++other) {
                    const int gap = std::abs(families[other] - family);
                    apart &= std::min(gap, 12 - gap) >= 2;
                }
                const double w = weight[family] * (standing[n] == family ? 1.4 : 1);
                if (apart && w > most) most = w, best = family;
            }
            if (best < 0) {
                for (; n < 4; ++n) shares[n] = 0;
                break;
            }
            families[n] = best;
            const Light color = vivid(sum[best] * (1 / weight[best]), 0);
            leads[n] = shares[n] > 0 ? mix(leads[n], color, k) : color;
            shares[n] = weight[best] / strongest;
        }
    }
};

/// The frame around every effect: it looks at the picture, lets the effect move on and writes its lights.
class Show : public ScreenShow {
public:
    QByteArray frame(const LampLayout &layout, const QImage &pixels, const SceneSound &sound, double seconds,
                     std::optional<double> turns) final {
        const Board board(layout);
        picture.aspect = board.aspect;
        picture.look(pixels, sound, seconds);
        const bool started = std::exchange(spots, board.spots.size()) != board.spots.size();
        if (started) start(board.spots);
        step(board.spots);
        std::vector<Light> lights;
        lights.reserve(board.spots.size());
        for (const Spot &spot : board.spots) lights.push_back(turned(lighten(light(spot), ground()), spot, turns));
        QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
        char *to = out.data();
        for (const auto &[first, count] : board.lamps) {
            if (count == 1) {
                to = write(to, lights[first]);
                continue;
            }
            Light sum;
            for (int i = 0; i < count; ++i) sum += lights[first + i];
            const double peak = std::max(sum.peak() / count, 1e-6);
            to = write(to, sum * (std::sqrt(peak) / peak / count));
        }
        *to = '\n';
        return out;
    }

protected:
    /// Once, before the first step.
    virtual void start(const std::vector<Spot> &) {}
    /// Moves the effect on by `picture.seconds`.
    virtual void step(const std::vector<Spot> &) {}
    virtual Light light(const Spot &) const = 0;
    /// The trace of light in keys the effect leaves dark, so that they can still be read.
    virtual Light ground() const { return {0.09, 0.09, 0.16}; }
    /// "Rotate colors" turns all colours of an effect together, so its contrasts survive.
    virtual Light turned(const Light &light, const Spot &, std::optional<double> turns) const {
        if (!turns || light.chroma() < 1e-6) return light;
        const double grey = std::min({light.r, light.g, light.b});
        return Light{grey, grey, grey} + hue(hueOf(light) + *turns) * light.chroma();
    }
    Picture picture;

private:
    // Writes a light as the LEDs need it. An LED at half its drive looks far brighter than half, so the curve bends
    // down: dark stays dark and colours stay pure.
    static char *write(char *to, Light light) {
        if (const double peak = light.peak(); peak > 1) light = mix(light * (1 / peak), White, std::min(0.7, 0.6 * (peak - 1)));
        constexpr char digits[] = "0123456789abcdef";
        for (const double channel : {light.r, light.g, light.b}) {
            const int value = int(std::lround(255 * std::pow(unit(channel), 1.5)));
            *to++ = digits[value >> 4];
            *to++ = digits[value & 15];
        }
        return to;
    }
    size_t spots = 0;
};

// ── The effects ──

// Screen reactive: the picture itself, key by key, with its contrast and colours carried over to LEDs.
class Mirror : public Show {
    double gain = 1;
    void step(const std::vector<Spot> &) override {
        double high = 0;
        for (const auto &cell : picture.cells) high = std::max(high, cell.color.peak());
        gain = std::lerp(gain, 1 / std::max(0.4, high), follow(picture.seconds, 0.4));
    }
    Light light(const Spot &p) const override {
        const Light c = picture.at(p.x, p.y);
        const double saturation = c.chroma() / std::max(c.peak(), 1e-6);
        const Light pure = c.chroma() > 0.02 ? hue(hueOf(c)) : White;
        return mix(White, pure, 1 - std::pow(1 - saturation, 2.2)) * std::pow(unit(c.peak() * gain), 0.75);
    }
    Light ground() const override { return picture.lead(0, 0.6, {}) * 0.16; }
    // Spreads a picture of one colour over the wheel; a grey one gets a tint.
    Light turned(const Light &light, const Spot &p, std::optional<double> turns) const override {
        if (!turns) return light;
        const double peak = light.peak(), saturation = light.chroma() / std::max(peak, 1e-6);
        return mix(White, hue(hueOf(light) + *turns + 0.42 * p.x + 0.12 * p.y), 0.7 + 0.3 * saturation) * peak;
    }
};

// Edge light: the bottom edge of the picture pours over the hinge and runs down the keys, so every change there comes
// towards the hands as a wave. A bright edge reaches further.
class EdgeSpill : public Show {
    static constexpr int Columns = 16;
    static constexpr double RowTime = 0.07;
    struct Drop {
        Light color;
        double level = 0, crest = 0;
    };
    std::array<std::array<Drop, Columns>, 10> rows{};
    double due = 0;
    std::array<Drop, Columns> edge() const {
        // The picture above a letterbox bar.
        int bottom = 36;
        for (; bottom > 28; --bottom) {
            int lit = 0;
            for (int x = 0; x < 64; ++x) lit += picture.pixel(x, bottom - 1).luma() > 0.025;
            if (lit >= 4) break;
        }
        std::array<Drop, Columns> out{};
        for (int column = 0; column < Columns; ++column) {
            Light sum;
            double weight = 0, level = 0;
            for (int y = bottom - 7; y < bottom; ++y)
                for (int x = column * 4 - 1; x < column * 4 + 5; ++x) {
                    const Light c = picture.pixel(x, y);
                    const double w = 0.05 + c.chroma();
                    sum += c * w, weight += w, level += c.peak();
                }
            out[column] = {vivid(sum * (1 / weight), 0.58), level / 42, 0};
        }
        double high = 0.4;
        for (const Drop &drop : out) high = std::max(high, drop.level);
        for (Drop &drop : out) drop.level = std::sqrt(drop.level / high);
        return out;
    }
    void start(const std::vector<Spot> &) override { rows.fill(edge()); }
    void step(const std::vector<Spot> &) override {
        for (due += picture.seconds; due >= RowTime; due -= RowTime) {
            auto now = edge();
            for (int x = 0; x < Columns; ++x) {
                const Light away = now[x].color + rows[0][x].color * -1;
                const double change = std::max({std::abs(away.r), std::abs(away.g), std::abs(away.b), 1.5 * std::abs(now[x].level - rows[0][x].level)});
                now[x].crest = std::max(change > 0.25 ? unit(change) : 0, 0.45 * rows[0][x].crest);
            }
            std::move_backward(rows.begin(), rows.end() - 1, rows.end());
            rows[0] = now;
        }
    }
    Light light(const Spot &p) const override {
        const double depth = (p.y - Rear) / (Front - Rear), row = std::min(depth * 8 + due / RowTime, 8.999);
        const int x = std::min(int(p.x * Columns), Columns - 1);
        const Drop &a = rows[int(row)][x], &b = rows[int(row) + 1][x];
        const double t = row - int(row), level = std::lerp(a.level, b.level, t), crest = std::lerp(a.crest, b.crest, t);
        const double reach = std::exp(-std::pow(depth / (0.32 + 0.55 * level), 2));
        const double ripple = 0.8 + 0.2 * std::cos(Tau * (2.1 * depth - 0.9 * picture.time) + 1.6 * std::sin(Tau * p.x + 0.4 * picture.time));
        const Light color = mix(a.color, b.color, t);
        return hue(hueOf(color) + 0.13 * depth) * (reach * ripple * (0.35 + 0.65 * level) + 0.9 * crest) + White * (0.35 * crest);
    }
};

// Motion embers: a fire that lives on movement. Whatever moves is fuel, the flames drift to the rear and cool on the
// way; on a still picture a bed of coals glows at the front.
class Embers : public Show {
    static constexpr int Columns = 20, Rows = 8;  // rear strip, six rows of keys, front strip
    std::array<std::array<double, Columns>, Rows> heat{};
    double at(double x, double y) const {
        x = std::clamp(x, 0.0, Columns - 1.001), y = std::clamp(y, 0.0, Rows - 1.001);
        const auto &a = heat[int(y)], &b = heat[int(y) + 1];
        const double fx = x - int(x);
        return std::lerp(std::lerp(a[int(x)], a[int(x) + 1], fx), std::lerp(b[int(x)], b[int(x) + 1], fx), y - int(y));
    }
    void step(const std::vector<Spot> &) override {
        const double t = picture.time, rise = 5 * picture.seconds, cooling = fade(picture.seconds, 0.55);
        auto next = heat;
        for (int y = 0; y < Rows; ++y)
            for (int x = 0; x < Columns; ++x) {
                const double sway = 0.8 * (noise(0.4 * x + 20, 0.5 * y + 1.3 * t) - 0.5);
                const double coals = y < Rows - 3 ? 0 : (0.16 + 0.10 * (y - (Rows - 3))) * (0.45 + 0.9 * noise(0.8 * x + 7, 1.1 * t + 3 * y));
                const double fuel = std::pow(picture.motionAt((x + 0.5) / Columns, (y - 0.5) / (Rows - 2)), 0.6);
                next[y][x] = std::max({at(x + sway, y + rise) * cooling, fuel, coals});
            }
        heat = next;
    }
    Light light(const Spot &p) const override {
        static constexpr std::array<Light, 6> fire{{{0.03, 0, 0.01}, {0.42, 0.02, 0}, {0.95, 0.10, 0}, {1, 0.42, 0}, {1, 0.78, 0.08}, {1, 1, 0.75}}};
        const double lick = noise(1.6 * p.u * 3 + 11, 3 * p.y + 6 * picture.time) - 0.5;
        return ramp(fire, at(p.x * Columns - 0.5, (p.y + 0.2) * 5) * (1 + 0.5 * lick));
    }
    Light ground() const override { return {0.17, 0.02, 0.03}; }
};

// Stained glass: a church window. Every pane takes the pigment closest to its part of the picture, dark lead lies
// between the panes and a sunbeam wanders across.
class Glass : public Show {
    static constexpr int Columns = 6, Rows = 3, Panes = Columns * Rows;
    std::array<Light, Panes> panes{};
    double beam = 0;
    static double middleX(int pane) { return (pane % Columns + 0.5 + 0.55 * (chance(unsigned(pane), 3) - 0.5) + (pane / Columns % 2 ? 0.25 : -0.25)) / Columns; }
    static double middleY(int pane) { return (pane / Columns + 0.5 + 0.4 * (chance(unsigned(pane), 4) - 0.5)) / Rows; }
    void step(const std::vector<Spot> &) override {
        static constexpr std::array<Light, 7> pigments{{{1, 0.02, 0.10}, {1, 0.38, 0}, {1, 0.80, 0}, {0, 0.85, 0.20}, {0, 0.85, 0.85}, {0.02, 0.15, 1}, {0.62, 0, 1}}};
        static constexpr std::array<double, 7> hues{0.98, 0.07, 0.14, 0.36, 0.50, 0.63, 0.79};
        for (int pane = 0; pane < Panes; ++pane) {
            const Light c = picture.at(middleX(pane), middleY(pane), 4);
            // Neutral glass is set in the window's own order of colours.
            size_t pigment = size_t(7 * chance(unsigned(pane), 8));
            if (c.chroma() > 0.10 * c.peak() && c.peak() > 0.04) {
                double nearest = 1;
                for (size_t i = 0; i < hues.size(); ++i) {
                    const double d = std::abs(wrap(hues[i] - hueOf(c) + 0.5) - 0.5);
                    if (d < nearest) nearest = d, pigment = i;
                }
            }
            const Light to = pigments[pigment] * (0.42 + 0.45 * picture.exposed(c.luma()));
            panes[pane] = picture.time == 0 ? to : mix(panes[pane], to, follow(picture.seconds, 0.25));
        }
        beam = wrap(beam + picture.seconds * (0.13 + 0.25 * picture.energy));
    }
    Light light(const Spot &p) const override {
        double nearest = 9, second = 9;
        int pane = 0;
        for (int i = 0; i < Panes; ++i) {
            const double d = std::hypot(p.u - middleX(i) * picture.aspect, 1.25 * (p.y - middleY(i)));
            if (d < nearest) second = nearest, nearest = d, pane = i;
            else second = std::min(second, d);
        }
        const double lead = p.key ? smooth((second - nearest - 0.02) / 0.12) : 1;
        const double sun = bump(p.x + 0.16 * p.y - 1.5 * beam + 0.2, 0.13);
        return (panes[pane] * (1 + 0.9 * sun) + White * (0.22 * sun)) * std::lerp(0.12, 1.0, lead);
    }
};

// Pan compass: when the whole picture moves, arrows run across the keys the same way in the colour of that direction.
// At rest the needle of a compass swings over a dark dial.
class Compass : public Show {
    using Luma = std::array<float, 64 * 36>;
    QPointF heading{1, 0};
    double strength = 0, speed = 0, drift = 0, unchanged = 0;

    // The picture's light softened by a 3x3 box, so that a shift by a fraction of a pixel changes it smoothly.
    static Luma softLuma(const QImage &pixels) {
        Luma raw, soft;
        for (int y = 0; y < 36; ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
            for (int x = 0; x < 64; ++x) raw[y * 64 + x] = qGray(line[x]) / 255.0f;
        }
        for (int y = 0; y < 36; ++y)
            for (int x = 0; x < 64; ++x) {
                float sum = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) sum += raw[std::clamp(y + dy, 0, 35) * 64 + std::clamp(x + dx, 0, 63)];
                soft[y * 64 + x] = sum / 9;
            }
        return soft;
    }
    static double lumaAt(const Luma &luma, double x, double y) {
        x = std::clamp(x, 0.0, 63.0);
        y = std::clamp(y, 0.0, 35.0);
        const int left = std::min(int(x), 62), top = std::min(int(y), 34);
        const double fx = x - left, fy = y - top;
        const float *p = &luma[top * 64 + left];
        return std::lerp(std::lerp(p[0], p[1], fx), std::lerp(p[64], p[65], fx), fy);
    }
    // How far the whole picture moved since the previous one, in its pixels, when it moved as one piece: a camera pan or
    // a scrolled page. A moving object on a still background is no pan. A search over whole pixels finds the coarse
    // shift and Lucas-Kanade steps add the fraction, so slow pans count too.
    static std::optional<QPointF> shift(const QImage &pixels, const QImage &previous) {
        const Luma now = softLuma(pixels), before = softLuma(previous);
        // A common interior window, so every candidate compares the same area.
        constexpr int left = 6, right = 58, top = 6, bottom = 30;
        const auto error = [&](const QPointF &by) {
            double sum = 0;
            for (int y = top; y < bottom; ++y)
                for (int x = left; x < right; ++x) sum += std::abs(now[y * 64 + x] - lumaAt(before, x - by.x(), y - by.y()));
            return sum;
        };
        // A pan changes most of the picture; a small object leaves the rest as it was.
        int changed = 0;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x) changed += std::abs(now[y * 64 + x] - before[y * 64 + x]) > 0.01f;
        if (changed < 0.2 * (right - left) * (bottom - top)) return {};
        const double still = error({});
        QPointF best;
        double least = still;
        for (int dy = -5; dy <= 5; ++dy)
            for (int dx = -5; dx <= 5; ++dx)
                if (const double score = error(QPointF(dx, dy)); score < least) least = score, best = QPointF(dx, dy);
        for (int round = 0; round < 3; ++round) {
            // now(x) = before(x - best - d) ≈ before(x - best) - gradient·d: solve for d by least squares.
            double xx = 0, xy = 0, yy = 0, xt = 0, yt = 0;
            for (int y = top; y < bottom; ++y)
                for (int x = left; x < right; ++x) {
                    const double sx = x - best.x(), sy = y - best.y();
                    const double gx = (lumaAt(before, sx + 1, sy) - lumaAt(before, sx - 1, sy)) / 2;
                    const double gy = (lumaAt(before, sx, sy + 1) - lumaAt(before, sx, sy - 1)) / 2;
                    const double dt = now[y * 64 + x] - lumaAt(before, sx, sy);
                    xx += gx * gx, xy += gx * gy, yy += gy * gy, xt += gx * dt, yt += gy * dt;
                }
            const double det = xx * yy - xy * xy;
            if (det <= 1e-6 * (xx + yy) * (xx + yy)) break;  // texture in one direction only
            const QPointF d(-(yy * xt - xy * yt) / det, -(xx * yt - xy * xt) / det);
            if (std::hypot(d.x(), d.y()) > 1) break;  // beyond the linear range: keep the search's answer
            best += d;
        }
        if (error(best) > 0.5 * still) return {};
        return best;
    }
    void step(const std::vector<Spot> &) override {
        unchanged += picture.seconds;
        strength *= fade(picture.seconds, 0.45);
        if (picture.fresh) {
            const double elapsed = std::max(unchanged, EffectTick / 4);
            unchanged = 0;
            const auto by = picture.cut ? std::nullopt : shift(picture.pixels, picture.previous);
            if (const double length = by ? std::hypot(by->x(), by->y()) : 0; length > 0.12) {
                const QPointF to = *by / length, blend = strength > 0.1 ? heading * 0.5 + to * 0.5 : to;
                heading = blend / std::max(1e-6, std::hypot(blend.x(), blend.y()));
                speed = length / elapsed;
                strength = std::max(strength, std::sqrt(unit(speed / 12)));
            }
        }
        drift = wrap(drift + std::clamp(speed / 26, 0.7, 2.6) * strength * picture.seconds);
    }
    Light light(const Spot &p) const override {
        const double dx = p.u - picture.aspect / 2, dy = p.y - 0.5;
        const double angle = std::atan2(heading.y(), heading.x());
        // The dial is as wide as the keyboard, so the needle never gets shorter than the rows are deep.
        const double swing = angle + 0.55 * std::sin(1.1 * picture.time) + 0.3 * std::sin(2.7 * picture.time + 1);
        const double nx = std::cos(swing), ny = std::sin(swing), sx = 0.42 * dx;
        const double along = sx * nx + dy * ny, off = std::abs(sx * ny - dy * nx) / std::hypot(ny * 0.42 + 0.35, nx);
        const double point = unit((0.15 * (1.25 - std::abs(along)) - off) / 0.07 + 0.5) * unit((0.72 - std::abs(along)) / 0.1);
        const Light needle = (along > 0 ? Light{1, 0.04, 0.06} : Light{0.55, 0.85, 1}) * point;
        const Light rest = cover(needle, Light{0.02, 0.05, 0.22} * (0.55 + 0.45 * bump(std::hypot(sx, dy) - 0.62, 0.14)));
        const double ahead = dx * heading.x() + dy * heading.y(), across = std::abs(dx * heading.y() - dy * heading.x());
        const double phase = ahead + across * std::lerp(0.4, 1.05, std::abs(heading.x()));
        const double arrow = std::pow(0.5 + 0.5 * std::cos(Tau * (phase / 1.05 - drift)), 2.5);
        const Light color = hue(0.09 + angle / Tau);
        const Light moving = mix(hue(0.62 + angle / Tau) * 0.16, color, arrow) + White * (0.25 * std::pow(arrow, 4));
        return mix(rest, moving, smooth(1.6 * strength));
    }
};

// Scene curtain: a theatre. The picture plays on the stage between two velvet curtains with gold hems, over a row of
// footlights. At a cut the curtains fall shut and open on the new scene.
class Theatre : public Show {
    double open = 1, closing = 0, sway = 0;
    void step(const std::vector<Spot> &) override {
        if (picture.cut && closing <= 0 && open > 0.6) closing = 0.42;
        closing -= picture.seconds;
        open = closing > 0 ? std::max(0.0, open - picture.seconds / 0.22) : open + (1 - open) * follow(picture.seconds, 0.45);
        sway += picture.seconds * (1.1 + 2.5 * picture.energy + 3 * (1 - open));
    }
    Light light(const Spot &p) const override {
        const double side = std::min(p.x, 1 - p.x);
        // Tied back, the curtain hangs wider at the top than at the bottom.
        const double edge = std::lerp(0.56, 0.23 - 0.07 * unit(p.y) + 0.008 * std::sin(1.7 * sway), smooth(open));
        if (p.y >= Front) return Light{1, 0.62, 0.10} * (0.55 + 0.45 * std::sin(2.2 * picture.time + 9 * p.x) * 0.4);
        const double inside = edge - side;
        const double fold = 0.5 + 0.5 * std::cos(Tau * (side / edge * 2.6 + 0.22 * std::sin(sway + 2.4 * p.y)));
        const Light velvet = Light{0.95, 0.0, 0.05} * (0.22 + 0.78 * std::pow(fold, 1.5));
        const Light hem = Light{1, 0.66, 0.05};
        const double x = unit((p.x - 0.18) / 0.64);
        const Light c = picture.at(x, p.y, 2);
        const Light stage = natural(c, 0.62) * (0.16 + 0.84 * std::pow(picture.exposed(c.luma()), 0.8)) * unit(1.35 - 1.4 * std::abs(p.x - 0.5));
        if (p.y <= Rear) return mix(velvet, stage, inside > 0 ? 0 : 0.6);
        return mix(mix(stage, hem, unit(inside / 0.02 + 1)), velvet, unit((inside - 0.035) / 0.02));
    }
};

// Neon contour (ink contour): a neon drawing on black paper. Upright edges are cyan and level ones pink; light runs along
// the strokes. Only the strongest edges of the picture get ink, however busy it is.
class Contour : public Show {
    std::vector<QPointF> edges;
    double scale = 0.2;
    // Mean contrast in both directions around a key. Colours of the same brightness have an edge too.
    QPointF edge(const Spot &p) const {
        const int cx = int(std::lround(p.x * 63)), cy = int(std::lround(unit(p.y) * 35));
        const auto apart = [](const Light &a, const Light &b) { return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)}); };
        double dx = 0, dy = 0;
        for (int y = cy - 2; y <= cy + 2; ++y)
            for (int x = cx - 2; x <= cx + 2; ++x) {
                const Light here = picture.pixel(x, y);
                dx += std::max(0.0, apart(here, picture.pixel(x + 1, y)) - 0.04), dy += std::max(0.0, apart(here, picture.pixel(x, y + 1)) - 0.04);
            }
        return QPointF(dx, dy) / 25;
    }
    void step(const std::vector<Spot> &spots) override {
        if (!picture.fresh && edges.size() == spots.size()) return;
        edges.clear();
        std::vector<double> sizes;
        for (const Spot &spot : spots) {
            edges.push_back(edge(spot));
            sizes.push_back(std::max(edges.back().x(), edges.back().y()));
        }
        // The strength that one key in eight exceeds is drawn in full.
        std::sort(sizes.begin(), sizes.end());
        const double strong = std::max(0.02, sizes[sizes.size() * 7 / 8]);
        scale = picture.time == 0 ? strong : std::lerp(scale, strong, follow(std::max(picture.seconds, 0.02), 0.3));
    }
    Light light(const Spot &p) const override {
        const QPointF e = edges[size_t(p.id)];
        const double strength = unit((std::max(e.x(), e.y()) / scale - 0.32) / 0.68);
        const double run = 0.75 + 0.25 * std::cos(e.x() > e.y() ? 5 * p.y - 7 * picture.time : 3.4 * p.u - 7 * picture.time);
        const Light ink = e.x() > e.y() ? Light{0, 0.95, 1} : Light{1, 0.02, 0.50};
        return ink * (std::pow(strength, 1.1) * run * 1.15);
    }
    Light ground() const override { return {0.09, 0.04, 0.17}; }
};

// Shadow theatre: a swinging lantern behind a paper screen. Bright parts of the picture let its amber light through,
// dark parts are black puppets with a thin moonlit rim.
class Lantern : public Show {
    Light light(const Spot &p) const override {
        const double range = std::max(0.08, picture.brightest - picture.darkest);
        const double paper = smooth((picture.at(p.x, p.y, 2).luma() - 0.5 * picture.middle - 0.25 * (picture.darkest + picture.brightest)) / (0.35 * range) + 0.5);
        const double t = picture.time, x = 0.5 + 0.3 * std::sin(0.8 * t), y = 0.45 + 0.2 * std::cos(1.6 * t);
        const double away = std::hypot(0.55 * (p.x - x) * picture.aspect, p.y - y);
        const double flicker = 0.86 + 0.28 * (noise(6 * t, 3) - 0.5);
        const Light flame = mix(Light{1, 0.74, 0.16}, Light{0.92, 0.17, 0}, smooth(away / 0.95)) * (flicker * (1.15 - 0.42 * unit(away)));
        const double rim = paper > 0.5 ? 0 : 4 * paper * (1 - paper);
        return lighten(flame * paper, Light{0.05, 0.25, 0.85} * (0.8 * rim * rim));
    }
    Light ground() const override { return {0.08, 0.05, 0.16}; }
};

// Depth of field: a lens. What it is focused on shines in full colour, the rest of the picture is a dim blue blur.
// It pulls to the sharpest or liveliest place, and on a still picture from one such place to the next.
class Lens : public Show {
    QPointF at{0.5, 0.5}, target{0.5, 0.5};
    double held = 9, pull = 0;
    void step(const std::vector<Spot> &) override {
        held += picture.seconds;
        const auto worth = [&](const Picture::Cell &cell) {
            const Light right = picture.cell(cell.x + 1.0 / Picture::Columns, cell.y).color + cell.color * -1;
            const Light below = picture.cell(cell.x, cell.y + 1.0 / Picture::Rows).color + cell.color * -1;
            const auto size = [](const Light &c) { return std::max({std::abs(c.r), std::abs(c.g), std::abs(c.b)}); };
            return size(right) + size(below) + 0.6 * cell.color.chroma() + 2.5 * cell.motion;
        };
        double best = -1;
        QPointF to = target;
        for (const auto &cell : picture.cells) {
            // The place it has just looked at waits for its turn.
            const double here = std::hypot((cell.x - target.x()) * 1.8, cell.y - target.y());
            const double value = worth(cell) * (held > 3.2 ? unit(here / 0.7) : here < 0.35 ? 1.6 : 1);
            if (value > best) best = value, to = QPointF(cell.x, cell.y);
        }
        const bool moved = std::hypot((to.x() - target.x()) * 1.8, to.y() - target.y()) > 0.35;
        if (held > 3.2 || (moved && held > 0.7)) held = 0, pull = 1, target = to;
        else if (!moved) target += (to - target) * follow(picture.seconds, 0.3);
        at += (target - at) * follow(picture.seconds, 0.22);
        pull *= fade(picture.seconds, 0.35);
    }
    Light light(const Spot &p) const override {
        const double radius = 0.58 - 0.16 * pull, d = p.distance(at.x(), std::lerp(0.25, 0.75, at.y()), picture.aspect);
        const Light c = picture.at(p.x, p.y);
        const double level = picture.exposed(c.luma()), sharp = unit((radius - d) / 0.12 + 0.5);
        const Light blur = mix(Light{0.02, 0.03, 0.20}, Light{0.12, 0.28, 0.62}, level * level) * 0.75;
        const Light clear = natural(c, 0.13) * (0.6 + 0.4 * level);
        return mix(blur, clear, sharp) + Light{0.75, 0.9, 1} * (0.75 * bump(d - radius - 0.03, 0.07));
    }
};

// Rain glass: a fogged window. Drops run down it and wipe a track through which the picture shines, then the glass
// fogs up again. The more the picture moves, the harder it rains.
class RainWindow : public Show {
    struct Drop {
        double x, y, speed, hold;
    };
    std::vector<Drop> drops;
    std::vector<double> clear;
    double owed = 3;
    unsigned count = 0;
    void start(const std::vector<Spot> &spots) override { clear.assign(spots.size(), 0); }
    void step(const std::vector<Spot> &spots) override {
        const double seconds = picture.seconds, fog = fade(seconds, std::lerp(1.6, 0.8, picture.energy));
        for (owed += seconds * std::lerp(2.6, 6.5, picture.energy); owed >= 1; owed -= 1, ++count)
            drops.push_back({chance(count, 1), Rear - 0.1, std::lerp(0.8, 1.7, chance(count, 2)) * (1 + picture.energy), 0.3 * chance(count, 3)});
        for (double &c : clear) c *= fog;
        for (Drop &drop : drops) {
            // A drop sticks for a moment now and then.
            const double from = drop.y, stuck = noise(9 * drop.x, 5 * picture.time + 50 * drop.x) < drop.hold ? 0.15 : 1;
            drop.y += drop.speed * stuck * seconds;
            for (const Spot &spot : spots)
                if (std::abs(spot.u - drop.x * picture.aspect) < 0.13 && spot.y > from - 0.12 && spot.y < drop.y + 0.05) clear[size_t(spot.id)] = 1;
        }
        discard(drops, [](const Drop &drop) { return drop.y > Front + 0.1; });
    }
    Light light(const Spot &p) const override {
        const Light c = picture.at(p.x, p.y, 2);
        const Light mist = mix(Light{0.17, 0.25, 0.36}, c, 0.12) * (0.62 + 0.22 * noise(2 * p.u + 0.3 * picture.time, 2 * p.y + 9));
        const double see = smooth(1.4 * clear[size_t(p.id)]);
        Light out = mix(mist, natural(c, 0.52) * (0.5 + 0.5 * picture.exposed(c.luma())), see);
        for (const Drop &drop : drops) out += Light{0.75, 0.95, 1} * (0.8 * bump(p.u - drop.x * picture.aspect, 0.1) * bump(p.y - drop.y, 0.13));
        return out;
    }
};

// Color river: the picture's leading colours as streams that wind along the keyboard, side by side. Light drifts down
// each at its own speed; movement on the screen makes the river run.
class River : public Show {
    double flow = 0;
    void step(const std::vector<Spot> &) override { flow += picture.seconds * (0.35 + 1.5 * picture.energy); }
    Light light(const Spot &p) const override {
        const double bend = 0.34 * std::sin(1.9 * p.u - 1.5 * flow) + 0.14 * std::sin(4.1 * p.u - 2.6 * flow + 1);
        const double across = (p.y + bend + 0.3) * 2.1 + 40;
        const int stream = int(across) % 4;
        const double inside = across - int(across), bank = std::min(inside, 1 - inside);
        const Light color = picture.lead(stream, 0.55, {0, 0.5, 0.12, 0.66});
        const double glint = std::pow(0.5 + 0.5 * std::cos(Tau * (0.42 * p.u - (0.55 + 0.17 * stream) * flow) + 2.4 * stream), 5);
        return color * (std::lerp(0.18, 0.72, smooth(bank / 0.3)) + 0.3 * glint) + White * (0.4 * glint * smooth(bank / 0.4));
    }
};

// Motion comet: it hunts whatever moves on the screen, swings round it and drags a rainbow tail.
class Comet : public Show {
    struct Point {
        double x, y, age, hue;
    };
    std::vector<Point> tail;
    double x = 0.5, y = 0.5, vx = 0.5, vy = 0;
    static constexpr double Life = 1.5;
    void step(const std::vector<Spot> &) override {
        const double t = picture.time, seconds = picture.seconds;
        // It circles its prey; a quiet screen lets it wander in a wide figure of eight.
        const double chase = smooth(6 * picture.energy);
        const double toX = std::lerp(0.5 + 0.43 * std::sin(1.3 * t), picture.focus.x() + 0.13 * std::cos(4.6 * t), chase);
        const double toY = std::lerp(0.5 + 0.55 * std::sin(2.6 * t), picture.focus.y() + 0.36 * std::sin(4.6 * t), chase);
        for (Point &p : tail) p.age += seconds;
        discard(tail, [](const Point &p) { return p.age > Life; });
        const int steps = std::max(1, int(std::ceil(seconds / 0.015)));
        for (int i = 1; i <= steps; ++i) {
            const double dt = seconds / steps;
            vx += ((toX - x) * 60 - 9 * vx) * dt, vy += ((toY - y) * 60 - 9 * vy) * dt;
            x += vx * dt, y += vy * dt;
            tail.push_back({x, y, seconds - i * dt, 0.21 * (t - seconds + i * dt)});
        }
    }
    Light light(const Spot &p) const override {
        Light out;
        for (const Point &point : tail) {
            const double left = 1 - point.age / Life, d = p.distance(point.x, point.y, picture.aspect);
            const double glow = bump(d, 0.09 + 0.11 * left) * std::pow(left, 0.6);
            if (glow > 0.02) out = lighten(out, hue(0.02 + point.hue + 0.6 * point.age) * glow);
        }
        const double head = p.distance(x, y, picture.aspect);
        return out + White * (0.9 * bump(head, 0.14));
    }
    Light ground() const override { return {0.05, 0.05, 0.17}; }
};

// Paint splash: every change on the screen throws paint of its colour on the keys. The splats cover each other, drip
// towards the front and dry.
class Splash : public Show {
    struct Splat {
        double x, y, age, size, seed;
        Light color;
    };
    std::vector<Splat> splats;
    std::vector<Light> paint;
    double owed = 1;
    unsigned count = 0;
    void start(const std::vector<Spot> &spots) override { paint.assign(spots.size(), {}); }
    void step(const std::vector<Spot> &spots) override {
        const double seconds = picture.seconds;
        owed = std::min(2.0, owed + seconds * (2.0 + 6 * picture.energy));
        while (owed >= 1) {
            // One of the busiest patches, another one every time; on a still picture one of the colourful ones.
            const Picture::Cell *best = &picture.cells[0];
            double most = -1;
            for (int i = 0; i < Picture::Cells; ++i)
                if (const double v = (picture.cells[i].pull() + 0.02) * (0.15 + chance(unsigned(i), count)); v > most) most = v, best = &picture.cells[i];
            owed -= 1;
            ++count;
            const Light color = vivid(best->color, 0.62 * count);
            splats.push_back({best->x, best->y, 0, 0.26 + 0.3 * chance(count, 3), Tau * chance(count, 4), hue(hueOf(color) + 0.24 * (chance(count, 5) - 0.5))});
        }
        const double dry = fade(seconds, 5.5);
        for (Light &light : paint) light = light * std::max(dry, light.peak() < 0.3 ? 1.0 : 0.0);
        for (Splat &splat : splats) {
            splat.age += seconds;
            for (const Spot &spot : spots) {
                const double dx = spot.u - splat.x * picture.aspect, dy = spot.y - splat.y, angle = std::atan2(dy, dx);
                const double reach = splat.size * unit(0.4 + splat.age / 0.15) * (1 + 0.32 * std::sin(3 * angle + splat.seed) + 0.28 * std::sin(7 * angle - 2 * splat.seed));
                const double drip = dx - 0.6 * splat.size * std::sin(splat.seed);
                const bool dripped = std::abs(drip) < 0.09 && dy > 0 && dy < splat.size + 0.55 * unit((splat.age - 0.2) / 0.9);
                if ((splat.age < 0.25 && std::hypot(dx, dy) < reach) || dripped) paint[size_t(spot.id)] = splat.color;
            }
        }
        discard(splats, [](const Splat &splat) { return splat.age > 1.2; });
    }
    Light light(const Spot &p) const override { return paint[size_t(p.id)]; }
};

// Rising bubbles: hollow bubbles in the picture's colours climb out of a deep sea and burst at the hinge. Movement
// stirs up more of them.
class Bubbles : public Show {
    struct Bubble {
        double x, y, size, seed, age, burst;
        Light color;
    };
    std::vector<Bubble> bubbles;
    double owed = 1;
    unsigned count = 0;
    double sway(const Bubble &b) const { return 0.06 * std::sin(2.6 * b.age + Tau * b.seed); }
    void step(const std::vector<Spot> &) override {
        const double seconds = picture.seconds;
        for (Bubble &b : bubbles) {
            b.age += seconds;
            if (b.burst > 0 || b.y < 0.05) b.burst += seconds;
            else b.y -= seconds * (0.30 + 0.5 * b.size) * (1 + 1.3 * picture.energy);
        }
        discard(bubbles, [](const Bubble &b) { return b.burst > 0.3; });
        for (owed += seconds * (1.7 + 3 * picture.energy); owed >= 1; owed -= 1) {
            ++count;
            // Each new one takes the emptiest of a few places.
            double x = 0.5, room = -1;
            for (unsigned i = 0; i < 6; ++i) {
                const double at = 0.03 + 0.94 * chance(count, 20 + i);
                double nearest = 2;
                for (const Bubble &b : bubbles) nearest = std::min(nearest, std::abs(b.x - at) + 0.25 * (Front - b.y));
                if (nearest > room) room = nearest, x = at;
            }
            const double size = 0.24 + 0.26 * chance(count, 15);
            const Light color = vivid(picture.at(x, 0.15 + 0.7 * chance(count, 12), 3), 0.42 + 0.5 * chance(count, 13));
            if (bubbles.size() < 9) bubbles.push_back({x, Front + size, size, chance(count, 16), 0, 0, color});
        }
    }
    Light light(const Spot &p) const override {
        const Light sea = mix(Light{0, 0.22, 0.34}, Light{0.01, 0.02, 0.26}, unit(p.y)) * (0.8 + 0.3 * std::sin(1.7 * p.u + 1.2 * picture.time + 3 * p.y));
        Light out = sea;
        for (const Bubble &b : bubbles) {
            const double d = p.distance(b.x + sway(b) / picture.aspect, b.y, picture.aspect), size = b.size + 1.6 * b.burst;
            if (d > size + 0.2) continue;
            const double whole = 1 - b.burst / 0.3, rim = bump(d - size, 0.075) * whole;
            if (d < size) out = mix(out, b.color * 0.10, 0.8 * whole);
            out = mix(out, b.color, rim) + White * (0.7 * b.burst / 0.3 * rim);
            out += White * (0.75 * whole * bump(p.distance(b.x + (sway(b) - 0.5 * b.size) / picture.aspect, b.y - 0.55 * b.size, picture.aspect), 0.075));
        }
        return out;
    }
};

// Flip mosaic: a split-flap board. A tile whose part of the picture changes turns over, and now and then a wave runs
// through the whole board and shows the other side of every tile, in the opposite colour.
class FlapBoard : public Show {
    static constexpr int Columns = 6, Rows = 2;
    struct Tile {
        Light shown, next;
        double turn = 1;  // 0..1 while it turns over
        bool back = false;
    };
    std::array<Tile, Columns * Rows> tiles{};
    double wait = 2.5;
    bool back = false;
    void step(const std::vector<Spot> &) override {
        wait -= picture.seconds;
        const bool wave = wait <= 0;
        if (wave) wait = 4.2, back = !back;
        for (int i = 0; i < Columns * Rows; ++i) {
            Tile &tile = tiles[i];
            const int column = i % Columns, row = i / Columns;
            const Light c = picture.at((column + 0.5) / Columns, (row + 0.5) / Rows, 5);
            const Light face = vivid(c, 0.56 + 0.045 * column + 0.4 * row) * (0.5 + 0.5 * picture.exposed(c.luma()));
            if (picture.time == 0) tile.shown = tile.next = face;
            if (wave) {
                tile.back = back;
                tile.shown = tile.turn < 0.5 ? tile.shown : tile.next;
                tile.turn = -0.22 * column - 0.12 * row;
            }
            const Light now = tile.back ? hue(hueOf(face) + 0.5) * face.peak() : face;
            const Light away = now + tile.next * -1;
            if (tile.turn >= 1 && std::max({std::abs(away.r), std::abs(away.g), std::abs(away.b)}) > 0.34) tile.shown = tile.next, tile.turn = 0;
            if (tile.turn <= 0) tile.next = now;
            tile.turn = std::min(1.0, tile.turn + picture.seconds / 0.6);
        }
    }
    Light light(const Spot &p) const override {
        const double x = std::min(p.x * Columns, Columns - 1e-6), y = unit(p.y) * Rows - (p.y >= 1 ? 1e-6 : 0);
        const Tile &tile = tiles[size_t(y) * Columns + size_t(x)];
        const double turn = unit(tile.turn), open = std::abs(1 - 2 * turn);  // 1 flat, 0 edge on
        const double off = p.key ? std::abs(y - int(y) - 0.5) * 2 : 0;
        const Light face = turn < 0.5 ? tile.shown : tile.next;
        const double shade = (int(x) + int(y)) % 2 ? 0.62 : 1;
        if (turn <= 0 || turn >= 1) return face * shade;
        // The hinge line catches the light when the flap stands on edge.
        return mix(face * (shade * unit((open + 0.12 - off) / 0.2)), White, bump(off, 0.45) * std::pow(1 - open, 2));
    }
};

// Radar sweep: a green scope. The beam turns round the middle; where the picture is colourful or moves it finds an
// echo, which glows amber and fades until the beam comes back.
class Radar : public Show {
    struct Echo {
        double x, y, age, size;
        bool moving;
    };
    std::vector<Echo> echoes;
    double beam = 0;
    static constexpr double Period = 2.2;
    // The scope is an ellipse as wide as the keyboard.
    double angle(double x, double y) const { return std::atan2(y - 0.5, (x - 0.5) * picture.aspect * 0.45) / Tau; }
    void step(const std::vector<Spot> &) override {
        const double before = beam;
        beam = wrap(beam + picture.seconds / Period);
        for (Echo &echo : echoes) echo.age += picture.seconds;
        discard(echoes, [](const Echo &echo) { return echo.age > Period; });
        // The most striking places the beam passes in this frame.
        for (const auto &cell : picture.cells) {
            const double passed = wrap(beam - angle(cell.x, cell.y));
            if (passed > wrap(beam - before) || cell.pull() < 0.16) continue;
            bool peak = true;
            for (const auto &other : picture.cells)
                if (&other != &cell && std::abs(other.x - cell.x) < 0.17 && std::abs(other.y - cell.y) < 0.3)
                    peak &= other.pull() < cell.pull() || (other.pull() == cell.pull() && &other > &cell);
            if (peak) echoes.push_back({cell.x, cell.y, 0, 0.15 + 0.12 * unit(cell.pull()), cell.motion > 0.25});
        }
    }
    Light light(const Spot &p) const override {
        const double since = wrap(beam - angle(p.x, p.y));
        const double r = std::hypot((p.x - 0.5) * picture.aspect * 0.45, p.y - 0.5);
        const double rings = 0.13 * std::pow(0.5 + 0.5 * std::cos(Tau * r / 0.36), 6);
        Light out = Light{0, 1, 0.22} * (0.06 + rings + 0.62 * std::exp(-since * 6)) + Light{0.5, 1, 0.6} * bump(since, 0.03);
        for (const Echo &echo : echoes) {
            const double glow = bump(p.distance(echo.x, echo.y, picture.aspect), echo.size) * std::exp(-1.6 * echo.age / Period);
            out = mix(out, echo.moving ? Light{1, 0.10, 0} : Light{1, 0.62, 0}, unit(1.25 * glow));
        }
        return out;
    }
    Light ground() const override { return {0, 0.16, 0.05}; }
};

// Prism: a white beam falls into a prism and leaves it as a rainbow. Each colour of the fan is as strong as it is
// in the picture, so the keyboard shows the spectrum of the screen.
class Prism : public Show {
    double travel = 0;
    void step(const std::vector<Spot> &) override { travel += picture.seconds * (0.8 + 2.2 * picture.energy); }
    static constexpr double At = 0.27;
    Light light(const Spot &p) const override {
        const double t = picture.time, from = p.u - At * picture.aspect;
        const double tilt = 0.5 + 0.16 * std::sin(0.6 * t);
        // The glass: a triangle with a cold rim.
        const double width = 0.10 + 0.34 * unit(p.y), rim = std::abs(from) - width;
        if (p.key && rim < 0.06) return mix(Light{0.02, 0.05, 0.16}, Light{0.45, 0.75, 1}, bump(rim, 0.09)) + White * (0.5 * bump(from + 0.1, 0.12) * bump(p.y - 0.5, 0.16));
        if (from < 0) {
            const double beam = bump(p.y - std::lerp(0.5, 1 - tilt, unit(-from)), 0.13);
            return White * (beam * (0.55 + 0.25 * picture.middle + 0.3 * std::pow(0.5 + 0.5 * std::cos(Tau * (0.9 * p.u - 1.3 * travel)), 4)));
        }
        const double spread = 0.16 + 0.36 * from, band = (p.y - std::lerp(0.5, tilt, unit(from / 2))) / spread;
        if (std::abs(band) > 1.12) return {};
        // Red at the top to violet at the bottom.
        const double at = (unit((band + 1) / 2)) * 0.80, family = at * 12;
        const double here = std::lerp(picture.hues[size_t(family) % 12], picture.hues[(size_t(family) + 1) % 12], family - int(family));
        const double wave = 0.5 + 0.5 * std::cos(Tau * (0.55 * from - travel));
        return hue(at) * unit((1.12 - std::abs(band)) / 0.2) * (0.34 + 0.46 * here + 0.42 * wave * wave) + White * (0.35 * here * std::pow(wave, 6));
    }
};

// Heat camera: the light of the picture as temperature, in bands from blue over green and yellow to red. Keys warm up at
// once and cool slowly. The hottest place blinks white.
class Thermal : public Show {
    std::vector<double> heat;
    QPointF hottest{0.5, 0.5};
    void start(const std::vector<Spot> &spots) override { heat.assign(spots.size(), 0); }
    void step(const std::vector<Spot> &spots) override {
        double most = -1;
        QPointF to;
        for (const Spot &spot : spots) {
            double &here = heat[size_t(spot.id)];
            const double now = 0.92 * picture.exposed(picture.at(spot.x, spot.y, 2).luma()) + 0.4 * picture.motionAt(spot.x, unit(spot.y));
            here += (now - here) * follow(picture.seconds, now > here ? 0.08 : 0.7);
            const double near = std::hypot((spot.x - hottest.x()) * picture.aspect, spot.y - hottest.y());
            if (const double score = here + 0.25 * unit(1 - near / 0.7); spot.key && score > most) most = score, to = QPointF(spot.x, spot.y);
        }
        hottest += (to - hottest) * follow(picture.seconds, 0.18);
    }
    Light light(const Spot &p) const override {
        static constexpr std::array<Light, 8> bands{{{0.05, 0, 0.35}, {0, 0.10, 0.95}, {0, 0.60, 1}, {0, 0.90, 0.45}, {0.45, 1, 0}, {1, 0.82, 0}, {1, 0.32, 0}, {1, 0, 0.02}}};
        const double shimmer = 0.22 * (noise(1.7 * p.u + 5, 1.6 * p.y + 1.6 * picture.time) - 0.5);
        const Light color = bands[size_t(std::min(7.0, 8 * unit(heat[size_t(p.id)] + shimmer)))];
        const double mark = unit((0.17 - p.distance(hottest.x(), hottest.y(), picture.aspect)) / 0.05);
        return p.key ? mix(color, White, mark * (0.5 + 0.5 * std::sin(9 * picture.time))) : color;
    }
};

// Water tank: real waves. A bright picture fills the tank and a dark one drains it; whatever moves pushes the water,
// which sloshes from side to side.
class Tank : public Show {
    static constexpr int Columns = 32;
    std::array<double, Columns> height{}, speed{};
    double level = 0.4;
    void step(const std::vector<Spot> &) override {
        level += (std::clamp(0.24 + 0.62 * std::sqrt(picture.middle), 0.2, 0.86) - level) * follow(picture.seconds, 0.6);
        std::array<double, Columns> push{};
        for (const auto &cell : picture.cells)
            for (int i = -2; i <= 2; ++i) push[size_t(std::clamp(int(cell.x * Columns) + i, 0, Columns - 1))] += cell.motion * std::sin(3.1 * picture.time + 5 * cell.x);
        const int steps = std::max(1, int(std::ceil(picture.seconds / 0.01)));
        const double dt = picture.seconds / steps, t = picture.time;
        for (int n = 0; n < steps; ++n) {
            for (int i = 0; i < Columns; ++i) {
                const double left = height[size_t(std::max(0, i - 1))], right = height[size_t(std::min(Columns - 1, i + 1))];
                const double breeze = 0.9 * std::sin(1.9 * t + 0.35 * i) + 0.7 * std::sin(3.1 * t - 0.6 * i);
                speed[size_t(i)] += dt * (260 * (left + right - 2 * height[size_t(i)]) - 1.1 * speed[size_t(i)] - 2.2 * height[size_t(i)] + 0.55 * push[size_t(i)] + breeze);
            }
            for (int i = 0; i < Columns; ++i) height[size_t(i)] = std::clamp(height[size_t(i)] + dt * speed[size_t(i)], -0.42, 0.42);
        }
    }
    Light light(const Spot &p) const override {
        const double x = std::clamp(p.x * Columns - 0.5, 0.0, Columns - 1.001);
        const double surface = std::lerp(Front, Rear, level) - std::lerp(height[size_t(x)], height[size_t(x) + 1], x - int(x));
        const double depth = p.y - surface;
        if (depth < -0.10) return picture.lead(0, 0.08, {}) * (0.10 + 0.22 * unit(1 + p.y - surface));
        const Light water = mix(Light{0, 0.85, 0.85}, Light{0, 0.10, 1}, unit(1.6 * depth));
        const double sun = std::pow(0.5 + 0.5 * std::sin(5.2 * p.u + 1.8 * picture.time + 2 * std::sin(4 * p.y - 1.1 * picture.time)), 4);
        return mix(water * (0.82 - 0.24 * unit(depth)) + Light{0.1, 0.9, 1} * (0.3 * sun), Light{0.9, 1, 1}, bump(depth - 0.02, 0.10));
    }
};

// Plasma ball: arcs of lightning writhe out of the glowing core to the places where the picture moves or
// is most colourful, and a flash on the screen makes them leap.
class Plasma : public Show {
    struct Arc {
        double x, y, power;
        Light color;
    };
    std::array<Arc, 5> arcs{};
    double flash = 0;
    void step(const std::vector<Spot> &) override {
        double jump = 0;
        for (const auto &cell : picture.cells) jump = std::max(jump, cell.jump);
        flash = std::max(jump > 0.15 ? unit(0.4 + 1.5 * jump) : 0, flash * fade(picture.seconds, 0.22));
        for (size_t n = 0; n < arcs.size(); ++n) {
            Arc &arc = arcs[n];
            // Every arc has a sector of its own, which drifts.
            const double sector = wrap((n + 0.5) / arcs.size() + 0.035 * picture.time);
            const Picture::Cell *best = nullptr;
            double most = 0;
            for (const auto &cell : picture.cells) {
                const double dx = (cell.x - 0.5) * 1.2, dy = cell.y - 0.5, r = std::hypot(dx, dy);
                const double away = std::abs(wrap(std::atan2(dy, dx) / Tau - sector + 0.5) - 0.5);
                if (away > 0.13 || r < 0.28) continue;
                if (const double v = (0.1 + cell.pull()) * (0.6 + r) + 1.5 * std::max(0.0, cell.jump); v > most) most = v, best = &cell;
            }
            if (!best) continue;
            const bool born = arc.power == 0;
            const double k = born ? 1 : follow(picture.seconds, 0.16), wander = 0.05 * std::sin(2.3 * picture.time + 2.1 * double(n));
            arc.x += (best->x + wander - arc.x) * k, arc.y += (best->y * 1.2 - 0.1 - arc.y) * k;
            arc.color = mix(arc.color, vivid(best->color, 0.86), k);
            arc.power += (0.62 + 0.5 * unit(2 * best->motion) - arc.power) * k;
        }
    }
    Light light(const Spot &p) const override {
        const double middle = p.distance(0.5, 0.5, picture.aspect);
        Light out = Light{0.20, 0.02, 0.55} * (0.5 * std::exp(-0.9 * middle) + 0.35 * flash);
        const unsigned moment = unsigned(picture.time / 0.09);
        for (size_t n = 0; n < arcs.size(); ++n) {
            const Arc &arc = arcs[n];
            const double toU = (arc.x - 0.5) * picture.aspect, toY = arc.y - 0.5, length = std::max(0.2, std::hypot(toU, toY));
            // The nearest of the short straight pieces of the arc.
            double nearest = 9, along = 0, px = 0, py = 0;
            constexpr int Pieces = 7;
            for (int i = 1; i <= Pieces; ++i) {
                const double s = double(i) / Pieces, kink = i == Pieces ? 0 : 0.42 * (chance(moment + unsigned(n) * 31, unsigned(i)) - 0.5);
                const double x = toU * s - toY / length * kink, y = toY * s + toU / length * kink;
                const double ax = p.u - picture.aspect / 2 - px, ay = p.y - 0.5 - py, bx = x - px, by = y - py;
                const double at = unit((ax * bx + ay * by) / std::max(1e-6, bx * bx + by * by));
                if (const double d = std::hypot(ax - at * bx, ay - at * by); d < nearest) nearest = d, along = (i - 1 + at) / Pieces;
                px = x, py = y;
            }
            const double power = arc.power * (1 + 0.8 * flash) * (0.75 + 0.5 * chance(moment, unsigned(n) + 90));
            const Light color = mix(Light{0.45, 0.25, 1}, arc.color, smooth(1.5 * along - 0.3));
            out = lighten(out, color * (power * bump(nearest, 0.13))) + White * (0.55 * power * bump(nearest, 0.05));
        }
        return out + Light{1, 0.25, 0.9} * (1.1 * bump(middle, 0.17 + 0.06 * flash));
    }
    Light ground() const override { return {0.08, 0.03, 0.18}; }
};

// Fireflies: a summer night. They gather at the colourful lights of the picture and blink, each to its own time.
class Fireflies : public Show {
    struct Fly {
        double x, y, homeX, homeY, seed, glow;
        Light color;
    };
    std::vector<Fly> flies;
    double due = 0;
    void step(const std::vector<Spot> &) override {
        constexpr unsigned Count = 26;
        due -= picture.seconds;
        if (due <= 0) {
            due = 0.4;
            std::array<bool, Picture::Cells> taken{};
            for (unsigned n = 0; n < Count; ++n) {
                int best = 0;
                double most = -1;
                for (int i = 0; i < Picture::Cells; ++i) {
                    // Each has its own corner of the field, so that they do not all sit on one lamp.
                    const auto &cell = picture.cells[i];
                    const double far = std::hypot((cell.x - (n + 0.5) / Count) * 2.4, 0.4 * (cell.y - chance(n, 2)));
                    if (const double v = (0.12 + cell.pull()) * std::exp(-3 * far * far) * (0.8 + 0.4 * chance(unsigned(i), n)); !taken[size_t(i)] && v > most) most = v, best = i;
                }
                taken[size_t(best)] = true;
                const auto &home = picture.cells[size_t(best)];
                const Light tint = vivid(home.color, 0.12 + 0.10 * chance(n, 3));
                if (flies.size() <= n) flies.push_back({chance(n, 4), chance(n, 5), home.x, home.y, chance(n, 6), 0, tint});
                flies[n].homeX = home.x, flies[n].homeY = home.y;
                flies[n].color = mix(flies[n].color, hue(hueOf(tint) + 0.10 * (chance(n, 7) - 0.5)), 0.5);
            }
        }
        for (Fly &fly : flies) {
            const double a = picture.time * (0.8 + 0.7 * fly.seed) + Tau * fly.seed, k = follow(picture.seconds, 0.5);
            fly.x += (fly.homeX + (0.05 + 0.10 * picture.energy) * std::sin(1.7 * a) - fly.x) * k;
            fly.y += (fly.homeY * 1.2 - 0.1 + 0.22 * std::sin(2.3 * a + 1) - fly.y) * k;
            // On quickly, off slowly, and dark for a while.
            const double blink = wrap(0.42 * a + 7 * fly.seed);
            fly.glow = blink < 0.08 ? blink / 0.08 : fade(blink - 0.08, 0.3);
        }
    }
    Light light(const Spot &p) const override {
        const double grass = p.y > 0.7 ? 0.5 + 0.5 * noise(4 * p.u, 0.5 * picture.time) : 0;
        Light out = mix(Light{0.03, 0.03, 0.20}, Light{0.01, 0.16, 0.10}, smooth(1.2 * p.y - 0.2)) * (0.75 + 0.6 * grass);
        for (const Fly &fly : flies) {
            const double d = p.distance(fly.x, fly.y, picture.aspect);
            if (d < 0.5) out += fly.color * (fly.glow * (1.15 * bump(d, 0.115) + 0.22 * bump(d, 0.26))) + White * (0.4 * fly.glow * bump(d, 0.07));
        }
        return out;
    }
};

// Color vortex: a black hole. The picture's leading colours spiral into it, faster the closer they come, past a ring of
// white fire around the dark eye.
class Vortex : public Show {
    double turn = 0;
    void step(const std::vector<Spot> &) override { turn += picture.seconds * (0.22 + 0.9 * picture.energy); }
    Light light(const Spot &p) const override {
        const double dx = (p.u - picture.aspect / 2) * 0.62, dy = p.y - 0.5, r = std::hypot(dx, dy);
        const double spin = std::atan2(dy, dx) / Tau - turn - 0.55 * std::log(r + 0.08);
        const double arm = wrap(spin) * 3, ridge = std::pow(0.5 + 0.5 * std::cos(Tau * (arm - 0.5)), 1.4);
        const Light color = picture.lead(int(arm) % 3, 0.80, {0, 0.34, 0.60, 0.5});
        const double eye = smooth((r - 0.13) / 0.08), ring = bump(r - 0.24, 0.055);
        const double hot = 0.7 + 0.3 * std::cos(Tau * (std::atan2(dy, dx) / Tau - 3 * turn));
        return (color * ((0.05 + 0.95 * ridge) * std::lerp(1.0, 0.72, unit(r - 0.4))) * (1 - ring) + Light{1, 0.86, 0.6} * (1.15 * ring * hot)) * eye;
    }
};

// Pop art (screen pulse): three small prints of the picture side by side, each in three loud colours; every beat hands the
// colours on to the next print. Without sound they change on their own.
class PopArt : public Show {
    double low = 0.3, high = 0.6, pulse = 0, wait = 1.6, slide = 1;
    unsigned beats = 0, turn = 0;
    bool started = false;
    void step(const std::vector<Spot> &) override {
        std::array<double, Picture::Cells> levels{};
        for (int i = 0; i < Picture::Cells; ++i) levels[size_t(i)] = picture.cells[size_t(i)].light;
        std::sort(levels.begin(), levels.end());
        const double k = started ? follow(picture.seconds, 0.3) : 1;
        low = std::lerp(low, levels[Picture::Cells * 38 / 100] - 0.004, k);
        high = std::lerp(high, levels[Picture::Cells * 72 / 100] + 0.004, k);
        wait -= picture.seconds;
        slide = std::min(1.0, slide + picture.seconds / 0.12);
        const bool beat = started && picture.sound.beats != beats;
        if (beat || wait <= 0) ++turn, wait = 2, slide = 0;
        beats = picture.sound.beats;
        started = true;
        pulse = std::max(picture.sound.kick, pulse * fade(picture.seconds, 0.12));
    }
    Light light(const Spot &p) const override {
        static constexpr std::array<std::array<Light, 3>, 4> inks{{{{{1, 0, 0.42}, {1, 0.85, 0}, {0, 0.85, 1}}},
                                                                  {{{0.02, 0.10, 1}, {1, 0.12, 0.05}, {1, 0.80, 0}}},
                                                                  {{{0, 0.62, 0.30}, {1, 0.05, 0.75}, {1, 0.92, 0.45}}},
                                                                  {{{0.42, 0, 0.95}, {0.10, 1, 0.25}, {1, 0.42, 0}}}}};
        const double at = std::min(p.x * 3, 2.9999);
        const unsigned print = unsigned(at);
        const double light = picture.at(at - print, p.y, 5, 3).luma();
        const size_t tone = light < low ? 0 : light < high ? 1 : 2;
        const Light now = inks[(print + turn) % 4][tone], before = inks[(print + turn + 3) % 4][tone];
        const std::array<double, 3> levels{0.34, 0.80, 0.92};
        return mix(before, now, smooth(slide)) * (levels[tone] * (1 + 0.35 * pulse));
    }
};

// Screen bars: the sound as bars that open from the middle row to both sides, the upper half in the colours of the
// picture's upper part and the lower half in those of its lower part. In silence the picture's own light moves them.
class MirrorBars : public Show {
    static constexpr int Count = 12;
    std::array<double, Count> bars{};
    double quiet = 1;
    void step(const std::vector<Spot> &) override {
        const SceneSound &sound = picture.sound;
        const double heard = std::max({sound.bass, sound.mid, sound.treble, sound.kick});
        quiet = heard > 0.06 ? 0 : std::min(1.0, quiet + picture.seconds / 1.5);
        for (int i = 0; i < Count; ++i) {
            const double from = std::abs(i - (Count - 1) / 2.0) / ((Count - 1) / 2.0) * 2;  // 0 bass, 1 mids, 2 treble
            const double band = from < 1 ? std::lerp(sound.bass, sound.mid, from) : std::lerp(sound.mid, sound.treble, from - 1);
            const double loud = band * (0.78 + 0.5 * std::sin(2.7 * i + 6 * picture.time)) + 0.5 * sound.kick * unit(1 - 0.45 * from);
            double seen = 0;
            for (int y = 0; y < Picture::Rows; ++y) {
                const auto &cell = picture.cell((i + 0.5) / Count, (y + 0.5) / Picture::Rows);
                seen += (0.55 * picture.exposed(cell.light) + 0.8 * cell.motion) / Picture::Rows;
            }
            seen *= 0.9 + 0.55 * std::sin(1.9 * i + 2.6 * picture.time);
            bars[size_t(i)] = std::max(unit(std::lerp(loud, seen, smooth(quiet))), bars[size_t(i)] - 2.6 * picture.seconds);
        }
    }
    Light light(const Spot &p) const override {
        const double x = std::min(p.x * Count, Count - 1e-6), off = std::abs(p.y - 0.5) * 2;
        const Light color = vivid(picture.at((int(x) + 0.5) / Count, p.y < 0.5 ? 0.2 : 0.8, 3), 0.52 + 0.035 * int(x) + (p.y < 0.5 ? 0 : 0.36));
        const double reach = 1.55 * bars[size_t(x)], lit = unit((reach - off) / 0.2 + 0.5);
        const double tip = bump(reach - off - 0.1, 0.16) * unit(3 * bars[size_t(x)]);
        return color * (lit * (0.62 + 0.38 * unit(off))) + White * (0.45 * tip);
    }
};

// Screen shockwave: the keys are dark until a beat (or, without sound, a sudden change) throws a stone into them. The
// ring opens from the liveliest place of the picture and uncovers it for a moment.
class Shockwave : public Show {
    struct Ring {
        double x, y, age;
        Light color;
    };
    std::vector<Ring> rings;
    double wait = 0;
    unsigned beats = 0, count = 0;
    void step(const std::vector<Spot> &) override {
        for (Ring &ring : rings) ring.age += picture.seconds;
        discard(rings, [](const Ring &ring) { return ring.age > 1.5; });
        wait -= picture.seconds;
        const bool beat = picture.sound.beats != beats;
        beats = picture.sound.beats;
        if (!beat && wait > (picture.energy > 0.3 ? 0.9 : 0)) return;
        wait = 1.7;
        ++count;
        const Picture::Cell *best = &picture.cells[0];
        double most = -1;
        for (int i = 0; i < Picture::Cells; ++i)
            if (const double v = (picture.cells[size_t(i)].pull() + 0.1) * (0.4 + chance(unsigned(i), count)); v > most) most = v, best = &picture.cells[size_t(i)];
        rings.push_back({best->x, best->y, 0, vivid(best->color, 0.31 * count)});
        if (rings.size() > 4) rings.erase(rings.begin());
    }
    Light light(const Spot &p) const override {
        const Light c = picture.at(p.x, p.y);
        const Light here = vivid(c, 0.62) * (0.4 + 0.6 * picture.exposed(c.luma()));
        Light out;
        for (const Ring &ring : rings) {
            const double behind = 2.7 * ring.age - p.distance(ring.x, ring.y, picture.aspect), left = unit(1 - ring.age / 1.5);
            if (behind > 0) out = lighten(out, here * (0.85 * std::sqrt(left) * std::exp(-behind / 0.75)));
            out = cover(ring.color * (1.1 * left * bump(behind, 0.13)) + White * (0.7 * left * bump(behind, 0.06)), out);
        }
        return out;
    }
};

// Falling blocks: bricks in the picture's colours drop from the hinge and pile up at the front. A full row flashes and
// goes; movement on the screen makes them fall faster.
class Blocks : public Show {
    static constexpr int Columns = 16, Rows = 6;
    struct Brick {
        int x = 0, shape = 0;
        double y = -2;
        Light color;
    };
    // Cells of a brick, from its left lower corner upwards.
    static constexpr std::array<std::array<std::array<int, 2>, 4>, 6> Shapes{{{{{0, 0}, {1, 0}, {0, 1}, {1, 1}}}, {{{0, 0}, {1, 0}, {2, 0}, {3, 0}}},
                                                                              {{{0, 0}, {1, 0}, {2, 0}, {1, 1}}}, {{{0, 0}, {1, 0}, {2, 0}, {0, 1}}},
                                                                              {{{0, 0}, {1, 0}, {2, 0}, {2, 1}}}, {{{0, 0}, {1, 0}, {1, 1}, {2, 1}}}}};
    std::array<std::array<Light, Columns>, Rows> pile{};  // row 0 lies at the front; black is empty
    std::array<Brick, 3> bricks{};
    std::array<double, Rows> cleared{};
    unsigned count = 0;
    bool filled(int x, int y) const { return y < 0 || (y < Rows && pile[size_t(y)][size_t(x)].peak() > 0); }
    int landing(int x, int shape) const {
        for (int y = Rows; y >= 0; --y)
            for (const auto &[dx, dy] : Shapes[size_t(shape)])
                if (filled(x + dx, y + dy - 1)) return y;
        return 0;
    }
    void drop(Brick &brick, double above) {
        ++count;
        brick.shape = int(Shapes.size() * chance(count, 1));
        int width = 0;
        for (const auto &cell : Shapes[size_t(brick.shape)]) width = std::max(width, cell[0] + 1);
        // Where it lies lowest and closes the most gaps.
        double best = 99;
        for (int x = 0; x + width <= Columns; ++x) {
            const int y = landing(x, brick.shape);
            int holes = 0;
            for (const auto &[dx, dy] : Shapes[size_t(brick.shape)]) holes += dy == 0 && !filled(x + dx, y - 1);
            double cost = 2 * y + 1.2 * holes + 0.8 * chance(count, unsigned(x) + 9);
            for (const Brick &other : bricks) cost += &other != &brick && other.y > -2 && std::abs(other.x - x) < 5 ? 6 : 0;
            if (cost < best) best = cost, brick.x = x;
        }
        brick.y = Rows + above;
        const double x = (brick.x + 0.5 * width) / Columns;
        const Light seen = vivid(picture.at(x, 0.2 + 0.6 * chance(count, 2), 3), 0.29 * count);
        brick.color = hue(hueOf(seen) + 0.22 * (chance(count, 3) - 0.5)) * (count % 2 ? 0.95 : 0.78);
    }
    void step(const std::vector<Spot> &) override {
        const double seconds = picture.seconds;
        for (double &flash : cleared) flash = std::max(0.0, flash - seconds / 0.45);
        for (Brick &brick : bricks) {
            if (brick.y <= -2) {
                drop(brick, 1 + 3 * double(&brick - bricks.data()));
                continue;
            }
            const int floor = landing(brick.x, brick.shape);
            brick.y -= seconds * (5.5 + 9 * picture.energy);
            if (brick.y > floor) continue;
            for (const auto &[dx, dy] : Shapes[size_t(brick.shape)])
                if (floor + dy < Rows) pile[size_t(floor + dy)][size_t(brick.x + dx)] = brick.color;
            brick.y = -2;
            // Two gaps are let pass, and a pile that grows too high loses its lowest row as it is.
            bool high = floor > 2;
            for (int y = 0; y < Rows; ++y) {
                const auto full = std::count_if(pile[size_t(y)].begin(), pile[size_t(y)].end(), [](const Light &c) { return c.peak() > 0; });
                if (full < Columns - 2 && !std::exchange(high, false)) continue;
                std::move(pile.begin() + y + 1, pile.end(), pile.begin() + y);
                pile.back() = {};
                cleared[size_t(y)] = 1;
                --y;
            }
        }
    }
    Light light(const Spot &p) const override {
        const int x = std::min(int(p.x * Columns), Columns - 1);
        const double flash = *std::max_element(cleared.begin(), cleared.end());
        if (p.y >= Front) return lighten(pile[0][size_t(x)] * 0.7, White * flash);
        if (p.y <= Rear) return Light{0.08, 0.10, 0.36};
        const int y = Rows - 1 - std::min(int(std::lround(unit(p.y) * (Rows - 1))), Rows - 1);
        Light out = pile[size_t(y)][size_t(x)] * 0.82;
        for (const Brick &brick : bricks)
            for (const auto &[dx, dy] : Shapes[size_t(brick.shape)])
                if (brick.y > -2 && brick.x + dx == x && int(std::ceil(brick.y - 0.5)) + dy == y) out = brick.color + White * 0.25;
        return out + White * (0.9 * std::pow(cleared[size_t(y)], 1.5));
    }
    Light ground() const override { return {0.05, 0.05, 0.17}; }
};

// Koi pond: fish in the picture's colours glide through dark water. They gather where something moves on the screen, and
// a sudden change there drops rings on the surface.
class Pond : public Show {
    static constexpr int Joints = 6;
    struct Fish {
        std::array<double, Joints> u{}, y{};  // from the head to the tail
        double heading = 0, seed = 0;
        Light color;
    };
    struct Ring {
        double u, y, age;
    };
    std::array<Fish, 3> fish{};
    std::vector<Ring> rings;
    double wait = 1;
    unsigned count = 0;
    void start(const std::vector<Spot> &) override {
        for (size_t n = 0; n < fish.size(); ++n) {
            fish[n].seed = chance(unsigned(n), 1);
            fish[n].heading = Tau * chance(unsigned(n), 2);
            fish[n].u.fill(picture.aspect * (n + 0.5) / fish.size());
            fish[n].y.fill(chance(unsigned(n), 3));
        }
    }
    void step(const std::vector<Spot> &) override {
        const double seconds = picture.seconds, t = picture.time;
        for (size_t n = 0; n < fish.size(); ++n) {
            Fish &f = fish[n];
            // Each has a round of its own, a third of a turn apart; movement draws the rounds together around it.
            const double a = 0.55 * t + Tau * double(n) / fish.size(), call = smooth(4 * picture.energy);
            const double toU = picture.aspect * (std::lerp(0.5, std::clamp(picture.focus.x(), 0.3, 0.7), call) + std::lerp(0.47, 0.3, call) * std::cos(a));
            const double toY = 0.5 + 0.55 * std::sin(a + 0.6 * std::sin(2 * a));
            const double want = std::atan2(toY - f.y[0], toU - f.u[0]), off = Tau * (wrap((want - f.heading) / Tau + 0.5) - 0.5);
            f.heading += std::clamp(off, -2.6 * seconds, 2.6 * seconds);
            const double speed = seconds * (0.62 + 0.9 * picture.energy + 0.15 * std::sin(3 * a)), wag = 0.35 * std::sin(8 * t + 9 * f.seed);
            f.u[0] = std::clamp(f.u[0] + speed * std::cos(f.heading + wag), -0.1, picture.aspect + 0.1);
            f.y[0] = std::clamp(f.y[0] + speed * std::sin(f.heading + wag), -0.15, 1.15);
            for (size_t i = 1; i < Joints; ++i) {
                constexpr double Link = 0.17;
                const double du = f.u[i] - f.u[i - 1], dy = f.y[i] - f.y[i - 1], length = std::max(1e-6, std::hypot(du, dy));
                f.u[i] = f.u[i - 1] + du / length * std::min(length, Link), f.y[i] = f.y[i - 1] + dy / length * std::min(length, Link);
            }
            const Light to = n == 0 ? Light{1, 0.28, 0} : picture.lead(int(n) - 1, 0.13, {0, 0.83, 0.5, 0.3});
            f.color = t == 0 ? to : mix(f.color, to, follow(seconds, 0.5));
        }
        wait -= seconds;
        for (Ring &ring : rings) ring.age += seconds;
        discard(rings, [](const Ring &ring) { return ring.age > 1.6; });
        if (wait <= 0 && rings.size() < 4) {
            const Picture::Cell *best = &picture.cells[0];
            for (const auto &cell : picture.cells)
                if (cell.motion > best->motion) best = &cell;
            const bool calm = best->motion < 0.3;
            ++count;
            rings.push_back({picture.aspect * (calm ? chance(count, 5) : best->x), calm ? chance(count, 6) : best->y, 0});
            wait = calm ? 1.8 : 0.5;
        }
    }
    Light light(const Spot &p) const override {
        Light out = mix(Light{0, 0.17, 0.20}, Light{0, 0.05, 0.16}, noise(1.3 * p.u + 0.3 * picture.time, 1.6 * p.y - 0.2 * picture.time));
        for (const Ring &ring : rings)
            out += Light{0.15, 0.65, 0.70} * (0.5 * (1 - ring.age / 1.6) * bump(std::hypot(p.u - ring.u, p.y - ring.y) - 0.65 * ring.age, 0.07));
        for (const Fish &f : fish)
            for (size_t i = 1; i < Joints; ++i) {
                const double bu = f.u[i] - f.u[i - 1], by = f.y[i] - f.y[i - 1], au = p.u - f.u[i - 1], ay = p.y - f.y[i - 1];
                const double at = unit((au * bu + ay * by) / std::max(1e-6, bu * bu + by * by)), along = (double(i) - 1 + at) / (Joints - 1);
                const double width = along < 0.75 ? std::lerp(0.115, 0.075, along / 0.75) : 0.10, d = std::hypot(au - at * bu, ay - at * by);
                const Light scale = i == 2 ? mix(f.color, White, 0.8) : f.color;
                out = mix(out, scale * std::lerp(1.0, 0.6, along), unit(1.15 * bump(d, width)));
            }
        return out;
    }
};

template <class Effect> std::unique_ptr<ScreenShow> make() { return std::make_unique<Effect>(); }

constexpr struct {
    LiveMode mode;
    std::unique_ptr<ScreenShow> (*make)();
} Shows[] = {
    {LiveMode::Screen, make<Mirror>},
    {LiveMode::ScreenEdge, make<EdgeSpill>},
    {LiveMode::MotionEmbers, make<Embers>},
    {LiveMode::StainedGlass, make<Glass>},
    {LiveMode::PanCompass, make<Compass>},
    {LiveMode::SceneCurtain, make<Theatre>},
    {LiveMode::InkContour, make<Contour>},
    {LiveMode::ShadowTheatre, make<Lantern>},
    {LiveMode::DepthOfField, make<Lens>},
    {LiveMode::RainGlass, make<RainWindow>},
    {LiveMode::ColourRiver, make<River>},
    {LiveMode::MotionComet, make<Comet>},
    {LiveMode::PaintSplash, make<Splash>},
    {LiveMode::RisingBubbles, make<Bubbles>},
    {LiveMode::FlipMosaic, make<FlapBoard>},
    {LiveMode::RadarSweep, make<Radar>},
    {LiveMode::MirrorPrism, make<Prism>},
    {LiveMode::HeatCamera, make<Thermal>},
    {LiveMode::WaterTank, make<Tank>},
    {LiveMode::FlashBolt, make<Plasma>},
    {LiveMode::Fireflies, make<Fireflies>},
    {LiveMode::ColourVortex, make<Vortex>},
    {LiveMode::ScreenPulse, make<PopArt>},
    {LiveMode::ScreenBars, make<MirrorBars>},
    {LiveMode::ScreenShockwave, make<Shockwave>},
    {LiveMode::FallingBlocks, make<Blocks>},
    {LiveMode::KoiPond, make<Pond>},
};

} // namespace

bool screenEffect(LiveMode mode) {
    for (const auto &show : Shows)
        if (show.mode == mode) return true;
    return false;
}

bool hearsSound(LiveMode mode) {
    return mode == LiveMode::ScreenPulse || mode == LiveMode::ScreenBars || mode == LiveMode::ScreenShockwave;
}

std::unique_ptr<ScreenShow> screenShow(LiveMode mode) {
    for (const auto &show : Shows)
        if (show.mode == mode) return show.make();
    return nullptr;
}

} // namespace lighting
