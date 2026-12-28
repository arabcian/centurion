#pragma once

#include <QImage>
#include <algorithm>
#include <array>

namespace lighting {

/// The screen effects look at a picture of this size: about one pixel for every quarter of a key.
inline constexpr int PictureWidth = 64, PictureHeight = 36;

/// Shrinks a screen (any size, any aspect) to that picture. Every pixel is the mean of up to 6x6 places spread evenly over
/// its part of the screen, so nothing larger than a letter falls between them and a 4K screen costs no more than a small
/// one. The result never shares the memory of `screen`.
inline QImage screenPicture(const QImage &screen) {
    if (screen.isNull()) return {};
    bool redFirst = false;
    switch (screen.format()) {
    case QImage::Format_RGB32: case QImage::Format_ARGB32: case QImage::Format_ARGB32_Premultiplied: break;
    case QImage::Format_RGBX8888: case QImage::Format_RGBA8888: case QImage::Format_RGBA8888_Premultiplied: redFirst = true; break;
    default: {
        const QImage converted = screen.convertToFormat(QImage::Format_RGB32);
        return converted.isNull() ? converted : screenPicture(converted);
    }
    }
    constexpr int Most = 6;
    const int across = std::clamp(screen.width() / PictureWidth, 1, Most), down = std::clamp(screen.height() / PictureHeight, 1, Most);
    // Every other line looks a little to the side, so that a thin upright line is not missed by all of them.
    std::array<std::array<int, PictureWidth * Most>, 2> columns;
    const int places = PictureWidth * across, lines = PictureHeight * down;
    for (int i = 0; i < places; ++i)
        for (int side = 0; side < 2; ++side) columns[size_t(side)][size_t(i)] = int(qint64(4 * i + 1 + 2 * side) * screen.width() / (4 * places));
    QImage picture(PictureWidth, PictureHeight, QImage::Format_RGB32);
    if (picture.isNull()) return picture;
    const uint count = uint(across * down);
    for (int y = 0; y < PictureHeight; ++y) {
        std::array<std::array<uint, 3>, PictureWidth> sum{};
        for (int line = y * down; line < (y + 1) * down; ++line) {
            const uchar *from = screen.constScanLine(int(qint64(2 * line + 1) * screen.height() / (2 * lines)));
            const int *column = columns[size_t(line % 2)].data();
            for (auto &pixel : sum)
                for (int i = 0; i < across; ++i) {
                    const uchar *at = from + *column++ * 4;
                    pixel[0] += at[0], pixel[1] += at[1], pixel[2] += at[2];
                }
        }
        auto *to = reinterpret_cast<QRgb *>(picture.scanLine(y));
        for (const auto &pixel : sum) {
            const int first = int((pixel[0] + count / 2) / count), green = int((pixel[1] + count / 2) / count), last = int((pixel[2] + count / 2) / count);
            // RGB32 lies in memory as blue, green, red (every platform Centurion runs on is little endian).
            *to++ = redFirst ? qRgb(first, green, last) : qRgb(last, green, first);
        }
    }
    return picture;
}

} // namespace lighting
