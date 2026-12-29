#include "sceneicons.h"
#include "theme.h"

#include <QCoreApplication>
#include <QHash>
#include <QPainter>
#include <QSvgRenderer>
#include <algorithm>
#include <iterator>
#include <span>

namespace sceneicons {
namespace {

// Drawn for Centurion on a 64 grid. @d = the dark ink, @c = the cream one.
struct Glyph { const char *name, *svg; };
const Glyph GLYPHS[] = {
    {"diamond",
     "<path d='M32 12 49 30 32 48 15 30Z' fill='@d'/>"
     "<path d='M32 18 32 30 21 30Z' fill='@c'/>"},
    {"star",
     "<path d='M32 11 37.6 23.3 51 24.8 41 33.9 43.8 47.2 32 40.5 20.2 47.2 23 33.9 13 24.8 26.4 23.3Z' fill='@d'/>"
     "<path d='M32 19 32 34.5 25 38.5 26.7 30.8 20.8 25.5 28.7 24.6Z' fill='@c'/>"},
    {"moon",
     "<path d='M37 12A19 19 0 1 0 49 37 16 16 0 0 1 37 12Z' fill='@d'/>"
     "<circle cx='45' cy='18' r='2.6' fill='@c'/>"
     "<circle cx='50' cy='26' r='1.8' fill='@c'/>"},
    {"sun",
     "<circle cx='32' cy='30' r='9.5' fill='@d'/>"
     "<circle cx='29.5' cy='27.5' r='4' fill='@c'/>"
     "<path d='M32 11v4M32 45v4M13 30h4M47 30h4M18.6 16.6l2.8 2.8M42.6 40.6l2.8 2.8M18.6 43.4l2.8-2.8M42.6 19.4l2.8-2.8' fill='none' stroke='@d' stroke-width='4' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"bolt",
     "<path d='M37 10 17 33H29L25 50 47 25H34Z' fill='@d'/>"
     "<path d='M33.5 18.5 25.5 28' fill='none' stroke='@c' stroke-width='3' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"music",
     "<path d='M25 42V18L45 14V37' fill='none' stroke='@d' stroke-width='4.5' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M23 16 47 11V19L23 24Z' fill='@d'/>"
     "<circle cx='20.5' cy='42' r='6' fill='@d'/>"
     "<circle cx='40.5' cy='37.5' r='6' fill='@d'/>"
     "<circle cx='19' cy='40.5' r='2' fill='@c'/>"
     "<circle cx='39' cy='36' r='2' fill='@c'/>"},
    {"snow",
     "<path d='M32 11V49M15.5 20.5 48.5 39.5M48.5 20.5 15.5 39.5' fill='none' stroke='@d' stroke-width='3.6' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M27 14l5 5 5-5M27 46l5-5 5 5M16 27l6.5-2L21 18M48 33l-6.5 2L43 42M48 27l-6.5-2L43 18M16 33l6.5 2L21 42' fill='none' stroke='@d' stroke-width='2.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='32' cy='30' r='4' fill='@c'/>"},
    {"gamepad",
     "<path d='M22 18H42C49 18 53 28 53 38 53 45 47 47 43 42L40 38H24L21 42C17 47 11 45 11 38 11 28 15 18 22 18Z' fill='@d'/>"
     "<path d='M22 24v8M18 28h8' fill='none' stroke='@c' stroke-width='3' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='43' cy='25' r='2.4' fill='@c'/>"
     "<circle cx='39' cy='31' r='2.4' fill='@c'/>"},
    {"laptop",
     "<rect x='16' y='14' width='32' height='24' rx='3.5' fill='@d'/>"
     "<rect x='20' y='18' width='24' height='16' rx='1.5' fill='@c'/>"
     "<path d='M24 22.5 28 26 24 29.5M31 30h6' fill='none' stroke='@d' stroke-width='2.4' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M11 41H53L50 47H14Z' fill='@d'/>"},
    {"battery",
     "<rect x='12' y='19' width='37' height='23' rx='5' fill='@d'/>"
     "<rect x='50' y='26' width='4' height='9' rx='2' fill='@d'/>"
     "<rect x='17' y='24' width='7' height='13' rx='1.5' fill='@c'/>"
     "<rect x='26.5' y='24' width='7' height='13' rx='1.5' fill='@c'/>"},
    {"film",
     "<rect x='13' y='26' width='38' height='22' rx='3.5' fill='@d'/>"
     "<path d='M13 22 48 12 50 19 15 29Z' fill='@d'/>"
     "<path d='M20 20 26 18.3 24 26.2 18 28ZM33 16.3 39 14.6 37 22.5 31 24.2Z' fill='@c'/>"
     "<path d='M28 31 38 37 28 43Z' fill='@c'/>"},
    {"headphones",
     "<path d='M16 34V30A16 16 0 0 1 48 30V34' fill='none' stroke='@d' stroke-width='4.5' stroke-linecap='round' stroke-linejoin='round'/>"
     "<rect x='12' y='31' width='11' height='17' rx='4.5' fill='@d'/>"
     "<rect x='41' y='31' width='11' height='17' rx='4.5' fill='@d'/>"
     "<path d='M17.5 36v7M46.5 36v7' fill='none' stroke='@c' stroke-width='2.6' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"code",
     "<rect x='12' y='14' width='40' height='33' rx='4.5' fill='@d'/>"
     "<rect x='16' y='22' width='32' height='21' rx='1.5' fill='@c'/>"
     "<circle cx='18' cy='18' r='1.6' fill='@c'/>"
     "<circle cx='23' cy='18' r='1.6' fill='@c'/>"
     "<path d='M21 27 27 32.5 21 38M31 38h10' fill='none' stroke='@d' stroke-width='3' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"gauge",
     "<path d='M13 42A20 20 0 1 1 51 42Z' fill='@d'/>"
     "<path d='M20 34A13 13 0 0 1 24 25M40 25A13 13 0 0 1 44 34' fill='none' stroke='@c' stroke-width='2.6' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M32 37 40 23' fill='none' stroke='@c' stroke-width='3.4' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='32' cy='37' r='3.6' fill='@c'/>"},
    {"search",
     "<path d='M38.5 37 48 47' fill='none' stroke='@d' stroke-width='6.5' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='28' cy='26' r='14.5' fill='@d'/>"
     "<circle cx='28' cy='26' r='9.5' fill='@c'/>"
     "<path d='M22.5 26h3l2-4 3 8 1.6-4H34' fill='none' stroke='@d' stroke-width='2.2' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"leaf",
     "<path d='M49 12C28 11 14 19 15 34 16 45 30 47 39 38 47 30 48 21 49 12Z' fill='@d'/>"
     "<path d='M14 48C18 38 27 28 38 21' fill='none' stroke='@d' stroke-width='5.5' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M20 37C25 31 31 26 38 21' fill='none' stroke='@c' stroke-width='2.6' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"scales",
     "<path d='M32 13V46M22 47H42M16 20H48' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M9 34H25A8 8 0 0 1 9 34ZM39 34H55A8 8 0 0 1 39 34Z' fill='@d'/>"
     "<path d='M17 21 11 34M17 21 23 34M47 21 41 34M47 21 53 34' fill='none' stroke='@d' stroke-width='2.2' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='32' cy='14' r='3.4' fill='@c'/>"},
    {"flame",
     "<path d='M34 9C36 18 48 23 47 36 46 45 39 50 32 50 24 50 17 45 17 36 17 29 22 26 23 20 26 22 28 25 28 28 33 23 35 16 34 9Z' fill='@d'/>"
     "<path d='M33 30C38 35 39 38 38 41 37 44 35 46 32 46 28 46 26 43 26 40 26 36 32 35 33 30Z' fill='@c'/>"},
    {"sliders",
     "<path d='M19 14V46M32 14V46M45 14V46' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='19' cy='36' r='5.6' fill='@d'/>"
     "<circle cx='32' cy='21' r='5.6' fill='@d'/>"
     "<circle cx='45' cy='33' r='5.6' fill='@d'/>"
     "<circle cx='19' cy='36' r='2.4' fill='@c'/>"
     "<circle cx='32' cy='21' r='2.4' fill='@c'/>"
     "<circle cx='45' cy='33' r='2.4' fill='@c'/>"},
};

// The same pictures for the new interface: lines in one ink, with a light wash of it inside.
const Glyph LINES[] = {
    {"diamond",
     "<path d='M23 15H41L50 26 32 47 14 26Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M14 26H50M26 26 32 46 38 26 32 15Z' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"star",
     "<path d='M32 12 37.6 23.3 50 25.1 41 33.9 43.1 46.3 32 40.5 20.9 46.3 23 33.9 14 25.1 26.4 23.3Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"moon",
     "<path d='M34 13A17.5 17.5 0 1 0 49 36 14.5 14.5 0 0 1 34 13Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M45 13V21M41 17H49' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"sun",
     "<circle cx='32' cy='30' r='8.5' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8'/>"
     "<path d='M32 12v3M32 45v3M14 30h3M47 30h3M19.3 17.3l2.1 2.1M42.6 40.6l2.1 2.1M19.3 42.7l2.1-2.1M42.6 19.4l2.1-2.1' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"bolt",
     "<path d='M36 11 17 33H30L27 49 47 26H34Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"music",
     "<path d='M25 41V19L46 14V36M25 27 46 22' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='20' cy='41' r='5' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8'/>"
     "<circle cx='41' cy='36' r='5' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8'/>"},
    {"snow",
     "<path d='M32 11V49M15.5 20.5 48.5 39.5M48.5 20.5 15.5 39.5' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M27 14l5 5 5-5M27 46l5-5 5 5M15.8 27.4l6.9-1.8L20.8 18.7M48.2 32.6l-6.9 1.8L43.2 41.3M48.2 27.4l-6.9-1.8L43.2 18.7M15.8 32.6l6.9 1.8L20.8 41.3' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"gamepad",
     "<path d='M22 18H42C49 18 52 28 52 37 52 44 46 45 42 40L40 37H24L22 40C18 45 12 44 12 37 12 28 15 18 22 18Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M23 24v7M19.5 27.5h7' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='42' cy='25' r='2.4' fill='@d'/>"
     "<circle cx='37.5' cy='30' r='2.4' fill='@d'/>"},
    {"laptop",
     "<path d='M19 15H45A3 3 0 0 1 48 18V37H16V18A3 3 0 0 1 19 15Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M11 44H53M25 23l4 3.5-4 3.5M34 30h5' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"battery",
     "<path d='M16 19H44A4 4 0 0 1 48 23V37A4 4 0 0 1 44 41H16A4 4 0 0 1 12 37V23A4 4 0 0 1 16 19Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M53 27V33M20 27V33M27.5 27V33' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"film",
     "<path d='M14 27H50V44A3 3 0 0 1 47 47H17A3 3 0 0 1 14 44Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M14 27 12.5 20.5 46.5 12 48.5 18.5 14 27M24 17.5 28 23.5M35.5 14.7 39.5 20.7' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"headphones",
     "<path d='M15 36V31A17 17 0 0 1 49 31V36' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M15 34H19A3 3 0 0 1 22 37V44A3 3 0 0 1 19 47H18A3 3 0 0 1 15 44ZM49 34H45A3 3 0 0 0 42 37V44A3 3 0 0 0 45 47H46A3 3 0 0 0 49 44Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"code",
     "<path d='M17 14H47A4 4 0 0 1 51 18V42A4 4 0 0 1 47 46H17A4 4 0 0 1 13 42V18A4 4 0 0 1 17 14Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M22 24 28.5 30 22 36M33.5 36.5H42' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"gauge",
     "<path d='M15 42A19 19 0 1 1 49 42Z' fill='@d' fill-opacity='.24'/>"
     "<path d='M15 42A19 19 0 1 1 49 42M32 34 40 23' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='32' cy='34' r='3.6' fill='@d'/>"},
    {"search",
     "<circle cx='28.5' cy='26.5' r='13.5' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8'/>"
     "<path d='M38.5 36.5 49 47' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"leaf",
     "<path d='M49 12C28 11 14 19 15 34 16 45 30 47 39 38 47 30 48 21 49 12Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M13 48C18 38 26 29 37 22' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"scales",
     "<path d='M32 13V46M23 46H41M17 19H47' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M10 33 17 19 24 33A7 7 0 0 1 10 33ZM40 33 47 19 54 33A7 7 0 0 1 40 33Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"flame",
     "<path d='M33 11C35 20 47 24 47 36 46 45 39 49 32 49 24 49 17 44 17 35 17 28 21 25 23 20 26 22 28 24 28 27 32 23 34 17 33 11Z' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<path d='M32 49C27 47 26 42 28.5 38.5 30 36.5 32 35.5 32.5 32.5 37 36 39 41 36 45.5' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"},
    {"sliders",
     "<path d='M19 13V29M19 41V47M32 13V15M32 27V47M45 13V25M45 37V47' fill='none' stroke='@d' stroke-width='3.8' stroke-linecap='round' stroke-linejoin='round'/>"
     "<circle cx='19' cy='35' r='5.5' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8'/>"
     "<circle cx='32' cy='21' r='5.5' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8'/>"
     "<circle cx='45' cy='31' r='5.5' fill='@d' fill-opacity='.24' stroke='@d' stroke-width='3.8'/>"},
};

/// `lit` is the tone in the new interface.
struct Tone { const char *name, *face, *edge, *lit; };
const Tone TONES[] = {
    {"red", "#fb4934", "#9d0006", "#ff6577"}, {"orange", "#fe8019", "#af3a03", "#ff935c"}, {"yellow", "#fabd2f", "#b57614", "#ffcb57"},
    {"green", "#b8bb26", "#79740e", "#6fe388"}, {"aqua", "#8ec07c", "#427b58", "#45d9cb"}, {"blue", "#83a598", "#3f6d70", "#64a9ff"},
    {"purple", "#d3869b", "#8f3f71", "#c08cff"}, {"cream", "#ebdbb2", "#a89984", "#cdd6e8"}};

struct Icon { const char *stored, *glyph, *label; };
const Icon ICONS[] = {
    {"◆", "diamond", QT_TRANSLATE_NOOP("sceneicons", "Diamond")},
    {"★", "star", QT_TRANSLATE_NOOP("sceneicons", "Star")},
    {"☾", "moon", QT_TRANSLATE_NOOP("sceneicons", "Moon")},
    {"☀", "sun", QT_TRANSLATE_NOOP("sceneicons", "Sun")},
    {"⚡", "bolt", QT_TRANSLATE_NOOP("sceneicons", "Bolt")},
    {"♫", "music", QT_TRANSLATE_NOOP("sceneicons", "Music")},
    {"❄", "snow", QT_TRANSLATE_NOOP("sceneicons", "Snowflake")},
    {"🎮", "gamepad", QT_TRANSLATE_NOOP("sceneicons", "Gamepad")},
    {"💻", "laptop", QT_TRANSLATE_NOOP("sceneicons", "Laptop")},
    {"🔋", "battery", QT_TRANSLATE_NOOP("sceneicons", "Battery")},
    {"🎬", "film", QT_TRANSLATE_NOOP("sceneicons", "Film")},
    {"🎧", "headphones", QT_TRANSLATE_NOOP("sceneicons", "Headphones")},
    {"terminal", "code", QT_TRANSLATE_NOOP("sceneicons", "Terminal")},
    {"gauge", "gauge", QT_TRANSLATE_NOOP("sceneicons", "Gauge")},
    {"search", "search", QT_TRANSLATE_NOOP("sceneicons", "Magnifier")},
    {"leaf", "leaf", QT_TRANSLATE_NOOP("sceneicons", "Leaf")}};

/// `lit`, the colour in the new interface, follows the Legion power button's light (theme::profileAccent).
struct Mode { const char *profile, *glyph, *tone, *lit; };
const Mode MODES[] = {
    {"low-power", "leaf", "blue", "#64a9ff"}, {"quiet", "moon", "blue", "#64a9ff"}, {"cool", "snow", "aqua", "#45d9cb"},
    {"balanced", "scales", "cream", "#cdd6e8"}, {"balanced-performance", "gauge", "yellow", "#ffcb57"},
    {"performance", "bolt", "red", "#ff6577"}, {"max-power", "flame", "orange", "#f277c6"}, {"custom", "sliders", "purple", "#c08cff"}};

bool fresh() { return theme::experimentalEnabled() && theme::richGraphics(); }

QByteArray glyph(const char *name) {
    for (const Glyph &g : fresh() ? std::span<const Glyph>(LINES) : std::span<const Glyph>(GLYPHS))
        if (!qstrcmp(g.name, name)) return g.svg;
    return {};
}

const char *face(const Tone &t) { return fresh() ? t.lit : t.face; }

const Tone &toneOf(const char *name) {
    for (const Tone &t : TONES) if (!qstrcmp(t.name, name)) return t;
    return std::end(TONES)[-1];
}

const Tone &nearest(const QString &accent) {
    const QColor c(accent);
    if (!c.isValid()) return toneOf("aqua");
    for (const Tone &t : TONES) if (c == QColor(QLatin1String(t.face)) || c == QColor(QLatin1String(t.lit))) return t;
    const int hue = c.hsvHue();
    if (hue < 0 || c.hsvSaturationF() < 0.15 || c.valueF() < 0.15) return toneOf("cream");
    return toneOf(hue < 15 || hue >= 345 ? "red" : hue < 38 ? "orange" : hue < 60 ? "yellow" : hue < 150 ? "green"
                  : hue < 195 ? "aqua" : hue < 250 ? "blue" : "purple");
}

/// A badge in a corner of the tile; its picture is drawn around (52.5, 52).
QByteArray badge(const char *color, const char *picture, int dx = 0, int dy = 0) {
    return "<g transform='translate(" + QByteArray::number(dx) + ' ' + QByteArray::number(dy)
           + ")'><circle cx='52.5' cy='52' r='11.5' fill='#1d2021'/><circle cx='52.5' cy='52' r='9.5' fill='" + color + "'/>"
           + picture + "</g>";
}

QByteArray badgeSvg(int badges) {
    QByteArray out;
    if (badges & Locked)
        out += badge("#ebdbb2", "<path d='M49.5 51v-2.5a3 3 0 0 1 6 0V51' fill='none' stroke='@d' stroke-width='2'/>"
                                "<rect x='47.5' y='50.5' width='10' height='7' rx='1.5' fill='@d'/>", 0, -40);
    if (badges & Busy)
        out += badge("#83a598", "<circle cx='47.5' cy='52' r='2' fill='@d'/><circle cx='52.5' cy='52' r='2' fill='@d'/>"
                                "<circle cx='57.5' cy='52' r='2' fill='@d'/>");
    if (badges & Partial)
        out += badge("#fabd2f", "<path d='M52.5 46v7' fill='none' stroke='@d' stroke-width='3.6' stroke-linecap='round'/>"
                                "<circle cx='52.5' cy='58' r='2' fill='@d'/>");
    if (badges & Failed)
        out += badge("#fb4934", "<path d='M48.5 48l8 8M56.5 48l-8 8' fill='none' stroke='@d' stroke-width='3.4' stroke-linecap='round'/>");
    if (badges & Ac) out += badge("#fabd2f", "<path d='M54 44 47 53H52L50.5 60 58 50.5H53Z' fill='@d'/>");
    if (badges & Battery)
        out += badge("#b8bb26", "<rect x='46.5' y='48.5' width='10' height='7' rx='1.5' fill='@d'/>"
                                "<rect x='57.5' y='50.5' width='2' height='3' rx='.5' fill='@d'/>", badges & Ac ? -41 : 0);
    return out;
}

QImage render(const QByteArray &picture, const QByteArray &face, const QByteArray &edge, bool round, int px, int badges) {
    static QHash<QByteArray, QImage> cache;
    QByteArray svg = QByteArrayLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 64 64'>"
                                       "<rect x='4' y='5' width='56' height='56' rx='@r' fill='@e'/>"
                                       "<rect x='4' y='2' width='56' height='55' rx='@r' fill='@f'/>"
                                       "<rect x='5.5' y='3.5' width='53' height='52' rx='@i' fill='none' stroke='@c' "
                                       "stroke-opacity='.38' stroke-width='1.6'/>") + picture + badgeSvg(badges) + "</svg>";
    svg.replace("@r", round ? "27.5" : "14").replace("@i", round ? "26" : "12.5").replace("@e", edge).replace("@f", face)
       .replace("@d", "#282828").replace("@c", "#fbf1c7");
    const QByteArray key = QByteArray::number(px) + svg;
    if (const auto it = cache.constFind(key); it != cache.cend()) return *it;
    if (cache.size() > 300) cache.clear();  // every own colour a scene tries is drawn with all the pictures
    QImage image(px, px, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    QSvgRenderer(svg).render(&p, QRectF(0, 0, px, px));
    p.end();
    return *cache.insert(key, image);
}

/// A tile of the new interface: the panel's dark ground lit in the picture's colour, with a hairline rim. The ground is
/// part of the picture, so it looks the same in a notification or on a tray card.
QImage lit(QByteArray picture, const QColor &color, bool round, int px, int badges) {
    const QColor ground{QLatin1String(theme::BG1)};
    const bool light = ground.lightnessF() > 0.62;
    const auto mix = [](const QColor &a, const QColor &b, double t) {
        return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                                float(a.blueF() + (b.blueF() - a.blueF()) * t)).name().toLatin1();
    };
    // A colour of the user's own can be too dark or too pale to draw with; the tile keeps it, the lines move away.
    QColor ink = color;
    if (light) ink = color.lightnessF() > 0.42 ? QColor::fromHslF(std::max(0.f, color.hslHueF()), color.hslSaturationF() * .8f, .38f) : color;
    else if (color.lightnessF() < 0.62) ink = QColor::fromHslF(std::max(0.f, color.hslHueF()), color.hslSaturationF(), .72f);
    static QHash<QByteArray, QImage> cache;
    QByteArray marks = badgeSvg(badges);
    for (const Tone &t : TONES) marks.replace(t.face, t.lit);
    marks.replace("#1d2021", ground.name().toLatin1()).replace("@d", "#14161c");
    picture.replace("@d", ink.name().toLatin1());
    const QByteArray r = round ? "28.5" : "17";
    const QByteArray svg = "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 64 64'><defs><linearGradient id='f' x1='0' y1='0' x2='0' y2='1'>"
        "<stop offset='0' stop-color='" + mix(ground, color, light ? .36 : .44) + "'/><stop offset='1' stop-color='" + mix(ground, color, .14)
        + "'/></linearGradient></defs><rect x='3.5' y='3.5' width='57' height='57' rx='" + r + "' fill='url(#f)' stroke='" + mix(ground, ink, .52)
        + "' stroke-width='2'/><g transform='translate(32 32) scale(.86) translate(-32 -30)'>" + picture + "</g>" + marks + "</svg>";
    const QByteArray key = QByteArray::number(px) + svg;
    if (const auto it = cache.constFind(key); it != cache.cend()) return *it;
    if (cache.size() > 300) cache.clear();  // a theme editor leaves old grounds behind
    QImage image(px, px, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    QSvgRenderer(svg).render(&p, QRectF(0, 0, px, px));
    p.end();
    return *cache.insert(key, image);
}

const Mode *modeOf(const QString &profile) {
    for (const Mode &m : MODES) if (profile == QLatin1String(m.profile)) return &m;
    return nullptr;
}

QIcon sizes(const auto &draw) {
    QIcon icon;
    for (int px : {16, 22, 32, 48, 64}) icon.addPixmap(QPixmap::fromImage(draw(px)));
    return icon;
}

const Icon &find(const QString &stored) {
    for (const Icon &i : ICONS) if (stored == QString::fromUtf8(i.stored)) return i;
    return ICONS[0];
}

}  // namespace

QStringList icons() {
    QStringList out;
    for (const Icon &i : ICONS) out << QString::fromUtf8(i.stored);
    return out;
}

QString label(const QString &icon) { return QCoreApplication::translate("sceneicons", find(icon).label); }

QStringList tones() {
    QStringList out;
    for (const Tone &t : TONES) out << QString::fromLatin1(face(t));
    return out;
}

QString tone(const QString &accent) { return QString::fromLatin1(face(nearest(accent))); }

QString color(const QJsonObject &studio) {
    const QString stored = studio.value("color").toString();
    return studio.value("exactColor").toBool() && QColor(stored).isValid() ? stored : tone(stored);
}

QImage scene(const QString &icon, const QString &color, int px, int badges) {
    QByteArray picture = glyph(find(icon).glyph);
    const QColor c(color);
    if (fresh()) return lit(picture, c.isValid() ? c : QColor(QLatin1String(toneOf("aqua").lit)), false, px, badges);
    if (!c.isValid()) return render(picture, toneOf("aqua").face, toneOf("aqua").edge, false, px, badges);
    for (const Tone &t : TONES)
        if (c == QColor(QLatin1String(t.face))) return render(picture, t.face, t.edge, false, px, badges);
    // The dark ink would vanish on a dark tile: swap the two inks.
    if (qGray(c.rgb()) < 90) picture.replace("@d", "@x").replace("@c", "@d").replace("@x", "@c");
    return render(picture, c.name().toLatin1(), c.darker(170).name().toLatin1(), false, px, badges);
}

QImage power(const QString &profile, int px) {
    const Mode *m = modeOf(profile);
    if (fresh()) return lit(glyph(m ? m->glyph : "bolt"), powerColor(profile), true, px, None);
    if (m) return render(glyph(m->glyph), toneOf(m->tone).face, toneOf(m->tone).edge, true, px, None);
    return render(glyph("bolt"), toneOf("cream").face, toneOf("cream").edge, true, px, None);
}

QColor powerColor(const QString &profile) {
    const Mode *m = modeOf(profile);
    return QColor(QLatin1String(m && fresh() ? m->lit : face(toneOf(m ? m->tone : "cream"))));
}

namespace {
QImage inked(QByteArray picture, int px, const QColor &ink, const QColor &detail) {
    picture.replace("@d", ink.name().toLatin1()).replace("@c", detail.name().toLatin1());
    static QHash<QByteArray, QImage> cache;  // the cards are painted on every hover and step
    const QByteArray key = QByteArray::number(px) + picture;
    if (const auto it = cache.constFind(key); it != cache.cend()) return *it;
    if (cache.size() > 200) cache.clear();
    QImage image(px, px, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    QSvgRenderer("<svg xmlns='http://www.w3.org/2000/svg' viewBox='6 4 52 52'>" + picture + "</svg>").render(&p, QRectF(0, 0, px, px));
    p.end();
    return *cache.insert(key, image);
}
}  // namespace

QImage powerGlyph(const QString &profile, int px, const QColor &ink, const QColor &detail) {
    const Mode *m = modeOf(profile);
    return inked(glyph(m ? m->glyph : "bolt"), px, ink, detail);
}

QImage sceneGlyph(const QString &icon, int px, const QColor &ink, const QColor &detail) { return inked(glyph(find(icon).glyph), px, ink, detail); }

QIcon sceneIcon(const QString &icon, const QString &color) {
    return sizes([&](int px) { return scene(icon, color, px); });
}

QIcon powerIcon(const QString &profile) {
    return sizes([&](int px) { return power(profile, px); });
}

}  // namespace sceneicons
