#pragma once
// The effects that follow the screen. Each one reads the 64x36 picture in its own way (its colours, its light, its
// edges, where something moves, a cut) and draws a world of its own; three of them also hear the playing sound.
#include <QByteArray>
#include <QImage>
#include <memory>
#include <optional>

namespace lighting {

enum class LiveMode;
struct LampLayout;

/// What the "screen and sound" effects hear (SoundEar), set by the caller before each frame; all zero in silence.
struct SceneSound {
    double bass = 0, mid = 0, treble = 0, kick = 0;
    unsigned beats = 0;
};

/// A running screen effect with everything it remembers from one frame to the next.
class ScreenShow {
public:
    virtual ~ScreenShow() = default;
    /// One frame as the helper reads it: six hex digits per lamp and a line break. `pixels` is the 64x36 RGB32 picture,
    /// `seconds` the time since the previous frame, `turns` the turn of the colour wheel ("Rotate colors").
    virtual QByteArray frame(const LampLayout &layout, const QImage &pixels, const SceneSound &sound, double seconds,
                             std::optional<double> turns) = 0;
    /// The next frame would be the same as the last as long as the picture is: nothing has to be drawn until it changes.
    virtual bool resting() const = 0;
};

/// Whether the effect follows the screen.
bool screenEffect(LiveMode mode);
/// Whether a screen effect also hears the playing sound.
bool hearsSound(LiveMode mode);
std::unique_ptr<ScreenShow> screenShow(LiveMode mode);

} // namespace lighting
