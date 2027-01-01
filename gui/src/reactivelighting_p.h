#pragma once

// What the stream (reactivelighting.cpp) and its pages (reactivelighting_page.cpp) share.
#include "guisettings.h"
#include "lightingeffects.h"
#include "screeneffects.h"
#include <QGuiApplication>
#include <QSettings>

namespace livelighting {
using lighting::liveEffect;
using lighting::liveEffects;
using lighting::usesAudio;

inline bool usesScreen(lighting::LiveMode mode) { return lighting::screenEffect(mode); }

// The choices of the page, saved in gui.ini.
constexpr auto RotateColorsKey = "lighting/rotate_colors";  // sound effects; screen effects too until they had their own
constexpr auto RotateScreenKey = "lighting/rotate_screen_colors";
constexpr auto SaveOnBatteryKey = "lighting/save_power_on_battery";
constexpr auto LiveAreaKey = "lighting/live_area", LettersKey = "lighting/live_letters", WasdKey = "lighting/live_wasd";

inline QSettings guiSettings() {
    return guisettings::open();
}

inline bool waylandSession() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))
        || qEnvironmentVariable("XDG_SESSION_TYPE") == QStringLiteral("wayland");
}

} // namespace livelighting
