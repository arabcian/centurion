#pragma once
// Single source of truth for the look — port of theme.py.
#include <QBrush>
#include <QColor>
#include <QIcon>
#include <QObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <functional>
#include <optional>

class QApplication;

namespace theme {
// Graphite with a mist-blue accent. Surfaces step up in small, even increments
// (window → card → inner panel → control → hover); text you type into sits in
// a recessed WELL, below the card, so "type here" and "press here" read apart
// at a glance. Borders are hairlines that separate, they never frame. The accent is
// reserved for what is active: the selected tab, primary actions, slider fill,
// checked state, focus.
// Values of the active palette (see PALETTES in theme.cpp), set by load()
// before any widget exists. Stable addresses after load(); GUI-thread only.
inline const char *BG0 = "#151c26", *BG1 = "#1f2834", *BG2 = "#252f3c", *BG3 = "#2c3644",
    *BG4 = "#333e4e", *WELL = "#10161e", *BORDER = "#485567", *BORDER_SOFT = "#2e3948", *FG = "#dfe2e6",
    *FG_DIM = "#b6bcc1", *MUTED = "#a7aeb9", *ACCENT = "#9fbfd4", *ACCENT_SOFT = "#688da6",
    *OK = "#90c491", *WARN = "#e3c072", *DANGER = "#eb9793", *DANGER_SOFT = "#8c4a48",
    *INFO = "#84b4d8", *PURPLE = "#bba3e0";
/// Ryzen red, for the readings of an AMD processor. Not a palette colour: worked out from the active palette so
/// that it stays readable there, with a stable address like the tokens above. Orange enough to stand apart from DANGER.
inline const char *RYZEN = "#ff2e14";
inline constexpr int FONT_PT = 9, RADIUS = 14;
/// Experimental layout scale, on a 4 px grid: margins and gaps in the Experimental
/// shell and pages use these names, not literals. Classic keeps its own values.
inline constexpr int GAP_XS = 4, GAP_S = 8, GAP_M = 12, GAP_L = 16, GAP_XL = 24;
/// Experimental control height: buttons, line edits, combos and spin boxes on one row line up.
inline constexpr int CONTROL_H = 30;
/// Experimental type scale (points at the default 9 pt; the typography preference scales all four).
inline constexpr int TITLE_PT = 13, SECTION_PT = 10, BODY_PT = FONT_PT, SMALL_PT = 8;
/// Brand mark at the start of the header bezel (MainWindow): icon size, its x and
/// the gap to the "Centurion" wordmark. The page rail starts at brandInset().
inline constexpr int BRAND_X = 16, BRAND_ICON = 22, BRAND_GAP = 9;
int brandInset();

/// Per-profile colour, after the Legion power-button LED: Quiet/Power Saver
/// blue, Balanced white, Performance red, Custom purple (Extreme: magenta).
QString profileAccent(const QString &profile);

/// Premade palettes: (id, display name), in menu order.
QList<QPair<QString, QString>> themes();
QString currentTheme();
/// Three-colour preview for the theme combobox; no theme changes or I/O.
QIcon themePreviewIcon(const QString &id);
/// Experimental interface is selected by default on this branch; classic remains available.
bool experimentalEnabled();
/// For the tests of the old layout, which this release does not offer: lets ui/mode and CENTURION_UI choose it again.
void offerClassicLayout();
/// Whether pages are painted with light, gradients, glass faces and animation. Off: the same layout, drawn flat
/// with the plain palettes and icons. Only drawing code asks this; what stands where is experimentalEnabled().
/// CENTURION_GRAPHICS=plain|rich overrides the build's default.
bool richGraphics();
/// `g` as it is painted: itself, or one flat colour between its ends.
QBrush shade(const QGradient &g);
/// A style sheet with its linear gradients turned into flat colours, when graphics are plain.
QString flat(QString sheet);
bool saveUiMode(bool experimental);
/// Density is a startup presentation preference; no hardware state changes.
bool compactDensity();
bool saveCompactDensity(bool compact);
/// Experimental navigation icons: per-page colours, or one neutral stroke (default).
/// Saving refreshes bound icons in place; no hardware state changes.
bool colorNavIcons();
bool saveColorNavIcons(bool on);
/// Accent colour used instead of the palette's own, with every palette ("#rrggbb"; empty: the palette's own).
/// Saved and applied in place; adjusted per palette until it is readable there.
QString accentPreference();
bool applyLiveAccent(QApplication &app, const QString &color);
struct Typography { QString family, numericFamily; int points = FONT_PT; };
/// Titles of pages, cards and groups (Experimental): the text colour, in the display face.
const char *heading();
/// Depth of the Experimental interface: `light` laid over the backdrop makes a panel (`top` to `bottom` opacity)
/// or a key on it. Each value is lowered until every text token of the palette keeps four fifths
/// of the contrast it has on the window colour, and 4.5:1, on the result.
struct Glass { QColor light; double top = 0, bottom = 0, key = 0; };
Glass glass();
QColor backdropTop();
QColor backdropBottom();
/// Brightness (0…255) of the backdrop's middle, for dither.h.
int ground();
/// What lights the pages and panels: the accent. Yellow and lime light turns a cool surface olive, so there it is the
/// surface's own colour, and the accent stays with the marks.
QColor pageLight();
/// A palette hue deep enough to colour a dark panel without lifting its brightness past what the text allows.
QColor pigment(const QColor &hue);
/// The strongest opacity up to `wanted` at which `hue` may light the backdrop or a panel: text stays readable on it.
double readableTint(const QColor &hue, double wanted);
/// The bundled display and brand faces; empty when they are not available or the user chose a family.
QString displayFamily();
QString brandFamily();
Typography typographyPreference();
bool saveTypography(const Typography &value);
/// Reads the saved choice (~/.config/centurion/gui.ini) and sets the tokens.
void load();
bool saveTheme(const QString &id);
QStringList paletteColors(const QString &id);
QStringList paletteTokenNames();
struct ContrastCheck { QString role, foreground, background; double ratio, target; bool exempt = false; };
/// WCAG sRGB contrast for opaque colors; invalid palette -> no checks.
double contrastRatio(const QColor &a, const QColor &b);
QColor contrastingTextColor(const QColor &background);
QList<ContrastCheck> contrastChecks(const QStringList &colors);
bool validPaletteColor(const QString &color);
bool validCustomPalette(const QStringList &colors);
/// Draft-only correction of the audited opaque token pairs; no settings or hardware writes.
std::optional<QStringList> repairPaletteContrast(const QStringList &colors);
bool saveCustomPalette(const QStringList &colors);
/// Quit, then start again in place with the window open (main() does the exec).
void setRestartGuard(std::function<bool()> guard);
void requestRestart();
bool restartRequested();
/// "rgba(r, g, b, a)" of a theme colour — tints for banners and selections.
QString rgba(const char *hex, double alpha);
/// Callout frame: a faint wash of `color` with a matching hairline. `selector`
/// scopes it (e.g. "#tuneBanner") so child labels keep their own look.
QString banner(const char *color, const QString &selector = QString());
class ThemeEvents : public QObject {
    Q_OBJECT
Q_SIGNALS:
    void themeChanged(quint64 revision);
};
ThemeEvents &events();
quint64 revision();
/// Presentation-only refresh bound to the receiver lifetime. Register once at
/// construction; callbacks must not read hardware, mutate drafts or persist settings.
void bindPresentation(QObject *owner, std::function<void()> refresh);
qint64 lastLiveRefreshNanos();
/// In-memory live change for migrated workspaces, not a persistent preference.
/// Callers must refresh cached semantic icons/brushes/local styles on the signal.
bool applyLivePalette(QApplication &app, const QString &id);
/// Persist the selected palette and apply the same validated snapshot in-place.
/// An invalid palette or failed settings sync leaves the running theme unchanged.
bool applyLivePreference(QApplication &app, const QString &id);
bool applyLiveCustomPreference(QApplication &app, const QStringList &colors);
/// Replaceable presentation-only stylesheet binding; one callback per widget.
/// Capture immutable state by value, or read current presentation state at refresh.
void setLiveSheet(QWidget *widget, std::function<QString()> render);
/// Renders it again: something else it reads has changed.
void refreshLiveSheet(QWidget *widget);
/// Experimental: `selector` drawn as a glass panel, for a page with a style sheet of its own.
QString panelSheet(const QString &selector);
void apply(QApplication &app);
// The same in two steps, for start-up: with the application style sheet already set, every
// addWidget()/addTab() while the window is being built re-matches the whole sheet against the
// subtree it moves (about two thirds of the constructor's time). main() builds the window
// between the two calls, so each widget is matched once.
void applyBase(QApplication &app);
void applySheet(QApplication &app);
/// Styles one window only, until applySheet(): for the tray's panel while the main window was never shown.
void applySheetTo(QWidget *window);
/// setStyleSheet() re-polishes the widget (and re-resolves every style rule
/// for it) even when the sheet is identical; the tabs that restyle a label on
/// every poll go through this so an unchanged state costs a string compare.
inline void setSheet(QWidget *w, const QString &css) { if (w->styleSheet() != css) w->setStyleSheet(css); }
}
