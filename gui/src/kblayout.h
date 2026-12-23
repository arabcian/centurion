#pragma once
// Physical keyboard geometry for the Lighting tab.
//
// The Spectrum controller reports its LEDs as a coarse 22×9 matrix: keys sit
// in whatever column their LED is wired to, unused matrix slots read 0 and
// every key is one cell wide unless its code repeats. Drawn as-is that leaves
// holes in the middle of the keyboard and loses the stagger. This module maps
// controller codes (and the lamp array's HID usages) to real key positions (key
// units) for the chassis we know, and resolves legends from the user's layout, so
// one ISO geometry serves TR-Q, TR-F, DE, UK…
//
// Anything unrecognised (a code not in the table) makes forMap() return an
// empty list and the view falls back to the controller's matrix.
//
// Which layout: the one chosen in the Lighting tab, or found out, in this order: the compositor's own keymap
// (Wayland) or setxkbmap (X11), the country the keyboard reports, KDE's settings, xorg.conf.d, vconsole.conf,
// Debian's and OpenRC's files, and on an ISO board the region. choose() takes the first that fits the board.
#include "lighting.h"
#include <QHash>
#include <QObject>
#include <QList>
#include <QRectF>
#include <QSet>
#include <QString>

namespace kblayout {

enum class Form { Unknown, Ansi, Iso };

struct Key {
    int code = 0;
    QRectF rect;          // key units; y in row units (the view applies the key aspect)
    int evdev = 0;        // Linux KEY_* code for XKB legends, 0 = fixed legend
    QString label;        // fixed / fallback legend
    bool bar = false;     // chassis accent LED (drawn as a thin bar)
    int usage = 0;        // HID keyboard usage
};

/// The keyboard without its light strips, in key units, and how a key is drawn: its height in key widths.
inline constexpr double WIDTH = 17.8, HEIGHT = 6.52, KeyAspect = 0.9;
/// The light strips: how thick they are, and where the rear and the front one are drawn.
inline constexpr double BarThickness = 0.2, RearY = -0.45, FrontY = HEIGHT + 0.45 - BarThickness;
/// Light `index` of the `count` equally long ones of a strip at `y`.
QRectF stripRect(int index, int count, double y);

/// Physical form the controller's map describes (ISO has the 102nd key and the ISO Enter row).
Form formOf(const lighting::KeyMap &m);
QString formName(Form f);

/// Geometry for every code in `m` (a code may have several rects, e.g. the ISO
/// Enter); empty when the map holds a code this table does not know.
QList<Key> forMap(const lighting::KeyMap &m);
/// The same for the HID usages of a lamp array (`code` is the usage then); empty unless they are exactly
/// the keys of this chassis.
QList<Key> forUsages(const QSet<int> &usages);

struct Layout {
    QString layout, variant;  // XKB names; from a compositor's keymap `layout` is its title ("Turkish")
    QString source{};         // where it was found, empty = chosen or the fallback
    QByteArray keymap{};      // a compositor's keymap, and which of its layouts this is
    int group = 0;
    bool operator==(const Layout &) const = default;
    QString id() const;       // "tr", "tr(f)"
};
/// The layouts the keyboard and the settings under `root` and `home` name, best source first.
QList<Layout> storedLayouts(const QString &root, const QString &home);
/// The first layout that exists and fits the board: an ISO board passes over US layouts for the next one that
/// differs. Layouts of source "region" only count there. US if nothing fits.
Layout choose(const QList<Layout> &candidates, Form form);

/// The layouts offered by name: id ("tr(f)") and title.
const QList<std::pair<QString, QString>> &layoutChoices();
/// The layout the user chose (id), empty = found out. Kept in gui.ini.
QString preferredLayout();
void setPreferredLayout(const QString &id);
/// The physical board, as soon as it is known.
void setBoard(Form form);
/// Looks for the layout again (after it was changed in the desktop's settings).
void redetect();

/// Legends for the keys in the active layout (CENTURION_XKB_LAYOUT / CENTURION_XKB_VARIANT override
/// everything). Keys without an evdev code, or when xkbcommon is unavailable, keep their fixed label.
QHash<int, QString> legends(const QList<Key> &keys);

const Layout &activeLayout();
/// "Turkish, Wayland", "tr(f)", "us, kxkbrc"… — the layout legends() used, and where it was found.
QString activeLayoutName();

/// The compositor and setxkbmap answer in the background; until then legends() uses what the settings
/// say. `detected` fires whenever the active layout changed.
class Notifier : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
Q_SIGNALS:
    void detected();
};
Notifier &notifier();

} // namespace kblayout
