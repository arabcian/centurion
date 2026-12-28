#include "screeneffects.h"

#include "lightingframes.h"
#include "screenpicture.h"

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
// How far a colour is to be trusted: the hue of something nearly black or nearly grey is only noise.
double certain(const Light &c) { return smooth((c.chroma() - 0.02) / 0.06); }
// A pale colour looks white on an LED: whatever has a tint gets it in full. A grey one stays pale, in a shade of the
// `spare` hue: a white page does not light up in colours it does not have.
Light vivid(const Light &c, double spare) {
    const Light pale = mix(White, hue(spare), 0.25);
    const double saturation = c.chroma() / std::max(c.peak(), 1e-6), sure = certain(c) * smooth((saturation - 0.08) / 0.10);
    if (sure <= 0) return pale;
    return mix(pale, mix(White, hue(hueOf(c)), std::max(0.82, 1 - std::pow(1 - saturation, 3.5))), sure);
}
double apart(const Light &a, const Light &b) { return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)}); }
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

constexpr int Wide = PictureWidth, High = PictureHeight;  // the picture every effect looks at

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

    /// Arranges the lights of `layout`, unless they are arranged already. Whether it did.
    bool arrange(const LampLayout &layout) {
        // The lists are kept, so an equal address is the same list and not a new one in its place.
        if (!lamps.empty() && places.constData() == layout.lamps.constData() && fields.constData() == layout.field.constData()) return false;
        const bool same = !lamps.empty() && places == layout.lamps && fields == layout.field && keys == layout.keys;
        places = layout.lamps, fields = layout.field, keys = layout.keys;
        if (same) return false;
        spots.clear();
        lamps.clear();
        const int count = int(layout.lamps.size());
        if (count == 4) {
            // Four zones: each shows the mean of its quarter, so that small shapes still count.
            aspect = 3.2;
            for (int zone = 0; zone < 4; ++zone) {
                lamps.emplace_back(int(spots.size()), 24);
                const double middle = 0.125 + 0.75 * layout.lamps[zone].x();
                for (int i = 0; i < 24; ++i) add(middle + (i % 6 - 2.5) / 24, (i / 6) / 3.0, true);
            }
            return true;
        }
        aspect = std::max(1.0, layout.placeAspect());
        std::array<std::array<int, 4>, 3> blocks;  // rear, front, logo
        for (auto &strip : blocks) strip.fill(-1);
        for (int lamp = 0; lamp < count; ++lamp) {
            const QPointF p = layout.place(lamp);
            if (layout.roles.isEmpty() || layout.keys[lamp]) {
                lamps.emplace_back(add(p.x(), p.y(), true), 1);
                continue;
            }
            const LampRole role = layout.role(lamp);
            const int parts = role == LampRole::Key ? 1 : 4, part = std::min(parts - 1, int(p.x() * parts));
            int &block = blocks[role == LampRole::Rear ? 0 : role == LampRole::Front ? 1 : 2][size_t(part)];
            if (block < 0) block = add((part + 0.5) / parts, role == LampRole::Rear ? Rear : role == LampRole::Front ? Front : 0.5, false);
            lamps.emplace_back(block, 1);
        }
        return true;
    }

private:
    QVector<QPointF> places, fields;
    QVector<int> keys;
    int add(double x, double y, bool key) {
        spots.push_back({x, y, x * aspect, int(spots.size()), key});
        return int(spots.size()) - 1;
    }
};

/// The black bars of a film or an old game beside or above the picture, in picture pixels on each side.
struct Bars {
    int across = 0, down = 0;  // left and right, top and bottom
    bool operator==(const Bars &) const = default;

    /// What `image` shows, seen from the bars it had so far. Bars are even and end in a straight edge; a dark scene has no
    /// such edge and leaves them as they are.
    Bars seen(const QImage &image) const {
        std::array<int, High> rows{};
        std::array<int, Wide> columns{};
        for (int y = 0; y < High; ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
            for (int x = 0; x < Wide; ++x) {
                const bool lit = std::max({qRed(line[x]), qGreen(line[x]), qBlue(line[x])}) > 24;
                rows[size_t(y)] += lit, columns[size_t(x)] += lit;
            }
        }
        return {side(columns, 14, across), side(rows, 9, down)};
    }

private:
    template <size_t N> static int side(const std::array<int, N> &lit, int most, int before) {
        const auto dark = [](int count) { return count <= 1; };
        const int first = int(std::find_if_not(lit.begin(), lit.end(), dark) - lit.begin());
        const int last = int(std::find_if_not(lit.rbegin(), lit.rend(), dark) - lit.rbegin());
        // Bars that were there stay while they are dark. A subtitle may stand in the lower one, it leaves its lines half empty.
        const auto subtitle = [&] { return std::all_of(lit.end() - before, lit.end(), [](int count) { return count * 5 < int(N == High ? Wide : High) * 3; }); };
        const int stand = before && first >= before - 1 && (last >= before - 1 || subtitle()) ? before : 0;
        if (first < 2 || first > most || std::abs(first - last) > 1) return stand;
        // The first line inside is a blend of bar and picture: it goes with the bar.
        const int edge = std::min(first, last) + 1;
        return lit[size_t(edge)] * 5 >= int(N == High ? Wide : High) * 3 ? edge : stand;
    }
};

/// What the effects know about the picture. All of it is worked out once, when a new picture comes.
struct Picture {
    static constexpr int Columns = 16, Rows = 9, Cells = Columns * Rows, Families = 12;
    struct Pixel {
        float r = 0, g = 0, b = 0, chroma = 0;
        int family = 0;  // of the hue, 0..11
        operator Light() const { return {r, g, b}; }
    };
    struct Cell {
        Light color;
        double light = 0;
        double motion = 0;    // how much it changed beside what usually changes here, fading within a moment
        double jump = 0;      // how much brighter it became in this frame
        double striking = 0;  // how far it stands out from the picture around it
        double x = 0, y = 0;
        /// How much there is to see: something that stands out or moves.
        double pull() const { return striking + 0.8 * motion; }
    };
    std::vector<Pixel> pixels = std::vector<Pixel>(size_t(Wide * High)), previous = pixels;
    std::array<Cell, Cells> cells{};
    std::array<double, Families> hues{};  // the share of each hue family, the strongest is 1
    std::array<Light, 4> leads{};    // the picture's leading colours...
    std::array<double, 4> shares{};  // ...and how much of it they fill, the strongest is 1; 0 when it has fewer
    std::array<int, 4> families{-1, -1, -1, -1};
    double darkest = 0, middle = 0.5, brightest = 1;  // the light of its dark, middle and bright parts
    double richness = 0;         // how much of it has a colour, 0..1
    double pale = 0;             // how much of its light has none, 0..1
    double energy = 0;           // how much moves, 0..1
    QPointF focus{0.5, 0.5};     // where it moves
    QPointF sun{0.5, 0.5};       // where it is brightest
    Light mean;                  // its colour as a whole
    double flash = 0;            // the strongest jump of a cell in this frame...
    QPointF flashAt{0.5, 0.5};   // ...and where
    bool fresh = false, cut = false;
    double time = 0, seconds = 0;
    SceneSound sound;
    double aspect = 1;

    const Pixel &pixel(int x, int y) const { return pixels[size_t(std::clamp(y, 0, High - 1) * Wide + std::clamp(x, 0, Wide - 1))]; }
    /// The colour of a patch. Hues that lie far apart are not mixed, that gives mud: the one that fills most of the patch
    /// counts (`before` is the one that did so far and stays when it is close). Grey counts less, the darker the less, so
    /// that an accent is not lost in it.
    Light at(double x, double y, int reach = 2) const { return at(x, y, reach, reach); }
    Light at(double x, double y, int reachX, int reachY, int *before = nullptr) const {
        const int cx = std::min(int(unit(x) * Wide), Wide - 1), cy = std::min(int(unit(y) * High), High - 1);
        const int left = std::max(0, cx - reachX), right = std::min(Wide - 1, cx + reachX);
        const int top = std::max(0, cy - reachY), bottom = std::min(High - 1, cy + reachY);
        std::array<float, Families> share{};
        for (int v = top; v <= bottom; ++v)
            for (int h = left; h <= right; ++h) {
                const Pixel &p = pixels[size_t(v * Wide + h)];
                share[size_t(p.family)] += p.chroma;
            }
        int lead = 0;
        double most = -1;
        for (int f = 0; f < Families; ++f) {
            const double w = (share[size_t(f)] + 0.6 * (share[size_t((f + 1) % Families)] + share[size_t((f + Families - 1) % Families)])) * (before && *before == f ? 1.3 : 1);
            if (w > most) most = w, lead = f;
        }
        if (before) *before = lead;
        Light sum;
        double weight = 0;
        for (int v = top; v <= bottom; ++v)
            for (int h = left; h <= right; ++h) {
                const Pixel &p = pixels[size_t(v * Wide + h)];
                const int gap = std::abs(p.family - lead);
                const double w = std::min(gap, Families - gap) <= 1 ? 0.12 + p.chroma : p.chroma > 0.12 ? 0.02 : 0.08 + 0.35 * p.g;
                sum += Light(p) * w;
                weight += w;
            }
        return sum * (1 / weight);
    }
    /// The colour of the part of the picture that lies behind a light: the keys share the whole picture among them, the
    /// strips take its upper and its lower edge.
    const Light &of(const Spot &spot) const { return behind[size_t(spot.id)]; }
    double motionAt(double x, double y) const {
        x = std::clamp(x * Columns - 0.5, 0.0, Columns - 1.001);
        y = std::clamp(y * Rows - 0.5, 0.0, Rows - 1.001);
        const size_t i = size_t(int(y) * Columns + int(x));
        const double fx = x - int(x), fy = y - int(y);
        return std::lerp(std::lerp(cells[i].motion, cells[i + 1].motion, fx), std::lerp(cells[i + Columns].motion, cells[i + Columns + 1].motion, fx), fy);
    }
    const Cell &cell(double x, double y) const {
        return cells[size_t(std::clamp(int(y * Rows), 0, Rows - 1) * Columns + std::clamp(int(x * Columns), 0, Columns - 1))];
    }
    /// The cell with the highest `value(cell, index)`.
    template <class Value> const Cell &best(Value value) const {
        const Cell *found = &cells[0];
        double most = -1e9;
        for (int i = 0; i < Cells; ++i)
            if (const double v = value(cells[size_t(i)], unsigned(i)); v > most) most = v, found = &cells[size_t(i)];
        return *found;
    }
    /// A light level between the picture's dark (0) and bright (1) parts. A flat picture has neither: there it is the
    /// level itself.
    double exposed(double light) const {
        const double span = brightest - darkest;
        return std::lerp(std::sqrt(unit(light)), unit((light - darkest) / std::max(0.05, span)), smooth(span / 0.2));
    }
    /// The n-th leading colour. A picture with fewer repeats those it has in a neighbouring shade; a grey one is pale, with
    /// a touch of `home`.
    Light lead(int n, double home) const {
        if (shares[size_t(n)] > 0) return leads[size_t(n)];
        int known = 0;
        while (known < 4 && shares[size_t(known)] > 0) ++known;
        if (!known) return mix(White, hue(home + 0.09 * n), 0.45);
        return hue(hueOf(leads[size_t(n % known)]) + (n % 2 ? 0.06 : -0.05)) * 0.7;
    }

    /// Whether the same picture gives the same view again.
    bool settled() const { return waiting <= 0; }

    void look(const QImage &now, const std::vector<Spot> &spots, bool rearranged, const SceneSound &heard, double elapsed) {
        const bool first = image.isNull();
        fresh = first || (now.cacheKey() != image.cacheKey() && now != image);
        sound = heard;
        seconds = std::clamp(elapsed, 0.0, 0.5);
        time = first ? 0 : time + seconds;
        cut = false;
        flash = 0;
        const double fading = fade(seconds, 0.25);
        for (Cell &cell : cells) cell.motion *= fading, cell.jump = 0;
        usual = std::max(0.10, usual * fade(seconds, 2));
        const Bars standing = bars;
        if (fresh) image = now, framing = bars.seen(image);
        // Something in the bars is shown at once; new bars must stand for a moment.
        waiting = framing == bars ? 0 : waiting + seconds;
        if (first || framing.across < bars.across || framing.down < bars.down || waiting > 0.4) bars = framing, waiting = 0;
        const bool reframed = !(bars == standing);
        fresh |= reframed;
        if (fresh) read(first, reframed);
        if (cut && !(framing == bars)) {
            // A new scene comes with its own bars.
            bars = framing, waiting = 0;
            read(false, true);
            cut = true;
        }
        if (fresh || rearranged) {
            hueBehind.resize(spots.size(), -1);
            behind.resize(spots.size());
            for (const Spot &spot : spots) {
                // The keys' rows and columns stand in the middle of their share.
                const int wide = spot.key ? 2 : spot.y < 0 || spot.y > 1 ? Wide / 8 : Wide / 3;
                const double y = spot.y < 0 ? 0 : spot.y > 1 ? 1 : (6 * spot.y + 0.5) / 7;
                behind[size_t(spot.id)] = at(spot.x, y, wide, spot.key ? 2 : 3, &hueBehind[size_t(spot.id)]);
            }
        }
        adapt(first || cut || reframed ? 1 : follow(seconds, 0.5));
    }

private:
    QImage image;
    Bars bars, framing;   // the bars taken away, and those of the latest picture
    double waiting = 0;   // how long the two have differed
    double usual = 0.10;  // the strongest change of the last seconds: movement in a calm picture counts as much as in a wild one
    std::array<double, Cells> levels{};  // the cells' light in order
    std::array<double, Families> weight{};
    std::array<Light, Families> sum{};
    std::vector<Light> behind;
    std::vector<int> hueBehind;

    // Takes in a new picture without its bars. One in another frame than the last has nothing to be compared with.
    void read(bool first, bool reframed) {
        const bool alone = first || reframed;
        std::swap(pixels, previous);
        for (int y = 0; y < High; ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(image.constScanLine(bars.down + y * (High - 2 * bars.down) / High));
            for (int x = 0; x < Wide; ++x) {
                const QRgb p = line[bars.across + x * (Wide - 2 * bars.across) / Wide];
                const int r = qRed(p), g = qGreen(p), b = qBlue(p), high = std::max({r, g, b}), span = high - std::min({r, g, b});
                int family = 0;
                if (span) {
                    const float h = high == r ? float(g - b) / span : high == g ? 2 + float(b - r) / span : 4 + float(r - g) / span;
                    family = int(2 * h + 12.5f) % Families;
                }
                constexpr float scale = 1 / 255.0f;
                pixels[size_t(y * Wide + x)] = {r * scale, g * scale, b * scale, span * scale, family};
            }
        }
        if (alone) previous = pixels;
        const auto before = levels;
        double shift = 0, strongest = 0, all = 0, tint = 0;
        int changed = 0;
        weight.fill(0);
        sum.fill({});
        mean = {};
        std::array<double, Cells> change{};
        for (int i = 0; i < Cells; ++i) {
            Cell &cell = cells[size_t(i)];
            cell.x = (i % Columns + 0.5) / Columns;
            cell.y = (i / Columns + 0.5) / Rows;
            float r = 0, g = 0, b = 0, moved = 0;
            for (int y = i / Columns * 4; y < i / Columns * 4 + 4; ++y)
                for (int x = i % Columns * 4; x < i % Columns * 4 + 4; ++x) {
                    const Pixel &p = pixels[size_t(y * Wide + x)], &q = previous[size_t(y * Wide + x)];
                    r += p.r, g += p.g, b += p.b;
                    moved += std::max({std::abs(p.r - q.r), std::abs(p.g - q.g), std::abs(p.b - q.b)});
                }
            cell.color = Light{r, g, b} * (1 / 16.0);
            const double light = cell.color.luma();
            cell.jump = alone ? 0 : light - cell.light;
            if (cell.jump > flash) flash = cell.jump, flashAt = {cell.x, cell.y};
            cell.light = levels[size_t(i)] = light;
            change[size_t(i)] = moved / 16;
            strongest = std::max(strongest, change[size_t(i)]);
            changed += moved / 16 > 0.10;
            mean += cell.color * (1.0 / Cells);
            if (const double chroma = cell.color.chroma(); chroma > 0.05) {
                const size_t family = size_t(std::lround(hueOf(cell.color) * Families)) % Families;
                weight[family] += chroma;
                sum[family] += cell.color * chroma;
            }
            all += light, tint += cell.color.chroma();
        }
        pale = all > 0 ? unit(1 - 2.2 * tint / all) : 0;
        std::sort(levels.begin(), levels.end());
        // A cut changes most of the picture and what it is made of. A pan only moves it.
        for (int i = 0; i < Cells; ++i) shift += std::abs(levels[size_t(i)] - before[size_t(i)]) / Cells;
        richness = 0;
        for (double w : weight) richness += w / (0.18 * Cells);
        double other = 0, total = 1e-6;
        for (int f = 0; f < Families; ++f) other += std::abs(weight[size_t(f)] - lastWeight[size_t(f)]), total += weight[size_t(f)] + lastWeight[size_t(f)];
        lastWeight = weight;
        cut = !first && (reframed ? shift > 0.12 : changed > 0.5 * Cells && shift + 0.12 * other / total * std::min(1.0, total / 10) > 0.05);
        // The noise of a film and of its compression is no movement.
        usual = std::clamp(strongest, usual, std::max(usual, 0.25));
        for (int i = 0; i < Cells; ++i) {
            Cell &cell = cells[size_t(i)];
            cell.motion = std::max(cell.motion, unit((change[size_t(i)] - 0.02) / (0.7 * usual)));
            if (reframed && cut) cell.motion = 1;
            // Beside the cells two steps away: a sky or a page is nothing special, however bright it is.
            Light around;
            int count = 0;
            for (const auto &[dx, dy] : {std::pair{-2, 0}, {2, 0}, {0, -2}, {0, 2}, {-2, -2}, {2, -2}, {-2, 2}, {2, 2}}) {
                const int x = i % Columns + dx, y = i / Columns + dy;
                if (x >= 0 && x < Columns && y >= 0 && y < Rows) around += cells[size_t(y * Columns + x)].color, ++count;
            }
            cell.striking = 1.5 * apart(cell.color, around * (1.0 / count)) * (0.35 + 0.65 * cell.color.peak());
        }
    }
    std::array<double, Families> lastWeight{};

    // What the eyes do: they get used to the light and the colours of a picture, at once (`k` = 1) or within a moment.
    void adapt(double k) {
        darkest = std::lerp(darkest, levels[Cells / 12], k);
        middle = std::lerp(middle, levels[Cells / 2], k);
        brightest = std::lerp(brightest, levels[Cells * 11 / 12], k);
        double moved = 0, bright = 0;
        QPointF glare;
        for (const Cell &cell : cells) {
            moved += cell.motion;
            const double w = std::pow(unit((cell.light - middle) / std::max(0.05, levels[Cells - 1] - middle)), 3);
            bright += w, glare += QPointF(cell.x, cell.y) * w;
        }
        energy += (unit(moved / Cells * 4) - energy) * follow(seconds, 0.3);
        if (bright > 0.01) sun += (glare / bright - sun) * (k == 1 ? 1 : follow(seconds, 0.4));
        if (moved > 0.3) {
            // The liveliest place, not the middle between two; it stays with the one it has while that is still lively.
            const Cell &lively = best([&](const Cell &c, unsigned) { return c.motion * (1 + 0.6 * bump(std::hypot(c.x - focus.x(), c.y - focus.y()), 0.25)); });
            QPointF around;
            double sum = 0;
            for (const Cell &c : cells)
                if (std::abs(c.x - lively.x) < 0.17 && std::abs(c.y - lively.y) < 0.28) sum += c.motion, around += QPointF(c.x, c.y) * c.motion;
            focus += (around / std::max(sum, 1e-6) - focus) * follow(seconds, 0.10);
        }
        // The leading hues, each at least two families away from the others. Those already chosen stay unless another is
        // clearly stronger.
        const double strongest = std::max(*std::max_element(weight.begin(), weight.end()), 1e-6);
        for (size_t family = 0; family < Families; ++family) hues[family] += (weight[family] / strongest - hues[family]) * k;
        const auto standing = std::exchange(families, {-1, -1, -1, -1});
        for (size_t n = 0; n < 4; ++n) {
            int best = -1;
            double most = std::max(0.25, 0.05 * strongest);
            for (int family = 0; family < Families; ++family) {
                bool apart = true;
                for (size_t other = 0; other < n; ++other) {
                    const int gap = std::abs(families[other] - family);
                    apart &= std::min(gap, Families - gap) >= 2;
                }
                const double w = weight[size_t(family)] * (standing[n] == family ? 1.4 : 1);
                if (apart && w > most) most = w, best = family;
            }
            if (best < 0) {
                for (; n < 4; ++n) shares[n] = 0;
                break;
            }
            families[n] = best;
            const Light color = vivid(sum[size_t(best)] * (1 / weight[size_t(best)]), 0);
            leads[n] = shares[n] > 0 ? mix(leads[n], color, k) : color;
            shares[n] = weight[size_t(best)] / strongest;
        }
    }
};

/// Which way the camera moves, or a page that is scrolled. Nine patches of the picture look for where they were a moment
/// ago; most of those with something to go by must have come the same way. An object that crosses a still picture, a sky
/// without a mark and the fixed signs of a game do not lead it astray.
class Pan {
    using Luma = std::array<quint8, size_t(Wide * High)>;
    static constexpr int Width = 16, Height = 8, Left = 8, Top = 6, ReachX = 8, ReachY = 5;
    Luma then{};
    double age = 0, idle = 0;
    bool started = false;

    static int difference(const Luma &now, const Luma &then, int left, int top, int dx, int dy) {
        int sum = 0;
        for (int y = top; y < top + Height; ++y) {
            const quint8 *a = &now[size_t(y * Wide + left)], *b = &then[size_t((y - dy) * Wide + left - dx)];
            for (int x = 0; x < Width; ++x) sum += std::abs(a[x] - b[x]);
        }
        return sum;
    }

public:
    QPointF speed;  // picture pixels in a second; 0 while nothing pans

    void look(const Picture &picture) {
        age += picture.seconds;
        idle = picture.fresh ? 0 : idle + picture.seconds;
        if (idle > 0.2) speed = {};
        if (!picture.fresh || (started && !picture.cut && age < 0.045)) return;
        Luma now;
        for (size_t i = 0; i < now.size(); ++i) now[i] = quint8(255 * Light(picture.pixels[i]).luma());
        const bool compare = started && !picture.cut && age < 0.6;
        started = true;
        std::optional<QPointF> way;
        if (compare) {
            struct Patch {
                int left, top, still;
                QPointF by;
                double sure;
            };
            std::array<Patch, 9> patches;
            QPointF sum;
            double moving = 0, against = 0;
            for (size_t i = 0; i < patches.size(); ++i) {
                Patch &patch = patches[i];
                patch = {Left + int(i % 3) * Width, Top + int(i / 3) * Height, 0, {}, 0};
                patch.still = difference(now, then, patch.left, patch.top, 0, 0);
                if (patch.still < Width * Height * 3 / 2) continue;
                // A little is added for the way, so that a pattern that repeats itself has gone the shortest one.
                int least = patch.still;
                for (int dy = -ReachY; dy <= ReachY; ++dy)
                    for (int dx = -ReachX; dx <= ReachX; ++dx)
                        if (const int d = difference(now, then, patch.left, patch.top, dx, dy) + 12 * (std::abs(dx) + std::abs(dy)); d < least) least = d, patch.by = QPointF(dx, dy);
                patch.sure = patch.by.isNull() ? 0 : unit(1.6 * (1 - double(least) / patch.still));
                if (patch.sure < 0.4) against += 0.5, patch.sure = 0;
                else moving += 1, sum += patch.by / std::hypot(patch.by.x(), patch.by.y());
            }
            if (moving >= 4) {
                QPointF by;
                double agree = 0;
                const double length = std::max(1e-6, std::hypot(sum.x(), sum.y()));
                for (const Patch &patch : patches)
                    if (patch.sure > 0 && QPointF::dotProduct(patch.by, sum) > 0.7 * length * std::hypot(patch.by.x(), patch.by.y())) agree += 1, by += patch.by;
                if (agree > 0) by /= agree;
                // A patch that stands still speaks against it only if one would have seen it move.
                for (const Patch &patch : patches)
                    if (patch.by.isNull() && patch.still < Width * Height * 3 / 2) against += difference(now, then, patch.left, patch.top, int(std::lround(by.x())), int(std::lround(by.y()))) > 2 * patch.still + 3 * Width * Height;
                if (agree >= 4 && agree >= 0.6 * (moving + against)) way = by;
            }
            // Slower than a pixel from picture to picture: wait until there is something to see.
            if (!way && age < 0.24) return;
        }
        speed = way ? *way / age : QPointF();
        then = now;
        age = 0;
    }
};

/// The frame around every effect: it looks at the picture, lets the effect move on and writes its lights.
class Show : public ScreenShow {
public:
    QByteArray frame(const LampLayout &layout, const QImage &pixels, const SceneSound &sound, double seconds,
                     std::optional<double> turns) final {
        const bool arranged = board.arrange(layout);
        const auto &spots = board.spots;
        picture.aspect = board.aspect;
        picture.look(pixels, spots, arranged, sound, seconds);
        if (arranged) start(spots);
        step(spots);
        lights.clear();
        for (const Spot &spot : spots) lights.push_back(turned(lighten(light(spot), ground()), spot, turns));
        QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
        char *to = out.data();
        for (const auto &[first, count] : board.lamps) to = write(to, count == 1 ? lights[size_t(first)] : together(&lights[size_t(first)], count));
        *to = '\n';
        return out;
    }
    bool resting() const override { return false; }

protected:
    /// Before the first step on a keyboard.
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
    // One light for many: the hue most of them have, or none when most are grey, as bright as the brighter ones.
    static Light together(const Light *lights, int count) {
        constexpr size_t Grey = 6;
        std::array<double, Grey + 1> share{};
        const auto family = [](const Light &c) { return c.chroma() < 0.2 * c.peak() ? Grey : size_t(hueOf(c) * 6 + 0.5) % 6; };
        const auto weight = [](const Light &c, size_t family) { return family == Grey ? 0.6 * c.peak() : c.chroma(); };
        Light all, sum;
        for (int i = 0; i < count; ++i) {
            const size_t own = family(lights[i]);
            share[own] += weight(lights[i], own), all += lights[i];
        }
        const size_t lead = size_t(std::max_element(share.begin(), share.end()) - share.begin());
        for (int i = 0; i < count; ++i) sum += lights[i] * (0.05 + (family(lights[i]) == lead ? weight(lights[i], lead) : 0));
        return sum * (std::sqrt(all.peak() / count) / std::max(sum.peak(), 1e-6));
    }
    // Writes a light as the LEDs need it. An LED at half its drive looks far brighter than half, so the curve bends
    // down: dark stays dark and colours stay pure.
    static char *write(char *to, Light light) {
        if (const double peak = light.peak(); peak > 1) light = mix(light * (1 / peak), White, std::min(0.7, 0.6 * (peak - 1)));
        constexpr char digits[] = "0123456789abcdef";
        for (const double channel : {light.r, light.g, light.b}) {
            const double level = unit(channel);
            const int value = int(255 * level * std::sqrt(level) + 0.5);
            *to++ = digits[value >> 4];
            *to++ = digits[value & 15];
        }
        return to;
    }
    Board board;
    std::vector<Light> lights;
};

// ── The effects ──

// Screen reactive: the picture itself, key by key, with its contrast and colours carried over to LEDs. A new scene is
// there at once, a small change eases in, so that noise does not flicker.
class Mirror : public Show {
    std::vector<Light> shown;
    double gain = 1;
    bool settled = false;
    void start(const std::vector<Spot> &spots) override { shown.assign(spots.size(), {-1, -1, -1}); }
    void step(const std::vector<Spot> &spots) override {
        double high = 0;
        for (const auto &cell : picture.cells) high = std::max(high, cell.color.peak());
        // A dark scene is lifted, but it stays darker than a bright one.
        const bool anew = picture.cut || picture.time == 0;
        const double to = 1 / std::max(0.4, high);
        settled = std::abs(to - gain) < 0.004;
        gain = anew || settled ? to : std::lerp(gain, to, follow(picture.seconds, to < gain ? 0.2 : 0.6));
        for (const Spot &spot : spots) {
            Light &here = shown[size_t(spot.id)];
            const Light &now = picture.of(spot);
            const double change = apart(now, here);
            if (anew || change < 0.006 || here.r < 0) {
                here = now;
                continue;
            }
            here = mix(here, now, follow(picture.seconds, std::lerp(0.22, 0.02, smooth((change - 0.03) / 0.15))));
            settled = false;
        }
    }
    Light light(const Spot &p) const override {
        const Light &c = shown[size_t(p.id)];
        const double saturation = c.chroma() / std::max(c.peak(), 1e-6), level = std::pow(unit(c.peak() * gain), 0.75);
        const Light color = mix(White, hue(hueOf(c)), (1 - std::pow(1 - saturation, 2.2)) * certain(c));
        // Black keeps a trace of its own colour.
        return color * std::max(level, 0.11);
    }
    Light ground() const override { return {}; }
    // Spreads a picture of one colour over the wheel; a grey one gets a tint.
    Light turned(const Light &light, const Spot &p, std::optional<double> turns) const override {
        if (!turns) return light;
        const double peak = light.peak(), saturation = light.chroma() / std::max(peak, 1e-6);
        return mix(White, hue(hueOf(light) + *turns + 0.42 * p.x + 0.12 * p.y), 0.7 + 0.3 * saturation) * peak;
    }
public:
    bool resting() const override { return settled && picture.settled(); }
};

// Edge light: a waterfall. The bottom edge of the picture pours over the hinge in its own colours and runs down the keys,
// so every change there comes towards the hands as a crest. A bright edge reaches further.
class EdgeSpill : public Show {
    static constexpr int Columns = 16;
    static constexpr double RowTime = 0.07;
    struct Drop {
        Light color;
        double level = 0, crest = 0;
    };
    std::array<std::array<Drop, Columns>, 10> rows{};
    std::array<int, Columns> hueBefore{};
    double due = 0;
    std::array<Drop, Columns> edge() {
        std::array<Drop, Columns> out{};
        double high = 0.3;
        for (int column = 0; column < Columns; ++column) {
            const Light c = picture.at((column + 0.5) / Columns, 0.93, 3, 4, &hueBefore[size_t(column)]);
            out[size_t(column)] = {vivid(c, 0.58), c.peak(), 0};
            high = std::max(high, c.peak());
        }
        for (Drop &drop : out) drop.level = std::sqrt(drop.level / high);
        return out;
    }
    void start(const std::vector<Spot> &) override { rows.fill(edge()); }
    void step(const std::vector<Spot> &) override {
        for (due += picture.seconds; due >= RowTime; due -= RowTime) {
            auto now = edge();
            for (size_t x = 0; x < Columns; ++x) {
                const double change = std::max(apart(now[x].color, rows[0][x].color), 1.5 * std::abs(now[x].level - rows[0][x].level));
                now[x].crest = std::max(change > 0.22 ? unit(1.2 * change) : 0, 0.45 * rows[0][x].crest);
            }
            std::move_backward(rows.begin(), rows.end() - 1, rows.end());
            rows[0] = now;
        }
    }
    Light light(const Spot &p) const override {
        const double depth = (p.y - Rear) / (Front - Rear), row = std::min(depth * 8 + due / RowTime, 8.999);
        const size_t x = size_t(std::min(int(p.x * Columns), Columns - 1));
        const Drop &a = rows[size_t(row)][x], &b = rows[size_t(row) + 1][x];
        const double t = row - int(row), level = std::lerp(a.level, b.level, t), crest = std::lerp(a.crest, b.crest, t);
        const double reach = std::exp(-std::pow(depth / (0.32 + 0.55 * level), 2));
        // Water falls in strands, each at its own pace.
        const double strand = chance(unsigned(x), 17), ripple = 0.66 + 0.34 * std::cos(Tau * (1.7 * depth - (0.9 + 0.5 * strand) * picture.time + strand));
        return mix(a.color, b.color, t) * (reach * ripple * (0.35 + 0.65 * level) + 0.9 * crest) + White * (0.35 * crest);
    }
};

// Motion embers: a fire that lives on movement. Whatever moves is fuel, the flames lean to the rear, cool on the way and
// throw sparks; on a still picture a bed of coals glows at the front.
class Embers : public Show {
    static constexpr int Columns = 20, Rows = 8;  // rear strip, six rows of keys, front strip
    struct Spark {
        double x, y, vx, vy, age;
    };
    std::array<std::array<double, Columns>, Rows> heat{};
    std::vector<Spark> sparks;
    double owed = 0;
    unsigned count = 0;
    double at(double x, double y) const {
        x = std::clamp(x, 0.0, Columns - 1.001), y = std::clamp(y, 0.0, Rows - 1.001);
        const auto &a = heat[size_t(y)], &b = heat[size_t(y) + 1];
        const double fx = x - int(x);
        return std::lerp(std::lerp(a[size_t(x)], a[size_t(x) + 1], fx), std::lerp(b[size_t(x)], b[size_t(x) + 1], fx), y - int(y));
    }
    void step(const std::vector<Spot> &) override {
        const double t = picture.time, seconds = picture.seconds, rise = 6 * seconds, cooling = fade(seconds, 0.42);
        auto next = heat;
        for (int y = 0; y < Rows; ++y)
            for (int x = 0; x < Columns; ++x) {
                const double sway = 0.8 * (noise(0.4 * x + 20, 0.5 * y + 1.3 * t) - 0.5);
                const double coals = y < Rows - 2 ? 0 : (0.20 + 0.10 * (y - (Rows - 2))) * (0.45 + 0.9 * noise(0.8 * x + 7, 1.1 * t + 3 * y));
                const double fuel = std::pow(picture.motionAt((x + 0.5) / Columns, (y - 0.5) / (Rows - 2)), 0.7);
                next[size_t(y)][size_t(x)] = std::max({at(x + sway, y + rise) * cooling, fuel, coals});
            }
        heat = next;
        // The livelier the fire, the more sparks fly.
        for (Spark &spark : sparks) spark.age += seconds, spark.x += spark.vx * seconds, spark.y += spark.vy * seconds;
        discard(sparks, [](const Spark &spark) { return spark.age > 0.7 || spark.y < Rear - 0.1; });
        for (owed = std::min(2.0, owed + seconds * 14 * picture.energy); owed >= 1; owed -= 1) {
            ++count;
            const auto &from = picture.best([&](const Picture::Cell &cell, unsigned i) { return cell.motion * (0.4 + chance(i, count)); });
            sparks.push_back({from.x * picture.aspect, from.y, 1.4 * (chance(count, 1) - 0.5), -1.1 - chance(count, 2), 0});
        }
    }
    Light light(const Spot &p) const override {
        static constexpr std::array<Light, 6> fire{{{0.03, 0, 0.01}, {0.42, 0.02, 0}, {0.95, 0.10, 0}, {1, 0.42, 0}, {1, 0.78, 0.08}, {1, 1, 0.75}}};
        const double lick = noise(1.6 * p.u * 3 + 11, 3 * p.y + 6 * picture.time) - 0.5;
        Light out = ramp(fire, at(p.x * Columns - 0.5, (p.y + 0.2) * 5) * (1 + 0.7 * lick));
        for (const Spark &spark : sparks) out = lighten(out, Light{1, 0.85, 0.35} * (bump(std::hypot(p.u - spark.x, p.y - spark.y), 0.10) * (1 - spark.age / 0.7)));
        return out;
    }
    Light ground() const override { return {0.13, 0.01, 0.02}; }
};

// Stained glass: a church window. Every pane takes the pigment closest to its part of the picture, dark lead lies
// between the panes, and the sun stands behind the brightest place of the picture: its rays turn slowly over the glass.
class Glass : public Show {
    static constexpr int Columns = 6, Rows = 3, Panes = Columns * Rows, Clear = 7;
    std::array<Light, Panes> panes{};
    std::array<int, Panes> pigment{};
    std::vector<std::pair<int, double>> cut;  // each light's pane and how far it lies from the lead
    static double middleX(int pane) { return (pane % Columns + 0.5 + 0.55 * (chance(unsigned(pane), 3) - 0.5) + (pane / Columns % 2 ? 0.25 : -0.25)) / Columns; }
    static double middleY(int pane) { return (pane / Columns + 0.5 + 0.4 * (chance(unsigned(pane), 4) - 0.5)) / Rows; }
    void start(const std::vector<Spot> &spots) override {
        cut.clear();
        for (const Spot &p : spots) {
            double nearest = 9, second = 9;
            int pane = 0;
            for (int i = 0; i < Panes; ++i) {
                const double d = std::hypot(p.u - middleX(i) * picture.aspect, 1.25 * (p.y - middleY(i)));
                if (d < nearest) second = nearest, nearest = d, pane = i;
                else second = std::min(second, d);
            }
            cut.emplace_back(pane, p.key ? smooth((second - nearest - 0.02) / 0.12) : 1);
        }
    }
    void step(const std::vector<Spot> &) override {
        // The last one is clear glass, for what has no colour.
        static constexpr std::array<Light, 8> pigments{{{1, 0.02, 0.10}, {1, 0.38, 0}, {1, 0.80, 0}, {0, 0.85, 0.20}, {0, 0.85, 0.85}, {0.02, 0.15, 1}, {0.62, 0, 1}, {0.95, 0.90, 0.75}}};
        static constexpr std::array<double, 7> hues{0.98, 0.07, 0.14, 0.36, 0.50, 0.63, 0.79};
        for (int pane = 0; pane < Panes; ++pane) {
            const Light c = picture.at(middleX(pane), middleY(pane), 5);
            if (picture.fresh) {
                int &chosen = pigment[size_t(pane)];
                double nearest = 1;
                const int before = std::exchange(chosen, Clear);
                if (c.chroma() > 0.14 * c.peak() && c.chroma() > 0.03)
                    for (int i = 0; i < Clear; ++i)
                        if (const double d = std::abs(wrap(hues[size_t(i)] - hueOf(c) + 0.5) - 0.5) - (i == before ? 0.03 : 0); d < nearest) nearest = d, chosen = i;
            }
            const Light to = pigments[size_t(pigment[size_t(pane)])] * (0.38 + 0.55 * picture.exposed(c.luma()));
            panes[size_t(pane)] = picture.time == 0 ? to : mix(panes[size_t(pane)], to, follow(picture.seconds, 0.2));
        }
    }
    Light light(const Spot &p) const override {
        const auto &[pane, lead] = cut[size_t(p.id)];
        const double du = p.u - picture.sun.x() * picture.aspect, dy = p.y - (1.2 * picture.sun.y() - 0.1), away = std::hypot(du, dy);
        const double ray = std::pow(0.5 + 0.5 * std::cos(5 * std::atan2(dy, du) + 0.9 * picture.time), 3) * unit(away / 0.3);
        const double sun = bump(away, 0.42) + 0.75 * ray * bump(away, 1.5);
        return (panes[size_t(pane)] * (0.8 + 1.1 * sun) + White * (0.3 * bump(away, 0.3))) * std::lerp(0.12, 1.0, lead);
    }
};

// Pan compass: when the camera moves, arrows run across the keys the same way in the colour of that direction. Then the
// needle of a compass swings in and goes on pointing there.
class Compass : public Show {
    Pan pan;
    QPointF heading{0, -1};
    double strength = 0, speed = 0, drift = 0, swing = 1;
    void step(const std::vector<Spot> &) override {
        pan.look(picture);
        const double length = std::hypot(pan.speed.x(), pan.speed.y());
        strength *= fade(picture.seconds, 0.45);
        swing *= fade(picture.seconds, 1.6);
        if (length > 1.5) {
            const QPointF to = pan.speed / length, blend = strength > 0.1 ? heading + (to - heading) * follow(picture.seconds, 0.12) : to;
            heading = blend / std::max(1e-6, std::hypot(blend.x(), blend.y()));
            speed = length;
            strength = std::max(strength, std::sqrt(unit(speed / 10)));
            swing = 1;
        }
        drift = wrap(drift + std::clamp(speed / 26, 0.7, 2.6) * strength * picture.seconds);
    }
    Light light(const Spot &p) const override {
        const double dx = p.u - picture.aspect / 2, dy = p.y - 0.5;
        const double angle = std::atan2(heading.y(), heading.x());
        // The dial is as wide as the keyboard, so the needle never gets shorter than the rows are deep.
        const double points = angle + (0.16 + 0.6 * swing) * std::sin(2.4 * picture.time) + 0.07 * std::sin(5.3 * picture.time + 1);
        const double nx = std::cos(points), ny = std::sin(points), sx = 0.42 * dx;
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
        // A spotlight follows the action.
        const double spot = bump(std::hypot(x - picture.focus.x(), 0.6 * (p.y - picture.focus.y())), 0.24);
        const Light stage = vivid(c, 0.62) * ((0.16 + 0.84 * std::pow(picture.exposed(c.luma()), 0.8)) * (0.6 + 0.6 * spot));
        if (p.y <= Rear) return mix(velvet, stage, inside > 0 ? 0 : 0.6);
        return mix(mix(stage, hem, unit(inside / 0.02 + 1)), velvet, unit((inside - 0.035) / 0.02));
    }
};

// Neon contour (ink contour): a neon drawing on black paper. Upright edges are cyan and level ones pink; light runs along
// the strokes. A new tube flickers before it burns, an old one goes out slowly. Only the strongest edges of the picture
// get a tube, however busy it is.
class Contour : public Show {
    struct Tube {
        double dx = 0, dy = 0, level = 0;
    };
    std::vector<Tube> tubes;
    double scale = 0.2;
    // Mean contrast in both directions around a key. Colours of the same brightness have an edge too.
    void trace(Tube &tube, const Spot &p) const {
        const int cx = int(std::lround(p.x * (Wide - 1))), cy = int(std::lround((6 * unit(p.y) + 0.5) / 7 * High));
        const auto contrast = [](const Picture::Pixel &a, const Picture::Pixel &b) { return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)}); };
        float dx = 0, dy = 0;
        for (int y = cy - 2; y <= cy + 2; ++y)
            for (int x = cx - 2; x <= cx + 2; ++x) {
                const Picture::Pixel &here = picture.pixel(x, y);
                dx += std::max(0.0f, contrast(here, picture.pixel(x + 1, y)) - 0.04f), dy += std::max(0.0f, contrast(here, picture.pixel(x, y + 1)) - 0.04f);
            }
        tube.dx = dx / 25, tube.dy = dy / 25;
    }
    void start(const std::vector<Spot> &spots) override {
        tubes.assign(spots.size(), {});
        for (const Spot &spot : spots) trace(tubes[size_t(spot.id)], spot);
    }
    void step(const std::vector<Spot> &spots) override {
        if (picture.fresh) {
            std::vector<double> sizes;
            sizes.reserve(spots.size());
            for (const Spot &spot : spots) {
                Tube &tube = tubes[size_t(spot.id)];
                trace(tube, spot);
                sizes.push_back(std::max(tube.dx, tube.dy));
            }
            // The strength that one key in eight exceeds is drawn in full.
            const auto strong = sizes.begin() + std::ptrdiff_t(sizes.size() * 7 / 8);
            std::nth_element(sizes.begin(), strong, sizes.end());
            const double to = std::max(0.02, *strong);
            scale = picture.time == 0 || picture.cut ? to : std::lerp(scale, to, follow(std::max(picture.seconds, 0.02), 0.3));
        }
        const unsigned moment = unsigned(picture.time / 0.06);
        for (const Spot &spot : spots) {
            Tube &tube = tubes[size_t(spot.id)];
            const double to = unit((std::max(tube.dx, tube.dy) / scale - 0.32) / 0.68);
            if (picture.time == 0) tube.level = to;
            else if (to <= tube.level) tube.level += (to - tube.level) * follow(picture.seconds, 0.35);
            else if (to < tube.level + 0.3 || chance(moment, unsigned(spot.id)) > 0.55) tube.level += (to - tube.level) * follow(picture.seconds, 0.07);
        }
    }
    Light light(const Spot &p) const override {
        const Tube &tube = tubes[size_t(p.id)];
        const bool upright = tube.dx > tube.dy;
        const double run = 0.75 + 0.25 * std::cos(upright ? 5 * p.y - 7 * picture.time : 3.4 * p.u - 7 * picture.time);
        return (upright ? Light{0, 0.95, 1} : Light{1, 0.02, 0.50}) * (std::pow(tube.level, 1.1) * run * 1.15);
    }
    Light ground() const override { return {0.09, 0.04, 0.17}; }
};

// Shadow theatre: a lantern swings behind a paper screen. Bright parts of the picture let its amber light through, dark
// parts are black puppets with a thin moonlit rim. Their shadows are larger than they are and lean away from the lantern.
class Lantern : public Show {
    QPointF lantern{0.5, 0.45};
    std::vector<double> paper;
    void start(const std::vector<Spot> &spots) override { paper.assign(spots.size(), 0); }
    void step(const std::vector<Spot> &spots) override {
        lantern = {0.5 + 0.42 * std::sin(0.8 * picture.time), 0.45 + 0.25 * std::cos(1.6 * picture.time)};
        const double range = std::max(0.08, picture.brightest - picture.darkest);
        const double edge = 0.5 * picture.middle + 0.25 * (picture.darkest + picture.brightest);
        for (const Spot &p : spots) {
            const double x = std::lerp(lantern.x(), p.x, 0.76), y = std::lerp(lantern.y(), unit(p.y), 0.80);
            paper[size_t(p.id)] = smooth((picture.at(x, y, 2).luma() - edge) / (0.35 * range) + 0.5);
        }
    }
    Light light(const Spot &p) const override {
        const double through = paper[size_t(p.id)], away = std::hypot(0.55 * (p.x - lantern.x()) * picture.aspect, p.y - lantern.y());
        const double flicker = 0.86 + 0.28 * (noise(6 * picture.time, 3) - 0.5);
        const Light flame = mix(Light{1, 0.74, 0.16}, Light{0.92, 0.17, 0}, smooth(away / 0.95)) * (flicker * (1.2 - 0.6 * unit(0.8 * away)));
        const double rim = through > 0.5 ? 0 : 4 * through * (1 - through);
        return lighten(flame * through, Light{0.05, 0.25, 0.85} * (0.8 * rim * rim));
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
            return apart(right, {}) + apart(below, {}) + 0.6 * cell.color.chroma() + 2.5 * cell.motion;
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
        const Light &c = picture.of(p);
        const double level = picture.exposed(c.luma()), sharp = unit((radius - d) / 0.12 + 0.5);
        const Light blur = mix(Light{0.02, 0.03, 0.20}, Light{0.12, 0.28, 0.62}, level * level) * 0.75;
        const Light clear = vivid(c, 0.13) * (0.6 + 0.4 * level);
        return mix(blur, clear, sharp) + Light{0.75, 0.9, 1} * (0.75 * bump(d - radius - 0.03, 0.07));
    }
};

// Rain glass: a fogged window, dim in the light of the picture. Drops run down it and wipe a narrow track through which
// the picture shines, then the glass fogs up again. The more the picture moves, the harder it rains.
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
        const double seconds = picture.seconds, fog = fade(seconds, 0.75);
        for (owed += seconds * std::lerp(2.2, 7.5, picture.energy); owed >= 1; owed -= 1, ++count)
            drops.push_back({chance(count, 1), Rear - 0.1, std::lerp(0.8, 1.7, chance(count, 2)) * (1 + picture.energy), 0.3 * chance(count, 3)});
        for (double &c : clear) c *= fog;
        for (Drop &drop : drops) {
            // A drop sticks for a moment now and then.
            const double from = drop.y, stuck = noise(9 * drop.x, 5 * picture.time + 50 * drop.x) < drop.hold ? 0.15 : 1;
            drop.y += drop.speed * stuck * seconds;
            for (const Spot &spot : spots)
                if (std::abs(spot.u - drop.x * picture.aspect) < 0.10 && spot.y > from - 0.12 && spot.y < drop.y + 0.05) clear[size_t(spot.id)] = 1;
        }
        discard(drops, [](const Drop &drop) { return drop.y > Front + 0.1; });
    }
    Light light(const Spot &p) const override {
        const Light &c = picture.of(p);
        const Light mist = mix(Light{0.17, 0.25, 0.36}, picture.mean, 0.35) * (0.45 + 0.35 * noise(2 * p.u + 0.3 * picture.time, 2 * p.y + 9));
        const double see = smooth(1.3 * clear[size_t(p.id)]);
        Light out = mix(mist, vivid(c, 0.52) * (0.35 + 0.65 * picture.exposed(c.luma())), see);
        for (const Drop &drop : drops)
            if (const double du = p.u - drop.x * picture.aspect; std::abs(du) < 0.25) out += Light{0.75, 0.95, 1} * (0.8 * bump(du, 0.1) * bump(p.y - drop.y, 0.13));
        return out;
    }
};

// Color river: the picture's leading colours as streams that wind along the keyboard, side by side, each as broad as its
// share of the picture. Light drifts down each at its own speed; movement on the screen makes the river run.
class River : public Show {
    double flow = 0, foam = 0;
    std::array<double, 5> banks{0, 0.25, 0.5, 0.75, 1};
    void step(const std::vector<Spot> &) override {
        flow += picture.seconds * (0.35 + 1.5 * picture.energy);
        std::array<double, 4> width{};
        double all = 0;
        const double k = picture.time == 0 ? 1 : follow(picture.seconds, 0.5);
        // The white of a page is a stream too, in place of the weakest colour.
        foam += (smooth((picture.pale - picture.shares[3] - 0.05) / 0.25) - foam) * k;
        for (size_t n = 0; n < 4; ++n) {
            const double share = n < 3 ? picture.shares[n] * (1 - picture.pale) : std::max(picture.pale, picture.shares[n]);
            all += width[n] = std::max(0.18, share);
        }
        double bank = 0;
        for (size_t n = 0; n < 4; ++n) bank += width[n] / all, banks[n + 1] += (bank - banks[n + 1]) * k;
    }
    Light light(const Spot &p) const override {
        const double bend = 0.34 * std::sin(1.9 * p.u - 1.5 * flow) + 0.14 * std::sin(4.1 * p.u - 2.6 * flow + 1);
        const double across = wrap((p.y + bend + 0.3) / 1.6);
        size_t stream = 0;
        while (stream < 3 && across >= banks[stream + 1]) ++stream;
        // How far the nearest bank is, in rows' depths.
        const double bank = 1.6 * std::min(across - banks[stream], banks[stream + 1] - across);
        const double glint = std::pow(0.5 + 0.5 * std::cos(Tau * (0.42 * p.u - (0.55 + 0.17 * double(stream)) * flow) + 2.4 * double(stream)), 5);
        const Light water = stream < 3 ? picture.lead(int(stream), 0.55) : mix(picture.lead(3, 0.55), mix(White, hue(0.55), 0.25), foam);
        return water * (std::lerp(0.18, 0.72, smooth(bank / 0.13)) + 0.3 * glint) + White * (0.4 * glint * smooth(bank / 0.18));
    }
};

// Motion comet: it hunts whatever moves on the screen, swings round it and drags a rainbow tail.
class Comet : public Show {
    struct Point {
        double x, y, age;
    };
    std::vector<Point> tail;  // the oldest first
    double x = 0.5, y = 0.5, vx = 0.5, vy = 0;
    static constexpr double Life = 1.4, Step = 0.05;
    void step(const std::vector<Spot> &) override {
        const double t = picture.time, seconds = picture.seconds;
        // It circles its prey; a quiet screen lets it wander in a wide figure of eight.
        const double chase = smooth(8 * picture.energy);
        const double toX = std::lerp(0.5 + 0.43 * std::sin(1.3 * t), picture.focus.x() + 0.08 * std::cos(5.2 * t), chase);
        const double toY = std::lerp(0.5 + 0.55 * std::sin(2.6 * t), picture.focus.y() + 0.26 * std::sin(5.2 * t), chase);
        for (Point &p : tail) p.age += seconds;
        discard(tail, [](const Point &p) { return p.age > Life; });
        const int steps = std::max(1, int(std::ceil(seconds / 0.015)));
        for (int i = 1; i <= steps; ++i) {
            const double dt = seconds / steps;
            vx += ((toX - x) * 70 - 11 * vx) * dt, vy += ((toY - y) * 70 - 11 * vy) * dt;
            x += vx * dt, y += vy * dt;
            if (tail.empty() || tail.back().age - (seconds - i * dt) >= Step) tail.push_back({x, y, seconds - i * dt});
        }
    }
    Light light(const Spot &p) const override {
        // The strongest of the straight pieces between the points; the last one ends at the head.
        double glow = 0, age = 0;
        for (size_t i = 0; i < tail.size(); ++i) {
            const Point &a = tail[i], b = i + 1 < tail.size() ? tail[i + 1] : Point{x, y, 0};
            const double bu = (b.x - a.x) * picture.aspect, by = b.y - a.y, au = p.u - a.x * picture.aspect, ay = p.y - a.y;
            const double at = unit((au * bu + ay * by) / std::max(1e-6, bu * bu + by * by)), old = std::lerp(a.age, b.age, at), left = 1 - old / Life;
            const double du = au - at * bu, dy = ay - at * by, width = 0.09 + 0.11 * left, off = (du * du + dy * dy) / (width * width);
            if (off > 4) continue;
            if (const double here = std::exp(-off) * std::sqrt(left); here > glow) glow = here, age = old;
        }
        const Light out = glow > 0.02 ? hue(0.02 + 0.21 * (picture.time - age) + 0.6 * age) * glow : Light{};
        return out + White * (0.9 * bump(p.distance(x, y, picture.aspect), 0.15));
    }
    Light ground() const override { return {0.05, 0.05, 0.17}; }
};

// Paint splash: every change on the screen throws paint of its colour on the keys, right where it happened, the stronger
// the larger. The splats cover each other, drip towards the front and dry; a cut empties whole buckets.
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
        owed = std::min(2.0, owed + seconds * (0.9 + 9 * picture.energy)) + (picture.cut ? 3 : 0);
        for (; owed >= 1; owed -= 1) {
            // One of the busiest patches, another one every time; on a still picture one of the striking ones.
            ++count;
            const auto &from = picture.best([&](const Picture::Cell &cell, unsigned i) { return (cell.motion + 0.12 * cell.striking + 0.01) * (0.25 + chance(i, count)); });
            // Paint has the colour of its patch, a dark one is mixed lighter.
            const Light color = vivid(picture.at(from.x, from.y, 2), 0.62 * count);
            splats.push_back({from.x, from.y, 0, 0.20 + 0.28 * from.motion + 0.10 * chance(count, 3) + (picture.cut ? 0.2 : 0), Tau * chance(count, 4), color * std::lerp(0.7, 1.0, picture.exposed(from.light))});
        }
        const double dry = fade(seconds, 4);
        for (Light &light : paint) light = light * (light.peak() < 0.3 ? 1 : dry);
        for (Splat &splat : splats) {
            splat.age += seconds;
            for (const Spot &spot : spots) {
                const double dx = spot.u - splat.x * picture.aspect, dy = spot.y - splat.y;
                if (std::abs(dx) > 1.7 * splat.size) continue;
                const bool dripped = std::abs(dx - 0.6 * splat.size * std::sin(splat.seed)) < 0.09 && dy > 0 && dy < splat.size + 0.55 * unit((splat.age - 0.2) / 0.9);
                if (!dripped) {
                    if (splat.age >= 0.25) continue;
                    const double angle = std::atan2(dy, dx);
                    if (std::hypot(dx, dy) >= splat.size * unit(0.4 + splat.age / 0.15) * (1 + 0.32 * std::sin(3 * angle + splat.seed) + 0.28 * std::sin(7 * angle - 2 * splat.seed))) continue;
                }
                paint[size_t(spot.id)] = splat.color;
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
            // It takes its breath under something that catches the eye, where no other bubble has just been.
            const auto &from = picture.best([&](const Picture::Cell &cell, unsigned i) {
                double room = 1;
                for (const Bubble &b : bubbles) room = std::min(room, 2 * std::abs(b.x - cell.x) + 0.4 * (Front - b.y));
                return (cell.pull() + 0.15) * (0.4 + 0.6 * chance(i, count)) * room;
            });
            const double size = 0.24 + 0.26 * chance(count, 15);
            if (bubbles.size() < 9) bubbles.push_back({from.x, Front + size, size, chance(count, 16), 0, 0, vivid(picture.at(from.x, from.y, 2), 0.42 + 0.5 * chance(count, 13))});
        }
    }
    Light light(const Spot &p) const override {
        const Light sea = mix(Light{0, 0.22, 0.34}, Light{0.01, 0.02, 0.26}, unit(p.y)) * (0.8 + 0.3 * std::sin(1.7 * p.u + 1.2 * picture.time + 3 * p.y));
        Light out = sea;
        for (const Bubble &b : bubbles) {
            const double size = b.size + 1.6 * b.burst;
            if (std::abs(p.y - b.y) > size + 0.2) continue;
            const double d = p.distance(b.x + sway(b) / picture.aspect, b.y, picture.aspect);
            if (d > size + 0.2) continue;
            const double whole = 1 - b.burst / 0.3, rim = bump(d - size, 0.075) * whole;
            if (d < size) out = mix(out, b.color * 0.10, 0.8 * whole);
            out = mix(out, b.color, rim) + White * (0.7 * b.burst / 0.3 * rim);
            out += White * (0.75 * whole * bump(p.distance(b.x + (sway(b) - 0.5 * b.size) / picture.aspect, b.y - 0.55 * b.size, picture.aspect), 0.075));
        }
        return out;
    }
};

// Flip mosaic: a split-flap board of large tiles in the picture's colours. A tile whose part changes turns over at once; a
// cut turns the whole board, tile after tile from where it moved, over its back in the opposite colour.
class FlapBoard : public Show {
    static constexpr int Columns = 6, Rows = 2;
    struct Tile {
        Light shown, next, face;
        double turn = 1;   // 0..1 while it turns over
        double back = -9;  // the time until it shows its back, then while it does
        int hue = -1;
    };
    std::array<Tile, Columns * Rows> tiles{};
    double wait = 4;
    void step(const std::vector<Spot> &) override {
        wait -= picture.seconds;
        const bool wave = picture.cut || wait <= 0;
        if (wave) wait = 6;
        for (int i = 0; i < Columns * Rows; ++i) {
            Tile &tile = tiles[size_t(i)];
            const double x = (i % Columns + 0.5) / Columns, y = (i / Columns + 0.5) / Rows;
            if (picture.fresh) {
                const Light c = picture.at(x, y, 5, 8, &tile.hue);
                tile.face = vivid(c, 0.56 + 0.045 * (i % Columns)) * (0.42 + 0.58 * picture.exposed(c.luma()));
            }
            if (picture.time == 0) tile.shown = tile.next = tile.face;
            tile.back -= picture.seconds;
            if (wave) tile.back = 0.02 + 0.9 * std::hypot(x - picture.focus.x(), 0.5 * (y - picture.focus.y()));
            // The back is seen for a moment only, then the picture is there again.
            constexpr double Shown = 0.75;
            const bool back = tile.back <= 0 && tile.back > -Shown;
            const Light now = back ? hue(hueOf(tile.face) + 0.5) * std::max(0.6, tile.face.peak()) : tile.face;
            if (tile.turn >= 1 && apart(now, tile.next) > 0.22) tile.shown = tile.next, tile.next = now, tile.turn = 0;
            tile.turn = std::min(1.0, tile.turn + picture.seconds / 0.45);
        }
    }
    Light light(const Spot &p) const override {
        const double x = std::min(p.x * Columns, Columns - 1e-6), y = unit(p.y) * Rows - (p.y >= 1 ? 1e-6 : 0);
        const Tile &tile = tiles[size_t(y) * Columns + size_t(x)];
        const double open = std::abs(1 - 2 * tile.turn);  // 1 flat, 0 edge on
        const double off = p.key ? std::abs(y - int(y) - 0.5) * 2 : 0;
        const Light face = tile.turn < 0.5 ? tile.shown : tile.next;
        const double shade = (int(x) + int(y)) % 2 ? 0.62 : 1;
        if (tile.turn >= 1) return face * shade;
        // The hinge line catches the light when the flap stands on edge.
        return mix(face * (shade * unit((open + 0.12 - off) / 0.2)), White, bump(off, 0.45) * std::pow(1 - open, 2));
    }
};

// Radar sweep: a green scope. The beam turns round the middle; where something stands out from the picture or moves it
// finds an echo, amber or red, which fades until the beam comes back.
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
        double most = 0;
        for (const auto &cell : picture.cells) most = std::max(most, cell.pull());
        // The places the beam passes in this frame that catch the eye more than all around them.
        for (const auto &cell : picture.cells) {
            if (cell.pull() < std::max(0.10, 0.3 * most) || wrap(beam - angle(cell.x, cell.y)) > wrap(beam - before)) continue;
            bool peak = true;
            for (const auto &other : picture.cells)
                if (&other != &cell && std::abs(other.x - cell.x) < 0.14 && std::abs(other.y - cell.y) < 0.25)
                    peak &= other.pull() < cell.pull() || (other.pull() == cell.pull() && &other > &cell);
            if (peak) echoes.push_back({cell.x, 1.2 * cell.y - 0.1, 0, 0.17 + 0.12 * unit(cell.pull()), cell.motion > 0.3});
        }
    }
    Light light(const Spot &p) const override {
        const double since = wrap(beam - angle(p.x, p.y));
        const double r = std::hypot((p.x - 0.5) * picture.aspect * 0.45, p.y - 0.5);
        const double rings = 0.13 * std::pow(0.5 + 0.5 * std::cos(Tau * r / 0.36), 6);
        Light out = Light{0, 1, 0.22} * (0.05 + rings + 0.62 * std::exp(-since * 7)) + Light{0.5, 1, 0.6} * bump(since, 0.03);
        for (const Echo &echo : echoes) {
            const double glow = bump(p.distance(echo.x, echo.y, picture.aspect), echo.size) * std::exp(-1.1 * echo.age / Period);
            out = mix(out, echo.moving ? Light{1, 0.06, 0} : Light{1, 0.62, 0}, unit(1.4 * glow));
        }
        return out;
    }
    Light ground() const override { return {0, 0.13, 0.04}; }
};

// Prism: a white beam, as bright as the picture, falls into a prism and leaves it as a rainbow. Each colour of the fan is
// as strong as it is in the picture, so the keyboard shows the spectrum of the screen.
class Prism : public Show {
    double travel = 0, rich = 1, tilt = 0.5;
    void step(const std::vector<Spot> &) override {
        travel += picture.seconds * (0.8 + 2.2 * picture.energy);
        // Grey light hardly spreads, colourful light opens the whole fan; it leaves towards the bright side of the picture.
        const double k = picture.time == 0 ? 1 : follow(picture.seconds, 0.4);
        rich += (std::lerp(0.5, 1.0, smooth(picture.richness)) - rich) * k;
        tilt += (0.3 + 0.4 * picture.sun.y() + 0.07 * std::sin(0.6 * picture.time) - tilt) * k;
    }
    static constexpr double At = 0.27;
    Light light(const Spot &p) const override {
        const double from = p.u - At * picture.aspect;
        // The glass: a triangle with a cold rim.
        const double width = 0.10 + 0.34 * unit(p.y), rim = std::abs(from) - width;
        if (p.key && rim < 0.06) return mix(Light{0.02, 0.05, 0.16}, Light{0.45, 0.75, 1}, bump(rim, 0.09)) + White * (0.5 * bump(from + 0.1, 0.12) * bump(p.y - 0.5, 0.16));
        if (from < 0) {
            const double beam = bump(p.y - std::lerp(0.5, 1 - tilt, unit(-from)), 0.13);
            return White * (beam * (0.30 + 0.60 * std::sqrt(picture.mean.luma()) + 0.3 * std::pow(0.5 + 0.5 * std::cos(Tau * (0.9 * p.u - 1.3 * travel)), 4)));
        }
        const double spread = (0.16 + 0.36 * from) * rich, band = (p.y - std::lerp(0.5, tilt, unit(from / 2))) / spread;
        if (std::abs(band) > 1.12) return {};
        // Red at the top to violet at the bottom.
        const double at = (unit((band + 1) / 2)) * 0.80, family = at * 12;
        const double here = std::lerp(picture.hues[size_t(family) % 12], picture.hues[(size_t(family) + 1) % 12], family - int(family));
        const double wave = 0.5 + 0.5 * std::cos(Tau * (0.55 * from - travel));
        // What the picture lacks stays a faint line, so that the fan is the picture's own spectrum.
        return hue(at) * (unit((1.12 - std::abs(band)) / 0.2) * (0.24 + std::sqrt(here) * (0.62 + 0.30 * wave * wave))) + White * (0.4 * here * std::pow(wave, 6));
    }
};

// Heat camera: a thermal picture in bands from blue over green and yellow to red. Fire, skin and lamps are hot, a blue sky
// and shadows are cold, and what moves runs warm and leaves a trail that cools slowly. The hottest place blinks white.
class Thermal : public Show {
    std::vector<double> heat;
    QPointF hottest{0.5, 0.5};
    void start(const std::vector<Spot> &spots) override { heat.assign(spots.size(), 0); }
    void step(const std::vector<Spot> &spots) override {
        double most = -1;
        QPointF to;
        for (const Spot &spot : spots) {
            double &here = heat[size_t(spot.id)];
            const Light &c = picture.of(spot);
            // Red and yellow are warm, blue is cold; grey is neither.
            const double warmth = (c.r - c.b) / std::max(0.25, c.peak()) * certain(c);
            const double now = picture.exposed(c.luma()) * (0.92 + (warmth > 0 ? 0.30 : 0.55) * warmth) + 0.22 * std::max(0.0, warmth) + 0.35 * picture.motionAt(spot.x, unit(spot.y));
            here += (now - here) * (picture.time == 0 ? 1 : follow(picture.seconds, now > here ? 0.08 : 1.3));
            const double near = std::hypot((spot.x - hottest.x()) * picture.aspect, spot.y - hottest.y());
            if (const double score = here + 0.25 * unit(1 - near / 0.7); spot.key && score > most) most = score, to = QPointF(spot.x, spot.y);
        }
        hottest += (to - hottest) * follow(picture.seconds, 0.18);
    }
    Light light(const Spot &p) const override {
        static constexpr std::array<Light, 8> bands{{{0.05, 0, 0.35}, {0, 0.10, 0.95}, {0, 0.60, 1}, {0, 0.90, 0.45}, {0.45, 1, 0}, {1, 0.82, 0}, {1, 0.32, 0}, {1, 0, 0.02}}};
        const double shimmer = 0.16 * (noise(1.7 * p.u + 5, 1.6 * p.y + 1.6 * picture.time) - 0.5);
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
        level += (0.16 + 0.72 * std::pow(picture.mean.luma(), 0.7) - level) * follow(picture.seconds, 0.6);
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
        if (depth < -0.10) return picture.lead(0, 0.08) * (0.10 + 0.22 * unit(1 + p.y - surface));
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
        flash = std::max(picture.flash > 0.15 ? unit(0.4 + 1.5 * picture.flash) : 0, flash * fade(picture.seconds, 0.22));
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
            const double k = born ? 1 : follow(picture.seconds, 0.10), wander = 0.05 * std::sin(2.3 * picture.time + 2.1 * double(n));
            arc.x += (best->x + wander - arc.x) * k, arc.y += (best->y * 1.2 - 0.1 - arc.y) * k;
            arc.color = mix(arc.color, vivid(best->color, 0.86), k);
            arc.power += (0.42 + 0.7 * unit(2 * best->pull()) - arc.power) * k;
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

// Fireflies: a summer night. They gather at the lights of the picture and blink in their colours, each to its own time; a
// flash on the screen or a cut startles the swarm, and it needs a while to settle again.
class Fireflies : public Show {
    struct Fly {
        double x, y, homeX, homeY, seed, glow;
        Light color;
    };
    std::vector<Fly> flies;
    double due = 0, fright = 0;
    void step(const std::vector<Spot> &) override {
        constexpr unsigned Count = 24;
        due -= picture.seconds;
        fright = picture.cut || picture.flash > 0.25 ? 1 : fright * fade(picture.seconds, 0.7);
        if (due <= 0 || picture.cut) {
            due = 0.4;
            std::array<bool, Picture::Cells> taken{};
            for (unsigned n = 0; n < Count; ++n) {
                // Each has its own corner of the field, so that they do not all sit on one lamp.
                const auto &home = picture.best([&](const Picture::Cell &cell, unsigned i) {
                    const double far = std::hypot((cell.x - (n + 0.5) / Count) * 2, 0.4 * (cell.y - chance(n, 2)));
                    return taken[i] ? -1 : (0.05 + cell.pull() * (0.4 + cell.color.peak())) * std::exp(-3 * far * far) * (0.8 + 0.4 * chance(i, n));
                });
                taken[size_t(&home - picture.cells.data())] = true;
                const Light tint = vivid(home.color, 0.12 + 0.10 * chance(n, 3));
                if (flies.size() <= n) flies.push_back({chance(n, 4), chance(n, 5), home.x, home.y, chance(n, 6), 0, tint});
                flies[n].homeX = home.x, flies[n].homeY = home.y;
                flies[n].color = mix(flies[n].color, tint, 0.6);
            }
        }
        for (Fly &fly : flies) {
            const double a = picture.time * (0.8 + 0.7 * fly.seed) + Tau * fly.seed, k = follow(picture.seconds, fright > 0.3 ? 0.18 : 0.5);
            const double far = 0.35 * fright, way = Tau * wrap(7.3 * fly.seed);
            fly.x += (fly.homeX + far * std::cos(way) + (0.04 + 0.08 * picture.energy) * std::sin(1.7 * a) - fly.x) * k;
            fly.y += (fly.homeY * 1.2 - 0.1 + 2 * far * std::sin(way) + 0.20 * std::sin(2.3 * a + 1) - fly.y) * k;
            // On quickly, off slowly, and dark for a while.
            const double blink = wrap(0.42 * a + 7 * fly.seed);
            fly.glow = std::max(fright, blink < 0.08 ? blink / 0.08 : fade(blink - 0.08, 0.34));
        }
    }
    Light light(const Spot &p) const override {
        const double grass = p.y > 0.7 ? 0.5 + 0.5 * noise(4 * p.u, 0.5 * picture.time) : 0;
        Light out = mix(Light{0.02, 0.02, 0.15}, Light{0.01, 0.15, 0.08}, smooth(1.2 * p.y - 0.2)) * (0.75 + 0.6 * grass);
        for (const Fly &fly : flies) {
            const double du = p.u - fly.x * picture.aspect, dy = p.y - fly.y, d = du * du + dy * dy;
            if (d < 0.16 && fly.glow > 0.02) out += fly.color * (fly.glow * (1.3 * std::exp(-d / 0.0170) + 0.16 * std::exp(-d / 0.0576))) + White * (0.35 * fly.glow * std::exp(-d / 0.0049));
        }
        return out;
    }
};

// Color vortex: a black hole. The picture's leading colours spiral into it, faster the closer they come, past a ring of
// white fire around the dark eye. It turns the way the camera pans, movement spins it up, and at a cut it swallows the old
// scene: a bright ring falls in, with the new colours behind it.
class Vortex : public Show {
    Pan pan;
    std::array<Light, 3> arms{}, before{};
    double turn = 0, spin = 0.22, way = 1, fall = 0;
    void step(const std::vector<Spot> &) override {
        pan.look(picture);
        if (std::abs(pan.speed.x()) > 2) way = pan.speed.x() > 0 ? 1 : -1;
        if (picture.cut && fall < 0.6) before = arms, fall = 1.6;
        fall = std::max(0.0, fall - 2.6 * picture.seconds);
        for (size_t n = 0; n < arms.size(); ++n) arms[n] = picture.lead(int(n), 0.80);
        spin += (way * (0.22 + 1.0 * picture.energy + 1.2 * (fall > 0)) - spin) * follow(picture.seconds, 0.35);
        turn += picture.seconds * spin;
    }
    Light light(const Spot &p) const override {
        const double dx = (p.u - picture.aspect / 2) * 0.62, dy = p.y - 0.5, r = std::hypot(dx, dy), angle = std::atan2(dy, dx) / Tau;
        const double arm = wrap(angle - turn - 0.55 * std::log(r + 0.08)) * 3, ridge = std::pow(0.5 + 0.5 * std::cos(Tau * (arm - 0.5)), 1.4);
        const Light color = (r < fall ? before : arms)[size_t(arm) % 3];
        const double eye = smooth((r - 0.13) / 0.08), ring = bump(r - 0.24, 0.055);
        const double hot = 0.7 + 0.3 * std::cos(Tau * (angle - 3 * turn));
        const Light out = (color * ((0.05 + 0.95 * ridge) * std::lerp(1.0, 0.72, unit(r - 0.4))) * (1 - ring) + Light{1, 0.86, 0.6} * (1.15 * ring * hot)) * eye;
        return fall > 0 ? out + White * (0.9 * bump(r - fall, 0.14)) : out;
    }
};

// Pop art (screen pulse): three small prints of the picture side by side, each in three loud colours; every beat hands the
// colours on to the next print. Without sound they change on their own, and at every cut.
class PopArt : public Show {
    double low = 0.3, high = 0.6, pulse = 0, wait = 1.6, slide = 1;
    unsigned beats = 0, turn = 0;
    std::vector<double> levels;  // of the picture where each light prints it
    void start(const std::vector<Spot> &spots) override { levels.assign(spots.size(), 0), expose(spots); }
    void expose(const std::vector<Spot> &spots) {
        for (const Spot &p : spots) levels[size_t(p.id)] = picture.at(wrap(std::min(p.x * 3, 2.9999)), (6 * unit(p.y) + 0.5) / 7, 5, 2).luma();
    }
    void step(const std::vector<Spot> &spots) override {
        if (picture.fresh) expose(spots);
        // Each of the three inks gets about a third of the keys, however dark the picture is.
        std::vector<double> &sorted = scratch;
        sorted = levels;
        std::sort(sorted.begin(), sorted.end());
        const double k = picture.time == 0 || picture.cut ? 1 : follow(picture.seconds, 0.3);
        low = std::lerp(low, sorted[sorted.size() * 36 / 100] - 0.004, k);
        high = std::lerp(high, sorted[sorted.size() * 70 / 100] + 0.004, k);
        wait -= picture.seconds;
        slide = std::min(1.0, slide + picture.seconds / 0.12);
        if ((picture.time > 0 && picture.sound.beats != beats) || picture.cut || wait <= 0) ++turn, wait = 2, slide = 0;
        beats = picture.sound.beats;
        pulse = std::max(picture.sound.kick, pulse * fade(picture.seconds, 0.12));
    }
    std::vector<double> scratch;
    Light light(const Spot &p) const override {
        static constexpr std::array<std::array<Light, 3>, 4> inks{{{{{1, 0, 0.42}, {1, 0.85, 0}, {0, 0.85, 1}}},
                                                                  {{{0.02, 0.10, 1}, {1, 0.12, 0.05}, {1, 0.80, 0}}},
                                                                  {{{0, 0.62, 0.30}, {1, 0.05, 0.75}, {1, 0.92, 0.45}}},
                                                                  {{{0.42, 0, 0.95}, {0.10, 1, 0.25}, {1, 0.42, 0}}}}};
        const unsigned print = unsigned(std::min(p.x * 3, 2.9999));
        const double light = levels[size_t(p.id)];
        const size_t tone = light < low ? 0 : light < high ? 1 : 2;
        const Light now = inks[(print + turn) % 4][tone], before = inks[(print + turn + 3) % 4][tone];
        static constexpr std::array<double, 3> bright{0.34, 0.80, 0.92};
        return mix(before, now, smooth(slide)) * (bright[tone] * (1 + 0.35 * pulse));
    }
};

// Screen bars: the sound as bars that open from the middle row to both sides, the upper half in the colours of the
// picture's upper part and the lower half in those of its lower part. In silence each bar is as long as its column of the
// picture is bright, and jumps where something moves.
class MirrorBars : public Show {
    static constexpr int Count = 12;
    std::array<double, Count> bars{};
    std::array<std::array<Light, Count>, 2> colors{};
    double quiet = 1;
    void step(const std::vector<Spot> &) override {
        const SceneSound &sound = picture.sound;
        const double heard = std::max({sound.bass, sound.mid, sound.treble, sound.kick});
        quiet = heard > 0.06 ? 0 : std::min(1.0, quiet + picture.seconds / 1.5);
        const double k = picture.time == 0 || picture.cut ? 1 : follow(picture.seconds, 0.12);
        for (int i = 0; i < Count; ++i) {
            const double from = std::abs(i - (Count - 1) / 2.0) / ((Count - 1) / 2.0) * 2;  // 0 bass, 1 mids, 2 treble
            const double band = from < 1 ? std::lerp(sound.bass, sound.mid, from) : std::lerp(sound.mid, sound.treble, from - 1);
            const double loud = band * (0.78 + 0.5 * std::sin(2.7 * i + 6 * picture.time)) + 0.5 * sound.kick * unit(1 - 0.45 * from);
            double light = 0, motion = 0;
            for (int y = 0; y < Picture::Rows; ++y) {
                const auto &cell = picture.cell((i + 0.5) / Count, (y + 0.5) / Picture::Rows);
                light += picture.exposed(cell.light) / Picture::Rows, motion = std::max(motion, cell.motion);
            }
            const double seen = (0.12 + 0.62 * light) * (0.85 + 0.30 * std::sin(1.9 * i + 2.6 * picture.time)) + 0.45 * motion;
            bars[size_t(i)] = std::max(unit(std::lerp(loud, seen, smooth(quiet))), bars[size_t(i)] - 2.6 * picture.seconds);
            for (size_t half = 0; half < 2; ++half) {
                Light &color = colors[half][size_t(i)];
                const Light c = picture.at((i + 0.5) / Count, half ? 0.75 : 0.25, 2, 8);
                color = mix(color, vivid(c, 0.52 + 0.035 * i + 0.36 * double(half)) * (0.55 + 0.45 * picture.exposed(c.luma())), k);
            }
        }
    }
    Light light(const Spot &p) const override {
        const size_t x = size_t(std::min(p.x * Count, Count - 1e-6));
        const double off = std::abs(p.y - 0.5) * 2, reach = 1.55 * bars[x], lit = unit((reach - off) / 0.2 + 0.5);
        const double tip = bump(reach - off - 0.1, 0.16) * unit(3 * bars[x]);
        return colors[p.y < 0.5 ? 0 : 1][x] * (lit * (0.62 + 0.38 * unit(off))) + White * (0.45 * tip);
    }
};

// Screen shockwave: the keys are dark until something goes off. A flash or a cut on the screen sends a ring from its very
// place, a beat of the sound one from what catches the eye; the ring uncovers the picture for a moment.
class Shockwave : public Show {
    struct Ring {
        double x, y, age;
        Light color;
    };
    std::vector<Ring> rings;
    double wait = 0, since = 9;
    unsigned beats = 0, count = 0;
    void step(const std::vector<Spot> &) override {
        for (Ring &ring : rings) ring.age += picture.seconds;
        discard(rings, [](const Ring &ring) { return ring.age > 1.5; });
        wait -= picture.seconds;
        since += picture.seconds;
        const bool beat = picture.sound.beats != beats, blast = picture.flash > 0.12 && since > 0.25;
        beats = picture.sound.beats;
        if (!blast && !beat && wait > 1.4 * unit(3 * picture.energy)) return;
        wait = 2.4;
        since = 0;
        ++count;
        const auto &from = blast ? picture.cell(picture.flashAt.x(), picture.flashAt.y())
                                 : picture.best([&](const Picture::Cell &cell, unsigned i) { return (cell.pull() + 0.05) * (0.5 + chance(i, count)); });
        if (rings.size() > 3) rings.erase(rings.begin());
        rings.push_back({from.x, 1.2 * from.y - 0.1, 0, vivid(picture.at(from.x, from.y, 2), 0.31 * count)});
    }
    Light light(const Spot &p) const override {
        const Light &c = picture.of(p);
        const Light here = vivid(c, 0.62) * (0.3 + 0.7 * picture.exposed(c.luma()));
        Light out;
        for (const Ring &ring : rings) {
            const double behind = 2.7 * ring.age - p.distance(ring.x, ring.y, picture.aspect), left = unit(1 - ring.age / 1.5);
            if (behind > 0) out = lighten(out, here * (0.85 * std::sqrt(left) * std::exp(-behind / 0.55)));
            out = cover(ring.color * (1.1 * left * bump(behind, 0.13)) + White * (0.7 * left * bump(behind, 0.06)), out);
        }
        return out;
    }
};

// Falling blocks: bricks drop from the hinge where something moves on the screen, in the colour they left there, and pile
// up at the front. A full row flashes and goes; movement makes them fall faster, and a cut clears the lowest row.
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
    void clear(int row) {
        std::move(pile.begin() + row + 1, pile.end(), pile.begin() + row);
        pile.back() = {};
        cleared[size_t(row)] = 1;
    }
    void drop(Brick &brick, double above) {
        ++count;
        brick.shape = int(Shapes.size() * chance(count, 1));
        int width = 0;
        for (const auto &cell : Shapes[size_t(brick.shape)]) width = std::max(width, cell[0] + 1);
        // Where it lies lowest and closes the most gaps, and near what moves.
        double best = 99;
        for (int x = 0; x + width <= Columns; ++x) {
            const int y = landing(x, brick.shape);
            int holes = 0;
            for (const auto &[dx, dy] : Shapes[size_t(brick.shape)]) holes += dy == 0 && !filled(x + dx, y - 1);
            double cost = 2 * y + 1.2 * holes + 0.8 * chance(count, unsigned(x) + 9) + 9 * unit(3 * picture.energy) * std::abs((x + 0.5 * width) / Columns - picture.focus.x());
            for (const Brick &other : bricks) cost += &other != &brick && other.y > -2 && std::abs(other.x - x) < 5 ? 6 : 0;
            if (cost < best) best = cost, brick.x = x;
        }
        brick.y = Rows + above;
        const double x = (brick.x + 0.5 * width) / Columns;
        // The most striking colour above it, in two shades so that neighbours can be told apart.
        const auto &from = picture.best([&](const Picture::Cell &cell, unsigned i) { return (cell.pull() + 0.05) * (0.5 + chance(i, count)) * bump(cell.x - x, 0.16); });
        brick.color = vivid(picture.at(from.x, from.y, 2), 0.29 * count) * (count % 2 ? 0.95 : 0.66);
    }
    void step(const std::vector<Spot> &) override {
        const double seconds = picture.seconds;
        for (double &flash : cleared) flash = std::max(0.0, flash - seconds / 0.45);
        if (picture.cut) clear(0);
        for (Brick &brick : bricks) {
            if (brick.y <= -2) {
                drop(brick, 1 + 3 * double(&brick - bricks.data()));
                continue;
            }
            const int floor = landing(brick.x, brick.shape);
            brick.y -= seconds * (7 + 10 * picture.energy);
            if (brick.y > floor) continue;
            for (const auto &[dx, dy] : Shapes[size_t(brick.shape)])
                if (floor + dy < Rows) pile[size_t(floor + dy)][size_t(brick.x + dx)] = brick.color;
            brick.y = -2;
            // Two gaps are let pass, and a pile that grows too high loses its lowest row as it is.
            bool high = floor > 2;
            for (int y = 0; y < Rows; ++y) {
                const auto full = std::count_if(pile[size_t(y)].begin(), pile[size_t(y)].end(), [](const Light &c) { return c.peak() > 0; });
                if (full < Columns - 2 && !std::exchange(high, false)) continue;
                clear(y--);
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

// Koi pond: fish in the picture's colours glide through dark water. They gather where something moves on the screen as if it
// were food, every movement drops rings on the surface, and a flash or a cut makes them dart away.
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
    double fright = 0;
    void step(const std::vector<Spot> &) override {
        const double seconds = picture.seconds, t = picture.time;
        fright = picture.cut || picture.flash > 0.25 ? 1 : fright * fade(seconds, 0.6);
        for (size_t n = 0; n < fish.size(); ++n) {
            Fish &f = fish[n];
            // Each has a round of its own, a third of a turn apart; movement draws the rounds together around it.
            const double a = 0.55 * t + Tau * double(n) / fish.size(), call = smooth(5 * picture.energy) * (1 - fright);
            const double toU = picture.aspect * (std::lerp(0.5, std::clamp(picture.focus.x(), 0.15, 0.85), call) + std::lerp(0.47, 0.16, call) * std::cos(a));
            const double toY = std::lerp(0.5, picture.focus.y(), call) + std::lerp(0.55, 0.4, call) * std::sin(a + 0.6 * std::sin(2 * a));
            const double want = std::atan2(toY - f.y[0], toU - f.u[0]), off = Tau * (wrap((want - f.heading) / Tau + 0.5) - 0.5);
            f.heading += std::clamp(off, -2.6 * seconds, 2.6 * seconds);
            const double speed = seconds * (0.62 + 0.9 * picture.energy + 1.8 * fright + 0.15 * std::sin(3 * a)), wag = 0.35 * std::sin(8 * t + 9 * f.seed);
            f.u[0] = std::clamp(f.u[0] + speed * std::cos(f.heading + wag), -0.1, picture.aspect + 0.1);
            f.y[0] = std::clamp(f.y[0] + speed * std::sin(f.heading + wag), -0.15, 1.15);
            for (size_t i = 1; i < Joints; ++i) {
                constexpr double Link = 0.17;
                const double du = f.u[i] - f.u[i - 1], dy = f.y[i] - f.y[i - 1], length = std::max(1e-6, std::hypot(du, dy));
                f.u[i] = f.u[i - 1] + du / length * std::min(length, Link), f.y[i] = f.y[i - 1] + dy / length * std::min(length, Link);
            }
            const Light to = picture.lead(int(n), 0.05);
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
                const double width = along < 0.75 ? std::lerp(0.150, 0.095, along / 0.75) : 0.12, d = std::hypot(au - at * bu, ay - at * by);
                const Light scale = i == 2 ? mix(f.color, White, 0.8) : f.color;
                out = mix(out, scale * std::lerp(1.0, 0.6, along), unit(1.4 * bump(d, width)));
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
