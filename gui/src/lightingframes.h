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

namespace lighting {

inline constexpr int AudioSamples = 1024;
inline constexpr int AudioRate = 48000;
inline constexpr int AudioChannels = 2;
inline constexpr int AudioSampleBytes = AudioChannels * sizeof(qint16);
inline constexpr int AudioBlockBytes = AudioSamples * AudioSampleBytes;
/// What the caller keeps and passes on: 100 ms, so a frame can look at every sample since the previous one
/// and Chord garden has the longer window that tells neighbouring notes apart.
inline constexpr int AudioHistoryBytes = AudioRate / 10 * AudioSampleBytes;

inline constexpr int AudioBands = 16;

/// The largest keyboard streamLayout() accepts.
inline constexpr int MaxLamps = 1024;

/// The backdrop level for audio effects and screen colour sync. A key the effect leaves dark glows at this
/// level in a contrasting colour instead of going black (about a fifth of full drive once the LED
/// curve has lifted it), so the keyboard stays readable and lit keys stand out against it.
inline constexpr double AmbientLevel = 0.075;

/// The effects' fades and drifts were tuned at 20 frames/s. They are applied per second, so they
/// look the same at any controller update rate; one tick is this many seconds.
inline constexpr double EffectTick = 0.05;

enum class LiveMode { Off, Audio, Screen, BassBloom, ScreenEdge, SpiralRainbow, SoundLoom, StereoWings, MotionEmbers, StainedGlass,
                      CrossEcho, VinylGroove, Pendulum, ChordGarden, RhythmWeave,
                      PanCompass, SceneCurtain, InkContour, ShadowTheatre, DepthOfField, RainGlass, ResourceReactive };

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

/// Band brightness carried between audio frames: a band rises at once and fades out slowly,
/// an equalizer peak cap falls behind it, and the palette turns faster while the music is loud.
struct AudioLevels {
    /// Time since the previous frame; the caller sets it before each frame.
    double seconds = EffectTick;
    /// How many samples at the end of the playback data are new since the previous frame; the caller sets it too.
    int fresh = 0;
    std::array<double, AudioBands> bands{};
    std::array<double, AudioBands> peaks{}, peakSpeed{};
    /// Sound loom rows: bass, mids, treble and the hue they were woven with. A row is one tick.
    std::array<std::array<double, 4>, 32> history{};
    double loomTicks = 0;
    /// Bass bloom: seconds since the latest three kicks and how strong they were.
    std::array<double, 3> ringAge{10, 10, 10}, ringPower{};
    /// Spiral rainbow: how far it has turned, and the bass it follows softly.
    double spin = 0, sway = 0;
    std::array<double, 2> stereo{};
    /// Stereo wings: how far each wing is open and how fast it moves; time not yet stepped through, in seconds.
    std::array<double, 2> wing{}, wingSpeed{};
    double wingTime = 0;
    double hue = 0;
    /// Effect time in ticks.
    double clock = 0;
    /// Automatic gain: the recent loudest level (and loudest note). Quiet playback is raised
    /// towards full brightness; the reference follows a louder level at once and sinks slowly.
    double reference = 1.0, noteReference = 0;
    std::array<double, 4> baseline{}, onsets{};
    std::array<double, 4> lastOnset{};
    std::array<bool, 4> onsetSeen{};
    std::array<double, 12> notes{};
    /// Chord garden: the chord's root note, the hue that follows it, and how much of a chord sounds (0..1).
    int root = 0;
    double rootHue = 0, chord = 0;
    /// Rhythm weave: the sixteen steps of a measure for bass, snare and treble: when each was last struck, how hard,
    /// and in how many measures in a row.
    struct Step { double at = -1000, power = 0; int repeats = 0; };
    std::array<std::array<Step, 16>, 3> steps{};
    /// The kick detector: the bass amplitude a hit rises from, and the recent strongest rise.
    double bassFloor = 0, bassRise = 0;
    double period = 10;
    /// Beats since the start, modulo a measure, running on between them (at 60 per minute without a beat), and how
    /// present the music is (0..1): what an effect shows between beats fades out with it.
    double swing = 0, presence = 0;
    unsigned measureSlot = 0;
    /// A kick was heard in this frame.
    bool hit = false;
    /// The beat grid: its latest point (the next one is a period later), how sure it is (0..1), and whether a beat
    /// falls into this frame. A beat is a kick, or where one is missing the moment it was expected.
    double grid = 0, lastBeat = -1000, confidence = 0, beatPower = 0, snarePower = 0;
    int missed = 0;
    bool beat = false, counted = false;
    /// The latest kicks and snares, oldest first: the beat length is measured from the distances between them.
    struct Strike { double at = 0, weight = 0; };
    std::array<Strike, 16> strikes{};
    int strikeCount = 0;
};

/// Red, green and blue with fractions: a colour that moves a little each frame arrives instead of sticking at a rounded step.
using Shade = std::array<double, 3>;

struct MotionHistory {
    /// Time since the previous frame; the caller sets it before each frame.
    double seconds = EffectTick;
    QImage previous;
    /// Seconds since the picture last changed: a shift over that time gives the pan's speed.
    double unchanged = 0;
    /// Seconds since this effect started.
    double clock = 0;
    std::array<double, 96> heat{};
    /// Motion embers: seconds left in which a new scene kindles its scattered embers, and which scene it is.
    double kindle = 0;
    unsigned scene = 0;
    /// The curtain's drapes, one colour per screen column, and the drapes a wipe uncovers them from.
    std::array<Shade, 12> drapes{}, drapesFrom{};
    double curtain = 1;
    /// How much the picture moves (0..1): the draught that sways the drapes.
    double draught = 0;
    // Bottom-edge colour changes launch a wave from the hinge towards the space bar.
    // The colours are smoothed; a wave starts where they leave their recent average, and a hue family holds
    // until another clearly outweighs it, so two balanced colours do not flicker.
    std::array<QRgb, 16> edgeColors{};
    std::array<Shade, 16> edgeSmooth{}, edgeAverage{};
    std::array<int, 16> edgeFamily{};
    std::array<double, 16> waveAge{}, wavePower{};
    bool edgeReady = false, edgeMoving = false;
    /// The effect still changes without a new picture: the caller keeps drawing.
    bool moving = false;
    /// Ink contour: how strong each key's stroke is (0..1), the ink that is still wet there, and its colour; and which
    /// share of all strokes is horizontal.
    struct Ink { double now = 0, wet = 0; QRgb stroke = 0; };
    QVector<Ink> ink;
    double balance = 0.5;
    /// Rain glass: the drops on their way (age and fall time in seconds), how many have fallen, the share of the next
    /// one, and how much the picture moves (0..1).
    struct Drop { double x = 0, age = 1000, fall = 1; };
    std::array<Drop, 24> drops{};
    unsigned dropCount = 0;
    double nextDrop = 0, gust = 0;
    /// Shadow theatre: how strong the rim light is on each key, following the picture softly.
    QVector<double> rims;
    /// Stained glass: what each pane shows, and the pigment it is locked to (-1 = none).
    std::array<Shade, 96> panes{};
    std::array<int, 96> pigment{};
    bool glazed = false;
    /// Screen colour sync: what each lamp shows, following the picture within 120 ms.
    QVector<Shade> shown;
    bool curtainFromRight = false;
    /// Depth of field: where the focus is and how fast it moves, where it goes, and the seconds since it set off.
    std::optional<QPointF> focus;
    QPointF focusSpeed, focusTarget;
    double refocus = 1000;
    QPointF direction;
    /// The pan's band phase, its strength (0..1) and the picture's speed in thumbnail pixels per second.
    double drift = 0, strength = 0, speed = 0;
    /// The mode the history belongs to: another mode starts from a clean history (a previous image left by
    /// a mode switch read as a burst of motion, and the heat cells of an eight-column grid as four zones).
    std::optional<LiveMode> mode;
};

LampLayout streamLayout(const QJsonObject &status);
/// `pcm`: the newest playback samples, at least AudioSamples of them (else the frame is a silent one).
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

/// What the keyboard showed last, for the two rules that look at whole frames.
struct FrameHistory {
    QVector<QRgb> shown;
    /// The last frame of the effect before this one and how many seconds it still shines through.
    QVector<QRgb> from;
    double fade = 0;
    /// The flash count: seconds since each of the latest three, and the brightness (0..1) the next one starts from.
    std::array<double, 3> flashes{10, 10, 10};
    double low = 1, high = 0;
    bool raised = false;
    /// The frame was held back: another one is due even if the effect itself stands still.
    bool moving = false;
};
/// Another effect follows: it fades in over 0.3 s.
void beginFade(FrameHistory &history);
/// Eases a frame before it is dimmed and sent: fades from the last effect, and spreads a flash of the whole keyboard
/// (mean brightness up by at most a quarter per frame, at most three flashes in a second). Light that moves or flashes
/// in a small part passes unchanged.
void easeFrame(QByteArray &frame, FrameHistory &history, double seconds);

/// An encoded frame (six hex digits per lamp, then a newline) with every channel scaled by brightness / full,
/// rounded, written into `out` in one pass. `out` keeps its capacity between frames: no per-frame allocation
/// once it has grown, no decode to bytes and re-encode. A malformed frame gives an empty `out`.
void scaleFrame(const QByteArray &frame, int brightness, int full, QByteArray &out);
/// Replaces the given lamps (index → colour) in an encoded frame, through the same LED drive curve.
void overlay(QByteArray &frame, const QHash<int, QRgb> &colors);
/// The colours an encoded frame sends to each lamp.
QVector<QRgb> frameColors(const QByteArray &frame);

} // namespace lighting
