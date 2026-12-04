#pragma once
// Sensor graph for live lighting: each chosen source (a temperature sensor, memory use or a disk's
// activity) owns one column of side-by-side key pairs on the keyboard, lit from the bottom row up to its
// scaled reading and coloured by it. The battery charge can fill the numpad from the bottom. The
// columns are drawn over whatever live effect is running, frame by frame (ReactiveLighting::submitFrame),
// so a key pair a column no longer covers shows the live effect again in the same frame.
#include "lightingframes.h"
#include "sysinfo.h"
#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <array>
#include <functional>
#include <optional>

class LightingAccess;
class QBoxLayout;
class QWidget;

namespace sensorgraph {

inline constexpr int DefaultLow = 40, DefaultHigh = 80;
/// Percentages (memory use, disk activity) start on the full 0–100 % range.
inline constexpr int PercentLow = 0, PercentHigh = 100;
/// A sensor without a valid reading for this long loses its column until data comes back.
inline constexpr int StaleMs = 3000;
inline constexpr int SampleMs = 500;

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

/// Memory in use (MemTotal - MemAvailable) in percent of /proc/meminfo's MemTotal.
std::optional<double> memoryPercent(const QByteArray &meminfo);
/// Milliseconds each of `disks` has spent doing I/O (io_ticks of /proc/diskstats).
QHash<QString, qint64> busyTicks(const QByteArray &diskstats, const QStringList &disks);
/// Memory, disk and temperature ids: percent sources start with "memory/" or "disk/".
bool percentSource(const QString &id);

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
    QList<int> resourceKeys; // USB HID usages, with a position suffix if the usage is repeated
    bool operator==(const Sensor &) const = default;
};
struct Config {
    bool enabled = false, smooth = false;
    QList<Sensor> sensors;
    bool battery = false;
    QList<int> batteryKeys;
    bool operator==(const Config &) const = default;
};
QJsonObject toJson(const Config &config);
/// Missing or malformed settings (older configurations) give a graph that is off.
Config fromJson(const QJsonObject &o);

} // namespace sensorgraph

class SensorGraph : public QObject {
    Q_OBJECT
public:
    explicit SensorGraph(LightingAccess &access, QObject *parent = nullptr);

    /// The lamp layout the live stream reported ({"lamps", "layout", "min_update_us"}); kept for next time.
    void setLayout(const QJsonObject &status);
    /// The effect frame with the sensor columns drawn over it. Called once per frame.
    QByteArray compose(const QByteArray &frame);
    /// The frame the keyboard was sent; the preview draws exactly this.
    void shown(const QByteArray &frame);
    /// Columns are on: frames change with the readings even when the effect itself stands still.
    bool drawing() const;
    void setResourceMode(bool on);

    /// The switch and the preset, for the live lighting row.
    void addRowControls(QWidget *row, QBoxLayout *layout);
    /// Sensor choice, keyboard preview and per-sensor settings; shown while the graph is on.
    QWidget *panel(QWidget *parent);

    const sensorgraph::Config &config() const { return config_; }
    const QList<sensorgraph::Slot> &columns() const { return slots_; }
    double pitch() const { return pitch_; }
    const lighting::LampLayout &layout() const { return layout_; }
    const QList<QVector<int>> &numpad() const { return numpad_; }
    bool resourceMode() const { return resourceMode_; }
    const QList<QVector<int>> &resourceBands(int indicator) const { return resourceBands_[indicator]; }
    QVector<QRgb> previewColors() const;
    /// The numpad belongs to the battery while it is shown there.
    bool usable(int slot) const;
    /// "Veri yok" state of a configured sensor (no valid reading for StaleMs).
    bool stale(const QString &id) const;

    Q_SIGNAL void changed();

private:
    struct Live {
        std::optional<double> sample, shown;
        qint64 sampledAt = -1, since = 0;
    };
    /// One entry of the source list; `percent` for memory use and disk activity, °C otherwise.
    struct Source {
        QString id, hardware, name;
        bool percent = false;
        std::optional<double> value;
    };
    /// What a worker reads; turned into sources on the GUI thread.
    struct Raw {
        QList<sysinfo::TemperatureSensor> temps;
        QByteArray meminfo, diskstats;
        QStringList disks;
        sysinfo::BatteryState battery;
        qint64 at = 0;  // steady clock, ms
    };
    void update(const std::function<void(sensorgraph::Config &)> &edit);
    void rebuildGeometry();
    void place();
    void planResource();
    void chooseResourceKeys(QWidget *parent, const QString &id);
    QSet<int> reservedResourceKeys(const QString &id) const;
    bool free(int slot, int except) const;
    bool addSensor(const QString &id);
    void sample();
    void sampled(const Raw &raw, qint64 captured);
    quint64 sampleGeneration_ = 0;
    QString title(const QString &id) const;

    LightingAccess &access_;
    sensorgraph::Config config_;
    lighting::LampLayout layout_;
    double pitch_ = 0;
    quint64 layoutRevision_ = 0;
    QList<sensorgraph::Slot> slots_;
    QList<Source> available_;
    QList<QVector<int>> numpad_;
    QVector<int> resourceKeyIds_;
    QList<QList<QVector<int>>> resourceBands_; // one entry per sensor, followed by the battery
    QVector<QRgb> resourceColors_;
    QHash<QString, qint64> diskTicks_;
    qint64 diskAt_ = -1;
    std::optional<int> charge_;
    bool charging_ = false;
    qint64 chargeAt_ = -1;
    QHash<QString, Live> live_;
    QList<QPointer<QWidget>> panels_;
    QByteArray shownFrame_;
    QElapsedTimer clock_;
    qint64 composedAt_ = -1, sampledAt_ = -1;
    QString notice_;
    QTimer timer_;
    bool enabled() const { return resourceMode_ || config_.enabled; }
    bool resourceMode_ = false;
    bool sampling_ = false;
};
