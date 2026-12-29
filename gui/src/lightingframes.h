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

/// The effects' fades and drifts were tuned at 20 frames/s. They are applied per second, so they
/// look the same at any controller update rate; one tick is this many seconds.
inline constexpr double EffectTick = 0.05;

enum class LiveMode { Off, Audio, Screen, BassBloom, ScreenEdge, SpiralRainbow, SoundLoom, StereoWings, MotionEmbers, StainedGlass,
                      CrossEcho, VinylGroove, Pendulum, ChordGarden, RhythmWeave,
                      PanCompass, SceneCurtain, InkContour, ShadowTheatre, DepthOfField, RainGlass,
                      ColourRiver, MotionComet, PaintSplash, RisingBubbles, FlipMosaic, RadarSweep, MirrorPrism,
                      HeatCamera, WaterTank, FlashBolt, Fireflies, ColourVortex, ScreenPulse, ScreenBars, ScreenShockwave,
                      FallingBlocks, KoiPond,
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
    double colorBlend = 1, colorAge = 0;  // the age in beats
    /// How fast the pictures move: the tempo in 120 a minute, 1 while it is not known. `flow` is the time at that pace.
    double pace = 1, flow = 0;
    /// How far the light has gathered for the next beat (0..1); it opens on the beat.
    double breath = 0;
    /// The bass comes back after four silent beats: when it last did, for how long it has been away, how often the drum
    /// was heard in this music, and the seconds since the tempo was known.
    SoundEar::Hit drop;
    double bassAway = 0, kickAt = -1000, unlocked = 1000;
    unsigned kicks = 0;
    /// Another song, or another source: nothing of the last one's rhythm is left, nor its silent bass.
    void newSong() {
        ear.forgetRhythm();
        kickAt = ear.kickAt();
        bassAway = 0;
        kicks = 0;
    }
    /// 1 when there has been no sound for a while, 0 while there is some.
    double idle = 1;
    /// The player says that it is paused: the picture calms down with the first silence.
    bool paused = false;
    /// Automatic gain: the recent loudest level (and loudest note). Quiet playback is raised
    /// towards full brightness; the reference follows a louder level at once and sinks slowly.
    double reference = 1.0, noteReference = 0;
    std::array<double, 12> notes{};
};

struct MotionHistory {
    /// Time since the previous frame and what the "screen and sound" effects hear; the caller sets them before each frame.
    double seconds = EffectTick;
    SceneSound sound;
    /// The running effect with its own history. Another mode starts a new one.
    LiveMode mode{};
    std::unique_ptr<ScreenShow> show;
};

LampLayout streamLayout(const QJsonObject &status);
/// Takes the newest sound into `state` without drawing: `pcm` as for audioFrame(), `changeColors` for "Rotate colors".
void hearAudio(const LampLayout &layout, const QByteArray &pcm, AudioLevels &state, LiveMode mode, bool changeColors, bool *hasSignal = nullptr);
/// "Save power on battery": whether a frame is due, `seconds` after the last one drawn. One on every beat, two between.
bool thriftyFrame(const AudioLevels &state, unsigned drawnBeats, double seconds);
QByteArray audioFrame(const LampLayout &layout, const QByteArray &pcm, bool *hasSignal = nullptr,
                      AudioLevels *levels = nullptr, LiveMode mode = LiveMode::Audio,
                      std::optional<double> paletteTurns = {});
/// For setting the light against the sound: every lamp flashes with the beat and is dark between.
QByteArray syncFrame(const LampLayout &layout, const AudioLevels &levels);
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
