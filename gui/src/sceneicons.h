#pragma once
// The pictures of scenes (square tiles) and power modes (round tiles). Experimental: line pictures on tiles lit in their
// colour, on the theme's ground. Classic: two-tone, raised, in the Gruvbox colours whatever the theme. A scene's own colour
// is used in both. Used by the Scenes page, the tray menu, the scene overlay and the desktop notifications.
#include <QColor>
#include <QIcon>
#include <QImage>
#include <QJsonObject>
#include <QStringList>

namespace sceneicons {

enum Badge { None = 0, Busy = 1, Partial = 2, Failed = 4, Ac = 8, Battery = 16, Locked = 32 };

/// The values a scene can store as "icon". The first twelve are the characters older versions drew as text.
QStringList icons();
QString label(const QString &icon);
/// The tones offered as accents.
QStringList tones();
/// The tone a stored accent is drawn in: the nearest hue (white, grey and black become cream).
QString tone(const QString &accent);

/// The colour a scene's tile has: its "color" as it is with "exactColor", else the nearest tone.
QString color(const QJsonObject &studio);

/// `color` is drawn as given; an invalid one is the default tone.
QImage scene(const QString &icon, const QString &color, int px, int badges = None);
/// The picture alone, in two inks: for a card that has the scene's colour itself.
QImage sceneGlyph(const QString &icon, int px, const QColor &ink, const QColor &detail);
QImage power(const QString &profile, int px);
/// Only the picture of a power mode, in two inks of the caller's, and the colour of its tile.
QImage powerGlyph(const QString &profile, int px, const QColor &ink, const QColor &detail);
QColor powerColor(const QString &profile);
QIcon sceneIcon(const QString &icon, const QString &color);
QIcon powerIcon(const QString &profile);

}  // namespace sceneicons
