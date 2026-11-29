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
    if (pcm.size() == AudioBlockBytes) {
        // Combine the channel powers after the FFT so out-of-phase stereo
        // content stays visible and panning does not change the band.
        for (int channel = 0; channel < AudioChannels; ++channel) {
            const Spectrum spectrum = transform(pcm, channel);
            for (size_t band = 0; band < bands.size(); ++band) {
                const int first = (edges[band] * AudioSamples + AudioRate - 1) / AudioRate;
                const int end = (edges[band + 1] * AudioSamples + AudioRate - 1) / AudioRate;
                for (int bin = first; bin < end; ++bin) bands[band] += std::norm(spectrum[bin]) / AudioChannels;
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
    QByteArray out;
    out.reserve(layout.lamps.size() * 6 + 1);
    for (const QPointF &point : layout.lamps) {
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

QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode) {
    if (image.isNull()) return {};
    const auto pixels = image.scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const int columns = layout.lamps.size() == 4 ? 4 : 8;
    const int rows = layout.lamps.size() == 4 ? 1 : 4;
    QRgb tiles[4][8]{};
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            int red = 0, green = 0, blue = 0, count = 0;
            // Project the lower screen edge across the keyboard in Screen Edge mode.
            const int top = mode == LiveMode::ScreenEdge ? 30 + y * 6 / rows : y * 36 / rows;
            const int bottom = mode == LiveMode::ScreenEdge ? 30 + (y + 1) * 6 / rows : (y + 1) * 36 / rows;
            for (int py = top; py < bottom; ++py) {
                const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(py));
                for (int px = x * 64 / columns; px < (x + 1) * 64 / columns; ++px) {
                    red += qRed(line[px]); green += qGreen(line[px]); blue += qBlue(line[px]); ++count;
                }
            }
            tiles[y][x] = qRgb(red / count, green / count, blue / count);
        }
    }
    QByteArray out;
    out.reserve(layout.lamps.size() * 6 + 1);
    for (const QPointF &p : layout.lamps) {
        const int x = std::min(int(p.x() * columns), columns - 1);
        const int y = std::min(int(p.y() * rows), rows - 1);
        appendRgb(out, tiles[y][x]);
    }
    out.append('\n');
    return out;
}

} // namespace lighting
