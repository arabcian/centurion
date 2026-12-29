#include "../src/resourcereactive.h"
#include "../src/lampcanvas.h"
#include "../src/lightingaccess.h"
#include "../src/privileged.h"
#include "../src/theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QTranslator>
#include "lamplayout319.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QToolButton>
#include <cstdlib>
#include <iostream>

// Administrator authorization always succeeds here; Resource Reactive never reaches a helper itself.
namespace privileged {
QString helperPath(const QString &name) { return name; }
QString pkexecPath() { return QStringLiteral("pkexec"); }
QString Result::message() const { return error; }
void runUntilExit(const QString &, const QJsonObject &, QObject *context, Callback callback, int,
                  std::function<void()>, std::uint64_t) {
    QMetaObject::invokeMethod(context, [callback] { callback({true, {{"ok", true}}, {}}); }, Qt::QueuedConnection);
}
}

static QMutex readingsLock;
static std::optional<double> cpuTemperature;
namespace sysinfo {
QList<TemperatureSensor> temperatureSensors() {
    const QMutexLocker lock(&readingsLock);
    return {{"pci/k10temp/temp1", "k10temp", "Tctl", cpuTemperature}};
}
BatteryState batteryState() { return {}; }
}
static void setTemperature(std::optional<double> celsius) {
    const QMutexLocker lock(&readingsLock);
    cpuTemperature = celsius;
}

static void check(bool ok, const char *message) {
    if (ok) return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

using namespace resourcereactive;

// The number row 1–4 over Q W E R (lamps 0–3 and 4–7).
constexpr int One = 0x1e, Two = 0x1f, Three = 0x20, Q = 0x14, W = 0x1a, E = 0x08;
static QJsonObject keyboard() {
    QJsonArray map;
    constexpr int pitch = 19000;
    const int numbers[] = {One, Two, Three, 0x21}, letters[] = {Q, W, E, 0x15};
    for (int i = 0; i < 4; ++i) map.append(QJsonArray{i, i * pitch, 0, numbers[i]});
    for (int i = 0; i < 4; ++i) map.append(QJsonArray{4 + i, int((i + 0.5) * pitch), pitch, letters[i]});
    return {{"lamps", 8}, {"layout", map}, {"min_update_us", 32000}};
}

static QByteArray encoded(QRgb color) {
    QByteArray one("000000\n");
    lighting::overlay(one, {{0, color}});
    return one.left(6);
}

static QByteArray lampAt(const QByteArray &frame, int lamp) { return frame.mid(lamp * 6, 6); }

// Composes frames like the live stream does until `done` holds (readings arrive every 500 ms).
static QByteArray run(ResourceReactive &rr, const std::function<bool(const QByteArray &)> &done, int limit = 4000) {
    QElapsedTimer timeout;
    timeout.start();
    QByteArray frame;
    do {
        frame = rr.compose();
        QCoreApplication::processEvents();
        QThread::msleep(25);
    } while (!done(frame) && timeout.elapsed() < limit);
    return frame;
}

// Calls `act` with the modal dialog of type T as soon as it is open.
template <typename T> static void whenModal(std::function<void(T *)> act, int tries = 500) {
    QTimer::singleShot(10, qApp, [act, tries] {
        if (auto *dialog = qobject_cast<T *>(QApplication::activeModalWidget())) return act(dialog);
        check(tries > 0, "a modal dialog opens");
        whenModal<T>(act, tries - 1);
    });
}

// Clicks `button`, lets `act` handle the dialog it opens and waits until `act` has run.
static void withDialog(QAbstractButton *button, const std::function<void(QDialog *)> &act) {
    bool done = false;
    whenModal<QDialog>([&](QDialog *dialog) {
        act(dialog);
        done = true;
    });
    button->click();
    QElapsedTimer waited;
    waited.start();
    while (!done && waited.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    check(done, "the dialog was handled");
    QCoreApplication::processEvents();
}

// Picks `color` in the QColorDialog that the button `name` of `dialog` opens.
static void pickColor(QDialog *dialog, const char *name, QRgb color) {
    whenModal<QColorDialog>([color](QColorDialog *picker) {
        picker->setCurrentColor(QColor(color));
        picker->accept();
    });
    dialog->findChild<QPushButton *>(QLatin1String(name))->click();
}

static QRgb pixel(const QLabel *label, int x, int y) { return label->pixmap().toImage().pixel(x, y) | 0xff000000u; }

int main(int argc, char **argv) {
    QApplication app(argc, argv);

    // ── the pieces ──
    check(level(50, 0, 100) == 0.5 && level(-5, 0, 100) == 0 && level(200, 0, 100) == 1 && level(5, 10, 10) == 0,
          "level clamps to 0–1 and survives an empty range");
    check(levelColor(0, false) == qRgb(0x16, 0xc4, 0x5a) && levelColor(1, false) == qRgb(0xe8, 0x26, 0x2e),
          "loads run from green to red");
    check(levelColor(1, true) == qRgb(0x16, 0xc4, 0x5a) && levelColor(0, true) == qRgb(0xe8, 0x26, 0x2e),
          "the battery runs the other way");
    check(blend(qRgb(0, 0, 0), qRgb(200, 100, 50), 0.5) == qRgb(100, 50, 25) && blend(1, 2, 7) == qRgb(0, 0, 2),
          "blend is linear and clamped");

    // ── /proc parsers ──
    {
        using namespace lightingsources;
        const QByteArray meminfo = "MemTotal:       16000000 kB\nMemFree:  1 kB\nMemAvailable:    4000000 kB\nBuffers: 2 kB\n";
        check(memoryPercent(meminfo) == 75.0 && memoryPercent("MemAvailable: 4000000 kB\nMemTotal:\t8000000 kB") == 50.0,
              "memory use from MemTotal and MemAvailable, in any order");
        check(!memoryPercent("MemTotal: 16000000 kB\n") && !memoryPercent("MemTotal: 0 kB\nMemAvailable: 0 kB\n")
                  && !memoryPercent("MemTotal: 100 kB\nMemAvailable: -1 kB\n") && !memoryPercent("MemTotal: x kB\nMemAvailable: 1 kB\n")
                  && !memoryPercent({}) && memoryPercent("MemTotal: 100 kB\nMemAvailable: 200 kB\n") == 0.0,
              "missing, zero, negative or garbled memory fields are no reading; more available than total is 0 %");
        const QByteArray stat = "cpu  100 5 50 800 20 3 2 1 9 0\ncpu0 1 1 1 1 1 1 1 1\nintr 1 2 3\nctxt 7\n";
        const auto cpu = cpuTicks(stat);
        check(cpu.busy == 161 && cpu.total == 981, "busy is everything but idle and iowait; guest is not counted twice");
        check(cpuTicks("cpu0 1 1 1 1 1 1 1 1\ncpu  1 1 1 1 1 1 1 1\n").total == 8 && cpuTicks("cpu  1 2 3 4 5 6 7\n").total == -1
                  && cpuTicks("cpu  1 2 3 -4 5 6 7 8\n").total == -1 && cpuTicks("cpu  1 2 x 4 5 6 7 8\n").total == -1
                  && cpuTicks("intr 1\n").total == -1 && cpuTicks("cpu\t1 1 1 1 1 1 1 1\n").total == -1 && cpuTicks({}).total == -1,
              "only the aggregate \"cpu \" line counts; short, negative or garbled lines are no reading");
        const QByteArray disks = "   8       0 sda 1 2 3 4 5 6 7 8 9 1500 11\n 259 0 nvme0n1 1 2 3 4 5 6 7 8 0 2500 11 12 13 14 15 16 17\n"
                                 "   8       1 sda1 1 2 3 4 5 6 7 8 0 900 11\n   7 0 loop0 1 2 3 4 5 6 7 8 0 -5 11\n 8 16 sdb 1 2\n";
        const auto ticks = busyTicks(disks, {"sda", "nvme0n1", "loop0", "sdb", "sdc"});
        check(ticks.size() == 2 && ticks.value("sda") == 1500 && ticks.value("nvme0n1") == 2500,
              "io_ticks of the listed whole disks; partitions, negative counters and short lines are left out");
        check(busyTicks(disks, {}).isEmpty() && busyTicks({}, {"sda"}).isEmpty(), "nothing listed, nothing read");
    }

    // ── GPU sources ──
    check(lightingsources::percentSource("gpu/0000:01:00.0/busy") && lightingsources::percentSource("gpu/0000:01:00.0/vram")
              && !lightingsources::percentSource("gpu/0000:01:00.0/temp"),
          "GPU load and VRAM use are percentages, the GPU temperature is in °C");
    check(indicator("gpu/0000:01:00.0/temp") == Indicator{"gpu/0000:01:00.0/temp", 40, 90, {}}
              && indicator("gpu/0000:01:00.0/vram") == Indicator{"gpu/0000:01:00.0/vram", 0, 100, {}},
          "a GPU temperature starts at 40–90 °C, VRAM use at 0–100 %");
    check(fromJson(QJsonDocument::fromJson(R"({"indicators":[{"id":"gpu/0000:01:00.0/temp","low":30,"high":105}]})").object())
                  .indicators.value(0) == Indicator{"gpu/0000:01:00.0/temp", 30, 105, {}},
          "a GPU temperature keeps a range above 100");
    check(lightingsources::percentOf(2, 8) == 25.0 && lightingsources::percentOf(9, 8) == 100.0
              && !lightingsources::percentOf(1, 0) && !lightingsources::percentOf(-1, 8),
          "percentOf clamps and refuses a missing total");
    {
        // NVML: a failed open is not final. The fake library fails init while the variable is set.
        const char *slot = "0000:01:00.0";
        qputenv("CENTURION_FAKE_NVML_FAIL", "1");
        lightingsources::Nvml nvml;
        check(!nvml.read(slot) && nvml.needsClose(), "a failed NVML open is reported and still needs a close");
        qunsetenv("CENTURION_FAKE_NVML_FAIL");
        check(!nvml.read(slot), "within the retry interval a failed open is not tried again");
        // Sampling paused: the close clears the failure, and the next demand reaches the device.
        nvml.closeIf(nvml.session());
        const auto resumed = nvml.read(slot);
        check(resumed && resumed->busy == 42.0 && resumed->temp == 61.0, "after the pause NVML is opened again");
        // A close queued before sampling resumed does not end the session in use.
        const quint64 queued = nvml.session();
        check(nvml.read(slot).has_value(), "NVML reads while open");
        nvml.closeIf(queued);
        check(nvml.needsClose(), "a stale close leaves the new session open");
    }
    {
        // Uninterrupted demand: the failure is retried after the interval.
        qputenv("CENTURION_FAKE_NVML_FAIL", "1");
        const char *slot = "0000:01:00.0";
        lightingsources::Nvml retrying(0);
        check(!retrying.read(slot), "the first open fails");
        qunsetenv("CENTURION_FAKE_NVML_FAIL");
        check(retrying.read(slot).has_value(), "a continuing demand retries a failed open after the interval");
    }
    check(lightingsources::dgpuOnly({"nvidia"}) && lightingsources::dgpuOnly({"nvidia", "nvidia"}),
          "only the NVIDIA driver runs a display: dGPU mode");
    check(!lightingsources::dgpuOnly({"amdgpu", "nvidia"}) && !lightingsources::dgpuOnly({"i915", "nvidia"})
              && !lightingsources::dgpuOnly({"amdgpu"}) && !lightingsources::dgpuOnly({"nouveau"}) && !lightingsources::dgpuOnly({}),
          "an integrated GPU with a driver, nouveau or no GPU: not dGPU mode");

    const auto parsed = fromJson(QJsonDocument::fromJson(R"({"preset":"instant","background":"#102030","indicators":[
        {"id":"cpu/usage","low":10,"high":90,"keys":[30,31,31,0,-4,-2000]},
        {"id":"memory/usage","low":50,"high":20,"keys":[31,20]},
        {"id":"cpu/usage","keys":[40]},
        {"id":"","keys":[41]},
        {"id":"pci/k10temp/temp1","low":30,"high":95,"keys":[]}]})").object());
    check(!parsed.smooth && parsed.background == qRgb(0x10, 0x20, 0x30), "preset and background load");
    check(parsed.indicators.size() == 3, "a repeated or unnamed source is dropped");
    check(parsed.indicators[0] == Indicator{"cpu/usage", 10, 90, {30, 31, -4}},
          "keys are deduplicated, invalid ones dropped; a lamp of a keyboard without key usages stays");
    check(parsed.indicators[1] == Indicator{"memory/usage", 0, 100, {20}},
          "an inverted range falls back to the default; a shared key stays with the first indicator");
    check(parsed.indicators[2] == Indicator{"pci/k10temp/temp1", 30, 95, {}}, "temperatures keep their range");
    check(fromJson(toJson(parsed)) == parsed, "settings survive a round trip");
    check(fromJson({}).smooth && fromJson({}).background == qRgb(255, 255, 255) && fromJson({}).indicators.isEmpty(),
          "empty settings: smooth, white, no indicators");

    const auto migrated = migrate(QJsonDocument::fromJson(R"({"preset":"smooth","battery":true,"battery_keys":[98,30],
        "sensors":[{"id":"pci/k10temp/temp1","low":45,"high":85,"resource_keys":[30,31]},{"id":"pci/nvme/temp1"}]})").object());
    check(migrated && migrated->smooth && migrated->indicators.size() == 2
              && migrated->indicators[0] == Indicator{"pci/k10temp/temp1", 45, 85, {30, 31}}
              && migrated->indicators[1] == Indicator{"battery/charge", 0, 100, {98}},
          "the first version's keys are taken over, each key kept once");
    check(!migrate(QJsonDocument::fromJson(R"({"battery":false,"battery_keys":[98]})").object()),
          "nothing to take over from a hidden battery or a graph without keys");
    const Config standard = defaults();
    check(standard.indicators.size() == 2 && standard.indicators[0].id == "cpu/usage" && standard.indicators[0].keys.size() == 10
              && standard.indicators[1].id == "memory/usage" && standard.indicators[1].keys.size() == 10,
          "defaults: CPU load on the number row, memory use on Q–P");

    const auto layout = lighting::streamLayout(keyboard());
    const auto caps = lampcanvas::keys(layout);
    check(caps.size() == 8, "one cap per key");
    check(fillOrder(caps, {Two, One, W, Q}) == QList<QVector<int>>{{4}, {5}, {0}, {1}},
          "gauges fill the bottom row first, left to right");
    check(fillOrder(caps, {0x99}).isEmpty(), "unknown keys are skipped");
    check(fillOrder(caps, {Two, One, Three, W, Q}, true) == QList<QVector<int>>{{4, 5}, {1}, {0, 2}},
          "from the middle each row fills to both sides");

    {
        // The light strips: each a choice of its own, showing the whole gauge from left to right.
        const int Rear = lampcanvas::RearStrip, Front = lampcanvas::FrontStrip;
        const auto real = lighting::streamLayout(lamps319());
        const auto realCaps = lampcanvas::keys(real);
        const auto lights = lampcanvas::strips(real, realCaps);
        const auto rear = lampcanvas::lightIds(Rear), front = lampcanvas::lightIds(Front);
        check(rear.size() == 18 && front.size() == 6
                  && std::none_of(realCaps.cbegin(), realCaps.cend(), [&](const auto &c) { return rear.contains(c.id) || front.contains(c.id); }),
              "18 and 6 lights, and no key has the id of one");
        QList<QVector<int>> alone;
        const auto lampsIn = [&](const QList<QVector<int>> &order, lighting::LampRole role) {
            QSet<int> lamps;
            for (const auto &part : order)
                for (int lamp : part)
                    if (real.role(lamp) == role) lamps.insert(lamp);
            return lamps.size();
        };
        addStrips(alone, lights, rear);
        check(alone.size() == 18 && lampsIn(alone, lighting::LampRole::Rear) == 142, "a strip on its own fills light by light");
        for (int i = 1; i < alone.size(); ++i)
            for (int before : alone[i - 1])
                for (int after : alone[i]) check(real.lamps[before].x() < real.lamps[after].x(), "from left to right");
        auto both = fillOrder(realCaps, {One, Two, Three, Q});
        addStrips(both, lights, front);
        check(both.size() == 4 && lampsIn(both, lighting::LampRole::Front) == 56, "beside keys a strip fills in their steps");
        QList<QVector<int>> some;
        addStrips(some, lights, {rear[3], rear[5], front[2]});
        check(some.size() == 2 && lampsIn(some, lighting::LampRole::Rear) < 142 / 6 && lampsIn(some, lighting::LampRole::Front) < 56 / 4, "single lights make a gauge too");
        QList<QVector<int>> middle;
        addStrips(middle, lights, rear + front, true);
        check(middle.size() == 9 && lampsIn(middle, lighting::LampRole::Rear) == 142 && lampsIn(middle, lighting::LampRole::Front) == 56, "from the middle: nine steps");
        double inner = 0;
        for (int lamp : middle.first()) inner = std::max(inner, std::abs(real.lamps[lamp].x() - 0.5));
        check(inner < 0.08, "the first step lies in the middle");
        QList<QVector<int>> none;
        addStrips(none, lampcanvas::strips(layout, caps), rear + front);
        check(none.isEmpty(), "a keyboard without strips ignores them");
        const auto shared = fromJson(QJsonDocument::fromJson(
            R"({"indicators":[{"id":"cpu/usage","keys":[256,30]},{"id":"memory/usage","keys":[256,512,768]}]})").object());
        check(shared.indicators[0].keys == rear + QList<int>{One} && shared.indicators[1].keys == front,
              "a strip an older version saved becomes its lights, each with one indicator");
        check(fromJson(QJsonDocument::fromJson(R"({"indicators":[{"id":"cpu/usage","keys":[1179904,1245440,459264,0]}]})").object()).indicators[0].keys
                  == QList<int>{rear[17]}, "lights the strips do not have are dropped");
        check(fromJson(toJson(shared)) == shared, "and read back");
    }

    const QRgb white = qRgb(255, 255, 255), idle = idleColor(lampcanvas::identity(0).rgb());
    auto colors = paint(layout, {{{4}, {5}, {0}, {1}}}, {2.5}, {false}, white);
    check(colors[4] == levelColor(0.125, false) && colors[5] == levelColor(0.375, false), "filled keys take their place's colour");
    check(colors[0] == blend(idle, levelColor(0.625, false), 0.5), "the key the level ends in is filled in part");
    check(colors[1] == idle && colors[2] == white && colors[7] == white, "the rest of the gauge idles, other keys keep the background");
    colors = paint(layout, {{{4}}}, {0.3}, {false}, white);
    check(colors[4] == blend(idle, levelColor(0.3, false), 0.3), "a lone key shows the level's colour");
    colors = paint(layout, {{{4}, {5}, {0}, {1}}}, {3.0}, {true}, white);
    check(colors[4] == levelColor(0.75, true) && colors[0] == levelColor(0.75, true) && colors[1] == idleColor(lampcanvas::identity(0).rgb()),
          "the battery's keys all show the charge colour");
    colors = paint(layout, {{{4}, {5}}}, {std::nullopt}, {false}, white);
    check(colors[4] == idle && colors[5] == idle, "without a reading the gauge only shows where it is");

    // ── styles: palettes ──
    // Channels of 0 and 200 so a blend half way is exact whatever the rounding of t.
    const QRgb black = qRgb(0, 0, 0), red = qRgb(200, 0, 0), green = qRgb(0, 200, 0), blue = qRgb(0, 0, 200);
    {
        Style two;
        two.colors = {black, white};
        check(scaleColor(0, false, two) == black && scaleColor(1, false, two) == white, "two colours: the ends are the colours");
        check(scaleColor(0.5, false, two) == qRgb(0x80, 0x80, 0x80), "black to white: 50 % is #808080");
        check(scaleColor(-0.5, false, two) == black && scaleColor(1.5, false, two) == white, "two colours clamp outside 0–1");
        Style three;
        three.colors = {red, green, blue};
        for (int mid : {1, 25, 50, 75, 99}) {
            three.midpoint = mid;
            const double m = mid / 100.0;
            check(scaleColor(0, false, three) == red && scaleColor(m, false, three) == green && scaleColor(1, false, three) == blue,
                  "three colours: low, middle at the midpoint, high");
            check(scaleColor(m / 2, false, three) == blend(red, green, 0.5)
                      && scaleColor((1 + m) / 2, false, three) == blend(green, blue, 0.5),
                  "three colours: each half is its own linear ramp, also for an asymmetric midpoint");
            check(scaleColor(m * 0.75, false, three) == blend(red, green, 0.75)
                      && scaleColor(m + (1 - m) * 0.25, false, three) == blend(green, blue, 0.25),
                  "three colours: the halves meet at the midpoint, not at 50 %");
            check(scaleColor(-1, false, three) == red && scaleColor(2, false, three) == blue, "three colours clamp outside 0–1");
        }
        three.midpoint = 0;
        check(scaleColor(0, false, three) == red && scaleColor(0.01, false, three) == green, "a midpoint below 1 % counts as 1 %");
        three.midpoint = 100;
        check(scaleColor(1, false, three) == blue && scaleColor(0.99, false, three) == green, "a midpoint above 99 % counts as 99 %");
        check(scaleColor(0, true, Style{}) == levelColor(0, true) && scaleColor(1, true, Style{}) == levelColor(1, true)
                  && scaleColor(0, true, Style{}) == levelColor(1, false),
              "classic battery: red when empty, green when full");
        Style battery;
        battery.colors = {black, white};
        check(scaleColor(0, true, battery) == black && scaleColor(1, true, battery) == white,
              "a custom battery palette keeps the user's order");
    }

    // ── styles: how keys fill ──
    {
        const QList<QList<QVector<int>>> four{{{4}, {5}, {0}, {1}}};
        const auto styled = [](resourcereactive::Display display, QList<QRgb> palette = {}, int idlePercent = 30) {
            Indicator i = indicator(QStringLiteral("cpu/usage"));
            i.style.display = display;
            i.style.colors = palette;
            i.style.idle = idlePercent;
            return i;
        };
        colors = paint(layout, four, {2.5}, {false}, white, {styled(resourcereactive::Display::Automatic)});
        check(colors[4] == levelColor(0.125, false) && colors[5] == levelColor(0.375, false)
                  && colors[0] == blend(idle, levelColor(0.625, false), 0.5) && colors[1] == idle,
              "Automatic, classic: the default meter");
        colors = paint(layout, four, {2.0}, {false}, white, {styled(resourcereactive::Display::Automatic, {black, white})});
        check(colors[4] == qRgb(0x80, 0x80, 0x80) && colors[5] == qRgb(0x80, 0x80, 0x80) && colors[0] == idle,
              "Automatic, custom palette: the filled keys show the current colour");
        colors = paint(layout, four, {4.0}, {false}, white, {styled(resourcereactive::Display::Scale, {black, white})});
        check(colors[4] == black && colors[5] == scaleColor(1.0 / 3, false, Style{{black, white}}) && colors[1] == white,
              "Scale, custom palette: each step has its place, both ends included");
        colors = paint(layout, four, {4.0}, {true}, white, {styled(resourcereactive::Display::Scale)});
        check(colors[4] == levelColor(0.125, true) && colors[1] == levelColor(0.875, true) && qRed(colors[4]) > qGreen(colors[4])
                  && qGreen(colors[1]) > qRed(colors[1]),
              "Scale, classic battery: red at the first key, green at the last");
        colors = paint(layout, four, {4.0}, {true}, white, {styled(resourcereactive::Display::Automatic)});
        check(colors[4] == levelColor(1, true) && colors[1] == levelColor(1, true), "Automatic battery: the charge colour");
        colors = paint(layout, four, {2.5}, {false}, white, {styled(resourcereactive::Display::LiveBar)});
        check(colors[4] == levelColor(2.5 / 4, false) && colors[5] == levelColor(2.5 / 4, false)
                  && colors[0] == blend(idle, levelColor(2.5 / 4, false), 0.5) && colors[1] == idle,
              "LiveBar: a bar in the current colour, the last key filled in part");
        colors = paint(layout, four, {1.0}, {false}, white, {styled(resourcereactive::Display::Solid)});
        check(colors[4] == levelColor(0.25, false) && colors[1] == levelColor(0.25, false), "Solid: every key in the current colour");
        colors = paint(layout, four, {0.0}, {false}, white, {styled(resourcereactive::Display::Solid)});
        check(colors[4] == levelColor(0, false) && colors[1] == levelColor(0, false), "Solid at 0 % still lights every key");
        colors = paint(layout, four, {7.0}, {false}, white, {styled(resourcereactive::Display::Solid)});
        check(colors[4] == levelColor(1, false) && colors[1] == levelColor(1, false), "Solid above the range: the top colour");
        colors = paint(layout, four, {-2.0}, {false}, white, {styled(resourcereactive::Display::LiveBar)});
        check(colors[4] == idle && colors[1] == idle, "a fill below zero leaves the gauge idle");
        colors = paint(layout, four, {9.0}, {false}, white, {styled(resourcereactive::Display::Scale)});
        check(colors[4] == levelColor(0.125, false) && colors[1] == levelColor(0.875, false), "a fill above the keys fills them all");
        colors = paint(layout, four, {std::nullopt}, {true}, white, {styled(resourcereactive::Display::Solid)});
        check(colors[4] == idle && colors[1] == idle, "Solid without a reading: idle, never an alarm colour");
        for (resourcereactive::Display display : {resourcereactive::Display::Automatic, resourcereactive::Display::Scale, resourcereactive::Display::LiveBar}) {
            colors = paint(layout, {{{4}}}, {0.3}, {false}, white, {styled(display)});
            check(colors[4] == blend(idle, levelColor(0.3, false), 0.3), "a lone key shows the level's colour in every mode");
        }
        const QRgb identity = lampcanvas::identity(0).rgb();
        for (auto [percent, expected] : {std::pair{0, black}, {30, idleColor(identity)}, {100, identity}}) {
            colors = paint(layout, four, {std::nullopt}, {false}, white, {styled(resourcereactive::Display::Automatic, {}, percent)});
            check(colors[4] == expected && colors[1] == expected, "idle brightness 0, 30 and 100 %");
        }
        colors = paint(layout, four, {1.5}, {false}, white, {styled(resourcereactive::Display::LiveBar, {}, 0)});
        check(colors[5] == blend(black, levelColor(1.5 / 4, false), 0.5), "a part filled key blends from the idle brightness");
        // Two gauges: a style belongs to one of them.
        const QList<QList<QVector<int>>> two{{{4}, {5}}, {{0}, {1}}};
        const auto plain = paint(layout, two, {1.0, 1.0}, {false, false}, white, {styled(resourcereactive::Display::Automatic), styled(resourcereactive::Display::Automatic)});
        const auto mixed = paint(layout, two, {1.0, 1.0}, {false, false}, white,
                                 {styled(resourcereactive::Display::Automatic), styled(resourcereactive::Display::Solid, {red, blue}, 0)});
        check(plain[4] == mixed[4] && plain[5] == mixed[5] && mixed[0] != plain[0], "one indicator's style leaves the others alone");
    }

    // ── styles: settings ──
    {
        const auto entry = [](const char *style) {
            return fromJson(QJsonDocument::fromJson(QByteArray(R"({"indicators":[{"id":"cpu/usage","keys":[30],"style":)") + style + "}]}")
                                .object())
                .indicators.value(0)
                .style;
        };
        check(entry(R"({"colors":["#zzzzzz","#000000"]})").colors.isEmpty() && entry(R"({"colors":["#000000"]})").colors.isEmpty()
                  && entry(R"({"colors":["#000000","#111111","#222222","#333333"]})").colors.isEmpty()
                  && entry(R"({"colors":"#000000"})").colors.isEmpty() && entry(R"({"colors":[1,2]})").colors.isEmpty(),
              "an invalid colour or palette size falls back to the classic palette");
        check(entry(R"({"colors":["#000000","#c80000","#0000c8"]})").colors == QList<QRgb>{black, red, blue},
              "a valid three colour palette loads");
        check(entry(R"({"midpoint":0})").midpoint == 1 && entry(R"({"midpoint":500})").midpoint == 99
                  && entry(R"({"midpoint":"x"})").midpoint == 50,
              "the midpoint is kept in 1–99 %");
        check(entry(R"({"idle":-5})").idle == 0 && entry(R"({"idle":150})").idle == 100 && entry(R"({"idle":null})").idle == 30,
              "idle brightness is kept in 0–100 %");
        check(entry(R"({"display":9})").display == resourcereactive::Display::Automatic && entry(R"({"display":-1})").display == resourcereactive::Display::Automatic
                  && entry(R"({"display":"LiveBar"})").display == resourcereactive::Display::Automatic && entry(R"({"display":3})").display == resourcereactive::Display::Solid,
              "an unknown display mode is Automatic");
        check(entry("5") == Style{} && entry("[]") == Style{} && entry(R"({"reverse":"yes"})") == Style{},
              "a malformed style is the default style");
        const auto legacy = fromJson(QJsonDocument::fromJson(R"({"indicators":[{"id":"cpu/usage","low":5,"high":95,"keys":[30]}]})").object());
        check(legacy.indicators.value(0) == Indicator{"cpu/usage", 5, 95, {30}} && legacy.indicators.value(0).style == Style{},
              "settings from before styles load with the default style");
        check(fromJson(QJsonDocument::fromJson("{\"indicators\":[{\"id\":").object()).indicators.isEmpty(),
              "broken JSON loads nothing and does not crash");
        Config custom = parsed;
        custom.indicators[0].style = {{red, green, blue}, 25, 0, true, resourcereactive::Display::Solid};
        custom.indicators[1].style = {{black, white}, 70, 100, false, resourcereactive::Display::Scale};
        check(fromJson(toJson(custom)) == custom, "styles survive a round trip");
        check(fromJson(QJsonDocument::fromJson(QJsonDocument(toJson(custom)).toJson()).object()) == custom,
              "and a trip through the saved text");
    }

    // ── the effect ──
    QTemporaryDir temp;
    check(temp.isValid(), "create fixture directory");
    qputenv("XDG_CONFIG_HOME", temp.path().toUtf8());
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    check(settings.fileName().startsWith(temp.path()), "settings stay in the fixture directory");
    settings.setValue("lighting/lamp_layout", QJsonDocument(keyboard()).toJson(QJsonDocument::Compact));
    settings.setValue("lighting/sensor_graph", QJsonDocument::fromJson(R"({"preset":"instant","sensors":[
        {"id":"pci/k10temp/temp1","low":40,"high":80,"resource_keys":[20,26,30,31]}]})").toJson(QJsonDocument::Compact));
    settings.sync();
    LightingAccess access;
    access.grant();
    QCoreApplication::processEvents();
    check(access.granted(), "fixture authorization");
    LightingSources sources;
    auto rr = std::make_unique<ResourceReactive>(access, sources);
    check(rr->config().indicators.size() == 1 && rr->config().indicators[0] == Indicator{"pci/k10temp/temp1", 40, 80, {20, 26, 30, 31}}
              && !rr->config().smooth,
          "the first version's settings are taken over");
    settings.sync();
    check(settings.contains("lighting/resource_reactive"), "and saved under Resource Reactive's own key");
    check(rr->layout().lamps.size() == 8, "the saved layout loads");

    setTemperature(60);  // half way: Q and W
    const auto full = [](double place) { return encoded(levelColor(place, false)); };
    QByteArray frame = run(*rr, [&](const QByteArray &f) { return lampAt(f, 4) == full(0.125); });
    check(lampAt(frame, 4) == full(0.125) && lampAt(frame, 5) == full(0.375), "60 °C on 40–80: the bottom row fills");
    check(lampAt(frame, 0) == encoded(idle) && lampAt(frame, 1) == encoded(idle), "the keys above wait in the gauge's tint");
    check(lampAt(frame, 2) == encoded(white) && lampAt(frame, 6) == encoded(white), "every other key shows the background");
    setTemperature(65);
    frame = run(*rr, [&](const QByteArray &f) { return lampAt(f, 0) != encoded(idle); });
    check(lampAt(frame, 0) == encoded(blend(idle, levelColor(0.625, false), 0.5)) && lampAt(frame, 1) == encoded(idle),
          "65 °C: the third key half filled");

    // Smooth: the gauge glides to a new reading instead of jumping.
    rr->setSmooth(true);
    setTemperature(80);
    QElapsedTimer waited;
    waited.start();
    while ((!sources.reading("pci/k10temp/temp1") || sources.reading("pci/k10temp/temp1")->value != 80) && waited.elapsed() < 3000) {
        rr->compose();
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    frame = rr->compose();
    check(lampAt(frame, 1) != full(0.875), "Smooth does not jump to the new reading");
    frame = run(*rr, [&](const QByteArray &f) { return lampAt(f, 1) == full(0.875); }, 8000);
    check(lampAt(frame, 1) == full(0.875), "Smooth reaches it");
    rr->setSmooth(false);

    check(std::abs(resourcereactive::glide(0, 100, 0.4) - 63.2) < 0.1 && std::abs(resourcereactive::glide(100, 0, 1.2) - 36.8) < 0.1,
          "a gauge rises fast and falls slowly");

    // Over the end of its range the gauge breathes, and only well below it stops.
    const auto breathes = [&] {
        QSet<QByteArray> seen;
        run(*rr, [&](const QByteArray &f) { seen.insert(lampAt(f, 1)); return false; }, 1500);
        return seen.size() > 5;
    };
    const auto settle = [&](int temperature) {
        setTemperature(temperature);
        run(*rr, [&](const QByteArray &) { return sources.reading("pci/k10temp/temp1")->value == temperature; });
    };
    check(!breathes(), "a gauge at the end of its range is steady");
    settle(85);
    check(breathes(), "a gauge over the end of its range breathes");
    settle(79);
    check(breathes(), "and keeps breathing just below it");
    settle(77);
    check(!breathes(), "until it is 5 % below");
    for (double second = 0; second < 4; second += 0.1)
        check(resourcereactive::breath(second) >= 0.6 && resourcereactive::breath(second) <= 1, "the breath stays between 0.6 and 1");
    settle(80);

    // Lost data: the gauge goes back to its tint.
    setTemperature(std::nullopt);
    frame = run(*rr, [&](const QByteArray &f) { return lampAt(f, 4) == encoded(idle); }, 6000);
    check(lampAt(frame, 4) == encoded(idle) && lampAt(frame, 1) == encoded(idle), "a lost reading leaves the gauge idle");
    setTemperature(60);

    // Editing: one owner per key; locked lighting refuses every edit.
    rr->addIndicator("memory/usage");
    check(rr->config().indicators.size() == 2 && rr->selected() == 1, "a new indicator is selected for its keys");
    rr->assign(Q, true);
    check(rr->config().indicators[1].keys == QList<int>{Q} && !rr->config().indicators[0].keys.contains(Q),
          "a key moves to the selected indicator");
    rr->toggleKeys({E, Three});
    check(rr->config().indicators[1].keys == QList<int>{Q, E, Three}, "a group adds its keys");
    rr->toggleKeys({E, Three});
    check(rr->config().indicators[1].keys == QList<int>{Q}, "and takes them away when it has them all");
    rr->setRange("memory/usage", 20, 10);
    rr->setRange("memory/usage", 10, 101);
    check(rr->config().indicators[1].low == 0 && rr->config().indicators[1].high == 100, "invalid ranges are refused");
    rr->setRange("memory/usage", 10, 60);
    check(rr->config().indicators[1].low == 10 && rr->config().indicators[1].high == 60, "a valid range is kept");
    rr->setBackground(qRgba(1, 2, 3, 4));
    check(rr->config().background == qRgb(1, 2, 3), "the background is opaque");
    access.release();
    QCoreApplication::processEvents();
    const Config locked = rr->config();
    rr->assign(W, true);
    rr->removeIndicator("memory/usage");
    rr->setBackground(white);
    check(rr->config() == locked, "edits are refused while keyboard lighting is locked");
    access.grant();
    QCoreApplication::processEvents();

    // The page: cards for the indicators, keys picked on the keyboard.
    {
        QWidget host;
        auto *page = rr->page(&host, new QWidget);
        host.resize(1400, 700);
        host.show();
        QCoreApplication::processEvents();
        auto *canvas = page->findChild<LampCanvas *>(QStringLiteral("rrCanvas"));
        check(canvas && canvas->hasLayout() && canvas->keyCaps().size() == 8, "the keyboard is drawn from the layout");
        check(page->findChildren<QFrame *>(QStringLiteral("rrIndicator")).size() == 2, "one card per indicator");
        // LT-13: a minimized window reads no sensors; opened again it is up to date within a second.
        const auto wait = [](int ms) {
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < ms) {
                QCoreApplication::processEvents();
                QThread::msleep(10);
            }
        };
        const auto readAt = [&] {
            const auto reading = sources.reading(QStringLiteral("cpu/usage"));
            return reading ? reading->at : qint64(-1);
        };
        host.showMinimized();
        wait(1700);  // a demand lasts one second, and a sample may be under way
        const qint64 minimized = readAt();
        wait(1200);
        check(readAt() == minimized, "a minimized window does not keep the sensors sampling");
        host.showNormal();
        wait(1000);
        check(readAt() > minimized, "the page is up to date again within a second of being opened");
        Q_EMIT canvas->keyPressed(W);
        check(rr->config().indicators[1].keys == QList<int>{Q, W}, "clicking a key gives it to the selected indicator");
        Q_EMIT canvas->keyPressed(Q);
        Q_EMIT canvas->keyDragged(W);
        check(rr->config().indicators[1].keys.isEmpty(), "a drag that began on a chosen key takes keys away");
        // LT-07: taking keys away leaves the other indicators' keys alone.
        const QList<int> others = rr->config().indicators[0].keys;
        check(!others.isEmpty(), "fixture: the other indicator has keys");
        Q_EMIT canvas->keyPressed(Q);
        Q_EMIT canvas->keyPressed(Q);
        for (int key : others) Q_EMIT canvas->keyDragged(key);
        check(rr->config().indicators[0].keys == others && rr->config().indicators[1].keys.isEmpty(),
              "a drag that takes keys away passes over the keys of other indicators");
        // LT-08: the chosen indicator stays chosen when one before it is removed.
        rr->addIndicator("cpu/usage");
        rr->addIndicator("gpu/usage");
        rr->select(2);
        const QString chosen = rr->config().indicators[2].id;
        rr->removeIndicator("memory/usage");
        check(rr->config().indicators[rr->selected()].id == chosen, "removing an indicator keeps the chosen one");
        rr->removeIndicator("cpu/usage");
        rr->removeIndicator("gpu/usage");
        rr->addIndicator("memory/usage");
        page->findChild<QToolButton *>(QStringLiteral("remove:memory/usage"))->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        check(rr->config().indicators.size() == 1 && page->findChildren<QFrame *>(QStringLiteral("rrIndicator")).size() == 1,
              "removing an indicator removes its card");
    }

    // The strips on the page: buttons only where the keyboard has them, chosen on the drawing or by button.
    {
        const Config before = rr->config();
        QWidget host;
        auto *page = rr->page(&host, new QWidget);
        host.resize(1400, 700);
        host.show();
        QCoreApplication::processEvents();
        auto *rear = page->findChild<QPushButton *>(QStringLiteral("rrRearStrip"));
        auto *front = page->findChild<QPushButton *>(QStringLiteral("rrFrontStrip"));
        check(rear->isHidden() && front->isHidden(), "no strip buttons on a keyboard without strips");
        rr->setLayout(lighting::streamLayout(lamps319()));
        QCoreApplication::processEvents();
        check(!rear->isHidden() && !front->isHidden(), "strip buttons on a keyboard with strips");
        rear->click();
        check(rr->config().indicators[0].keys.contains(lampcanvas::lightId(lampcanvas::RearStrip, 17)), "the button gives the strip's lights to the selected indicator");
        Q_EMIT page->findChild<LampCanvas *>(QStringLiteral("rrCanvas"))->keyPressed(lampcanvas::lightId(lampcanvas::FrontStrip, 2));
        const auto *count = page->findChild<QLabel *>(QStringLiteral("count"));
        check(count->text().contains(QStringLiteral("19 light")) && count->toolTip().contains(QStringLiteral("Rear strip: 18 of 18"))
                  && count->toolTip().contains(QStringLiteral("Front strip: 1 of 6")), "the card counts the lights");
        rear->click();
        front->click();
        front->click();
        check(rr->config() == before, "and takes them away again");
        rr->setLayout(lighting::streamLayout(keyboard()));
    }

    // ── the Colours and fill dialog ──
    {
        const QString temp = QStringLiteral("pci/k10temp/temp1");
        rr->select(0);
        rr->assign(Q, true);
        rr->assign(W, true);  // the temperature on Q W 1 2: lamps 4 5 0 1 in fill order
        rr->addIndicator("memory/usage");
        rr->assign(E, true);
        rr->select(0);
        check(rr->config().indicators.size() == 2 && rr->config().indicators[0].keys.size() == 4, "fixture: two gauges");
        const Style memoryStyle = rr->config().indicators[1].style;
        QWidget host;
        auto *page = rr->page(&host, new QWidget);
        host.resize(1400, 800);
        host.show();
        QCoreApplication::processEvents();
        auto *button = page->findChild<QPushButton *>(QStringLiteral("style:") + temp);
        check(button && button->isEnabled(), "every card has a Colours and fill button");

        const Style chosen{{red, green, blue}, 25, 0, true, resourcereactive::Display::Scale};
        QList<QRgb> simulated;
        withDialog(button, [&](QDialog *d) {
            check(d->windowTitle().startsWith(QStringLiteral("Colours and fill")), "the dialog names its indicator");
            auto *palette = d->findChild<QComboBox *>(QStringLiteral("rrPalette"));
            auto *display = d->findChild<QComboBox *>(QStringLiteral("rrDisplay"));
            auto *midpoint = d->findChild<QSpinBox *>(QStringLiteral("rrMidpoint"));
            auto *idleBox = d->findChild<QSpinBox *>(QStringLiteral("rrIdle"));
            auto *reverse = d->findChild<QCheckBox *>(QStringLiteral("rrReverse"));
            auto *sample = d->findChild<QSlider *>(QStringLiteral("rrSample"));
            const auto swatch = [d](int i) { return d->findChild<QPushButton *>(QStringLiteral("rrColor%1").arg(i)); };
            check(palette->currentIndex() == 0 && display->currentIndex() == 0 && midpoint->value() == 50 && idleBox->value() == 30
                      && !reverse->isChecked(),
                  "the dialog opens on the indicator's style");
            check(!swatch(0)->isVisible() && !swatch(2)->isVisible() && !midpoint->isEnabled(), "the classic palette has no colour buttons");
            palette->setCurrentIndex(1);
            check(swatch(0)->isVisible() && !swatch(1)->isVisible() && swatch(2)->isVisible() && !midpoint->isEnabled(),
                  "two colours: low and high");
            palette->setCurrentIndex(2);
            check(swatch(1)->isVisible() && midpoint->isEnabled(), "three colours: a middle colour and its position");
            pickColor(d, "rrColor0", red);
            pickColor(d, "rrColor1", green);
            pickColor(d, "rrColor2", blue);
            check(swatch(0)->toolTip() == QColor(red).name() && swatch(1)->toolTip() == QColor(green).name()
                      && swatch(2)->toolTip() == QColor(blue).name(),
                  "colours chosen in QColorDialog are taken");
            midpoint->setValue(25);
            check(d->findChild<QLabel *>(QStringLiteral("rrMiddleValue"))->text() == QStringLiteral("50 °C"),
                  "the middle position is shown in the sensor's unit (25 % of 40–80 °C)");
            const auto *ramp = d->findChild<QLabel *>(QStringLiteral("rrRamp"));
            check(pixel(ramp, 0, 8) == red && pixel(ramp, 75, 8) == green && pixel(ramp, 300, 8) == blue,
                  "the ramp shows the palette with the middle colour at its position");
            display->setCurrentIndex(3);
            check(!reverse->isEnabled(), "all keys in one colour have no order to reverse");
            display->setCurrentIndex(1);
            check(reverse->isEnabled(), "a meter can be reversed");
            palette->setCurrentIndex(1);
            palette->setCurrentIndex(2);
            check(swatch(1)->toolTip() == QColor(green).name(), "switching palettes keeps the chosen colours");
            idleBox->setValue(0);
            reverse->setChecked(true);
            sample->setValue(50);
            check(d->findChild<QLabel *>(QStringLiteral("rrSampleValue"))->text()
                      == QStringLiteral("60 °C · ") + QColor(scaleColor(0.5, false, chosen)).name(),
                  "the preview shows the reading and its colour");
            // The simulated keys: what paint() gives four keys at 50 %, drawn right to left when reversed.
            Indicator styled = indicator(temp);
            styled.style = chosen;
            const auto expected = paint(layout, {{{0}, {1}, {2}, {3}}}, {2.0}, {false}, white, {styled});
            const auto *keys = d->findChild<QLabel *>(QStringLiteral("rrKeys"));
            for (int k = 0; k < 4; ++k) simulated.append(pixel(keys, (3 - k) * 150 + 75, 18));
            for (int k = 0; k < 4; ++k) check(simulated[k] == expected[k], "the simulated keys use the frame's colours");
            d->accept();
        });
        check(rr->config().indicators[0].style == chosen, "OK saves the style");
        check(rr->config().indicators[1].style == memoryStyle, "the other indicator keeps its style");
        // Reversed: the fill starts at 2 (lamp 1) and ends at Q (lamp 4). 60 °C on 40–80 °C is the preview's 50 %.
        const int lamps[] = {1, 0, 5, 4};
        QByteArray frame = run(*rr, [&](const QByteArray &f) { return lampAt(f, 1) == encoded(simulated[0]); });
        for (int k = 0; k < 4; ++k) check(lampAt(frame, lamps[k]) == encoded(simulated[k]), "the keyboard shows what the preview showed");
        {
            // The card's gauge fills from the right when reversed.
            auto *gauge = page->findChild<QWidget *>(QStringLiteral("gauge"));
            QCoreApplication::processEvents();
            const QImage bar = gauge->grab().toImage();
            check(bar.pixelColor(bar.width() / 4, bar.height() / 2) == QColor(QString::fromLatin1(theme::WELL))
                      && bar.pixelColor(bar.width() * 3 / 4, bar.height() / 2) != QColor(QString::fromLatin1(theme::WELL)),
                  "a reversed gauge fills from the right");
        }

        withDialog(button, [&](QDialog *d) {
            d->findChild<QComboBox *>(QStringLiteral("rrPalette"))->setCurrentIndex(0);
            d->findChild<QSpinBox *>(QStringLiteral("rrIdle"))->setValue(77);
            d->reject();
        });
        check(rr->config().indicators[0].style == chosen, "Cancel keeps the style");

        withDialog(button, [&](QDialog *d) {
            d->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::RestoreDefaults)->click();
            check(d->findChild<QComboBox *>(QStringLiteral("rrPalette"))->currentIndex() == 0
                      && d->findChild<QComboBox *>(QStringLiteral("rrDisplay"))->currentIndex() == 0
                      && d->findChild<QSpinBox *>(QStringLiteral("rrIdle"))->value() == 30
                      && d->findChild<QSpinBox *>(QStringLiteral("rrMidpoint"))->value() == 50
                      && !d->findChild<QCheckBox *>(QStringLiteral("rrReverse"))->isChecked(),
                  "Restore Defaults puts the default style in the controls");
            d->accept();
        });
        check(rr->config().indicators[0].style == Style{}, "and OK saves it");

        // New readings while the dialog is open refresh the page under it.
        withDialog(button, [&](QDialog *d) {
            setTemperature(70);
            run(*rr, [&](const QByteArray &) {
                return sources.reading(temp) && sources.reading(temp)->value == 70;
            });
            check(d->isVisible(), "the dialog stays open while readings arrive");
            d->findChild<QComboBox *>(QStringLiteral("rrPalette"))->setCurrentIndex(1);
            d->findChild<QComboBox *>(QStringLiteral("rrDisplay"))->setCurrentIndex(2);
            d->accept();
        });
        check(rr->config().indicators[0].style.colors.size() == 2 && rr->config().indicators[0].style.display == resourcereactive::Display::LiveBar,
              "and its edit is saved");
        setTemperature(60);

        // Lighting locked while the dialog is open: OK is refused.
        const Config before = rr->config();
        withDialog(button, [&](QDialog *d) {
            d->findChild<QSpinBox *>(QStringLiteral("rrIdle"))->setValue(5);
            access.release();
            QCoreApplication::processEvents();
            check(!d->isVisible(), "locking the lighting closes the dialog: OK could not save");
        });
        check(rr->config() == before, "a style edit is refused while keyboard lighting is locked");
        check(!button->isEnabled(), "and the button is disabled");
        access.grant();
        QCoreApplication::processEvents();
        check(button->isEnabled(), "until the lighting is unlocked");

        // The indicator removed while its dialog is open: nothing comes back, nothing crashes.
        auto *memoryButton = page->findChild<QPushButton *>(QStringLiteral("style:memory/usage"));
        withDialog(memoryButton, [&](QDialog *d) {
            rr->removeIndicator("memory/usage");
            QCoreApplication::processEvents();
            check(!d->isVisible(), "removing the indicator closes its dialog");
        });
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        check(rr->config().indicators.size() == 1 && page->findChildren<QFrame *>(QStringLiteral("rrIndicator")).size() == 1,
              "a style edit does not bring a removed indicator back");
        // Added again, it gets a new card and the default style.
        rr->addIndicator("memory/usage");
        QCoreApplication::processEvents();
        check(page->findChild<QPushButton *>(QStringLiteral("style:memory/usage")) && rr->config().indicators[1].style == Style{},
              "an indicator added again starts with the default style");
        auto *percentLow = page->findChild<QSpinBox *>(QStringLiteral("low:memory/usage"));
        check(percentLow->prefix().isEmpty() && percentLow->suffix() == QStringLiteral(" %")
                  && page->findChild<QSpinBox *>(QStringLiteral("low:") + temp)->suffix() == QStringLiteral(" °C"),
              "English: percentages read 50 %, temperatures °C");
#ifdef CENTURION_TEST_QM
        {
            // Turkish writes the percent sign first: the spin boxes follow the translation of "%1 %".
            QTranslator turkish;
            check(turkish.load(QStringLiteral(CENTURION_TEST_QM)), "load the Turkish translation");
            QCoreApplication::installTranslator(&turkish);
            QWidget trHost;
            auto *trPage = rr->page(&trHost, new QWidget);
            trHost.resize(1400, 800);
            trHost.show();
            QCoreApplication::processEvents();
            auto *low = trPage->findChild<QSpinBox *>(QStringLiteral("low:memory/usage"));
            check(low->prefix() == QStringLiteral("%") && low->suffix().isEmpty() && low->text() == QStringLiteral("%0")
                      && trPage->findChild<QSpinBox *>(QStringLiteral("low:") + temp)->suffix() == QStringLiteral(" °C"),
                  "Turkish range boxes read %0");
            withDialog(trPage->findChild<QPushButton *>(QStringLiteral("style:memory/usage")), [&](QDialog *d) {
                check(d->findChild<QSpinBox *>(QStringLiteral("rrIdle"))->text() == QStringLiteral("%30")
                          && d->findChild<QSpinBox *>(QStringLiteral("rrMidpoint"))->text() == QStringLiteral("%50"),
                      "Turkish dialog boxes read %30 and %50");
                d->reject();
            });
            QCoreApplication::removeTranslator(&turkish);
        }
#endif
    }

    // A relaunch keeps everything; with nothing saved anywhere the defaults are used.
    const Config saved = rr->config();
    rr.reset();
    check(ResourceReactive(access, sources).config() == saved, "settings survive a relaunch");
    check(saved.indicators[0].style.colors.size() == 2 && saved.indicators[0].style.display == resourcereactive::Display::LiveBar,
          "styles included");
    settings.remove("lighting/resource_reactive");
    settings.remove("lighting/sensor_graph");
    settings.sync();
    check(ResourceReactive(access, sources).config() == defaults(), "a first start uses the defaults");
    for (const QByteArray damaged : {QByteArray("{\"indicators\":["), QByteArray("[1,2]"), QByteArray("\x01garbage")}) {
        settings.setValue("lighting/resource_reactive", damaged);
        settings.sync();
        check(ResourceReactive(access, sources).config() == defaults(), "damaged settings start over with the defaults");
        settings.sync();
        check(QJsonDocument::fromJson(settings.value("lighting/resource_reactive").toByteArray()).isObject(),
              "and are replaced by readable ones");
    }
    settings.setValue("lighting/resource_reactive", QByteArray(R"({"indicators":[]})"));
    settings.sync();
    check(ResourceReactive(access, sources).config().indicators.isEmpty(), "an empty list the user chose stays empty");
    std::cout << "resourcereactive: ok\n";
    return 0;
}
