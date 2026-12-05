#pragma once
// Sensor graph for live lighting: each chosen source (a temperature sensor, memory use or a disk's
// activity) owns one column of side-by-side key pairs on the keyboard, lit from the bottom row up to its
// scaled reading and coloured by it. The battery charge can fill the numpad from the bottom. The
// columns are drawn over whatever live effect is running, frame by frame (ReactiveLighting::submitFrame),
// so a key pair a column no longer covers shows the live effect again in the same frame.
#include "lightingframes.h"
#include "lightingsources.h"
#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <array>
#include <functional>
#include <optional>

class LampCanvas;
class LightingAccess;
class QBoxLayout;
class QWidget;

namespace sensorgraph {

inline constexpr int DefaultLow = 40, DefaultHigh = 80;
/// Percentages (loads, memory use, disk activity) start on the full 0–100 % range.
inline constexpr int PercentLow = 0, PercentHigh = 100;
/// A sensor without a valid reading for this long loses its column until data comes back.
using lightingsources::StaleMs;
using lightingsources::SampleMs;

/// One column: lamp indices of the key pairs it lights, bottom row first.
struct Slot {
    double axis = 0;
    QList<std::array<int, 2>> pairs;
};
/// Typical distance between neighbouring key lamps (in the layout's height units, x scaled by aspect).
double keyPitch(const lighting::LampLayout &layout);
/// Every column the keyboard offers, left to right. A level is two neighbouring key lamps in one row
/// whose midpoint lies closest to the column's axis; a wide single-lamp key (space bar) never forms a
/// pair on its own, and rows without a pair near the axis are left out of that column.
QList<Slot> plan(const lighting::LampLayout &layout);
bool overlaps(const Slot &a, const Slot &b);

/// Lamps of the numpad keys (keypad usages), grouped into rows from the bottom up. A tall key (Enter,
/// +) sits between two rows and lights when the charge passes its middle.
QList<QVector<int>> numpadLevels(const lighting::LampLayout &layout);

using lightingsources::busyTicks;
using lightingsources::memoryPercent;
using lightingsources::percentSource;

/// p = clamp((T - low) / (high - low), 0, 1).
double scaled(double celsius, double low, double high);
/// Lit pairs out of `levels`: 1 + round(p × (levels - 1)).
int height(double p, int levels);
/// Off-white, blue, green, yellow, red at 0, 25, 50, 75 and 100 %, blended per RGB channel.
QRgb color(double p);
/// Battery charge: red when empty, yellow at half, green when full.
QRgb batteryColor(double p);
/// Exponential smoothing towards `sample` with a one-second time constant.
double smooth(double shown, double sample, double seconds);

struct Sensor {
    QString id;
    int slot = -1;
    int low = DefaultLow, high = DefaultHigh;
    bool operator==(const Sensor &) const = default;
};
struct Config {
    bool enabled = false, smooth = false;
    QList<Sensor> sensors;
    bool battery = false;
    bool operator==(const Config &) const = default;
};
QJsonObject toJson(const Config &config);
/// Missing or malformed settings (older configurations) give a graph that is off.
Config fromJson(const QJsonObject &o);

} // namespace sensorgraph

class SensorGraph : public QObject {
    Q_OBJECT
public:
    SensorGraph(LightingAccess &access, LightingSources &sources, QObject *parent = nullptr);

    /// The lamp layout the live stream reported ({"lamps", "layout", "min_update_us"}); kept for next time.
    void setLayout(const QJsonObject &status);
    /// The effect frame with the sensor columns drawn over it. Called once per frame.
    QByteArray compose(const QByteArray &frame);
    /// The frame the keyboard was sent; the preview draws exactly this.
    void shown(const QByteArray &frame);
    /// Columns are on: frames change with the readings even when the effect itself stands still.
    bool drawing() const;

    /// The switch and the preset.
    void addRowControls(QWidget *row, QBoxLayout *layout);
    /// Sensor choice, keyboard preview and per-sensor settings; shown while the graph is on.
    QWidget *panel(QWidget *parent);

    const sensorgraph::Config &config() const { return config_; }
    const QList<sensorgraph::Slot> &columns() const { return slots_; }
    double pitch() const { return pitch_; }
    const lighting::LampLayout &layout() const { return layout_; }
    const QList<QVector<int>> &numpad() const { return numpad_; }
    QVector<QRgb> previewColors() const;
    /// The numpad belongs to the battery while it is shown there.
    bool usable(int slot) const;
    /// "No data" state of a configured sensor (no valid reading for StaleMs).
    bool stale(const QString &id) const;

    Q_SIGNAL void changed();

private:
    struct Live {
        std::optional<double> shown;
        qint64 since = 0;  // when the sensor was chosen or the graph switched on
    };
    void update(const std::function<void(sensorgraph::Config &)> &edit);
    void rebuildGeometry();
    void place();
    bool free(int slot, int except) const;
    bool addSensor(const QString &id);
    QList<lightingsources::Source> listed() const;
    void refreshPreview(LampCanvas *canvas) const;

    LightingAccess &access_;
    LightingSources &sources_;
    sensorgraph::Config config_;
    lighting::LampLayout layout_;
    double pitch_ = 0;
    quint64 layoutRevision_ = 0;
    QList<sensorgraph::Slot> slots_;
    QList<QVector<int>> numpad_;
    QHash<QString, Live> live_;
    QByteArray shownFrame_;
    qint64 composedAt_ = -1;
    QString notice_;
};
