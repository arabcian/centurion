#pragma once
// Screens to try the effects on, all of them moving: a game, a film with black bars and a page that is scrolled.
#include <QImage>
#include <QPainter>
#include <algorithm>
#include <cmath>

namespace samples {

constexpr int Width = 320, Height = 180, Bar = 23;  // the film's black bars

// The same number for the same seed, 0..1.
inline double scattered(unsigned seed) {
    seed = (seed ^ 61) ^ (seed >> 16);
    seed *= 9;
    seed ^= seed >> 4;
    seed *= 0x27d4eb2d;
    seed ^= seed >> 15;
    return seed / 4294967296.0;
}

inline QImage plain(const QColor &color) {
    QImage image(Width, Height, QImage::Format_RGB32);
    image.fill(color);
    return image;
}

/// The camera follows a red hero past hills under a blue sky, with a cyan friend, a status display and, from 3 to 3.5 s,
/// an explosion on the right.
inline QImage game(double t) {
    QImage image = plain(Qt::black);
    QPainter p(&image);
    QLinearGradient sky(0, 0, 0, 100);
    sky.setColorAt(0, QColor(40, 90, 190));
    sky.setColorAt(1, QColor(150, 190, 225));
    p.fillRect(0, 0, Width, 100, sky);
    p.setPen(Qt::NoPen);
    const double way = 26 * t;
    p.setBrush(QColor(255, 215, 120));
    p.drawEllipse(QPointF(250 - way * 0.1, 35), 14, 14);
    for (int hill = 0; hill < 12; ++hill) {
        p.setBrush(hill % 2 ? QColor(70, 105, 60) : QColor(95, 125, 70));
        p.drawEllipse(QPointF(hill * 60 - std::fmod(way, 120), 110), 50, 30);
    }
    p.fillRect(0, 105, Width, 75, QColor(105, 90, 60));
    for (int stone = 0; stone < 14; ++stone)
        p.fillRect(QRectF(stone * 40 - std::fmod(way * 1.6, 40) - 20, 130 + 12 * (stone % 3), 14, 8), QColor(140, 120, 80));
    p.fillRect(QRectF(150 + 60 * std::sin(1.4 * t), 95 - 8 * std::abs(std::sin(6 * t)), 18, 36), QColor(200, 35, 40));
    p.fillRect(QRectF(60 + 25 * std::sin(0.9 * t), 90, 14, 30), QColor(30, 200, 220));
    if (t > 3 && t < 3.5) {
        p.setBrush(QColor(255, 180, 60));
        p.drawEllipse(QPointF(230, 95), 180 * (t - 3) + 8, 180 * (t - 3) + 8);
    }
    p.fillRect(8, 168, 70, 6, QColor(210, 40, 40));
    p.fillRect(8, 160, 50, 5, QColor(60, 200, 90));
    p.fillRect(270, 8, 42, 30, QColor(30, 40, 45));
    return image;
}

/// A dark street with an orange and a cyan lamp, then, from 2.6 s, a bright warm room. Between two black bars unless
/// `bars` is false, and with the noise of a film unless `noise` is false.
inline QImage film(double t, bool bars = true, bool noise = true) {
    QImage image = plain(Qt::black);
    const QRect scene(0, Bar, Width, Height - 2 * Bar);
    QPainter p(&image);
    p.setPen(Qt::NoPen);
    if (t < 2.6) {
        p.fillRect(scene, QColor(9, 11, 17));
        const auto lamp = [&](QPointF at, double size, QColor bright, QColor dim) {
            QRadialGradient glow(at, size);
            glow.setColorAt(0, bright);
            glow.setColorAt(0.25, dim);
            glow.setColorAt(1, QColor(9, 11, 17, 0));
            p.fillRect(scene, glow);
        };
        lamp({70 + 6 * t, 70}, 50, QColor(240, 130, 40), QColor(110, 50, 14));
        lamp({240, 85}, 40, QColor(40, 200, 210), QColor(12, 62, 70));
    } else {
        p.fillRect(scene, QColor(196, 150, 100));
        p.fillRect(0, 110, Width, 47, QColor(120, 60, 35));
        p.fillRect(200, 40, 60, 60, QColor(235, 235, 215));
        p.fillRect(60 + int(12 * (t - 2.6)), 60, 30, 80, QColor(40, 60, 120));
        p.fillRect(130, 90, 40, 50, QColor(50, 120, 60));
    }
    p.end();
    const auto frame = unsigned(std::lround(t * 20));
    for (int y = scene.top(); noise && y <= scene.bottom(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < Width; ++x) {
            const auto grain = [&](unsigned seed) { return int(11 * (scattered(frame * seed + unsigned(y * Width + x)) - 0.5)); };
            const int one = grain(60000), other = grain(90001);
            line[x] = qRgb(std::clamp(qRed(line[x]) + one, 0, 255), std::clamp(qGreen(line[x]) + other, 0, 255), std::clamp(qBlue(line[x]) - one, 0, 255));
        }
    }
    return bars ? image : image.copy(scene).scaled(Width, Height);
}

/// A pale page with a dark blue side bar and a picture, orange over green, scrolled a little every 1.2 s.
inline QImage page(double t) {
    QImage image = plain(QColor(242, 243, 246));
    QPainter p(&image);
    p.fillRect(0, 0, 52, Height, QColor(38, 60, 110));
    p.fillRect(0, 0, Width, 12, QColor(60, 62, 70));
    const double scrolled = 60 * (std::floor(t / 1.2) + std::min(1.0, std::fmod(t, 1.2) / 0.3));
    for (int line = 0; line < 60; ++line)
        if (const double y = 20 + line * 9 - scrolled; y > 12) p.fillRect(QRectF(70, y, 90 + 60 * scattered(unsigned(line)), 3), QColor(90, 92, 100));
    p.fillRect(QRectF(236, 130 - 0.3 * scrolled, 70, 50), QColor(225, 90, 50));
    p.fillRect(QRectF(236, 155 - 0.3 * scrolled, 70, 25), QColor(60, 150, 90));
    return image;
}

} // namespace samples
