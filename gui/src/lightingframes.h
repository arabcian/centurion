#pragma once

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QVector>
#include <array>

namespace lighting {

inline constexpr int AudioSamples = 1024;
inline constexpr int AudioRate = 48000;
inline constexpr int AudioChannels = 2;
inline constexpr int AudioSampleBytes = AudioChannels * sizeof(qint16);
inline constexpr int AudioBlockBytes = AudioSamples * AudioSampleBytes;

inline constexpr int AudioBands = 16;

enum class LiveMode { Off, Audio, Screen, BassBloom, ScreenEdge, SpiralRainbow, SoundLoom, StereoWings, MotionEmbers, StainedGlass };

struct LampLayout {
    QVector<QPointF> lamps;
    int intervalMs = 50;
    double aspect = 1.0;
};

/// Band brightness carried between audio frames: a band rises at once and fades out slowly,
/// an equalizer peak cap falls behind it, and the palette turns faster while the music is loud.
struct AudioLevels {
    std::array<double, AudioBands> bands{};
    std::array<double, AudioBands> peaks{};
    /// Sound loom rows: bass, mids, treble and the hue they were woven with.
    std::array<std::array<double, 4>, 16> history{};
    std::array<double, 2> stereo{};
    double hue = 0;
    unsigned frame = 0;
};

struct MotionHistory {
    QImage previous;
    std::array<QRgb, 32> embers{};
};

LampLayout streamLayout(const QJsonObject &status);
QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal = nullptr,
                      AudioLevels *levels = nullptr, LiveMode mode = LiveMode::Audio);
QByteArray effectFrame(const LampLayout &layout, LiveMode mode, double seconds);
QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode = LiveMode::Screen,
                       MotionHistory *motion = nullptr);

} // namespace lighting
