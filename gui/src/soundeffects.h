#pragma once
// The pictures of the sound effects. Every effect is a small world of its own: its own shapes, its own movement and
// its own colours, with nothing drawn over all of them. The bass drives each one, in its own way.
#include "lightingframes.h"

namespace lighting {

/// Takes the newest sound into `state`. `pcm` may be empty: time passes in silence.
void hearSound(AudioLevels &state, const QByteArray &pcm, bool changeColors);

/// Draws one frame. Levels, notes and the picture's own memory are read from `state`.
QByteArray drawSound(const LampLayout &layout, LiveMode mode, const AudioLevels &state);

} // namespace lighting
