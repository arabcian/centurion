#include "lightingframes.h"

#include <QJsonArray>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <utility>
#include <numeric>

namespace lighting {

// Fills in the roles and the field of a layout with light strips and at least two rows of keys.
static void assignRoles(LampLayout &layout) {
    const auto rear = rearStripLamps(layout), front = frontStripLamps(layout);
    if (rear.isEmpty() && front.isEmpty()) return;
    double top = 1, bottom = 0;
    for (int i = 0; i < layout.lamps.size(); ++i)
        if (layout.keys[i]) top = std::min(top, layout.lamps[i].y()), bottom = std::max(bottom, layout.lamps[i].y());
    if (bottom <= top) return;
    layout.roles.fill(LampRole::Key, layout.lamps.size());
    for (int lamp : rear) layout.roles[lamp] = LampRole::Rear;
    for (int lamp : front) layout.roles[lamp] = LampRole::Front;
    for (const auto &p : std::as_const(layout.lamps))
        layout.field.append({p.x(), std::clamp((p.y() - top) / (bottom - top), 0.0, 1.0)});
    layout.fieldAspect = layout.aspect / (bottom - top);
}

LampLayout streamLayout(const QJsonObject &status) {
    const int lamps = status.value("lamps").toInt();
    const auto map = status.value("layout").toArray();
    if (lamps <= 0 || lamps > MaxLamps || map.size() != lamps) return {};
    QVector<QPointF> points(lamps, QPointF(-1, -1));
    QVector<int> keys;
    QPointF low(4294967295.0, 4294967295.0), high;
    for (const auto &entry : map) {
        const auto row = entry.toArray();
        // [id, x, y] or, from helpers that report it, [id, x, y, key usage]; all rows alike.
        if ((row.size() != 3 && row.size() != 4) || row.size() != map.first().toArray().size()) return {};
        const int id = row.at(0).toInt(-1);
        const double x = row.at(1).toDouble(-1), y = row.at(2).toDouble(-1);
        if (id < 0 || id >= lamps || points[id].x() >= 0 ||
            !(x >= 0 && x <= 4294967295.0 && y >= 0 && y <= 4294967295.0)) return {};
        if (row.size() == 4) {
            const int key = row.at(3).toInt(-1);
            if (key < 0 || key > 255) return {};
            keys.resize(lamps);
            keys[id] = key;
        }
        points[id] = QPointF(x, y);
        low = QPointF(std::min(x, low.x()), std::min(y, low.y()));
        high = QPointF(std::max(x, high.x()), std::max(y, high.y()));
    }
    for (auto &p : points) {
        p = QPointF(high.x() == low.x() ? 0.5 : (p.x() - low.x()) / (high.x() - low.x()),
                    high.y() == low.y() ? 0.5 : (p.y() - low.y()) / (high.y() - low.y()));
    }
    const double intervalUs = status.value("min_update_us").toDouble();
    if (!(intervalUs >= 0 && intervalUs <= 4294967295.0)) return {};
    const double width = high.x() - low.x(), height = high.y() - low.y();
    LampLayout layout{std::move(points), std::max(25, int(std::ceil(intervalUs / 1000.0))),
                      width > 0 && height > 0 ? width / height : 1.0, std::move(keys)};
    assignRoles(layout);
    return layout;
}

// Writes the six hex digits of `color` at `to` and returns the position after them.
static char *writeRgb(char *to, QRgb color) {
    // Lift low LED drive levels while preserving hue ratios and true black.
    static const auto gain = [] {
        std::array<double, 256> table{};
        for (int i = 1; i < 256; ++i) {
            const double v = i / 255.0;
            table[i] = (0.8 * std::sqrt(v) + 0.2 * v) / v;
        }
        return table;
    }();
    const double scale = gain[std::max({qRed(color), qGreen(color), qBlue(color)})];
    constexpr char hex[] = "0123456789abcdef";
    for (int channel : {qRed(color), qGreen(color), qBlue(color)}) {
        // Rounds like std::lround for every channel and scale this can see (checked for all 256 x 256 pairs,
        // with and without fused multiply-add), without the library call.
        channel = std::min(255, int(channel * scale + 0.5));
        *to++ = hex[channel >> 4];
        *to++ = hex[channel & 15];
    }
    return to;
}

// The hue wraps around the colour wheel; saturation and value are clamped.
static QRgb hsv(double hue, double saturation, double value) {
    if (value <= 0) return qRgb(0, 0, 0);  // what QColor gives for any hue and saturation, without the conversion
    return QColor::fromHsvF(float(hue - std::floor(hue)), float(std::clamp(saturation, 0.0, 1.0)),
                            float(std::clamp(value, 0.0, 1.0))).rgb();
}

// Rotate the finished effect so its contours, accents and LED drive level survive.
static QRgb paletteColor(QRgb color, const QPointF &point, std::optional<double> turns) {
    if (!turns) return color;
    float hue, saturation, value;
    QColor(color).getHsvF(&hue, &saturation, &value);
    // Spread a uniform scene across the keyboard. Neutral inputs also get a visible tint.
    const double offset = 0.42 * point.x() + 0.12 * point.y();
    return hsv(*turns + std::max(0.0f, hue) + offset, 0.62 + 0.38 * saturation, value);
}

// Additive light mixing, saturating at white.
static QRgb add(QRgb a, QRgb b) {
    return qRgb(std::min(255, qRed(a) + qRed(b)), std::min(255, qGreen(a) + qGreen(b)),
                std::min(255, qBlue(a) + qBlue(b)));
}

// A factor of `perTick` per tick, applied over `ticks` ticks.
static double decay(double perTick, double ticks) { return std::pow(perTick, ticks); }
// The share of the way to a target covered in `ticks` ticks when `perTick` of it is covered each tick.
static double approach(double perTick, double ticks) { return 1.0 - std::pow(1.0 - perTick, ticks); }

// Layers `top` over `bottom`: the bottom layer shows where the top is dark and fades out as the
// top brightens (gone once it reaches `fadeAt`), so a bright key keeps its own pure colour instead
// of mixing towards white.
static QRgb over(QRgb top, QRgb bottom, double fadeAt = 1.0) {
    const double lit = std::max({qRed(top), qGreen(top), qBlue(top)}) / 255.0;
    const double weight = std::pow(1.0 - std::min(1.0, lit / fadeAt), 2);
    return add(top, qRgb(int(qRed(bottom) * weight), int(qGreen(bottom) * weight), int(qBlue(bottom) * weight)));
}

// The effect's colour over the dim backdrop, which is gone wherever a key is lit above 30%.
static QRgb overAmbient(QRgb color, QRgb back) {
    return over(color, back, 0.3);
}

// The backdrop of an audio effect: the complement of the colour the effect paints at that key.
static QRgb contrast(double hue) {
    return hsv(hue + 0.5, 0.92, AmbientLevel);
}

// A repeatable pseudo-random value in [0, 1) for each lamp, renewed every other frame.
static double sparkle(int lamp, unsigned frame) {
    quint32 x = quint32(lamp) * 0x9e3779b1u ^ (frame / 2) * 0x85ebca6bu;
    x ^= x >> 15;
    x *= 0x2c1b3c6du;
    x ^= x >> 12;
    x *= 0x297a2d39u;
    x ^= x >> 15;
    return x / 4294967296.0;
}

// Averaged screen colours look washed out on LEDs. Push the saturation up steeply and lift the
// brightness: the tile keeps its hue but glows. Neutral greys stay neutral, pure colours stay pure.
static QRgb vivid(QRgb color) {
    float hue, saturation, value;
    QColor(color).getHsvF(&hue, &saturation, &value);
    return hsv(std::max(0.0f, hue), 1.0 - std::pow(1.0 - saturation, 3.0), std::pow(value, 0.75));
}

using Spectrum = std::array<std::complex<double>, AudioSamples>;

static Spectrum transform(const QByteArray &pcm, int channel) {
    static const auto window = [] {
        std::array<double, AudioSamples> values{};
        for (int i = 0; i < AudioSamples; ++i)
            values[i] = 0.5 * (1.0 - std::cos(2.0 * std::numbers::pi * i / (AudioSamples - 1)));
        return values;
    }();
    // The twiddle factors of each stage: those of the stage of length `len` start at len / 2 - 1. Built by the
    // same repeated rotation the butterflies applied before, so the spectrum stays the same to the last bit.
    static const auto twiddles = [] {
        std::array<std::complex<double>, AudioSamples - 1> values;
        for (int len = 2; len <= AudioSamples; len *= 2) {
            const auto rotation = std::polar(1.0, -2.0 * std::numbers::pi / len);
            std::complex<double> phase = 1;
            for (int k = 0; k < len / 2; ++k) {
                values[len / 2 - 1 + k] = phase;
                phase *= rotation;
            }
        }
        return values;
    }();
    Spectrum spectrum{};
    for (int i = 0, j = 0; i < AudioSamples; ++i) {
        spectrum[j] = qFromLittleEndian<qint16>(pcm.constData() + i * AudioSampleBytes + channel * sizeof(qint16)) / 32768.0 * window[i];
        for (int bit = AudioSamples / 2; bit; bit >>= 1) {
            j ^= bit;
            if (j & bit) break;
        }
    }
    for (int len = 2; len <= AudioSamples; len *= 2) {
        const auto *phase = &twiddles[len / 2 - 1];
        for (int start = 0; start < AudioSamples; start += len) {
            for (int k = 0; k < len / 2; ++k) {
                const int j = start + k;
                const auto odd = phase[k] * spectrum[j + len / 2];
                spectrum[j + len / 2] = spectrum[j] - odd;
                spectrum[j] += odd;
            }
        }
    }
    return spectrum;
}

// ── Sound effects ──
// They share one language. The bass is a deep, saturated colour: it starts in the middle and moves the whole keyboard
// with the beat, the strips included. Treble is pale and bright in the opposite colour, a few keys at a time, newly
// strewn by every hi-hat. The mids fill the space between them in the colours next to the bass.

namespace {
/// One frame of sound as the effects draw it.
struct Sound {
    double kick;             // light of the last beat, 0..1
    double power, beatAge;   // its strength and age (seconds)
    double gap;              // seconds from it to the next one
    unsigned beats;
    double clap, clapAge;    // the last snare or clap
    double hat;              // light of the last hi-hat
    unsigned hats;
    double bass, mid, treble;  // loudness, 0..1
    double hue;              // of the bass, in turns
};
/// Where a lamp sits for a sound effect: -1..1 from left to right and from the rear to the front.
struct Spot {
    double x, y;
    /// Distance from the middle, sideways and all around (1 = the left or right edge).
    double side, radius;
};
}

static double bump(double distance, double width) { return std::exp(-std::pow(distance / width, 2)); }
static double unit(double value) { return std::clamp(value, 0.0, 1.0); }
// The way covered after `age` seconds by something that sets off fast and arrives slowly.
static double dash(double age, double time) { return 1 - std::exp(-std::max(0.0, age) / time); }
static double wrap(double turns) { return turns - std::floor(turns); }
// The colour of treble: pale and bright, opposite the bass.
static QRgb pale(double hue, double value) { return hsv(hue + 0.5, 0.40, value); }

static void hear(AudioLevels &state, const QByteArray &pcm) {
    const int samples = int(pcm.size() / AudioSampleBytes);
    const int fresh = state.fresh < 0 ? samples : std::min(state.fresh, samples);
    const unsigned beats = state.ear.beat.count;
    const double seconds = std::clamp(state.seconds, 0.0, 0.5), ticks = seconds / EffectTick;
    state.ear.hear(QByteArrayView(pcm).last(fresh * AudioSampleBytes), seconds);
    for (size_t band = 0; band < state.loud.size(); ++band)
        state.loud[band] = std::max(state.ear.level[band], state.loud[band] * decay(0.72, ticks));
    // Every beat brings a slightly different colour, and the mids keep the movement going between the beats.
    state.hue = wrap(state.hue + 0.02 * (state.ear.beat.count - beats));
    state.turn += (0.004 + 0.03 * state.loud[SoundEar::Mid] + 0.03 * state.loud[SoundEar::Bass]) * ticks;
}

static Sound soundNow(const AudioLevels &state, double hue) {
    const SoundEar &ear = state.ear;
    const double gap = ear.gap();
    return {ear.pulse(ear.beat, 0.07, std::clamp(0.22 * gap, 0.06, 0.14)), ear.beat.power, ear.age(ear.beat), gap, ear.beat.count,
            ear.pulse(ear.snare, 0.07, 0.10), ear.age(ear.snare), ear.pulse(ear.hat, 0.06, 0.07), ear.hat.count,
            state.loud[SoundEar::Bass], state.loud[SoundEar::Mid], state.loud[SoundEar::Treble], hue};
}

// Bass bloom: a disc of light bursts from the middle on every beat; its rim is pale, its heart swells with the bass.
static QRgb bloom(const Spot &p, const Sound &s) {
    const double front = 0.35 + (0.45 + 0.65 * s.power) * dash(s.beatAge, 0.09);
    const double disc = s.kick * unit((front - p.radius) / 0.2 + 0.5);
    const double heart = s.bass * unit(1.4 - p.radius / (0.12 + 0.35 * s.bass));
    const double rim = s.kick * bump(p.radius - front, 0.13);
    return hsv(s.hue + 0.17 * p.radius, 1 - 0.55 * rim, std::max({disc, rim, 0.6 * heart * heart}));
}

// Spiral rainbow: two arms that leap an eighth of a turn on the beat and widen with it.
static QRgb spiral(const Spot &p, const Sound &s, double aspect, double turn) {
    const double y = p.y / aspect;
    const double phase = std::atan2(y, p.x) / (2 * std::numbers::pi) + 0.7 * std::hypot(p.x, y) - 0.3 * turn
        - 0.125 * (s.beats + dash(s.beatAge, 0.08));
    const double ridge = 0.5 + 0.5 * std::cos(4 * std::numbers::pi * phase);
    const double power = std::max({s.kick, 0.4 * s.bass, 0.35 * s.mid});
    return hsv(s.hue + phase, 1 - 0.65 * s.hat * std::pow(ridge, 4), power * (0.05 + 0.95 * std::pow(ridge, 1.6 - 1.3 * s.kick)));
}

// Sound loom: the music runs from the middle to both sides. The bass is the thick thread in the middle rows, treble
// the pale one along the rows outside.
static QRgb loom(const Spot &p, const Sound &s, const AudioLevels &state) {
    const auto &history = state.history;
    const double age = p.side * 10, height = std::abs(p.y);
    const size_t i = size_t(age);
    const auto thread = [&](size_t band) { return std::lerp(history[i][band], history[i + 1][band], age - i); };
    const double bass = thread(0), mid = thread(1), treble = thread(2), hue = s.hue + 0.18 * p.side;
    const double pump = 0.35 + 0.65 * s.kick;
    const QRgb deep = hsv(hue, 1, std::max(pump * bass * unit((0.2 + 0.95 * bass - height) / 0.3), 0.7 * s.kick * (1 - 0.3 * p.side)));
    const QRgb middle = hsv(hue + 0.3, 0.95, 0.28 * mid * bump(height - 0.55, 0.35));
    return over(pale(hue, 0.9 * treble * unit((height - 0.6) / 0.3)), over(deep, middle));
}

// Stereo wings: each channel opens its own wing, the beat flaps both; the feathers end in pale tips.
static QRgb wings(const Spot &p, const Sound &s, const AudioLevels &state) {
    const bool right = p.x > 0;
    const double loudest = std::max({state.stereo[0], state.stereo[1], 1e-6});
    const double power = p.x == 0 ? loudest : state.stereo[right];
    const double flap = s.kick * power / loudest;
    const double span = 0.12 + 1.05 * std::max(0.65 * power, flap) - 0.22 * std::abs(p.y);
    const double feather = unit((span - p.side) / 0.22) * std::max(flap, 0.45 * power);
    const double tip = bump(p.side - span, 0.12) * std::max(flap, power * (0.25 + 0.75 * s.hat)) * unit(p.side / 0.3);
    return over(pale(s.hue, tip), hsv(s.hue + (right ? 0.30 : -0.30) * p.side, 1, feather));
}

// Cross echo: beats run from the middle to the edges with two echoes behind them, claps run back in the opposite
// colour. They flash where they meet.
static QRgb echo(const Spot &p, const Sound &s) {
    double out = 0.65 * s.kick;
    for (int i = 0; i < 3; ++i) {
        const double age = s.beatAge - 0.13 * i;
        if (age >= 0) out = std::max(out, s.power * std::pow(0.55, i) * std::exp(-age / 0.5) * bump(p.side - 0.1 - age / 0.32, 0.26));
    }
    const double back = std::max(0.0, std::exp(-s.clapAge / 0.3)) * bump(p.side - 1 + s.clapAge / 0.3, 0.24) * s.clap;
    return over(pale(s.hue, 1.3 * std::min(out, back)), add(hsv(s.hue + 0.16 * p.side, 1, out), hsv(s.hue + 0.45, 0.8, back)));
}

// Vinyl groove: two beams sweep round the record, a quarter turn on every beat; the label in the middle is the bass.
static QRgb vinyl(const Spot &p, const Sound &s) {
    const double angle = std::atan2(0.7 * p.y, p.x) / (2 * std::numbers::pi);
    const double head = 0.25 * (s.beats + dash(s.beatAge, 0.08)) + 0.12 * std::min(1.0, s.beatAge / s.gap);
    const double behind = wrap(2 * (head - angle));  // 0 at the head of a beam, 1 at the head of the other one
    const double beam = std::exp(-2.2 * behind) * std::max(s.kick, 0.25 * s.bass + 0.15 * s.mid);
    const double label = std::max(s.kick, 0.5 * s.bass * s.bass) * unit(2 - p.radius / 0.17);
    const double head_ = bump(std::min(behind, 1 - behind), 0.12) * unit((p.radius - 0.2) / 0.2);
    return over(hsv(s.hue, 1, label), over(pale(s.hue, 0.8 * head_ * s.hat), hsv(s.hue + 0.42 * behind, 1, std::max(beam, 0.5 * s.kick))));
}

// Pendulum: a heavy light swings from side to side and crosses the middle on the beat; a pale one swings against it.
static QRgb pendulum(const Spot &p, const Sound &s) {
    const auto at = [&](double age) {
        const double swing = s.beats + age / s.gap;
        return 0.85 * std::exp(-0.4 * std::max(0.0, age / s.gap - 1)) * std::sin(std::numbers::pi * swing);
    };
    const double here = at(s.beatAge), before = at(std::max(0.0, s.beatAge - 0.09));
    const double drive = std::max({s.kick, 0.4 * s.bass, 0.3 * s.mid}), width = 0.26 + 0.45 * s.kick;
    const double bob = drive * std::max({bump(p.x - here, width), 0.4 * bump(p.x - before, width), 0.35 * s.kick});
    return over(hsv(s.hue + 0.15 * p.side, 1, bob), pale(s.hue, std::max(s.hat, 0.5 * s.treble) * bump(p.x + here, 0.2)));
}

// Chord garden: every note grows its own stem with a pale blossom; the beat is the ground that heaves under them.
static QRgb garden(const Spot &p, const Sound &s, const AudioLevels &state, bool zoned) {
    const double x = (p.x + 1) / 2, rise = (1 - p.y) / 2;
    int note = std::min(11, int(12 * x));
    if (zoned) {
        const auto first = state.notes.begin() + 3 * std::min(3, int(4 * x));
        note = int(std::max_element(first, first + 3) - state.notes.begin());
    }
    const double power = std::min(1.0, state.notes[note] / std::max(state.noteReference, 0.08));
    const double height = power * (0.75 + 0.35 * s.kick);
    const double stem = unit((height - rise) / 0.2 + 0.3) * std::min(1.0, 3 * power);
    const double blossom = power > 0.15 ? bump(rise - height, 0.14) * (0.45 + 0.55 * std::max(s.kick, s.hat)) : 0;
    const double ground = s.kick * unit((0.35 + 0.75 * s.kick * (1 - 0.35 * p.side) - rise) / 0.3 + 0.3);
    return over(pale(s.hue, blossom), over(hsv(s.hue, 1, ground), hsv(s.hue + 0.14 + 0.5 * note / 12.0, 0.95, 0.6 * stem)));
}

// Rhythm weave: two sets of tiles change places on every beat, each time in new shades; claps light the resting set.
static QRgb weave(const Spot &p, const Sound &s, bool zoned) {
    const int column = std::min(int((p.x + 1) / 2 * (zoned ? 4 : 8)), zoned ? 3 : 7), row = p.y < -0.34 ? 0 : p.y > 0.34 ? 2 : 1;
    const int tile = row * 8 + column;
    const bool on = ((column + row + int(s.beats)) & 1) == 0;
    const double shade = 0.22 * (sparkle(tile, 2 * (s.beats - !on)) - 0.5);
    if (on) return hsv(s.hue + shade, 1, std::max(s.kick, 0.3 * s.bass));
    const double rest = 0.3 * std::exp(-s.beatAge / 0.15);
    return over(hsv(s.hue + 0.5 + shade, 0.7, 0.8 * s.clap), hsv(s.hue + shade - 0.02, 1, std::max(rest, 0.25 * s.mid)));
}

// Beat wipe: every beat sweeps a new colour over the keyboard behind a pale edge, each time from another side.
static QRgb wipe(const Spot &p, const Sound &s) {
    const double x = (p.x + 1) / 2;
    const std::array way{p.side, x, 1 - p.side, 1 - x};
    const double front = 0.3 + 1.1 * std::min(1.0, s.beatAge / 0.2), ahead = way[s.beats % way.size()] - front;
    const double hue = s.hue + 0.19 * s.beats + 0.1 * p.side;
    if (ahead > 0.06) return hsv(hue - 0.19, 1, 0.22 * std::min(1.0, s.power + s.bass));
    const double edge = s.beatAge < 0.25 ? bump(ahead, 0.1) * s.kick : 0;
    return over(pale(hue, edge), hsv(hue, 1, std::max(s.kick, 0.16 * s.power * std::exp(-s.beatAge) + 0.25 * s.bass * s.bass)));
}

// Sound wave: the bass is a thick wave through the middle that swells with every beat, treble a thin pale one that
// mirrors it.
static QRgb wave(const Spot &p, const Sound &s, double turn) {
    const double drive = std::max(s.kick, 0.45 * s.bass);
    const double height = (0.15 + 0.65 * drive) * std::sin(2 * std::numbers::pi * (0.62 * p.x - 0.8 * turn - 0.5 * s.beats));
    const QRgb deep = hsv(s.hue + 0.18 * p.side, 1, std::max(drive, 0.3 * s.mid) * bump(p.y - height, 0.3 + 0.65 * s.kick * s.kick));
    return over(deep, pale(s.hue, std::max(s.hat, 0.4 * s.treble) * bump(p.y + height, 0.24)));
}

// Audio reactive on a keyboard with single keys: the bass bars stand in the middle, treble at both ends, each under a
// pale cap. The beat lifts the bars and floods the ground.
static QRgb bars(const Spot &p, const Sound &s, const AudioLevels &state) {
    const double position = p.side * (AudioBands - 1), rise = (1 - p.y) / 2;
    const size_t band = std::min(size_t(position), size_t(AudioBands - 2));
    const auto at = [&](const auto &values) { return std::lerp(values[band], values[band + 1], position - band); };
    const double lift = 0.45 * s.kick * (1 - p.side), height = std::min(1.0, at(state.bands) * 0.85 + lift);
    const double peak = std::min(1.0, at(state.peaks) * 0.85 + lift);
    const double fill = unit((height * 1.2 - rise) / 0.2) * (0.35 + 0.35 * height + 0.3 * s.kick);
    const double cap = peak > 0.08 ? unit(1.2 - std::abs(rise - peak) / 0.12) * (0.2 + 0.6 * s.hat) : 0;
    const double flood = 0.9 * s.kick * unit(1.3 - 0.45 * p.side - 0.5 * rise);
    const double hue = s.hue + 0.5 * p.side;
    return over(pale(s.hue, cap), over(hsv(hue, 1 - 0.6 * p.side * p.side, fill), hsv(s.hue + 0.12 * p.side, 1, flood)));
}

static QRgb soundColor(LiveMode mode, const Spot &p, const Sound &s, const AudioLevels &state, double aspect, bool zoned) {
    switch (mode) {
    case LiveMode::BassBloom: return bloom(p, s);
    case LiveMode::SpiralRainbow: return spiral(p, s, aspect, state.turn);
    case LiveMode::SoundLoom: return loom(p, s, state);
    case LiveMode::StereoWings: return wings(p, s, state);
    case LiveMode::CrossEcho: return echo(p, s);
    case LiveMode::VinylGroove: return vinyl(p, s);
    case LiveMode::Pendulum: return pendulum(p, s);
    case LiveMode::ChordGarden: return garden(p, s, state, zoned);
    case LiveMode::RhythmWeave: return weave(p, s, zoned);
    case LiveMode::BeatWipe: return wipe(p, s);
    case LiveMode::SoundWave: return wave(p, s, state.turn);
    default: return bars(p, s, state);
    }
}

QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal, AudioLevels *levels, LiveMode mode, std::optional<double> paletteTurns) {
    // About half an octave per band, each at least one FFT bin wide.
    constexpr std::array edges{35, 80, 125, 175, 250, 350, 500, 700, 1000, 1400, 2000, 2800, 4000, 5600, 8000, 11300, 16000};
    std::array<double, AudioBands> bands{};
    static_assert(edges.size() - 1 == AudioBands);
    std::array<double, AudioChannels> channelPower{};
    std::array<double, 12> pitches{};
    AudioLevels transient;
    AudioLevels &state = levels ? *levels : transient;
    const bool whole = pcm.size() >= AudioBlockBytes && pcm.size() % AudioSampleBytes == 0;
    hear(state, whole ? pcm : QByteArray());
    if (whole) {
        const QByteArray block = pcm.last(AudioBlockBytes);
        // Combine the channel powers after the FFT so out-of-phase stereo
        // content stays visible and panning does not change the band.
        for (int channel = 0; channel < AudioChannels; ++channel) {
            const Spectrum spectrum = transform(block, channel);
            if (mode == LiveMode::ChordGarden) {
                for (int bin = 4; bin < 86; ++bin) {
                    const double peak = std::abs(spectrum[bin]);
                    const double left = std::abs(spectrum[bin - 1]), right = std::abs(spectrum[bin + 1]);
                    if (peak < 0.36 || peak <= left || peak < right) continue;
                    const double frequency = (bin + 0.5 * (right - left) / (2 * peak - right - left))
                        * AudioRate / AudioSamples;
                    const long midi = std::lround(69 + 12 * std::log2(frequency / 440));
                    pitches[midi % 12] = std::max(pitches[midi % 12], std::min(1.0, peak * 6 / AudioSamples));
                }
            }
            for (size_t band = 0; band < bands.size(); ++band) {
                const int first = (edges[band] * AudioSamples + AudioRate - 1) / AudioRate;
                const int end = (edges[band + 1] * AudioSamples + AudioRate - 1) / AudioRate;
                double power = 0;
                for (int bin = first; bin < end; ++bin) power += std::norm(spectrum[bin]);
                channelPower[channel] += power;
                bands[band] += power / AudioChannels;
            }
        }
    }
    constexpr double noiseFloor = 0.0012;
    const auto level = [](double energy) { return std::sqrt(energy) * 6.0 / AudioSamples; };
    // Up to 6 dB of gain above the gate, tapering smoothly to unity at normal levels.
    const auto response = [&](double energy) {
        const double amplitude = std::max(0.0, level(energy) - noiseFloor);
        return std::sqrt(std::min(1.0, amplitude * (1 + std::exp(-amplitude / 0.055))));
    };
    if (hasSignal) *hasSignal = level(*std::max_element(bands.begin(), bands.end())) > noiseFloor;
    // Music carries less energy per band the higher it goes. Tilt the bands above 250 Hz up by
    // 3 dB per octave so vocals and cymbals raise their bars as visibly as the kick drum.
    for (int band = 4; band < AudioBands; ++band) bands[band] *= std::sqrt(double(edges[band]) * edges[band + 1]) / 250.0;
    // The equalizer draws one bar per band; on a zone keyboard four groups: bass, low mids, high mids and treble.
    const bool zoned = layout.lamps.size() == 4;
    const int columns = zoned ? 4 : AudioBands;
    const double ticks = std::clamp(state.seconds, 0.0, 0.5) / EffectTick;
    std::array<double, AudioBands> energy{}, brightness{};
    double loudest = 0;
    for (int column = 0; column < columns; ++column) {
        for (int band = column * AudioBands / columns; band < (column + 1) * AudioBands / columns; ++band)
            energy[column] += bands[band];
        loudest = std::max(loudest, response(energy[column]));
    }
    // Automatic gain: the reference jumps to a louder column at once and sinks by half every two
    // seconds. Quiet playback is raised (at most twice) until its loudest column nearly fills a bar,
    // so the keys stay bright at any volume. It acts above the gate only: silence stays silent.
    state.reference = std::max(loudest, state.reference * std::pow(0.5, ticks * EffectTick / 2.0));
    const double gain = std::clamp(0.9 / std::max(state.reference, 1e-6), 1.0, 2.0);
    const auto lit = [&](double power) { return std::min(1.0, response(power) * gain); };
    for (int column = 0; column < columns; ++column) {
        // Fast attack, slow release: a beat fades over about half a second instead of
        // flickering off on the next frame.
        brightness[column] = state.bands[column] = std::max(lit(energy[column]), state.bands[column] * decay(0.8, ticks));
        // A peak cap falls a little each tick, slower than the bar it sits on.
        state.peaks[column] = std::max(brightness[column], state.peaks[column] - 0.035 * ticks);
    }
    for (int channel = 0; channel < AudioChannels; ++channel)
        state.stereo[channel] = std::max(lit(channelPower[channel]), state.stereo[channel] * decay(0.84, ticks));
    if (mode == LiveMode::ChordGarden) {
        for (size_t i = 0; i < pitches.size(); ++i)
            state.notes[i] = std::lerp(state.notes[i], pitches[i], approach(pitches[i] > state.notes[i] ? 0.67 : 0.18, ticks));
        // The notes are scaled to the loudest recent one, so a quiet chord grows full stems.
        const double strongest = *std::max_element(state.notes.begin(), state.notes.end());
        state.noteReference = std::max(strongest, state.noteReference * std::pow(0.5, ticks * EffectTick / 2.0));
    }
    // The bass takes this hue; rotation turns the whole palette, so pale and opposite colours stay what they are.
    const double turns = state.hue + paletteTurns.value_or(0);
    const Sound sound = soundNow(state, turns);
    if (mode == LiveMode::SoundLoom) {
        const std::array<double, 3> row{std::max(sound.kick, 0.6 * sound.bass * sound.bass), sound.mid, sound.hat * sound.hat};
        auto &history = state.history;
        state.loomTicks += ticks;
        if (state.loomTicks >= 1) {
            // One row per tick: the threads run at the same speed at any frame rate.
            const auto steps = std::min(size_t(state.loomTicks), history.size());
            state.loomTicks -= std::floor(state.loomTicks);
            std::move_backward(history.begin(), history.end() - steps, history.end());
            std::fill_n(history.begin(), steps, row);
        } else {
            // Between ticks the newest row keeps the loudest moment.
            for (size_t band = 0; band < row.size(); ++band) history.front()[band] = std::max(history.front()[band], row[band]);
        }
    }
    const double aspect = layout.placeAspect();
    // The dim backdrop changes in small steps: lamps that keep their colour need not be sent to the keyboard.
    const auto backdrop = [&](double hue) { return contrast(std::round(48 * hue) / 48); };
    QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
    char *to = out.data();
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        QPointF point = layout.place(lamp);
        // A strip is drawn in four blocks along the middle line and the logo in one: a whole block goes to the
        // keyboard in one report, so the strips move with the keys instead of three frames behind them.
        const bool strip = !layout.roles.isEmpty() && !layout.keys[lamp];
        if (strip) point = {layout.role(lamp) == LampRole::Key ? 0.5 : (std::min(3, int(4 * point.x())) + 0.5) / 4, 0.5};
        const double x = 2 * point.x() - 1, y = 2 * point.y() - 1;
        const Spot spot{x, y, std::abs(x), std::min(1.0, std::hypot(x, y / aspect))};
        if (mode == LiveMode::Audio && (zoned || strip)) {
            // A zone shows its whole level and flashes towards white on loud hits; the strips are the beat.
            const int column = std::min(int(point.x() * columns), columns - 1);
            const double height = zoned ? brightness[column] : std::max(sound.kick, 0.4 * sound.bass);
            const double hue = zoned ? state.hue + 0.8 * column / (columns - 1) + paletteTurns.value_or(0) : turns + 0.16 * spot.side;
            to = writeRgb(to, overAmbient(hsv(hue, zoned ? 1.0 - 0.4 * height * height : 1.0, height), backdrop(hue)));
            continue;
        }
        QRgb color = soundColor(mode, spot, sound, state, aspect, zoned);
        if (mode != LiveMode::Audio)
            color = over(color, hsv(turns + 0.28 + 0.2 * spot.side, 0.95, 0.16 * sound.mid * (1 - 0.6 * sound.kick)));
        // Treble: every hi-hat lights another handful of keys, the more the louder it is.
        if (!strip && (zoned ? spot.side > 0.5 : sparkle(lamp, 2 * sound.hats) < 0.06 + 0.18 * sound.treble))
            color = over(pale(turns, sound.hat * std::min(1.0, 0.3 + sound.treble)), color);
        to = writeRgb(to, overAmbient(color, backdrop(turns + 0.5 * spot.side)));
    }
    *to = '\n';
    const double loudness = std::accumulate(brightness.begin(), brightness.begin() + columns, 0.0) / columns;
    state.hue = wrap(state.hue + (0.003 + 0.006 * loudness) * ticks);
    return out;
}

static QRgb mix(QRgb a, QRgb b, double weight) {
    return qRgb(int(std::lerp(qRed(a), qRed(b), weight)), int(std::lerp(qGreen(a), qGreen(b), weight)),
                int(std::lerp(qBlue(a), qBlue(b), weight)));
}

// Channel distance sees changes between hues with the same luminance as well as light/dark edges.
static int colorDistance(QRgb a, QRgb b) {
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
                     std::abs(qBlue(a) - qBlue(b))});
}

// A tent-shaped footprint follows the physical key centre without letting a single pixel
// decide its colour.
static QRgb keySample(const QImage &pixels, const QPointF &point) {
    const int cx = qRound(point.x() * (pixels.width() - 1));
    const int cy = qRound(point.y() * (pixels.height() - 1));
    int red = 0, green = 0, blue = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(
            std::clamp(cy + dy, 0, pixels.height() - 1)));
        for (int dx = -1; dx <= 1; ++dx) {
            const QRgb pixel = line[std::clamp(cx + dx, 0, pixels.width() - 1)];
            const int weight = (2 - std::abs(dx)) * (2 - std::abs(dy));
            red += weight * qRed(pixel);
            green += weight * qGreen(pixel);
            blue += weight * qBlue(pixel);
        }
    }
    return vivid(qRgb(red / 16, green / 16, blue / 16));
}

// The picture's leading colour at AmbientLevel, like light spilling from the screen: keys a screen
// effect leaves dark glow in it. Coloured pixels lead; a grey picture gives a neutral glow.
static QRgb sceneAmbient(const QImage &pixels) {
    double weight = 0, red = 0, green = 0, blue = 0;
    int samples = 0;
    for (int y = 0; y < pixels.height(); y += 2) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = 0; x < pixels.width(); x += 2, ++samples) {
            const QRgb pixel = line[x];
            const int chroma = std::max({qRed(pixel), qGreen(pixel), qBlue(pixel)})
                - std::min({qRed(pixel), qGreen(pixel), qBlue(pixel)});
            weight += chroma;
            red += chroma * qRed(pixel);
            green += chroma * qGreen(pixel);
            blue += chroma * qBlue(pixel);
        }
    }
    if (weight == 0) return hsv(0, 0, AmbientLevel);
    float hue, saturation, value;
    QColor(qRgb(int(red / weight), int(green / weight), int(blue / weight))).getHsvF(&hue, &saturation, &value);
    const double coverage = std::min(1.0, weight / (samples * 24.0));
    return hsv(std::max(0.0f, hue), (1.0 - std::pow(1.0 - saturation, 3.0)) * coverage, AmbientLevel);
}

static QRgb softColor(const QImage &pixels, const QPointF &point, double level) {
    const int cx = qRound(point.x() * 63), cy = qRound(point.y() * 35);
    int red = 0, green = 0, blue = 0, count = 0;
    for (int y = std::max(0, cy - 6); y <= std::min(35, cy + 6); y += 2) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = std::max(0, cx - 8); x <= std::min(63, cx + 8); x += 2, ++count)
            red += qRed(line[x]), green += qGreen(line[x]), blue += qBlue(line[x]);
    }
    float hue, saturation, value;
    QColor(vivid(qRgb(red / count, green / count, blue / count))).getHsvF(&hue, &saturation, &value);
    return hsv(std::max(0.0f, hue), saturation, level);
}

// Each screen mode reads a different signal from the same capture grid. Four-zone
// keyboards integrate full-height columns so a small detail still reaches a lamp.
struct ScreenTile {
    QRgb color;
    double level;
    QPointF gradient;
    double motion;
};

// Mean contrast in each axis. Chromatic strokes survive even at equal luminance.
static QPointF screenGradient(const QImage &pixels, int left, int right, int top, int bottom) {
    int dx = 0, dy = 0;
    for (int y = top; y < bottom; ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        const auto *below = reinterpret_cast<const QRgb *>(pixels.constScanLine(std::min(y + 1, pixels.height() - 1)));
        for (int x = left; x < right; ++x) {
            dx += std::max(0, colorDistance(line[x], line[std::min(x + 1, pixels.width() - 1)]) - 10);
            dy += std::max(0, colorDistance(line[x], below[x]) - 10);
        }
    }
    return QPointF(dx, dy) / ((right - left) * (bottom - top));
}

static ScreenTile sampleTile(const QImage &pixels, const QImage &previous, LiveMode mode,
                             int left, int right, int top, int bottom) {
    int red = 0, green = 0, blue = 0, shares = 0, light = 0;
    int movement = 0;
    std::array<int, 12> pigments{};
    for (int y = top; y < bottom; ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = left; x < right; ++x) {
            const QRgb pixel = line[x];
            const int chroma = std::max({qRed(pixel), qGreen(pixel), qBlue(pixel)})
                             - std::min({qRed(pixel), qGreen(pixel), qBlue(pixel)});
            const int share = 32 + chroma;
            red += share * qRed(pixel);
            green += share * qGreen(pixel);
            blue += share * qBlue(pixel);
            shares += share;
            light += qGray(pixel);
            if (mode == LiveMode::StainedGlass && chroma > 12) {
                pigments[((QColor(pixel).hsvHue() + 15) / 30) % 12] += chroma;
            } else if (mode == LiveMode::MotionEmbers && !previous.isNull()) {
                movement += std::max(0, colorDistance(pixel, previous.pixel(x, y)) - 8);
            }
        }
    }
    const int count = (bottom - top) * (right - left);
    const double level = light / (count * 255.0);
    QRgb color = vivid(qRgb(red / shares, green / shares, blue / shares));
    if (mode == LiveMode::StainedGlass) {
        // A pane locks to one jewel hue. Neutral panes use smoked blue glass.
        const auto pigment = std::max_element(pigments.begin(), pigments.end());
        color = *pigment > count * 3
            ? hsv(double(pigment - pigments.begin()) / pigments.size(), 0.97, 0.64 + 0.36 * level)
            : hsv(0.61, 0.50, 0.016 + 0.28 * level * level);
    }
    const auto gradient = mode == LiveMode::DepthOfField || mode == LiveMode::InkContour
        ? screenGradient(pixels, left, right, top, bottom) : QPointF{};
    return {color, level, gradient, double(movement) / count};
}

static QRgb emberColor(double heat) {
    // A short ivory attack, then amber, then a longer red tail.
    const QRgb coal = qRgb(4, 0, 2), red = qRgb(188, 7, 0), amber = qRgb(255, 103, 5);
    if (heat < 0.40) return mix(coal, red, heat / 0.40);
    if (heat < 0.78) return mix(red, amber, (heat - 0.40) / 0.38);
    return mix(amber, qRgb(255, 242, 187), (heat - 0.78) / 0.22);
}

// The mean luminance (0..1) of a box of thumbnail pixels, clipped to the picture.
static double boxLevel(const QImage &pixels, int left, int top, int right, int bottom) {
    left = std::max(left, 0);
    top = std::max(top, 0);
    right = std::min(right, pixels.width());
    bottom = std::min(bottom, pixels.height());
    int sum = 0;
    for (int y = top; y < bottom; ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = left; x < right; ++x) sum += qGray(line[x]);
    }
    return sum / (255.0 * std::max(1, (right - left) * (bottom - top)));
}

using Luma = std::array<float, 64 * 36>;

// Luminance softened by a 3x3 box, so a sub-pixel shift changes it smoothly.
static Luma softLuma(const QImage &pixels) {
    Luma raw, soft;
    for (int y = 0; y < 36; ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = 0; x < 64; ++x) raw[y * 64 + x] = qGray(line[x]) / 255.0f;
    }
    for (int y = 0; y < 36; ++y) {
        for (int x = 0; x < 64; ++x) {
            float sum = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    sum += raw[std::clamp(y + dy, 0, 35) * 64 + std::clamp(x + dx, 0, 63)];
            soft[y * 64 + x] = sum / 9;
        }
    }
    return soft;
}

// Bilinear sample between thumbnail pixels.
static double lumaAt(const Luma &luma, double x, double y) {
    x = std::clamp(x, 0.0, 63.0);
    y = std::clamp(y, 0.0, 35.0);
    const int left = std::min(int(x), 62), top = std::min(int(y), 34);
    const double fx = x - left, fy = y - top;
    const float *p = &luma[top * 64 + left];
    return std::lerp(std::lerp(p[0], p[1], fx), std::lerp(p[64], p[65], fx), fy);
}

// How far the whole picture moved since the previous one, in thumbnail pixels, when it moved as one
// piece: a camera pan or a scrolled page. A moving object on a still background is no pan. A search
// over whole pixels finds the coarse shift and Lucas-Kanade steps add the fraction, so the slow pans a
// thumbnail sees as a fraction of a pixel per frame count too.
static std::optional<QPointF> pictureShift(const QImage &pixels, const QImage &previous) {
    const Luma now = softLuma(pixels), before = softLuma(previous);
    // A common interior window, so every candidate compares the same area.
    constexpr int left = 6, right = 58, top = 6, bottom = 30;
    const auto error = [&](const QPointF &shift) {
        double sum = 0;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x)
                sum += std::abs(now[y * 64 + x] - lumaAt(before, x - shift.x(), y - shift.y()));
        return sum;
    };
    // A pan changes most of the picture; a small object leaves the rest as it was.
    int changed = 0;
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x) changed += std::abs(now[y * 64 + x] - before[y * 64 + x]) > 0.01f;
    if (changed < 0.2 * (right - left) * (bottom - top)) return {};
    const double still = error({});
    QPointF shift;
    double best = still;
    for (int dy = -5; dy <= 5; ++dy) {
        for (int dx = -5; dx <= 5; ++dx) {
            const double score = error(QPointF(dx, dy));
            if (score < best) {
                best = score;
                shift = QPointF(dx, dy);
            }
        }
    }
    for (int step = 0; step < 3; ++step) {
        // now(x) = before(x - shift - d) ≈ before(x - shift) - gradient·d: solve for d by least squares.
        double xx = 0, xy = 0, yy = 0, xt = 0, yt = 0;
        for (int y = top; y < bottom; ++y) {
            for (int x = left; x < right; ++x) {
                const double sx = x - shift.x(), sy = y - shift.y();
                const double gx = (lumaAt(before, sx + 1, sy) - lumaAt(before, sx - 1, sy)) / 2;
                const double gy = (lumaAt(before, sx, sy + 1) - lumaAt(before, sx, sy - 1)) / 2;
                const double dt = now[y * 64 + x] - lumaAt(before, sx, sy);
                xx += gx * gx;
                xy += gx * gy;
                yy += gy * gy;
                xt += gx * dt;
                yt += gy * dt;
            }
        }
        const double det = xx * yy - xy * xy;
        if (det <= 1e-6 * (xx + yy) * (xx + yy)) break;  // texture in one direction only
        const QPointF d(-(yy * xt - xy * yt) / det, -(xx * yt - xy * xt) / det);
        if (std::hypot(d.x(), d.y()) > 1) break;  // beyond the linear range: keep the search's answer
        shift += d;
    }
    if (error(shift) > 0.5 * still) return {};
    return shift;
}

// Keep saturated accents when a column contains several competing light sources.
// Average within the strongest hue family, with a neutral fallback for greyscale shots.
static QRgb stageColor(const QImage &pixels, int left, int right, int top, int bottom) {
    struct Pigment { int weight = 0, red = 0, green = 0, blue = 0; };
    std::array<Pigment, 12> bins{};
    int light = 0;
    for (int y = top; y < bottom; ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = left; x < right; ++x) {
            // One HSV conversion: each of QColor's HSV getters converts again.
            int hue, saturation, value;
            QColor(line[x]).getHsv(&hue, &saturation, &value);
            light += qGray(line[x]);
            if (value < 12 || saturation < 36) continue;
            auto &bin = bins[((hue + 15) / 30) % 12];
            const int weight = value * saturation / 255;
            bin.weight += weight;
            bin.red += weight * qRed(line[x]);
            bin.green += weight * qGreen(line[x]);
            bin.blue += weight * qBlue(line[x]);
        }
    }
    const int count = (right - left) * (bottom - top);
    const auto &best = *std::max_element(bins.begin(), bins.end(),
        [](const Pigment &a, const Pigment &b) { return a.weight < b.weight; });
    if (best.weight < count * 3)
        return hsv(0.60, 0.32, std::sqrt(light / (255.0 * count)));
    float hue, saturation, value;
    QColor(best.red / best.weight, best.green / best.weight, best.blue / best.weight).getHsvF(&hue, &saturation, &value);
    return hsv(hue, 1 - std::pow(1 - saturation, 3), std::sqrt(value));
}

static void trackEdge(const QImage &pixels, int columns, MotionHistory &state) {
    // Follow the picture above a letterbox bar. Ignore isolated lit pixels in the bar.
    int bottom = 36;
    while (bottom > 28) {
        int lit = 0;
        for (int x = 0; x < 64; ++x) lit += qGray(pixels.pixel(x, bottom - 1)) > 6;
        if (lit >= 4) break;
        --bottom;
    }
    const double seconds = std::clamp(state.seconds, 0.0, 0.5);
    state.edgeMoving = false;
    for (int x = 0; x < columns; ++x) {
        const QRgb next = stageColor(pixels, x * 64 / columns, (x + 1) * 64 / columns, bottom - 6, bottom);
        const int delta = colorDistance(next, state.edgeColors[x]);
        state.waveAge[x] += seconds;
        if (state.edgeReady && delta > 48 && (state.wavePower[x] == 0 || state.waveAge[x] >= 0.35)) {
            state.waveAge[x] = 0;
            state.wavePower[x] = std::min(1.0, delta / 145.0);
        }
        if (state.waveAge[x] > 0.55) state.wavePower[x] = 0;
        if (state.wavePower[x] > 0) state.edgeMoving = true;
        state.edgeColors[x] = next;
    }
    state.edgeReady = true;
}

static QRgb edgeGlow(const MotionHistory &state, int x, double depth) {
    float sourceHue, saturation, value;
    QColor(state.edgeColors[x]).getHsvF(&sourceHue, &saturation, &value);
    const double hue = sourceHue < 0 ? 0.60 : sourceHue;
    const double reach = 1.0 - depth * (0.95 - 0.21 * value);
    const QRgb body = hsv(hue + depth * 0.12, saturation,
                          std::min(1.0, value * 1.25) * reach);
    const double offset = (state.waveAge[x] - depth * 0.40) / 0.095;
    const double wave = state.wavePower[x] * std::exp(-offset * offset);
    return overAmbient(mix(body, hsv(hue + 0.44, 0.68, 1), wave), qRgb(3, 1, 10));
}

// Bands across the keyboard on the pan compass.
constexpr double PanBands = 1.5;

static void trackScreen(LiveMode mode, const QImage &pixels, int columns, MotionHistory &state) {
    if (mode != LiveMode::PanCompass && mode != LiveMode::SceneCurtain) return;
    const double seconds = std::clamp(state.seconds, 0.0, 0.5);
    const double ticks = seconds / EffectTick;
    const bool fresh = state.previous.isNull() || pixels != state.previous;
    const QImage previous = std::exchange(state.previous, pixels);
    if (mode == LiveMode::PanCompass) {
        state.unchanged += seconds;
        state.strength *= decay(0.83, ticks);
        if (state.strength < 1.0 / 255) state.strength = 0;
        if (fresh && !previous.isNull()) {
            const double elapsed = std::max(state.unchanged, EffectTick / 4);
            state.unchanged = 0;
            const auto shift = pictureShift(pixels, previous);
            const double length = shift ? std::hypot(shift->x(), shift->y()) : 0;
            if (length > 0.12) {
                const QPointF unit = *shift / length;
                const QPointF blend = state.strength > 0.1 ? state.direction * 0.45 + unit * 0.55 : unit;
                state.direction = blend / std::max(1e-6, std::hypot(blend.x(), blend.y()));
                state.speed = length / elapsed;
                state.strength = std::max(state.strength, std::sqrt(std::min(1.0, state.speed / 16)));
            }
        }
        // The bands travel with the picture, at most a band per third of a second.
        state.drift = std::fmod(state.drift + std::min(PanBands * state.speed / 64, 3.0) * state.strength * seconds, 1.0);
        return;
    }

    std::array<QRgb, 12> drapes{};
    for (int x = 0; x < columns; ++x)
        drapes[x] = stageColor(pixels, x * 64 / columns, (x + 1) * 64 / columns, 0, 36);
    int change = 0, left = 0, right = 0;
    for (int y = 0; y < 36; y += 2) {
        for (int x = 0; x < 64; x += 2) {
            (x < 32 ? left : right) += qGray(pixels.pixel(x, y));
            if (!previous.isNull()) change += colorDistance(pixels.pixel(x, y), previous.pixel(x, y)) > 38;
        }
    }
    constexpr int samples = 32 * 18;
    if (previous.isNull()) {
        state.drapes = drapes;
    } else if (change > samples * 0.45 && state.curtain >= 0.85) {
        // A cut: the new shot's drapes are drawn across the old ones from the side it brightens.
        state.drapesFrom = state.drapes;
        state.drapes = drapes;
        state.curtainFromRight = right > left;
        state.curtain = 0;
    } else {
        for (int x = 0; x < columns; ++x) state.drapes[x] = mix(state.drapes[x], drapes[x], approach(0.15, ticks));
        state.curtain = std::min(1.0, state.curtain + 0.10 * ticks);
    }
}

QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode, MotionHistory *motion, std::optional<double> paletteTurns) {
    if (image.isNull()) return {};
    const auto pixels = image.scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const bool fourZones = layout.lamps.size() == 4;
    // Embers and focus follow details a key wide; glass panes span a few keys.
    const bool fine = !fourZones && (mode == LiveMode::MotionEmbers || mode == LiveMode::DepthOfField);
    const bool fabric = mode == LiveMode::StainedGlass || mode == LiveMode::SceneCurtain;
    const int columns = fourZones ? 4 : (fine || mode == LiveMode::ScreenEdge) ? 16 : fabric ? 12 : 8;
    const int rows = fourZones || mode == LiveMode::ScreenEdge || mode == LiveMode::SceneCurtain ? 1
        : fine || mode == LiveMode::StainedGlass ? 6 : 4;
    MotionHistory transient;
    MotionHistory &state = motion ? *motion : transient;
    if (state.mode != mode) {
        const double seconds = state.seconds;
        const SceneSound sound = state.sound;
        state = MotionHistory{};
        state.seconds = seconds;
        state.sound = sound;
        state.mode = mode;
    }
    if (sceneEffect(mode)) {
        const auto colors = sceneColors(layout, pixels, mode, state.scene, state.sound, state.seconds);
        QByteArray scene(colors.size() * 6 + 1, Qt::Uninitialized);
        char *at = scene.data();
        for (QRgb color : colors) {
            if (paletteTurns) {
                float hue, saturation, value;
                QColor(color).getHsvF(&hue, &saturation, &value);
                color = hsv(std::max(0.0f, hue) + *paletteTurns, saturation, value);
            }
            at = writeRgb(at, color);
        }
        *at = '\n';
        return scene;
    }
    if (mode == LiveMode::ScreenEdge) trackEdge(pixels, columns, state);
    else trackScreen(mode, pixels, columns, state);
    std::array<ScreenTile, 96> tiles{};
    double sharpest = 0, level = 0;
    QPointF focusTarget;
    const double ticks = std::clamp(state.seconds, 0.0, 0.5) / EffectTick;
    const double cooling = decay(0.85, ticks);
    // Keys that read the picture around themselves need no tiles.
    const bool perKey = mode == LiveMode::PanCompass || mode == LiveMode::SceneCurtain
        || mode == LiveMode::ScreenEdge || mode == LiveMode::RainGlass || (!fourZones && (mode == LiveMode::InkContour || mode == LiveMode::ShadowTheatre));
    for (int y = 0; y < rows && !perKey; ++y) {
        for (int x = 0; x < columns; ++x) {
            auto &tile = tiles[y * columns + x];
            tile = sampleTile(pixels, state.previous, mode, x * 64 / columns, (x + 1) * 64 / columns,
                              y * 36 / rows, (y + 1) * 36 / rows);
            level += tile.level / (rows * columns);
            const double detail = tile.gradient.manhattanLength();
            if (mode == LiveMode::DepthOfField && detail > sharpest) {
                sharpest = detail;
                focusTarget = QPointF((x + 0.5) / columns, (y + 0.5) / rows);
            }
            if (mode == LiveMode::MotionEmbers) {
                auto &heat = state.heat[y * columns + x];
                heat = std::max(heat * cooling, std::min(1.0, std::sqrt(tile.motion / 34.0)));
                if (heat < 1.0 / 255) heat = 0;
                tile.color = emberColor(heat);
            }
        }
    }
    if (mode == LiveMode::MotionEmbers) state.previous = pixels;
    if (mode == LiveMode::RainGlass) {
        // The more the picture moves, the harder it rains and the faster the drops run.
        const double seconds = ticks * EffectTick;
        int change = 0;
        for (int y = 0; y < 36 && !state.previous.isNull(); y += 2)
            for (int x = 0; x < 64; x += 2) change += colorDistance(pixels.pixel(x, y), state.previous.pixel(x, y));
        state.gust = std::lerp(state.gust, std::min(1.0, change / (18 * 32 * 12.0)), 1 - std::exp(-seconds / 0.7));
        for (auto &drop : state.drops) drop.age += seconds;
        state.nextDrop += std::lerp(1.5, 9.0, state.gust) * seconds;
        for (; state.nextDrop >= 1; state.nextDrop -= 1, ++state.dropCount)
            state.drops[state.dropCount % state.drops.size()] = {sparkle(int(state.dropCount), 7), 0, std::lerp(0.9, 0.5, state.gust)};
        state.previous = pixels;
    }
    if (mode == LiveMode::DepthOfField && sharpest > 0) {
        // Hold the focus unless another patch is clearly sharper, so even texture does not make it wander.
        if (state.focus) {
            const int x = std::min(int(state.focus->x() * columns), columns - 1);
            const int y = std::min(int(state.focus->y() * rows), rows - 1);
            if (sharpest < 1.2 * tiles[y * columns + x].gradient.manhattanLength()) focusTarget = *state.focus;
        }
        const QPointF last = state.focus.value_or(focusTarget);
        state.focus = last + (focusTarget - last) * approach(0.38, ticks);
    }
    const QRgb ambient = mode == LiveMode::Screen || mode == LiveMode::PanCompass ? sceneAmbient(pixels) : qRgb(2, 1, 4);
    QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
    char *to = out.data();
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        const QPointF p = mode == LiveMode::RainGlass ? layout.place(lamp) : layout.lamps[lamp];
        const int x = std::min(int(p.x() * columns), columns - 1);
        const int y = std::min(int(p.y() * rows), rows - 1);
        const auto &tile = tiles[y * columns + x];
        // The key's own spot on the thumbnail.
        const int cx = qRound(p.x() * 63), cy = qRound(p.y() * 35);
        QRgb color = tile.color;
        switch (mode) {
        case LiveMode::Screen: {
            if (layout.lamps.size() > 4) {
                const QRgb local = keySample(pixels, p);
                color = mix(color, local, 0.48 + 0.50 * colorDistance(local, color) / 255.0);
            }
            float hue, saturation, value;
            QColor(color).getHsvF(&hue, &saturation, &value);
            const double v = value;
            const double contrast = v + 0.8 * v * (1 - v) * (2 * v - 1);
            color = overAmbient(hsv(std::max(0.0f, hue), saturation, contrast), ambient);
            break;
        }
        case LiveMode::RainGlass: {
            // Drops start on the rear strip, run down the key rows with a trail in the picture's colour, and splash on
            // the front strip. Four zones flash in turn instead.
            constexpr double splash = 0.3;
            double light = 0;
            for (size_t i = 0; i < state.drops.size(); ++i) {
                const auto &drop = state.drops[i];
                if (drop.age > drop.fall + splash) continue;
                const double off = std::abs(p.x() - drop.x), head = drop.age / drop.fall;
                double shine;
                if (fourZones) {
                    shine = i % 4 == size_t(lamp) ? std::exp(-drop.age / 0.25) : 0;
                } else if (layout.role(lamp) == LampRole::Front) {
                    const double since = drop.age - drop.fall;
                    shine = since < 0 ? 0 : (1 - since / splash) * std::exp(-std::pow((off - 0.35 * since) / 0.02, 2));
                } else {
                    const double behind = head - p.y();
                    shine = std::exp(-std::pow(off / 0.035, 2)) * (behind < 0 ? std::exp(-std::pow(behind / 0.09, 2)) : std::exp(-behind / 0.22))
                        * std::clamp((drop.fall + splash - drop.age) / splash, 0.0, 1.0);
                }
                light = std::max(light, shine);
            }
            float hue, saturation, value;
            QColor(softColor(pixels, p, 0.20)).getHsvF(&hue, &saturation, &value);
            const QRgb ground = hsv(std::max(0.0f, hue), saturation, 0.20);
            // On a grey picture the drops are pale blue.
            const QRgb water = saturation < 0.15 ? hsv(0.56, 0.45, 1) : hsv(hue, 0.75 * saturation, 1);
            color = mix(ground, water, light);
            break;
        }
        case LiveMode::ScreenEdge:
            color = edgeGlow(state, x, fourZones ? 0.0 : p.y());
            break;
        case LiveMode::SceneCurtain: {
            // Vertical pleats bend at the foot. A curved gold seam reveals the new
            // fabric, with a dark crease and a violet fringe ahead of it.
            const double position = state.curtainFromRight ? 1 - p.x() : p.x();
            const double bend = fourZones ? 0 : 0.10 * (p.y() * p.y() - 0.5);
            const double progress = state.curtain * state.curtain * (3 - 2 * state.curtain);
            const double front = 1.72 * progress - 0.36 - position - bend;
            float clothHue, saturation, value;
            QColor(front < 0 ? state.drapesFrom[x] : state.drapes[x]).getHsvF(&clothHue, &saturation, &value);
            const double pleat = fourZones ? 0 : 0.5 - 0.5 * std::cos(2 * std::numbers::pi * (5 * p.x() + 0.10 * p.y() * p.y()));
            const double hue = clothHue < 0 ? 0.63 : clothHue;
            color = hsv(hue - 0.09 * pleat, saturation,
                        std::min(1.0, 1.45 * value) * (1 - 0.85 * pleat));
            const double fold = std::clamp(1 - std::abs(front + 0.14) / 0.10, 0.0, 1.0);
            const double fringe = std::clamp(1 - std::abs(front + 0.23) / 0.08, 0.0, 1.0);
            const double hem = std::clamp(1 - std::abs(front) / 0.14, 0.0, 1.0);
            color = mix(mix(color, ambient, fold), qRgb(132, 28, 255), fringe);
            color = overAmbient(mix(color, qRgb(255, 226, 118), hem), ambient);
            break;
        }
        case LiveMode::PanCompass: {
            // Bands cross the keyboard with the picture. On a single row, vertical pans run along the strip.
            const QPointF heading = state.direction;
            const double across = p.x() - 0.5;
            const double along = fourZones && std::abs(heading.y()) > std::abs(heading.x())
                ? across * heading.y() : across * heading.x() + (p.y() - 0.5) * heading.y();
            const double phase = PanBands * (along + 0.5) - state.drift;
            const double ridge = std::max(0.0, 1.0 - 3.4 * std::abs(phase - std::round(phase)));
            const double hue = 0.49 + std::atan2(heading.y(), heading.x()) / (2 * std::numbers::pi);
            color = mix(ambient, hsv(hue, 0.94, 1.0), state.strength * ridge);
            break;
        }
        case LiveMode::InkContour: {
            // Cool vertical strokes and pink horizontal strokes on near-black ink.
            auto gradient = tile.gradient;
            if (!fourZones)
                gradient = screenGradient(pixels, std::max(0, cx - 2), std::min(64, cx + 3),
                                          std::max(0, cy - 2), std::min(36, cy + 3));
            const double total = gradient.manhattanLength();
            const QRgb stroke = mix(qRgb(14, 234, 255), qRgb(255, 37, 139), gradient.y() / std::max(1.0, total));
            color = mix(ambient, stroke, std::min(1.0, total / 16.0));
            break;
        }
        case LiveMode::ShadowTheatre: {
            // Map the dark side of a silhouette to cool rim light. The lit side
            // runs from violet through scarlet to amber as local exposure rises.
            const double local = fourZones ? tile.level : boxLevel(pixels, cx - 1, cy - 1, cx + 2, cy + 2);
            const double wide = fourZones ? level : boxLevel(pixels, cx - 8, cy - 5, cx + 9, cy + 6);
            const double contrast = local - wide;
            const double exposure = std::clamp(1.15 * local + 2.65 * contrast, 0.0, 1.0);
            const double rim = fourZones ? 0.0 : std::clamp((-contrast - 0.06) * 3.4, 0.0, 1.0);
            const QRgb shade = mix(qRgb(3, 1, 8), qRgb(96, 9, 230), std::min(1.0, exposure * 3));
            const QRgb fire = mix(qRgb(255, 21, 55), qRgb(255, 200, 44),
                                  std::clamp((exposure - 0.55) / 0.45, 0.0, 1.0));
            color = mix(shade, fire, std::clamp((exposure - 0.32) / 0.28, 0.0, 1.0));
            color = mix(color, qRgb(0, 222, 255), rim);
            break;
        }
        case LiveMode::DepthOfField: {
            // Rack focus towards the sharpest patch: the keys in focus show what is there in full colour,
            // the rest a dim blur of the scene.
            const QPointF offset = p - state.focus.value_or(p);
            const double distance = 20.0 * offset.x() * offset.x() + 4.0 * offset.y() * offset.y();
            const double focus = std::exp(-distance) * std::min(1.0, sharpest / 28.0);
            float hue, saturation, value;
            QColor(fourZones ? tile.color : keySample(pixels, p)).getHsvF(&hue, &saturation, &value);
            const QRgb sharp = hsv(std::max(0.0f, hue), saturation, std::sqrt(value));
            color = mix(mix(qRgb(3, 3, 12), tile.color, 0.10), sharp, focus);
            break;
        }
        default: break;  // Embers and glass paint whole tiles.
        }
        if (mode == LiveMode::Screen)
            color = paletteColor(color, p, paletteTurns);
        else if (paletteTurns) {
            // Rotate each designed palette together, keeping its hue intervals and neutral highlights.
            float hue, saturation, value;
            QColor(color).getHsvF(&hue, &saturation, &value);
            color = hsv(std::max(0.0f, hue) + *paletteTurns, saturation, value);
        }
        to = writeRgb(to, color);
    }
    *to = '\n';
    return out;
}

// The lamps without a key that lie beyond all the keys, on the rear or on the front side.
static QVector<int> stripLamps(const LampLayout &layout, bool front) {
    if (layout.keys.size() != layout.lamps.size()) return {};
    double top = 2, bottom = -1;  // normalised y of the highest and the lowest key lamp
    for (int i = 0; i < layout.lamps.size(); ++i)
        if (layout.keys[i]) top = std::min(top, layout.lamps[i].y()), bottom = std::max(bottom, layout.lamps[i].y());
    QVector<int> out;
    if (bottom < 0) return out;  // no key lamps at all
    for (int i = 0; i < layout.lamps.size(); ++i)
        if (!layout.keys[i] && (front ? layout.lamps[i].y() > bottom : layout.lamps[i].y() < top)) out << i;
    return out;
}

QVector<int> rearStripLamps(const LampLayout &layout) { return stripLamps(layout, false); }
QVector<int> frontStripLamps(const LampLayout &layout) { return stripLamps(layout, true); }

QHash<int, QRgb> rearOnlyOverlay(const LampLayout &layout, QRgb letters, QRgb wasd) {
    const QVector<int> rear = rearStripLamps(layout);
    if (rear.isEmpty()) return {};
    QHash<int, QRgb> out;
    for (int i = 0; i < layout.lamps.size(); ++i) {
        if (rear.contains(i)) continue;
        const int usage = layout.keys[i];  // HID keyboard page: 0x04 A … 0x1D Z
        const bool isWasd = usage == 0x1A || usage == 0x04 || usage == 0x16 || usage == 0x07;
        out.insert(i, isWasd ? wasd : usage >= 0x04 && usage <= 0x1D ? letters : qRgb(0, 0, 0));
    }
    return out;
}

static double brightness(QRgb color) { return std::max({qRed(color), qGreen(color), qBlue(color)}) / 255.0; }

void limitFlashes(QByteArray &frame, FlashHistory &history, double seconds) {
    constexpr double flashRise = 0.25;
    auto colors = frameColors(frame);
    if (colors.isEmpty()) return;
    const int lamps = colors.size();
    for (double &flash : history.flashes) flash += seconds;
    double level = 0;
    for (int i = 0; i < lamps; ++i) level += brightness(colors[i]) / lamps;
    history.held = false;
    // The fourth flash within a second stays just below what counts as one.
    if (!history.raised && history.flashes.back() < 1 && history.shown.size() == lamps) {
        double before = 0, rise = 0;
        for (int i = 0; i < lamps; ++i) {
            before += brightness(history.shown[i]) / lamps;
            rise += std::max(0.0, brightness(colors[i]) - brightness(history.shown[i])) / lamps;
        }
        const double allowed = std::max(0.0, history.low + 0.95 * flashRise - before);
        if (rise > allowed && level > before) {
            for (int i = 0; i < lamps; ++i) colors[i] = mix(history.shown[i], colors[i], allowed / rise);
            level = 0;
            for (int i = 0; i < lamps; ++i) level += brightness(colors[i]) / lamps;
            history.held = true;
            char *to = frame.data();
            for (QRgb color : std::as_const(colors)) to = writeRgb(to, color);
        }
    }
    // A flash: the mean brightness went up by a quarter; the next one counts after it went down by as much.
    if (history.raised) {
        history.high = std::max(history.high, level);
        if (level < history.high - flashRise) history.raised = false, history.low = level;
    } else {
        history.low = std::min(history.low, level);
        if (level >= history.low + flashRise) {
            history.raised = true;
            history.high = level;
            history.flashes = {0, history.flashes[0], history.flashes[1]};
        }
    }
    history.shown = std::move(colors);
}

void scaleFrame(const QByteArray &frame, int brightness, int full, QByteArray &out) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    static constexpr char digits[] = "0123456789abcdef";
    const qsizetype n = frame.endsWith('\n') ? frame.size() - 1 : frame.size();
    out.resize(n + 1);
    char *to = out.data();
    for (qsizetype i = 0; i + 1 < n; i += 2) {
        const int hi = nibble(frame[i]), lo = nibble(frame[i + 1]);
        if (hi < 0 || lo < 0) { out.clear(); return; }
        const int value = ((hi << 4 | lo) * brightness + full / 2) / full;
        to[i] = digits[value >> 4];
        to[i + 1] = digits[value & 15];
    }
    if (n % 2) { out.clear(); return; }
    to[n] = '\n';
}

void overlay(QByteArray &frame, const QHash<int, QRgb> &colors) {
    for (auto it = colors.cbegin(); it != colors.cend(); ++it) {
        if (it.key() < 0 || (it.key() + 1) * 6 > frame.size() - 1) continue;
        writeRgb(frame.data() + it.key() * 6, it.value());
    }
}

QVector<QRgb> frameColors(const QByteArray &frame) {
    QVector<QRgb> out;
    for (qsizetype i = 0; i + 6 <= frame.size(); i += 6) {
        bool ok;
        const uint rgb = frame.mid(i, 6).toUInt(&ok, 16);
        if (!ok) break;
        out.append(0xff000000 | rgb);
    }
    return out;
}

} // namespace lighting
