#pragma once

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QVector>

namespace lighting {

inline constexpr int AudioSamples = 1024;
inline constexpr int AudioRate = 48000;
inline constexpr int AudioChannels = 2;
inline constexpr int AudioSampleBytes = AudioChannels * sizeof(qint16);
inline constexpr int AudioBlockBytes = AudioSamples * AudioSampleBytes;

struct LampLayout {
    QVector<QPointF> lamps;
    int intervalMs = 50;
};

LampLayout streamLayout(const QJsonObject &status);
QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal = nullptr);
QByteArray screenFrame(const LampLayout &layout, const QImage &image);

} // namespace lighting
