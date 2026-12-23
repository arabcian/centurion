#include "kblayout.h"
#include "consolelog.h"
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QThreadPool>
#include <QTimeZone>
#include <QTimer>
#include <iterator>
#include <optional>
#include <utility>
#ifdef CENTURION_HAVE_XKB
#include <xkbcommon/xkbcommon.h>
#endif
#ifdef CENTURION_HAVE_WAYLAND
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#endif

namespace kblayout {

// Legion Pro 7 16AFR10H (Gen10 16", numpad), measured on the keyboard: x/w in key widths, y/h in key
// heights. Every row runs from the left edge to the right one, Del ends where Backspace, Enter, the right
// Shift and → end, and Home … PgDn stand on the four numpad columns. Codes as the controller reports
// them, usages as the lamp array does.
namespace {

constexpr double FROW_H = 0.72, R1 = FROW_H, R2 = R1 + 1, R3 = R2 + 1, R4 = R3 + 1, R5 = R4 + 1;
constexpr double LOW_H = 0.9, R6 = R5 + LOW_H;                       // the modifier and the arrow row are lower
static_assert(R6 + LOW_H > HEIGHT - 1e-9 && R6 + LOW_H < HEIGHT + 1e-9);
constexpr double NP = 14.4, NW = (WIDTH - NP) / 4;                   // the main block's width, a numpad column
constexpr double ARROW = 1.1, A = NP - 3 * ARROW;                    // the arrows stand flush with the main block

constexpr int KpDot = 83;  // KEY_KPDOT

struct Def { int code, usage; double x, y, w, h; int evdev; const char *label; };

// Keys identical on ANSI and ISO boards.
const Def COMMON[] = {
    // number row
    {0x16, 0x35, 0, R1, 0.8, 1, 41, "`"},
    {0x17, 0x1e, 0.8, R1, 1, 1, 2, "1"}, {0x18, 0x1f, 1.8, R1, 1, 1, 3, "2"}, {0x19, 0x20, 2.8, R1, 1, 1, 4, "3"},
    {0x1a, 0x21, 3.8, R1, 1, 1, 5, "4"}, {0x1b, 0x22, 4.8, R1, 1, 1, 6, "5"}, {0x1c, 0x23, 5.8, R1, 1, 1, 7, "6"},
    {0x1d, 0x24, 6.8, R1, 1, 1, 8, "7"}, {0x1e, 0x25, 7.8, R1, 1, 1, 9, "8"}, {0x1f, 0x26, 8.8, R1, 1, 1, 10, "9"},
    {0x20, 0x27, 9.8, R1, 1, 1, 11, "0"}, {0x21, 0x2d, 10.8, R1, 1, 1, 12, "-"}, {0x22, 0x2e, 11.8, R1, 1, 1, 13, "="},
    {0x38, 0x2a, 12.8, R1, 1.6, 1, 0, "Bksp"},
    // top letter row
    {0x40, 0x2b, 0, R2, 1.3, 1, 0, "Tab"},
    {0x42, 0x14, 1.3, R2, 1, 1, 16, "Q"}, {0x43, 0x1a, 2.3, R2, 1, 1, 17, "W"}, {0x44, 0x08, 3.3, R2, 1, 1, 18, "E"},
    {0x45, 0x15, 4.3, R2, 1, 1, 19, "R"}, {0x46, 0x17, 5.3, R2, 1, 1, 20, "T"}, {0x47, 0x1c, 6.3, R2, 1, 1, 21, "Y"},
    {0x48, 0x18, 7.3, R2, 1, 1, 22, "U"}, {0x49, 0x0c, 8.3, R2, 1, 1, 23, "I"}, {0x4a, 0x12, 9.3, R2, 1, 1, 24, "O"},
    {0x4b, 0x13, 10.3, R2, 1, 1, 25, "P"}, {0x4c, 0x2f, 11.3, R2, 1, 1, 26, "["}, {0x4d, 0x30, 12.3, R2, 1, 1, 27, "]"},
    // home row
    {0x55, 0x39, 0, R3, 1.55, 1, 0, "Caps"},
    {0x6d, 0x04, 1.55, R3, 1, 1, 30, "A"}, {0x6e, 0x16, 2.55, R3, 1, 1, 31, "S"}, {0x58, 0x07, 3.55, R3, 1, 1, 32, "D"},
    {0x59, 0x09, 4.55, R3, 1, 1, 33, "F"}, {0x5a, 0x0a, 5.55, R3, 1, 1, 34, "G"}, {0x71, 0x0b, 6.55, R3, 1, 1, 35, "H"},
    {0x72, 0x0d, 7.55, R3, 1, 1, 36, "J"}, {0x5b, 0x0e, 8.55, R3, 1, 1, 37, "K"}, {0x5c, 0x0f, 9.55, R3, 1, 1, 38, "L"},
    {0x5d, 0x33, 10.55, R3, 1, 1, 39, ";"}, {0x5f, 0x34, 11.55, R3, 1, 1, 40, "'"},
    // bottom letter row (the left Shift differs, see below)
    {0x82, 0x1d, 2.05, R4, 1, 1, 44, "Z"}, {0x83, 0x1b, 3.05, R4, 1, 1, 45, "X"}, {0x6f, 0x06, 4.05, R4, 1, 1, 46, "C"},
    {0x70, 0x19, 5.05, R4, 1, 1, 47, "V"}, {0x87, 0x05, 6.05, R4, 1, 1, 48, "B"}, {0x88, 0x11, 7.05, R4, 1, 1, 49, "N"},
    {0x73, 0x10, 8.05, R4, 1, 1, 50, "M"}, {0x74, 0x36, 9.05, R4, 1, 1, 51, ","}, {0x75, 0x37, 10.05, R4, 1, 1, 52, "."},
    {0x76, 0x38, 11.05, R4, 1, 1, 53, "/"}, {0x8d, 0xe5, 12.05, R4, NP - 12.05, 1, 0, "Shift"},
    // modifiers, and the arrows: ↑ beside them, the other three in a row of their own
    {0x7f, 0xe0, 0, R5, 1.05, LOW_H, 0, "Ctrl"}, {0x80, 0xfe, 1.05, R5, 1, LOW_H, 0, "Fn"},
    {0x96, 0xe3, 2.05, R5, 1, LOW_H, 0, "Super"}, {0x97, 0xe2, 3.05, R5, 1, LOW_H, 0, "Alt"},
    {0x98, 0x2c, 4.05, R5, 5, LOW_H, 0, "Space"}, {0x9a, 0xe6, 9.05, R5, 1, LOW_H, 0, "AltGr"},
    {0x9b, 0x72, 10.05, R5, 1, LOW_H, 0, "Copilot"},
    {0x9d, 0x52, A + ARROW, R5, ARROW, LOW_H, 0, "↑"}, {0x9c, 0x50, A, R6, ARROW, LOW_H, 0, "←"},
    {0x9f, 0x51, A + ARROW, R6, ARROW, LOW_H, 0, "↓"}, {0xa1, 0x4f, A + 2 * ARROW, R6, ARROW, LOW_H, 0, "→"},
    // numpad (fixed legends, except the decimal key: a comma on many layouts)
    {0x26, 0x53, NP, R1, NW, 1, 0, "Num"}, {0x27, 0x54, NP + NW, R1, NW, 1, 0, "/"},
    {0x28, 0x55, NP + 2 * NW, R1, NW, 1, 0, "*"}, {0x29, 0x56, NP + 3 * NW, R1, NW, 1, 0, "−"},
    {0x4f, 0x5f, NP, R2, NW, 1, 0, "7"}, {0x50, 0x60, NP + NW, R2, NW, 1, 0, "8"}, {0x51, 0x61, NP + 2 * NW, R2, NW, 1, 0, "9"},
    {0x68, 0x57, NP + 3 * NW, R2, NW, 2, 0, "+"},
    {0x79, 0x5c, NP, R3, NW, 1, 0, "4"}, {0x7b, 0x5d, NP + NW, R3, NW, 1, 0, "5"}, {0x7c, 0x5e, NP + 2 * NW, R3, NW, 1, 0, "6"},
    {0x8e, 0x59, NP, R4, NW, 1, 0, "1"}, {0x90, 0x5a, NP + NW, R4, NW, 1, 0, "2"}, {0x92, 0x5b, NP + 2 * NW, R4, NW, 1, 0, "3"},
    {0xa7, 0x58, NP + 3 * NW, R4, NW, 1 + LOW_H, 0, "Enter"},
    {0xa3, 0x62, NP, R5, 2 * NW, LOW_H, 0, "0"}, {0xa5, 0x63, NP + 2 * NW, R5, NW, LOW_H, KpDot, "."},
};

const Def ISO_ONLY[] = {
    {0x77, 0x28, 13.3, R2, NP - 13.3, 1, 0, "Enter"},   // ISO Enter: upper part…
    {0x77, 0x28, 13.55, R3, NP - 13.55, 1, 0, ""},      // …and lower part (one LED)
    {0xa8, 0x32, 12.55, R3, 1, 1, 43, "#"},             // key left of Enter
    {0x6a, 0xe1, 0, R4, 1.05, 1, 0, "Shift"},
    {0x4e, 0x64, 1.05, R4, 1, 1, 86, "<"},              // 102nd key
};

// ANSI: derived from the ISO board (0x4e as the backslash above Enter).
// Not verified on hardware; forMap() still requires every reported code to be here.
const Def ANSI_ONLY[] = {
    {0x4e, 0x31, 13.3, R2, NP - 13.3, 1, 43, "\\"},
    {0x77, 0x28, 12.55, R3, NP - 12.55, 1, 0, "Enter"},
    {0x6a, 0xe1, 0, R4, 2.05, 1, 0, "Shift"},
};

struct Top { int usage; const char *label; };
const Top FROW[] = {{0x29, "Esc"}, {0x3a, "F1"}, {0x3b, "F2"}, {0x3c, "F3"}, {0x3d, "F4"}, {0x3e, "F5"}, {0x3f, "F6"},
                    {0x40, "F7"}, {0x41, "F8"}, {0x42, "F9"}, {0x43, "F10"}, {0x44, "F11"}, {0x45, "F12"}, {0x49, "Ins"},
                    {0x46, "PrtSc"}, {0x4c, "Del"}, {0x4a, "Home"}, {0x4d, "End"}, {0x4b, "PgUp"}, {0x4e, "PgDn"}};

// Esc, F1–F12 in groups of four, Ins PrtSc Del up to the main block's edge, then the numpad columns.
QRectF topRect(int i) {
    constexpr double ESC = 0.95, F = 0.855, SPLIT = 0.1;
    if (i == 0) return {0, 0, ESC, FROW_H};
    if (i <= 12) return {ESC + (i - 1) * F + (i - 1) / 4 * SPLIT, 0, F, FROW_H};
    constexpr double start = ESC + 12 * F + 3 * SPLIT, w = (NP - start) / 3;
    if (i <= 15) return {start + (i - 13) * w, 0, w, FROW_H};
    return {NP + (i - 16) * NW, 0, NW, FROW_H};
}

// The whole board, codes as the controller reports them.
QList<Key> board(Form form) {
    QList<Key> keys;
    for (int i = 0; i < int(std::size(FROW)); ++i)
        keys.append({i + 1, topRect(i), 0, QString::fromLatin1(FROW[i].label), false, FROW[i].usage});
    const auto add = [&](const Def &d) {
        keys.append({d.code, QRectF(d.x, d.y, d.w, d.h), d.evdev, QString::fromUtf8(d.label), false, d.usage});
    };
    for (const Def &d : COMMON) add(d);
    if (form == Form::Iso) for (const Def &d : ISO_ONLY) add(d);
    else for (const Def &d : ANSI_ONLY) add(d);
    return keys;
}

// Accent bars around the keys, by the edge of the controller matrix their codes lie on. The lights of an
// edge are equally long and share its whole length, so both ends line up with the keys.
QList<Key> perimeter(const lighting::KeyMap &m) {
    QList<int> rear, front, left, right;
    for (int c = 0; c < m.cols; ++c)
        for (int r = 0; r < m.rows; ++r) {
            const int k = m.at(r, c);
            if (!lighting::isPerimeter(k)) continue;
            auto &edge = c == 0 ? left : c == m.cols - 1 ? right : r < m.rows / 2 ? rear : front;
            if (!edge.contains(k)) edge << k;
        }
    QList<Key> out;
    for (const auto &[codes, y] : {std::pair(rear, RearY), std::pair(front, FrontY)})
        for (int i = 0; i < codes.size(); ++i)
            out.append({codes[i], stripRect(i, int(codes.size()), y), 0, {}, true, 0});
    for (const auto &[codes, x] : {std::pair(left, -0.45), std::pair(right, WIDTH + 0.45 - BarThickness)})
        for (int i = 0; i < codes.size(); ++i) {
            const double h = HEIGHT / double(codes.size());
            out.append({codes[i], QRectF(x, i * h + 0.05, BarThickness, h - 0.1), 0, {}, true, 0});
        }
    return out;
}

} // namespace

QRectF stripRect(int index, int count, double y) {
    const double w = WIDTH / count;
    return QRectF(index * w + 0.05, y, w - 0.1, BarThickness);
}

Form formOf(const lighting::KeyMap &m) {
    if (m.isEmpty()) return Form::Unknown;
    const QList<int> codes = m.unique();
    if (codes.contains(0xa8)) return Form::Iso;
    if (codes.contains(0x77)) return Form::Ansi;
    return Form::Unknown;
}

QString formName(Form f) {
    switch (f) {
    case Form::Iso: return QStringLiteral("ISO");
    case Form::Ansi: return QStringLiteral("ANSI");
    case Form::Unknown: break;
    }
    return QStringLiteral("unknown");
}

QList<Key> forMap(const lighting::KeyMap &m) {
    const Form form = formOf(m);
    if (form == Form::Unknown) return {};
    QList<Key> keys = board(form);
    // Every key LED the controller reports must be placed, or the drawing
    // would silently drop keys: fall back to the matrix instead.
    QSet<int> known;
    for (const Key &k : std::as_const(keys)) known.insert(k.code);
    for (int k : m.unique())
        if (!lighting::isPerimeter(k) && m.zoneOf(k) == lighting::Zone::Keyboard && !known.contains(k)) return {};
    // …and drop table entries this board does not have.
    const QList<int> present = m.unique();
    keys.removeIf([&](const Key &k) { return !present.contains(k.code); });
    keys << perimeter(m);
    return keys;
}

QList<Key> forUsages(const QSet<int> &usages) {
    QList<Key> keys = board(usages.contains(0x64) ? Form::Iso : Form::Ansi);
    QSet<int> known;
    for (Key &k : keys) known.insert(k.code = k.usage);
    // The very same keys: a board without a numpad, say, is not this one with holes.
    return known == usages ? keys : QList<Key>{};
}

// ── the user's layout ───────────────────────────────────────────────────────

namespace {

QSettings guiSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}
constexpr auto LegendsKey = "lighting/key_legends";

/// "tr(f)" ↔ {tr, f}
Layout parseId(const QString &id) {
    static const QRegularExpression form(QStringLiteral("^([a-z]{2,8})(?:\\(([A-Za-z0-9_-]{1,40})\\))?$"));
    const auto m = form.match(id);
    return m.hasMatch() ? Layout{m.captured(1), m.captured(2)} : Layout{};
}

QList<Layout> listOf(const QString &layouts, const QString &variants, const QString &source) {
    QList<Layout> out;
    const auto names = layouts.split(','), forms = variants.split(',');
    for (int i = 0; i < names.size(); ++i)
        if (const QString name = names[i].trimmed(); !name.isEmpty()) out.append({name, forms.value(i).trimmed(), source});
    return out;
}

QString readText(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(1 << 16)) : QString();
}

/// KEY=value of a shell-style file, quotes removed.
QString shellValue(const QString &text, const QString &key) {
    const QRegularExpression line(QStringLiteral("^\\s*%1\\s*=\\s*[\"']?([^\"'\\n#]*)").arg(key), QRegularExpression::MultilineOption);
    return line.match(text).captured(1).trimmed();
}

/// A console keymap's name ("trq", "tr_f-latin5", "de-latin1", "uk") as an XKB layout.
Layout consoleLayout(QString name) {
    name = name.section('/', -1).section('.', 0, 0).toLower();
    if (name.startsWith(QLatin1String("trf")) || name.startsWith(QLatin1String("tr_f"))) return {QStringLiteral("tr"), QStringLiteral("f")};
    if (name.startsWith(QLatin1String("trq"))) return {QStringLiteral("tr"), {}};
    if (name.startsWith(QLatin1String("uk"))) return {QStringLiteral("gb"), {}};
    static const QRegularExpression two(QStringLiteral("^([a-z]{2})(?![a-z])"));
    return {two.match(name).captured(1), {}};
}

/// The country a USB keyboard was built for (HID 1.11, 6.2.1). 0 says nothing, and 33 (US) is what
/// makers leave in every keyboard, so neither counts.
Layout countryLayout(int code) {
    static const QHash<int, QString> known{
        {1, "ara"}, {2, "be"}, {5, "cz"}, {6, "dk"}, {7, "fi"}, {8, "fr"}, {9, "de"}, {10, "gr"}, {11, "il"}, {12, "hu"},
        {14, "it"}, {15, "jp"}, {16, "kr"}, {17, "latam"}, {19, "no"}, {20, "ir"}, {22, "pt"}, {23, "ru"}, {24, "sk"},
        {25, "es"}, {26, "se"}, {28, "ch"}, {29, "ch"}, {31, "tr"}, {32, "gb"}, {35, "tr(f)"}, {27, "ch(fr)"}};
    return parseId(known.value(code));
}

/// The layout keyboards sold in a country carry; nothing where US keyboards are usual.
Layout territoryLayout(QLocale::Territory t) {
    switch (t) {
    case QLocale::Turkey: return {QStringLiteral("tr"), {}};
    case QLocale::Germany: case QLocale::Austria: return {QStringLiteral("de"), {}};
    case QLocale::France: return {QStringLiteral("fr"), {}};
    case QLocale::UnitedKingdom: case QLocale::Ireland: return {QStringLiteral("gb"), {}};
    case QLocale::Spain: return {QStringLiteral("es"), {}};
    case QLocale::Italy: return {QStringLiteral("it"), {}};
    case QLocale::Portugal: return {QStringLiteral("pt"), {}};
    case QLocale::Brazil: return {QStringLiteral("br"), {}};
    case QLocale::Switzerland: return {QStringLiteral("ch"), {}};
    case QLocale::Belgium: return {QStringLiteral("be"), {}};
    case QLocale::Sweden: return {QStringLiteral("se"), {}};
    case QLocale::Finland: return {QStringLiteral("fi"), {}};
    case QLocale::Norway: return {QStringLiteral("no"), {}};
    case QLocale::Denmark: return {QStringLiteral("dk"), {}};
    case QLocale::Czechia: return {QStringLiteral("cz"), {}};
    case QLocale::Slovakia: return {QStringLiteral("sk"), {}};
    case QLocale::Hungary: return {QStringLiteral("hu"), {}};
    case QLocale::Greece: return {QStringLiteral("gr"), {}};
    default: return {};
    }
}

/// What the region settings say, language first; only a hint (see choose()).
QList<Layout> regionLayouts() {
    QList<Layout> out;
    for (const char *name : {"LC_ALL", "LC_CTYPE", "LANG", "LC_TIME", "LC_MONETARY", "LC_MEASUREMENT", "LC_PAPER"})
        if (const QString value = qEnvironmentVariable(name); value.contains('_'))
            out << territoryLayout(QLocale(value.section('.', 0, 0)).territory());
    out << territoryLayout(QTimeZone::systemTimeZone().territory());
    out.removeIf([](const Layout &l) { return l.layout.isEmpty(); });
    for (Layout &l : out) l.source = QStringLiteral("region");
    return out;
}

#ifdef CENTURION_HAVE_XKB
QString deadLegend(xkb_keysym_t sym) {
    char name[64];
    if (xkb_keysym_get_name(sym, name, sizeof name) <= 0) return {};
    static const QHash<QString, QString> dead = {
        {"grave", "`"}, {"acute", "´"}, {"circumflex", "^"}, {"tilde", "~"}, {"diaeresis", "¨"},
        {"cedilla", "¸"}, {"abovedot", "˙"}, {"breve", "˘"}, {"caron", "ˇ"}, {"doubleacute", "˝"},
        {"ogonek", "˛"}, {"abovering", "˚"}, {"macron", "¯"},
    };
    const QString n = QString::fromLatin1(name);
    return n.startsWith(QLatin1String("dead_")) ? dead.value(n.mid(5)) : QString();
}

QString symLegend(xkb_keysym_t sym) {
    if (const uint32_t u = xkb_keysym_to_utf32(sym); u >= 0x20 && u != 0x7f)
        return QString::fromUcs4(reinterpret_cast<const char32_t *>(&u), 1);
    return deadLegend(sym);
}

struct Xkb {
    xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    xkb_keymap *map = nullptr;
    explicit Xkb(const Layout &l) {
        if (!context) return;
        xkb_context_set_log_level(context, XKB_LOG_LEVEL_CRITICAL);  // an unknown name is an answer here
        const QByteArray name = l.layout.toUtf8(), variant = l.variant.toUtf8();
        const xkb_rule_names names{nullptr, nullptr, name.constData(), variant.isEmpty() ? nullptr : variant.constData(), nullptr};
        map = l.keymap.isEmpty() ? xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS)
                                 : xkb_keymap_new_from_string(context, l.keymap.constData(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    ~Xkb() { xkb_keymap_unref(map); xkb_context_unref(context); }
    Q_DISABLE_COPY_MOVE(Xkb)
};

/// The printed legend of every key a layout changes, by evdev code; empty for a layout that does not exist.
QHash<int, QString> tableOf(const Layout &l) {
    const Xkb xkb(l);
    QHash<int, QString> out;
    if (!xkb.map) return out;
    const auto legend = [&](int evdev, xkb_level_index_t level) {
        const xkb_keysym_t *syms = nullptr;
        return xkb_keymap_key_get_syms_by_level(xkb.map, xkb_keycode_t(evdev + 8), xkb_layout_index_t(l.group), level, &syms) == 1
            ? symLegend(syms[0]) : QString();
    };
    for (int code = 2; code <= 86; ++code) {
        const bool changes = code <= 13 || (code >= 16 && code <= 27) || (code >= 30 && code <= 41) || (code >= 43 && code <= 53)
            || code == KpDot || code == 86;
        if (!changes) continue;
        QString s = legend(code, code == KpDot ? 1 : 0);  // the decimal key's sign is on its NumLock level
        if (s.isEmpty()) continue;
        // Letters: print the shifted form, which the layout defines (i → İ on TR, not I).
        if (s.at(0).isLetter()) {
            const QString up = legend(code, 1);
            s = (!up.isEmpty() && up.at(0).isLetter()) ? up : s.toUpper();
        }
        out.insert(code, s);
    }
    return out;
}
#else
QHash<int, QString> tableOf(const Layout &) { return {}; }
#endif

#ifdef CENTURION_HAVE_WAYLAND
// The compositor sends every client the keymap it uses, whatever configured it (KDE, GNOME, sway,
// localed…). A connection of its own asks for it, so it does not matter how Qt was started.
struct Seat {
    wl_seat *seat = nullptr;
    wl_keyboard *keyboard = nullptr;
    QByteArray keymap;
};

void onKeymap(void *data, wl_keyboard *, uint32_t format, int fd, uint32_t size) {
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 1 && size < (4u << 20))
        if (void *text = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0); text != MAP_FAILED) {
            static_cast<Seat *>(data)->keymap = QByteArray(static_cast<const char *>(text), qstrnlen(static_cast<const char *>(text), size));
            munmap(text, size);
        }
    close(fd);
}
const wl_keyboard_listener keyboardListener{
    onKeymap, [](void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {}, [](void *, wl_keyboard *, uint32_t, wl_surface *) {},
    [](void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t) {},
    [](void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}, nullptr};  // bound at version 1: no more events

const wl_seat_listener seatListener{
    [](void *data, wl_seat *seat, uint32_t capabilities) {
        auto *s = static_cast<Seat *>(data);
        if (s->keyboard || !(capabilities & WL_SEAT_CAPABILITY_KEYBOARD)) return;
        s->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(s->keyboard, &keyboardListener, s);
    }, nullptr};

const wl_registry_listener registryListener{
    [](void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
        auto *s = static_cast<Seat *>(data);
        if (s->seat || qstrcmp(interface, wl_seat_interface.name)) return;
        s->seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
        wl_seat_add_listener(s->seat, &seatListener, s);
    }, [](void *, wl_registry *, uint32_t) {}};

/// Runs off the GUI thread; gives up after a second.
QByteArray waylandKeymap() {
    wl_display *display = wl_display_connect(nullptr);
    if (!display) return {};
    Seat s;
    wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registryListener, &s);
    const QDeadlineTimer deadline(1000);
    while (s.keymap.isEmpty() && !deadline.hasExpired()) {
        while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
        if (!s.keymap.isEmpty() || wl_display_flush(display) < 0) { wl_display_cancel_read(display); break; }
        pollfd p{wl_display_get_fd(display), POLLIN, 0};
        if (poll(&p, 1, int(deadline.remainingTime())) <= 0) { wl_display_cancel_read(display); break; }
        if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) break;
    }
    if (s.keyboard) wl_keyboard_destroy(s.keyboard);
    if (s.seat) wl_seat_destroy(s.seat);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return s.keymap;
}
#endif

/// Every layout of a compositor's keymap, in its order.
[[maybe_unused]] QList<Layout> layoutsIn(const QByteArray &keymap) {
    QList<Layout> out;
#ifdef CENTURION_HAVE_XKB
    if (keymap.isEmpty()) return out;
    const Xkb xkb({{}, {}, {}, keymap});
    for (xkb_layout_index_t i = 0; xkb.map && i < xkb_keymap_num_layouts(xkb.map); ++i)
        out.append({QString::fromUtf8(xkb_keymap_layout_get_name(xkb.map, i)), {}, QStringLiteral("Wayland"), keymap, int(i)});
#else
    Q_UNUSED(keymap)
#endif
    return out;
}

struct State {
    QList<Layout> live, x11, stored;  // the session's keymap, setxkbmap's answer, settings and files
    Form form = Form::Unknown;
    Layout active{QStringLiteral("us"), {}, {}};
    QHash<int, QString> table;
    bool started = false;
};
State &state() {
    static State s;
    return s;
}

void recompute() {
    State &s = state();
    const Layout before = s.active;
    if (qEnvironmentVariableIsSet("CENTURION_XKB_LAYOUT"))
        s.active = listOf(qEnvironmentVariable("CENTURION_XKB_LAYOUT"), qEnvironmentVariable("CENTURION_XKB_VARIANT"), QStringLiteral("CENTURION_XKB_LAYOUT")).value(0);
    else if (const Layout own = parseId(preferredLayout()); !own.layout.isEmpty())
        s.active = own;
    else
        s.active = choose(s.live + (s.live.isEmpty() ? s.x11 : QList<Layout>()) + s.stored, s.form);
    if (s.active == before && !s.table.isEmpty()) return;
    s.table = tableOf(s.active);
    Q_EMIT notifier().detected();
}

// setxkbmap -query without blocking the GUI thread (it can take a second on a busy X server).
void queryX11Layout() {
    auto *p = new QProcess(&notifier());
    consolelog::watch(p);
    QObject::connect(p, &QProcess::finished, p, [p](int code, QProcess::ExitStatus st) {
        if (st == QProcess::NormalExit && code == 0) {
            QString layout, variant;
            for (const QString &line : QString::fromLocal8Bit(p->readAllStandardOutput()).split('\n')) {
                const QString v = line.section(':', 1).trimmed();
                if (line.startsWith(QLatin1String("layout:"))) layout = v;
                else if (line.startsWith(QLatin1String("variant:"))) variant = v;
            }
            state().x11 = listOf(layout, variant, QStringLiteral("X11"));
            recompute();
        }
        p->deleteLater();
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [p](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) p->deleteLater();
    });
    QTimer::singleShot(1000, p, [p] { if (p->state() != QProcess::NotRunning) p->kill(); });
    p->start(QStringLiteral("setxkbmap"), {QStringLiteral("-query")});
}

const State &current() {
    if (!state().started) redetect();
    return state();
}

} // namespace

QString Layout::id() const { return variant.isEmpty() ? layout : QStringLiteral("%1(%2)").arg(layout, variant); }

QList<Layout> storedLayouts(const QString &root, const QString &home) {
    QList<Layout> out;
    // The keyboard itself: some say which country they were made for.
    const QDir hid(root + QStringLiteral("/sys/bus/hid/devices"));
    for (const QString &device : hid.entryList({QStringLiteral("*:048D:*")}, QDir::Dirs)) {
        bool ok = false;
        const int code = readText(hid.filePath(device) + QStringLiteral("/country")).trimmed().toInt(&ok, 16);
        if (Layout l = countryLayout(ok ? code : 0); !l.layout.isEmpty()) l.source = QStringLiteral("USB HID"), out << l;
    }
    {   // KDE Plasma (X11 and Wayland)
        QSettings kx(home + QStringLiteral("/.config/kxkbrc"), QSettings::IniFormat);
        kx.beginGroup(QStringLiteral("Layout"));
        // A plain comma makes QSettings read a list.
        const auto text = [&](const char *key) { return kx.value(QLatin1String(key)).toStringList().join(','); };
        if (kx.value(QStringLiteral("Use"), true).toBool())
            out << listOf(text("LayoutList"), text("VariantList"), QStringLiteral("kxkbrc"));
    }
    // systemd-localed, xorg.conf.d, Debian, OpenRC and the console.
    const QDir xorg(root + QStringLiteral("/etc/X11/xorg.conf.d"));
    for (const QString &file : xorg.entryList({QStringLiteral("*.conf")}, QDir::Files, QDir::Name)) {
        const QString text = readText(xorg.filePath(file));
        const auto option = [&](const QString &name) {
            const QRegularExpression line(QStringLiteral("^\\s*Option\\s+\"%1\"\\s+\"([^\"]*)\"").arg(name),
                                          QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
            return line.match(text).captured(1);
        };
        out << listOf(option(QStringLiteral("XkbLayout")), option(QStringLiteral("XkbVariant")), file);
    }
    for (const auto &[file, key] : {std::pair("vconsole.conf", "KEYMAP"), std::pair("default/keyboard", ""), std::pair("conf.d/keymaps", "keymap")}) {
        const QString text = readText(root + QStringLiteral("/etc/") + QLatin1String(file)), name = QStringLiteral("/etc/") + QLatin1String(file);
        out << listOf(shellValue(text, QStringLiteral("XKBLAYOUT")), shellValue(text, QStringLiteral("XKBVARIANT")), name);
        if (Layout l = *key ? consoleLayout(shellValue(text, QLatin1String(key))) : Layout{}; !l.layout.isEmpty()) l.source = name, out << l;
    }
    return out;
}

Layout choose(const QList<Layout> &candidates, Form form) {
    const Layout us{QStringLiteral("us"), {}, {}};
    static const auto english = tableOf(us);
    std::optional<Layout> first;
    for (const Layout &l : candidates) {
        const bool hint = l.source == QLatin1String("region");
        if (hint && form != Form::Iso) continue;
        const auto table = tableOf(l);
        if (table.isEmpty()) continue;  // no such layout
        if (!first) first = l;
        // A board with the extra key beside the left Shift is not a US one: where the session types US on
        // it, the next layout that differs is what its keys show.
        bool same = true;
        for (auto it = table.cbegin(); same && it != table.cend(); ++it)
            same = it.key() == 86 || it.key() == KpDot || it.value() == english.value(it.key());
        if (form != Form::Iso || !same) return l;
    }
    return first.value_or(us);
}

const QList<std::pair<QString, QString>> &layoutChoices() {
    // Each in its own language, as language lists show them.
    static const QList<std::pair<QString, QString>> list{
        {"tr", "Türkçe Q"}, {"tr(f)", "Türkçe F"}, {"us", "English (US)"}, {"gb", "English (UK)"}, {"us(intl)", "English (US, intl.)"},
        {"be", "België / Belgique"}, {"cz", "Čeština"}, {"dk", "Dansk"}, {"de", "Deutsch"}, {"es", "Español"}, {"latam", "Español (Latinoamérica)"},
        {"fr", "Français"}, {"gr", "Ελληνικά"}, {"it", "Italiano"}, {"hu", "Magyar"}, {"no", "Norsk"}, {"pl", "Polski"}, {"pt", "Português"},
        {"br", "Português (Brasil)"}, {"ru", "Русский"}, {"ch", "Schweiz"}, {"ch(fr)", "Suisse"}, {"sk", "Slovenčina"}, {"fi", "Suomi"},
        {"se", "Svenska"}, {"ua", "Українська"}};
    return list;
}

QString preferredLayout() { return guiSettings().value(QLatin1String(LegendsKey)).toString(); }

void setPreferredLayout(const QString &id) {
    if (id == preferredLayout()) return;
    auto settings = guiSettings();
    if (id.isEmpty()) settings.remove(QLatin1String(LegendsKey));
    else settings.setValue(QLatin1String(LegendsKey), id);
    settings.sync();
    recompute();
}

void setBoard(Form form) {
    if (form == Form::Unknown || form == state().form) return;
    state().form = form;
    if (state().started) recompute();
}

void redetect() {
    State &s = state();
    s.started = true;
    s.stored = storedLayouts({}, QDir::homePath());
    if (qEnvironmentVariableIsSet("XKB_DEFAULT_LAYOUT"))
        s.stored << listOf(qEnvironmentVariable("XKB_DEFAULT_LAYOUT"), qEnvironmentVariable("XKB_DEFAULT_VARIANT"), QStringLiteral("XKB_DEFAULT_LAYOUT"));
    s.stored << regionLayouts();
    recompute();
    if (qEnvironmentVariableIsSet("CENTURION_XKB_LAYOUT")) return;
#ifdef CENTURION_HAVE_WAYLAND
    if (qEnvironmentVariableIsSet("WAYLAND_DISPLAY"))
        QThreadPool::globalInstance()->start([] {
            const QByteArray keymap = waylandKeymap();
            QMetaObject::invokeMethod(&notifier(), [keymap] {
                state().live = layoutsIn(keymap);
                recompute();
            }, Qt::QueuedConnection);
        });
#endif
    if (qEnvironmentVariableIsSet("DISPLAY")) queryX11Layout();  // X11 / XWayland; answers later
}

Notifier &notifier() {
    static auto *n = new Notifier(QCoreApplication::instance());
    return *n;
}

const Layout &activeLayout() { return current().active; }

QString activeLayoutName() {
    const Layout &l = activeLayout();
    return l.source.isEmpty() ? l.id() : QStringLiteral("%1, %2").arg(l.id(), l.source);
}

QHash<int, QString> legends(const QList<Key> &keys) {
    const auto &table = current().table;
    QHash<int, QString> out;
    for (const Key &k : keys) {
        if (k.bar) continue;
        const QString text = k.evdev ? table.value(k.evdev, k.label) : k.label;
        if (!text.isEmpty() && !out.contains(k.code)) out.insert(k.code, text);
    }
    return out;
}

} // namespace kblayout
