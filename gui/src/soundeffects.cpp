#include "soundeffects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <numbers>
#include <optional>
#include <utility>

namespace lighting {
namespace {

constexpr double Pi = std::numbers::pi;

/// A light, 0..1 per colour as the eye sees it. More than 1 burns towards white.
struct Light {
    double r = 0, g = 0, b = 0;
    constexpr Light operator+(const Light &o) const { return {r + o.r, g + o.g, b + o.b}; }
    constexpr Light operator*(double k) const { return {r * k, g * k, b * k}; }
    Light &operator+=(const Light &o) { return *this = *this + o; }
    double peak() const { return std::max({r, g, b}); }
};
constexpr Light White{1, 1, 1};

constexpr Light hex(unsigned rgb) { return {(rgb >> 16 & 255) / 255.0, (rgb >> 8 & 255) / 255.0, (rgb & 255) / 255.0}; }
Light mix(const Light &a, const Light &b, double t) { return a * (1 - t) + b * t; }
// The brighter of two lights, colour by colour.
Light lighten(const Light &a, const Light &b) { return {std::max(a.r, b.r), std::max(a.g, b.g), std::max(a.b, b.b)}; }
// `top` covers `bottom` as far as it is lit.
Light cover(const Light &top, const Light &bottom) { return top + bottom * std::pow(1 - std::min(1.0, top.peak()), 2); }

double unit(double value) { return std::clamp(value, 0.0, 1.0); }
double smooth(double value) { value = unit(value); return value * value * (3 - 2 * value); }
double bump(double distance, double width) { distance /= width; return std::exp(-distance * distance); }
// The way covered after `age` seconds by something that sets off fast and arrives slowly.
double dash(double age, double time) { return 1 - std::exp(-std::max(0.0, age) / time); }
double fade(double age, double time) { return std::exp(-std::max(0.0, age) / time); }
double wrap(double turns) { return turns - std::floor(turns); }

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

/// A set of colours: the ground of a picture and five that play on it.
struct Palette {
    Light ground;
    std::array<Light, 5> stops;
    constexpr Palette(unsigned base, unsigned a, unsigned b, unsigned c, unsigned d, unsigned e)
        : ground(hex(base)), stops{hex(a), hex(b), hex(c), hex(d), hex(e)} {}
    const Light &operator[](unsigned i) const { return stops[i % stops.size()]; }
    /// From the first colour (0) to the last one (1).
    Light ramp(double at) const {
        at = unit(at) * (stops.size() - 1);
        const size_t i = std::min(size_t(at), stops.size() - 2);
        return mix(stops[i], stops[i + 1], at - i);
    }
    /// Round and round: 1 is the first colour again.
    Light wheel(double at) const {
        at = wrap(at) * stops.size();
        const size_t i = std::min(size_t(at), stops.size() - 1);
        return mix(stops[i], stops[(i + 1) % stops.size()], at - i);
    }
};

using Palettes = std::array<Palette, 3>;

// Each effect has three sets. "Rotate colors" goes from one to the next, always on a beat.
const Palettes &palettes(LiveMode mode) {
    static constexpr Palettes neon{{{0x02030f, 0x00e5ff, 0x2b6bff, 0xa020ff, 0xff1fa8, 0xffd000},
                                    {0x010a02, 0x00ff48, 0x9dff00, 0xffd000, 0xff5000, 0x00a0ff},
                                    {0x0c0208, 0xff0080, 0xff3d3d, 0xff9500, 0xffe14d, 0x00ffd0}}};
    static constexpr Palettes rings{{{0x080014, 0xff2bd6, 0x00e5ff, 0x8a2bff, 0xff7a00, 0x2b5bff},
                                     {0x100300, 0xff2a00, 0xffb000, 0xff0066, 0xffe066, 0xff6a00},
                                     {0x000d0c, 0x00ff9d, 0x00a2ff, 0xb6ff00, 0x00ffe1, 0x7a5cff}}};
    static constexpr Palettes rainbow{{{0x050208, 0xff0000, 0xffc800, 0x00ff30, 0x00b4ff, 0xb000ff},
                                       {0x080306, 0xff5fa2, 0xffd166, 0x06f6a0, 0x4cc9f0, 0xa078ff},
                                       {0x080100, 0xff1500, 0xff7a00, 0xffd000, 0xff2a7a, 0xa000ff}}};
    static constexpr Palettes heat{{{0x050010, 0x3a00a0, 0xc00078, 0xff3000, 0xffa800, 0xfff2a0},
                                    {0x00040e, 0x0022b0, 0x0078ff, 0x00d8ff, 0x80ffd8, 0xffffff},
                                    {0x020800, 0x005a30, 0x00c840, 0x9cff00, 0xfff000, 0xffffff}}};
    static constexpr Palettes butterfly{{{0x03030a, 0x00f0ff, 0x1040ff, 0xff9000, 0xff1060, 0xfff0a0},
                                         {0x040208, 0xb040ff, 0x4010ff, 0x30ff90, 0x00a060, 0xffffff},
                                         {0x080202, 0xffd000, 0xff5000, 0xff30c0, 0x7000ff, 0xffffff}}};
    static constexpr Palettes duel{{{0x050010, 0xff5a00, 0x0070ff, 0xd800ff, 0xff2000, 0x00d0ff},
                                    {0x040208, 0x00ff70, 0xff00b0, 0xffe000, 0x00c0a0, 0xa000ff},
                                    {0x080204, 0xff1030, 0x00ffd8, 0xb070ff, 0xff8000, 0x0080ff}}};
    static constexpr Palettes vinyl{{{0x060308, 0x3000b0, 0xc000a0, 0xff6a20, 0xffd870, 0xff1030},
                                     {0x020608, 0x003a5a, 0x0090a0, 0x40ffc0, 0xe0ffd0, 0xffa000},
                                     {0x080400, 0x5a2000, 0xc05000, 0xffa000, 0xfff0b0, 0x00a0ff}}};
    static constexpr Palettes night{{{0x02041c, 0xffb000, 0xff4800, 0x3050ff, 0xffe8a0, 0x101a70},
                                     {0x0c0214, 0x00ffc8, 0x0080ff, 0xc030ff, 0xc0fff0, 0x3a0a60},
                                     {0x01100c, 0xff50a0, 0xff1040, 0x20c080, 0xffd0e8, 0x0a4030}}};
    static constexpr Palettes garden{{{0x060a24, 0x18d040, 0xb86a00, 0xff3060, 0xffd020, 0xb050ff},
                                      {0x180818, 0x40c0a0, 0x603080, 0xff70c0, 0xffa040, 0x60a0ff},
                                      {0x001418, 0x80e020, 0x206020, 0xffffff, 0xff8000, 0x00d0ff}}};
    static constexpr Palettes cloth{{{0x060206, 0xff2050, 0xff8a00, 0xffe040, 0x0090ff, 0x00e0c0},
                                     {0x020408, 0x00d060, 0x00e0ff, 0xffffff, 0xd000ff, 0xff3090},
                                     {0x080400, 0xffc000, 0xff4000, 0xffe8b0, 0x5030ff, 0x00a0ff}}};
    static constexpr Palettes sunset{{{0x0c0208, 0xff2a2a, 0xffb000, 0xff2f9a, 0x00c8ff, 0x7a3cff},
                                      {0x020a08, 0x00ff80, 0xffe600, 0x0090ff, 0xff4000, 0xc000ff},
                                      {0x040410, 0x4cc9f0, 0xff006e, 0xfb8500, 0x3a30ff, 0x80ff00}}};
    static constexpr Palettes tube{{{0x010208, 0x00ffff, 0x0080ff, 0x9020ff, 0xff20c0, 0x4060ff},
                                    {0x060100, 0xffe000, 0xff7000, 0xff1050, 0xff50d0, 0xffa000},
                                    {0x000602, 0x40ff00, 0x00ff90, 0x00d0ff, 0x90ff60, 0x00ffc0}}};
    static constexpr Palettes tunnel{{{0x030006, 0xff0050, 0xffa800, 0x00ffa0, 0x0070ff, 0xc000ff},
                                      {0x000408, 0x00fff0, 0xff00a0, 0x00fff0, 0x6000ff, 0xffffff},
                                      {0x060200, 0xff3000, 0xffd000, 0xff3000, 0xff0090, 0xffd000}}};
    static constexpr Palettes storm{{{0x01030c, 0x0070ff, 0x00d0ff, 0x7040ff, 0xe8e0ff, 0x101850},
                                     {0x060208, 0xa000ff, 0xff40e0, 0xff2080, 0xfff0ff, 0x380848},
                                     {0x000806, 0x00a060, 0x60ffb0, 0xa0ff00, 0xf4ffe0, 0x003828}}};
    static constexpr Palettes fire{{{0x080000, 0x5a0000, 0xe01000, 0xff6000, 0xffc000, 0xfff6c0},
                                    {0x000210, 0x0008a0, 0x0040ff, 0x00a0ff, 0x60f0ff, 0xffffff},
                                    {0x040008, 0x300060, 0x9000d0, 0x00d040, 0xa0ff20, 0xffffc0}}};
    static constexpr Palettes aurora{{{0x000812, 0x00ff80, 0x00d8b0, 0x2070ff, 0xa040ff, 0xff50b0},
                                      {0x080210, 0xff3060, 0xff60a0, 0xa040ff, 0x4060ff, 0x00d0ff},
                                      {0x00060c, 0xb0ff40, 0x20ff90, 0x00c0d0, 0x3060ff, 0x9060ff}}};
    static constexpr Palettes lamp{{{0x300070, 0xff3000, 0xffa000, 0xff0070, 0xffe060, 0x6000d0},
                                    {0x003050, 0x80ff00, 0xffff40, 0x00ff80, 0xf0ffa0, 0x0060a0},
                                    {0x500020, 0x00d8ff, 0x80fff0, 0x4080ff, 0xffffff, 0xa00050}}};
    static constexpr Palettes stage{{{0x020204, 0xff0020, 0x00ff20, 0x1030ff, 0xffe000, 0xff00ff},
                                     {0x020206, 0x00ffff, 0xff00a0, 0x00ffff, 0xff00a0, 0xffffff},
                                     {0x040200, 0x40ff00, 0x40ff00, 0xff7000, 0x40ff00, 0x40ff00}}};
    static constexpr Palettes blood{{{0x100004, 0xff0828, 0x8a0020, 0x20ff70, 0xff6080, 0xffd0d8},
                                     {0x02020e, 0x9030ff, 0x3010a0, 0x00f0ff, 0xd090ff, 0xffffff},
                                     {0x0e0600, 0xffa000, 0x8a3000, 0xff2060, 0xffe080, 0xffffff}}};
    static constexpr Palettes drums{{{0x020604, 0x00ff60, 0xff30b0, 0x40e0ff, 0xffa000, 0xffffff},
                                     {0x040406, 0xff3800, 0x00a8ff, 0xffd800, 0xc040ff, 0xffffff},
                                     {0x060204, 0xc000ff, 0xff7000, 0x80ff40, 0x0080ff, 0xffffff}}};
    static constexpr Palettes sea{{{0x240814, 0x001a90, 0x0060ff, 0x00d8e0, 0xe0ffff, 0xff7040},
                                   {0x020418, 0x200060, 0x5020d0, 0x9060ff, 0xf0e0ff, 0x204080},
                                   {0x201400, 0x004838, 0x00a070, 0x40ffa0, 0xf0ffe0, 0xffb020}}};
    static constexpr Palettes spine{{{0x02020a, 0x00d8ff, 0xff2090, 0xffe000, 0x40ff60, 0xff6000},
                                     {0x060202, 0xff5000, 0x3080ff, 0xffffff, 0xff00c0, 0x00ffb0},
                                     {0x000804, 0x60ff00, 0xb030ff, 0x00ffff, 0xffb000, 0xff3060}}};
    static constexpr Palettes testCard{{{0x020202, 0xffe000, 0x00e8ff, 0x00e020, 0xff00d0, 0xff1010},
                                        {0x020204, 0xff0050, 0x00fff0, 0x2020ff, 0xffffff, 0xff00d0},
                                        {0x020200, 0xff7a00, 0x7000ff, 0xffe000, 0x00ff90, 0x0060ff}}};
    switch (mode) {
    case LiveMode::BassBloom: return rings;
    case LiveMode::SpiralRainbow: case LiveMode::Snake: case LiveMode::DiscoFloor: return rainbow;
    case LiveMode::SoundLoom: return heat;
    case LiveMode::StereoWings: return butterfly;
    case LiveMode::CrossEcho: return duel;
    case LiveMode::VinylGroove: return vinyl;
    case LiveMode::Pendulum: return night;
    case LiveMode::ChordGarden: return garden;
    case LiveMode::RhythmWeave: return cloth;
    case LiveMode::BeatWipe: case LiveMode::Fireworks: case LiveMode::Kaleidoscope: return sunset;
    case LiveMode::SoundWave: return tube;
    case LiveMode::LightTunnel: return tunnel;
    case LiveMode::Thunderstorm: return storm;
    case LiveMode::Volcano: return fire;
    case LiveMode::NorthernLights: return aurora;
    case LiveMode::LavaLamp: return lamp;
    case LiveMode::LaserShow: return stage;
    case LiveMode::Heartbeat: return blood;
    case LiveMode::DrumKit: return drums;
    case LiveMode::Ocean: return sea;
    case LiveMode::DnaHelix: return spine;
    case LiveMode::Zigzag: return cloth;
    case LiveMode::Glitch: return testCard;
    default: return neon;
    }
}

/// Where a light sits: -1..1 from left to right and from the rear to the front.
struct Spot {
    double x, y;
    int id;
    /// A block of a light strip: the rear one (y = -1) or the front one (y = 1).
    bool strip;
    double side() const { return std::abs(x); }
    /// 0 at the front, 1 at the rear.
    double rise() const { return (1 - y) / 2; }
};

/// One moment of the music, as the effects draw it.
struct Moment {
    const AudioLevels &state;
    Palette colors;
    double aspect;
    double now;
    double pace;  // times below are seconds at 120 beats a minute, so fades and ways last as many beats at any tempo
    /// Light of the last beat, clap and hi-hat: full for a frame, then fading.
    double kick, clap, hat;
    double power, beatAge, gap;  // the last beat's strength and age, seconds to the next one
    unsigned beats;
    double bass, mid, treble;  // loudness
    double drive;              // how hard the music pushes: the beat or the loudest of the rest

    double age(const SoundEar::Hit &hit) const { return (now - hit.at) * pace; }
    /// Distance on the desk, where the keyboard is much wider than deep: 1 is half its width.
    double distance(const Spot &p, double x, double y) const { return std::hypot(p.x - x, (p.y - y) / aspect); }
};

Moment momentOf(const AudioLevels &state, LiveMode mode, double aspect) {
    const SoundEar &ear = state.ear;
    const Palettes &sets = palettes(mode);
    Palette colors = sets[state.colorSet % sets.size()];
    if (state.colorBlend < 1) {
        const Palette &before = sets[state.colorSetBefore % sets.size()];
        const double t = smooth(state.colorBlend);
        colors.ground = mix(before.ground, colors.ground, t);
        for (size_t i = 0; i < colors.stops.size(); ++i) colors.stops[i] = mix(before.stops[i], colors.stops[i], t);
    }
    const SoundEar::Hit &beat = state.beats[0];
    const double kick = ear.pulse(beat, 0.07, std::clamp(0.22 * state.gap, 0.06, 0.14));
    const double bass = state.loud[SoundEar::Bass], mid = state.loud[SoundEar::Mid], treble = state.loud[SoundEar::Treble];
    return {state, colors, aspect, ear.now(), state.pace, kick, ear.pulse(ear.snare, 0.07, 0.10 / state.pace), ear.pulse(ear.hat, 0.06, 0.07 / state.pace),
            beat.power, ear.age(beat) * state.pace, state.gap * state.pace, beat.count, bass, mid, treble, std::max({kick, 0.7 * bass, 0.55 * mid})};
}

// ── The effects ──

// Audio reactive: a mirrored equalizer on black, the bass in the middle. Colour goes with the height, caps in the
// opposite colour fall slowly.
Light spectrum(const Spot &p, const Moment &m) {
    const double position = p.side() * (AudioBands - 1);
    const size_t band = std::min(size_t(position), size_t(AudioBands - 2));
    const auto at = [&](const auto &values) { return std::lerp(values[band], values[band + 1], position - band); };
    // The beat lifts the whole middle, not only the narrow bars of the drum itself.
    const double height = std::min(1.0, std::max(std::pow(at(m.state.bands), 0.8) * (0.8 + 0.5 * m.kick * (1 - 0.7 * p.side())), 1.05 * m.kick * bump(p.x, 0.42)));
    if (p.strip) return m.colors.ramp(0.8 * height) * height;
    const double lit = unit((1.12 * height - p.rise()) / 0.17);
    const double peak = std::pow(at(m.state.peaks), 0.8);
    const double cap = peak > 0.1 ? unit(1.3 - std::abs(p.rise() - peak - 0.08) / 0.09) : 0;
    return cover(m.colors[4] * (0.85 * cap * (1 - lit)), m.colors.ramp(0.8 * p.rise()) * (lit * (0.55 + 0.45 * m.kick)));
}

// Bass bloom: every beat sends a ring in another colour out of the middle, with a glowing wake. The core is the bass itself.
Light rings(const Spot &p, const Moment &m) {
    const double radius = m.distance(p, 0, 0);
    Light sum;
    for (const auto &beat : m.state.beats) {
        const double age = m.age(beat), ahead = radius - 0.1 - 2.3 * std::max(0.0, age);
        if (age > 1.5) break;
        sum += m.colors[beat.count] * (1.15 * beat.power * fade(age - 0.1, 0.6) * (ahead > 0 ? bump(ahead, 0.1) : std::max(bump(ahead, 0.2), 0.45 * std::exp(ahead / 0.3))));
    }
    const double core = unit((0.1 + 0.16 * m.bass - radius) / 0.08 + 0.5) * (0.35 + 0.65 * std::max(m.kick, m.bass));
    return cover(m.colors[m.beats + 1] * core, sum);
}

// Spiral rainbow: two arms of a full rainbow around the middle. They leap a quarter turn on every beat.
Light spiral(const Spot &p, const Moment &m) {
    const double y = 0.62 * p.y, angle = std::atan2(y, p.x) / (2 * Pi), radius = std::hypot(p.x, y);
    const double turn = 0.4 * m.state.turn + 0.25 * (m.beats + dash(m.beatAge, 0.07));
    const double arm = 0.5 + 0.5 * std::cos(2 * Pi * (2 * angle + 1.5 * radius - 2 * turn));
    return m.colors.wheel(angle + 0.6 * radius - turn) * ((0.1 + 0.9 * std::pow(arm, 1.3)) * (0.5 + 0.6 * m.drive));
}

// Sound loom: the spectrum of the last moments falls from the rear to the front, as heat: dark is quiet, white is loud.
Light waterfall(const Spot &p, const Moment &m) {
    const double row = std::clamp((1 + p.y) * 3 + m.state.rowTicks, 0.0, double(m.state.rows.size()) - 1.001);
    const double position = std::pow(p.side(), 1.35) * (AudioBands - 1);
    const size_t r = size_t(row), band = std::min(size_t(position), size_t(AudioBands - 2));
    const auto at = [&](size_t i) { return std::lerp(m.state.rows[i][band], m.state.rows[i][band + 1], position - band); };
    const double heat = unit(std::pow(1.25 * std::lerp(at(r), at(r + 1), row - r), 1.4) * (1 + 0.45 * m.kick * (1 - p.side())));
    return m.colors.ramp(heat) * (std::pow(heat, 0.45) * (0.85 + 0.15 * m.kick));
}

// Stereo wings: a butterfly. Each channel moves its own wing, every beat flaps both open.
Light butterfly(const Spot &p, const Moment &m) {
    const bool right = p.x > 0;
    const double loudest = std::max({m.state.stereo[0], m.state.stereo[1], 1e-6}), share = m.state.stereo[right] / loudest;
    const double flap = share * std::max(m.kick, 0.45 * m.bass), open = 0.42 + 0.62 * flap;
    const double x = p.side() / open;
    const double upper = std::hypot((x - 0.52) / 0.5, (p.y + 0.35 + 0.35 * (x - 0.5)) / 0.68), lower = std::hypot((x - 0.36) / 0.33, (p.y - 0.62) / 0.5);
    const double rim = std::min(upper, lower), wing = p.strip ? unit((1 - x) / 0.2) : unit((1 - rim) / 0.22);
    const Light &inner = m.colors[right ? 2 : 0], &outer = m.colors[right ? 3 : 1];
    const double eye = p.strip ? 0 : bump(std::hypot((x - 0.62) / 0.16, (p.y + 0.4) / 0.4), 0.8);
    Light color = mix(mix(inner, outer, unit(1.2 * x - 0.1)), m.colors[4], 0.85 * eye) * (wing * (0.3 + 0.7 * flap));
    if (!p.strip && p.side() < 0.045) color = m.colors[4] * (0.35 + 0.65 * m.kick);
    return color;
}

// Cross echo: beats cross the keyboard in turns, one from the left, one from the right, each with two echoes behind it.
// Claps fall across them from the rear. Where they meet it burns white.
Light crossing(const Spot &p, const Moment &m) {
    // The voices glow at both ends, where the beats set off.
    double fromLeft = 0.5 * m.mid * unit(0.6 - (1 + p.x)), fromRight = 0.5 * m.mid * unit(0.6 - (1 - p.x));
    for (const auto &beat : m.state.beats) {
        const double age = m.age(beat);
        if (age > 1.3) break;
        const bool left = beat.count & 1;
        const double way = left ? p.x : -p.x;
        double light = 0;
        for (int echo = 0; echo < 3; ++echo) {
            const double since = age - 0.17 * echo, behind = -0.95 + 3.4 * since - way;
            if (since < 0) break;
            light = std::max(light, std::pow(0.6, echo) * fade(since, 0.8) * (behind < 0 ? bump(behind, 0.12) : std::exp(-behind / 0.26)));
        }
        double &side = left ? fromLeft : fromRight;
        side = std::max(side, 1.35 * beat.power * light);
    }
    Light sum = lighten(m.colors[0] * fromLeft, m.colors[1] * fromRight) + White * (0.5 * std::min(fromLeft, fromRight));
    for (const auto &clap : m.state.claps) {
        const double age = m.age(clap), behind = -1.2 + 7 * age - p.y;
        if (age > 0.7) break;
        sum += m.colors[2] * (0.75 * clap.power * fade(age, 0.3) * (behind < 0 ? bump(behind, 0.25) : std::exp(-behind / 0.45)));
    }
    return sum;
}

// Vinyl groove: a record under one lamp. Its shine runs round with a long tail and jumps on every beat, claps scratch it
// back, the label in the middle beats with the bass.
Light record(const Spot &p, const Moment &m) {
    const double y = 0.75 * p.y, radius = std::hypot(p.x, y), angle = std::atan2(y, p.x) / (2 * Pi);
    const double head = 0.45 * m.state.flow + 0.2 * (m.beats + dash(m.beatAge, 0.07)) - 0.16 * m.clap * (m.beats % 2 ? 1 : 0.6);
    const double behind = wrap(head - angle), shine = std::exp(-3.0 * behind);
    const double groove = 0.8 + 0.2 * std::cos(22 * radius);
    const Light disc = m.colors.ramp(0.75 * shine) * (groove * (0.22 + 0.78 * shine) * (0.5 + 0.6 * m.drive));
    const double label = unit((0.3 + 0.1 * m.kick - radius) / 0.08);
    return mix(disc, m.colors[4] * (0.35 + 0.8 * m.kick), p.strip ? 0 : label);
}

// Pendulum: a heavy ball swings on its rod through the night and strikes one side on every beat.
Light pendulum(const Spot &p, const Moment &m) {
    const auto swing = [&](double age) { return 0.84 * std::cos(Pi * (m.beats + std::min(1.6, std::max(-0.4, age) / m.gap))); };
    const double struck = m.beats % 2 ? -1 : 1;
    const Light wall = m.colors[1] * (m.kick * unit(1.25 - std::abs(p.x - 1.05 * struck) / 1.15));
    if (p.strip) return lighten(wall, m.colors[0] * bump(p.x - swing(m.beatAge), 0.3));
    Light color = wall;
    for (int ghost = 4; ghost >= 0; --ghost) {
        const double x = swing(m.beatAge - 0.045 * ghost), y = 0.7 - 0.95 * x * x, near = unit((0.19 - m.distance(p, x, y)) / 0.07);
        color = cover(mix(m.colors[3], m.colors[0], ghost ? 1 : 0.4) * (near * std::pow(0.6, ghost)), color);
        if (!ghost && p.y < y) color = lighten(color, m.colors[2] * (0.7 * bump(p.x - x * (p.y + 1.2) / (y + 1.2), 0.05)));
    }
    return color;
}

// Chord garden: every note grows a green stem with a flower in its own colour. The beat makes them bloom and lifts the soil.
Light garden(const Spot &p, const Moment &m) {
    const double x = (p.x + 1) / 2 * 12;
    const int note = std::clamp(int(x), 0, 11);
    const double power = std::min(1.0, m.state.notes[note] / std::max(m.state.noteReference, 0.08));
    const Light petal = note % 3 == 0 ? m.colors[2] : note % 3 == 1 ? m.colors[3] : m.colors[4];
    if (p.strip) return p.y > 0 ? m.colors[1] * (0.2 + 0.8 * m.kick) : petal * (0.8 * power * m.kick);
    const double height = 0.16 + power * 0.72;
    const double bloom = power > 0.12 ? unit((0.24 + 0.20 * m.kick - std::hypot((x - note - 0.5) * 0.2, p.rise() - height)) / 0.12) : 0;
    const double stem = unit((height - p.rise()) / 0.12) * unit(4 * power);
    const double soil = unit((0.10 + 0.5 * m.kick * (1 - 0.4 * p.side()) - p.rise()) / 0.12 + 0.4);
    const Light sky = m.colors.ground * (2.2 * m.kick * p.rise());
    return cover(petal * (bloom * (0.55 + 0.45 * m.kick)), lighten(lighten(sky, m.colors[0] * (0.42 * stem)), m.colors[1] * (soil * (0.3 + 0.7 * m.kick))));
}

// Rhythm weave: a cloth. On one beat the threads along the rows light up, on the next the ones across them.
Light cloth(const Spot &p, const Moment &m) {
    const int column = std::clamp(int((p.x + 1) / 2 * 15), 0, 14), row = std::clamp(int((p.y + 1) / 2 * 5.99), 0, 5);
    const bool across = (column + row) & 1;
    const auto &beat = (m.beats & 1) == unsigned(across) ? m.state.beats[0] : m.state.beats[1];
    const double along = across ? (1 + p.y) / 2 : row & 1 ? (1 - p.x) / 2 : (1 + p.x) / 2, since = m.age(beat) - 0.16 * along;
    const Light color = across ? mix(m.colors[3], m.colors[4], column / 14.0) : mix(m.colors[0], m.colors[2], row / 5.0);
    return color * (0.17 + 0.05 * m.mid + 0.8 * beat.power * (since < 0 ? 0 : fade(since, 0.24)));
}

// Beat wipe: the whole keyboard is one colour, and every beat sweeps the next one over it, each time another way.
Light wipe(const Spot &p, const Moment &m) {
    const double x = (p.x + 1) / 2, y = (p.y + 1) / 2;
    const std::array way{p.side(), x, y, 1 - p.side(), (x + y) / 2, 1 - x, 1 - y, (1 - x + y) / 2};
    const double front = 0.35 + 1.0 * std::min(1.0, m.beatAge / 0.2), at = way[m.beats % way.size()];
    const Light fresh = m.colors[2 * m.beats], old = m.colors[2 * (m.beats - 1)];
    const Light swept = mix(old * 0.4, fresh * (0.38 + 0.62 * std::max(m.kick, 0.6 * m.bass)), smooth((front - at) / 0.12 + 0.5));
    return cover(m.colors[2 * m.beats + 2] * (front < 1.3 ? bump(front - at, 0.09) : 0), swept);
}

// Sound wave: one line of neon on black. The bass swings it up to the full height; an afterglow trails behind.
Light neonLine(const Spot &p, const Moment &m) {
    const double swing = 0.12 + 0.86 * std::max(m.kick, 0.75 * m.drive);
    const auto line = [&](double late, double height) { return height * std::sin(2 * Pi * (0.95 * p.x - 0.55 * m.state.travel + late)); };
    const Light color = m.colors.wheel(0.3 * p.x + 0.12 * m.state.travel);
    if (p.strip) return color * std::pow(unit(-p.y * -line(0, swing)), 1.2);
    const double near = p.y - line(0, swing), after = p.y - line(0.09, 0.8 * swing);
    const double slope = std::sqrt(1 + std::pow(swing * std::cos(2 * Pi * (0.95 * p.x - 0.55 * m.state.travel)) * 1.4, 2));
    const double core = bump(near / slope, 0.19 + 0.13 * m.kick);
    return cover(mix(color, White, 0.4 * core * m.kick) * (core * (0.6 + 0.4 * m.drive)), m.colors.wheel(0.3 * p.x + 0.12 * m.state.travel + 0.25) * (0.35 * bump(after / slope, 0.2)));
}

// Disco floor: tiles in five colours. Every beat deals most of them anew.
Light disco(const Spot &p, const Moment &m) {
    const int column = std::clamp(int((p.x + 1) / 2 * 8), 0, 7), row = p.strip ? (p.y < 0 ? 3 : 4) : p.y < -0.34 ? 0 : p.y > 0.34 ? 2 : 1;
    const unsigned tile = unsigned(row * 8 + column);
    unsigned dealt = m.beats, back = 0;
    while (back < 5 && chance(tile, dealt) > 0.62) --dealt, ++back;
    const double pop = back ? 0 : m.power * fade(m.beatAge - 0.06, 0.2);
    const unsigned color = unsigned(5 * chance(tile + 77, dealt));
    const bool clapped = chance(tile + 311, m.state.claps[0].count) < 0.2;
    return m.colors[color] * (0.34 + 0.06 * m.mid + 0.6 * std::max(pop, clapped ? m.clap : 0));
}

// Thunderstorm: rain falls faster the more treble there is, and every beat is a lightning bolt that lights up the clouds.
Light storm(const Spot &p, const Moment &m) {
    const unsigned column = unsigned(std::clamp(int((p.x + 1) / 2 * 20), 0, 19));
    const double fall = 0.55 * m.state.rain + 7 * chance(column, 5), drop = wrap(fall) * 2.0 - 0.3 - (p.y + 1) / 2;
    const double wet = chance(column, unsigned(std::floor(fall)) + 9) < 0.35 + 0.65 * std::max(m.treble, m.mid) ? 1 : 0;
    Light color = drop < 0 || p.strip ? Light{} : mix(m.colors[1], m.colors[0], unit(drop / 0.45)) * (wet * std::exp(-drop / 0.34) * 0.9);
    const double age = m.beatAge, home = 1.5 * chance(m.beats, 21) - 0.75;
    const double cloud = m.power * fade(age, 0.16) * (0.35 + 0.65 * bump(p.x - home, 0.75));
    color = lighten(color, m.colors[2] * (0.85 * cloud * (p.strip && p.y > 0 ? 0.5 : 1)));
    if (!p.strip) {
        const int row = std::clamp(int((p.y + 1) / 2 * 5.99), 0, 5);
        double x = home;
        for (int step = 0; step < row; ++step) x += 0.26 * (chance(m.beats * 8 + unsigned(step), 33) - 0.5);
        const double bolt = age < 0.09 ? 1 : 0.8 * fade(age - 0.09, 0.07);
        color = cover(m.colors[3] * (1.3 * m.power * bolt * unit((0.10 - std::abs(p.x - x)) / 0.04)), color);
    }
    return color;
}

// Volcano: flames lick up from the front, as high as the bass. Every beat is an eruption in the middle.
Light volcano(const Spot &p, const Moment &m) {
    const double lick = noise(4.5 * p.x + 40, 1.3 * p.y + 2.6 * m.state.flow), small = noise(10 * p.x + 90, 2.2 * p.y + 5 * m.state.flow);
    const double cone = bump(p.x, 0.62), height = 0.16 + 0.4 * m.drive * (0.4 + 0.6 * cone) + 0.75 * m.kick * cone;
    double heat = unit((height * (0.45 + 0.85 * lick) + 0.12 * small + 0.06 - p.rise()) / 0.55);
    for (const auto &beat : m.state.beats) {
        const double age = m.age(beat);
        if (age > 0.9) break;
        for (unsigned stone = 0; stone < 6; ++stone) {
            const double x = 2.2 * (chance(beat.count, stone) - 0.5) * age, rise = 0.2 + (2.6 + 1.2 * chance(stone, beat.count)) * age - 4.2 * age * age;
            heat = std::max(heat, beat.power * fade(age, 0.5) * unit((0.12 - std::hypot(p.x - x, (p.rise() - rise) * 2 / m.aspect)) / 0.06));
        }
    }
    return m.colors.ramp(heat) * std::pow(heat, 0.55);
}

// Northern lights: three slow curtains hang over the keyboard. The bass makes them flare up, the mids move their folds.
Light aurora(const Spot &p, const Moment &m) {
    Light sum;
    const double t = 0.35 * m.state.flow + 0.5 * m.state.turn, flare = 0.4 + 0.6 * m.drive;
    for (int curtain = 0; curtain < 3; ++curtain) {
        const double hem = 0.75 - 0.55 * curtain + 0.45 * std::sin(2.1 * p.x + (curtain % 2 ? -1 : 1) * t + 2.1 * curtain) + 0.2 * std::sin(5.3 * p.x - 1.7 * t + curtain);
        const double above = hem - p.y, folds = 0.45 + 0.55 * noise(5 * p.x + 3 * curtain + 1.4 * t + 50, 20 + curtain);
        const double veil = above < 0 ? bump(above, 0.16) : std::exp(-above / (0.35 + 0.75 * flare));
        sum += m.colors.ramp(0.28 * curtain + 0.42 * unit(above)) * (veil * folds * flare * 0.95);
    }
    return sum;
}

// Lava lamp: warm blobs rise and sink in a deep liquid. They melt together, and every beat swells them.
Light lava(const Spot &p, const Moment &m) {
    double field = 0, warm = 0;
    for (unsigned blob = 0; blob < 6; ++blob) {
        const double t = m.state.flow * (0.5 + 0.35 * chance(blob, 1)) + 0.5 * m.state.turn + 9 * chance(blob, 2);
        const double x = -0.9 + 0.36 * blob + 0.16 * std::sin(0.7 * t + blob), y = 1.05 * std::sin(t);
        const double size = (0.09 + 0.06 * chance(blob, 3)) * (1 + 0.6 * m.kick + 0.35 * m.bass), d = m.distance(p, x, y);
        const double pull = size * size / (d * d + 1e-3);
        field += pull;
        warm += pull * chance(blob, 4);
    }
    const double inside = smooth((field - 0.75) / 0.5);
    const Light liquid = mix(m.colors.ground, m.colors[4], (p.x + 1) / 2) * (0.5 + 0.35 * m.bass);
    return mix(liquid, mix(m.colors[0], m.colors[2], warm / std::max(field, 1e-6)) * (0.62 + 0.38 * m.kick) + m.colors[1] * (0.45 * unit(field - 1.6)), inside);
}

// Kaleidoscope: one pattern of coloured glass, mirrored four times. Every beat turns the tube into another one.
Light kaleidoscope(const Spot &p, const Moment &m) {
    const double x = p.side(), y = p.strip ? 0.6 : 0.6 * std::abs(p.y);
    const auto glass = [&](unsigned beat) {
        const double tilt = 0.5 + 1.1 * chance(beat, 1), drift = 0.35 * m.state.turn;
        const double u = x * std::cos(tilt) + y * std::sin(tilt), v = y * std::cos(tilt) - x * std::sin(tilt);
        return int(std::floor(2.6 * u + 3 * chance(beat, 2) + drift)) + 2 * int(std::floor(2.3 * v + 3 * chance(beat, 3) + 20)) + int(beat);
    };
    const bool turned = m.beatAge > 0.12 * x;
    return m.colors[unsigned(glass(turned ? m.beats : m.beats - 1))] * (0.32 + 0.68 * std::max(m.kick, 0.45 * m.drive));
}

// Laser show: five beams from the rear. Every beat snaps them into another formation, treble makes them blaze.
Light lasers(const Spot &p, const Moment &m) {
    struct Beam { double from, slope; };
    const auto formation = [](unsigned number, int beam) -> Beam {
        const double u = (beam - 2) / 2.0;
        switch (number % 6) {
        case 0: return {0, 1.05 * u};                              // a fan
        case 1: return {0.75 * u - 0.15, 0.4};                     // parallel, leaning right
        case 2: return {0.95 * u, -1.75 * u};                      // crossed
        case 3: return {0.95 * u, -0.95 * u};                      // a funnel
        case 4: return {0.75 * u + 0.15, -0.4};                    // parallel, leaning left
        default: return {0.9 * u, beam % 2 ? -0.45 : 0.45};        // zigzag
        }
    };
    Light sum;
    const double blaze = std::max(m.kick, 0.6 * m.treble), turn = dash(m.beatAge, 0.035);
    for (int beam = 0; beam < 5; ++beam) {
        const Beam a = formation(m.beats - 1, beam), b = formation(m.beats, beam);
        const double from = std::lerp(a.from, b.from, turn), slope = std::lerp(a.slope, b.slope, turn) + 0.12 * std::sin(1.9 * m.state.flow + 1.3 * beam);
        const double off = std::abs(p.x - from - slope * (p.y + 1) / 2);
        const double ray = p.strip ? bump(off, 0.22) : unit((0.075 + 0.04 * m.kick - off) / 0.035);
        sum = lighten(sum, m.colors[unsigned(beam)] * (ray * (0.5 + 0.5 * blaze) + 0.22 * m.kick * bump(off, 0.22)));
    }
    return sum;
}

// Fireworks: every beat bursts somewhere in the night sky, claps are small ones. The sparks hang, sink and go out.
Light fireworks(const Spot &p, const Moment &m) {
    Light sky;
    const auto burst = [&](const SoundEar::Hit &hit, double size, unsigned seed) {
        const double age = std::max(0.0, m.age(hit));
        const double x = 1.6 * chance(hit.count, seed) - 0.8, y = 1.1 * chance(hit.count, seed + 1) - 0.65 + 1.1 * age * age;
        const double radius = size * (0.25 + 0.75 * dash(age, 0.12)), d = m.distance(p, x, y), angle = std::atan2((p.y - y) / m.aspect, p.x - x);
        const double spokes = std::pow(0.5 + 0.5 * std::cos(7 * angle + 6.3 * chance(hit.count, seed + 2)), 1.5);
        const double shell = bump(d - radius, 0.09) * (0.45 + 0.55 * spokes) + unit(1 - d / radius) * 0.65 * spokes;
        const Light color = m.colors[hit.count + seed];
        sky += color * (1.3 * hit.power * fade(age - 0.12, 0.42) * shell) + mix(color, White, 0.6) * (hit.power * (age < 0.09 ? bump(d, 0.2) : 0));
        if (p.strip) sky += color * (0.5 * hit.power * fade(age, 0.2) * bump(p.x - x, 0.5));
    };
    for (const auto &beat : m.state.beats) if (m.age(beat) < 1.5) burst(beat, 0.6, 0);
    for (const auto &clap : m.state.claps) if (m.age(clap) < 0.8) burst(clap, 0.26, 50);
    return sky;
}

// Heartbeat: a heart in the middle that beats twice, and the line of a heart monitor running out of it to both sides.
Light heart(const Spot &p, const Moment &m) {
    const double age = m.beatAge, second = std::min(0.24, 0.45 * m.gap);
    const double thump = std::max(m.kick, age > second ? 0.65 * m.power * fade(age - second, 0.12) : 0);
    const double size = 0.82 + 0.3 * thump, x = p.side() / size, y = p.y / size;
    Light glow = m.colors[1] * (0.65 * thump * unit(1.15 - p.side()) + 0.08);
    if (p.strip) return mix(m.colors[1], m.colors[0], thump) * (0.15 + 0.85 * thump * unit(1.4 - p.side()));
    // Two round lobes behind, a point in front.
    const double edge = y < -0.5 ? 0.13 - std::abs(x - 0.18) : y < -0.1 ? 0.33 - x : 0.33 * (1.05 - y) / 1.15 - x;
    const double inside = unit(edge / 0.05 + 0.5);
    if (p.side() > 0.5) {
        const double behind = 0.42 + 1.5 * age - p.side();
        const double trace = -0.95 * bump(behind - 0.05, 0.045) + 0.7 * bump(behind - 0.14, 0.05);
        glow = cover(m.colors[2] * (unit((0.30 - std::abs(p.y - 0.05 - trace)) / 0.12) * (0.35 + 0.65 * (behind > -0.02 ? fade(behind, 0.35) : 0))), glow);
    }
    return cover(mix(m.colors[0], m.colors[3], 0.6 * thump * unit(4 * edge)) * (inside * (0.5 + 0.55 * thump)), glow);
}

// Drum kit: every drum has its place. The bass drum fills the middle, snares stand beside it, cymbals hang in the corners.
Light kit(const Spot &p, const Moment &m) {
    const double x = p.side();
    const auto pad = [&](const SoundEar::Hit &hit, const Light &color, double light, double distance, double reach) {
        const double age = std::max(0.0, m.age(hit)), wave = hit.power * fade(age, 0.16) * bump(distance - 1 - 7 * age, 0.55) * unit(reach - distance);
        return color * std::max((0.16 + 0.95 * light) * unit((1.05 - distance) / 0.14), 0.8 * wave);
    };
    const double low = p.strip ? x / 0.4 : std::hypot(x / 0.36, (p.y - 0.15) / 1.25);
    const double side = p.strip ? std::abs(x - 0.7) / 0.2 : std::hypot((x - 0.6) / 0.19, (p.y - 0.35) / 0.85);
    const double high = p.strip ? 9 : std::hypot((x - 0.86) / 0.17, (p.y + 0.6) / 0.5);
    Light color = pad(m.state.beats[0], m.colors[0], m.kick, low, 2.6);
    color = lighten(color, pad(m.state.claps[0], m.colors[1], m.clap, side, 1.05));
    color = lighten(color, pad(m.state.hats[0], m.colors[2], 0.8 * m.hat, high, 1.05));
    // The voices sing over the drums, along the rear row.
    return lighten(color, m.colors[3] * (0.75 * m.mid * unit((0.62 * m.mid - x) / 0.15) * unit((-0.55 - p.y) / 0.25)));
}

// Ocean: the music is the tide. Every beat drops into the water and its wave runs to both shores under an evening sky.
Light ocean(const Spot &p, const Moment &m) {
    double level = 0.24 + 0.26 * m.drive + 0.07 * std::sin(4.2 * p.x + 1.7 * m.state.flow) + 0.06 * std::sin(7.7 * p.x - 2.3 * m.state.flow);
    for (const auto &beat : m.state.beats) {
        const double age = m.age(beat);
        if (age > 1.2) break;
        level += beat.power * fade(age, 0.45) * (0.62 * bump(p.side() - 1.9 * age, 0.24) - 0.12 * bump(p.side() - 1.9 * age + 0.4, 0.22));
    }
    const double depth = level - (p.strip ? (p.y > 0 ? 0 : 0.75) : p.rise());
    const Light sky = mix(m.colors[4], m.colors.ground, unit(1.3 * p.rise())) * (0.28 + 0.35 * m.kick);
    const Light water = mix(m.colors[2], m.colors[0], unit(depth / 0.55)) * (0.42 + 0.58 * std::max(m.kick, unit(1 - depth) * 0.7 * m.drive));
    return cover(m.colors[3] * (0.95 * bump(depth, 0.075) * (0.45 + 0.55 * m.drive)), depth > 0 ? water : sky);
}

// Zigzag: broad arrows in five colours march sideways as fast as the music and turn round on every beat.
Light zigzag(const Spot &p, const Moment &m) {
    const double phase = 1.7 * p.x + 0.55 * std::abs(p.strip ? 1 : p.y) - m.state.shuttle, stripe = std::floor(phase * 1.6), within = wrap(phase * 1.6);
    return m.colors[unsigned(int(stripe) + 5000)] * ((within > 0.7 ? 0.08 : 1.0) * (0.34 + 0.66 * m.drive));
}

// Snake: two rainbow snakes crawl along the rows, there and back. The bass feeds them, every beat makes them lunge.
Light snakes(const Spot &p, const Moment &m) {
    const double length = 0.9 + 1.7 * m.drive;
    if (p.strip) return m.colors.wheel(0.5 * p.x - 0.4 * m.state.crawl) * (0.15 + 0.75 * m.kick);
    const int row = std::clamp(int((p.y + 1) / 2 * 5.99), 0, 5);
    const double along = row + (row & 1 ? (1 - p.x) / 2 : (1 + p.x) / 2);
    const double behind = 3 * wrap((m.state.crawl - along) / 3);
    if (behind > length) return {};
    const Light scales = m.colors.wheel(0.45 * behind - 0.3 * m.state.crawl);
    return mix(scales, White, behind < 0.11 ? 0.85 : 0) * ((0.55 + 0.45 * m.kick) * std::pow(1 - behind / length, 0.45));
}

// Light tunnel: frames of light rush past from the middle outwards. The bass is the speed.
Light tunnel(const Spot &p, const Moment &m) {
    const double wall = std::max(p.side(), p.strip ? 0.85 : 0.78 * std::abs(p.y)), depth = 2.9 * std::log(wall + 0.15) - 2.1 * m.state.travel;
    const double frame = std::floor(depth), within = wrap(depth);
    const double light = within > 0.72 ? 0.05 : 0.45 + 0.55 * within / 0.72;
    return m.colors[unsigned(int(frame) + 100000)] * (light * (0.22 + 0.33 * wall + 0.55 * m.kick));
}

// DNA helix: two strands wind around each other along the keyboard, joined by coloured rungs that light up on the beat.
Light helix(const Spot &p, const Moment &m) {
    const double twist = 2 * Pi * (0.85 * p.x) + 2.2 * m.state.travel, one = 0.86 * std::sin(twist), other = -one, front = std::cos(twist);
    const auto strand = [&](double y, double near) { return unit((0.27 - std::abs(p.y - y) / std::sqrt(1 + 4 * near * near)) / 0.12) * (0.62 + 0.38 * near); };
    if (p.strip) return mix(m.colors[0], m.colors[1], 0.5 + 0.5 * std::sin(twist)) * (0.2 + 0.8 * m.kick);
    const int step = int(std::floor((p.x + 1) / 2 * 17.99));
    const bool rung = step % 2 == 0 && std::abs(p.y) < std::abs(one) - 0.1;
    const double beat = 0.55 + 0.45 * std::max(m.kick, 0.6 * m.bass);
    const Light a = m.colors[0] * (strand(one, front) * beat), b = m.colors[1] * (strand(other, -front) * beat);
    return cover(front > 0 ? cover(a, b) : cover(b, a), rung ? m.colors[2 + unsigned(step / 2) % 3] * (0.22 + 0.78 * m.kick) : Light{});
}

// Glitch: a test card. The beat tears its rows apart and swaps blocks, claps drop out whole rows.
Light glitch(const Spot &p, const Moment &m) {
    const int row = p.strip ? (p.y < 0 ? 0 : 5) : std::clamp(int((p.y + 1) / 2 * 5.99), 0, 5);
    const double tear = m.power * fade(m.beatAge - 0.08, 0.13), jitter = 0.05 * m.mid * std::floor(3 * chance(unsigned(row), unsigned(12 * m.state.flow)));
    const double x = p.x + 1.3 * tear * (chance(unsigned(row), m.beats) - 0.5) + jitter;
    const unsigned bar = unsigned(std::clamp(int((x + 3) / 2 * 7), 0, 40));
    const int block = int((p.x + 1) * 5);
    const double luck = chance(unsigned(row * 16 + block), m.beats + 7);
    Light color = bar % 7 == 0 ? White : bar % 7 == 6 ? m.colors[4] * 0.35 : m.colors[bar % 7 - 1];
    if (luck < 0.22 && tear > 0.2) color = luck < 0.07 ? White : m.colors[unsigned(luck * 1000)];
    if (chance(unsigned(row), m.state.claps[0].count + 90) < 0.35 && m.clap > 0.35) color = m.colors.ground;
    return color * (0.36 + 0.64 * std::max(m.kick, 0.4 * m.bass));
}

Light picture(LiveMode mode, const Spot &p, const Moment &m) {
    switch (mode) {
    case LiveMode::BassBloom: return rings(p, m);
    case LiveMode::SpiralRainbow: return spiral(p, m);
    case LiveMode::SoundLoom: return waterfall(p, m);
    case LiveMode::StereoWings: return butterfly(p, m);
    case LiveMode::CrossEcho: return crossing(p, m);
    case LiveMode::VinylGroove: return record(p, m);
    case LiveMode::Pendulum: return pendulum(p, m);
    case LiveMode::ChordGarden: return garden(p, m);
    case LiveMode::RhythmWeave: return cloth(p, m);
    case LiveMode::BeatWipe: return wipe(p, m);
    case LiveMode::SoundWave: return neonLine(p, m);
    case LiveMode::DiscoFloor: return disco(p, m);
    case LiveMode::Thunderstorm: return storm(p, m);
    case LiveMode::Volcano: return volcano(p, m);
    case LiveMode::NorthernLights: return aurora(p, m);
    case LiveMode::LavaLamp: return lava(p, m);
    case LiveMode::Kaleidoscope: return kaleidoscope(p, m);
    case LiveMode::LaserShow: return lasers(p, m);
    case LiveMode::Fireworks: return fireworks(p, m);
    case LiveMode::Heartbeat: return heart(p, m);
    case LiveMode::DrumKit: return kit(p, m);
    case LiveMode::Ocean: return ocean(p, m);
    case LiveMode::Zigzag: return zigzag(p, m);
    case LiveMode::Snake: return snakes(p, m);
    case LiveMode::LightTunnel: return tunnel(p, m);
    case LiveMode::DnaHelix: return helix(p, m);
    case LiveMode::Glitch: return glitch(p, m);
    default: return spectrum(p, m);
    }
}

// The bass is back: one wave sets out from the middle of the front edge, runs round both sides and meets at the rear.
Light surge(const Spot &p, const Moment &m) {
    const double front = 0.95 * m.age(m.state.drop);
    if (front > 1.6) return {};
    const double around = std::atan2(p.side(), p.y) / Pi, behind = front - around;
    const double light = (behind < 0 ? bump(behind, 0.07) : std::exp(-behind / 0.13)) * (0.25 + 0.75 * unit(std::max(p.side(), std::abs(p.y))));
    return mix(m.colors[4], White, 0.6 * bump(behind, 0.08)) * (1.3 * light * unit((1.6 - front) / 0.3));
}

// Writes a light as the LEDs need it. An LED at half its drive looks far brighter than half, so the curve bends down:
// dark stays dark, colours stay pure and a beat stands out.
char *writeLight(char *to, Light light) {
    static const auto curve = [] {
        std::array<char, 1025 * 2> table{};
        constexpr char digits[] = "0123456789abcdef";
        for (int i = 0; i <= 1024; ++i) {
            const int value = int(std::lround(255 * std::pow(i / 1024.0, 1.5)));
            table[2 * i] = digits[value >> 4];
            table[2 * i + 1] = digits[value & 15];
        }
        return table;
    }();
    if (const double peak = light.peak(); peak > 1) light = mix(light * (1 / peak), White, std::min(0.7, 0.6 * (peak - 1)));
    for (const double channel : {light.r, light.g, light.b}) {
        const int i = 2 * int(1024 * unit(channel) + 0.5);
        *to++ = curve[i];
        *to++ = curve[i + 1];
    }
    return to;
}

// Finds the moment the bass returns after at least four beats without it, in music that had it before.
void returned(AudioLevels &state, double seconds, double beat) {
    const SoundEar &ear = state.ear;
    state.unlocked = ear.locked() ? 0 : state.unlocked + seconds;
    if (ear.quiet() > 2) state.kicks = 0, state.bassAway = 0;
    if (const double at = ear.kickAt(); at != state.kickAt) {
        state.kickAt = at;
        if (++state.kicks > 8 && state.bassAway > 3.9 * beat && state.unlocked < 8) state.drop = {ear.now(), 1, state.drop.count + 1};
    }
    state.bassAway = ear.level[SoundEar::Bass] > 0.3 ? 0 : state.bassAway + seconds;
}

}  // namespace

void hearSound(AudioLevels &state, const QByteArray &pcm, bool changeColors) {
    const int samples = int(pcm.size() / AudioSampleBytes);
    const int fresh = state.fresh < 0 ? samples : std::min(state.fresh, samples);
    const double seconds = std::clamp(state.seconds, 0.0, 0.5), ticks = seconds / EffectTick;
    SoundEar &ear = state.ear;
    ear.hear(QByteArrayView(pcm).last(fresh * AudioSampleBytes), seconds);
    for (size_t band = 0; band < state.loud.size(); ++band)
        state.loud[band] = std::max(ear.level[band], state.loud[band] * std::pow(0.72, ticks));
    const auto keep = [](auto &list, const SoundEar::Hit &hit) {
        if (hit.count != list[0].count) std::move_backward(list.begin(), list.end() - 1, list.end());
        list[0] = hit;
    };
    keep(state.claps, ear.snare);
    keep(state.hats, ear.hat);
    // Music without a drum still moves: soft beats, as strong as the voices, until a real one comes.
    constexpr double softGap = 1.3;
    const double voices = std::max(state.loud[SoundEar::Mid], state.loud[SoundEar::Bass]);
    const bool heard = ear.beat.count != state.beatsHeard, soft = !heard && voices > 0.2 && ear.quiet() < 0.1 && ear.age(state.beats[0]) > softGap;
    const bool beat = heard || soft;
    if (heard) keep(state.beats, {ear.beat.at, ear.beat.power, state.beats[0].count + 1});
    else if (soft) keep(state.beats, {ear.now(), 0.55 * voices, state.beats[0].count + 1});
    else if (state.beats[0].at == ear.beat.at) state.beats[0].power = ear.beat.power;  // it is still on its way up
    if (beat) state.gap = soft ? softGap : ear.gap();
    state.beatsHeard = ear.beat.count;
    const double kick = ear.pulse(state.beats[0], 0.07, 0.12);
    const double drive = std::max({kick, 0.7 * state.loud[SoundEar::Bass], 0.55 * state.loud[SoundEar::Mid]});
    // The pictures move with the music: twice the tempo, twice as fast. Above 150 beats a minute moving light would come
    // near the limit of three flashes a second and cost beats.
    const bool locked = ear.locked();
    const double tempo = ear.tempo();
    state.pace += ((locked ? std::clamp(tempo / 120, 0.65, 1.25) : 1) - state.pace) * (1 - std::exp(-seconds / 1.5));
    const double moved = seconds * state.pace;
    state.flow += moved;
    // Just before a known beat the light gathers, and it opens on the beat.
    const double before = std::clamp(0.3 * state.gap, 0.08, 0.2);
    const double gather = locked ? smooth(1 - ear.next() / before) * (1 - unit(kick)) : 0;
    state.breath = beat ? 0 : state.breath + (gather - state.breath) * (1 - std::exp(-seconds / 0.03));
    returned(state, seconds, locked ? 60 / tempo : 60 / 120.0);
    state.turn += moved * (0.08 + 0.6 * state.loud[SoundEar::Mid] + 0.6 * state.loud[SoundEar::Bass]);
    state.travel += moved * (0.12 + 1.5 * drive);
    state.crawl += moved * (0.25 + 2.4 * drive) + (beat ? 0.18 : 0);
    state.rain += moved * (0.8 + 2.6 * std::max(state.loud[SoundEar::Treble], 0.7 * state.loud[SoundEar::Mid]));
    if (beat) state.heading = -state.heading;
    state.shuttle += state.heading * moved * (0.15 + 2.2 * drive);

    // "Rotate colors": a new set after eight bars of four beats, on a beat. Without a tempo that is 14 seconds.
    state.colorAge += seconds * (locked ? tempo / 60 : 32 / 14.0);
    state.colorBlend = std::min(1.0, state.colorBlend + seconds / 0.6);
    if (!changeColors && state.colorSet % 3) state.colorSetBefore = std::exchange(state.colorSet, 0), state.colorBlend = 0;
    if (changeColors && state.colorAge > 31.5 && beat) state.colorSetBefore = state.colorSet++, state.colorBlend = 0, state.colorAge = 0;

    // Without sound the picture gives way to a calm one that keeps the keys readable.
    state.idle = ear.quiet() < (state.paused ? 0.1 : 0.6) ? 0 : std::min(1.0, state.idle + seconds / 1.5);
}

QByteArray drawSound(const LampLayout &layout, LiveMode mode, const AudioLevels &state) {
    const bool zoned = layout.lamps.size() == 4;
    const Moment moment = momentOf(state, mode, std::max(1.0, layout.placeAspect()));
    const Palette &colors = moment.colors;
    const bool surging = moment.age(state.drop) < 1.7;
    const double music = 1 - smooth(state.idle);
    // Before a beat the picture draws together and dims a little. Fast beats are near the limit of three flashes a second:
    // there it only draws together.
    const double dim = 0.15 * state.breath * unit((state.gap - 0.36) / 0.08);
    const auto shown = [&](Spot p) {
        const double wide = 1 + 0.09 * state.breath;
        p.x = std::clamp(wide * p.x, -1.0, 1.0), p.y = std::clamp(wide * p.y, -1.0, 1.0);
        const Light light = picture(mode, p, moment) * (1 - dim);
        return surging ? cover(surge(p, moment), light) : light;
    };
    // The keys an effect leaves dark keep a trace of its ground colour, or in silence a dim wash of all its colours.
    const auto finish = [&](const Light &light, double x) {
        Light calm = colors.wheel(0.22 * (x + 1));
        calm = calm * (0.36 / std::max(calm.peak(), 0.05));
        const double level = std::max(colors.ground.peak(), 1e-3);
        return cover(light * music, mix(colors.ground * (std::max(0.17, level) / level), calm, 1 - music));
    };
    QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
    char *to = out.data();
    // A strip is drawn in four blocks and the logo in one: a block goes to the keyboard in one report, so the strips
    // move with the keys instead of three frames behind them.
    const auto block = [&](double left, double width, double y, int id) {
        Light sum;
        for (const double part : {1 / 6.0, 0.5, 5 / 6.0}) sum += shown({2 * (left + width * part) - 1, y, id, true});
        return finish(sum * (1 / 3.0), 2 * left + width - 1);
    };
    std::array<std::array<std::optional<Light>, 4>, 2> strips;
    std::optional<Light> logo;
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        const QPointF point = layout.place(lamp);
        const double x = 2 * point.x() - 1;
        if (zoned) {
            // The equalizer gives each zone its part of the spectrum, the bass on the left.
            if (mode == LiveMode::Audio) {
                const int zone = std::clamp(int(std::lround(3 * point.x())), 0, 3);
                to = writeLight(to, finish(colors[unsigned(zone)] * (std::pow(state.bands[zone], 0.6) * (0.65 + 0.55 * moment.kick)), x));
                continue;
            }
            // Four zones: each shows the mean of its quarter, so that small shapes still count.
            Light sum;
            for (const double dx : {-0.2, -0.07, 0.07, 0.2})
                for (const double y : {-0.8, -0.25, 0.3, 0.85}) sum += shown({0.75 * x + dx, y, lamp, false});
            const double peak = std::max(sum.peak() / 16, 1e-6);
            to = writeLight(to, finish(sum * (std::pow(peak, 0.75) / peak / 16), x));
            continue;
        }
        if (!layout.roles.isEmpty() && !layout.keys[lamp]) {
            const LampRole role = layout.role(lamp);
            auto &light = role == LampRole::Key ? logo : strips[role == LampRole::Front][std::min(3, int(4 * point.x()))];
            if (!light) {
                const int part = std::min(3, int(4 * point.x()));
                light = role == LampRole::Key ? block(0.4, 0.2, 1, 9) : block(part / 4.0, 0.25, role == LampRole::Front ? 1 : -1, part);
            }
            to = writeLight(to, *light);
            continue;
        }
        to = writeLight(to, finish(shown({x, 2 * point.y() - 1, lamp, false}), x));
    }
    *to = '\n';
    return out;
}

} // namespace lighting
