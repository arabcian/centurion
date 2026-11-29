#include "lightingframes.h"

#include <QJsonArray>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <numeric>

namespace lighting {

LampLayout streamLayout(const QJsonObject &status) {
    constexpr int maxLamps = 1024;
    const int lamps = status.value("lamps").toInt();
    const auto map = status.value("layout").toArray();
    if (lamps <= 0 || lamps > maxLamps || map.size() != lamps) return {};
    QVector<QPointF> points(lamps, QPointF(-1, -1));
    QPointF low(4294967295.0, 4294967295.0), high;
    for (const auto &entry : map) {
        const auto row = entry.toArray();
        if (row.size() != 3) return {};
        const int id = row.at(0).toInt(-1);
        const double x = row.at(1).toDouble(-1), y = row.at(2).toDouble(-1);
        if (id < 0 || id >= lamps || points[id].x() >= 0 ||
            !(x >= 0 && x <= 4294967295.0 && y >= 0 && y <= 4294967295.0)) return {};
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
    return {std::move(points), std::max(50, int(std::ceil(intervalUs / 1000.0))),
            width > 0 && height > 0 ? width / height : 1.0};
}

static void appendRgb(QByteArray &out, QRgb color) {
    constexpr char hex[] = "0123456789abcdef";
    for (int channel : {qRed(color), qGreen(color), qBlue(color)}) {
        out.append(hex[channel >> 4]);
        out.append(hex[channel & 15]);
    }
}

// The hue wraps around the colour wheel; saturation and value are clamped.
static QRgb hsv(double hue, double saturation, double value) {
    return QColor::fromHsvF(float(hue - std::floor(hue)), float(std::clamp(saturation, 0.0, 1.0)),
                            float(std::clamp(value, 0.0, 1.0))).rgb();
}

// Additive light mixing, saturating at white.
static QRgb add(QRgb a, QRgb b) {
    return qRgb(std::min(255, qRed(a) + qRed(b)), std::min(255, qGreen(a) + qGreen(b)),
                std::min(255, qBlue(a) + qBlue(b)));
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

QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal, AudioLevels *levels, LiveMode mode) {
    // About half an octave per band, each at least one FFT bin wide.
    constexpr std::array edges{35, 80, 125, 175, 250, 350, 500, 700, 1000, 1400, 2000, 2800, 4000, 5600, 8000, 11300, 16000};
    std::array<double, AudioBands> bands{};
    static_assert(edges.size() - 1 == AudioBands);
    std::array<double, AudioChannels> channelPower{};
    if (pcm.size() == AudioBlockBytes) {
        // Combine the channel powers after the FFT so out-of-phase stereo
        // content stays visible and panning does not change the band.
        for (int channel = 0; channel < AudioChannels; ++channel) {
            const Spectrum spectrum = transform(pcm, channel);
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
    constexpr double noiseFloor = 0.002;
    const auto level = [](double energy) { return std::sqrt(energy) * 6.0 / AudioSamples; };
    if (hasSignal) *hasSignal = level(*std::max_element(bands.begin(), bands.end())) > noiseFloor;
    // Music carries less energy per band the higher it goes. Tilt the bands above 250 Hz up by
    // 3 dB per octave so vocals and cymbals raise their bars as visibly as the kick drum.
    for (int band = 4; band < AudioBands; ++band) bands[band] *= std::sqrt(double(edges[band]) * edges[band + 1]) / 250.0;
    // The equalizer draws one bar per band. Zone keyboards and the other effects use four
    // groups: bass, low mids, high mids and treble.
    const bool zoned = layout.lamps.size() == 4;
    const int columns = mode == LiveMode::Audio && !zoned ? AudioBands : 4;
    std::array<double, AudioBands> energy{}, brightness{};
    for (int column = 0; column < columns; ++column) {
        for (int band = column * AudioBands / columns; band < (column + 1) * AudioBands / columns; ++band)
            energy[column] += bands[band];
        brightness[column] = std::sqrt(std::clamp((level(energy[column]) - noiseFloor) / (1.0 - noiseFloor), 0.0, 1.0));
        if (levels) {
            // Fast attack, slow release: at 20 frames/s a beat fades over about half a second
            // instead of flickering off on the next frame.
            constexpr double release = 0.8;
            brightness[column] = levels->bands[column] = std::max(brightness[column], levels->bands[column] * release);
        }
    }
    AudioLevels transient;
    AudioLevels &state = levels ? *levels : transient;
    // A peak cap falls a little each frame, slower than the bar it sits on.
    for (int column = 0; column < columns; ++column)
        state.peaks[column] = std::max(brightness[column], state.peaks[column] - 0.035);
    if (mode == LiveMode::SoundLoom) {
        std::move_backward(state.history.begin(), state.history.end() - 1, state.history.end());
        const auto intensity = [&](double power) {
            return std::sqrt(std::clamp(level(power) - noiseFloor, 0.0, 1.0));
        };
        state.history.front() = {intensity(energy[0]), intensity(energy[1] + energy[2]), intensity(energy[3]), state.hue};
    } else if (mode == LiveMode::StereoWings) {
        for (int ch = 0; ch < AudioChannels; ++ch) {
            const double peak = std::sqrt(std::clamp(level(channelPower[ch]) - noiseFloor, 0.0, 1.0));
            state.stereo[ch] = std::max(peak, state.stereo[ch] * 0.84);
        }
    }
    QByteArray out;
    out.reserve(layout.lamps.size() * 6 + 1);
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        const QPointF &point = layout.lamps[lamp];
        if (mode == LiveMode::SoundLoom) {
            // Recent bass, mids and treble scroll from left to right as three threads in triadic
            // colours; a key takes the colour of the strongest thread over it, so the colours never
            // mix to grey. A sample keeps its colour as it travels.
            const double age = point.x() * (state.history.size() - 1);
            const size_t i = size_t(age);
            const auto &next = state.history[std::min(i + 1, state.history.size() - 1)];
            QRgb color = qRgb(0, 0, 0);
            double strongest = 0;
            for (size_t band = 0; band < 3; ++band) {
                const double distance = point.y() - (1.0 - 0.5 * band);
                const double strength = std::lerp(state.history[i][band], next[band], age - i)
                    * (zoned ? 1.0 : std::exp(-9 * distance * distance));
                if (strength <= strongest) continue;
                strongest = strength;
                color = hsv(state.history[i][3] + band / 3.0, 1.0 - 0.3 * strength, strength);
            }
            appendRgb(out, color);
            continue;
        }
        if (mode == LiveMode::StereoWings) {
            // Complementary wings whose colour sweeps outwards along the feathers (at first cyan to
            // violet on the left, amber to magenta on the right); the leading edge burns white.
            const double pan = 2 * point.x() - 1;
            const double power = pan == 0 ? std::max(state.stereo[0], state.stereo[1]) : state.stereo[pan > 0];
            const double tip = std::abs(pan) + 0.12 * std::abs(2 * point.y() - 1);
            const double glow = power * std::clamp(1.0 + 4.0 * (power - tip), 0.0, 1.0);
            const double hue = state.hue + (pan < 0 ? 0.56 + 0.2 * tip : 0.06 - 0.2 * tip);
            appendRgb(out, hsv(hue, 0.95 - 0.6 * std::exp(-9 * std::abs(tip - power)), glow));
            continue;
        }
        if (mode == LiveMode::BassBloom) {
            // At first a hot pink core cooling through violet to an electric blue rim. The mids shift
            // the colours, and treble scatters sparks in the complementary colour.
            const double bass = brightness[0];
            const double radius = std::hypot(2.0 * point.x() - 1.0, (2.0 * point.y() - 1.0) / layout.aspect);
            const double glow = bass * std::clamp(1.0 + bass - radius, 0.0, 1.0);
            const double hue = state.hue + 0.92 - 0.35 * radius + 0.15 * (brightness[1] + brightness[2]);
            QRgb color = hsv(hue, 1.0 - 0.4 * glow * glow, std::pow(glow, 0.75));
            if (sparkle(lamp, state.frame) < 0.35 * brightness[3]) color = add(color, hsv(hue + 0.5, 0.35, brightness[3]));
            appendRgb(out, color);
            continue;
        }
        // A rainbow runs across the bars and turns with the music.
        const int column = std::min(int(point.x() * columns), columns - 1);
        const double height = brightness[column];
        const double hue = state.hue + 0.8 * column / (columns - 1);
        if (zoned) {
            // A zone shows its whole level and flashes towards white on loud hits.
            appendRgb(out, hsv(hue, 1.0 - 0.4 * height * height, height));
            continue;
        }
        // Graphic equalizer: each bar rises from the bottom row with a soft top and climbs a third
        // of the colour wheel on its way up; a cap in the complementary colour marks its recent peak.
        const double rise = 1.0 - point.y();
        constexpr double soft = 0.25;
        const double lit = std::clamp((height * (1 + soft) - rise) / soft, 0.0, 1.0);
        const double peak = state.peaks[column];
        const double cap = peak > 0.05 ? std::clamp(1.0 - std::abs(rise - peak) / 0.15, 0.0, 1.0) : 0.0;
        appendRgb(out, add(hsv(hue + 0.3 * rise, 1.0, lit), hsv(hue + 0.3 * rise + 0.5, 0.4, cap)));
    }
    out.append('\n');
    const double loudness = std::accumulate(brightness.begin(), brightness.begin() + columns, 0.0) / columns;
    state.hue = std::fmod(state.hue + 0.003 + 0.012 * loudness, 1.0);
    ++state.frame;
    return out;
}

// LampArray effect behavior adapted from Lenovo Legion Toolkit's BasicEffects
// and AdvancedEffects. Use the detected lamp layout for spatial effects.
QByteArray effectFrame(const LampLayout &layout, LiveMode mode, double seconds) {
    constexpr double turn = 2.0 * std::numbers::pi;
    if (mode != LiveMode::SpiralRainbow) return {};

    QByteArray frame;
    frame.reserve(layout.lamps.size() * 6 + 1);
    for (const auto &lamp : layout.lamps) {
        const double x = lamp.x() - 0.5;
        const double y = (lamp.y() - 0.5) / layout.aspect;
        const double angle = std::atan2(y, x) / turn, radius = std::hypot(x, y);
        // Two bright arms sweep around with darker valleys between them, so the spiral reads as motion.
        const double arms = 0.5 + 0.5 * std::cos(turn * (2 * angle + 3 * radius - seconds / 2));
        appendRgb(frame, hsv(angle + seconds / 5.0 + 2.0 * radius, 1.0, 0.4 + 0.6 * arms));
    }
    frame.append('\n');
    return frame;
}

QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode, MotionHistory *motion) {
    if (image.isNull()) return {};
    const auto pixels = image.scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const int columns = layout.lamps.size() == 4 ? 4 : 8;
    const int rows = layout.lamps.size() == 4 ? 1 : 4;
    QRgb tiles[4][8]{};
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            // Vote by chroma rather than area so coloured details survive a grey background.
            struct Pigment { int weight = 0, r = 0, g = 0, b = 0; };
            std::array<Pigment, 12> pigments{};
            int motionWeight = 0, hotRed = 0, hotGreen = 0, hotBlue = 0;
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
                        const int delta = std::max({std::abs(qRed(pixel) - qRed(old)), std::abs(qGreen(pixel) - qGreen(old)),
                                                    std::abs(qBlue(pixel) - qBlue(old))});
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
                tile = qRgb(std::max(qRed(hot), qRed(ember) * 91 / 100),
                            std::max(qGreen(hot), qGreen(ember) * 85 / 100),
                            std::max(qBlue(hot), qBlue(ember) * 78 / 100));
                ember = tile;
            } else {
                tile = vivid(tile);
            }
            tiles[y][x] = tile;
        }
    }
    QByteArray out;
    out.reserve(layout.lamps.size() * 6 + 1);
    if (mode == LiveMode::MotionEmbers && motion) motion->previous = pixels;
    for (const QPointF &p : layout.lamps) {
        const int x = std::min(int(p.x() * columns), columns - 1);
        const int y = std::min(int(p.y() * rows), rows - 1);
        appendRgb(out, tiles[y][x]);
    }
    out.append('\n');
    return out;
}

} // namespace lighting
