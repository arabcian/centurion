#pragma once
// Resource Reactive: a live lighting effect that turns the keyboard into gauges. The keys glow in a
// background colour (white unless changed); each indicator (CPU load, GPU load, memory use, a disk's
// activity, a temperature or the battery charge) owns the keys chosen for it and fills them like a bar
// gauge, from the bottom row up and left to right within a row. By default, filled keys take the colour of their place
// on the scale (green → yellow → red, like a level meter); the battery's keys all take the colour of the
// charge (red when empty, green when full). The rest of the indicator's keys glow in a
// dim tint of its own colour so every gauge stays visible when it is empty. The key that the level
// ends in is filled in part, so the gauge moves smoothly instead of a whole key at a time.
//
// Each indicator can instead use a two- or three-stop palette, reverse its fill order,
// fill from the middle outwards, change idle brightness or show the reading across the whole group.
// Settings live in gui.ini under lighting/resource_reactive. The first Resource Reactive version kept
// its keys inside lighting/sensor_graph ("resource_keys", "battery_keys"); those are taken over once.
#include "lampcanvas.h"
#include "lightingframes.h"
#include "lightingsources.h"
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <functional>
#include <optional>

class LightingAccess;
class QWidget;

namespace resourcereactive {

// Stored in gui.ini. Automatic uses live colour for custom palettes and batteries.
enum class Display { Automatic = 0, Scale = 1, LiveBar = 2, Solid = 3 };
struct Style {
    QList<QRgb> colors; // empty = classic, otherwise low, optional middle, high (even for battery)
    int midpoint = 50; // percent of the configured range
    int idle = 30;
    bool reverse = false;
    Display display = Display::Automatic;
    bool middle = false; // each row and strip fills from its middle to both sides
    bool operator==(const Style &) const = default;
};

struct Indicator {
    QString id;
    int low = 0, high = 100;
    QList<int> keys;  // lampcanvas ids of keys and strip lights
    Style style{};
    bool operator==(const Indicator &) const = default;
};
struct Config {
    QList<Indicator> indicators;
    bool smooth = true;
    QRgb background = qRgb(255, 255, 255);
    bool operator==(const Config &) const = default;
};
QJsonObject toJson(const Config &config);
/// Unknown or malformed entries are dropped; a key is kept by at most one indicator.
Config fromJson(const QJsonObject &o);
/// The keys the first version kept inside the sensor graph's settings, or nothing.
std::optional<Config> migrate(const QJsonObject &sensorGraph);
/// A first configuration that shows something at once: CPU load on the number row, memory use on Q–P.
Config defaults();
/// The range an indicator of this source starts with: 0–100 % for percentages, 40–90 °C otherwise.
Indicator indicator(const QString &id);

/// `keys` in fill order: rows from the bottom up, left to right within a row. Unknown ids are skipped.
/// From the `middle`: each row starts there and takes a key on either side per step.
QList<QVector<int>> fillOrder(const QList<lampcanvas::Key> &caps, const QList<int> &keys, bool middle = false);
/// Adds the strip lights among `keys` (`strips`: lampcanvas::strips()) to a fill order. The chosen lights of a strip show
/// the whole gauge from left to right, beside keys in the keys' steps, on their own light by light.
void addStrips(QList<QVector<int>> &order, const QList<lampcanvas::Key> &strips, const QList<int> &keys, bool middle = false);
/// p = clamp((value - low) / (high - low), 0, 1).
double level(double value, int low, int high);
/// The colour of a filled key: green, yellow, orange and red from empty to full. The battery reverses it.
QRgb levelColor(double p, bool battery);
QRgb scaleColor(double p, bool battery, const Style &style);
/// The indicator's keys beyond its level: its own colour, dimmed.
QRgb idleColor(QRgb identity);
/// Linear blend from `a` (t = 0) to `b` (t = 1).
QRgb blend(QRgb a, QRgb b, double t);
/// What a smooth gauge shows `seconds` later: it follows a rise with a time constant of 0.4 s and a fall with 1.2 s.
double glide(double shown, double target, double seconds);
/// The brightness (0.6..1) of a gauge whose reading went over the end of its range that many seconds ago: a calm 0.5 Hz.
double breath(double seconds);
/// Lamp colours of one frame: the background everywhere, the gauges over it. `fills` is the fill level
/// in keys (p × key count) of each indicator, or nullopt where it has no reading.
QHash<int, QRgb> paint(const lighting::LampLayout &layout, const QList<QList<QVector<int>>> &orders,
                       const QList<std::optional<double>> &fills, const QList<bool> &battery, QRgb background,
                       const QList<Indicator> &indicators = {});

} // namespace resourcereactive

class ResourceReactive : public QObject {
    Q_OBJECT
public:
    ResourceReactive(LightingAccess &access, LightingSources &sources, QObject *parent = nullptr);

    /// The keyboard's lamps: from the live stream, or the layout saved from the last one.
    void setLayout(const lighting::LampLayout &layout);
    const lighting::LampLayout &layout() const { return layout_; }
    /// One frame for the live stream ("rrggbb" per lamp and a newline).
    QByteArray compose();
    /// The frame the keyboard was sent while Resource Reactive runs.
    void shown(const QByteArray &frame);
    /// Resource Reactive is on the keyboard now; the preview then shows the frames it was sent.
    void setRunning(bool running);
    bool running() const { return running_; }

    const resourcereactive::Config &config() const { return config_; }
    int selected() const { return selected_; }

    /// The page: `header` (the start / stop controls) on top, the indicators on the left and the
    /// keyboard to assign keys on the right.
    QWidget *page(QWidget *parent, QWidget *header);

    /// Edits; refused (and the controls put back) while keyboard lighting is locked.
    void addIndicator(const QString &id);
    void removeIndicator(const QString &id);
    void select(int index);
    /// Gives `key` to the selected indicator (taking it from any other one), or takes it away from that one alone.
    void assign(int key, bool on);
    /// Adds the keys of a group to the selected indicator, or removes them all if it has every one.
    void toggleKeys(const QList<int> &keys);
    void setRange(const QString &id, int low, int high);
    void setSmooth(bool smooth);
    void setBackground(QRgb color);

    Q_SIGNAL void changed();

private:
    void update(const std::function<void(resourcereactive::Config &)> &edit);
    void editStyle(const QString &id, QWidget *parent);
    void rebuild();
    QVector<QRgb> previewColors();
    /// The ids of the lights this keyboard has in a strip.
    QList<int> lightsOf(int strip) const;

    LightingAccess &access_;
    LightingSources &sources_;
    resourcereactive::Config config_;
    lighting::LampLayout layout_;
    QList<lampcanvas::Key> caps_, lights_;
    QList<QList<QVector<int>>> orders_;  // per indicator: lamps of each key in fill order
    QHash<QString, double> shown_;       // smoothed values
    QHash<QString, qint64> over_;        // since when a reading is over the end of its range
    QByteArray shownFrame_;
    qint64 composedAt_ = -1;
    int selected_ = 0;
    bool running_ = false;
};
