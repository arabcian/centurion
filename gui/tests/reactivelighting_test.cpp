#include "../src/reactivelighting.h"
#include "../src/lighting.h"
#include "../src/lightingfit.h"
#include "../src/keygroups.h"
#include "../src/lampcanvas.h"
#include "../src/lightingaccess.h"
#include "../src/lightingeffects.h"
#include "../src/screeneffects.h"
#include "../src/lightingpreview.h"
#include "../src/lightingtab.h"
#include "../src/keyboardview.h"
#include "../src/operationevents.h"
#include "../src/privileged.h"
#include "../src/soundoutput.h"
#include "../src/syncdialog.h"
#include "../src/theme.h"
#include "../src/unlock.h"
#include "../src/zone4tab.h"
#include "lamplayout319.h"

#include <QGroupBox>
#include <QInputDialog>
#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QColorDialog>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSlider>
#include <QSplitter>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QWidget>
#include <cmath>
#include <cstdlib>
#include <iostream>

static QString testDirectory;

namespace privileged {
void dropKeptPassword() {}
QString helperPath(const QString &name) { return testDirectory + '/' + name; }
QString pkexecPath() { return helperPath(QStringLiteral("pkexec")); }
QString Result::message() const { return error; }
bool coSearchActive() { return false; }
void run(const QString &, const QJsonObject &, QObject *, Callback, int) { std::abort(); }
void runUntilExit(const QString &helper, const QJsonObject &payload, QObject *context, Callback callback,
                  int, std::function<void()>, std::uint64_t) {
    auto *process = new QProcess(context);
    QObject::connect(process, &QProcess::finished, context, [process, callback](int code) {
        const auto reply = QJsonDocument::fromJson(process->readAllStandardOutput()).object();
        process->deleteLater();
        callback({code == 0, reply, {}});
    });
    process->start(pkexecPath(), {QStringLiteral("--disable-internal-agent"), helper});
    process->write(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    process->closeWriteChannel();
}
}

// Resource Reactive's readings: none here.
namespace sysinfo {
QList<TemperatureSensor> temperatureSensors() { return {}; }
BatteryState batteryState() { return {}; }
}

// Where the power comes from, for "Save power on battery".
static bool pluggedIn = true;
namespace scenes {
std::optional<bool> onAc(bool, bool *) { return pluggedIn; }
}

static void check(bool ok, const char *message) {
    if (ok) return;
    std::cerr << message << '\n';
    std::exit(1);
}

static void script(const QString &name, const QByteArray &body) {
    QFile file(testDirectory + '/' + name);
    check(file.open(QIODevice::WriteOnly) && file.write(body) == body.size(), "write process fixture");
    check(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner), "make fixture executable");
}

static bool waitFor(const auto &predicate, qint64 limit = 5000) {
    QElapsedTimer timeout;
    timeout.start();
    while (!predicate() && timeout.elapsed() < limit) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return predicate();
}

// Exercise both the studio lists and the classic tiles, including refused requests.
struct Effects {
    QWidget *page;
    QList<QListWidget *> lists() const { return page->findChildren<QListWidget *>(QStringLiteral("effectList")); }
    int count() const {
        int total = tiles().size();
        for (auto *list : lists()) total += list->count();
        return total;
    }
    QList<QToolButton *> tiles() const { return page->findChildren<QToolButton *>(QStringLiteral("effectTile")); }
    QToolButton *tile(const QString &name) const {
        for (auto *t : tiles())
            if (t->accessibleName() == name) return t;
        return nullptr;
    }
    void choose(const QString &name) const {
        if (name == QLatin1String("Off")) {
            Q_EMIT page->findChild<QPushButton *>(QStringLiteral("liveOff"))->clicked();
            return;
        }
        for (auto *list : lists()) {
            const auto matches = list->findItems(name, Qt::MatchExactly);
            if (!matches.isEmpty()) {
                Q_EMIT list->itemClicked(matches.first());
                return;
            }
        }
        auto *t = tile(name);
        check(t, "the effect has a tile");
        Q_EMIT t->clicked();
    }
    QString current() const {
        for (auto *list : lists())
            for (int i = 0; i < list->count(); ++i)
                if (list->selectionModel()->isSelected(list->model()->index(i, 0))) return list->item(i)->text();
        for (auto *t : tiles())
            if (t->isChecked()) return t->accessibleName();
        return QStringLiteral("Off");
    }
    bool enabled() const {
        if (auto *t = tile(QStringLiteral("Audio reactive"))) return t->isEnabled();
        for (auto *list : lists())
            for (auto *item : list->findItems(QStringLiteral("Audio reactive"), Qt::MatchExactly))
                return list->isEnabled() && item->flags().testFlag(Qt::ItemIsEnabled);
        return false;
    }
};

// Fitting a profile into 960 bytes: pure list edits, no helper involved.
static void fitTests() {
    using lighting::Effect;
    const auto solid = [](QColor c, QList<int> keys) { return Effect{lighting::Static, 0, 0, 0, lighting::ColorList, {c}, keys}; };
    const Effect wave{lighting::RainbowWave, 2, 4, 0, lighting::NoColors, {}, {5, 6}};
    // Same colour split in two around an effect on other keys: one group, nothing visible changes.
    QList<Effect> fx{solid(Qt::red, {1, 2}), wave, solid(Qt::red, {3})};
    const int before = lighting::encodedLen(fx);
    check(lightingfit::mergeSameColour(fx) == 19 && fx.size() == 2 && lighting::encodedLen(fx) == before - 19,
          "same-colour groups merge and save one effect header");
    check(fx[0].keys == QList<int>({1, 2, 3}) && fx[1] == wave, "the merged group keeps the larger group's place");
    // The effect between lights keys 1 and 3: moving either group past it would change what a key shows.
    QList<Effect> covered{solid(Qt::red, {1, 2}), Effect{lighting::RainbowWave, 2, 4, 0, lighting::NoColors, {}, {1, 3}}, solid(Qt::red, {3})};
    check(lightingfit::mergeSameColour(covered) == 0 && covered.size() == 3, "an effect in between blocks the merge");
    covered[1].keys = {lighting::ALL_KEYS};
    check(lightingfit::mergeSameColour(covered) == 0, "an all-lights effect in between blocks the merge");
    // Over budget: the two closest colours go first, and the keys that change are listed.
    QList<Effect> draft{solid(QColor(250, 0, 0), {1, 2, 3}), solid(QColor(255, 0, 0), {4}), solid(QColor(0, 0, 255), {5, 6})};
    const auto p = lightingfit::plan(draft, lighting::encodedLen(draft) - 1);
    check(p.fits && p.steps.size() == 1 && p.steps[0].from == QColor(255, 0, 0) && p.steps[0].into == QColor(250, 0, 0)
              && p.steps[0].keys == 1 && p.bytesSaved == 19 && p.changedKeys == QList<int>({4}),
          "the nearest colours merge, the smaller group taking the larger one's colour");
    const auto same = lightingfit::plan(QList<Effect>{solid(Qt::red, {1}), solid(Qt::red, {2})}, 20);
    check(!same.fits && same.changedKeys.isEmpty() && same.bytesSaved == 19, "an unreachable limit is reported, not forced");
    check(lightingfit::plan(QList<Effect>{wave}, 10).bytesSaved == 0, "animated effects are never merged");
    // One byte counts an effect's keys: two groups that would hold more than 255 keys together stay apart.
    QList<int> many, more;
    for (int k = 1; k <= 200; ++k) many << k;
    for (int k = 201; k <= 300; ++k) more << k;
    QList<Effect> large{solid(Qt::red, many), solid(Qt::red, more)};
    check(lightingfit::mergeSameColour(large) == 0 && large.size() == 2, "a merge past 255 keys is not made");
    // Keys under a later all-lights effect do not show their static colour, so they are not listed as changed.
    QList<Effect> hidden{solid(QColor(250, 0, 0), {1, 2, 3}), solid(QColor(255, 0, 0), {4}),
                         Effect{lighting::RainbowWave, 2, 4, 0, lighting::NoColors, {}, {lighting::ALL_KEYS}}};
    const auto h = lightingfit::plan(hidden, lighting::encodedLen(hidden) - 1);
    check(h.fits && h.changedKeys.isEmpty(), "keys covered by an all-lights effect are not reported as changed");
}

// The ids are saved in gui.ini and in scene files, in the order of the enum here.
static void effectTableTests() {
    const QStringList ids = QStringLiteral(
        "off audio screen bass-bloom screen-edge spiral-rainbow sound-loom stereo-wings motion-embers "
        "stained-glass cross-echo vinyl-groove pendulum chord-garden rhythm-weave panoramic-compass scene-curtain "
        "ink-contour shadow-theatre depth-of-field rain-glass color-river motion-comet paint-splash rising-bubbles "
        "flip-mosaic radar-sweep mirror-prism heat-camera water-tank flash-bolt fireflies color-vortex "
        "screen-pulse screen-bars screen-shockwave falling-blocks koi-pond resource-reactive beat-wipe sound-wave "
        "disco-floor thunderstorm volcano northern-lights lava-lamp kaleidoscope laser-show fireworks heartbeat "
        "drum-kit ocean zigzag snake light-tunnel dna-helix glitch").split(' ');
    check(lighting::liveEffects().size() == size_t(ids.size()), "every effect has one row");
    for (int i = 0; i < ids.size(); ++i) {
        const auto mode = lighting::LiveMode(i);
        check(lighting::liveEffect(mode).id == ids.at(i), "an effect keeps its saved id");
        check(lighting::liveEffect(ids.at(i))->mode == mode, "an id finds its effect");
        const bool shown = mode != lighting::LiveMode::Off && mode != lighting::LiveMode::ResourceReactive;
        check((lighting::usesAudio(mode) || lighting::screenEffect(mode)) == shown, "an effect follows the sound or the screen");
        check(lighting::liveEffect(mode).description().isEmpty() != shown, "an effect in the gallery is described");
    }
    check(!lighting::liveEffect(QStringLiteral("no-such-effect")), "an unknown id finds nothing");
}

static void keyGroupTests() {
    using namespace keygroups;
    Groups g{{"FPS", {0x1a, 0x04, 0x16, 0x07}}, {"My shortcuts", {0x3b, 0x3c}}};
    check(parse(serialize(g)) == g, "key groups survive a save and a load");
    const auto damaged = parse(R"({"ok":[1,2,2],"zero":[0],"text":["1"],"frac":[1.5],"  padded ":[3],"big":[70000],"empty":[]})");
    check(damaged == Groups{{"ok", {1, 2}}}, "damaged groups are dropped, duplicate keys folded");
    check(parse("not json").isEmpty() && parse("[1,2]").isEmpty(), "a broken setting loads as no groups");
    check(parse(R"({"huge":[1e300],"neg":[-1e300],"ok":[5]})") == Groups{{"ok", {5}}}, "out-of-range numbers are refused before any int conversion");
    check(cleanName("  F P S  ") == "F P S" && cleanName(QString(MaxName + 1, 'x')).isEmpty(), "names are trimmed and bounded");
    check(present({0x16, 0x1a, 0x999}, {0x1a, 0x16, 0x04}) == QList<int>({0x1a, 0x16}),
          "a group applies only the keys this keyboard has, in its order");
}

// The draft animation: every wave runs the way its direction says, and list colours blend.
static void previewTests() {
    using lightingpreview::frame;
    // Follows hue 0.5 over a tenth of a second, across (x) or down (y) the keyboard.
    const auto moved = [](int type, int direction, bool across) {
        const auto place = [&](double time) {
            double best = 9, at = 0;
            for (int i = 150; i <= 850; ++i) {
                const double p = i / 1000.0;
                const double off = std::abs(frame(type, 1, direction, 0, time, across ? p : 0.5, across ? 0.5 : p, 0).hue - 0.5);
                if (off < best) best = off, at = p;
            }
            return at;
        };
        return place(4.1) - place(4.0);
    };
    for (int type : {int(lighting::RainbowWave), int(lighting::ColorWave)}) {
        check(moved(type, 4, true) > 0.02 && moved(type, 3, true) < -0.02, "a horizontal wave runs the chosen way");
        check(moved(type, 2, false) > 0.02 && moved(type, 1, false) < -0.02, "a vertical wave runs the chosen way");
        check(frame(type, 1, 1, 0, 1, 0.1, 0.3, 0).hue == frame(type, 1, 1, 0, 1, 0.9, 0.3, 0).hue, "a vertical wave lights a row alike");
    }
    // What the top shows now, the right side (clockwise) or the left side shows a quarter of a turn later.
    const auto spiral = [](int rotation, double time, double x, double y) { return frame(lighting::ScrewRainbow, 1, 0, rotation, time, x, y, 0).hue; };
    check(std::abs(spiral(1, 1, 1, 0.5) - spiral(1, 0, 0.5, 0)) < 1e-9 && std::abs(spiral(2, 1, 0, 0.5) - spiral(2, 0, 0.5, 0)) < 1e-9,
          "the spiral turns the chosen way");
    // Two colours: half way through the first half of the cycle the key is half way to the second colour.
    const auto smooth = frame(lighting::Smooth, 1, 0, 0, 1, 0.5, 0.5, 2);
    check(smooth.color == 0 && smooth.next == 1 && std::abs(smooth.blend - 0.5) < 1e-9, "list colours blend into each other");
}

// The profile editor on a small keyboard: colour dialog, painting and the logo switch.
static void editorTests() {
    const auto put = [](const QByteArray &effects) {
        QFile f(testDirectory + "/effects");
        check(f.open(QIODevice::WriteOnly) && f.write(effects) == effects.size(), "write the stored profile");
    };
    LightingAccess access;
    access.grant();
    check(waitFor([&] { return access.granted(); }), "unlock the editor");
    unlock::Manager::instance().unlocked_ = true;
    const auto open = [&](LightingTab &tab) { check(waitFor([&] { return tab.ready() && !tab.busy(); }), "the profile is loaded"); };
    const auto button = [](LightingTab &tab, const char *name) {
        for (auto *b : tab.findChildren<QAbstractButton *>())
            if (b->text() == QString::fromUtf8(name)) return b;
        check(false, name);
        return static_cast<QAbstractButton *>(nullptr);
    };
    {
        // The profile is read again while the colour dialog is open and has fewer colours now.
        put(R"([{"type":6,"speed":2,"direction":0,"clockwise":0,"color_mode":2,"colors":["ff0000","00ff00","0000ff"],"keys":[66,67,68,69,70]}])");
        LightingTab tab(access);
        open(tab);
        tab.findChild<QListWidget *>()->setCurrentRow(0);
        QList<QToolButton *> chips;
        for (auto *b : tab.findChildren<QToolButton *>())
            if (b->toolTip().contains("click to change")) chips << b;
        check(chips.size() == 3, "one chip per colour");
        QTimer::singleShot(50, &tab, [&] {
            put(R"([{"type":11,"speed":0,"direction":0,"clockwise":0,"color_mode":2,"colors":["090909"],"keys":[66]}])");
            tab.refreshIfClean();
            check(waitFor([&] { return !tab.busy(); }), "the profile is read again");
            auto *dialog = qobject_cast<QColorDialog *>(QApplication::activeModalWidget());
            check(dialog, "the colour dialog is open");
            dialog->setCurrentColor(Qt::white);
            dialog->accept();
        });
        Q_EMIT chips.last()->clicked();
        check(!tab.hasUnappliedChanges(), "a colour picked for an effect that is gone changes nothing");
    }
    if (theme::experimentalEnabled()) {
        // A message lies over the keyboard's box: the keyboard neither moves nor changes its size.
        LightingTab tab(access);
        tab.resize(1400, 850);
        tab.show();
        open(tab);
        auto *keyboard = tab.findChild<KeyboardView *>();
        waitFor([] { return false; }, 100);
        const QRect before = keyboard->geometry();
        const QPoint at = keyboard->mapTo(&tab, QPoint());
        tab.activateProfile(1);
        QLabel *note = nullptr;
        check(waitFor([&] {
            for (auto *l : tab.findChildren<QLabel *>()) if (l->isVisible() && l->text() == "Profile 1 active.") note = l;
            return note && !tab.busy();
        }), "the new profile is reported");
        waitFor([] { return false; }, 100);
        check(keyboard->geometry() == before && keyboard->mapTo(&tab, QPoint()) == at, "a message does not move the keyboard");
        check(note->parentWidget() == keyboard->parentWidget() && before.contains(note->geometry()), "the message is in the keyboard's box");
    }
    {
        // Painting in the colour of an effect that covers all lights keeps them all.
        put(R"([{"type":11,"speed":0,"direction":0,"clockwise":0,"color_mode":2,"colors":["e0a458"],"keys":[101]}])");
        LightingTab tab(access);
        open(tab);
        auto *keyboard = tab.findChild<KeyboardView *>();
        auto *list = tab.findChild<QListWidget *>();
        list->setCurrentRow(0);
        keyboard->setSelection({66});
        Q_EMIT button(tab, "Paint selection")->clicked();
        Q_EMIT button(tab, "Select them")->clicked();
        check(list->count() == 1 && keyboard->selection() == QSet<int>({66, 67, 68, 69, 70}), "painting leaves the other lights in the effect");
        Q_EMIT button(tab, "Revert")->clicked();
        list->setCurrentRow(0);
        keyboard->setSelection({66});
        Q_EMIT button(tab, "Use selection")->clicked();
        Q_EMIT button(tab, "Select them")->clicked();
        check(keyboard->selection() == QSet<int>({66}), "Use selection narrows the effect to the selection");
    }
    {
        // The keyboard drawing without a mouse: arrows choose a key, Space adds it or takes it away.
        KeyboardView view;
        view.resize(400, 200);
        view.setKeyMap({2, 3, {0x42, 0x43, 0x44, 0x56, 0x57, 0x58}, {}});
        const auto type = [&](int key) {
            QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
            QApplication::sendEvent(&view, &down);
        };
        type(Qt::Key_Space);
        check(view.selection().isEmpty(), "Space selects nothing before a key is chosen");
        for (int key : {Qt::Key_Right, Qt::Key_Space, Qt::Key_Down, Qt::Key_Right, Qt::Key_Space}) type(key);
        check(view.selection() == QSet<int>({0x42, 0x57}), "arrows and Space select key by key");
        type(Qt::Key_Space);
        check(view.selection() == QSet<int>({0x42}), "Space takes a key away again");
    }
    {
        // On, then off at once: the slower first request must not win.
        LightingTab tab(access);
        open(tab);
        auto *logo = qobject_cast<QCheckBox *>(button(tab, "Lid logo"));
        logo->setChecked(true);
        logo->setChecked(false);
        check(waitFor([&] { return !tab.operationActive(); }), "the logo requests finish");
        QFile writes(testDirectory + "/logo-writes");
        check(writes.open(QIODevice::ReadOnly) && writes.readAll() == "10" && !logo->isChecked() && !tab.logo(), "the last logo choice wins");
    }
    const QByteArray red = R"([{"type":11,"speed":0,"direction":0,"clockwise":0,"color_mode":2,"colors":["ff0000"],"keys":[66,67,68,69,70]}])";
    {
        // LT-02: the switch succeeds, the read after it does not: nothing of the old profile stays under the new number.
        put(red);
        LightingTab tab(access);
        open(tab);
        tab.findChild<KeyboardView *>()->setSelection({66});
        Q_EMIT button(tab, "Paint selection")->clicked();
        check(tab.hasUnappliedChanges(), "the old profile has an edited draft");
        QFile unreadable(testDirectory + "/fail-state");
        check(unreadable.open(QIODevice::WriteOnly), "the keyboard does not answer reads");
        unreadable.close();
        tab.activateProfile(2);
        check(waitFor([&] { return !tab.ready() && !tab.busy(); }) && tab.activeProfile() == 2, "the profile is switched but not read");
        check(!tab.hasUnappliedChanges() && tab.findChild<QListWidget *>()->count() == 0, "the old profile's draft is gone");
        check(tab.findChild<QComboBox *>()->currentData().toInt() == 2, "the new profile is shown as chosen");
        check(unreadable.remove(), "the keyboard answers again");
        check(waitFor([&] { return tab.ready() && !tab.busy(); }) && tab.findChild<QListWidget *>()->count() == 1,
              "the new profile is read again by itself");
        tab.activateProfile(1);
        check(waitFor([&] { return tab.activeProfile() == 1 && tab.ready() && !tab.busy(); }), "back to the first profile");
    }
    {
        // LT-03: the lighting is locked while the colour dialog is open.
        LightingTab tab(access);
        open(tab);
        tab.findChild<QListWidget *>()->setCurrentRow(0);
        QToolButton *chip = nullptr;
        for (auto *b : tab.findChildren<QToolButton *>())
            if (b->toolTip().contains("click to change")) chip = b;
        check(chip, "the effect has a colour chip");
        QTimer::singleShot(50, &tab, [&] {
            access.release();
            auto *dialog = qobject_cast<QColorDialog *>(QApplication::activeModalWidget());
            check(dialog, "the colour dialog is open");
            dialog->setCurrentColor(Qt::white);
            dialog->accept();
        });
        Q_EMIT chip->clicked();
        check(!tab.hasUnappliedChanges(), "a colour picked after the lighting was locked changes nothing");
        access.grant();
        check(waitFor([&] { return access.granted(); }), "unlock the editor again");
    }
    {
        // LT-04: the profile is read again while the merge waits for its confirmation.
        QByteArray large = "[";
        for (int i = 0; i < 60; ++i) {
            if (i) large += ',';
            large += QStringLiteral(R"({"type":11,"speed":0,"direction":0,"clockwise":0,"color_mode":2,"colors":["%1"],"keys":[%2]})")
                         .arg(QColor(i * 4, 255 - i * 4, 90).name().mid(1)).arg(110 + i).toUtf8();
        }
        put(large + ']');
        LightingTab tab(access);
        open(tab);
        const auto answer = [&](bool replaced) {
            QTimer::singleShot(50, &tab, [&, replaced] {
                if (replaced) {
                    put(red);
                    tab.refreshIfClean();
                    check(waitFor([&] { return !tab.busy(); }), "the profile is read again");
                }
                auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                check(box, "the merge asks first");
                box->button(QMessageBox::Apply)->click();
            });
            Q_EMIT button(tab, "Fit to 960 bytes…")->clicked();
        };
        answer(true);
        check(!tab.hasUnappliedChanges() && tab.findChild<QListWidget *>()->count() == 1, "an outdated merge does not replace the new draft");
        put(large + ']');
        tab.reload();
        open(tab);
        answer(false);
        check(tab.hasUnappliedChanges(), "a merge of the draft it was made for is applied");
        put(red);
    }
    {
        // LT-05: gui.ini cannot be written (a directory stands in its place).
        LightingTab tab(access);
        open(tab);
        tab.findChild<KeyboardView *>()->setSelection({66});
        const QString ini = testDirectory + "/centurion/gui.ini", aside = ini + ".aside";
        QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")).sync();
        const bool had = QFile::exists(ini);
        check((!had || QFile::rename(ini, aside)) && QDir().mkpath(ini), "make the settings unwritable");
        QTimer::singleShot(50, &tab, [&] {
            QTimer::singleShot(50, &tab, [] {
                auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
                check(dialog, "the group asks for a name");
                dialog->setTextValue(QStringLiteral("FPS"));
                dialog->accept();
            });
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            check(menu, "the groups menu is open");
            menu->setActiveAction(menu->actions().first());
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(menu, &enter);
        });
        Q_EMIT button(tab, "Groups…")->clicked();
        bool failed = false, saved = false;
        for (auto *label : tab.findChildren<QLabel *>()) {
            failed = failed || label->text().contains("Could not save the key groups");
            saved = saved || label->text().contains("Key group \"FPS\" saved");
        }
        check(failed && !saved, "a group that could not be saved is not reported as saved");
        check(QDir().rmdir(ini) && (!had || QFile::rename(aside, ini)), "make the settings writable again");
    }
    unlock::Manager::instance().unlocked_ = false;
    check(QFile::remove(testDirectory + "/effects"), "reset the stored profile");
}

// The live keyboard drawing: the strips are drawn at their places and picked light by light, and legends follow the layout.
static void lampCanvasTests() {
    lighting::LampLayout board;
    board.aspect = 2.6;
    for (int i = 0; i < 102; ++i) board.lamps << QPointF(0.03 + 0.94 * (i % 17) / 16, 0.2 + 0.12 * (i / 17)), board.keys << 0x04 + i;
    for (int i = 0; i < 108; ++i) board.lamps << QPointF(i / 107.0, 0), board.keys << 0;
    for (int i = 0; i < 109; ++i) board.lamps << QPointF(i / 108.0, 1), board.keys << 0;
    const auto caps = lampcanvas::keys(board);
    const auto bars = lampcanvas::strips(board, caps);
    check(caps.size() == 102 && bars.size() == 217, "102 keys and the 217 lamps of the strips are drawn");
    for (const auto &bar : bars)
        for (const auto &cap : caps) check(!bar.rect.intersects(cap.rect), "the strips stay clear of the keys");

    LampCanvas canvas;
    canvas.resize(900, 420);
    canvas.setLampLayout(board);
    canvas.setInteractive(true);
    QVector<QRgb> colors(319, qRgb(0, 0, 0));
    for (int lamp = 102; lamp < 319; ++lamp) colors[lamp] = lamp < 210 ? qRgb(255, 0, 0) : qRgb(0, 255, 0);
    canvas.setColors(colors);
    const QImage image = canvas.grab().toImage();
    int rear = 0, front = 0;
    for (int y = 0; y < image.height(); ++y) {
        rear += image.pixel(image.width() / 2, y) == qRgb(255, 0, 0);
        front += image.pixel(image.width() / 2, y) == qRgb(0, 255, 0);
    }
    check(rear >= 3 && front >= 3 && rear < 30 && front < 30, "each strip shows its own colour as a thin bar");
    int picked = 0;
    QObject::connect(&canvas, &LampCanvas::keyPressed, &canvas, [&](int) { ++picked; });
    const auto click = [&](QPointF at) {
        QMouseEvent press(QEvent::MouseButtonPress, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &press);
    };
    for (int y = 0; y < image.height(); ++y)
        if (image.pixel(image.width() / 2, y) == qRgb(255, 0, 0)) click(QPointF(image.width() / 2, y));
    check(picked == 0, "lamps that are not known to be a strip cannot be picked");
    click(QPointF(image.width() / 2, image.height() / 2));
    check(picked == 1, "a key is still picked");

    // The keyboard picks keys too: arrows move, Space presses.
    int pressed = 0;
    const auto pressing = QObject::connect(&canvas, &LampCanvas::keyPressed, &canvas, [&](int id) { pressed = id; });
    const auto type = [&](QWidget &on, int key) {
        QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(&on, &down);
    };
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&canvas, &leave);
    for (int key : {Qt::Key_Right, Qt::Key_Right, Qt::Key_Down, Qt::Key_Space}) type(canvas, key);
    check(pressed == caps[18].id, "arrow keys and Space press a key");
    for (int key : {Qt::Key_Left, Qt::Key_Left, Qt::Key_Up, Qt::Key_Up, Qt::Key_Space}) type(canvas, key);
    check(pressed == caps[0].id, "the arrows stop at the edge");
    QObject::disconnect(pressing);

    // One mouse event from the first to the last key of a row: the keys between are taken too.
    QSet<int> dragged;
    QObject::connect(&canvas, &LampCanvas::keyDragged, &canvas, [&](int id) { dragged.insert(id); });
    const QPointF from(50, image.height() / 2), to(image.width() - 50, image.height() / 2);
    click(from);
    QMouseEvent move(QEvent::MouseMove, to, to, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &move);
    check(dragged.size() >= 15, "a fast drag skips no key");

    // The real keyboard: its strips lie far from the keys, and 19 lamps between them.
    const auto real = lighting::streamLayout(lamps319());
    {
        LampCanvas strips;
        strips.resize(900, 420);
        strips.setLampLayout(real);
        strips.setInteractive(true);
        QList<int> seen;  // from the rear to the front
        QObject::connect(&strips, &LampCanvas::keyPressed, &strips, [&](int id) { if (!seen.contains(id)) seen.append(id); });
        for (int y = 0; y < strips.height(); ++y) {
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(300, y), QPointF(300, y), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&strips, &press);
        }
        check(seen.size() > 5 && lampcanvas::stripOf(seen.first()) == lampcanvas::RearStrip && lampcanvas::stripOf(seen.last()) == lampcanvas::FrontStrip,
              "the lights of both strips are picked");
        seen.clear();
        for (int key : {Qt::Key_Down, Qt::Key_Up, Qt::Key_Space, Qt::Key_Right, Qt::Key_Space}) type(strips, key);
        check(seen == QList<int>{lampcanvas::lightId(lampcanvas::RearStrip, 0), lampcanvas::lightId(lampcanvas::RearStrip, 1)}, "the arrows reach the strips too");
    }
    const auto realCaps = lampcanvas::keys(real), realBars = lampcanvas::strips(real, realCaps);
    const auto count = [&](int strip) { return std::count_if(realBars.cbegin(), realBars.cend(), [&](const auto &bar) { return lampcanvas::stripOf(bar.id) == strip; }); };
    check(realCaps.size() == 102 && realBars.size() == 18 + 6 + 1 && count(lampcanvas::RearStrip) == 18 && count(lampcanvas::FrontStrip) == 6,
          "102 keys, 18 rear lights, 6 front lights and the logo");
    {
        QSet<int> lamps;
        qsizetype total = 0;
        for (const auto &bar : realBars) lamps.unite(QSet<int>(bar.lamps.cbegin(), bar.lamps.cend())), total += bar.lamps.size();
        check(total == 217 && lamps.size() == 217, "every lamp off the keys belongs to one light");
        const auto cap = [&](int usage) { return *std::find_if(realCaps.cbegin(), realCaps.cend(), [&](const auto &c) { return c.id == usage; }); };
        check(std::abs(cap(0x4c).rect.right() - cap(0x4f).rect.right()) < 1e-6 && !cap(0x28).foot.isEmpty()
                  && std::abs(cap(0x52).rect.center().x() - cap(0x51).rect.center().x()) < 1e-6, "the real keyboard is drawn with its own key positions");
    }
    QRectF keysArea, allArea;
    for (const auto &cap : realCaps) keysArea |= cap.rect;
    allArea = keysArea;
    for (const auto &bar : realBars) {
        allArea |= bar.rect;
        check(!bar.rect.intersects(keysArea), "no lamp of the real keyboard covers a key");
        check(bar.id || std::abs(bar.rect.center().x() - keysArea.center().x()) < 1e-6, "the logo is centred");
    }
    check(keysArea.height() > 0.7 * allArea.height(), "the strips hug the keys");
    check(std::abs(allArea.left() - keysArea.left()) < 1e-6 && std::abs(allArea.right() - keysArea.right()) < 1e-6, "and end where the keys end");

    board.keys.fill(0);
    const auto lamps = lampcanvas::keys(board);
    check(lamps.size() == 319 && lampcanvas::strips(board, lamps).isEmpty(), "a keyboard that reports no key usages is drawn lamp by lamp");

#ifdef CENTURION_HAVE_XKB
    const auto turkish = lampcanvas::localLegends();
    check(turkish.value(0x2f) == QStringLiteral("Ğ") && turkish.value(0x30) == QStringLiteral("Ü") && turkish.value(0x33) == QStringLiteral("Ş")
              && turkish.value(0x34) == QStringLiteral("İ") && turkish.value(0x36) == QStringLiteral("Ö") && turkish.value(0x37) == QStringLiteral("Ç"),
          "the live keyboard shows the letters of the active layout");
#endif
}

// The frame of a beat goes out on time for this keyboard and this output, and the sync dialog moves it.
static void beatTests(LightingAccess &access, QSettings &settings) {
    check(SoundOutput::defaultSink("Server Name: x\nDefault Sink: usb.one\nDefault Source: y\n") == "usb.one", "the default output is read");
    const QString sinks = "Sink #1\n\tName: hdmi\n\tDescription: Monitor\nSink #2\n\tName: usb.one\n\tDescription: Desk speakers\n";
    check(SoundOutput::titleOf("usb.one", sinks) == "Desk speakers" && SoundOutput::titleOf("other", sinks).isEmpty(), "with the name people know");
    script("pactl", R"sh(#!/bin/sh
case "$1" in
info) echo "Default Sink: $(cat "$CENTURION_TEST_LIGHTING_DIR/sink")" ;;
list) printf 'Sink #1\n\tName: desk\n\tDescription: Desk speakers\nSink #2\n\tName: ears\n\tDescription: Headphones\n' ;;
subscribe) while [ ! -e "$CENTURION_TEST_LIGHTING_DIR/sink-changed" ]; do sleep 0.05; done; echo "Event 'change' on server #0"; exec sleep 60 ;;
esac
)sh");
    script("pacat", "#!/bin/sh\nexec cat >/dev/null\n");
    const auto put = [](const QString &name, const QByteArray &text) {
        QFile file(testDirectory + '/' + name);
        check(file.open(QIODevice::WriteOnly) && file.write(text) == text.size(), "write a fixture file");
    };
    put("sink", "desk");
    put("clicks", SyncDialog::clicks());
    qputenv("CENTURION_TEST_CLICKS", "1");
    ReactiveLighting controller(access);
    QWidget page;
    const Effects effects{controller.liveEffectsPage(&page)};
    page.resize(1500, 900);
    page.show();
    auto *sync = effects.page->findChild<QPushButton *>(QStringLiteral("liveSync"));
    auto *rhythm = effects.page->findChild<QLabel *>(QStringLiteral("rhythm"));
    check(sync && rhythm && !sync->isEnabled() && rhythm->text().isEmpty(), "without a sound effect there is nothing to set");
    effects.choose("Bass bloom");
    // How early the beats go out, in seconds, how many of them were announced, and the longest time without any frame,
    // between two beats too; those of the last `span` seconds.
    const auto beats = [](double span) {
        QFile begin(testDirectory + "/clicks-begin"), lines(testDirectory + "/lines");
        check(begin.open(QIODevice::ReadOnly) && lines.open(QIODevice::ReadOnly), "read what the helper was sent");
        const double start = begin.readAll().toDouble();
        QList<QPair<double, QByteArray>> all;
        for (const auto &line : lines.readAll().split('\n'))
            if (const auto space = line.indexOf(' '); space > 0) all.append({line.left(space).toDouble() - start, line.mid(space + 1)});
        QList<double> early;
        int announced = 0;
        double shown = all.last().first - span, still = 0;
        for (qsizetype i = 0; i < all.size(); ++i) {
            const auto &[at, line] = all[i];
            check(line.startsWith('n') ? line.size() < 5 : line.size() == (line.startsWith('!') ? 7 : 6), "the stream's lines are whole");
            if (line.startsWith('n') || at < all.last().first - span) continue;
            still = std::max(still, at - std::exchange(shown, at));
            if (!line.startsWith('!')) continue;
            early << std::round(at / 0.6) * 0.6 - at;
            for (qsizetype k = i - 1; k >= 0 && all[k].first > at - 0.31; --k)
                if (all[k].second.startsWith('n') && std::abs(all[k].first + all[k].second.mid(1).toInt() / 1000.0 - at) < 0.03) { ++announced; break; }
        }
        std::sort(early.begin(), early.end());
        if (qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE"))
            for (double e : early) std::cerr << "a beat " << e << " s early, " << announced << " announced\n";
        if (qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE")) std::cerr << "without a frame for " << still << " s at most\n";
        return std::tuple{early, announced, still};
    };
    check(waitFor([&] { return rhythm->text() == "100 BPM · locked"; }, 12000), "the page names the tempo of the click");
    check(sync->isEnabled(), "the running effect can be set against the sound");
    waitFor([] { return false; }, 2600);
    auto [early, announced, still] = beats(2.5);
    check(early.size() >= 4 && early.size() <= 5 && announced >= early.size() - 1, "every beat has a frame of its own, announced before");
    check(still < 0.2, "the frames between two beats go out too");
    // 56 ms for the capture and the 20 ms the helper named; a beat is heard up to a piece of 21 ms late.
    check(early[early.size() / 2] > 0.035 && early[early.size() / 2] < 0.09, "it goes out as early as this keyboard needs it");

    sync->click();
    auto *dialog = page.findChild<SyncDialog *>();
    check(dialog && dialog->findChild<QLabel *>(QStringLiteral("syncOutput"))->text().contains("Desk speakers"), "the dialog names the output");
    auto *slider = dialog->findChild<QSlider *>(QStringLiteral("syncSlider"));
    slider->setValue(200);
    check(waitFor([&] { return dialog->findChild<QLabel *>(QStringLiteral("syncState"))->text() == "The light follows the click."; }, 8000),
          "the light finds the click again");
    waitFor([] { return false; }, 2600);
    std::tie(early, announced, std::ignore) = beats(1.9);
    check(early.size() >= 3 && early[early.size() / 2] < -0.105 && early[early.size() / 2] > -0.165, "the light comes 200 ms later than before");
    dialog->accept();
    settings.sync();
    check(settings.value("lighting/sync/desk").toInt() == 200, "the setting is kept for this output");
    put("sink", "ears");
    put("sink-changed", {});
    waitFor([] { return false; }, 400);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    sync->click();
    dialog = page.findChild<SyncDialog *>();
    check(dialog && waitFor([&] { return dialog->findChild<QLabel *>(QStringLiteral("syncOutput"))->text().contains("Headphones"); })
              && dialog->findChild<QSlider *>(QStringLiteral("syncSlider"))->value() == 0, "another output has a setting of its own");
    dialog->findChild<QSlider *>(QStringLiteral("syncSlider"))->setValue(50);
    dialog->reject();
    settings.sync();
    check(!settings.contains("lighting/sync/ears"), "Cancel keeps nothing");
    effects.choose("Off");
    check(waitFor([&] { return effects.enabled(); }), "the effect stops");
    qunsetenv("CENTURION_TEST_CLICKS");
}

// Screen effects on a real X11 server (Xvfb, the reactivelighting-x11 test): the picture reaches the keyboard and
// follows the screen, and an effect can be stopped or destroyed while a picture is being taken.
static void x11CaptureTests() {
    const auto shown = [] {
        QFile file(testDirectory + "/frame");
        const QByteArray line = file.open(QIODevice::ReadOnly) ? file.readAll().trimmed() : QByteArray();
        return line.size() == 6 ? QColor::fromString('#' + line) : QColor();
    };
    QWidget screen;
    const auto fill = [&screen](Qt::GlobalColor color) {
        QPalette palette;
        palette.setColor(QPalette::Window, color);
        screen.setPalette(palette);
    };
    screen.setWindowFlag(Qt::FramelessWindowHint);
    screen.setGeometry(QGuiApplication::primaryScreen()->geometry());
    fill(Qt::red);
    screen.show();
    LightingAccess access;
    access.grant();
    check(waitFor([&] { return access.granted(); }), "unlock for the X11 capture");
    auto controller = std::make_unique<ReactiveLighting>(access);
    auto page = std::make_unique<QWidget>();
    const Effects effects{controller->liveEffectsPage(page.get())};
    effects.choose("Screen color sync");
    check(waitFor([&] { return shown().red() > 150 && shown().blue() < 60; }), "the red screen reaches the keyboard");
    fill(Qt::blue);
    check(waitFor([&] { return shown().blue() > 150 && shown().red() < 60; }), "the keyboard follows the screen");

    // A screen effect that hears sound starts the monitor again when it ends.
    const QString runs = testDirectory + "/parec-runs";
    qputenv("CENTURION_TEST_PAREC_FAILURES", "2");
    effects.choose("Screen bars");
    check(waitFor([&] { return QFileInfo(runs).size() >= 3; }, 15000) && effects.current() == "Screen bars",
          "the screen effect gets its sound back");
    qunsetenv("CENTURION_TEST_PAREC_FAILURES");
    effects.choose("Screen color sync");

    // How long the capture holds the window up: the longest and the summed gaps between two timer events.
    QElapsedTimer clock, whole;
    QTimer beat;
    qint64 longest = 0, held = 0;
    beat.setTimerType(Qt::PreciseTimer);
    QObject::connect(&beat, &QTimer::timeout, &beat, [&] {
        const auto gap = clock.nsecsElapsed() / 1000;
        clock.start();
        longest = std::max(longest, gap);
        if (gap > 5000) held += gap;
    });
    clock.start();
    whole.start();
    beat.start(1);
    QEventLoop loop;
    QTimer::singleShot(2000, &loop, &QEventLoop::quit);
    loop.exec();
    beat.stop();
    std::cout << "GUI thread held up: longest " << longest << " us, " << held / whole.elapsed() / 10.0 << "% of the time\n";

    effects.choose("Off");
    check(effects.current() == "Off" && waitFor([] { return QFile::exists(testDirectory + "/eof"); }), "the screen effect stops");
    waitFor([] { return false; }, 200);
    check(effects.current() == "Off", "a picture taken before the stop starts nothing");
    effects.choose("Screen color sync");
    check(waitFor([&] { return effects.current() == "Screen color sync" && !controller->streamingMode().isEmpty(); }), "the effect starts again");
    page.reset();
    controller.reset();
}

int main(int argc, char **argv) {
    qputenv("CENTURION_XKB_LAYOUT", "tr");
    QApplication app(argc, argv);
    fitTests();
    keyGroupTests();
    effectTableTests();
    previewTests();
    lampCanvasTests();
    QTemporaryDir temp;
    check(temp.isValid(), "create fixture directory");
    testDirectory = temp.path();
    // The saved live effect goes to this directory's gui.ini, never the user's.
    qputenv("XDG_CONFIG_HOME", testDirectory.toUtf8());
    qputenv("XDG_STATE_HOME", testDirectory.toUtf8());
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    check(settings.fileName().startsWith(testDirectory), "settings stay in the fixture directory");
    const auto saved = [&settings] {
        settings.sync();
        return settings.value(QStringLiteral("lighting/live_mode")).toString();
    };
    qputenv("PATH", testDirectory.toUtf8() + ':' + qgetenv("PATH"));
    // Screen capture support must not follow the desktop session the tests happen to run in: an X11 session
    // under the offscreen platform has none; the Wayland portal case below sets its own environment.
    qputenv("XDG_SESSION_TYPE", "x11");
    qunsetenv("CENTURION_SCREEN_BACKEND");
    {
        qputenv("XDG_SESSION_TYPE", "wayland");
        settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("screen"));
        settings.sync();
        LightingAccess launchAccess;
        ReactiveLighting relaunched(launchAccess);
        QWidget page;
        const Effects effects{relaunched.liveEffectsPage(&page)};
        relaunched.restoreSaved();
        auto *off = effects.page->findChild<QPushButton *>(QStringLiteral("liveOff"));
        check(off && off->isEnabled() && effects.current() == "Off" && saved() == "screen",
              "Wayland schedules the saved screen effect for restore");
        effects.choose("Off");
        check(saved() == "off", "Off cancels the Wayland restore");
        settings.remove(QStringLiteral("lighting/live_mode"));
        settings.sync();
        qputenv("XDG_SESSION_TYPE", "x11");
    }
    qputenv("CENTURION_TEST_LIGHTING_DIR", testDirectory.toUtf8());
    script("parec", R"(#!/usr/bin/python3
import os, pathlib, sys, time
device = sys.argv[1]
assert device in ("--device=@DEFAULT_MONITOR@", "--device=@DEFAULT_SOURCE@")
(pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"]) / "parec-device").write_text(device)
assert "--channels=2" in sys.argv
failures = int(os.environ.get("CENTURION_TEST_PAREC_FAILURES", "0"))
if failures:
    counter = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"]) / "parec-runs"
    runs = len(counter.read_text()) if counter.exists() else 0
    counter.write_text("1" * (runs + 1))
    if runs < failures:
        sys.exit(1)  # no sound server yet
crash = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"]) / "parec-crash"
if os.environ.get("CENTURION_TEST_CLICKS"):
    # A steady click in real time, in pieces of 1024 samples as a sound server hands them out.
    directory = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"])
    sound = (directory / "clicks").read_bytes()
    begin, sent = time.monotonic(), 0
    (directory / "clicks-begin").write_text(str(begin))
    while True:
        piece = bytes(sound[(sent + i) % len(sound)] for i in range(4096))
        sent += 4096
        time.sleep(max(0, begin + sent / 192000 - time.monotonic()))
        sys.stdout.buffer.write(piece)
        sys.stdout.buffer.flush()
while True:
    if crash.exists():
        crash.unlink()
        sys.exit(1)  # the sound server restarted
    loud = (crash.parent / "parec-loud").exists()
    sys.stdout.buffer.write(b"\x00\x40\x00\xc0" * 512 if loud else bytes(2048))
    sys.stdout.buffer.flush()
    time.sleep(0.02)
)");
    script("pkexec", R"(#!/usr/bin/python3
import json, os, pathlib, sys, time
assert sys.argv[1] == "--disable-internal-agent"
directory = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"])
if len(sys.argv) == 3:
    assert json.load(sys.stdin) == {"op": "authorize"}
    with (directory / "grant").open("a") as calls:
        calls.write("1")
    if os.environ.get("CENTURION_TEST_CANCEL_AUTH"):
        sys.exit(126)
    time.sleep(0.1)
    print('{"ok":true}', flush=True)
    sys.exit(0)
assert sys.argv[3:] in [["--request"], ["stream", "--layout", "--wait-start"], ["stream", "--layout"]]
if sys.argv[3] == "stream":
    with (directory / "stream-launches").open("a") as launches:
        launches.write("1")
if os.environ.get("CENTURION_TEST_CANCEL_AUTH"):
    sys.exit(126)
os.environ["CENTURION_TEST_AUTHORIZED"] = "1"
os.execv(sys.argv[2], sys.argv[2:])
)");
    script("lighting-helper", R"(#!/usr/bin/python3
import json, os, pathlib, sys, time
directory = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"])
profile = directory / "profile"
if len(sys.argv) == 1 or sys.argv[1:] == ["--request"]:
    if len(sys.argv) > 1:
        assert os.environ.get("CENTURION_TEST_AUTHORIZED")
        if os.environ.get("CENTURION_TEST_DELAY_REQUEST"):
            (directory / "request-pending").touch()
            for _ in range(200):
                if (directory / "request-ready").exists():
                    break
                time.sleep(0.01)
        print('{"ready":true}', flush=True)
    payload = sys.stdin.read()
    if not payload:
        print('{"ok":false}', flush=True)
        sys.exit(1)
    request = json.loads(payload)
    state = {"ok": True, "profile": int(profile.read_text()) if profile.exists() else 1,
             "brightness": 5, "logo": False}
    fail = directory / "fail"  # so many answers are errors
    left = int(fail.read_text()) if fail.exists() and fail.read_text() else 0
    if left and request["op"] in ("state", "set"):
        fail.write_text(str(left - 1))
        print('{"ok":false,"error":"no answer"}', flush=True)
        sys.exit(1)
    if request["op"] == "state" and (directory / "fail-state").exists():
        print('{"ok":false,"error":"no answer"}', flush=True)
        sys.exit(1)
    if request["op"] == "state":
        state.update(active_profile=state["profile"], keymap_product=1, effects=[],
                     keymap={"rows": 1, "cols": 1, "grid": [66]})
        # Editor tests: a stored profile on a small keyboard.
        if (directory / "effects").exists():
            state.update(effects=json.loads((directory / "effects").read_text()),
                         keymap={"rows": 1, "cols": 5, "grid": [66, 67, 68, 69, 70]})
    else:
        (directory / "write").write_text(payload)
        if "brightness" in request:
            time.sleep(float(os.environ.get("CENTURION_TEST_SET_DELAY", "0")))
            state["brightness"] = request["brightness"]
        if "logo" in request:
            time.sleep(0.4 if request["logo"] else 0)  # switching on answers last
            state["logo"] = request["logo"]
            with (directory / "logo-writes").open("a") as writes:
                writes.write("1" if request["logo"] else "0")
        if "profile" in request:
            state["profile"] = request["profile"]
            profile.write_text(str(request["profile"]))
    print(json.dumps(state), flush=True)
    sys.exit(0)
# A launch restore has no lighting session: pkexec authorizes the stream and it starts without a start signal.
restore = sys.argv[1:] == ["stream", "--layout"]
assert restore or sys.argv[1:] == ["stream", "--layout", "--wait-start"]
assert os.environ.get("CENTURION_TEST_AUTHORIZED")
if restore:
    (directory / "restore-stream").touch()
else:
    if os.environ.get("CENTURION_TEST_DELAY_STREAM"):
        (directory / "stream-pending").touch()
        for _ in range(200):
            if (directory / "stream-ready").exists():
                break
            time.sleep(0.01)
    print('{"ready":true}', flush=True)
    if sys.stdin.readline() != "start\n":
        print('{"ok":true,"started":false}', flush=True)
        sys.exit(0)
(directory / "stream-start").touch()
if os.environ.get("CENTURION_TEST_DELAY_STATUS"):
    for _ in range(200):
        if (directory / "status-ready").exists():
            break
        time.sleep(0.01)
status = {"ok": True, "streaming": True, "lamps": 1, "layout": [[0, 10, 20]], "min_update_us": 32000}
if not os.environ.get("CENTURION_TEST_OLD_LIGHTING_HELPER"):
    status["user_stream"] = True
if os.environ.get("CENTURION_TEST_CLICKS"):
    # A helper that knows frames on a beat: what came, and when.
    status["beats"] = True
    print(json.dumps(status), flush=True)
    print('{"ok":true,"beat_us":20000}', flush=True)
    with (directory / "lines").open("w", buffering=1) as lines:
        for line in iter(sys.stdin.readline, ""):
            lines.write(f"{time.monotonic()} {line}")
    print('{"ok":true,"frames":1}', flush=True)
    sys.exit(0)
print(json.dumps(status), flush=True)
for line in sys.stdin:
    # One lamp in "rrggbb". Silent playback still lights it with the dim backdrop.
    assert len(line) == 7 and line.endswith("\n") and (int(line, 16) > 0 or (directory / "allow-black").exists())
    (directory / "frame").write_text(line)
(directory / "eof").touch()
print('{"ok":true,"frames":1}', flush=True)
)");

    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        x11CaptureTests();
        return 0;
    }
    {
        // The editor's presence check follows the helper's rule: any 048D product with the 960-byte report.
        const QByteArray spectrumDesc = QByteArray::fromHex("0689ff0907a1018507750896bf030901b102c0");
        const QByteArray zone4Desc = QByteArray::fromHex("0689ff09cca10185cc750895200901b102c0");
        const auto sysfs = [](const QString &root, const QString &node, const QByteArray &uevent, const QByteArray &desc) {
            QDir().mkpath(root + '/' + node + "/device");
            QFile u(root + '/' + node + "/device/uevent"), d(root + '/' + node + "/device/report_descriptor");
            check(u.open(QIODevice::WriteOnly) && u.write("DRIVER=hid-generic\n" + uevent + '\n') > 0
                      && d.open(QIODevice::WriteOnly) && d.write(desc) == desc.size(), "write fake hidraw node");
        };
        const QString c2 = testDirectory + "/hidraw-c2a1", z4 = testDirectory + "/hidraw-zone4", other = testDirectory + "/hidraw-other";
        sysfs(c2, "hidraw0", "HID_ID=0003:0000048D:0000C2A1", spectrumDesc);
        sysfs(z4, "hidraw0", "HID_ID=0003:0000048D:0000C965", zone4Desc);
        sysfs(other, "hidraw0", "HID_ID=0003:00001234:0000C197", spectrumDesc);
        sysfs(other, "hidraw1", "HID_ID=garbage", spectrumDesc);
        check(lighting::spectrumPresentAt(c2) && !lighting::zone4PresentAt(c2), "an unknown 048D family with the 960-byte report shows the editor");
        check(!lighting::spectrumPresentAt(z4) && lighting::zone4PresentAt(z4), "the 33-byte 4-zone keyboard is never taken for Spectrum");
        check(!lighting::spectrumPresentAt(other) && !lighting::zone4PresentAt(other), "foreign or malformed ids are ignored");
        check(lighting::isSpectrumCandidate(0x048D, 960) && !lighting::isSpectrumCandidate(0x048D, 33)
                  && !lighting::isSpectrumCandidate(0x048D, -1) && !lighting::isZone4(0x048D, 0xC2A1, 33),
              "candidate rules match centurion-spectrum");
    }
    editorTests();
    check(!QFile::exists(testDirectory + "/write") || QFile::remove(testDirectory + "/write"), "reset the write marker");
    check(QFile::remove(testDirectory + "/grant"), "reset the grant marker");
    const auto framePath = testDirectory + "/frame";
    const auto eofPath = testDirectory + "/eof";
    const auto streamStart = testDirectory + "/stream-start";
    const auto writePath = testDirectory + "/write";
    const auto grantPath = testDirectory + "/grant";
    LightingAccess access;
    for (const auto &request : QList<QJsonObject>{{{"op", "set"}, {"profile", 2}}, {{"op", "set"}, {"brightness", 0}},
                                                 {{"op", "set"}, {"logo", true}}, {{"op", "write"}}, {{"op", "reset"}},
                                                 {{"op", "z4_set"}, {"effect", "off"}}}) {
        for (auto *owner : {&access, static_cast<LightingAccess *>(nullptr)}) {
            bool finished = false;
            lighting::run(request, &access, [&](const privileged::Result &result) {
                check(!result.ok(), "reject a locked RGB write with or without an access object");
                finished = true;
            }, owner);
            check(waitFor([&] { return finished; }) && !QFile::exists(writePath),
                  "locked writes never reach a directly accessible controller");
        }
    }
    const auto grant = [&] {
        access.grant();
        check(waitFor([&] { return access.granted(); }), "administrator authorization unlocks the controls");
    };
    LightingTab spectrum(access);
    Zone4Tab zone4(access);
    check(waitFor([&] { return spectrum.ready() && !spectrum.busy(); }), "read-only Spectrum preview loads while locked");
    if (theme::experimentalEnabled()) {
        // The effects, the keyboard and the open effect's settings: in every width, all three stay on the page.
        auto *deck = spectrum.findChild<QWidget *>(QStringLiteral("lightingWorkspace"));
        auto *board = spectrum.findChild<KeyboardView *>();
        check(deck && board && deck->isAncestorOf(board), "profile editor has the keyboard");
        spectrum.show();
        for (const QSize size : {QSize(1800, 900), QSize(760, 540), QSize(1800, 900)}) {
            spectrum.resize(size);
            QApplication::processEvents();
            QApplication::processEvents();
            const auto groups = deck->findChildren<QGroupBox *>();
            check(groups.size() >= 4 && std::all_of(groups.cbegin(), groups.cend(), [deck](const QGroupBox *box) {
                return box->isVisible() && box->width() > 100 && deck->rect().contains(QRect(box->mapTo(deck, QPoint()), box->size())); }),
                "every group of the editor stays on the page");
        }
        const auto centre = board->mapTo(deck, board->rect().center());
        check(std::abs(centre.x() - deck->width() / 2) <= 4, "the keyboard stands in the middle");
    } else {
    auto *split = spectrum.findChild<QSplitter *>(QStringLiteral("lightingWorkspace"));
    check(split && split->count() == 2, "profile editor has both panes");
    auto *workspace = split->parentWidget();
    auto *compact = workspace->findChild<QTabWidget *>();
    spectrum.resize(1800, 900);
    spectrum.show();
    QApplication::processEvents();
    for (int tab : {0, 1}) {
        workspace->setFixedWidth(350);
        check(compact && compact->isVisible() && compact->count() == 2, "narrow editor shows tabs");
        compact->setCurrentIndex(tab);
        workspace->setFixedWidth(1700);
        QApplication::processEvents();
        check(split->isVisible() && split->count() == 2 && split->widget(0)->isVisible()
              && split->widget(1)->isVisible() && split->sizes().at(0) > 0 && split->sizes().at(1) > 0,
              "widening restores both layout and effects panes");
    }
    }
    spectrum.hide();
    auto *profile = spectrum.findChild<QComboBox *>();
    auto *brightness = spectrum.findChild<QSlider *>();
    QPushButton *zoneApply = nullptr;
    for (auto *button : zone4.findChildren<QPushButton *>())
        if (button->text() == "Apply") zoneApply = button;
    check(profile && brightness && zoneApply && !profile->isEnabled() && !brightness->isEnabled() && !zoneApply->isEnabled(),
          "profile, brightness and 4-zone apply controls are disabled while locked");
    spectrum.activateProfile(2);
    spectrum.setBrightness(0);
    zoneApply->clicked();
    check(spectrum.activeProfile() == 1 && !QFile::exists(writePath), "locked UI entry points leave the hardware unchanged");
    {
        // A scene writes without an unlocked lighting session; the request is marked for the helper's
        // approval check, and only the caller's flag can ask for an approval.
        for (const bool approve : {false, true}) {
            bool finished = false;
            lighting::runScene({{"op", "set"}, {"profile", 3}, {"approve", true}}, &access,
                               [&](const privileged::Result &result) {
                check(result.ok(), "a scene's keyboard write succeeds while lighting is locked");
                finished = true;
            }, approve);
            check(waitFor([&] { return finished; }), "the scene write returns");
            QFile sent(writePath);
            check(sent.open(QIODevice::ReadOnly), "the scene write reaches the controller");
            const auto request = QJsonDocument::fromJson(sent.readAll()).object();
            check(request.value("scene").toBool() && request.value("approve").toBool() == approve,
                  "a scene write is marked, and approves only when asked to");
            check(sent.remove() && !access.granted(), "the scene write unlocks nothing");
        }
    }
    ReactiveLighting controller(access);
    QWidget parent;
    auto *livePage = controller.liveEffectsPage(&parent);
    const Effects effects{livePage};
    const Effects *select = &effects;
    auto *rotation = livePage->findChild<QCheckBox *>(QStringLiteral("rotateColors"));
    auto *resourcePage = controller.resourcePage(&parent);
    QPushButton *startResource = nullptr;
    for (auto *button : resourcePage->findChildren<QPushButton *>())
        if (button->property("rrRun").toString() == "start") startResource = button;
    check(effects.count() == 55 && startResource,
          "every sound and screen effect is available and Resource Reactive its own start button");
    // The start button hides while Resource Reactive runs (or is about to); the page is never shown here.
    const auto resourceOn = [&] { return startResource->isHidden(); };
    QMenu live;
    controller.addMenuActions(&live);
    auto *audioMenu = live.actions().at(2)->menu();
    auto *screenMenu = live.actions().at(3)->menu();
    check(audioMenu && audioMenu->title() == "Audio effects" && screenMenu && screenMenu->title() == "Screen effects",
          "tray groups effects by capture source");
    auto *audioAction = audioMenu->actions().first();
    check(!select->enabled() && !rotation->isEnabled() && !audioAction->isEnabled(), "lighting starts locked");
    auto *area = livePage->findChild<QComboBox *>(QStringLiteral("liveArea"));
    auto *liveLevel = livePage->findChild<QSlider *>(QStringLiteral("liveBrightness"));
    check(liveLevel && !liveLevel->isEnabled(), "stream brightness starts locked");
    auto *lettersButton = livePage->findChild<QToolButton *>(QStringLiteral("liveLetters"));
    check(area && lettersButton && !area->isEnabled() && !lettersButton->isEnabled() && area->currentData() == "all",
          "the screen effect area defaults to the whole keyboard and is locked with the effects");
    select->choose("Audio reactive");
    audioAction->trigger();
    rotation->setChecked(false);
    check(select->current() == "Off" && rotation->isChecked() && !QFile::exists(framePath) && !QFile::exists(grantPath),
          "locked controls cannot change an effect, change its colors, or open an authorization dialog");
    qputenv("CENTURION_TEST_CANCEL_AUTH", "1");
    access.grant();
    check(waitFor([&] { return !access.pending(); }) && !access.granted() && !select->enabled(),
          "cancelling authorization leaves both controls locked");
    qunsetenv("CENTURION_TEST_CANCEL_AUTH");
    access.grant();
    access.release();
    check(waitFor([&] { return !access.pending(); }) && !access.granted() && !audioAction->isEnabled(),
          "a late authorization response cannot unlock a released session");
    grant();
    check(profile->isEnabled() && brightness->isEnabled() && zoneApply->isEnabled(), "the real RGB widgets unlock together");
    profile->setCurrentIndex(profile->findData(2));
    profile->activated(profile->currentIndex());
    check(waitFor([&] { return spectrum.activeProfile() == 2 && !spectrum.busy(); }) && QFile::remove(writePath),
          "Spectrum profile selection writes and reloads after approval");
    qputenv("CENTURION_TEST_CANCEL_AUTH", "1");
    profile->setCurrentIndex(profile->findData(3));
    profile->activated(profile->currentIndex());
    check(waitFor([&] { return !spectrum.busy(); }) && profile->currentData().toInt() == 2
              && spectrum.activeProfile() == 2 && !QFile::exists(writePath),
          "denied profile selection restores the last applied profile in the UI");
    qunsetenv("CENTURION_TEST_CANCEL_AUTH");
    zoneApply->click();
    check(waitFor([&] { return QFile::exists(writePath) && zoneApply->isEnabled(); }) && QFile::remove(writePath),
          "4-zone RGB Apply reaches the controller after approval");
    {
        // LT-09: changes that were not applied are known, and a write under way counts as an operation.
        auto *zoneEffect = zone4.findChild<QComboBox *>();
        check(!zone4.hasUnappliedChanges() && !zone4.operationActive(), "the applied 4-zone settings are clean");
        zoneEffect->setCurrentIndex(1);
        check(zone4.hasUnappliedChanges(), "a changed 4-zone effect is not applied yet");
        zoneEffect->setCurrentIndex(0);
        check(!zone4.hasUnappliedChanges(), "changed back, nothing is left to apply");
        zoneEffect->setCurrentIndex(1);
        qputenv("CENTURION_TEST_CANCEL_AUTH", "1");
        zoneApply->click();
        check(zone4.operationActive() && waitFor([&] { return !zone4.operationActive(); }) && zone4.hasUnappliedChanges(),
              "a refused 4-zone write leaves the changes unapplied");
        qunsetenv("CENTURION_TEST_CANCEL_AUTH");
        int told = 0;
        const auto watch = QObject::connect(&operations::events(), &operations::Events::changed, [&] { ++told; });
        zoneApply->click();
        check(zone4.operationActive() && told == 1, "the start of a 4-zone write is announced");
        check(waitFor([&] { return !zone4.operationActive(); }) && told == 2 && !zone4.hasUnappliedChanges(), "and its end, with the changes applied");
        QObject::disconnect(watch);
        check(!Zone4Tab(access).hasUnappliedChanges(), "the saved settings are clean at the next start");
        check(QFile::remove(writePath), "reset the write marker");
    }
    brightness->setValue(6);
    access.release();
    check(brightness->value() == 5 && !brightness->isEnabled(), "lock cancels the queued brightness change and restores its UI");
    grant();
    waitFor([] { return false; }, 350);
    check(!QFile::exists(writePath), "the cancelled brightness change is not replayed after a new grant");
    {
        // A slow controller: the reply for 7 arrives after the user has already moved on to 8.
        qputenv("CENTURION_TEST_SET_DELAY", "0.5");
        brightness->setValue(7);
        check(waitFor([&] { return QFile::exists(writePath); }), "the first brightness choice is being written");
        QList<int> shown;
        const auto watch = QObject::connect(brightness, &QSlider::valueChanged, [&](int v) { shown << v; });
        brightness->setValue(8);
        check(waitFor([&] { return spectrum.brightness() == 8 && !spectrum.operationActive(); }, 5000),
              "the newest brightness choice reaches the keyboard");
        QObject::disconnect(watch);
        QFile last(writePath);
        check(last.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(last.readAll()).object().value("brightness").toInt() == 8,
              "the last brightness write carries the newest choice");
        check(brightness->value() == 8 && shown == QList<int>{8}, "a late reply never moves the slider back");
        qunsetenv("CENTURION_TEST_SET_DELAY");
        check(QFile::remove(writePath), "reset the write marker");
    }

    {
        // LT-01: the slider moved, then lights off from the tray before the slider's own write went out.
        brightness->setValue(3);
        spectrum.setLightsOn(false);
        check(waitFor([&] { return spectrum.brightness() == 0 && !spectrum.operationActive(); }), "lights off is written");
        waitFor([] { return false; }, 500);
        check(spectrum.brightness() == 0 && brightness->value() == 0, "the slider's older choice does not turn the lights on again");
        brightness->setValue(8);
        check(waitFor([&] { return spectrum.brightness() == 8 && !spectrum.operationActive(); }), "the slider still writes");
        // Off and on again, as the tray does it. The choice shows at once, and an error is told and not left standing.
        spectrum.setLightsOn(false);
        check(spectrum.brightnessTarget() == 0 && spectrum.brightness() != 0, "the choice is known before the keyboard answers");
        check(waitFor([&] { return spectrum.brightness() == 0 && !spectrum.operationActive(); }), "lights off reaches the keyboard");
        QStringList errors;
        const auto told = QObject::connect(&spectrum, &LightingTab::failed, [&](const QString &error) { errors << error; });
        QFile fail(testDirectory + "/fail");
        check(fail.open(QIODevice::WriteOnly) && fail.write("2") == 1, "the keyboard refuses the write and the read after it");
        fail.close();
        spectrum.setLightsOn(true);
        check(spectrum.brightnessTarget() > 0, "lights on is on its way");
        check(waitFor([&] { return !spectrum.ready() && !spectrum.busy(); }) && errors.size() == 1 && errors.first().contains("failed"),
              "a refused change is told once");
        check(waitFor([&] { return spectrum.ready() && !spectrum.busy(); }, 5000), "the keyboard is read again by itself after one bad answer");
        spectrum.setLightsOn(false);
        check(waitFor([&] { return spectrum.brightness() == 0 && !spectrum.operationActive(); }), "and takes changes again");
        spectrum.setLightsOn(true);
        check(waitFor([&] { return spectrum.brightness() == 5 && !spectrum.operationActive(); }), "lights on brings the last level back");
        QObject::disconnect(told);
        check(QFile::remove(fail.fileName()) && QFile::remove(writePath), "reset the markers");
    }

    qputenv("CENTURION_TEST_DELAY_REQUEST", "1");
    bool finished = false;
    lighting::run({{"op", "set"}, {"profile", 3}}, &access, [&](const privileged::Result &result) {
        check(!result.ok(), "a delayed helper reports cancellation after release");
        finished = true;
    }, &access);
    check(waitFor([&] { return QFile::exists(testDirectory + "/request-pending"); }), "profile write is waiting for the helper");
    access.release();
    grant();
    QFile requestReady(testDirectory + "/request-ready");
    check(requestReady.open(QIODevice::WriteOnly), "finish the simulated request authorization");
    requestReady.close();
    check(waitFor([&] { return finished; }) && !QFile::exists(writePath), "late approval cannot submit a stale profile write");
    qunsetenv("CENTURION_TEST_DELAY_REQUEST");
    check(rotation && rotation->isChecked(), "full-wheel rotation defaults on");
    rotation->click();
    {
        ReactiveLighting restored(access);
        QWidget page;
        auto *choice = restored.liveEffectsPage(&page)->findChild<QCheckBox *>(QStringLiteral("rotateColors"));
        check(choice && !choice->isChecked(), "original colours preference survives a relaunch");
    }
    // Screen effects start with the picture's own colours, unless the choice was saved for all effects before they had one.
    settings.sync();
    check(settings.value("lighting/rotate_colors").toBool() == false && settings.value("lighting/rotate_screen_colors", true).toBool() == false,
          "sound and screen effects keep their own rotation");
    rotation->click();
    settings.sync();
    check(settings.value("lighting/rotate_colors").toBool() && !settings.value("lighting/rotate_screen_colors").toBool(),
          "turning the sound effects does not turn the screen effects");
    if (theme::experimentalEnabled()) {
        auto *screen = livePage->findChild<QCheckBox *>(QStringLiteral("rotateScreenColors"));
        check(screen && !screen->isChecked(), "both independent rotation controls are visible");
        screen->click();
        settings.sync();
        check(settings.value("lighting/rotate_screen_colors").toBool() && rotation->isChecked(), "screen rotation saves independently");
        screen->click();
    }
    area->setCurrentIndex(1);
    area->activated(1);
    for (auto *button : {lettersButton, livePage->findChild<QToolButton *>(QStringLiteral("liveWasd"))}) {
        check(button && button->isEnabled(), "rear strip enables both fixed colors");
        const QColor color = button == lettersButton ? Qt::cyan : Qt::yellow;
        QTimer::singleShot(50, button, [color] {
            auto *dialog = qobject_cast<QColorDialog *>(QApplication::activeModalWidget());
            check(dialog, "the fixed color opens a color picker");
            dialog->setCurrentColor(color);
            dialog->accept();
        });
        button->click();
        settings.sync();
        check(button->toolTip() == color.name() && settings.value(button == lettersButton ? "lighting/live_letters" : "lighting/live_wasd") == color.name(),
              "screen color is displayed and saved");
    }
    {
        ReactiveLighting restored(access);
        QWidget parentPage;
        auto *page = restored.liveEffectsPage(&parentPage);
        check(page->findChild<QComboBox *>("liveArea")->currentData() == "rear"
              && page->findChild<QToolButton *>("liveLetters")->toolTip() == QColor(Qt::cyan).name()
              && page->findChild<QToolButton *>("liveWasd")->toolTip() == QColor(Qt::yellow).name(), "area and colors survive restart");
    }
    area->setCurrentIndex(0);
    area->activated(0);
    check(!lettersButton->isEnabled(), "whole keyboard disables fixed colors");
    check(select && select->current() == "Off", "live lighting is off at startup");
    check(!QFile::exists(testDirectory + "/frame"), "no capture before opt-in");
    audioAction->trigger();
    check(waitFor([] { return QFile::exists(testDirectory + "/frame"); }), "audio flows to helper in lamp format");
    check(select->current() == "Audio reactive", "audio mode selected");
    check(saved() == "audio", "the running effect is remembered");
    check(audioAction->isChecked(), "tray marks the running effect");
    if (theme::experimentalEnabled()) {
        auto *sound = livePage->findChild<QGroupBox *>("soundEffects")->findChild<QListWidget *>();
        auto *screen = livePage->findChild<QGroupBox *>("screenEffects")->findChild<QListWidget *>();
        parent.resize(1800, 900);
        parent.show();
        livePage->show();
        for (const QSize size : {QSize(1800, 900), QSize(760, 540), QSize(1800, 900)}) {
            livePage->resize(size);
            QApplication::processEvents();
            check(sound->isVisible() && screen->isVisible() && sound->width() == screen->width(), "equal effect lists across widths");
        }
        sound->setCurrentRow(1);
        check(effects.current() == "Audio reactive", "browsing does not change the stream");
        Q_EMIT sound->itemActivated(sound->currentItem());
        check(effects.current() == "Bass bloom", "keyboard activation switches effects");
        effects.choose("Audio reactive");
        parent.hide();
    }
    check(liveLevel->isEnabled() && liveLevel->value() == lighting::MAX_BRIGHTNESS, "running at full stream brightness");
    check(controller.selectSceneMode("audio", nullptr, 4) && liveLevel->value() == 4, "a scene updates the slider");
    QFile allowBlack(testDirectory + "/allow-black");
    check(allowBlack.open(QIODevice::WriteOnly), "allow an intentionally dark frame");
    liveLevel->setValue(0);
    const auto frameColor = [&] {
        QFile frame(framePath);
        return frame.open(QIODevice::ReadOnly) ? frame.readAll().trimmed() : QByteArray();
    };
    check(waitFor([&] { return frameColor() == "000000"; }) && saved() == "audio" && settings.value("lighting/live_brightness", -1).toInt() == 0,
          "zero dims the actual stream and saves without stopping");
    // LT-06: another effect keeps the brightness the user chose.
    select->choose("Bass bloom");
    check(select->current() == "Bass bloom" && liveLevel->value() == 0 && settings.value("lighting/live_brightness", -1).toInt() == 0,
          "switching effects keeps the stream brightness and the saved one");
    select->choose("Audio reactive");
    liveLevel->setValue(lighting::MAX_BRIGHTNESS);
    check(waitFor([&] { return frameColor().toInt(nullptr, 16) > 0; }) && saved() == "audio" && !settings.contains("lighting/live_brightness")
              && !QFile::exists(writePath), "full brightness restores output without writing the profile");
    check(allowBlack.remove(), "restore the normal frame check");
    check(waitFor([&] {
        for (auto *label : parent.findChildren<QLabel *>())
            if (label->text().contains("Waiting for sound")) return true;
        return false;
    }), "silent playback is distinguished from startup or a helper error");
    for (const char *name : {"Sound loom", "Stereo wings", "Cross echo", "Vinyl groove", "Pendulum",
                             "Chord garden", "Rhythm weave", "Beat wipe", "Sound wave", "Audio reactive"}) {
        select->choose(QString::fromLatin1(name));
        check(select->current() == QLatin1String(name) && !QFile::exists(testDirectory + "/eof"),
              "switch audio effects without closing the existing stream");
        if (QLatin1String(name) == QLatin1String("Sound loom")) check(saved() == "sound-loom", "a switched effect is remembered");
    }
    select->choose("Screen color sync");
    check(select->current() == "Audio reactive", "an effect this computer cannot capture does not replace the running one");
    check(saved() == "audio", "a refused choice is not remembered");
    {
        // Wayland with the portal client (gst-launch) but without GStreamer's pipewiresrc, and no usable Qt
        // capture (offscreen): the audio effect keeps running and stays the saved choice.
        qputenv("XDG_SESSION_TYPE", "wayland");
        script("gst-launch-1.0", "#!/bin/sh\nexit 0\n");
        script("gst-inspect-1.0", "#!/bin/sh\nsleep \"${CENTURION_TEST_INSPECT_DELAY:-0}\"\nexit \"${CENTURION_TEST_INSPECT:-1}\"\n");
        // A slow check, and another choice before its answer: the late answer (here "installed") starts nothing.
        qputenv("CENTURION_TEST_INSPECT", "0");
        qputenv("CENTURION_TEST_INSPECT_DELAY", "1");
        select->choose("Screen color sync");
        select->choose("Sound loom");
        waitFor([] { return false; }, 1800);
        check(select->current() == "Sound loom" && !QFile::exists(eofPath) && saved() == "sound-loom",
              "a capture check overtaken by another choice starts nothing");
        select->choose("Audio reactive");
        // The plugin is missing: nothing is stopped before that is known.
        qputenv("CENTURION_TEST_INSPECT", "1");
        qputenv("CENTURION_TEST_INSPECT_DELAY", "0");
        select->choose("Screen color sync");
        waitFor([] { return false; }, 800);
        check(select->current() == "Audio reactive" && !QFile::exists(eofPath) && saved() == "audio",
              "a screen effect without pipewiresrc does not stop the running audio effect");
        qputenv("XDG_SESSION_TYPE", "x11");
        qunsetenv("CENTURION_TEST_INSPECT");
        qunsetenv("CENTURION_TEST_INSPECT_DELAY");
        QFile::remove(testDirectory + "/gst-launch-1.0");
        QFile::remove(testDirectory + "/gst-inspect-1.0");
    }
    access.release();
    check(!select->enabled() && !rotation->isEnabled() && !audioAction->isEnabled() && live.actions().first()->isEnabled(),
          "releasing rights locks effect changes but still offers Off");
    select->choose("Sound loom");
    waitFor([] { return false; }, 250);
    check(select->current() == "Audio reactive" && saved() == "audio" && !QFile::exists(eofPath),
          "a user-owned stream continues after release without permitting a different effect");
    live.actions().first()->trigger();
    check(waitFor([&] { return QFile::exists(eofPath); }),
          "Off closes the stream and restores the stored hardware lighting while locked");
    grant();
    check(waitFor([&] { return select->enabled(); }), "Off waits for a graceful helper exit");
    check(select->current() == "Off", "capture mode resets after stop");
    check(saved() == "off", "Off is remembered");
    check(QFile::remove(framePath) && QFile::remove(eofPath) && QFile::remove(streamStart), "reset stream markers");
    qputenv("CENTURION_TEST_DELAY_STREAM", "1");
    select->choose("Audio reactive");
    check(waitFor([&] { return QFile::exists(testDirectory + "/stream-pending"); }), "live effect is waiting for the helper");
    access.release();
    grant();
    QFile streamReady(testDirectory + "/stream-ready");
    check(streamReady.open(QIODevice::WriteOnly), "finish the simulated stream authorization");
    streamReady.close();
    check(waitFor([&] { return select->enabled(); }) && !QFile::exists(streamStart) && !QFile::exists(framePath),
          "late approval cannot start a stream after release, even after a new grant");
    qunsetenv("CENTURION_TEST_DELAY_STREAM");
    QString failure;
    QObject::connect(&controller, &ReactiveLighting::failed, &parent, [&](const QString &message) { failure = message; });
    qputenv("CENTURION_TEST_CANCEL_AUTH", "1");
    select->choose("Audio reactive");
    check(waitFor([&] { return !failure.isEmpty() && select->enabled(); }), "cancelled authorization returns to Off");
    check(failure.contains("cancelled or denied") && select->current() == "Off" && !QFile::exists(framePath) && saved() == "off",
          "cancelled authorization reports its cause without streaming");
    qunsetenv("CENTURION_TEST_CANCEL_AUTH");

    QFile::remove(streamStart);
    qputenv("CENTURION_TEST_DELAY_STATUS", "1");
    startResource->click();
    check(waitFor([&] { return QFile::exists(streamStart); }), "authorized helper accepted start");
    access.release();
    QFile statusReady(testDirectory + "/status-ready");
    check(statusReady.open(QIODevice::WriteOnly), "allow the privilege-drop confirmation to arrive after release");
    statusReady.close();
    qunsetenv("CENTURION_TEST_DELAY_STATUS");
    check(waitFor([&] {
        QFile frame(framePath);
        return frame.open(QIODevice::ReadOnly) && frame.readAll() == "ffffff\n";
    }) && saved() == "resource-reactive" && !rotation->isEnabled(), "Resource Reactive streams its background where no gauge has keys and is remembered");
    access.release();
    check(resourceOn() && !QFile::exists(eofPath), "resource effect persists in a locked session");
    live.actions().first()->trigger();
    check(waitFor([&] { return QFile::exists(eofPath); }), "resource effect restores on EOF");
    grant();
    check(waitFor([&] { return select->enabled(); }), "the resource stream has stopped");
    check(QFile::remove(framePath) && QFile::remove(eofPath), "reset resource markers");

    select->choose("Spiral rainbow");
    check(waitFor([&] { return QFile::exists(framePath); }), "audio spiral streams silence through the playback monitor");
    auto *keyboard = livePage->findChild<LampCanvas *>(QStringLiteral("lampPreview"));
    check(keyboard && waitFor([&] { return keyboard->hasLayout(); }), "Keyboard colors shows the keyboard the effect lights");
    settings.sync();
    check(!settings.value(QStringLiteral("lighting/lamp_layout")).toByteArray().isEmpty(),
          "the lamp layout is kept for the next launch");
    // Another input: the sound effect stops and Resource Reactive starts on a new stream, in one click.
    // Resource Reactive has no brightness control of its own: it starts at full brightness.
    liveLevel->setValue(5);
    check(QFile::remove(framePath) && QFile::remove(streamStart), "reset markers before switching inputs");
    startResource->click();
    check(waitFor([&] {
        QFile frame(framePath);
        return QFile::exists(eofPath) && QFile::exists(streamStart) && frame.open(QIODevice::ReadOnly)
            && frame.readAll() == "ffffff\n";
    }) && resourceOn() && saved() == "resource-reactive",
          "a sound effect switches straight to Resource Reactive");
    check(QFile::remove(eofPath), "reset the switch marker");
    select->choose("Off");
    check(waitFor([&] { return QFile::exists(eofPath) && select->enabled(); }), "effect restores on EOF");

    check(QFile::remove(framePath) && QFile::remove(eofPath), "reset markers before testing an older helper");
    qputenv("CENTURION_TEST_OLD_LIGHTING_HELPER", "1");
    startResource->click();
    check(waitFor([&] { return QFile::exists(framePath); }), "old helper supports a live effect while unlocked");
    access.release();
    check(waitFor([&] { return QFile::exists(eofPath); }) && select->current() == "Off",
          "a helper without privilege-drop confirmation stops after release");
    qunsetenv("CENTURION_TEST_OLD_LIGHTING_HELPER");
    grant();

    // The next launch resumes the saved effect with keyboard lighting still locked: pkexec authorizes only the
    // stream, and the page stays locked.
    settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("spiral-rainbow"));
    settings.setValue(QStringLiteral("lighting/live_brightness"), 6);
    settings.sync();
    const auto restorePath = testDirectory + "/restore-stream";
    const auto launchesPath = testDirectory + "/stream-launches";
    const auto launches = [&] {
        QFile f(launchesPath);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    check(QFile::remove(framePath) && QFile::remove(eofPath) && QFile::remove(grantPath), "reset markers before restore");
    QFile::remove(launchesPath);
    {
        LightingAccess launchAccess;
        ReactiveLighting relaunched(launchAccess);
        QWidget page;
        const Effects effects{relaunched.liveEffectsPage(&page)};
        const Effects *choice = &effects;
        relaunched.restoreSaved();
        check(waitFor([&] { return QFile::exists(framePath); }), "the saved effect resumes at launch without unlocking");
        auto *restoredLevel = effects.page->findChild<QSlider *>("liveBrightness");
        check(restoredLevel && restoredLevel->value() == 6 && !restoredLevel->isEnabled(), "restored stream brightness is visible while locked");
        check(QFile::exists(restorePath) && !QFile::exists(grantPath) && !launchAccess.granted(),
              "the restore authorizes the stream only, not keyboard lighting");
        check(choice->current() == "Spiral rainbow" && !choice->enabled(),
              "the restored effect is shown as selected while the page stays locked");
        choice->choose("Off");
        check(waitFor([&] { return QFile::exists(eofPath); }), "a restored effect stops on Off");
        check(saved() == "off", "Off after a restore is remembered");
    }

    // pkexec refuses the stream (dialog dismissed): nothing is retried, and the unlock resumes the effect.
    settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("spiral-rainbow"));
    settings.sync();
    check(QFile::remove(framePath) && QFile::remove(eofPath) && QFile::remove(restorePath), "reset markers before a refused restore");
    QFile::remove(launchesPath);
    qputenv("CENTURION_TEST_CANCEL_AUTH", "1");
    {
        LightingAccess launchAccess;
        ReactiveLighting relaunched(launchAccess);
        QWidget page;
        const Effects effects{relaunched.liveEffectsPage(&page)};
        const Effects *choice = &effects;
        QString notice;
        QObject::connect(&relaunched, &ReactiveLighting::failed, &page, [&](const QString &message) { notice = message; });
        relaunched.restoreSaved();
        check(waitFor([&] { return launches() == "1"; }), "the restore asks pkexec once");
        waitFor([] { return false; }, 1500);
        check(launches() == "1", "a refused restore is not retried");
        check(!QFile::exists(framePath) && !choice->enabled() && choice->current() == "Off" && notice.isEmpty(),
              "a refused restore waits quietly for the unlock");
        qunsetenv("CENTURION_TEST_CANCEL_AUTH");
        launchAccess.grant();
        check(waitFor([&] { return QFile::exists(framePath); }), "the saved effect resumes after unlocking");
        check(launches() == "11" && !QFile::exists(restorePath), "the unlocked resume uses the bound start handshake");
        check(choice->current() == "Spiral rainbow", "the effect resumed by the unlock is shown as selected");
        choice->choose("Off");
        check(waitFor([&] { return QFile::exists(eofPath) && choice->enabled(); }), "that effect stops on Off");
        check(saved() == "off", "Off after an unlocked restore is remembered");
    }
    qunsetenv("CENTURION_TEST_CANCEL_AUTH");

    // Off before the pending restore starts cancels it.
    settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("audio"));
    settings.sync();
    check(QFile::remove(framePath) && QFile::remove(eofPath), "reset markers before a cancelled restore");
    {
        ReactiveLighting relaunched(access);
        QWidget page;
        const Effects effects{relaunched.liveEffectsPage(&page)};
        const Effects *choice = &effects;
        relaunched.restoreSaved();
        choice->choose("Off");
        waitFor([] { return false; }, 1800);
        check(!QFile::exists(framePath) && saved() == "off" && choice->current() == "Off", "Off cancels a pending restore");
    }

    // At login the sound server may come up after Centurion: the restore tries again, quietly.
    settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("audio"));
    settings.sync();
    qputenv("CENTURION_TEST_PAREC_FAILURES", "1");
    {
        ReactiveLighting relaunched(access);
        QWidget page;
        const Effects effects{relaunched.liveEffectsPage(&page)};
        const Effects *choice = &effects;
        QString notice;
        QObject::connect(&relaunched, &ReactiveLighting::failed, &page, [&](const QString &message) { notice = message; });
        relaunched.restoreSaved();
        check(waitFor([&] { return QFile::exists(framePath); }, 10000), "a failed restore tries again");
        QFile runs(testDirectory + "/parec-runs");
        check(runs.open(QIODevice::ReadOnly) && runs.readAll() == "11", "one retry after the first failure");
        check(notice.isEmpty(), "a retried restore does not raise a notification");
        check(choice->current() == "Audio reactive" && saved() == "audio", "the retried restore runs the saved effect");
        choice->choose("Off");
        check(waitFor([&] { return QFile::exists(eofPath) && choice->enabled(); }), "the retried stream stops on Off");
    }
    qunsetenv("CENTURION_TEST_PAREC_FAILURES");

    beatTests(access, settings);

    // Lost sources, a wake from sleep, and Off while a switch or the capture check is under way.
    check(QFile::remove(framePath) && QFile::remove(eofPath), "reset markers before the recovery cases");
    {
        ReactiveLighting controller(access);
        QWidget page;
        const Effects effects{controller.liveEffectsPage(&page)};
        auto *resource = controller.resourcePage(&page);
        auto *off = effects.page->findChild<QPushButton *>(QStringLiteral("liveOff"));
        const auto status = [&] { return effects.page->findChild<QLabel *>(QStringLiteral("liveStatus"))->text(); };
        const auto quiet = [&] { return status().contains(QLatin1String(theme::MUTED)) && !status().contains(QStringLiteral("·")); };
        QString notice;
        QObject::connect(&controller, &ReactiveLighting::failed, &page, [&](const QString &message) { notice = message; });
        effects.choose("Audio reactive");
        check(waitFor([&] { return QFile::exists(framePath); }), "the effect runs");

        // In silence the calm picture stands and nothing more is drawn; sound and a choice bring the effect back.
        const auto drawn = [&] {
            QFile frame(framePath);
            return frame.open(QIODevice::ReadOnly) ? frame.readAll() : QByteArray();
        };
        waitFor([] { return false; }, 300);
        const auto calm = drawn();
        check(QFile::remove(framePath), "reset the frame marker in silence");
        waitFor([] { return false; }, 300);
        check(!QFile::exists(framePath) && effects.current() == "Audio reactive", "a silent effect rests");
        effects.choose("Volcano");
        check(waitFor([&] { return QFile::exists(framePath); }), "a choice wakes a resting effect");
        effects.choose("Audio reactive");
        check(waitFor([&] { return drawn() == calm; }), "and it rests again");
        QFile loud(testDirectory + "/parec-loud");
        check(loud.open(QIODevice::WriteOnly), "something plays");
        loud.close();
        check(waitFor([&] { return !drawn().isEmpty() && drawn() != calm; }), "sound wakes a resting effect");
        check(loud.remove(), "the sound ends");

        // The microphone only when it is chosen, on the running stream and without ending it.
        auto *input = effects.page->findChild<QComboBox *>(QStringLiteral("soundInput"));
        const auto listensTo = [&](const QByteArray &device) {
            QFile file(testDirectory + "/parec-device");
            return file.open(QIODevice::ReadOnly) && file.readAll() == "--device=@" + device + "@";
        };
        check(input && input->currentIndex() == 0 && listensTo("DEFAULT_MONITOR"), "the sound of the computer is the default");
        input->setCurrentIndex(1);
        Q_EMIT input->activated(1);
        check(waitFor([&] { return listensTo("DEFAULT_SOURCE"); }) && waitFor([&] { return status().contains("microphone"); }),
              "the microphone is heard, and the page says so");
        auto *sync = effects.page->findChild<QPushButton *>(QStringLiteral("liveSync"));
        check(sync && !sync->isEnabled(), "the setting of the output has no say over the microphone");
        input->setCurrentIndex(0);
        Q_EMIT input->activated(0);
        check(waitFor([&] { return listensTo("DEFAULT_MONITOR"); }) && waitFor([&] { return !status().contains("microphone"); }), "and it is closed again");
        check(sync->isEnabled(), "the output can be set again");
        check(!QFile::exists(eofPath) && effects.current() == "Audio reactive" && notice.isEmpty(), "the stream went on all the time");

        QFile crash(testDirectory + "/parec-crash");
        check(crash.open(QIODevice::WriteOnly), "end the audio monitor");
        crash.close();
        check(waitFor([&] { return QFile::exists(eofPath) && effects.current() == "Off"; }), "the effect stops without its sound source");
        check(status().contains("Trying again") && off->isEnabled(), "the lost source is tried again, and can be turned off");
        check(QFile::remove(framePath) && QFile::remove(eofPath), "reset markers before the retry");
        check(waitFor([&] { return QFile::exists(framePath); }) && effects.current() == "Audio reactive" && notice.isEmpty(),
              "the effect comes back after the sound server restarted");

        check(QFile::remove(framePath), "reset the frame marker before the wake");
        QMetaObject::invokeMethod(&controller, "prepareForSleep", Q_ARG(bool, true));
        check(effects.current() == "Audio reactive", "going to sleep changes nothing");
        QMetaObject::invokeMethod(&controller, "prepareForSleep", Q_ARG(bool, false));
        check(waitFor([&] { return QFile::exists(eofPath); }), "the stream from before the sleep ends");
        check(waitFor([&] { return QFile::exists(framePath) && effects.current() == "Audio reactive"; }, 10000) && notice.isEmpty(),
              "the effect starts anew after a wake");

        // Off while the old helper is still ending a switch.
        for (auto *b : resource->findChildren<QPushButton *>())
            if (b->property("rrRun").toString() == "start") Q_EMIT b->clicked();
        check(status().contains("Switching to"), "the switch waits for the old stream");
        effects.choose("Off");
        check(!status().contains("Switching to"), "Off drops the switch's message");
        check(waitFor([&] { return quiet(); }), "an effect turned off during a switch leaves a quiet status");

        // Off while the capture support is checked.
        qputenv("XDG_SESSION_TYPE", "wayland");
        script("gst-launch-1.0", "#!/bin/sh\nexit 0\n");
        script("gst-inspect-1.0", "#!/bin/sh\nsleep 0.5\nexit 0\n");
        effects.choose("Screen color sync");
        check(status().contains("Checking screen capture") && status().contains(QLatin1String(theme::WARN)) && off->isEnabled()
                  && effects.current() == "Screen color sync", "the capture check is shown as a start that can be turned off");
        effects.choose("Off");
        check(quiet() && effects.current() == "Off", "Off ends the capture check quietly");
        waitFor([] { return false; }, 800);
        check(quiet() && effects.current() == "Off" && !off->isEnabled(), "the late answer starts nothing");
        qputenv("XDG_SESSION_TYPE", "x11");
    }
}
