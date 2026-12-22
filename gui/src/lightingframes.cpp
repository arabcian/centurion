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

constexpr double FadeSeconds = 0.3;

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

static QRgb mix(QRgb a, QRgb b, double weight);

// Rotate the finished effect so its contours, accents and LED drive level survive.
// Bright whites (saturation under 0.30, value over 0.75) are highlights and stay white, with a soft
// transition around them; darker neutral inputs get a visible tint.
static QRgb paletteColor(QRgb color, const QPointF &point, std::optional<double> turns) {
    if (!turns) return color;
    float hue, saturation, value;
    QColor(color).getHsvF(&hue, &saturation, &value);
    const double white = std::clamp((0.45 - saturation) / 0.15, 0.0, 1.0) * std::clamp((value - 0.60) / 0.15, 0.0, 1.0);
    // Spread a uniform scene across the keyboard.
    const double offset = 0.42 * point.x() + 0.12 * point.y();
    return mix(hsv(*turns + std::max(0.0f, hue) + offset, 0.62 + 0.38 * saturation, value), color, white);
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

template <int Samples>
using Spectrum = std::array<std::complex<double>, Samples>;

// The windowed spectrum of `Samples` samples of one channel, starting at `from` (samples before the data count as silence).
template <int Samples>
static Spectrum<Samples> transform(const QByteArray &pcm, int from, int channel) {
    static const auto window = [] {
        std::array<double, Samples> values{};
        for (int i = 0; i < Samples; ++i)
            values[i] = 0.5 * (1.0 - std::cos(2.0 * std::numbers::pi * i / (Samples - 1)));
        return values;
    }();
    // The twiddle factors of each stage: those of the stage of length `len` start at len / 2 - 1. Built by the
    // same repeated rotation the butterflies applied before, so the spectrum stays the same to the last bit.
    static const auto twiddles = [] {
        std::array<std::complex<double>, Samples - 1> values;
        for (int len = 2; len <= Samples; len *= 2) {
            const auto rotation = std::polar(1.0, -2.0 * std::numbers::pi / len);
            std::complex<double> phase = 1;
            for (int k = 0; k < len / 2; ++k) {
                values[len / 2 - 1 + k] = phase;
                phase *= rotation;
            }
        }
        return values;
    }();
    Spectrum<Samples> spectrum{};
    for (int i = 0, j = 0; i < Samples; ++i) {
        if (from + i >= 0)
            spectrum[j] = qFromLittleEndian<qint16>(pcm.constData() + (from + i) * AudioSampleBytes + channel * sizeof(qint16)) / 32768.0 * window[i];
        for (int bit = Samples / 2; bit; bit >>= 1) {
            j ^= bit;
            if (j & bit) break;
        }
    }
    for (int len = 2; len <= Samples; len *= 2) {
        const auto *phase = &twiddles[len / 2 - 1];
        for (int start = 0; start < Samples; start += len) {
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

// How strongly each note of the scale sounds. Neighbouring notes of the middle octave are 15 Hz apart, so this
// looks at 85 ms; the short window of the other effects would blend a chord into notes nobody played.
static std::array<double, 12> notePowers(const QByteArray &pcm, int samples) {
    constexpr int Window = 4096;
    constexpr int first = 120 * Window / AudioRate, last = 4030 * Window / AudioRate;
    std::array<double, 12> pitches{};
    for (int channel = 0; channel < AudioChannels; ++channel) {
        const auto spectrum = transform<Window>(pcm, samples - Window, channel);
        for (int bin = first; bin <= last; ++bin) {
            const double peak = std::abs(spectrum[bin]);
            const double left = std::abs(spectrum[bin - 1]), right = std::abs(spectrum[bin + 1]);
            if (peak < 0.36 * Window / AudioSamples || peak <= left || peak < right) continue;
            const double frequency = (bin + 0.5 * (right - left) / (2 * peak - right - left)) * AudioRate / Window;
            const long midi = std::lround(69 + 12 * std::log2(frequency / 440));
            if (midi < 48) continue; // below C3 even this window runs neighbouring notes together
            pitches[midi % 12] = std::max(pitches[midi % 12], std::min(1.0, peak * 6 / Window));
        }
    }
    return pitches;
}

static bool rhythmMode(LiveMode mode) {
    return mode == LiveMode::CrossEcho || mode == LiveMode::VinylGroove || mode == LiveMode::Pendulum
        || mode == LiveMode::ChordGarden || mode == LiveMode::RhythmWeave;
}

// The beat length (in ticks) that the distances between the latest strikes agree on best. Kicks on every second beat fit
// one beat as well as two: the search covers a single octave (86 .. 176 beats per minute), so neither half nor double
// the tempo competes. Nothing while there are too few strikes, or they fit no tempo.
static std::optional<double> beatLength(const AudioLevels &state) {
    constexpr double shortest = 6.8, longest = 14.0, longestDistance = 90, tolerance = 0.9;
    if (state.strikeCount < 4) return {};
    const auto fit = [&](double period) {
        double score = 0, pairs = 0, beats = 0, length = 0;
        for (int a = 0; a < state.strikeCount; ++a) {
            for (int b = a + 1; b < state.strikeCount; ++b) {
                const double distance = state.strikes[b].at - state.strikes[a].at;
                if (distance > longestDistance) break;
                const double count = std::round(distance / period);
                const double off = (distance - count * period) / tolerance;
                const double share = state.strikes[a].weight * state.strikes[b].weight;
                const double weight = count > 0 ? share * std::exp(-off * off) : 0;
                score += weight;
                pairs += share;
                // Least squares over the pairs that fit: long distances tell the length most exactly.
                length += weight * count * distance;
                beats += weight * count * count;
            }
        }
        return std::pair{pairs > 0 ? score / pairs : 0, beats > 0 ? length / beats : period};
    };
    std::pair<double, double> best{0, 0};
    for (double period = shortest; period <= longest; period *= 1.01)
        // Eighth notes at a slow tempo pull the length out of the octave: they are no beat.
        if (const auto found = fit(period); found.second >= shortest && found.second <= longest) best = std::max(best, found);
    if (best.first < 0.5) return {};
    return fit(best.second).second;
}

// Keeps the beat grid: kicks on it confirm and correct it, a missing one is filled in where the grid expects it,
// and after three in a row without a kick the grid is given up.
static void updateBeat(AudioLevels &state, double power) {
    const double now = state.clock;
    state.beat = false;
    const auto strike = [&](double strength) {
        state.measureSlot = now - state.lastBeat > 48 ? 0 : (state.measureSlot + 1) % 4;
        state.beat = state.counted = true;
        state.beatPower = strength;
        state.lastBeat = now;
    };
    if (state.hit) {
        const double since = now - state.grid;
        const double off = since > state.period / 2 ? since - state.period : since;
        if (state.confidence > 0 && std::abs(off) <= std::max(1.4, 0.18 * state.period)) {
            state.confidence = std::min(1.0, state.confidence + 0.2);
            state.missed = 0;
            if (off < 0) {
                state.grid += state.period;  // just before its time: this is the beat
                strike(power);
            } else if (!state.counted) {
                strike(power);
            } else {
                state.beatPower = std::max(state.beatPower, power);  // the grid was a moment ahead of the kick
            }
            state.grid += 0.4 * off;
        } else if ((state.confidence -= 0.15) < 0.5) {
            // Not sure enough to call this kick off the beat: the grid starts from it.
            if (now - state.lastBeat >= 4) strike(power);
            state.confidence = 0.2;
            state.missed = 0;
            state.grid = now;
        }
    }
    if (state.confidence > 0 && now >= state.grid + state.period) {
        state.grid += state.period;
        state.counted = false;
        if (++state.missed > 3) state.confidence = 0;
        else if (state.confidence >= 0.5) strike(0.8 * state.beatPower);
    }
}

// `bass`: the linear amplitude below 250 Hz. A kick is a rise of it that compares with the recent strong ones, so a loud
// steady bass line under the drum does not hide it; the other groups are compared with their own average level.
static void updateRhythm(AudioLevels &state, const std::array<double, 4> &levels, double bass,
                         const std::array<double, 12> &pitches, double ticks) {
    const double now = state.clock;
    state.hit = false;
    double marked = 0;  // a kick marks a beat clearly, a snare (or a loud cymbal) less so
    const double rise = std::max(0.0, bass - state.bassFloor);
    state.bassRise = std::max(rise, state.bassRise * std::pow(0.5, ticks * EffectTick / 2.0));
    state.bassFloor = std::min(bass, std::lerp(state.bassFloor, bass, approach(0.35, ticks)));
    for (size_t i = 0; i < levels.size(); ++i) {
        state.onsets[i] *= decay(0.78, ticks);
        const bool struck = i == 0 ? rise > 0.4 * state.bassRise : levels[i] > state.baseline[i] * 1.5 + 0.035;
        if (levels[i] > 0.055 && struck) {
            const bool ready = now - state.lastOnset[i] >= 4 || !state.onsetSeen[i];
            if (ready) {
                state.hit |= i == 0;
                if (i == 0) marked = 1;
                else if (i == 2) marked = std::max(marked, 0.4);
                state.onsetSeen[i] = true;
                state.lastOnset[i] = now;
                state.onsets[i] = levels[i];
                if (i == 2) state.snarePower = levels[i];
            }
        }
        state.baseline[i] = std::lerp(state.baseline[i], levels[i], approach(0.18, ticks));
    }
    // A kick and a snare together are one strike.
    const double since = state.strikeCount ? now - state.strikes[state.strikeCount - 1].at : 1000;
    if (marked > 0 && since > 2) {
        if (since > 48) state.strikeCount = 0;  // a new piece
        if (state.strikeCount == int(state.strikes.size())) {
            std::move(state.strikes.begin() + 1, state.strikes.end(), state.strikes.begin());
            --state.strikeCount;
        }
        state.strikes[state.strikeCount++] = {now, marked};
        if (const auto length = beatLength(state)) state.period = std::abs(*length / state.period - 1) < 0.08
            ? std::lerp(state.period, *length, 0.35) : *length;
    }
    updateBeat(state, levels[0]);
    for (size_t i = 0; i < pitches.size(); ++i)
        state.notes[i] = std::lerp(state.notes[i], pitches[i], approach(pitches[i] > state.notes[i] ? 0.45 : 0.1, ticks));
    // Chord garden scales the notes to the loudest recent one, so a quiet chord grows full stems.
    const double strongest = *std::max_element(state.notes.begin(), state.notes.end());
    state.noteReference = std::max(strongest, state.noteReference * std::pow(0.5, ticks * EffectTick / 2.0));
    // The root is the note whose fifth and third sound with it best; another one takes over when it is clearly better.
    const auto fits = [&](int root) {
        const auto note = [&](int steps) { return state.notes[(root + steps) % 12]; };
        return note(0) + 0.8 * note(7) + 0.6 * std::max(note(3), note(4));
    };
    for (int root = 0; root < 12; ++root)
        if (fits(root) > 1.15 * fits(state.root)) state.root = root;
    const double turn = state.root / 12.0 - state.rootHue;
    state.rootHue += (turn - std::round(turn)) * approach(0.25, ticks);
    const auto sounding = std::count_if(state.notes.begin(), state.notes.end(),
                                        [&](double note) { return note > std::max(0.03, 0.3 * state.noteReference); });
    state.chord = std::lerp(state.chord, sounding >= 3 ? 1.0 : 0.0, approach(0.15, ticks));
}

// The beat's own light: full when it falls, gone after half a second.
static double beatPulse(const AudioLevels &state) {
    return std::min(1.0, 1.3 * state.beatPower) * std::exp(-(state.clock - state.lastBeat) / 6);
}

static QRgb rhythmColor(LiveMode mode, const QPointF &point, LampRole role, const AudioLevels &state, bool zoned) {
    const double x = point.x(), y = point.y();
    const double beatAge = state.clock - state.lastBeat;
    const auto beam = [](double distance, double width) { return std::exp(-std::pow(distance / width, 2)); };
    constexpr double turn = 2 * std::numbers::pi;
    switch (mode) {
    case LiveMode::CrossEcho: {
        // Kicks run from left to right and snares from right to left, each with three fading echoes behind it. Where they
        // meet, white sparks fly to both sides. A wave that has crossed the keys comes back along the rear strip.
        constexpr double crossing = 9, echoGap = 0.16;
        const double kick = beatAge / crossing, snare = (state.clock - state.lastOnset[2]) / crossing;
        const double snarePower = state.onsetSeen[2] ? std::min(1.0, 1.3 * state.snarePower) : 0;
        const double kickPower = std::min(1.0, 1.3 * state.beatPower);
        const auto wave = [&](double front, double at, double power) {
            double light = 0;
            for (int echo = 0; echo < (zoned ? 1 : 4); ++echo)
                light = std::max(light, std::pow(0.55, echo) * beam(at - front + echo * echoGap, zoned ? 0.18 : 0.055));
            if (role == LampRole::Rear) light = std::max(light, 0.8 * beam(2 - front - at, 0.12));
            return power * light * std::clamp(2.2 - front, 0.0, 1.0);
        };
        const double bass = wave(kick, x, kickPower), drum = wave(snare, 1 - x, snarePower);
        // The fronts met this many crossings ago, half way between where they are now.
        const double since = (kick + snare - 1) / 2, meeting = (kick + 1 - snare) / 2;
        const double spark = since >= 0 && since < 0.55 && meeting > 0 && meeting < 1
            ? std::min(kickPower, snarePower) * (1 - since / 0.55) * beam(std::abs(x - meeting) - 0.5 * since, zoned ? 0.15 : 0.05) : 0;
        return add(add(hsv(0.02 + 0.10 * x + state.onsets[1] * 0.09, 0.94, bass), hsv(0.54 + 0.22 * (1 - x), 0.95, drum)), hsv(0, 0, spark));
    }
    case LiveMode::VinylGroove: {
        // A dark record with three grooves and a sheen that turns with it; the needle's light goes round once a
        // measure, leaping ahead on the beat. The strips are the record's rim, four zones a row of it.
        const double angle = zoned ? 0.75 * x : role == LampRole::Rear ? 0.5 + 0.5 * x : role == LampRole::Front ? 0.5 - 0.5 * x
            : std::atan2(y - 0.5, x - 0.5) / turn;
        const double radius = std::hypot(2 * x - 1, 2 * y - 1) / std::numbers::sqrt2;
        const double beat = std::floor(state.swing), part = state.swing - beat;
        const double head = (beat + 1 - std::pow(1 - part, 1.8)) / 4;
        const double behind = head - angle - std::floor(head - angle);
        const double pulse = beatPulse(state);
        const double needle = std::max(0.6 * state.presence, pulse) * std::exp(-behind / 0.16) * std::clamp((0.35 - behind) / 0.05, 0.0, 1.0)
            * (role == LampRole::Key && !zoned ? std::min(1.0, 0.5 + radius) : 1.0);
        const double sheen = std::pow(std::abs(std::cos(turn * (angle - state.swing / 4) / 2)), 12);
        const double groove = 0.09 + 0.09 * (0.5 + 0.5 * std::cos(turn * 3 * radius)) + 0.16 * sheen;
        return over(hsv(0.10 - 0.25 * behind + 0.1 * state.onsets[2], 0.95 - 0.5 * pulse * std::exp(-behind / 0.04), needle),
                    hsv(0.64 + 0.12 * radius, 0.75, state.presence * groove), 0.6);
    }
    case LiveMode::Pendulum: {
        // A rod swings from above the keys; its end is at the turning points on the beat. It stays visible between
        // beats and leaves a trail. On the front strip the end ticks where it turns.
        const double width = zoned ? 0.22 : 0.09, reach = zoned ? 1 : (y + 0.35) / 1.35;
        double light = 0;
        for (int step = 0; step < 6; ++step) {
            const double end = 0.44 * std::cos(std::numbers::pi * (state.swing - step * 0.7 / state.period));
            light = std::max(light, std::pow(0.6, step) * beam(x - 0.5 - end * reach, width));
        }
        const double pulse = beatPulse(state);
        if (role == LampRole::Front) light = std::max(light, pulse * beam(x - 0.5 - 0.44 * std::cos(std::numbers::pi * std::round(state.swing)), 0.16));
        const double level = std::max(0.45 * state.presence, pulse) * (0.6 + 0.4 * reach);
        return hsv(0.48 + 0.25 * x, 0.9 - 0.3 * pulse * light, level * light);
    }
    case LiveMode::ChordGarden: {
        int note = std::min(11, int(12 * x));
        if (zoned) {
            const auto first = state.notes.begin() + 3 * std::min(3, int(4 * x));
            note = int(std::max_element(first, first + 3) - state.notes.begin());
        }
        // Twelve stems, one per note, each with a blossom in the complementary colour. The notes of a chord lean towards
        // the colour of its root, which the strips show.
        const double reference = std::max(state.noteReference, 0.08);
        if (role != LampRole::Key)
            return hsv(state.rootHue, 0.95, 0.8 * std::sqrt(std::min(1.0, state.notes[state.root] / reference)));
        const double height = 0.9 * std::sqrt(std::min(1.0, state.notes[note] / reference));
        const double away = state.rootHue - note / 12.0;
        const double hue = note / 12.0 + 0.6 * state.chord * (away - std::round(away)) + 0.08 * (1 - y);
        if (zoned) return hsv(hue, 0.95, height / 0.9);
        const double stem = std::clamp((height - (1 - y)) * 8 + 0.5, 0.0, 1.0) * std::min(1.0, 5 * height);
        const double blossom = height > 0.15 ? std::clamp(1.7 - std::abs(1 - y - height) / 0.1, 0.0, 1.0) : 0;
        return mix(hsv(hue, 0.95, stem * (0.45 + 0.35 * (1 - y))), hsv(hue + 0.5, 0.7, 1), blossom);
    }
    case LiveMode::RhythmWeave: {
        // A step sequencer: bass on the two bottom rows, the snare on the middle ones, treble at the top (four zones are
        // the four beats). A struck step jumps up two keys wide and fades; one that comes back every measure turns gold.
        const double position = x * 16 - 0.5;
        const size_t own = role == LampRole::Front ? 0 : role == LampRole::Rear ? 2 : y > 0.7 ? 0 : y > 0.3 ? 1 : 2;
        QRgb color = qRgb(0, 0, 0);
        double strongest = 0;
        for (size_t row = zoned ? 0 : own; row < (zoned ? 3 : own + 1); ++row) {
            for (size_t index = 0; index < 16; ++index) {
                const auto &step = state.steps[row][index];
                const double age = state.clock - step.at, measures = age / (4 * state.period);
                const double away = std::abs(position - double(index)), width = 0.5 + 0.7 * std::exp(-age / 4);
                const double cover = zoned ? double(index / 4 == size_t(std::min(3, int(4 * x)))) : std::clamp(3 * (width - away) + 0.5, 0.0, 1.0);
                const double light = cover * step.power * (0.4 + 0.6 * std::exp(-age / 5)) * std::clamp(4 * (1.6 - measures), 0.0, 1.0);
                if (light <= strongest) continue;
                strongest = light;
                const double gold = std::clamp((step.repeats - 1) / 3.0, 0.0, 1.0);
                color = mix(hsv(std::array{0.93, 0.76, 0.52}[row], 0.92, light), hsv(0.12, 0.9, light), gold);
            }
        }
        const double playhead = 4 * (state.measureSlot + std::min(beatAge / state.period, 0.99));
        const double line = zoned ? double(int(playhead / 4) == std::min(3, int(4 * x))) : beam(position - playhead, 0.7);
        return add(color, hsv(0.55, 0.25, 0.35 * state.presence * line));
    }
    default:
        return qRgb(0, 0, 0);
    }
}

QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal, AudioLevels *levels, LiveMode mode, std::optional<double> paletteTurns) {
    // About half an octave per band, each at least one FFT bin wide.
    constexpr std::array edges{35, 80, 125, 175, 250, 350, 500, 700, 1000, 1400, 2000, 2800, 4000, 5600, 8000, 11300, 16000};
    std::array<double, AudioBands> bands{};
    static_assert(edges.size() - 1 == AudioBands);
    std::array<double, AudioChannels> channelPower{};
    std::array<double, 12> pitches{};
    const int samples = int(pcm.size() / AudioSampleBytes);
    if (samples >= AudioSamples) {
        if (mode == LiveMode::ChordGarden) pitches = notePowers(pcm, samples);
        // Windows half a window apart cover everything since the previous frame, so a short hit between two frames
        // is not missed; each band shows its loudest window.
        constexpr int hop = AudioSamples / 2;
        const int fresh = levels ? levels->fresh : 0;
        const int windows = 1 + std::clamp((fresh - 1) / hop, 0, (samples - AudioSamples) / hop);
        for (int window = 0; window < windows; ++window) {
            std::array<double, AudioBands> heard{};
            // Combine the channel powers after the FFT so out-of-phase stereo
            // content stays visible and panning does not change the band.
            for (int channel = 0; channel < AudioChannels; ++channel) {
                const auto spectrum = transform<AudioSamples>(pcm, samples - AudioSamples - window * hop, channel);
                double total = 0;
                for (size_t band = 0; band < bands.size(); ++band) {
                    const int first = (edges[band] * AudioSamples + AudioRate - 1) / AudioRate;
                    const int end = (edges[band + 1] * AudioSamples + AudioRate - 1) / AudioRate;
                    double power = 0;
                    for (int bin = first; bin < end; ++bin) power += std::norm(spectrum[bin]);
                    total += power;
                    heard[band] += power / AudioChannels;
                }
                channelPower[channel] = std::max(channelPower[channel], total);
            }
            for (size_t band = 0; band < bands.size(); ++band) bands[band] = std::max(bands[band], heard[band]);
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
    // The equalizer draws one bar per band. Zone keyboards and the other effects use four
    // groups: bass, low mids, high mids and treble.
    const bool zoned = layout.lamps.size() == 4;
    const int columns = mode == LiveMode::Audio && !zoned ? AudioBands : 4;
    AudioLevels transient;
    AudioLevels &state = levels ? *levels : transient;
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
        brightness[column] = lit(energy[column]);
        if (levels) {
            // Fast attack, slow release: a beat fades over about half a second instead of
            // flickering off on the next frame.
            brightness[column] = levels->bands[column] = std::max(brightness[column], levels->bands[column] * decay(0.8, ticks));
        }
    }
    // A peak cap falls with gravity (0.8 s from the top); a bar that catches it throws it up a little, less so near the top.
    constexpr double gravity = 2.2;
    const double seconds = ticks * EffectTick;
    for (int column = 0; column < columns; ++column) {
        double &peak = state.peaks[column], &speed = state.peakSpeed[column];
        peak -= speed * seconds + 0.5 * gravity * seconds * seconds;
        speed += gravity * seconds;
        if (brightness[column] >= peak) {
            peak = brightness[column];
            speed = 0.7 * peak - 0.35;
        }
    }
    std::array<double, 4> group{}, raw{};
    for (int band = 0; band < AudioBands; ++band) group[band / 4] += bands[band];
    for (size_t i = 0; i < raw.size(); ++i) raw[i] = lit(group[i]);
    updateRhythm(state, raw, std::sqrt(group[0]) * 6.0 / AudioSamples, pitches, ticks);
    if (rhythmMode(mode)) {
        state.presence = std::lerp(state.presence, loudest > 0 ? 1.0 : 0.0, 1 - std::exp(-ticks * EffectTick / (loudest > 0 ? 0.25 : 0.8)));
        const bool sure = state.confidence > 0;
        state.swing += ticks / (sure ? state.period : 1 / EffectTick);
        if (sure) {
            // Glide onto the grid instead of jumping to it.
            const double off = (state.clock - state.grid) / state.period - state.swing;
            state.swing += (off - std::round(off)) * approach(0.35, ticks);
        }
        state.swing = std::fmod(state.swing + 4, 4.0);
        if (mode == LiveMode::RhythmWeave) {
            const double phase = std::min(1.0, (state.clock - state.lastBeat) / state.period);
            const size_t index = (state.measureSlot * 4 + size_t(std::lround(phase * 4))) % 16;
            for (size_t row = 0; row < 3; ++row) {
                const size_t band = row ? row + 1 : 0;
                if (!(state.onsetSeen[band] && state.lastOnset[band] == state.clock) && !(row == 0 && state.beat)) continue;
                auto &step = state.steps[row][index];
                const double measures = (state.clock - step.at) / (4 * state.period);
                if (measures > 0.5) step.repeats = measures < 1.5 ? step.repeats + 1 : 1;
                step.at = state.clock;
                step.power = std::min(1.0, 1.5 * std::max(raw[band], row == 0 ? state.beatPower : 0.0));
            }
        }
    } else if (mode == LiveMode::SpiralRainbow) {
        const double loud = std::accumulate(brightness.begin(), brightness.begin() + columns, 0.0) / columns;
        state.sway = std::lerp(state.sway, brightness[0], 1 - std::exp(-seconds / 0.2));
        // A kick pushes the turn for 0.4 s.
        const double push = 0.6 * std::max(0.0, 1 - (state.clock - state.lastBeat) / 8);
        state.spin = std::fmod(state.spin + (0.002 + 0.028 * loud) * (1 + push) * ticks, 1.0);
    } else if (mode == LiveMode::BassBloom) {
        for (double &age : state.ringAge) age += seconds;
        if (state.hit) {
            state.ringAge = {0, state.ringAge[0], state.ringAge[1]};
            state.ringPower = {std::min(1.0, 1.2 * raw[0]), state.ringPower[0], state.ringPower[1]};
        }
    } else if (mode == LiveMode::SoundLoom) {
        const std::array<double, 4> row{lit(energy[0]), lit(energy[1] + energy[2]), lit(energy[3]),
                                        state.hue + 0.21 * (brightness[3] - brightness[0])};
        auto &history = state.history;
        state.loomTicks += ticks;
        if (state.loomTicks >= 1) {
            // One row per tick: the threads scroll at the same speed at any frame rate.
            const auto steps = std::min(size_t(state.loomTicks), history.size());
            state.loomTicks -= std::floor(state.loomTicks);
            std::move_backward(history.begin(), history.end() - steps, history.end());
            std::fill_n(history.begin(), steps, row);
        } else {
            // Between ticks the newest row keeps the loudest moment and the latest hue.
            for (size_t band = 0; band < 3; ++band) history.front()[band] = std::max(history.front()[band], row[band]);
            history.front()[3] = row[3];
        }
    } else if (mode == LiveMode::StereoWings) {
        for (int ch = 0; ch < AudioChannels; ++ch)
            state.stereo[ch] = std::max(lit(channelPower[ch]), state.stereo[ch] * decay(0.84, ticks));
        // A wing is a light spring (3 Hz, a little under critical damping): it opens on a hit, sways and folds. Small
        // steps keep it the same at every frame rate.
        constexpr double pull = 2 * std::numbers::pi * 3, damping = 0.55, step = 0.0025;
        for (state.wingTime += ticks * EffectTick; state.wingTime >= step; state.wingTime -= step) {
            for (int ch = 0; ch < AudioChannels; ++ch) {
                state.wingSpeed[ch] += (pull * pull * (state.stereo[ch] - state.wing[ch]) - 2 * damping * pull * state.wingSpeed[ch]) * step;
                state.wing[ch] = std::max(0.0, state.wing[ch] + state.wingSpeed[ch] * step);
            }
        }
    }
    QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
    char *to = out.data();
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        const QPointF point = layout.place(lamp);
        QRgb color;
        // The hue the effect paints at this key. A key it leaves dark glows in the complement.
        double hue;
        if (rhythmMode(mode)) {
            color = rhythmColor(mode, point, layout.role(lamp), state, zoned);
            // The sustained harmonic layer stays visible between percussion hits, under the
            // accents. Pitch distribution sets the ribbon height; treble bends its complementary rim.
            if (mode == LiveMode::CrossEcho) {
                const double mids = brightness[1], air = brightness[3];
                const double wave = 0.5 + 0.38 * std::sin(6.28 * (point.x() + state.hue) + 2 * air);
                const double distance = zoned ? point.x() - mids : point.y() - wave;
                const double ribbon = std::exp(-18 * distance * distance) * std::min(1.0, 0.7 * mids + 0.45 * air);
                color = over(color, hsv(0.65 + 0.26 * point.x() - 0.35 * air, 0.92, 0.6 * ribbon), 0.6);
            }
            // A soft phrase can continue after the last detected beat. Spread its
            // actual spectral energy across neighboring keys while the accents rest.
            const double bandPosition = point.x() * 3;
            const int band = int(bandPosition);
            const double local = std::lerp(brightness[band], brightness[std::min(3, band + 1)], bandPosition - band);
            // Effects with a figure of their own keep it low, and lower still right after a beat.
            const bool figure = mode != LiveMode::ChordGarden;
            const double share = figure ? 0.32 * (1 - 0.8 * std::exp(-(state.clock - state.lastBeat) / 8)) : 0.6;
            const double bed = share * local * std::exp(-1.5 * local);
            hue = state.hue + 0.65 * point.x();
            color = over(color, hsv(hue, 0.86, bed));
            // Treble is the dust on the record.
            if (mode == LiveMode::VinylGroove && layout.role(lamp) == LampRole::Key && sparkle(lamp, unsigned(state.clock)) < 0.08 * brightness[3])
                color = add(color, hsv(0.12, 0.3, 0.8 * brightness[3]));
        } else if (mode == LiveMode::SpiralRainbow) {
            const double x = point.x() - 0.5, y = (point.y() - 0.5) / layout.placeAspect();
            const double phase = std::atan2(y, x) / (2 * std::numbers::pi)
                + std::hypot(x, y) * (1.4 + 0.4 * state.sway) - state.spin;
            const double ridge = 0.5 + 0.5 * std::cos(4 * std::numbers::pi * phase);
            const double power = *std::max_element(brightness.begin(), brightness.begin() + columns);
            hue = phase + state.hue + brightness[2] * 0.22;
            color = hsv(hue, 0.98 - brightness[3] * ridge * 0.45, power * (0.13 + 0.87 * ridge));
        } else if (mode == LiveMode::SoundLoom) {
            // The last 1.6 s of bass, mids and treble scroll from left to right as three threads in triadic
            // colours, woven over and under each other; a key takes the colour of the strongest thread over it,
            // so the colours never mix to grey. A sample keeps its colour as it travels. Four zones show half
            // the time, and each strip continues the thread next to it.
            const auto &history = state.history;
            const double age = point.x() * (zoned ? 15 : history.size() - 1);
            const size_t i = size_t(age);
            const auto &next = history[std::min(i + 1, history.size() - 1)];
            color = qRgb(0, 0, 0);
            hue = history[i][3] + std::lround(2 * (1 - point.y())) / 3.0;
            double strongest = 0;
            const double wave = 2 * std::numbers::pi * (age - state.clock) / 16;
            std::array<double, 3> threads{};
            for (size_t band = 0; band < 3; ++band) {
                const double distance = point.y() - (0.72 - 0.22 * band) - (band == 1 ? -0.16 : 0.16) * std::sin(wave);
                const double cover = zoned ? 1.0
                    : layout.role(lamp) == LampRole::Key ? std::exp(-std::pow(distance / 0.13, 2))
                    : double(band == (layout.role(lamp) == LampRole::Rear ? 2 : 0));
                threads[band] = cover * std::lerp(history[i][band], next[band], age - i);
            }
            // Where the middle thread crosses another, they take turns at lying on top; the lower one is dimmed.
            if (!zoned) {
                const double outer = std::max(threads[0], threads[2]);
                const double shade = 0.65 * std::min(1.0, 3 * std::min(threads[1], outer));
                if (std::cos(wave) > 0) threads[0] *= 1 - shade, threads[2] *= 1 - shade;
                else threads[1] *= 1 - shade;
            }
            for (size_t band = 0; band < 3; ++band) {
                const double strength = threads[band];
                if (strength <= strongest) continue;
                strongest = strength;
                hue = history[i][3] + band / 3.0;
                color = hsv(hue, 1.0 - 0.3 * strength, strength);
            }
        } else if (mode == LiveMode::StereoWings) {
            // Complementary wings whose colour sweeps outwards along the feathers (at first cyan to
            // violet on the left, amber to magenta on the right); the leading edge burns white. The wings are
            // swept back, end in five feathers and carry on along the rear strip.
            const double pan = 2 * point.x() - 1;
            const double open = pan == 0 ? std::max(state.wing[0], state.wing[1]) : state.wing[pan > 0];
            const double swept = std::abs(2 * point.y() - 1), feather = 5 * point.y();
            const double tip = zoned || layout.role(lamp) != LampRole::Key ? std::abs(pan) * 0.95
                : std::abs(pan) + 0.22 * swept + 0.08 * std::abs(2 * (feather - std::floor(feather)) - 1);
            const double glow = std::min(1.0, 0.35 + 0.65 * open) * std::clamp(1.0 + 4.0 * (open - tip), 0.0, 1.0) * std::clamp(12 * open, 0.0, 1.0);
            hue = state.hue + (pan < 0 ? 0.52 + 0.29 * tip + 0.12 * brightness[2] : 0.09 - 0.29 * tip - 0.10 * brightness[3]);
            color = hsv(hue, 0.95 - 0.6 * std::exp(-9 * std::abs(tip - open)), glow);
        } else if (mode == LiveMode::BassBloom) {
            // A core breathes with the bass, and every kick sends a ring from it that reaches the edge in 0.6 s, where
            // the strips flash. At first hot pink in the middle, cooling through violet to an electric blue rim. The
            // mids shift the colours, and treble scatters sparks in the complementary colour.
            const double bass = std::max(brightness[0], 0.36 * std::max(brightness[1], brightness[2]));
            const double radius = std::hypot(2.0 * point.x() - 1.0, (2.0 * point.y() - 1.0) / layout.placeAspect());
            const bool strip = layout.role(lamp) != LampRole::Key;
            double glow = strip ? 0 : bass * std::clamp((0.3 + 0.5 * bass - radius) / 0.3, 0.0, 1.0);
            for (size_t ring = 0; ring < state.ringAge.size(); ++ring) {
                const double age = state.ringAge[ring], front = age / 0.6;
                const double off = (radius - 1.05 * front) / (zoned ? 0.3 : 0.12);
                const double light = strip ? double(age >= 0.6 && age < 0.68) : std::exp(-off * off) * std::clamp((1.15 - front) / 0.3, 0.0, 1.0);
                glow = std::max(glow, state.ringPower[ring] * light);
            }
            hue = state.hue + 0.92 - 0.35 * radius + 0.15 * (brightness[1] + brightness[2]);
            color = hsv(hue, 1.0 - 0.4 * glow * glow, glow > 0 ? std::pow(glow, 0.75) : 0.0);  // unlit: black, without the pow
            if (sparkle(lamp, unsigned(state.clock)) < 0.35 * brightness[3]) color = add(color, hsv(hue + 0.5, 0.35, brightness[3]));
        } else {
            // A rainbow runs across the bars and turns with the music. The rear strip mirrors all bands softly; on the
            // front strip a kick runs from the middle to both ends.
            const int column = std::min(int(point.x() * columns), columns - 1);
            const double height = brightness[column];
            hue = state.hue + 0.8 * column / (columns - 1);
            if (layout.role(lamp) == LampRole::Rear) {
                const double at = std::clamp(point.x() * columns - 0.5, 0.0, columns - 1.0);
                const int left = std::min(int(at), columns - 2);
                hue = state.hue + 0.8 * at / (columns - 1) + 0.3;
                color = hsv(hue, 0.9, 0.9 * std::lerp(brightness[left], brightness[left + 1], at - left));
            } else if (layout.role(lamp) == LampRole::Front) {
                const double age = state.clock - state.lastBeat, front = std::abs(2 * point.x() - 1) - age / 8;
                hue = state.hue + 0.8 * std::abs(2 * point.x() - 1);
                color = hsv(hue, 0.9, std::max(0.35 * height, std::min(1.0, 1.3 * state.beatPower) * std::exp(-front * front / 0.02) * (age < 12)));
            } else if (zoned) {
                // A zone shows its whole level and flashes towards white on loud hits.
                color = hsv(hue, 1.0 - 0.4 * height * height, height);
            } else {
                // Graphic equalizer: each bar rises from the bottom row with a soft top and climbs a
                // third of the colour wheel on its way up; a cap in the complementary colour marks
                // its recent peak, and the empty part of the column glows in the complement too.
                const double rise = 1.0 - point.y();
                constexpr double soft = 0.25;
                const double fill = std::clamp((height * (1 + soft) - rise) / soft, 0.0, 1.0);
                const double peak = state.peaks[column];
                const double cap = peak > 0.05 ? std::clamp(1.7 - std::abs(rise - peak) / 0.1, 0.0, 1.0) : 0.0;
                hue += 0.3 * rise;
                // Grade the body by band energy and height so sustained mid-level bars
                // retain a darker base beneath the bright crest.
                const double body = fill * (0.48 + 0.32 * height + 0.20 * rise);
                color = mix(hsv(hue, 1.0 - 0.18 * height * rise, body), hsv(hue + 0.5, 0.75, 1), cap);
            }
        }
        to = writeRgb(to, paletteColor(overAmbient(color, contrast(hue)), point, paletteTurns));
    }
    *to = '\n';
    const double loudness = std::accumulate(brightness.begin(), brightness.begin() + columns, 0.0) / columns;
    state.hue = std::fmod(state.hue + (0.003 + 0.012 * loudness) * ticks, 1.0);
    state.clock += ticks;
    return out;
}

static QRgb mix(QRgb a, QRgb b, double weight) {
    return qRgb(int(std::lerp(qRed(a), qRed(b), weight)), int(std::lerp(qGreen(a), qGreen(b), weight)),
                int(std::lerp(qBlue(a), qBlue(b), weight)));
}

static Shade shade(QRgb c) { return {double(qRed(c)), double(qGreen(c)), double(qBlue(c))}; }
static QRgb rounded(const Shade &c) { return qRgb(int(std::lround(c[0])), int(std::lround(c[1])), int(std::lround(c[2]))); }
static void moveTowards(Shade &c, const Shade &target, double weight) {
    for (size_t i = 0; i < c.size(); ++i) c[i] = std::lerp(c[i], target[i], weight);
}
static double distance(const Shade &a, const Shade &b) {
    return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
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

// The blurred hue of the picture around a spot, at a given level.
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

// The mean colour of a quarter of the picture's width in a third of its height, for a light strip.
static QRgb broadColor(const QImage &pixels, double at, int top) {
    const int left = std::clamp(qRound(at * 63) - 8, 0, 48);
    int red = 0, green = 0, blue = 0;
    for (int y = top; y < top + 12; y += 2) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = left; x < left + 16; x += 2) red += qRed(line[x]), green += qGreen(line[x]), blue += qBlue(line[x]);
    }
    return vivid(qRgb(red / 48, green / 48, blue / 48));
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

// `held`: the pigment a glass pane shows (-1 = none): it stays unless another outweighs it by a quarter.
static ScreenTile sampleTile(const QImage &pixels, const QImage &previous, LiveMode mode,
                             int left, int right, int top, int bottom, int *held) {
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
        auto pigment = std::max_element(pigments.begin(), pigments.end());
        if (*held >= 0 && *pigment < 1.25 * pigments[*held]) pigment = pigments.begin() + *held;
        *held = *pigment > count * 3 ? int(pigment - pigments.begin()) : -1;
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

// Whether a new shot replaced the picture: more than 45 % of it changed clearly.
static bool sceneCut(const QImage &pixels, const QImage &previous) {
    if (previous.isNull()) return false;
    int change = 0;
    for (int y = 0; y < 36; y += 2) {
        const auto *now = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        const auto *before = reinterpret_cast<const QRgb *>(previous.constScanLine(y));
        for (int x = 0; x < 64; x += 2) change += colorDistance(now[x], before[x]) > 38;
    }
    return change > 32 * 18 * 0.45;
}

// Heat rises 1.2 rows a second and wavers sideways, spreading a little, as flames do.
static void liftHeat(MotionHistory &state, int columns, int rows, double seconds) {
    const auto before = state.heat;
    const double up = 1.2 * seconds;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            const double aside = std::clamp(x + 0.3 * seconds * std::sin(2.1 * state.clock + 1.7 * x), 0.0, columns - 1.0);
            const int left = std::min(int(aside), columns - 2);
            const auto row = [&](int at) {
                return at < rows ? std::lerp(before[at * columns + left], before[at * columns + left + 1], aside - left) : 0.0;
            };
            state.heat[y * columns + x] = std::lerp(row(y), row(y + 1), up);
        }
    }
}

// On a still screen ten coals breathe, each on a key of its own and at its own time; a coal that has gone dark moves on.
static double coalHeat(int key, int keys, double clock) {
    constexpr int coals = 10;
    constexpr double breath = 7;
    const int coal = key % coals, own = std::max(1, keys / coals);
    const double time = clock / breath + double(coal) / coals;
    // Every tenth key belongs to the coal; it glows on one of them.
    if (key / coals != int(own * sparkle(coal, unsigned(time) * 2 + 2))) return 0;
    return 0.42 * std::sqrt(std::sin(std::numbers::pi * (time - std::floor(time))));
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
// `held` is the family of the last picture (-1 = none): it stays unless another outweighs it by a quarter.
static QRgb stageColor(const QImage &pixels, int left, int right, int top, int bottom, int *held = nullptr) {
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
    auto strongest = std::max_element(bins.begin(), bins.end(),
        [](const Pigment &a, const Pigment &b) { return a.weight < b.weight; });
    const bool holds = held && *held >= 0;
    if (holds && strongest->weight < 1.25 * bins[*held].weight) strongest = bins.begin() + *held;
    const auto &best = *strongest;
    const bool neutral = best.weight < count * (holds ? 2.4 : 3.0);
    if (held) *held = neutral ? -1 : int(strongest - bins.begin());
    if (neutral)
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
        if (!state.edgeReady) state.edgeFamily[x] = -1;
        const Shade next = shade(stageColor(pixels, x * 64 / columns, (x + 1) * 64 / columns, bottom - 6, bottom, &state.edgeFamily[x]));
        Shade &smooth = state.edgeSmooth[x], &average = state.edgeAverage[x];
        if (!state.edgeReady) smooth = average = next;
        moveTowards(smooth, next, 1 - std::exp(-seconds / 0.12));
        moveTowards(average, next, 1 - std::exp(-seconds / 1.0));
        state.waveAge[x] += seconds;
        if (distance(smooth, average) > 48 && (state.wavePower[x] == 0 || state.waveAge[x] >= 0.35)) {
            state.waveAge[x] = 0;
            state.wavePower[x] = std::min(1.0, distance(next, average) / 145.0);
            average = next;
        }
        if (state.waveAge[x] > 0.64) state.wavePower[x] = 0;
        // The picture may stand still by now: the caller keeps drawing until the colour has arrived.
        if (state.wavePower[x] > 0 || distance(smooth, next) > 0.5) state.edgeMoving = true;
        state.edgeColors[x] = rounded(smooth);
    }
    state.edgeReady = true;
}

// `spread`: a wave reaches the three columns to each side too, 30 ms later per column, so its front is an arc.
static QRgb edgeGlow(const MotionHistory &state, int x, double depth, bool spread) {
    float sourceHue, saturation, value;
    QColor(state.edgeColors[x]).getHsvF(&sourceHue, &saturation, &value);
    const double hue = sourceHue < 0 ? 0.60 : sourceHue;
    const double reach = 1.0 - depth * (0.95 - 0.21 * value);
    const QRgb body = hsv(hue + depth * 0.12, saturation,
                          std::min(1.0, value * 1.25) * reach);
    double wave = 0;
    int source = x;
    for (int column = std::max(0, x - 3 * spread); column <= std::min(15, x + 3 * spread); ++column) {
        const int away = std::abs(column - x);
        const double offset = (state.waveAge[column] - 0.03 * away - depth * 0.40) / 0.095;
        const double light = state.wavePower[column] * std::pow(0.75, away) * std::exp(-offset * offset);
        if (light > wave) wave = light, source = column;
    }
    // The wave stands out against the colour the edge is moving to, not against the blend on the way there.
    const float target = QColor(rounded(state.edgeAverage[source])).hueF();
    return overAmbient(mix(body, hsv((target < 0 ? 0.60 : target) + 0.44, 0.68, 1), wave), qRgb(3, 1, 10));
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
        // The bands glide on and fade out over 1.2 s when the picture stops.
        state.strength = std::max(0.0, state.strength - seconds / 1.2);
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

    int change = 0;
    for (int y = 0; y < 36 && !previous.isNull(); y += 2)
        for (int x = 0; x < 64; x += 2) change += colorDistance(pixels.pixel(x, y), previous.pixel(x, y));
    state.draught = std::lerp(state.draught, std::min(1.0, change / (18 * 32 * 12.0)), 1 - std::exp(-seconds / 1.5));
    std::array<Shade, 12> drapes{};
    for (int x = 0; x < columns; ++x)
        drapes[x] = shade(stageColor(pixels, x * 64 / columns, (x + 1) * 64 / columns, 0, 36));
    int left = 0, right = 0;
    for (int y = 0; y < 36; y += 2)
        for (int x = 0; x < 64; x += 2) (x < 32 ? left : right) += qGray(pixels.pixel(x, y));
    if (previous.isNull()) {
        state.drapes = drapes;
    } else if (state.curtain >= 0.85 && sceneCut(pixels, previous)) {
        // A cut: the new shot's drapes are drawn across the old ones from the side it brightens.
        state.drapesFrom = state.drapes;
        state.drapes = drapes;
        state.curtainFromRight = right > left;
        state.curtain = 0;
    } else {
        for (int x = 0; x < columns; ++x) moveTowards(state.drapes[x], drapes[x], approach(0.15, ticks));
        state.curtain = std::min(1.0, state.curtain + 0.10 * ticks);
    }
}

QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode, MotionHistory *motion, std::optional<double> paletteTurns) {
    if (image.isNull()) return {};
    if (mode == LiveMode::PanCompass) paletteTurns.reset();  // here a colour means a direction
    const auto pixels = image.scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const bool fourZones = layout.lamps.size() == 4;
    // Embers and focus follow details a key wide; glass panes span a few keys.
    const bool fine = !fourZones && (mode == LiveMode::MotionEmbers || mode == LiveMode::DepthOfField);
    const bool glass = mode == LiveMode::StainedGlass;
    const int columns = fourZones ? 4 : (fine || mode == LiveMode::ScreenEdge) ? 16 : glass ? 13 : mode == LiveMode::SceneCurtain ? 12 : 8;
    const int rows = fourZones || mode == LiveMode::ScreenEdge || mode == LiveMode::SceneCurtain ? 1
        : fine || glass ? 6 : 4;
    MotionHistory transient;
    MotionHistory &state = motion ? *motion : transient;
    if (state.mode != mode) {
        const double seconds = state.seconds;
        state = MotionHistory{};
        state.seconds = seconds;
        state.mode = mode;
    }
    if (mode == LiveMode::ScreenEdge) trackEdge(pixels, columns, state);
    else trackScreen(mode, pixels, columns, state);
    state.moving = mode == LiveMode::MotionEmbers || mode == LiveMode::PanCompass || mode == LiveMode::SceneCurtain
        || mode == LiveMode::DepthOfField || glass || (mode == LiveMode::ScreenEdge && state.edgeMoving);
    // Colours follow the picture softly, but a new shot is shown at once.
    const bool follow = mode == LiveMode::Screen && state.shown.size() == layout.lamps.size() && !sceneCut(pixels, state.previous);
    if (mode == LiveMode::Screen) {
        state.previous = pixels;
        state.shown.resize(layout.lamps.size());
    }
    std::array<ScreenTile, 96> tiles{};
    double sharpest = 0, level = 0;
    QPointF focusTarget;
    const double ticks = std::clamp(state.seconds, 0.0, 0.5) / EffectTick;
    const double cooling = decay(0.85, ticks);
    state.clock += ticks * EffectTick;
    if (mode == LiveMode::MotionEmbers) {
        if (!fourZones) liftHeat(state, columns, rows, ticks * EffectTick);
        if (sceneCut(pixels, state.previous)) {
            state.kindle = 0.2;
            ++state.scene;
        }
    }
    // Keys that read the picture around themselves need no tiles.
    const bool perKey = mode == LiveMode::PanCompass || mode == LiveMode::SceneCurtain
        || mode == LiveMode::ScreenEdge || mode == LiveMode::RainGlass || (!fourZones && (mode == LiveMode::InkContour || mode == LiveMode::ShadowTheatre));
    for (int y = 0; y < rows && !perKey; ++y) {
        for (int x = 0; x < columns; ++x) {
            auto &tile = tiles[y * columns + x];
            // Glass panes are set like bricks: twelve to a row, every other row half a pane to the left.
            const bool bricks = glass && !fourZones;
            const int left = bricks ? std::clamp((2 * x - y % 2) * 64 / 24, 0, 59) : x * 64 / columns;
            const int right = bricks ? std::clamp((2 * x - y % 2 + 2) * 64 / 24, left + 1, 64) : (x + 1) * 64 / columns;
            if (glass && !state.glazed) state.pigment[y * columns + x] = -1;
            tile = sampleTile(pixels, state.previous, mode, left, right, y * 36 / rows, (y + 1) * 36 / rows, &state.pigment[y * columns + x]);
            if (glass) {
                // A pane changes its colour within 250 ms.
                Shade &pane = state.panes[y * columns + x];
                if (!state.glazed) pane = shade(tile.color);
                moveTowards(pane, shade(tile.color), 1 - std::exp(-ticks * EffectTick / 0.09));
                tile.color = rounded(pane);
            }
            level += tile.level / (rows * columns);
            const double detail = tile.gradient.manhattanLength();
            if (mode == LiveMode::DepthOfField && detail > sharpest) {
                sharpest = detail;
                focusTarget = QPointF((x + 0.5) / columns, (y + 0.5) / rows);
            }
            if (mode == LiveMode::MotionEmbers) {
                auto &heat = state.heat[y * columns + x];
                heat *= cooling;
                // A new scene is no movement: it kindles a third of the cells over a few frames instead of all at once.
                if (state.kindle > 0 && !fourZones) {
                    if (sparkle(y * columns + x, 2 * state.scene) < 0.35) heat = std::lerp(heat, 0.8, approach(0.4, ticks));
                } else {
                    heat = std::max(heat, std::min(1.0, std::sqrt(tile.motion / 34.0)));
                }
                if (heat < 1.0 / 255) heat = 0;
                tile.color = emberColor(heat);
            }
        }
    }
    state.glazed = glass;
    const bool lightRims = state.rims.size() != layout.lamps.size();
    if (mode == LiveMode::ShadowTheatre) state.rims.resize(layout.lamps.size());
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
        state.moving = true;
    }
    double inkLevel = 0;
    QRgb ground = 0;
    if (mode == LiveMode::InkContour && !fourZones) {
        const auto strokes = screenGradient(pixels, 0, 64, 0, 36);
        const double total = strokes.manhattanLength();
        const double share = total > 0.2 ? strokes.y() / total : 0.5;
        const bool first = state.ink.size() != layout.lamps.size();
        state.balance = std::lerp(state.balance, share, first ? 1 : 1 - std::exp(-ticks * EffectTick / 0.3));
        state.moving = std::abs(state.balance - share) > 0.004;
        state.ink.resize(layout.lamps.size());
        inkLevel = 0.35 + 0.45 * std::min(1.0, total / 6);
        // The paper takes the picture's colour, pulled to its cool side.
        const float hue = QColor(sceneAmbient(pixels)).hsvHueF();
        ground = hsv(0.52 + 0.18 * std::max(0.0f, hue), 0.75, 0.18 * std::min(1.0, 3 * boxLevel(pixels, 0, 0, 64, 36)));
    }
    if (mode == LiveMode::MotionEmbers) {
        state.previous = pixels;
        state.kindle = std::max(0.0, state.kindle - ticks * EffectTick);
    }
    state.refocus += ticks * EffectTick;
    if (mode == LiveMode::DepthOfField && sharpest > 0) {
        // Hold the focus unless another patch is clearly sharper, so even texture does not make it wander.
        if (state.focus) {
            const int x = std::min(int(state.focusTarget.x() * columns), columns - 1);
            const int y = std::min(int(state.focusTarget.y() * rows), rows - 1);
            if (sharpest < 1.2 * tiles[y * columns + x].gradient.manhattanLength()) focusTarget = state.focusTarget;
        } else {
            state.focus = state.focusTarget = focusTarget;
        }
        // The lens sets off with a push, overshoots a little once and rests after half a second.
        const QPointF way = focusTarget - *state.focus;
        if (focusTarget != state.focusTarget) {
            state.focusTarget = focusTarget;
            state.focusSpeed = way * 7.5;
            if (std::hypot(way.x(), way.y()) > 0.15) state.refocus = 0;
        }
        constexpr double pull = 11, damping = 0.78;
        const int steps = std::max(1, int(std::ceil(ticks * EffectTick / 0.0025)));
        const double step = ticks * EffectTick / steps;
        for (int i = 0; i < steps; ++i) {
            state.focusSpeed += (pull * pull * (focusTarget - *state.focus) - 2 * damping * pull * state.focusSpeed) * step;
            *state.focus += state.focusSpeed * step;
        }
    }
    const QRgb ambient = mode == LiveMode::Screen ? sceneAmbient(pixels) : qRgb(2, 1, 4);
    int key = 0;
    const int keys = layout.roles.isEmpty() ? int(layout.lamps.size()) : int(std::count(layout.roles.cbegin(), layout.roles.cend(), LampRole::Key));
    QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
    char *to = out.data();
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        const QPointF p = layout.place(lamp);
        const int x = std::min(int(p.x() * columns), columns - 1);
        const int y = std::min(int(p.y() * rows), rows - 1);
        const auto &tile = tiles[y * columns + x];
        // The key's own spot on the thumbnail.
        const int cx = qRound(p.x() * 63), cy = qRound(p.y() * 35);
        QRgb color = tile.color;
        switch (mode) {
        case LiveMode::Screen: {
            if (layout.role(lamp) != LampRole::Key) {
                // A strip lights the room: broad colours of the picture's upper or lower third.
                color = broadColor(pixels, p.x(), p.y() < 0.5 ? 0 : 24);
            } else if (layout.lamps.size() > 4) {
                const QRgb local = keySample(pixels, p);
                color = mix(color, local, 0.48 + 0.50 * colorDistance(local, color) / 255.0);
            }
            float hue, saturation, value;
            QColor(color).getHsvF(&hue, &saturation, &value);
            const double v = value;
            const double contrast = v + 0.8 * v * (1 - v) * (2 * v - 1);
            color = overAmbient(hsv(std::max(0.0f, hue), saturation, contrast), ambient);
            const Shade target = shade(color);
            Shade &shown = state.shown[lamp];
            if (follow) moveTowards(shown, target, 1 - std::exp(-ticks * EffectTick / 0.12));
            else shown = target;
            if (distance(shown, target) > 0.5) state.moving = true;
            color = rounded(shown);
            break;
        }
        case LiveMode::StainedGlass: {
            if (fourZones) break;
            // Keys on the joint between two panes are the lead; every 12 s a sunbeam crosses the window.
            const double across = 12 * p.x() + 0.5 * (y % 2);
            const double joint = std::abs(across - std::round(across));
            float hue, saturation, value;
            QColor(tiles[y * columns + std::min(int(across), columns - 1)].color).getHsvF(&hue, &saturation, &value);
            const double beam = std::exp(-std::pow((p.x() + 0.2 * p.y() + 0.4 - 1.9 * std::fmod(state.clock / 12, 1.0)) / 0.13, 2));
            double light = value;
            if (joint < 0.11) light = std::max(0.45 * light, std::min(light, 0.25));
            color = hsv(std::max(0.0f, hue), saturation * (1 - 0.25 * beam), std::min(1.0, light * (1 + 0.2 * beam)));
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
            color = edgeGlow(state, x, fourZones ? 0.0 : p.y(), !fourZones);
            // The wave breaks into sparks on the front strip.
            if (layout.role(lamp) == LampRole::Front && sparkle(lamp, unsigned(state.clock * 16)) < 0.4)
                color = mix(color, qRgb(255, 250, 235), state.wavePower[x] * std::clamp(1 - std::abs(state.waveAge[x] - 0.48) / 0.14, 0.0, 1.0));
            break;
        case LiveMode::SceneCurtain: {
            // Vertical pleats bend at the foot. A curved gold seam reveals the new
            // fabric, with a dark crease and a violet fringe ahead of it.
            const double position = state.curtainFromRight ? 1 - p.x() : p.x();
            const double bend = fourZones ? 0 : 0.10 * (p.y() * p.y() - 0.5);
            const double progress = state.curtain * state.curtain * (3 - 2 * state.curtain);
            const double front = 1.72 * progress - 0.36 - position - bend;
            float clothHue, saturation, value;
            QColor(rounded(front < 0 ? state.drapesFrom[x] : state.drapes[x])).getHsvF(&clothHue, &saturation, &value);
            // The pleats sway in a light draught, twice as far when the picture moves. The strips are the hem: no pleats.
            const double sway = 0.04 * (1 + state.draught) * std::sin(2 * std::numbers::pi * 0.08 * state.clock);
            const bool hem = layout.role(lamp) != LampRole::Key;
            const double pleat = fourZones ? 0 : hem ? 0.35 : 0.5 - 0.5 * std::cos(2 * std::numbers::pi * (5 * (p.x() + sway) + 0.10 * p.y() * p.y()));
            const double hue = clothHue < 0 ? 0.63 : clothHue;
            color = hsv(hue - 0.09 * pleat, saturation,
                        std::min(1.0, 1.45 * value) * (1 - 0.85 * pleat));
            const double fold = std::clamp(1 - std::abs(front + 0.14) / 0.10, 0.0, 1.0);
            const double fringe = std::clamp(1 - std::abs(front + 0.23) / 0.08, 0.0, 1.0);
            const double seam = std::clamp(1 - std::abs(front) / 0.14, 0.0, 1.0);
            color = mix(mix(color, ambient, fold), qRgb(132, 28, 255), fringe);
            // Gold dust glitters where the seam passed in the last 0.3 s.
            if (!fourZones && front > 0 && state.curtain < 1 && sparkle(lamp, unsigned(state.clock * 15)) < 0.25)
                color = mix(color, qRgb(255, 214, 110), 0.8 * std::clamp(1 - front / 0.9, 0.0, 1.0) * std::min(1.0, 4 * (1 - state.curtain)));
            color = overAmbient(mix(color, qRgb(255, 226, 118), seam), ambient);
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
            // Without a pan the keys rest in the soft colours of the picture; the ground steps back behind the bands.
            const QRgb ground = softColor(pixels, p, std::lerp(0.30, AmbientLevel, std::min(1.0, 1.5 * state.strength)));
            double band = ridge;
            // The rear strip is the compass needle: a light on the side the picture moves to.
            if (layout.role(lamp) == LampRole::Rear) band = std::exp(-std::pow((across - 0.45 * heading.x()) / 0.09, 2));
            color = mix(ground, hsv(hue, 0.94, 1.0), state.strength * band);
            break;
        }
        case LiveMode::InkContour: {
            // Cool vertical strokes and pink horizontal strokes, on near-black ink or dim cool paper. The strips are
            // split between the two inks as the picture's strokes are.
            constexpr QRgb upright = qRgb(14, 234, 255), level = qRgb(255, 37, 139);
            if (layout.role(lamp) != LampRole::Key) {
                color = mix(qRgb(0, 0, 0), mix(upright, level, std::clamp((p.x() - 1 + state.balance) / 0.12 + 0.5, 0.0, 1.0)), inkLevel);
                break;
            }
            const auto gradient = fourZones ? tile.gradient
                : screenGradient(pixels, std::max(0, cx - 2), std::min(64, cx + 3), std::max(0, cy - 2), std::min(36, cy + 3));
            const double total = gradient.manhattanLength(), now = std::min(1.0, total / 16.0);
            QRgb stroke = mix(upright, level, gradient.y() / std::max(1.0, total));
            if (fourZones) {
                color = mix(ambient, stroke, now);
                break;
            }
            // A strong edge has two tones: lighter on its bright side, deeper on its dark one.
            const double strong = std::clamp((total - 16) / 24, 0.0, 1.0);
            if (boxLevel(pixels, cx - 1, cy - 1, cx + 2, cy + 2) > boxLevel(pixels, cx - 4, cy - 4, cx + 5, cy + 5)) stroke = mix(stroke, qRgb(255, 255, 255), 0.3 * strong);
            else stroke = mix(stroke, qRgb(70, 40, 255), 0.2 * strong);
            // Ink that an edge leaves behind dries within 0.5 s and runs into the neighbouring keys.
            auto &ink = state.ink[lamp];
            ink.wet = std::max(now, ink.wet - ticks * EffectTick / 0.5);
            ink.now = now;
            if (now >= ink.wet) ink.stroke = stroke;
            double light = ink.wet;
            stroke = ink.stroke;
            for (int next : {lamp - 1, lamp + 1}) {
                if (next < 0 || next >= state.ink.size() || std::hypot(layout.place(next).x() - p.x(), layout.place(next).y() - p.y()) > 0.12) continue;
                const double run = 0.5 * (state.ink[next].wet - state.ink[next].now);
                if (run > light) light = run, stroke = state.ink[next].stroke;
            }
            if (ink.wet > now) state.moving = true;
            color = mix(ground, stroke, light);
            break;
        }
        case LiveMode::ShadowTheatre: {
            // Map the dark side of a silhouette to cool rim light. The lit side
            // runs from violet through scarlet to amber as local exposure rises.
            if (layout.role(lamp) != LampRole::Key) {
                // The sky behind the stage and the ground in front of it.
                color = mix(qRgb(3, 1, 8), broadColor(pixels, p.x(), p.y() < 0.5 ? 0 : 24), 0.7);
                break;
            }
            const double local = fourZones ? tile.level : boxLevel(pixels, cx - 1, cy - 1, cx + 2, cy + 2);
            const double wide = fourZones ? level : boxLevel(pixels, cx - 8, cy - 5, cx + 9, cy + 6);
            const double contrast = local - wide;
            const double exposure = std::clamp(1.15 * local + 2.65 * contrast, 0.0, 1.0);
            const double edge = fourZones ? 0.0 : std::clamp((-contrast - 0.06) * 3.4, 0.0, 1.0);
            // The rim light follows within 150 ms and fades more slowly: a moving silhouette draws it out behind itself.
            double &rim = state.rims[lamp];
            rim = lightRims ? edge : std::lerp(rim, edge, 1 - std::exp(-ticks * EffectTick / (edge > rim ? 0.06 : 0.15)));
            if (std::abs(rim - edge) > 0.004) state.moving = true;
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
            if (layout.role(lamp) != LampRole::Key) {
                color = mix(qRgb(3, 3, 12), broadColor(pixels, p.x(), p.y() < 0.5 ? 0 : 24), 0.35);
                break;
            }
            const QPointF offset = p - state.focus.value_or(p);
            const double distance = 20.0 * offset.x() * offset.x() + 4.0 * offset.y() * offset.y();
            const double focus = std::exp(-distance) * std::min(1.0, sharpest / 28.0);
            float hue, saturation, value;
            QColor(fourZones ? tile.color : keySample(pixels, p)).getHsvF(&hue, &saturation, &value);
            const QRgb sharp = hsv(std::max(0.0f, hue), saturation, std::sqrt(value));
            double blur = 0.10;
            if (!fourZones) {
                // Bright spots out of focus open into soft discs, and one thin ring runs out from a new focus.
                blur += 0.35 * std::clamp(4 * (boxLevel(pixels, cx - 3, cy - 4, cx + 4, cy + 5) - boxLevel(pixels, cx - 12, cy - 9, cx + 13, cy + 10) - 0.05), 0.0, 1.0);
                const QPointF from = p - state.focusTarget;
                const double off = std::hypot(from.x(), from.y() / layout.placeAspect()) - 1.1 * state.refocus;
                blur += 0.5 * std::exp(-std::pow(off / 0.045, 2)) * std::clamp(1 - state.refocus / 0.6, 0.0, 1.0);
            }
            color = mix(mix(qRgb(3, 3, 12), tile.color, blur), sharp, focus);
            break;
        }
        case LiveMode::MotionEmbers: {
            if (fourZones) break;
            double heat = state.heat[y * columns + x];
            if (layout.role(lamp) == LampRole::Rear) {
                // The wall behind the fire: a steady warm glow, brighter over the hot columns.
                double column = 0;
                for (int cell = std::max(0, x - 1); cell <= std::min(columns - 1, x + 1); ++cell)
                    for (int row = 0; row < rows; ++row) column = std::max(column, state.heat[row * columns + cell]);
                heat = 0.16 + 0.5 * column;
            } else if (layout.role(lamp) == LampRole::Key) {
                heat = std::max(heat, coalHeat(key++, keys, state.clock));
            }
            color = emberColor(heat);
            break;
        }
        default: break;  // Glass paints whole tiles.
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

void beginFade(FrameHistory &history) {
    history.from = history.shown;
    history.fade = FadeSeconds;
}

void easeFrame(QByteArray &frame, FrameHistory &history, double seconds) {
    constexpr double largestRise = 0.25;
    auto colors = frameColors(frame);
    if (colors.isEmpty()) return;
    const int lamps = colors.size();
    bool changed = false;
    history.fade = std::max(0.0, history.fade - seconds);
    if (history.fade > 0 && history.from.size() == lamps) {
        for (int i = 0; i < lamps; ++i) colors[i] = mix(colors[i], history.from[i], history.fade / FadeSeconds);
        changed = true;
    }
    for (double &flash : history.flashes) flash += seconds;
    double level = 0, rise = 0;
    for (int i = 0; i < lamps; ++i) level += brightness(colors[i]) / lamps;
    history.moving = false;
    if (history.shown.size() == lamps) {
        double before = 0;
        for (int i = 0; i < lamps; ++i) {
            before += brightness(history.shown[i]) / lamps;
            rise += std::max(0.0, brightness(colors[i]) - brightness(history.shown[i])) / lamps;
        }
        double allowed = largestRise;
        // The fourth flash within a second stays just below what counts as one.
        if (!history.raised && history.flashes.back() < 1) allowed = std::clamp(history.low + 0.95 * largestRise - before, 0.0, allowed);
        if (rise > allowed && level > before) {
            for (int i = 0; i < lamps; ++i) colors[i] = mix(history.shown[i], colors[i], allowed / rise);
            level = 0;
            for (int i = 0; i < lamps; ++i) level += brightness(colors[i]) / lamps;
            changed = history.moving = true;
        }
    }
    // A flash: the mean brightness went up by a quarter; the next one counts after it went down by as much.
    if (history.raised) {
        history.high = std::max(history.high, level);
        if (level < history.high - largestRise) history.raised = false, history.low = level;
    } else {
        history.low = std::min(history.low, level);
        if (level >= history.low + largestRise) {
            history.raised = true;
            history.high = level;
            history.flashes = {0, history.flashes[0], history.flashes[1]};
        }
    }
    history.moving |= history.fade > 0;
    if (changed) {
        constexpr char hex[] = "0123456789abcdef";
        char *to = frame.data();
        for (QRgb color : std::as_const(colors))
            for (int channel : {qRed(color), qGreen(color), qBlue(color)}) *to++ = hex[channel >> 4], *to++ = hex[channel & 15];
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
