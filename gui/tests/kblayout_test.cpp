// The keyboard drawing's geometry, and how the user's layout is found.
#include "../src/kblayout.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#ifdef CENTURION_HAVE_WAYLAND
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-server.h>
#include <xkbcommon/xkbcommon.h>
#endif

// Links lighting.cpp for its key map; no helper is ever called.
namespace privileged {
QString helperPath(const QString &) { return {}; }
QString pkexecPath() { return {}; }
QString Result::message() const { return error; }
void runUntilExit(const QString &, const QJsonObject &, QObject *, Callback, int, std::function<void()>, std::uint64_t) {}
}

using namespace kblayout;

static void check(bool ok, const char *what) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s\n", what);
    std::exit(1);
}

static void write(const QString &path, const QByteArray &text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    check(f.open(QIODevice::WriteOnly) && f.write(text) == text.size(), "fixture file");
}

static QStringList ids(const QList<Layout> &layouts) {
    QStringList out;
    for (const Layout &l : layouts) out << l.id();
    return out;
}

/// What a Legion Pro 7 16AFR10H reports (crates/centurion-spectrum/src/lib.rs, pro7_gen10).
static lighting::KeyMap legion() {
    lighting::KeyMap m;
    m.rows = 9, m.cols = 22;
    m.grid = {0,0,0x3e9,0x3f3,0x3ea,0x3f4,0x3eb,0x3f5,0x3ec,0x3f6,0x3ed,0x3ee,0x3ef,0x3f7,0x3f0,0x3f8,0x3f1,0x3f9,0x3f2,0x3fa,0,0,
              0,1,2,3,4,5,6,7,8,9,0xa,0xb,0xc,0xd,0xe,0xf,0x10,0x11,0x12,0x13,0x14,0,
              0,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0,0x1d,0x1e,0x1f,0x20,0x21,0x22,0x38,0x38,0x26,0x27,0x28,0x29,0,
              0,0x40,0x42,0,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x4b,0,0x4c,0x4d,0x77,0x4f,0x50,0x51,0x68,0,
              0,0x55,0x55,0x6d,0x6e,0x58,0x59,0x5a,0x71,0,0x72,0x5b,0x5c,0x5d,0x5f,0xa8,0x77,0x79,0x7b,0x7c,0x68,0,
              0x1f5,0x6a,0x4e,0x82,0x83,0,0x6f,0x70,0x87,0x88,0x73,0x74,0x75,0,0x76,0x8d,0x8d,0x8e,0x90,0x92,0xa7,0x1fe,
              0x1f5,0x7f,0x80,0x96,0x97,0x98,0x98,0x98,0x98,0x98,0x98,0x9a,0x9b,0,0,0x9d,0,0xa3,0xa3,0xa5,0xa7,0x1fe,
              0x1f6,0,0,0,0,0,0,0,0,0,0,0,0,0,0x9c,0x9f,0,0xa1,0,0,0,0x1fd,
              0x1f6,0x1f7,0x1f7,0x1f7,0x1f7,0x1f8,0x1f8,0x1f8,0x1f9,0x1f9,0x1f9,0x1fa,0x1fa,0x1fa,0x1fb,0x1fb,0x1fb,0x1fc,0x1fc,0x1fc,0x1fc,0x1fd};
    m.extra = QVector<int>(22);
    m.extra[0] = 0x5dd;
    return m;
}

static bool near(double a, double b) { return std::abs(a - b) < 1e-6; }

static void geometryTests() {
    const auto keys = forMap(legion());
    check(formOf(legion()) == Form::Iso, "the Legion board is ISO");
    QSet<int> codes;
    QRectF board, rear, front;
    int rearLights = 0, frontLights = 0, leftLights = 0, rightLights = 0;
    QRectF left, right;
    for (const Key &k : keys) {
        codes.insert(k.code);
        if (!k.bar) board |= k.rect;
        else if (k.code >= 0x3e9) rear |= k.rect, ++rearLights;
        else if (k.rect.width() > k.rect.height()) front |= k.rect, ++frontLights;
        else if (k.rect.x() < 0) left |= k.rect, ++leftLights;
        else right |= k.rect, ++rightLights;
        for (const Key &o : keys)
            if (&o != &k && o.code != k.code) check(!o.rect.adjusted(1e-6, 1e-6, -1e-6, -1e-6).intersects(k.rect), "no two keys overlap");
    }
    check(codes.size() == 130, "every code is placed");
    check(near(board.left(), 0) && near(board.right(), WIDTH) && near(board.top(), 0) && near(board.bottom(), HEIGHT), "the keys fill the board");
    check(rearLights == 18 && frontLights == 6 && leftLights == 2 && rightLights == 2, "18 rear, 6 front and 2 lights on either side");
    for (const QRectF &strip : {rear, front})
        check(near(strip.left(), WIDTH - strip.right()) && strip.width() > WIDTH - 0.11, "the strips are centred and as wide as the keys");
    check(near(left.left(), WIDTH - right.right()) && near(left.top(), right.top()) && near(left.height(), right.height()), "the sides mirror each other");
    check(near(rear.top(), HEIGHT - front.bottom()), "front and rear lie equally far from the keys");
    // Every full row of the main block starts and ends on the same lines, and the numpad has four equal columns.
    const auto rect = [&](int usage) {
        QRectF r;
        for (const Key &k : keys) if (k.usage == usage) r |= k.rect;
        return r;
    };
    for (int first : {0x29, 0x35, 0x2b, 0x39, 0xe1, 0xe0}) check(near(rect(first).left(), 0), "rows start on one line");
    for (int last : {0x4c, 0x2a, 0x28, 0xe5, 0x4f}) check(near(rect(last).right(), 14.4), "rows end on one line");
    for (const auto &column : {QList<int>{0x4a, 0x53, 0x5f, 0x5c, 0x59}, QList<int>{0x4d, 0x54, 0x60, 0x5d, 0x5a},
                               QList<int>{0x4b, 0x55, 0x61, 0x5e, 0x5b, 0x63}, QList<int>{0x4e, 0x56, 0x57, 0x58}})
        for (int usage : column) check(near(rect(usage).left(), rect(column.first()).left()) && near(rect(usage).width(), rect(column.first()).width()), "numpad columns");
    check(near(rect(0x52).center().x(), rect(0x51).center().x()) && near(rect(0x50).width(), rect(0x4f).width()), "the arrows are a symmetric T");
    // The same keys by usage.
    QSet<int> usages;
    for (const Key &k : keys) if (!k.bar) usages.insert(k.usage);
    check(usages.size() == 102 && forUsages(usages).size() == 103, "the lamp array's usages give the same board");
    usages.remove(0x53);
    check(forUsages(usages).isEmpty(), "another set of keys is another board");
}

static void storedTests() {
    QTemporaryDir dir;
    const QString root = dir.filePath("root"), home = dir.filePath("home");
    check(storedLayouts(root, home).isEmpty(), "nothing stored, nothing found");
    write(home + "/.config/kxkbrc", "[Layout]\nLayoutList=us,tr\nUse=true\nVariantList=,f\n");
    write(root + "/etc/X11/xorg.conf.d/30-keyboard.conf", "Section \"InputClass\"\n\tOption \"XkbLayout\" \"de\"\n\tOption \"XkbVariant\" \"nodeadkeys\"\nEndSection\n");
    write(root + "/etc/vconsole.conf", "KEYMAP=\"uk\"\n");
    write(root + "/etc/default/keyboard", "XKBMODEL=\"pc105\"\nXKBLAYOUT=\"fr\"\nXKBVARIANT=\"\"\n");
    write(root + "/etc/conf.d/keymaps", "# Use keymap to specify the default console keymap.\nkeymap=\"trq\"\nwindowkeys=\"YES\"\n");
    check(ids(storedLayouts(root, home)) == QStringList{"us", "tr(f)", "de(nodeadkeys)", "gb", "fr", "tr"}, "every place is read, in order");
    write(home + "/.config/kxkbrc", "[Layout]\nLayoutList=us\nUse=false\n");
    check(ids(storedLayouts(root, home)).first() == "de(nodeadkeys)", "KDE's list counts only while it is used");
    write(root + "/sys/bus/hid/devices/0003:048D:C193.0004/country", "1f\n");
    write(root + "/sys/bus/hid/devices/0003:046D:C54D.0007/country", "09\n");
    check(ids(storedLayouts(root, home)).first() == "tr" && ids(storedLayouts(root, home)).count("de") == 0, "the laptop keyboard's own country, not that of a mouse");
    write(root + "/sys/bus/hid/devices/0003:048D:C193.0004/country", "21\n");
    check(ids(storedLayouts(root, home)).first() == "de(nodeadkeys)", "US in the keyboard says nothing");
    for (const auto &[name, id] : {std::pair("trf", "tr(f)"), std::pair("tr_q-latin5", "tr"), std::pair("tr_f-latin5", "tr(f)"), std::pair("de-latin1-nodeadkeys", "de")}) {
        write(root + "/etc/conf.d/keymaps", QByteArray("keymap=") + name + "\n");
        check(ids(storedLayouts(root, home)).last() == QLatin1String(id), name);
    }
}

static void chooseTests() {
    const Layout us{"us", {}}, tr{"tr", {}}, de{"de", {}}, none{"no-such-layout", {}}, region{"tr", {}, "region"};
    check(choose({}, Form::Iso) == us, "US without any evidence");
    check(choose({us, tr}, Form::Ansi) == us && choose({us, tr}, Form::Unknown) == us, "the first layout on an ANSI board");
    check(choose({us, tr, de}, Form::Iso) == tr, "an ISO board is not a US one: the next layout is printed on it");
    check(choose({de, tr}, Form::Iso) == de, "a layout that differs is taken as it is");
    check(choose({none, tr}, Form::Ansi) == tr, "an unknown name is passed over");
    check(choose({us, region}, Form::Iso) == region, "the region decides an ISO board that types US");
    check(choose({us, region}, Form::Ansi) == us && choose({region}, Form::Ansi) == us, "but never another board");
    check(choose({us}, Form::Iso) == us, "US on an ISO board if nothing else is known");
    for (const auto &[id, title] : layoutChoices()) {
        const auto parts = id.split('(');
        const Layout l{parts[0], parts.value(1).chopped(parts.size() > 1 ? 1 : 0)};
        check(l.id() == id && !title.isEmpty() && choose({l}, Form::Ansi) == l, "every offered layout exists");
    }
}

static QHash<int, QString> shown() { return legends(forMap(legion())); }
static void expectTurkish(const char *where) {
    const auto keys = shown();
    const std::pair<int, const char *> printed[] = {{0x16, "\""}, {0x21, "*"}, {0x22, "-"}, {0x49, "I"}, {0x4c, "Ğ"}, {0x4d, "Ü"}, {0x5d, "Ş"}, {0x5f, "İ"},
                                                    {0xa8, ","}, {0x4e, "<"}, {0x74, "Ö"}, {0x75, "Ç"}, {0x76, "."}, {0xa5, ","}, {0x80, "Fn"}};
    for (const auto &[code, legend] : printed)
        if (keys.value(code) != QString::fromUtf8(legend)) {
            std::fprintf(stderr, "FAILED: %s: key 0x%x shows %s, not %s (%s)\n", where, code, qPrintable(keys.value(code)), legend, qPrintable(activeLayoutName()));
            std::exit(1);
        }
}
static bool waitFor(const std::function<bool()> &done) {
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return done();
}

#ifdef CENTURION_HAVE_WAYLAND
// A compositor that has nothing but a keyboard with the given keymap.
struct Compositor {
    wl_display *display = wl_display_create();
    QByteArray keymap;
    std::atomic<bool> stop = false;
    std::thread thread;

    explicit Compositor(const char *layouts) {
        xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        const xkb_rule_names names{nullptr, nullptr, layouts, nullptr, nullptr};
        xkb_keymap *map = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        char *text = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
        keymap = QByteArray(text) + '\0';
        std::free(text);
        xkb_keymap_unref(map);
        xkb_context_unref(context);
        const char *name = wl_display_add_socket_auto(display);
        check(name, "a socket for the stand-in compositor");
        qputenv("WAYLAND_DISPLAY", name);
        wl_global_create(display, &wl_seat_interface, 1, this, [](wl_client *client, void *data, uint32_t version, uint32_t id) {
            static const struct wl_keyboard_interface keyboard{[](wl_client *, wl_resource *r) { wl_resource_destroy(r); }};
            static const struct wl_seat_interface seat{
                [](wl_client *, wl_resource *, uint32_t) {},
                [](wl_client *client, wl_resource *r, uint32_t id) {
                    const auto &text = static_cast<Compositor *>(wl_resource_get_user_data(r))->keymap;
                    wl_resource *k = wl_resource_create(client, &wl_keyboard_interface, 1, id);
                    wl_resource_set_implementation(k, &keyboard, nullptr, nullptr);
                    const int fd = memfd_create("keymap", MFD_CLOEXEC);
                    if (::write(fd, text.constData(), size_t(text.size())) == text.size())
                        wl_keyboard_send_keymap(k, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, uint32_t(text.size()));
                    close(fd);
                },
                [](wl_client *, wl_resource *, uint32_t) {}, [](wl_client *, wl_resource *r) { wl_resource_destroy(r); }};
            wl_resource *r = wl_resource_create(client, &wl_seat_interface, int(version), id);
            wl_resource_set_implementation(r, &seat, data, nullptr);
            wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_KEYBOARD);
        });
        thread = std::thread([this] {
            while (!stop) {
                wl_event_loop_dispatch(wl_display_get_event_loop(display), 20);
                wl_display_flush_clients(display);
            }
        });
    }
    ~Compositor() {
        stop = true;
        thread.join();
        wl_display_destroy_clients(display);
        wl_display_destroy(display);
        qunsetenv("WAYLAND_DISPLAY");
    }
};

static void waylandTests() {
    check(activeLayout().id() == "us", "US before the compositor is asked");
    {
        Compositor turkish("tr");
        redetect();
        check(waitFor([] { return activeLayout().source == "Wayland"; }), "the compositor's keymap is read");
        expectTurkish("compositor with tr");
    }
    {
        Compositor both("us,tr");
        redetect();
        check(waitFor([] { return activeLayout().group == 1; }), "us and tr on an ISO board: tr");
        expectTurkish("compositor with us,tr");
    }
    qputenv("WAYLAND_DISPLAY", "no-such-socket");
    redetect();
    check(waitFor([] { return activeLayout().source.isEmpty(); }), "a compositor that is gone leaves the fallback");
    qunsetenv("WAYLAND_DISPLAY");
}
#endif

int main(int argc, char **argv) {
    QTemporaryDir dir;  // no settings, no runtime directory and no locale of the machine that runs the test
    for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_RUNTIME_DIR"}) qputenv(name, dir.path().toUtf8());
    for (const char *name : {"DISPLAY", "WAYLAND_DISPLAY", "XKB_DEFAULT_LAYOUT", "CENTURION_XKB_LAYOUT", "LC_ALL", "LC_CTYPE", "LANG", "LC_TIME",
                             "LC_MONETARY", "LC_MEASUREMENT", "LC_PAPER"}) qunsetenv(name);
    qputenv("TZ", "UTC");
    QCoreApplication app(argc, argv);
    geometryTests();
    storedTests();
    chooseTests();
    setBoard(Form::Iso);
#ifdef CENTURION_HAVE_WAYLAND
    if (storedLayouts({}, dir.path()).isEmpty()) waylandTests();  // files of this machine would answer too
#endif
    int changes = 0;
    QObject::connect(&notifier(), &Notifier::detected, &app, [&] { ++changes; });
    setPreferredLayout("tr");
    expectTurkish("chosen by the user");
    check(changes == 1 && preferredLayout() == "tr" && activeLayoutName() == "tr", "the choice is kept and announced");
    setPreferredLayout("tr(f)");
    check(shown().value(0x42) == "F" && shown().value(0x43) == "G", "Turkish F");
    setPreferredLayout({});
    check(preferredLayout().isEmpty(), "back to automatic");
    qputenv("CENTURION_XKB_LAYOUT", "tr");
    redetect();
    expectTurkish("override");
    std::puts("kblayout: ok");
}
