#include "lightingframes.h"

#include <QJsonArray>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>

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
    constexpr std::array edges{35, 140, 280, 560, 1120, 2240, 4480, 8960, 16000};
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
    const int columns = layout.lamps.size() == 4 ? 4 : AudioBands;
    std::array<double, AudioBands> brightness{};
    for (int column = 0; column < columns; ++column) {
        const double energy = columns == 4 ? bands[column * 2] + bands[column * 2 + 1] : bands[column];
        brightness[column] = std::sqrt(std::clamp((level(energy) - noiseFloor) / (1.0 - noiseFloor), 0.0, 1.0));
        if (levels) {
            // Fast attack, slow release: at 20 frames/s a beat fades over about half a second
            // instead of flickering off on the next frame.
            constexpr double release = 0.8;
            brightness[column] = levels->bands[column] = std::max(brightness[column], levels->bands[column] * release);
        }
    }
    AudioLevels transient;
    AudioLevels &state = levels ? *levels : transient;
    if (mode == LiveMode::SoundLoom) {
        std::move_backward(state.history.begin(), state.history.end() - 1, state.history.end());
        const auto intensity = [&](double power) {
            return std::sqrt(std::clamp(level(power) - noiseFloor, 0.0, 1.0));
        };
        state.history.front() = {intensity(bands[0] + bands[1]), intensity(bands[2] + bands[3] + bands[4]),
                                 intensity(bands[5] + bands[6] + bands[7])};
    } else if (mode == LiveMode::StereoWings) {
        for (int ch = 0; ch < AudioChannels; ++ch) {
            const double peak = std::sqrt(std::clamp(level(channelPower[ch]) - noiseFloor, 0.0, 1.0));
            state.stereo[ch] = std::max(peak, state.stereo[ch] * 0.84);
        }
    }
    QByteArray out;
    out.reserve(layout.lamps.size() * 6 + 1);
    for (const QPointF &point : layout.lamps) {
        if (mode == LiveMode::SoundLoom) {
            // Scan recent bass, vocal and treble energy from left to right as coloured threads.
            const double age = point.x() * (state.history.size() - 1);
            const size_t i = size_t(age);
            const auto &next = state.history[std::min(i + 1, state.history.size() - 1)];
            std::array<double, 3> thread{};
            for (size_t band = 0; band < thread.size(); ++band) {
                const double distance = point.y() - (1.0 - 0.5 * band);
                thread[band] = std::lerp(state.history[i][band], next[band], age - i)
                    * (0.45 + 0.55 * std::exp(-7 * distance * distance));
            }
            appendRgb(out, qRgb(int(255 * thread[0]), int(230 * thread[1]), int(255 * thread[2])));
            continue;
        }
        if (mode == LiveMode::StereoWings) {
            const double pan = 2 * point.x() - 1;
            const double power = pan == 0 ? std::max(state.stereo[0], state.stereo[1]) : state.stereo[pan > 0];
            const double tip = std::abs(pan) + 0.12 * std::abs(2 * point.y() - 1);
            const double glow = power * std::clamp(1.0 + 4.0 * (power - tip), 0.0, 1.0);
            appendRgb(out, QColor::fromHsvF(pan < 0 ? 0.51f : 0.08f,
                                            float(0.95 - 0.50 * std::exp(-9 * std::abs(tip - power))), float(glow)).rgb());
            continue;
        }
        if (mode == LiveMode::BassBloom) {
            const double bass = brightness[0];
            const double radius = std::hypot(2.0 * point.x() - 1.0, (2.0 * point.y() - 1.0) / layout.aspect);
            const float glow = float(bass * std::clamp(1.0 + bass - radius, 0.0, 1.0));
            appendRgb(out, QColor::fromHsvF(float(0.85 + 0.12 * bass), 0.85f, glow).rgb());
            continue;
        }
        const int column = std::min(int(point.x() * columns), columns - 1);
        appendRgb(out, QColor::fromHsvF(float(column) * 0.78f / float(columns - 1), 1.0f, float(brightness[column])).rgb());
    }
    out.append('\n');
    return out;
}

// LampArray effect behavior adapted from Lenovo Legion Toolkit's BasicEffects
// and AdvancedEffects. Use the detected lamp layout for spatial effects.
QByteArray effectFrame(const LampLayout &layout, LiveMode mode, double seconds) {
    constexpr double turn = 2.0 * std::numbers::pi;
    if (mode != LiveMode::SpiralRainbow) return {};
    const auto rainbow = [](double cycles) {
        return QColor::fromHsvF(float(cycles - std::floor(cycles)), 1.0f, 1.0f).rgb();
    };

    QByteArray frame;
    frame.reserve(layout.lamps.size() * 6 + 1);
    for (const auto &lamp : layout.lamps) {
        const double x = lamp.x() - 0.5;
        const double y = (lamp.y() - 0.5) / layout.aspect;
        appendRgb(frame, rainbow(std::atan2(y, x) / turn + seconds / 5.0 + 2.0 * std::hypot(x, y)));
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
            int red = 0, green = 0, blue = 0, count = 0;
            // Project the lower screen edge across the keyboard in Screen Edge mode.
            const int top = mode == LiveMode::ScreenEdge ? 30 + y * 6 / rows : y * 36 / rows;
            const int bottom = mode == LiveMode::ScreenEdge ? 30 + (y + 1) * 6 / rows : (y + 1) * 36 / rows;
            for (int py = top; py < bottom; ++py) {
                const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(py));
                for (int px = x * 64 / columns; px < (x + 1) * 64 / columns; ++px) {
                    const QRgb pixel = line[px];
                    if (mode == LiveMode::StainedGlass) {
                        const QColor color(pixel);
                        const int hue = color.hsvHue();
                        if (hue >= 0) {
                            const int chroma = color.value() - std::min({qRed(pixel), qGreen(pixel), qBlue(pixel)});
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
                    red += qRed(line[px]); green += qGreen(line[px]); blue += qBlue(line[px]); ++count;
                }
            }
            QRgb tile = qRgb(red / count, green / count, blue / count);
            if (mode == LiveMode::StainedGlass) {
                const auto &winner = *std::max_element(pigments.begin(), pigments.end(),
                    [](const Pigment &a, const Pigment &b) { return a.weight < b.weight; });
                if (winner.weight) {
                    const double coverage = std::min(1.0, winner.weight / (count * 40.0));
                    tile = qRgb(int(std::lerp(qRed(tile), winner.r / winner.weight, coverage)),
                                int(std::lerp(qGreen(tile), winner.g / winner.weight, coverage)),
                                int(std::lerp(qBlue(tile), winner.b / winner.weight, coverage)));
                }
            } else if (mode == LiveMode::MotionEmbers && motion) {
                auto &ember = motion->embers[y * columns + x];
                const double gain = std::min(1.0, motionWeight / (count * 70.0)) / std::max(1, motionWeight);
                // Blue cools fastest, leaving a warmer tail after a bright object passes.
                tile = qRgb(std::max(int(hotRed * gain), qRed(ember) * 91 / 100),
                            std::max(int(hotGreen * gain), qGreen(ember) * 85 / 100),
                            std::max(int(hotBlue * gain), qBlue(ember) * 78 / 100));
                ember = tile;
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
