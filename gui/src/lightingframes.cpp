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

LampLayout streamLayout(const QJsonObject &status) {
    constexpr int maxLamps = 1024;
    const int lamps = status.value("lamps").toInt();
    const auto map = status.value("layout").toArray();
    if (lamps <= 0 || lamps > maxLamps || map.size() != lamps) return {};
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
    return {std::move(points), std::max(25, int(std::ceil(intervalUs / 1000.0))),
            width > 0 && height > 0 ? width / height : 1.0, std::move(keys)};
}

static void appendRgb(QByteArray &out, QRgb color) {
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
        channel = std::min(255, int(std::lround(channel * scale)));
        out.append(hex[channel >> 4]);
        out.append(hex[channel & 15]);
    }
}

// The hue wraps around the colour wheel; saturation and value are clamped.
static QRgb hsv(double hue, double saturation, double value) {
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
    Spectrum spectrum{};
    for (int i = 0, j = 0; i < AudioSamples; ++i) {
        spectrum[j] = qFromLittleEndian<qint16>(pcm.constData() + i * AudioSampleBytes + channel * sizeof(qint16)) / 32768.0 * window[i];
        for (int bit = AudioSamples / 2; bit; bit >>= 1) {
            j ^= bit;
            if (j & bit) break;
        }
    }
    for (int len = 2; len <= AudioSamples; len *= 2) {
        const auto rotation = std::polar(1.0, -2.0 * std::numbers::pi / len);
        for (int start = 0; start < AudioSamples; start += len) {
            std::complex<double> phase = 1;
            for (int j = start; j < start + len / 2; ++j) {
                const auto odd = phase * spectrum[j + len / 2];
                spectrum[j + len / 2] = spectrum[j] - odd;
                spectrum[j] += odd;
                phase *= rotation;
            }
        }
    }
    return spectrum;
}

static bool rhythmMode(LiveMode mode) {
    return mode == LiveMode::CrossEcho || mode == LiveMode::VinylGroove || mode == LiveMode::Pendulum
        || mode == LiveMode::ChordGarden || mode == LiveMode::RhythmWeave;
}

static void updateRhythm(AudioLevels &state, const std::array<double, 4> &levels,
                         const std::array<double, 12> &pitches, double ticks) {
    const double now = state.clock;
    state.hit = false;
    for (size_t i = 0; i < levels.size(); ++i) {
        state.onsets[i] *= decay(0.78, ticks);
        if (levels[i] > 0.055 && levels[i] > state.baseline[i] * 1.5 + 0.035) {
            const bool ready = now - state.lastOnset[i] >= 4 || !state.onsetSeen[i];
            if (ready) {
                if (i == 0) {
                    const double gap = now - state.lastOnset[i];
                    if (state.onsetSeen[i] && gap >= 6 && gap <= 48) {
                        state.period = std::lerp(state.period, double(gap), 0.35);
                        state.measureSlot = (state.measureSlot + 1) % 4;
                    } else if (gap > 48) {
                        state.measureSlot = 0;
                        state.measure.fill(0);
                        state.previousMeasure.fill(0);
                    }
                    state.hit = true;
                    state.vinyl = std::fmod(state.vinyl + 0.25, 1.0);
                }
                state.onsetSeen[i] = true;
                state.lastOnset[i] = now;
                state.onsets[i] = levels[i];
            }
        }
        state.baseline[i] = std::lerp(state.baseline[i], levels[i], approach(0.18, ticks));
    }
    for (size_t i = 0; i < pitches.size(); ++i)
        state.notes[i] = std::lerp(state.notes[i], pitches[i], approach(pitches[i] > state.notes[i] ? 0.67 : 0.18, ticks));
    // Chord garden scales the notes to the loudest recent one, so a quiet chord grows full stems.
    const double strongest = *std::max_element(state.notes.begin(), state.notes.end());
    state.noteReference = std::max(strongest, state.noteReference * std::pow(0.5, ticks * EffectTick / 2.0));
}

static QRgb rhythmColor(LiveMode mode, const QPointF &point, const AudioLevels &state, bool zoned) {
    const double x = point.x(), y = point.y();
    const double beatAge = state.clock - state.lastOnset[0];
    const auto beam = [](double distance, double width) { return std::exp(-std::pow(distance / width, 2)); };
    constexpr double turn = 2 * std::numbers::pi;
    switch (mode) {
    case LiveMode::CrossEcho: {
        const double snareAge = state.clock - state.lastOnset[2];
        const double bass = 2 * state.onsets[0] * beam(x - beatAge / 9, 0.16);
        const double snare = 2 * state.onsets[2] * beam(x - 1 + snareAge / 9, 0.16);
        return add(add(hsv(0.02 + 0.13 * x + state.onsets[1] * 0.09, 0.94, std::min(1.0, bass)), hsv(0.54 + 0.22 * (1 - x), 0.95, std::min(1.0, snare))),
                   hsv(0, 0, std::min({1.0, bass, snare})));
    }
    case LiveMode::VinylGroove: {
        const double angle = std::atan2(y - 0.5, x - 0.5) / turn;
        const double radius = std::max(std::abs(2 * x - 1), std::abs(2 * y - 1));
        const double head = state.vinyl + std::min(beatAge / state.period, 1.0) * 0.23;
        const double trail = head - angle - std::floor(head - angle);
        const double value = std::min(1.0, 3 * state.onsets[0]) * beam(1 - radius, 0.36) * std::exp(-4 * trail);
        return hsv(0.085 - 0.35 * trail + state.onsets[2] * 0.13, 0.95 - 0.45 * std::min(1.0, state.onsets[3] * 3), value);
    }
    case LiveMode::Pendulum: {
        const double arc = 0.49 * std::exp(-beatAge / (2 * state.period));
        const double center = 0.5 + arc * std::sin(turn * (2 * state.vinyl + beatAge / (2 * state.period)));
        return hsv(0.48 + 0.25 * x, 0.8, std::min(1.0, 2.8 * state.onsets[0]) * (beam(x - center, 0.14) + 0.22 * state.onsets[2] * beam(x + center - 1, 0.20)));
    }
    case LiveMode::ChordGarden: {
        int note = std::min(11, int(12 * x));
        if (zoned) {
            const auto first = state.notes.begin() + 3 * std::min(3, int(4 * x));
            note = int(std::max_element(first, first + 3) - state.notes.begin());
        }
        const double power = std::min(1.0, state.notes[note] / std::max(state.noteReference, 0.08));
        const double stem = std::clamp((power * 3 - (1 - y)) * 3, 0.0, 1.0);
        return hsv(note / 12.0 + 0.17 * (1 - y) + power * 0.08, 0.97 - 0.17 * stem, std::min(1.0, power * 4) * (0.18 + 0.82 * stem));
    }
    case LiveMode::RhythmWeave: {
        const double position = x * 15;
        const size_t slot = size_t(std::lround(position));
        const size_t first = zoned ? size_t(std::min(3, int(4 * x))) * 4 : slot;
        const size_t count = zoned ? 4 : 1;
        const auto peak = [&](const auto &measure) {
            return *std::max_element(measure.begin() + first, measure.begin() + first + count);
        };
        const double phase = state.measureSlot + std::min(beatAge / state.period, 0.99);
        const double cursor = beam(position - phase * 3.75, 1.4);
        const double fade = std::exp(-std::max(0.0, beatAge - state.period) / state.period);
        const double repeat = peak(state.previousMeasure), current = peak(state.measure);
        return hsv(repeat > 0.02 ? 0.12 + 0.10 * x : 0.70 + 0.22 * y, 0.94,
                   std::min(1.0, fade * (repeat * 0.22 + current * (0.75 + cursor))));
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
    if (pcm.size() == AudioBlockBytes) {
        // Combine the channel powers after the FFT so out-of-phase stereo
        // content stays visible and panning does not change the band.
        for (int channel = 0; channel < AudioChannels; ++channel) {
            const Spectrum spectrum = transform(pcm, channel);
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
    // A peak cap falls a little each tick, slower than the bar it sits on.
    for (int column = 0; column < columns; ++column)
        state.peaks[column] = std::max(brightness[column], state.peaks[column] - 0.035 * ticks);
    if (rhythmMode(mode)) {
        std::array<double, 4> raw{};
        for (size_t i = 0; i < raw.size(); ++i)
            raw[i] = lit(energy[i]);
        const auto oldSlot = state.measureSlot;
        updateRhythm(state, raw, pitches, ticks);
        if (mode == LiveMode::RhythmWeave) {
            if (oldSlot == 3 && state.measureSlot == 0) {
                state.previousMeasure = state.measure;
                state.measure.fill(0);
            }
            const double phase = std::min(0.99, (state.clock - state.lastOnset[0]) / state.period);
            const size_t index = state.measureSlot * 4 + size_t(phase * 4);
            if (state.hit || raw[2] > state.baseline[2] + 0.12)
                state.measure[index] = std::min(1.0, 2 * std::max(raw[0], raw[2]));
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
    }
    QByteArray out;
    out.reserve(layout.lamps.size() * 6 + 1);
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        const QPointF &point = layout.lamps[lamp];
        QRgb color;
        // The hue the effect paints at this key. A key it leaves dark glows in the complement.
        double hue;
        if (rhythmMode(mode)) {
            color = rhythmColor(mode, point, state, zoned);
            // The sustained harmonic layer stays visible between percussion hits, under the
            // accents. Pitch distribution sets the ribbon height; treble bends its complementary rim.
            if (mode == LiveMode::Pendulum || mode == LiveMode::VinylGroove || mode == LiveMode::CrossEcho) {
                const double mids = brightness[1], air = brightness[3];
                const double wave = 0.5 + 0.38 * std::sin(6.28 * (point.x() + state.hue) + 2 * air);
                const double distance = zoned ? point.x() - mids : point.y() - wave;
                const double ribbon = std::exp(-18 * distance * distance) * std::min(1.0, 0.7 * mids + 0.45 * air);
                color = over(color, hsv(0.65 + 0.26 * point.x() - 0.35 * air, 0.92, ribbon));
            }
            // A soft phrase can continue after the last detected beat. Spread its
            // actual spectral energy across neighboring keys while the accents rest.
            const double bandPosition = point.x() * 3;
            const int band = int(bandPosition);
            const double local = std::lerp(brightness[band], brightness[std::min(3, band + 1)], bandPosition - band);
            const double bed = 0.6 * local * std::exp(-1.5 * local);
            hue = state.hue + 0.65 * point.x();
            color = over(color, hsv(hue, 0.86, bed));
        } else if (mode == LiveMode::SpiralRainbow) {
            const double x = point.x() - 0.5, y = (point.y() - 0.5) / layout.aspect;
            const double phase = std::atan2(y, x) / (2 * std::numbers::pi)
                + std::hypot(x, y) * (1.4 + brightness[0]) - state.hue * 2;
            const double ridge = 0.5 + 0.5 * std::cos(4 * std::numbers::pi * phase);
            const double power = *std::max_element(brightness.begin(), brightness.begin() + columns);
            hue = phase + state.hue + brightness[2] * 0.22;
            color = hsv(hue, 0.98 - brightness[3] * ridge * 0.45, power * (0.13 + 0.87 * ridge));
        } else if (mode == LiveMode::SoundLoom) {
            // Recent bass, mids and treble scroll from left to right as three threads in triadic
            // colours; a key takes the colour of the strongest thread over it, so the colours never
            // mix to grey. A sample keeps its colour as it travels.
            const auto &history = state.history;
            const double age = point.x() * (history.size() - 1);
            const size_t i = size_t(age);
            const auto &next = history[std::min(i + 1, history.size() - 1)];
            color = qRgb(0, 0, 0);
            hue = history[i][3] + std::lround(2 * (1 - point.y())) / 3.0;
            double strongest = 0;
            for (size_t band = 0; band < 3; ++band) {
                const double distance = point.y() - (1.0 - 0.5 * band);
                const double strength = std::lerp(history[i][band], next[band], age - i)
                    * (zoned ? 1.0 : std::exp(-9 * distance * distance));
                if (strength <= strongest) continue;
                strongest = strength;
                hue = history[i][3] + band / 3.0;
                color = hsv(hue, 1.0 - 0.3 * strength, strength);
            }
        } else if (mode == LiveMode::StereoWings) {
            // Complementary wings whose colour sweeps outwards along the feathers (at first cyan to
            // violet on the left, amber to magenta on the right); the leading edge burns white.
            const double pan = 2 * point.x() - 1;
            const double power = pan == 0 ? std::max(state.stereo[0], state.stereo[1]) : state.stereo[pan > 0];
            const double tip = std::abs(pan) + 0.12 * std::abs(2 * point.y() - 1);
            const double glow = power * std::clamp(1.0 + 4.0 * (power - tip), 0.0, 1.0);
            hue = state.hue + (pan < 0 ? 0.52 + 0.29 * tip + 0.12 * brightness[2] : 0.09 - 0.29 * tip - 0.10 * brightness[3]);
            color = hsv(hue, 0.95 - 0.6 * std::exp(-9 * std::abs(tip - power)), glow);
        } else if (mode == LiveMode::BassBloom) {
            // At first a hot pink core cooling through violet to an electric blue rim. The mids shift
            // the colours, and treble scatters sparks in the complementary colour.
            const double bass = std::max(brightness[0], 0.36 * std::max(brightness[1], brightness[2]));
            const double radius = std::hypot(2.0 * point.x() - 1.0, (2.0 * point.y() - 1.0) / layout.aspect);
            const double glow = bass * std::clamp(1.0 + bass - radius, 0.0, 1.0);
            hue = state.hue + 0.92 - 0.35 * radius + 0.15 * (brightness[1] + brightness[2]);
            color = hsv(hue, 1.0 - 0.4 * glow * glow, std::pow(glow, 0.75));
            if (sparkle(lamp, unsigned(state.clock)) < 0.35 * brightness[3]) color = add(color, hsv(hue + 0.5, 0.35, brightness[3]));
        } else {
            // A rainbow runs across the bars and turns with the music.
            const int column = std::min(int(point.x() * columns), columns - 1);
            const double height = brightness[column];
            hue = state.hue + 0.8 * column / (columns - 1);
            if (zoned) {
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
                const double cap = peak > 0.05 ? std::clamp(1.0 - std::abs(rise - peak) / 0.15, 0.0, 1.0) : 0.0;
                hue += 0.3 * rise;
                // Grade the body by band energy and height so sustained mid-level bars
                // retain a darker base beneath the bright crest.
                const double body = fill * (0.48 + 0.32 * height + 0.20 * rise);
                color = add(hsv(hue, 1.0 - 0.18 * height * rise, body), hsv(hue + 0.5, 0.75, cap));
            }
        }
        appendRgb(out, paletteColor(overAmbient(color, contrast(hue)), point, paletteTurns));
    }
    out.append('\n');
    const double loudness = std::accumulate(brightness.begin(), brightness.begin() + columns, 0.0) / columns;
    state.hue = std::fmod(state.hue + (0.003 + 0.012 * loudness) * ticks, 1.0);
    state.clock += ticks;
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
// decide its colour. Clamp the footprint to the monitored strip in edge mode.
static QRgb keySample(const QImage &pixels, const QPointF &point, bool edge) {
    const int top = edge ? 30 : 0;
    const int cx = qRound(point.x() * (pixels.width() - 1));
    const int cy = top + qRound(point.y() * (pixels.height() - 1 - top));
    int red = 0, green = 0, blue = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(
            std::clamp(cy + dy, top, pixels.height() - 1)));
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

static void trackScreen(LiveMode mode, const QImage &pixels, MotionHistory &state) {
    if (mode != LiveMode::PanCompass && mode != LiveMode::SceneCurtain) return;
    const double ticks = std::clamp(state.seconds, 0.0, 0.5) / EffectTick;
    const QImage previous = std::exchange(state.previous, pixels);
    if (mode == LiveMode::PanCompass) {
        state.strength *= decay(0.83, ticks);
        state.drift = std::fmod(state.drift + 0.12 * state.strength * ticks, 1.0);
        if (previous.isNull() || pixels == previous) return;
        // Measure translation in a common interior window so every candidate sees the same area.
        const auto error = [&](int dx, int dy) {
            int sum = 0;
            for (int y = 5; y < 31; y += 2)
                for (int x = 5; x < 59; x += 2)
                    sum += std::abs(qGray(pixels.pixel(x, y)) - qGray(previous.pixel(x - dx, y - dy)));
            return sum;
        };
        const int still = error(0, 0);
        int best = still;
        QPointF offset;
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int score = error(dx, dy) + 12 * (std::abs(dx) + std::abs(dy));
                if (score < best) {
                    best = score;
                    offset = QPointF(dx, dy);
                }
            }
        }
        if (still - best > std::max(240, still / 4)) {
            const QPointF unit = offset / std::hypot(offset.x(), offset.y());
            state.direction = state.strength > 0.1 ? state.direction * 0.45 + unit * 0.55 : unit;
            state.strength = std::max(state.strength, std::min(1.0, (still - best) / 2400.0));
        }
        return;
    }

    std::array<int, 3> sum{}, difference{};
    int change = 0, left = 0, right = 0;
    for (int y = 0; y < 36; y += 2) {
        for (int x = 0; x < 64; x += 2) {
            const QRgb pixel = pixels.pixel(x, y);
            sum[0] += qRed(pixel);
            sum[1] += qGreen(pixel);
            sum[2] += qBlue(pixel);
            (x < 32 ? left : right) += qGray(pixel);
            if (previous.isNull()) continue;
            const QRgb old = previous.pixel(x, y);
            difference = {std::abs(qRed(pixel) - qRed(old)), std::abs(qGreen(pixel) - qGreen(old)),
                          std::abs(qBlue(pixel) - qBlue(old))};
            change += *std::max_element(difference.begin(), difference.end()) > 56;
        }
    }
    constexpr int samples = 32 * 18;
    const QRgb color = vivid(qRgb(sum[0] / samples, sum[1] / samples, sum[2] / samples));
    if (previous.isNull()) {
        state.scene = color;
    } else if (change > samples * 0.60 && state.curtain >= 0.55) {
        state.curtainFrom = state.scene;
        state.scene = color;
        state.curtainFromRight = right > left;
        state.curtain = 0;
    } else {
        state.scene = mix(state.scene, color, approach(0.15, ticks));
        state.curtain = std::min(1.0, state.curtain + 0.15 * ticks);
    }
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

QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode, MotionHistory *motion, std::optional<double> paletteTurns) {
    if (image.isNull()) return {};
    const auto pixels = image.scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const int columns = layout.lamps.size() == 4 ? 4 : 8;
    const int rows = layout.lamps.size() == 4 ? 1 : 4;
    MotionHistory transient;
    MotionHistory &state = motion ? *motion : transient;
    const double ticks = std::clamp(state.seconds, 0.0, 0.5) / EffectTick;
    trackScreen(mode, pixels, state);
    QRgb tiles[4][8]{};
    double detail[4][8]{};
    double sharpest = 0;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            // Vote by chroma rather than area so coloured details survive a grey background.
            struct Pigment { int weight = 0, r = 0, g = 0, b = 0; };
            std::array<Pigment, 12> pigments{};
            int motionWeight = 0, hotRed = 0, hotGreen = 0, hotBlue = 0;
            int edgeWeight = 0, edgeRed = 0, edgeGreen = 0, edgeBlue = 0, highlights = 0;
            int red = 0, green = 0, blue = 0, shares = 0, count = 0;
            // Project the lower screen edge across the keyboard in Screen Edge mode.
            const int top = mode == LiveMode::ScreenEdge ? 30 + y * 6 / rows : y * 36 / rows;
            const int bottom = mode == LiveMode::ScreenEdge ? 30 + (y + 1) * 6 / rows : (y + 1) * 36 / rows;
            for (int py = top; py < bottom; ++py) {
                const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(py));
                for (int px = x * 64 / columns; px < (x + 1) * 64 / columns; ++px) {
                    const QRgb pixel = line[px];
                    const int chroma = std::max({qRed(pixel), qGreen(pixel), qBlue(pixel)})
                        - std::min({qRed(pixel), qGreen(pixel), qBlue(pixel)});
                    if (mode == LiveMode::InkContour || mode == LiveMode::DepthOfField
                        || mode == LiveMode::ShadowTheatre) {
                        const int gray = qGray(pixel);
                        const QRgb horizontal = line[std::min(63, px + 1)];
                        const QRgb vertical = pixels.pixel(px, std::min(35, py + 1));
                        const QRgb bright = qGray(horizontal) > qGray(vertical) ? horizontal : vertical;
                        const QRgb ink = qGray(bright) > gray ? bright : pixel;
                        const int edge = std::max(colorDistance(pixel, horizontal), colorDistance(pixel, vertical));
                        const int weight = std::max(0, edge - 13);
                        edgeWeight += weight;
                        edgeRed += weight * qRed(ink);
                        edgeGreen += weight * qGreen(ink);
                        edgeBlue += weight * qBlue(ink);
                        highlights += gray;
                    }
                    if (mode == LiveMode::StainedGlass) {
                        const int hue = QColor(pixel).hsvHue();
                        if (hue >= 0) {
                            auto &pigment = pigments[((hue + 15) / 30) % 12];
                            pigment.weight += chroma;
                            pigment.r += chroma * qRed(pixel);
                            pigment.g += chroma * qGreen(pixel);
                            pigment.b += chroma * qBlue(pixel);
                        }
                    } else if (mode == LiveMode::MotionEmbers && motion && !motion->previous.isNull()) {
                        const QRgb old = motion->previous.pixel(px, py);
                        const int delta = colorDistance(pixel, old);
                        const int weight = std::max(0, delta - 12);
                        const QRgb spark = qGray(pixel) >= qGray(old) ? pixel : old;
                        motionWeight += weight;
                        hotRed += weight * qRed(spark);
                        hotGreen += weight * qGreen(spark);
                        hotBlue += weight * qBlue(spark);
                    }
                    // Weigh coloured pixels above grey ones so a tile takes the colour of what is
                    // on screen rather than of the muddy mix.
                    const int share = 32 + chroma;
                    red += share * qRed(pixel); green += share * qGreen(pixel); blue += share * qBlue(pixel);
                    shares += share;
                    ++count;
                }
            }
            QRgb tile = qRgb(red / shares, green / shares, blue / shares);
            if (mode == LiveMode::StainedGlass) {
                const auto &winner = *std::max_element(pigments.begin(), pigments.end(),
                    [](const Pigment &a, const Pigment &b) { return a.weight < b.weight; });
                if (winner.weight) {
                    const double coverage = std::min(1.0, winner.weight / (count * 40.0));
                    tile = qRgb(int(std::lerp(qRed(tile), winner.r / winner.weight, coverage)),
                                int(std::lerp(qGreen(tile), winner.g / winner.weight, coverage)),
                                int(std::lerp(qBlue(tile), winner.b / winner.weight, coverage)));
                }
            }
            if (mode == LiveMode::MotionEmbers && motion) {
                auto &ember = motion->embers[y * columns + x];
                const double gain = std::min(1.0, motionWeight / (count * 70.0)) / std::max(1, motionWeight);
                const QRgb hot = vivid(qRgb(int(hotRed * gain), int(hotGreen * gain), int(hotBlue * gain)));
                // Blue cools fastest, leaving a warmer tail after a bright object passes.
                const auto cool = [ticks](int channel, double perTick) { return int(channel * decay(perTick, ticks) + 1e-9); };
                tile = qRgb(std::max(qRed(hot), cool(qRed(ember), 0.94)),
                            std::max(qGreen(hot), cool(qGreen(ember), 0.85)),
                            std::max(qBlue(hot), cool(qBlue(ember), 0.72)));
                ember = tile;
            } else {
                tile = vivid(tile);
            }
            if (mode == LiveMode::InkContour) {
                const double glow = std::min(1.0, edgeWeight / (count * 20.0));
                const double scale = glow / std::max(1, edgeWeight);
                tile = qRgb(int(edgeRed * scale), int(edgeGreen * scale), int(edgeBlue * scale));
            }
            if (mode == LiveMode::DepthOfField) {
                detail[y][x] = double(edgeWeight) / count;
                sharpest = std::max(sharpest, detail[y][x]);
            }
            if (mode == LiveMode::ShadowTheatre) detail[y][x] = double(highlights) / count;
            tiles[y][x] = tile;
        }
    }
    const QRgb ambient = sceneAmbient(pixels);
    QByteArray out;
    out.reserve(layout.lamps.size() * 6 + 1);
    if (mode == LiveMode::MotionEmbers && motion) motion->previous = pixels;
    for (const QPointF &p : layout.lamps) {
        const int x = std::min(int(p.x() * columns), columns - 1);
        const int y = std::min(int(p.y() * rows), rows - 1);
        QRgb color = tiles[y][x];
        // Per-key layouts resolve local highlights inside a tile. Sample the edge strip
        // in edge mode so letterboxed content and highlights stay spatially aligned.
        if (layout.lamps.size() > 4 && (mode == LiveMode::Screen || mode == LiveMode::ScreenEdge
            || mode == LiveMode::StainedGlass || mode == LiveMode::DepthOfField)) {
            const QRgb local = keySample(pixels, p, mode == LiveMode::ScreenEdge);
            const double contrast = colorDistance(local, tiles[y][x]) / 255.0;
            color = mix(color, local, 0.35 + 0.55 * contrast);
        }
        constexpr QRgb black = 0xff000000;
        if (mode == LiveMode::SceneCurtain) {
            const double position = state.curtainFromRight ? 1 - p.x() : p.x();
            const double sweep = state.curtain >= 1 ? 1 : std::clamp(state.curtain * 1.2 - position, 0.0, 0.2) * 5;
            color = mix(state.curtainFrom, state.scene, sweep);
        } else if (mode == LiveMode::PanCompass) {
            const double position = (p.x() - 0.5) * state.direction.x() + (p.y() - 0.5) * state.direction.y();
            const double band = 0.5 + 0.5 * std::cos(2 * std::numbers::pi * (position - state.drift));
            color = mix(color, add(color, hsv(0.55 + 0.23 * position, 0.88, 0.85)), band * state.strength);
        } else if (mode == LiveMode::DepthOfField) {
            color = mix(black, color, 0.13 + 0.87 * detail[y][x] / std::max(3.0, sharpest));
        } else if (mode == LiveMode::ShadowTheatre) {
            double surround = detail[y][x];
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    surround = std::max(surround, detail[std::clamp(y + dy, 0, rows - 1)][std::clamp(x + dx, 0, columns - 1)]);
            color = mix(black, color, 0.92 * (1.0 - std::clamp((surround - detail[y][x]) / 100.0, 0.0, 1.0)));
        }
        appendRgb(out, paletteColor(overAmbient(color, ambient), p, paletteTurns));
    }
    out.append('\n');
    return out;
}

QVector<int> rearStripLamps(const LampLayout &layout) {
    if (layout.keys.size() != layout.lamps.size()) return {};
    double top = 2;  // normalised y of the highest key lamp
    for (int i = 0; i < layout.lamps.size(); ++i)
        if (layout.keys[i]) top = std::min(top, layout.lamps[i].y());
    QVector<int> out;
    if (top > 1) return out;  // no key lamps at all
    for (int i = 0; i < layout.lamps.size(); ++i)
        if (!layout.keys[i] && layout.lamps[i].y() < top) out << i;
    return out;
}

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

void overlay(QByteArray &frame, const QHash<int, QRgb> &colors) {
    for (auto it = colors.cbegin(); it != colors.cend(); ++it) {
        if (it.key() < 0 || (it.key() + 1) * 6 > frame.size() - 1) continue;
        QByteArray lamp;
        appendRgb(lamp, it.value());
        frame.replace(it.key() * 6, 6, lamp);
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
