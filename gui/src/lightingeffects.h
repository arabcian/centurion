#pragma once

#include "lightingframes.h"
#include <QString>
#include <span>

namespace lighting {

/// One live effect: what it is called, saved as and does. A new effect gets its row in lightingeffects.cpp.
struct LiveEffect {
    LiveMode mode;
    /// Saved in gui.ini and in scene files: never changed, and it stays right when the enum is reordered.
    const char *id;
    const char *name;
    const char *about;  // in one sentence (its tile's tooltip); nullptr = none
    QString title() const;
    QString description() const;
};

/// Every effect, "Off" included, in the order the pages and menus list them.
std::span<const LiveEffect> liveEffects();
/// Every mode has one.
const LiveEffect &liveEffect(LiveMode mode);
/// nullptr for an unknown id.
const LiveEffect *liveEffect(const QString &id);
/// The effect follows a sound (screen effects that also hear it: hearsSound).
bool usesAudio(LiveMode mode);

} // namespace lighting
