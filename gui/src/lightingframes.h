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

inline constexpr int AudioBands = 8;

enum class LiveMode { Off, Audio, Screen, BassBloom, ScreenEdge, SpiralRainbow, SoundLoom, StereoWings, MotionEmbers, StainedGlass };

struct LampLayout {
    QVector<QPointF> lamps;
    int intervalMs = 50;
    double aspect = 1.0;
};

/// Band brightness carried between audio frames: a band rises at once and fades out slowly.
struct AudioLevels {
    std::array<double, AudioBands> bands{};
    std::array<std::array<double, 3>, 16> history{};
    std::array<double, 2> stereo{};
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
