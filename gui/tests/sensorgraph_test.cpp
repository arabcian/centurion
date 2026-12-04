#include "../src/sensorgraph.h"
#include "../src/lightingaccess.h"
#include "../src/privileged.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QComboBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMutex>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QThread>
#include <QToolButton>
#include <QTreeWidget>
#include <cmath>
#include <cstdlib>
#include <iostream>

// Administrator authorization always succeeds here; the graph never reaches a helper itself.
namespace privileged {
QString helperPath(const QString &name) { return name; }
QString Result::message() const { return error; }
void runUntilExit(const QString &, const QJsonObject &, QObject *context, Callback callback, int,
                  std::function<void()>, std::uint64_t) {
    QMetaObject::invokeMethod(context, [callback] { callback({true, {{"ok", true}}, {}}); }, Qt::QueuedConnection);
}
}

static QMutex readingsLock;
static QList<sysinfo::TemperatureSensor> readings;
namespace sysinfo {
QList<TemperatureSensor> temperatureSensors() {
    const QMutexLocker lock(&readingsLock);
    return readings;
}
}
static QMutex batteryLock;
static sysinfo::BatteryState batteryReading;
namespace sysinfo {
BatteryState batteryState() {
    const QMutexLocker lock(&batteryLock);
    return batteryReading;
}
}
static void setBattery(bool present, int capacity, const char *status) {
    const QMutexLocker lock(&batteryLock);
    batteryReading.present = present;
    batteryReading.capacity = capacity;
    batteryReading.status = QString::fromLatin1(status);
}

static void setReadings(std::optional<double> cpu, std::optional<double> gpu, std::optional<double> ssd = 38) {
    const QMutexLocker lock(&readingsLock);
    readings = {{"pci/k10temp/temp1", "k10temp", "Tctl", cpu}, {"pci/amdgpu/temp1", "amdgpu", "edge", gpu},
                {"pci/nvme/temp1", "nvme", "Composite", ssd}};
}

static void check(bool ok, const char *message) {
    if (ok) return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

using namespace sensorgraph;

// Five full rows of twelve keys over a bottom row whose space bar is one lamp six keys wide, and a
// numpad on the right whose + and Enter are tall keys between two rows.
static QJsonObject keyboard() {
    QJsonArray map;
    int id = 0;
    constexpr int pitch = 19000;
    const double stagger[] = {0, 0, 0.5, 0.75, 1.25};
    for (int row = 0; row < 5; ++row)
        for (int key = 0; key < 12; ++key)
            map.append(QJsonArray{id++, int((key + stagger[row]) * pitch), row * pitch, 0x04 + key});
    for (double key : {0.0, 1.0, 2.0, 6.0, 10.0, 11.0})
        map.append(QJsonArray{id++, int(key * pitch), 5 * pitch, key == 6.0 ? 0x2c : 0xe0});
    map.append(QJsonArray{id++, 6 * pitch, 7 * pitch, 0});  // logo lamp, not on a key
    const auto pad = [&](double x, double y, int key) { map.append(QJsonArray{id++, int(x * pitch), int(y * pitch), key}); };
    pad(13.5, 1, 0x53), pad(14.5, 1, 0x54), pad(15.5, 1, 0x55), pad(16.5, 1, 0x56);
    pad(13.5, 2, 0x5f), pad(14.5, 2, 0x60), pad(15.5, 2, 0x61), pad(16.5, 2.5, 0x57);
    pad(13.5, 3, 0x5c), pad(14.5, 3, 0x5d), pad(15.5, 3, 0x5e);
    pad(13.5, 4, 0x59), pad(14.5, 4, 0x5a), pad(15.5, 4, 0x5b), pad(16.5, 4.5, 0x58);
    pad(14, 5, 0x62), pad(15.5, 5, 0x63);
    return {{"lamps", id}, {"layout", map}, {"min_update_us", 32000}};
}

static QByteArray encoded(QRgb color) {
    QByteArray one("000000\n");
    lighting::overlay(one, {{0, color}});
    return one.left(6);
}

static QByteArray effect(int lamps, const char *lamp) {
    QByteArray frame;
    for (int i = 0; i < lamps; ++i) frame += lamp;
    return frame + '\n';
}

static QByteArray lampAt(const QByteArray &frame, int lamp) { return frame.mid(lamp * 6, 6); }

// Composes frames like the live stream does until `done` holds (readings arrive every 500 ms).
static QByteArray run(SensorGraph &graph, const QByteArray &base, const std::function<bool(const QByteArray &)> &done,
                      int limit = 4000) {
    QElapsedTimer timeout;
    timeout.start();
    QByteArray frame;
    do {
        frame = graph.compose(base);
        QCoreApplication::processEvents();
        QThread::msleep(25);
    } while (!done(frame) && timeout.elapsed() < limit);
    return frame;
}

static int litPairs(const QByteArray &frame, const Slot &slot, const QByteArray &color) {
    int n = 0;
    for (const auto &pair : slot.pairs) {
        if (lampAt(frame, pair[0]) != color || lampAt(frame, pair[1]) != color) break;
        ++n;
    }
    return n;
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QTemporaryDir temp;
    check(temp.isValid(), "fixture directory");
    qputenv("XDG_CONFIG_HOME", temp.path().toUtf8());
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    check(settings.fileName().startsWith(temp.path()), "settings stay in the fixture directory");

    // Scale, height and colour.
    check(scaled(70, 40, 80) == 0.75 && scaled(50, 40, 80) == 0.25, "CPU 70 °C and GPU 50 °C on 40–80 °C");
    check(scaled(20, 40, 80) == 0 && scaled(95, 40, 80) == 1, "readings outside the range are clamped");
    check(scaled(55, 30, 50) == 1 && scaled(40, 30, 50) == 0.5, "each sensor has its own range");
    check(height(0.75, 5) == 4 && height(0.25, 5) == 2 && height(0, 5) == 1 && height(1, 5) == 5,
          "1 + round(p × (H - 1)) pairs");
    check(color(0) == qRgb(0xF4, 0xF7, 0xFF) && color(0.25) == qRgb(0x45, 0x9C, 0xFF) && color(0.5) == qRgb(0x48, 0xD8, 0x78)
              && color(0.75) == qRgb(0xFF, 0xD3, 0x4A) && color(1) == qRgb(0xFF, 0x38, 0x38),
          "colour stops");
    check(color(0.125) == qRgb(0x9D, 0xCA, 0xFF), "neighbouring stops blend per RGB channel");
    check(std::abs(smooth(50, 70, 1) - (70 - 20 * std::exp(-1.0))) < 1e-9 && smooth(50, 70, 0) == 50,
          "one-second exponential smoothing");
    check(!fromJson({}).enabled && fromJson({}).sensors.isEmpty() && !fromJson({}).battery, "older settings open with the graph off");
    check(memoryPercent("MemTotal:       16000000 kB\nMemFree: 1 kB\nMemAvailable:    4000000 kB\n") == 75.0
              && !memoryPercent("MemTotal: 0 kB\n"), "memory use from /proc/meminfo");
    const auto ticks = busyTicks(" 259       0 nvme0n1 100 0 2 3 4 0 5 6 0 1234 7\n 259 1 nvme0n1p1 1 0 2 3 4 0 5 6 0 99 7\n"
                                 "   7       0 loop0 1 0 2 3 4 0 5 6 0 55 7\n", {"nvme0n1"});
    check(ticks.size() == 1 && ticks.value("nvme0n1") == 1234, "disk I/O time of whole physical disks from /proc/diskstats");
    check(percentSource("memory/usage") && percentSource("disk/nvme0n1/busy") && !percentSource("/sys/devices/x/k10temp/temp1"),
          "memory and disk sources are percentages");
    check(batteryColor(0) == qRgb(0xFF, 0x38, 0x38) && batteryColor(0.5) == qRgb(0xFF, 0xD3, 0x4A) && batteryColor(1) == qRgb(0x48, 0xD8, 0x78),
          "battery: red, yellow, green");
    const Config roundTrip{true, true, {{"a", 3, 30, 60}}};
    check(fromJson(toJson(roundTrip)) == roundTrip, "settings round trip");

    const auto partial = fromJson({{"sensors", QJsonArray{QJsonObject{{"id", "memory/usage"}}}}});
    check(partial.sensors.first().low == 0 && partial.sensors.first().high == 100, "missing percent thresholds use percent defaults");
    check(!memoryPercent("MemTotal: 100 kB\nMemAvailable: invalid kB\n"), "invalid memory data is not full memory");

    // Columns.
    const auto status = keyboard();
    const auto layout = lighting::streamLayout(status);
    check(layout.lamps.size() == 84 && layout.keys.size() == 84, "the key usage of each lamp is read");
    const auto slots = plan(layout);
    check(slots.size() > 6, "the keyboard offers columns");
    const int spaceBar = 63, logo = 66;
    int five = -1, second = -1;
    for (int i = 0; i < slots.size(); ++i) {
        for (const auto &pair : slots[i].pairs) {
            check(pair[0] != spaceBar && pair[1] != spaceBar && pair[0] != logo && pair[1] != logo,
                  "a one-lamp wide key and a lamp off the keys never form a cell");
            check(std::abs(layout.lamps[pair[0]].y() - layout.lamps[pair[1]].y()) < 1e-9, "a pair lies in one row");
        }
        for (int p = 1; p < slots[i].pairs.size(); ++p)
            check(layout.lamps[slots[i].pairs[p][0]].y() < layout.lamps[slots[i].pairs[p - 1][0]].y(), "levels go upwards");
        if (slots[i].pairs.size() == 5) {
            if (five < 0) five = i;
            else if (second < 0 && !overlaps(slots[five], slots[i])) second = i;
        }
    }
    check(five >= 0 && second >= 0, "columns over the space bar have five levels");
    const auto numpad = numpadLevels(layout);
    check(numpad.size() == 7 && numpad.first().size() == 2 && numpad.last().size() == 4,
          "numpad rows from the bottom, tall keys between them");

    // CPU and GPU on 40–80 °C, Instant.
    settings.setValue("lighting/lamp_layout", QJsonDocument(status).toJson(QJsonDocument::Compact));
    settings.setValue("lighting/sensor_graph", QJsonDocument(toJson(Config{true, false, {
        {"pci/k10temp/temp1", five, 40, 80}, {"pci/amdgpu/temp1", second, 40, 80}}})).toJson(QJsonDocument::Compact));
    settings.sync();
    setReadings(70, 50);
    LightingAccess access;
    access.grant();
    QCoreApplication::processEvents();
    check(access.granted(), "fixture authorization");
    auto graph = std::make_unique<SensorGraph>(access);
    check(graph->columns().size() == slots.size() && graph->drawing(), "saved layout and columns load");

    const QByteArray audio = effect(84, "203040"), screen = effect(84, "506070");
    const auto yellow = encoded(color(0.75)), blue = encoded(color(0.25));
    const auto &cpu = slots[five];
    const auto &gpu = slots[second];
    QByteArray frame = graph->compose(audio);
    check(frame == audio, "before the first reading the effect shows where the columns go");
    frame = run(*graph, audio, [&](const QByteArray &f) { return litPairs(f, cpu, yellow) == 4; });
    check(litPairs(frame, cpu, yellow) == 4 && lampAt(frame, cpu.pairs[4][0]) == "203040", "CPU 70 °C: four yellow pairs");
    check(litPairs(frame, gpu, blue) == 2 && lampAt(frame, gpu.pairs[2][1]) == "203040", "GPU 50 °C: two blue pairs");
    int changed = 0;
    for (int i = 0; i < 84; ++i) changed += lampAt(frame, i) != "203040";
    check(changed == 12, "only the lit pairs are drawn over the effect");

    // The audio effect changes from frame to frame; the columns keep their height and colour.
    const QByteArray beat = effect(84, "ff00ff");
    frame = graph->compose(beat);
    check(litPairs(frame, cpu, yellow) == 4 && litPairs(frame, gpu, blue) == 2 && lampAt(frame, cpu.pairs[4][0]) == "ff00ff",
          "a changing effect does not move a steady column");

    // Screen effect, CPU cools to 50 °C: two blue pairs, the two freed pairs show the screen effect at once.
    frame = run(*graph, screen, [&](const QByteArray &f) { return litPairs(f, cpu, yellow) == 4; });
    check(litPairs(frame, cpu, yellow) == 4, "columns keep their places on another effect");
    setReadings(50, 50);
    frame = run(*graph, screen, [&](const QByteArray &f) { return litPairs(f, cpu, blue) == 2; });
    check(litPairs(frame, cpu, blue) == 2 && lampAt(frame, cpu.pairs[2][0]) == "506070" && lampAt(frame, cpu.pairs[3][1]) == "506070",
          "CPU 70 → 50 °C: two blue pairs, the freed pairs show the screen effect in the same frame");
    check(litPairs(frame, gpu, blue) == 2, "the GPU column follows its own reading");

    // Off: the next frame is the effect alone. On again: the same places.
    QWidget page;
    auto *rowLayout = new QHBoxLayout(&page);
    graph->addRowControls(&page, rowLayout);
    auto *toggle = page.findChild<QCheckBox *>();
    check(toggle && toggle->isChecked(), "the switch shows the graph on");
    toggle->click();
    check(graph->compose(screen) == screen, "switching the graph off leaves the effect on every key in the next frame");
    graph->setResourceMode(true);
    const auto white = effect(84, "ffffff");
    setReadings(35, 35);
    check(graph->compose(white) == white && graph->resourceBands(0).isEmpty(),
          "unassigned indicators leave all keys on the background");
    {
        QWidget editor;
        auto *panel = graph->panel(&editor);
        editor.show();
        const auto pick = [&](const QString &id) {
            panel->findChild<QPushButton *>(QStringLiteral("keys:") + id)->click();
            return panel->findChild<QDialog *>();
        };
        const auto key = [](QDialog *dialog, int id) -> QToolButton * {
            for (auto *button : dialog->findChildren<QToolButton *>())
                if (button->property("resourceKey").toInt() == id) return button;
            return nullptr;
        };
        auto *dialog = pick("pci/k10temp/temp1");
        check(dialog && key(dialog, 0x2c) && key(dialog, 0x1e0) && key(dialog, 0x2e0),
              "the keyboard picker exposes Space and each distinct position of a repeated HID usage");
        QPushButton *letters = nullptr;
        for (auto *button : dialog->findChildren<QPushButton *>())
            if (button->text() == "Letters") letters = button;
        check(letters, "keyboard groups are offered for the detected keys");
        letters->click();
        check(key(dialog, 0x104)->isChecked() && !key(dialog, 0x2c)->isChecked(), "group selects its keys");
        letters->click();
        check(!key(dialog, 0x104)->isChecked(), "group can be removed independently");
        key(dialog, 0x2c)->click();
        key(dialog, 0x1e0)->click();
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        check(graph->config().sensors[0].resourceKeys == QList<int>{0x2c, 0x1e0},
              "the picker saves just the chosen keys");
        frame = run(*graph, white, [&](const QByteArray &f) { return lampAt(f, 60) != lampAt(f, spaceBar); });
        check(lampAt(frame, 60) != "ffffff" && lampAt(frame, spaceBar) != "ffffff" && lampAt(frame, 61) == "ffffff"
                  && lampAt(frame, 60) != lampAt(frame, spaceBar),
              "a low reading fills the first custom key and shades the second with no effect on the adjacent unassigned key");
        dialog = pick("pci/amdgpu/temp1");
        check(dialog && !key(dialog, 0x2c)->isEnabled() && key(dialog, 0x2e0)->isEnabled(),
              "a manual assignment reserves only its own physical keys");
        key(dialog, 0x2e0)->click();
        access.release();
        check(!dialog->isVisible() && graph->config().sensors[1].resourceKeys.isEmpty(),
              "releasing administrator access cancels the open editor without editing the graph");
        setReadings(80, 35);
        frame = run(*graph, white, [&](const QByteArray &f) {
            return lampAt(f, 60) == lampAt(f, spaceBar) && lampAt(f, 60) != "ffffff";
        });
        check(lampAt(frame, 60) == lampAt(frame, spaceBar) && lampAt(frame, 60) != "ffffff",
              "both selected keys fill at a high reading while the configuration is locked");
        access.grant();
        QCoreApplication::processEvents();
    }
    graph->setResourceMode(false);
    check(!toggle->isChecked() && !graph->config().enabled, "resource mode preserves the saved overlay switch");
    toggle->click();
    setReadings(50, 50);
    frame = run(*graph, screen, [&](const QByteArray &f) { return litPairs(f, cpu, blue) == 2; });
    check(litPairs(frame, cpu, blue) == 2 && litPairs(frame, gpu, blue) == 2 && graph->config().sensors[0].slot == five,
          "switching it on again brings the columns back to their saved places");

    // Smooth: halfway after about 0.7 s, colour and height from the same value.
    auto *preset = page.findChild<QComboBox *>();
    preset->activated(1);
    check(graph->config().smooth, "Smooth preset");
    setReadings(70, 50);
    run(*graph, screen, [&](const QByteArray &) { return false; }, 600);
    frame = graph->compose(screen);
    const int rising = litPairs(frame, cpu, lampAt(frame, cpu.pairs[0][0]));
    check(rising >= 2 && rising <= 4 && lampAt(frame, cpu.pairs[0][0]) != yellow, "Smooth eases towards the new reading");
    // Exponential: it nears 70 °C without reaching it exactly, so the colour ends up a hair short of yellow.
    const auto settled = [&](const QByteArray &f) {
        const auto lit = lighting::frameColors(f).value(cpu.pairs[0][0]), target = lighting::frameColors(encoded(color(0.75)) + '\n').value(0);
        return litPairs(f, cpu, lampAt(f, cpu.pairs[0][0])) == 4 && lampAt(f, cpu.pairs[4][0]) == "506070"
            && std::abs(qRed(lit) - qRed(target)) + std::abs(qGreen(lit) - qGreen(target)) + std::abs(qBlue(lit) - qBlue(target)) <= 12;
    };
    frame = run(*graph, screen, settled);
    check(settled(frame), "Smooth settles on the reading: four pairs, all in the colour of the smoothed value");
    preset->activated(0);

    graph->shown(screen);
    run(*graph, screen, [](const QByteArray &) { return false; }, 1100);
    check(graph->previewColors() == lighting::frameColors(screen), "steady frames remain visible until the stream stops");
    graph->shown({});
    check(graph->previewColors().isEmpty(), "stopping clears the preview");

    // Lost data: only that column goes, and comes back in its place.
    setReadings(70, std::nullopt);
    frame = run(*graph, screen, [&](const QByteArray &f) { return litPairs(f, gpu, blue) == 0; }, 5000);
    check(litPairs(frame, gpu, blue) == 0 && graph->stale("pci/amdgpu/temp1") && litPairs(frame, cpu, yellow) == 4,
          "three seconds without a valid GPU reading remove only the GPU column");
    setReadings(70, 50);
    frame = run(*graph, screen, [&](const QByteArray &f) { return litPairs(f, gpu, blue) == 2; });
    check(litPairs(frame, gpu, blue) == 2 && !graph->stale("pci/amdgpu/temp1"), "the column returns with the data");

    // Sensor choice on the page: listed with their reading, placed in the first free place, never shared.
    QWidget host;
    auto *panel = graph->panel(&host);
    host.show();
    auto *list = panel->findChild<QTreeWidget *>();
    const auto item = [&](const QString &id) -> QTreeWidgetItem * {
        for (int i = 0; i < list->topLevelItemCount(); ++i)
            if (list->topLevelItem(i)->data(0, Qt::UserRole).toString() == id) return list->topLevelItem(i);
        return nullptr;
    };
    run(*graph, screen, [&](const QByteArray &) { return item("pci/nvme/temp1") != nullptr; });
    check(item("pci/nvme/temp1") && item("pci/nvme/temp1")->text(0) == "nvme" && item("pci/nvme/temp1")->text(2) == "38 °C",
          "sensors are listed by hardware, name and current value");
    check(item("memory/usage") && list->topLevelItem(0) == item("memory/usage") && item("memory/usage")->text(2).endsWith(" %"),
          "memory use is listed first, in percent");
    item("pci/nvme/temp1")->setCheckState(0, Qt::Checked);
    check(graph->config().sensors.size() == 3, "checking a sensor adds a column");
    const int ssd = graph->config().sensors[2].slot;
    check(ssd >= 0 && !overlaps(slots[ssd], slots[five]) && !overlaps(slots[ssd], slots[second]),
          "a new sensor gets the first free place, never a key another column uses");
    auto *place = panel->findChildren<QComboBox *>(QStringLiteral("place")).value(2);
    check(place && place->count() > 1, "the place can be changed");
    place->activated(place->count() - 1);
    const int moved = graph->config().sensors[2].slot;
    check(moved != ssd && !overlaps(slots[moved], slots[five]) && !overlaps(slots[moved], slots[second]),
          "only free places are offered");
    item("memory/usage")->setCheckState(0, Qt::Checked);
    check(graph->config().sensors.size() == 4 && graph->config().sensors[3].low == 0 && graph->config().sensors[3].high == 100,
          "memory use starts on 0–100 %");
    item("memory/usage")->setCheckState(0, Qt::Unchecked);
    QWidget otherHost;
    auto *otherPanel = graph->panel(&otherHost);
    const QString lowName = QStringLiteral("low:pci/k10temp/temp1");
    panel->findChild<QSpinBox *>(lowName)->setValue(35);
    check(otherPanel->findChild<QSpinBox *>(lowName)->value() == 35, "both lighting panels show the edited threshold");
    panel->findChild<QSpinBox *>(lowName)->setValue(40);
    // Many sensors: when the keyboard is full the choice is refused and the capacity is reported.
    {
        const QMutexLocker lock(&readingsLock);
        for (int i = 0; i < 20; ++i) readings.append({QStringLiteral("acpi/thermal/temp%1").arg(i), "acpitz", "temp", 45});
    }
    const auto acpi = [](int i) { return QStringLiteral("acpi/thermal/temp%1").arg(i); };
    run(*graph, screen, [&](const QByteArray &) { return item(acpi(19)) != nullptr; });
    for (int i = 0; i < 20; ++i) item(acpi(i))->setCheckState(0, Qt::Checked);
    const auto &full = graph->config().sensors;
    check(full.size() < 23 && item(acpi(19))->checkState(0) == Qt::Unchecked, "no column without room");
    for (int a = 0; a < full.size(); ++a)
        for (int b = 0; b < a; ++b) check(!overlaps(slots[full[a].slot], slots[full[b].slot]), "no two sensors share a key");
    bool noticed = false;
    for (auto *label : panel->findChildren<QLabel *>())
        if (label->text().startsWith("No room for another column")) noticed = true;
    check(noticed, "the sensor list reports that the keyboard is full");
    for (int i = 0; i < 20; ++i) item(acpi(i))->setCheckState(0, Qt::Unchecked);
    check(graph->config().sensors.size() == 3, "unchecking removes the columns");

    // Battery on the numpad: rows fill from the bottom in the charge colour; columns leave the numpad.
    QCheckBox *batteryBox = nullptr;
    for (auto *box : panel->findChildren<QCheckBox *>())
        if (box->text().startsWith("Show battery")) batteryBox = box;
    check(batteryBox && batteryBox->isEnabled() && !batteryBox->isChecked(), "battery choice is offered on a keyboard with a numpad");
    // Park the SSD column on the numpad first: switching the battery on moves it.
    for (int i = 0; i < slots.size(); ++i) {
        bool touches = false;
        for (const auto &pair : slots[i].pairs)
            for (const auto &row : numpad) touches |= row.contains(pair[0]) || row.contains(pair[1]);
        if (!touches) continue;
        place = panel->findChildren<QComboBox *>(QStringLiteral("place")).value(2);
        if (place->findData(i) >= 0) { place->activated(place->findData(i)); break; }
    }
    setBattery(true, 60, "Discharging");
    batteryBox->click();
    check(graph->config().battery, "battery on");
    for (const Sensor &sensor : graph->config().sensors)
        for (const auto &pair : slots[sensor.slot].pairs)
            for (const auto &row : numpad)
                check(!row.contains(pair[0]) && !row.contains(pair[1]), "no column keeps a numpad key while the battery uses it");
    const auto padLit = [&](const QByteArray &f, const QByteArray &c) {
        int n = 0;
        for (const auto &row : numpad) {
            for (int lamp : row) if (lampAt(f, lamp) != c) return n;
            ++n;
        }
        return n;
    };
    const auto sixty = encoded(batteryColor(0.6));
    frame = run(*graph, screen, [&](const QByteArray &f) { return padLit(f, sixty) == 5; });
    check(padLit(frame, sixty) == 5 && lampAt(frame, numpad[5][0]) == "506070" && lampAt(frame, numpad[6][3]) == "506070",
          "60 %: five of seven numpad rows lit, the rest shows the effect");
    check(litPairs(frame, cpu, encoded(color(0.75))) == 4, "the sensor columns stay as they were");
    setBattery(true, 60, "Charging");
    frame = run(*graph, screen, [&](const QByteArray &f) { return lampAt(f, numpad[4][0]) != sixty; });
    QByteArray later = frame;
    run(*graph, screen, [&](const QByteArray &f) { later = f; return lampAt(f, numpad[4][0]) != lampAt(frame, numpad[4][0]); }, 1500);
    check(padLit(frame, sixty) == 4 && lampAt(later, numpad[4][0]) != lampAt(frame, numpad[4][0])
              && lampAt(frame, numpad[5][0]) == "506070",
          "charging: the top lit row breathes, the rows below stay steady");
    setBattery(false, -1, "");
    const auto noBattery = [&] {
        for (auto *label : panel->findChildren<QLabel *>())
            if (label->text() == "No battery found.") return true;
        return false;
    };
    frame = run(*graph, screen, [&](const QByteArray &f) { return padLit(f, "506070") == 7 && noBattery(); }, 6000);
    noticed = noBattery();
    check(padLit(frame, "506070") == 7 && noticed, "without a battery reading the numpad shows the effect again");
    setBattery(true, 60, "Discharging");
    // Reserving the numpad also updates choices when every sensor already sits outside it.
    batteryBox->click();
    batteryBox->click();
    for (auto *combo : panel->findChildren<QComboBox *>(QStringLiteral("place")))
        for (int i = 0; i < combo->count(); ++i)
            check(graph->usable(combo->itemData(i).toInt()), "every offered column respects the battery reservation");
    graph->setResourceMode(true);
    panel->findChild<QPushButton *>(QStringLiteral("batteryKeys"))->click();
    auto *batteryEditor = panel->findChild<QDialog *>();
    check(batteryEditor, "Resource Reactive offers a battery key picker");
    for (auto *key : batteryEditor->findChildren<QToolButton *>()) {
        const int id = key->property("resourceKey").toInt();
        if (id == 0x2c) check(!key->isEnabled(), "the battery picker respects manual sensor assignments");
        if (id == 0x2e0) key->click();
    }
    batteryEditor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    check(graph->config().batteryKeys == QList<int>{0x2e0} &&
              graph->resourceBands(int(graph->config().sensors.size())) == QList<QVector<int>>{{61}},
          "custom battery keys replace the numpad in Resource Reactive");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    panel->findChild<QPushButton *>(QStringLiteral("batteryKeys"))->click();
    batteryEditor = panel->findChild<QDialog *>();
    for (auto *key : batteryEditor->findChildren<QToolButton *>())
        if (key->isChecked()) key->click();
    batteryEditor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    check(graph->config().batteryKeys.isEmpty() && graph->resourceBands(int(graph->config().sensors.size())).isEmpty(),
          "saving zero battery keys leaves the numpad free");
    // A sensor may take the keys a hidden battery indicator still remembers. Showing the battery again must
    // not make that sensor vanish: the battery gives the contested keys up.
    {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const int sensorCount = int(graph->config().sensors.size());
        const auto saveKeys = [&](QPushButton *opener, int usage) {
            opener->click();
            auto *dialog = panel->findChild<QDialog *>();
            check(dialog, "a key picker opens");
            for (auto *key : dialog->findChildren<QToolButton *>())
                if (key->property("resourceKey").toInt() == usage) {
                    check(key->isEnabled(), "the key is free to take");
                    key->click();
                }
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        };
        saveKeys(panel->findChild<QPushButton *>(QStringLiteral("batteryKeys")), 0x2e0);
        check(graph->config().batteryKeys == QList<int>{0x2e0}, "the battery remembers its key");
        batteryBox->click();
        check(!graph->config().battery, "battery hidden");
        saveKeys(panel->findChild<QPushButton *>(QStringLiteral("keys:pci/amdgpu/temp1")), 0x2e0);
        check(graph->config().sensors[1].resourceKeys == QList<int>{0x2e0}, "a sensor takes the hidden battery's key");
        batteryBox->click();
        check(graph->config().battery, "battery shown again");
        check(graph->config().sensors[1].resourceKeys == QList<int>{0x2e0} && !graph->resourceBands(1).isEmpty(),
              "the sensor that took the key is still drawn");
        check(graph->config().batteryKeys.isEmpty() && graph->resourceBands(sensorCount).isEmpty(),
              "the battery lost the contested key and says it needs keys");
        saveKeys(panel->findChild<QPushButton *>(QStringLiteral("keys:pci/amdgpu/temp1")), 0x2e0);  // unchoose it
        check(graph->config().sensors[1].resourceKeys.isEmpty(), "the sensor's key is released again");
    }
    graph->setResourceMode(false);

    {
        const QMutexLocker lock(&readingsLock);
        readings.removeIf([](const auto &s) { return s.id == "pci/nvme/temp1"; });
    }
    run(*graph, screen, [&](const QByteArray &) {
        return item("pci/nvme/temp1") && item("pci/nvme/temp1")->text(2) == QStringLiteral("—");
    });
    auto *missing = item("pci/nvme/temp1");
    check(missing && missing->checkState(0) == Qt::Checked && missing->text(2) == QStringLiteral("—"),
          "a disconnected configured sensor remains removable");
    missing->setCheckState(0, Qt::Unchecked);
    QCoreApplication::processEvents();
    check(graph->config().sensors.size() == 2, "unchecking a missing sensor releases its column");

    // Persistence: a new instance (next launch) has the same switch, preset, sensors, places and ranges.
    const Config saved = graph->config();
    graph.reset();
    SensorGraph relaunched(access);
    check(relaunched.config() == saved && relaunched.columns().size() == slots.size(), "settings and layout survive a relaunch");
    std::cout << "sensorgraph: ok\n";
    return 0;
}
