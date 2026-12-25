#pragma once

#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QVector>
#include <array>
#include <optional>
#include "screeneffects.h"
#include "soundear.h"

namespace lighting {

inline constexpr int AudioSamples = 1024;
inline constexpr int AudioRate = 48000;
inline constexpr int AudioChannels = 2;
inline constexpr int AudioSampleBytes = AudioChannels * sizeof(qint16);
inline constexpr int AudioBlockBytes = AudioSamples * AudioSampleBytes;

inline constexpr int AudioBands = 16;

/// The largest keyboard streamLayout() accepts.
inline constexpr int MaxLamps = 1024;

/// The backdrop level for screen colour sync. A key the effect leaves dark glows at this
/// level in a contrasting colour instead of going black (about a fifth of full drive once the LED
/// curve has lifted it), so the keyboard stays readable and lit keys stand out against it.
inline constexpr double AmbientLevel = 0.075;

/// The effects' fades and drifts were tuned at 20 frames/s. They are applied per second, so they
/// look the same at any controller update rate; one tick is this many seconds.
inline constexpr double EffectTick = 0.05;

enum class LiveMode { Off, Audio, Screen, BassBloom, ScreenEdge, SpiralRainbow, SoundLoom, StereoWings, MotionEmbers, StainedGlass,
                      CrossEcho, VinylGroove, Pendulum, ChordGarden, RhythmWeave,
                      PanCompass, SceneCurtain, InkContour, ShadowTheatre, DepthOfField, RainGlass,
                      // screeneffects.cpp: the block from ColourRiver to ScreenShockwave stays together.
                      ColourRiver, MotionComet, PaintSplash, RisingBubbles, FlipMosaic, RadarSweep, MirrorPrism,
                      HeatCamera, WaterTank, FlashBolt, Fireflies, ColourVortex, ScreenPulse, ScreenBars, ScreenShockwave,
                      ResourceReactive,
                      BeatWipe, SoundWave, DiscoFloor, Thunderstorm, Volcano, NorthernLights, LavaLamp, Kaleidoscope,
                      LaserShow, Fireworks, Heartbeat, DrumKit, Ocean, Zigzag, Snake, LightTunnel, DnaHelix, Glitch };

/// Where a lamp sits. A lamp without a key that is in neither strip (a logo) counts as a key.
enum class LampRole : quint8 { Key, Rear, Front };

struct LampLayout {
    QVector<QPointF> lamps;
    int intervalMs = 25;
    double aspect = 1.0;
    /// HID keyboard usage under each lamp (0 = not on a key); empty when the helper does not report it.
    QVector<int> keys;
    /// The light strips, from the key usages; empty when the helper reports none (then nothing is guessed).
    QVector<LampRole> roles{};
    /// The lamps as the effects see them: the keys span the full height, however far away the strips are, and the
    /// strips lie on the edges. Empty without roles.
    QVector<QPointF> field{};
    double fieldAspect = 1.0;

    LampRole role(int lamp) const { return roles.isEmpty() ? LampRole::Key : roles[lamp]; }
    QPointF place(int lamp) const { return field.isEmpty() ? lamps[lamp] : field[lamp]; }
    double placeAspect() const { return field.isEmpty() ? aspect : fieldAspect; }
};

/// What the sound effects carry from one frame to the next.
struct AudioLevels {
    /// Time since the previous frame; the caller sets it before each frame.
    double seconds = EffectTick;
    /// How many samples at the end of the block were not heard with an earlier frame; -1 = all of them.
    int fresh = -1;
    SoundEar ear;
    /// The ear's bands: up at once, fading slowly.
    std::array<double, SoundEar::Bands> loud{};
    /// The equalizer: a band rises at once and fades out slowly, a peak cap falls behind it.
    std::array<double, AudioBands> bands{}, peaks{};
    std::array<double, 2> stereo{};
    /// The last hits of the drums, newest first. Music without a drum gets soft beats of its own, `gap` seconds apart.
    std::array<SoundEar::Hit, 6> beats{}, claps{}, hats{};
    unsigned beatsHeard = 0;
    double gap = 0.5;
    /// Sound loom: the spectrum of the last moments, newest first, and how far the next row has come (0..1).
    std::array<std::array<double, AudioBands>, 8> rows{};
    double rowTicks = 0;
    /// Ways the pictures have gone, each at its own pace: slow turning, travelling with the bass, crawling along the
    /// rows, the falling rain, and a shuttle that turns round on every beat.
    double turn = 0, travel = 0, crawl = 0, rain = 0, shuttle = 0, heading = 1;
    /// "Rotate colors": the effect's colour set, the one before it and the crossfade between them.
    unsigned colorSet = 0, colorSetBefore = 0;
    double colorBlend = 1, colorAge = 0;
    /// 1 when there has been no sound for a while, 0 while there is some.
    double idle = 1;
    /// Automatic gain: the recent loudest level (and loudest note). Quiet playback is raised
    /// towards full brightness; the reference follows a louder level at once and sinks slowly.
    double reference = 1.0, noteReference = 0;
    std::array<double, 12> notes{};
};

struct MotionHistory {
    /// Time since the previous frame; the caller sets it before each frame.
    double seconds = EffectTick;
    QImage previous;
    /// Seconds since the picture last changed: a shift over that time gives the pan's speed.
    double unchanged = 0;
    std::array<double, 96> heat{};
    /// The curtain's drapes, one colour per screen column, and the drapes a wipe uncovers them from.
    std::array<QRgb, 12> drapes{}, drapesFrom{};
    double curtain = 1;
    // Bottom-edge colour changes launch a wave from the hinge towards the space bar.
    std::array<QRgb, 16> edgeColors{};
    std::array<double, 16> waveAge{}, wavePower{};
    bool edgeReady = false, edgeMoving = false;
    /// Rain glass: the drops on their way (age and fall time in seconds), how many have fallen, the share of the next
    /// one, and how much the picture moves (0..1).
    struct Drop { double x = 0, age = 1000, fall = 1; };
    std::array<Drop, 24> drops{};
    unsigned dropCount = 0;
    double nextDrop = 0, gust = 0;
    bool curtainFromRight = false;
    std::optional<QPointF> focus;
    QPointF direction;
    /// The pan's band phase, its strength (0..1) and the picture's speed in thumbnail pixels per second.
    double drift = 0, strength = 0, speed = 0;
    /// The screen scenes' own history, and what they hear.
    SceneState scene;
    SceneSound sound;
    /// The mode the history belongs to: another mode starts from a clean history (a previous image left by
    /// a mode switch read as a burst of motion, and the heat cells of an eight-column grid as four zones).
    std::optional<LiveMode> mode;
};

LampLayout streamLayout(const QJsonObject &status);
QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal = nullptr,
                      AudioLevels *levels = nullptr, LiveMode mode = LiveMode::Audio,
                      std::optional<double> paletteTurns = {});
QByteArray screenFrame(const LampLayout &layout, const QImage &image, LiveMode mode = LiveMode::Screen,
                       MotionHistory *motion = nullptr, std::optional<double> paletteTurns = {});
/// Rear accent strip: lamps not on a key that sit behind (above, smaller y than) every key lamp.
/// Empty when the helper reports no key usages, so nothing is guessed from positions alone.
QVector<int> rearStripLamps(const LampLayout &layout);
/// Front light strip: lamps not on a key that sit in front of (below) every key lamp. Empty without key usages.
QVector<int> frontStripLamps(const LampLayout &layout);
/// "Screen effect on the rear strip only": letters A–Z one colour, W A S D another, every other lamp
/// (other keys, the front strip) off. The rear strip keeps the effect. Empty without a rear strip.
QHash<int, QRgb> rearOnlyOverlay(const LampLayout &layout, QRgb letters, QRgb wasd);

/// The flashes of the whole keyboard so far.
struct FlashHistory {
    QVector<QRgb> shown;  // the last frame
    /// Seconds since each of the latest three, and the brightness (0..1) the next one starts from.
    std::array<double, 3> flashes{10, 10, 10};
    double low = 1, high = 0;
    bool raised = false;
    /// The frame was held back: another one is due even if the effect itself stands still.
    bool held = false;
};
/// Lets the whole keyboard flash at most three times in a second (photosensitivity). Every other frame passes unchanged.
void limitFlashes(QByteArray &frame, FlashHistory &history, double seconds);

/// An encoded frame (six hex digits per lamp, then a newline) with every channel scaled by brightness / full,
/// rounded, written into `out` in one pass. `out` keeps its capacity between frames: no per-frame allocation
/// once it has grown, no decode to bytes and re-encode. A malformed frame gives an empty `out`.
void scaleFrame(const QByteArray &frame, int brightness, int full, QByteArray &out);
/// Replaces the given lamps (index → colour) in an encoded frame, through the same LED drive curve.
void overlay(QByteArray &frame, const QHash<int, QRgb> &colors);
/// The colours an encoded frame sends to each lamp.
QVector<QRgb> frameColors(const QByteArray &frame);

} // namespace lighting
