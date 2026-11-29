#include "../src/lightingframes.h"

#include <QJsonArray>
#include <QtEndian>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>

using namespace lighting;

static void check(bool ok, const char *what) {
    if (ok) return;
    std::cerr << what << '\n';
    std::exit(1);
}

int main() {
    const QJsonArray map{QJsonArray{2, 300, 200}, QJsonArray{0, 100, 200},
                         QJsonArray{3, 400, 200}, QJsonArray{1, 200, 200}};
    const auto lamps = streamLayout({{"lamps", 4}, {"layout", map}, {"min_update_us", 61800}});
    check(lamps.lamps == QVector<QPointF>{{0, 0.5}, {1.0 / 3, 0.5}, {2.0 / 3, 0.5}, {1, 0.5}},
          "firmware order must be remapped to lamp IDs and the full physical span");
    check(lamps.intervalMs == 62, "firmware minimum must round up");
    auto duplicate = map;
    duplicate[3] = QJsonArray{3, 200, 200};
    check(streamLayout({{"lamps", 4}, {"layout", duplicate}}).lamps.isEmpty(), "duplicate lamp ID");
    check(streamLayout({{"lamps", 3}, {"layout", map}}).lamps.isEmpty(), "count mismatch");
    check(streamLayout({{"lamps", 4}, {"layout", map}, {"min_update_us", -1}}).lamps.isEmpty(), "invalid interval");

    QImage image(64, 36, QImage::Format_RGB32);
    constexpr QRgb colors[4]{0xffff0000, 0xff00ff00, 0xff0000ff, 0xff808080};
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) image.setPixel(x, y, colors[x / 16]);
    check(screenFrame(lamps, image) == "ff000000ff000000ff808080\n", "4-zone screen projection");
    image.fill(Qt::black);
    for (int y = 0; y < 9; ++y)
        for (int x = 56; x < 64; ++x) image.setPixel(x, y, qRgb(1, 2, 3));
    const LampLayout perKey{{{1, 0}, {1, 1}, {0, 0}}};
    check(screenFrame(perKey, image) == "010203000000000000\n", "per-key screen projection uses both axes");
    check(screenFrame(lamps, {}).isEmpty(), "capture failure must not emit a black frame");

    const LampLayout effectLamps{{{0, 0}, {0.25, 0}, {0.5, 0.5}, {1, 1}}, 50, 2.0};
    const auto gradient = effectFrame(effectLamps, LiveMode::Gradient, 0);
    check(gradient == "26e6da27a5ed2864ffbd36ff\n", "gradient follows the physical lamp positions");
    check(gradient == effectFrame(effectLamps, LiveMode::Gradient, 3), "gradient stays static");
    check(effectFrame(effectLamps, LiveMode::ColorCycle, 0) == "ff0000ff0000ff0000ff0000\n", "colour cycle: one colour for all lamps");
    check(effectFrame(effectLamps, LiveMode::ColorCycle, 8) == effectFrame(effectLamps, LiveMode::ColorCycle, 0), "colour cycle period");
    for (auto mode : {LiveMode::Breathe, LiveMode::Wave, LiveMode::RainbowWave, LiveMode::SpiralRainbow, LiveMode::ColorCycle}) {
        const auto start = effectFrame(effectLamps, mode, 0);
        check(start.size() == 25 && start.endsWith('\n'), "effect sends one color per lamp");
        check(start != effectFrame(effectLamps, mode, 0.5), "effect changes over time");
    }

    QByteArray pcm(AudioBlockBytes, '\0');
    bool hasSignal = true;
    check(audioFrame(lamps, pcm, &hasSignal) == "000000000000000000000000\n" && !hasSignal, "digital silence");
    check(audioFrame(lamps, pcm.left(1)) == audioFrame(lamps, pcm), "incomplete audio block");
    for (int i = 0; i < AudioSamples; ++i) {
        const double value = 24000 * std::sin(2 * std::numbers::pi * 128 * i / AudioSamples);
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian<qint16>(qint16(value), sample);
        qToLittleEndian<qint16>(qint16(-value), sample + sizeof(qint16));
    }
    const auto frame = audioFrame(lamps, pcm, &hasSignal);
    check(hasSignal, "out-of-phase stereo preserves playback signal");
    check(frame.size() == 25 && frame.endsWith('\n'), "frame wire format");
    check(frame.left(18) == QByteArray(18, '0') && frame.mid(18, 6) != "000000",
          "a 6 kHz playback tone lights the high-frequency zone only");
    for (int i = 0; i < AudioSamples; ++i) {
        const auto value = qint16(300 * std::sin(2 * std::numbers::pi * 47 * i / AudioRate));
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian<qint16>(value, sample);
        qToLittleEndian<qint16>(value, sample + sizeof(qint16));
    }
    const auto bass = audioFrame(lamps, pcm, &hasSignal);
    check(hasSignal && bass.startsWith("1") && bass.mid(6) == QByteArray(18, '0') + '\n',
          "quiet bass is visible in the lowest zone");
    AudioLevels levels;
    const auto beat = audioFrame(lamps, pcm, nullptr, &levels);
    check(beat == bass, "smoothing passes a rising level through unchanged");
    const QByteArray silence(AudioBlockBytes, '\0');
    const auto fading = audioFrame(lamps, silence, nullptr, &levels);
    check(fading.left(6) != "000000" && fading.left(6) < beat.left(6) && fading.mid(6) == QByteArray(18, '0') + '\n',
          "after a beat the zone fades instead of going dark at once");
    for (int i = 0; i < 40; ++i) audioFrame(lamps, silence, nullptr, &levels);
    check(audioFrame(lamps, silence, nullptr, &levels) == "000000000000000000000000\n", "the fade ends in black");
}
