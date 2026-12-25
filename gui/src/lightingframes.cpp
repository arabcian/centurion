#include "lightingframes.h"
#include "soundeffects.h"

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
    hearSound(state, whole ? pcm : QByteArray(), paletteTurns.has_value());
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
    if (mode == LiveMode::SoundLoom) {
        // One row for every two ticks: the picture falls at the same speed at any frame rate.
        state.rowTicks += ticks / 2;
        std::array<double, AudioBands> row{};
        // A beat is a broad glowing bar.
        const double kick = state.ear.pulse(state.beats[0], 0.07, 0.06);
        for (int band = 0; band < AudioBands; ++band) row[band] = std::max(lit(bands[band]), 0.9 * kick * std::exp(-band / 4.0));
        if (state.rowTicks >= 1) {
            const auto steps = std::min(size_t(state.rowTicks), state.rows.size());
            state.rowTicks -= std::floor(state.rowTicks);
            std::move_backward(state.rows.begin(), state.rows.end() - steps, state.rows.end());
            std::fill_n(state.rows.begin(), steps, row);
        } else {
            for (int band = 0; band < AudioBands; ++band) state.rows[0][band] = std::max(state.rows[0][band], row[band]);
        }
    }
    return drawSound(layout, mode, state);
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
