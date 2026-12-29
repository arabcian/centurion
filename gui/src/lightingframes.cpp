#include "lightingframes.h"
#include "screenpicture.h"
#include "soundeffects.h"

#include <QJsonArray>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <charconv>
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
    constexpr char hex[] = "0123456789abcdef";
    for (const int channel : {qRed(color), qGreen(color), qBlue(color)}) {
        *to++ = hex[channel >> 4];
        *to++ = hex[channel & 15];
    }
    return to;
}

// A factor of `perTick` per tick, applied over `ticks` ticks.
static double decay(double perTick, double ticks) { return std::pow(perTick, ticks); }
// The share of the way to a target covered in `ticks` ticks when `perTick` of it is covered each tick.
static double approach(double perTick, double ticks) { return 1.0 - std::pow(1.0 - perTick, ticks); }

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

// Only these four draw the spectrum; the others need no more than the ear.
static bool drawsSpectrum(LiveMode mode) {
    return mode == LiveMode::Audio || mode == LiveMode::SoundLoom || mode == LiveMode::StereoWings || mode == LiveMode::ChordGarden;
}

void hearAudio(const LampLayout &layout, const QByteArray &pcm, AudioLevels &state, LiveMode mode, bool changeColors, bool *hasSignal) {
    const bool whole = pcm.size() >= AudioBlockBytes && pcm.size() % AudioSampleBytes == 0;
    hearSound(state, whole ? pcm : QByteArray(), changeColors);
    if (!drawsSpectrum(mode)) {
        if (hasSignal) *hasSignal = std::ranges::any_of(state.ear.level, [](double level) { return level > 0; });
        return;
    }
    // About half an octave per band, each at least one FFT bin wide.
    constexpr std::array edges{35, 80, 125, 175, 250, 350, 500, 700, 1000, 1400, 2000, 2800, 4000, 5600, 8000, 11300, 16000};
    std::array<double, AudioBands> bands{};
    static_assert(edges.size() - 1 == AudioBands);
    std::array<double, AudioChannels> channelPower{};
    std::array<double, 12> pitches{};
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
}

bool thriftyFrame(const AudioLevels &state, unsigned drawnBeats, double seconds) {
    return state.beats[0].count != drawnBeats || seconds >= state.gap / 3;
}

QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal, AudioLevels *levels, LiveMode mode, std::optional<double> paletteTurns) {
    AudioLevels transient;
    AudioLevels &state = levels ? *levels : transient;
    hearAudio(layout, pcm, state, mode, paletteTurns.has_value(), hasSignal);
    return drawSound(layout, mode, state);
}

QByteArray syncFrame(const LampLayout &layout, const AudioLevels &levels) {
    const int light = int(std::lround(8 + 232 * levels.ear.pulse(levels.ear.beat, 0.07, 0.04)));
    QByteArray out(layout.lamps.size() * 6 + 1, Qt::Uninitialized);
    char *to = out.data();
    for (qsizetype i = 0; i < layout.lamps.size(); ++i) to = writeRgb(to, qRgb(light, light, light));
    *to = '\n';
    return out;
}

static QRgb mix(QRgb a, QRgb b, double weight) {
    return qRgb(int(std::lerp(qRed(a), qRed(b), weight)), int(std::lerp(qGreen(a), qGreen(b), weight)),
                int(std::lerp(qBlue(a), qBlue(b), weight)));
}

QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode, MotionHistory *motion, std::optional<double> paletteTurns) {
    if (image.isNull()) return {};
    MotionHistory transient;
    MotionHistory &state = motion ? *motion : transient;
    if (!state.show || state.mode != mode) state.show = screenShow(mode), state.mode = mode;
    if (!state.show) return {};
    const bool small = image.size() == QSize(PictureWidth, PictureHeight) && image.format() == QImage::Format_RGB32;
    return state.show->frame(layout, small ? image : screenPicture(image), state.sound, state.seconds, paletteTurns);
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
    out.reserve(frame.size() / 6);
    for (const char *at = frame.constData(), *end = at + frame.size(); end - at >= 6; at += 6) {
        uint rgb = 0;
        if (std::from_chars(at, at + 6, rgb, 16).ptr != at + 6) break;
        out.append(0xff000000 | rgb);
    }
    return out;
}

} // namespace lighting
