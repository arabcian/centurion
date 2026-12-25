#pragma once
// Screen effects that act on what happens on the screen: each reads the 64x36 picture in its own way (its colours, the
// place where something moves, flashes, brightness) and three of them also hear the beat of the playing sound.
#include <QColor>
#include <QImage>
#include <QPointF>
#include <QVector>
#include <array>

namespace lighting {

enum class LiveMode;
struct LampLayout;

/// What the three "screen and sound" effects hear (SoundEar), set by the caller before each frame; all zero in silence.
struct SceneSound {
    double bass = 0, mid = 0, treble = 0, kick = 0;
    unsigned beats = 0;
};

/// What the screen scenes carry from one frame to the next. MotionHistory owns one and clears it with the mode.
struct SceneState {
    static constexpr int Columns = 16, Rows = 9, Cells = Columns * Rows;
    struct Cell {
        QRgb color = 0;
        double light = 0, motion = 0, jump = 0;
    };
    /// A moving thing: a comet's tail point, a paint splat, a bubble, a lightning bolt, a firefly or a ring.
    struct Item {
        double x = 0, y = 0, age = 0, size = 0, seed = 0;
        QRgb color = 0;
    };
    double time = 0, phase = 0, owed = 0, level = 0, energy = 0, flashWait = 0;
    QImage previous;
    std::array<Cell, Cells> cells{};
    /// The picture's leading colours and the share of each.
    std::array<QRgb, 4> palette{};
    std::array<double, 4> share{};
    /// Where the movement is, 0..1 in both directions.
    QPointF focus{0.5, 0.5};
    QVector<Item> items;
    /// Per lamp: what stays on a key (paint, the radar's afterglow, the heat).
    QVector<QColor> canvas;
    QVector<double> heat;
    /// The flip mosaic's tiles.
    struct Tile {
        QRgb shown = 0, next = 0;
        double flip = 1;
    };
    std::array<Tile, 21> tiles{};
    std::array<double, 16> bars{}, caps{};
    unsigned beats = 0, count = 0;
    bool started = false;
};

/// The effects of this file.
bool sceneEffect(LiveMode mode);
/// Whether the effect also hears the playing sound.
bool hearsSound(LiveMode mode);
/// One colour per lamp. `pixels` is the 64x36 RGB32 picture, `seconds` the time since the previous frame.
QVector<QRgb> sceneColors(const LampLayout &layout, const QImage &pixels, LiveMode mode, SceneState &state,
                          const SceneSound &sound, double seconds);

} // namespace lighting
