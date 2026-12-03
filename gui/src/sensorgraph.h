#pragma once
// Sensor graph for live lighting: each chosen temperature sensor owns one column of side-by-side key
// pairs on the keyboard, lit from the bottom row up to its scaled reading and coloured by it. The
// columns are drawn over whatever live effect is running, frame by frame (ReactiveLighting::submitFrame),
// so a key pair a column no longer covers shows the live effect again in the same frame.
#include "lightingframes.h"
#include "sysinfo.h"
#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <array>
#include <functional>
#include <optional>

class LightingAccess;
class QBoxLayout;
class QWidget;

namespace sensorgraph {

inline constexpr int DefaultLow = 40, DefaultHigh = 80;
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

/// p = clamp((T - low) / (high - low), 0, 1).
double scaled(double celsius, double low, double high);
/// Lit pairs out of `levels`: 1 + round(p × (levels - 1)).
int height(double p, int levels);
/// Off-white, blue, green, yellow, red at 0, 25, 50, 75 and 100 %, blended per RGB channel.
QRgb color(double p);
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

    /// The switch and the preset, for the live lighting row.
    void addRowControls(QWidget *row, QBoxLayout *layout);
    /// Sensor choice, keyboard preview and per-sensor settings; shown while the graph is on.
    QWidget *panel(QWidget *parent);

    const sensorgraph::Config &config() const { return config_; }
    const QList<sensorgraph::Slot> &columns() const { return slots_; }
    const lighting::LampLayout &layout() const { return layout_; }
    QVector<QRgb> previewColors() const;
    /// "Veri yok" state of a configured sensor (no valid reading for StaleMs).
    bool stale(const QString &id) const;

    Q_SIGNAL void changed();

private:
    struct Live {
        std::optional<double> sample, shown;
        qint64 sampledAt = -1, since = 0;
    };
    void update(const std::function<void(sensorgraph::Config &)> &edit);
    void place();
    bool free(int slot, int except) const;
    bool addSensor(const QString &id);
    void sample();
    void sampled(const QList<sysinfo::TemperatureSensor> &sensors);
    QString title(const QString &id) const;

    LightingAccess &access_;
    sensorgraph::Config config_;
    lighting::LampLayout layout_;
    QList<sensorgraph::Slot> slots_;
    QList<sysinfo::TemperatureSensor> available_;
    QHash<QString, Live> live_;
    QList<QPointer<QWidget>> panels_;
    QByteArray shownFrame_;
    QElapsedTimer clock_;
    qint64 shownAt_ = -1, composedAt_ = -1, sampledAt_ = -1;
    QString notice_;
    QTimer timer_;
    bool sampling_ = false;
};
