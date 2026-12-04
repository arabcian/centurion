#include "sensorgraph.h"
#include "lightingaccess.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMap>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QThreadPool>
#include <QTreeWidget>
#include <QToolButton>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iterator>
#include <numbers>

namespace sensorgraph {

static QPointF point(const lighting::LampLayout &layout, int lamp) {
    return {layout.lamps[lamp].x() * layout.aspect, layout.lamps[lamp].y()};
}

static QVector<int> keyLamps(const lighting::LampLayout &layout) {
    QVector<int> out;
    for (int i = 0; i < layout.lamps.size(); ++i)
        if (layout.keys.isEmpty() || layout.keys.value(i) != 0) out.append(i);
    return out;
}

double keyPitch(const lighting::LampLayout &layout) {
    const auto lamps = keyLamps(layout);
    if (lamps.size() < 2) return 0;
    QVector<double> nearest;
    for (int a : lamps) {
        double best = INFINITY;
        for (int b : lamps)
            if (a != b) best = std::min(best, std::hypot(point(layout, a).x() - point(layout, b).x(),
                                                         point(layout, a).y() - point(layout, b).y()));
        nearest.append(best);
    }
    std::nth_element(nearest.begin(), nearest.begin() + nearest.size() / 2, nearest.end());
    return nearest[nearest.size() / 2];
}

static QList<Slot> plan(const lighting::LampLayout &layout, double pitch) {
    if (!(pitch > 0)) return {};
    // Rows from the bottom up: a new row starts where the lamp centres step up by more than a third of a key.
    auto lamps = keyLamps(layout);
    std::sort(lamps.begin(), lamps.end(), [&](int a, int b) {
        return point(layout, a).y() != point(layout, b).y() ? point(layout, a).y() > point(layout, b).y()
                                                            : point(layout, a).x() < point(layout, b).x();
    });
    QList<QVector<int>> rows;
    for (int i = 0; i < lamps.size(); ++i) {
        if (i == 0 || point(layout, lamps[i - 1]).y() - point(layout, lamps[i]).y() > pitch / 3) rows.append(QVector<int>());
        rows.last().append(lamps[i]);
    }
    // Pairs: neighbours in a row at most one and a half keys apart, so a wide key lit by one lamp is one cell.
    struct Pair { int a, b; double mid; };
    QList<QList<Pair>> pairs;
    qsizetype reference = 0;
    for (auto &row : rows) {
        std::sort(row.begin(), row.end(), [&](int a, int b) { return point(layout, a).x() < point(layout, b).x(); });
        pairs.append(QList<Pair>());
        for (int i = 0; i + 1 < row.size(); ++i) {
            const double left = point(layout, row[i]).x(), right = point(layout, row[i + 1]).x();
            if (right - left <= 1.5 * pitch) pairs.last().append({row[i], row[i + 1], (left + right) / 2});
        }
        if (pairs.last().size() > pairs[reference].size()) reference = pairs.size() - 1;
    }
    QList<Slot> out;
    if (pairs.isEmpty()) return out;
    // Candidate axes: every pair of the row with the most pairs; each row contributes its closest pair.
    for (const Pair &axis : pairs[reference]) {
        Slot slot{axis.mid, {}};
        for (const auto &row : pairs) {
            const Pair *best = nullptr;
            for (const Pair &p : row)
                if (!best || std::abs(p.mid - axis.mid) < std::abs(best->mid - axis.mid)) best = &p;
            if (best && std::abs(best->mid - axis.mid) <= 0.6 * pitch) slot.pairs.append({best->a, best->b});
        }
        if (slot.pairs.size() < 2) continue;
        if (std::any_of(out.cbegin(), out.cend(), [&](const Slot &s) { return s.pairs == slot.pairs; })) continue;
        out.append(slot);
    }
    std::sort(out.begin(), out.end(), [](const Slot &a, const Slot &b) { return a.axis < b.axis; });
    return out;
}

QList<Slot> plan(const lighting::LampLayout &layout) { return plan(layout, keyPitch(layout)); }

bool overlaps(const Slot &a, const Slot &b) {
    for (const auto &p : a.pairs)
        for (const auto &q : b.pairs)
            if (p[0] == q[0] || p[0] == q[1] || p[1] == q[0] || p[1] == q[1]) return true;
    return false;
}

static QList<QVector<int>> numpadLevels(const lighting::LampLayout &layout, double pitch) {
    QVector<int> lamps;
    for (int i = 0; i < layout.keys.size(); ++i)
        if (layout.keys[i] >= 0x53 && layout.keys[i] <= 0x63) lamps.append(i);  // Num Lock … keypad .
    std::sort(lamps.begin(), lamps.end(), [&](int a, int b) { return layout.lamps[a].y() > layout.lamps[b].y(); });
    QList<QVector<int>> rows;
    for (int i = 0; i < lamps.size(); ++i) {
        if (i == 0 || layout.lamps[lamps[i - 1]].y() - layout.lamps[lamps[i]].y() > pitch / 3) rows.append(QVector<int>());
        rows.last().append(lamps[i]);
    }
    return rows;
}

QList<QVector<int>> numpadLevels(const lighting::LampLayout &layout) { return numpadLevels(layout, keyPitch(layout)); }

std::optional<double> memoryPercent(const QByteArray &meminfo) {
    qint64 total = -1, available = -1;
    for (const QByteArray &line : meminfo.split('\n')) {
        const auto value = [&] {
            bool ok;
            const auto kb = line.mid(line.indexOf(':') + 1).simplified().split(' ').first().toLongLong(&ok);
            return ok ? kb : qint64(-1);
        };
        if (line.startsWith("MemTotal:")) total = value();
        else if (line.startsWith("MemAvailable:")) available = value();
    }
    if (total <= 0 || available < 0) return std::nullopt;
    return std::clamp(100.0 * double(total - available) / double(total), 0.0, 100.0);
}

QHash<QString, qint64> busyTicks(const QByteArray &diskstats, const QStringList &disks) {
    QHash<QString, qint64> out;
    for (const QByteArray &line : diskstats.split('\n')) {
        const auto fields = line.simplified().split(' ');
        bool ok = false;
        // major minor name, then the stat fields; io_ticks is the tenth.
        if (fields.size() >= 13 && disks.contains(QString::fromLatin1(fields[2]))) {
            const qint64 ticks = fields[12].toLongLong(&ok);
            if (ok && ticks >= 0) out.insert(QString::fromLatin1(fields[2]), ticks);
        }
    }
    return out;
}

bool percentSource(const QString &id) {
    return id.startsWith(QLatin1String("memory/")) || id.startsWith(QLatin1String("disk/"));
}

double scaled(double celsius, double low, double high) {
    if (!(high > low) || !std::isfinite(celsius)) return 0;
    return std::clamp((celsius - low) / (high - low), 0.0, 1.0);
}

int height(double p, int levels) {
    if (levels < 1) return 0;
    return 1 + int(std::lround(std::clamp(p, 0.0, 1.0) * (levels - 1)));
}

QRgb color(double p) {
    static constexpr QRgb stops[] = {0xF4F7FF, 0x459CFF, 0x48D878, 0xFFD34A, 0xFF3838};
    const double at = std::clamp(p, 0.0, 1.0) * 4;
    const int i = std::min(3, int(at));
    const double t = at - i;
    const auto blend = [t](int a, int b) { return int(std::lround(a + (b - a) * t)); };
    const QRgb a = stops[i], b = stops[i + 1];
    return qRgb(blend(qRed(a), qRed(b)), blend(qGreen(a), qGreen(b)), blend(qBlue(a), qBlue(b)));
}

QRgb batteryColor(double p) {
    static constexpr QRgb stops[] = {0xFF3838, 0xFFD34A, 0x48D878};
    const double at = std::clamp(p, 0.0, 1.0) * 2;
    const int i = std::min(1, int(at));
    const double t = at - i;
    const auto blend = [t](int a, int b) { return int(std::lround(a + (b - a) * t)); };
    const QRgb a = stops[i], b = stops[i + 1];
    return qRgb(blend(qRed(a), qRed(b)), blend(qGreen(a), qGreen(b)), blend(qBlue(a), qBlue(b)));
}

double smooth(double shown, double sample, double seconds) {
    return shown + (sample - shown) * (1.0 - std::exp(-std::max(0.0, seconds) / 1.0));
}

static QList<int> parseKeys(const QJsonValue &value) {
    QList<int> keys;
    for (const auto &item : value.toArray()) {
        const int key = item.toInt();
        if (key > 0 && key <= 0x400ff && (key & 0xff) && !keys.contains(key)) keys.append(key);
    }
    return keys;
}

QJsonObject toJson(const Config &config) {
    QJsonArray sensors;
    for (const Sensor &s : config.sensors) {
        QJsonObject sensor{{"id", s.id}, {"slot", s.slot}, {"low", s.low}, {"high", s.high}};
        if (!s.resourceKeys.isEmpty()) {
            QJsonArray keys;
            for (int usage : s.resourceKeys) keys.append(usage);
            sensor.insert("resource_keys", keys);
        }
        sensors.append(sensor);
    }
    QJsonObject out{{"enabled", config.enabled}, {"preset", config.smooth ? "smooth" : "instant"},
                    {"battery", config.battery}, {"sensors", sensors}};
    if (!config.batteryKeys.isEmpty()) {
        QJsonArray keys;
        for (int usage : config.batteryKeys) keys.append(usage);
        out.insert("battery_keys", keys);
    }
    return out;
}

Config fromJson(const QJsonObject &o) {
    Config config;
    config.enabled = o.value("enabled").toBool(false);
    config.smooth = o.value("preset").toString() == QLatin1String("smooth");
    config.battery = o.value("battery").toBool(false);
    config.batteryKeys = parseKeys(o.value("battery_keys"));
    for (const auto &value : o.value("sensors").toArray()) {
        const auto s = value.toObject();
        const QString id = s.value("id").toString();
        const bool percent = percentSource(id);
        const int defaultLow = percent ? PercentLow : DefaultLow, defaultHigh = percent ? PercentHigh : DefaultHigh;
        Sensor sensor{id, s.value("slot").toInt(-1), s.value("low").toInt(defaultLow),
                      s.value("high").toInt(defaultHigh), parseKeys(s.value("resource_keys"))};
        if (sensor.id.isEmpty() || std::any_of(config.sensors.cbegin(), config.sensors.cend(),
                                               [&](const Sensor &c) { return c.id == sensor.id; })) continue;
        if (sensor.high <= sensor.low || sensor.low < (percent ? 0 : -20) || sensor.high > (percent ? 100 : 150)) {
            sensor.low = defaultLow;
            sensor.high = defaultHigh;
        }
        config.sensors.append(sensor);
    }
    return config;
}

} // namespace sensorgraph

using namespace sensorgraph;

namespace {
constexpr auto ConfigKey = "lighting/sensor_graph";
constexpr auto LayoutKey = "lighting/lamp_layout";

QSettings guiSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}

bool valid(const std::optional<double> &value, bool percent) {
    if (!value || !std::isfinite(*value)) return false;
    return percent ? *value >= 0 && *value <= 100 : *value > -40 && *value < 150;
}

QString withUnit(double value, bool percent) {
    return percent ? SensorGraph::tr("%1 %").arg(value, 0, 'f', 0) : QStringLiteral("%1 °C").arg(value, 0, 'f', 0);
}

qint64 steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

struct KeyboardGeometry {
    KeyboardGeometry(const QRect &rect, const lighting::LampLayout &layout, double pitch)
        : aspect(layout.aspect) {
        pitch = pitch > 0 ? pitch : 0.15;
        const double width = aspect + pitch, height = 1 + 2 * pitch;
        scale = std::min((rect.width() - 8) / width, (rect.height() - 8) / height);
        origin = QPointF((rect.width() - width * scale) / 2 + pitch * scale / 2,
                         (rect.height() - height * scale) / 2 + 1.5 * pitch * scale);
        key = std::max(2.0, pitch * scale * 0.82);
    }
    QRectF cell(const QPointF &point) const {
        const QPointF center = origin + QPointF(point.x() * aspect, point.y()) * scale;
        return QRectF(center - QPointF(key / 2, key / 2), QSizeF(key, key));
    }
    QPointF origin;
    double aspect, scale, key;
};

QString hidLegend(int usage) {
    if (usage >= 0x04 && usage <= 0x1d) return QString(QChar('A' + usage - 0x04));
    if (usage >= 0x1e && usage <= 0x27) return QString::number((usage - 0x1e + 1) % 10);
    if (usage >= 0x3a && usage <= 0x45) return QStringLiteral("F%1").arg(usage - 0x3a + 1);
    if (usage >= 0x68 && usage <= 0x73) return QStringLiteral("F%1").arg(usage - 0x68 + 13);
    if (usage >= 0x59 && usage <= 0x62) return QString::number((usage - 0x59 + 1) % 10);
    static const QHash<int, QString> labels{
        {0x28, QStringLiteral("Enter")}, {0x29, QStringLiteral("Esc")}, {0x2a, QStringLiteral("Bksp")},
        {0x2b, QStringLiteral("Tab")}, {0x2c, QStringLiteral("Space")}, {0x2d, QStringLiteral("-")},
        {0x2e, QStringLiteral("=")}, {0x2f, QStringLiteral("[")}, {0x30, QStringLiteral("]")},
        {0x31, QStringLiteral("\\")}, {0x32, QStringLiteral("#")}, {0x33, QStringLiteral(";")},
        {0x34, QStringLiteral("'")}, {0x35, QStringLiteral("`")}, {0x36, QStringLiteral(",")},
        {0x37, QStringLiteral(".")}, {0x38, QStringLiteral("/")}, {0x39, QStringLiteral("Caps")},
        {0x46, QStringLiteral("PrtSc")}, {0x47, QStringLiteral("ScrLk")}, {0x48, QStringLiteral("Pause")},
        {0x49, QStringLiteral("Ins")}, {0x4a, QStringLiteral("Home")}, {0x4b, QStringLiteral("PgUp")},
        {0x4c, QStringLiteral("Del")}, {0x4d, QStringLiteral("End")}, {0x4e, QStringLiteral("PgDn")},
        {0x4f, QStringLiteral("→")}, {0x50, QStringLiteral("←")}, {0x51, QStringLiteral("↓")},
        {0x52, QStringLiteral("↑")}, {0x53, QStringLiteral("Num")}, {0x54, QStringLiteral("/")},
        {0x55, QStringLiteral("*")}, {0x56, QStringLiteral("-")}, {0x57, QStringLiteral("+")},
        {0x58, QStringLiteral("Enter")}, {0x63, QStringLiteral(".")}, {0x64, QStringLiteral("\\")},
        {0x67, QStringLiteral("=")},
        {0xe0, QStringLiteral("Ctrl")}, {0xe1, QStringLiteral("Shift")}, {0xe2, QStringLiteral("Alt")},
        {0xe3, QStringLiteral("Super")}, {0xe4, QStringLiteral("Ctrl")}, {0xe5, QStringLiteral("Shift")},
        {0xe6, QStringLiteral("AltGr")}, {0xe7, QStringLiteral("Super")}};
    return labels.value(usage, QStringLiteral("%1").arg(usage, 2, 16, QLatin1Char('0')).toUpper());
}

class ResourceKeyPicker : public QWidget {
public:
    ResourceKeyPicker(const lighting::LampLayout &layout, double pitch, const QVector<int> &ids, const QList<int> &keys,
                      const QSet<int> &reserved, QWidget *parent)
        : QWidget(parent), layout_(layout), pitch_(pitch) {
        setMinimumSize(620, 205);
        for (int lamp = 0; lamp < ids.size(); ++lamp) {
            const int id = ids[lamp];
            if (id == 0 || buttons_.contains(id)) continue;
            auto *button = new QToolButton(this);
            button->setProperty("resourceKey", id);
            button->setCheckable(true);
            button->setChecked(keys.contains(id) && !reserved.contains(id));
            button->setEnabled(!reserved.contains(id));
            const QString label = hidLegend(layout_.keys[lamp]);
            button->setText(label);
            button->setAccessibleName(label);
            button->setToolTip(reserved.contains(id) ? SensorGraph::tr("%1 is assigned to another indicator.").arg(label)
                                                     : label);
            buttons_.insert(id, {lamp, button});
        }
    }

    QList<int> selected() const {
        QList<int> keys;
        for (auto it = buttons_.cbegin(); it != buttons_.cend(); ++it)
            if (it.value().second->isChecked()) keys.append(it.key());
        std::sort(keys.begin(), keys.end());
        return keys;
    }

    void addGroupButtons(QHBoxLayout *row) {
        QMap<QString, QList<QToolButton *>> groups;
        for (const auto &entry : buttons_) {
            if (!entry.second->isEnabled()) continue;
            const int usage = layout_.keys[entry.first];
            QString group;
            if (usage >= 0x04 && usage <= 0x1d) group = SensorGraph::tr("Letters");
            else if (usage >= 0x1e && usage <= 0x27) group = SensorGraph::tr("Number row");
            else if ((usage >= 0x3a && usage <= 0x45) || (usage >= 0x68 && usage <= 0x73))
                group = SensorGraph::tr("Function keys");
            else if (usage >= 0x4f && usage <= 0x52) group = SensorGraph::tr("Arrow keys");
            else if ((usage >= 0x53 && usage <= 0x63) || usage == 0x67) group = SensorGraph::tr("Numpad");
            else if (usage >= 0xe0 && usage <= 0xe7) group = SensorGraph::tr("Modifiers");
            else group = SensorGraph::tr("Other keys");
            groups[group].append(entry.second);
        }
        for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
            auto *button = new QPushButton(it.key());
            row->addWidget(button);
            connect(button, &QPushButton::clicked, this, [keys = it.value()] {
                const bool select = !std::all_of(keys.cbegin(), keys.cend(), [](auto *key) { return key->isChecked(); });
                for (auto *key : keys) key->setChecked(select);
            });
        }
    }

    void clear() {
        for (const auto &entry : buttons_) entry.second->setChecked(false);
    }

protected:
    void resizeEvent(QResizeEvent *) override {
        const KeyboardGeometry geometry(rect(), layout_, pitch_);
        for (const auto &entry : buttons_)
            entry.second->setGeometry(geometry.cell(layout_.lamps[entry.first]).toAlignedRect());
    }

private:
    lighting::LampLayout layout_;
    double pitch_;
    QHash<int, QPair<int, QToolButton *>> buttons_;
};

using Bands = QList<QVector<int>>;

QVector<int> resourceKeyIds(const lighting::LampLayout &layout) {
    QVector<int> ids(layout.keys.size());
    std::array<QVector<int>, 256> groups;
    for (int lamp = 0; lamp < layout.keys.size(); ++lamp)
        if (const int usage = layout.keys[lamp]) groups[usage].append(lamp);
    for (int usage = 1; usage < int(groups.size()); ++usage) {
        auto &lamps = groups[usage];
        std::sort(lamps.begin(), lamps.end(), [&](int a, int b) {
            const auto left = layout.lamps[a], right = layout.lamps[b];
            return left.y() != right.y() ? left.y() < right.y() : left.x() < right.x();
        });
        int rank = 0;
        const bool repeated = lamps.size() > 1 && layout.lamps[lamps.first()] != layout.lamps[lamps.last()];
        for (qsizetype i = 0; i < lamps.size(); ++i) {
            if (repeated && (i == 0 || layout.lamps[lamps[i]] != layout.lamps[lamps[i - 1]])) ++rank;
            ids[lamps[i]] = usage | (rank << 8);
        }
    }
    return ids;
}

Bands selectedBands(const lighting::LampLayout &layout, const QVector<int> &ids, const QList<int> &keys, double pitch) {
    Bands bands;
    for (int key : keys) {
        QVector<int> lamps;
        for (int lamp = 0; lamp < ids.size(); ++lamp)
            if (ids[lamp] == key) lamps.append(lamp);
        if (!lamps.isEmpty()) bands.append(lamps);
    }
    std::sort(bands.begin(), bands.end(), [&](const auto &a, const auto &b) {
        return layout.lamps[a.first()].y() > layout.lamps[b.first()].y();
    });
    auto row = bands.begin();
    while (row != bands.end()) {
        auto end = std::next(row);
        while (end != bands.end() && layout.lamps[row->first()].y() - layout.lamps[end->first()].y() <= pitch / 3) ++end;
        std::sort(row, end, [&](const auto &a, const auto &b) {
            return layout.lamps[a.first()].x() < layout.lamps[b.first()].x();
        });
        row = end;
    }
    return bands;
}

QRgb mix(QRgb a, QRgb b, double weight) {
    const auto channel = [weight](int from, int to) { return qRound(from + (to - from) * weight); };
    return qRgb(channel(qRed(a), qRed(b)), channel(qGreen(a), qGreen(b)), channel(qBlue(a), qBlue(b)));
}

double colorDistance(QRgb a, QRgb b) {
    const int r = qRed(a) - qRed(b), g = qGreen(a) - qGreen(b), blue = qBlue(a) - qBlue(b);
    return std::sqrt(r * r + g * g + blue * blue);
}
}

// The keyboard as the lamps are placed, painted with the last frame sent to it. Free column places
// are marked with a faint line, taken ones are outlined with their sensor's number.
class LampPreview : public QWidget {
public:
    LampPreview(SensorGraph &graph, QWidget *parent) : QWidget(parent), graph_(graph) {
        setObjectName(QStringLiteral("lampPreview"));
        setMinimumHeight(150);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto &layout = graph_.layout();
        if (layout.lamps.isEmpty()) {
            painter.setPen(palette().color(QPalette::PlaceholderText));
            painter.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap,
                             SensorGraph::tr("The key layout is read when a live effect starts."));
            return;
        }
        const KeyboardGeometry geometry(rect(), layout, graph_.pitch());
        const auto cell = [&](int lamp) { return geometry.cell(layout.lamps[lamp]); };
        const auto at = [&](int lamp) { return cell(lamp).center(); };
        const double key = geometry.key;
        const auto colors = graph_.previewColors();
        const QColor dark = palette().color(QPalette::Mid);
        for (int i = 0; i < layout.lamps.size(); ++i) {
            if (!layout.keys.isEmpty() && layout.keys[i] == 0) continue;
            painter.setPen(Qt::NoPen);
            painter.setBrush(i < colors.size() ? QColor(colors[i]) : dark);
            painter.drawRoundedRect(cell(i), key / 5, key / 5);
        }
        const auto &sensors = graph_.config().sensors;
        if (graph_.resourceMode()) {
            for (int n = 0; n <= sensors.size(); ++n) {
                const bool battery = n == sensors.size();
                for (const auto &band : graph_.resourceBands(n)) {
                    for (int lamp : band) {
                        const QColor fill = lamp < colors.size() ? QColor(colors[lamp]) : dark;
                        painter.setPen(fill.lightness() > 140 ? Qt::black : Qt::white);
                        if (battery) {
                            painter.setBrush(Qt::NoBrush);
                            painter.drawRoundedRect(cell(lamp).adjusted(3, 3, -3, -3), 2, 2);
                        } else {
                            painter.drawText(cell(lamp), Qt::AlignCenter, QString::number(n + 1));
                        }
                    }
                }
            }
            return;
        }
        const auto &slots = graph_.columns();
        QSet<int> taken;
        for (const Sensor &s : sensors)
            if (s.slot >= 0 && s.slot < slots.size()) taken.insert(s.slot);
        for (int i = 0; i < slots.size(); ++i) {
            if (!graph_.usable(i) || taken.contains(i) || std::any_of(taken.cbegin(), taken.cend(), [&](int t) { return overlaps(slots[t], slots[i]); }))
                continue;
            painter.setPen(QPen(palette().color(QPalette::PlaceholderText), 1, Qt::DotLine));
            const auto &pairs = slots[i].pairs;
            painter.drawLine((at(pairs.first()[0]) + at(pairs.first()[1])) / 2, (at(pairs.last()[0]) + at(pairs.last()[1])) / 2);
        }
        if (graph_.config().battery && !graph_.numpad().isEmpty()) {
            QRectF box;
            for (const auto &row : graph_.numpad())
                for (int lamp : row) box |= cell(lamp);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(palette().color(QPalette::Highlight), 1.5, Qt::DashLine));
            painter.drawRoundedRect(box.adjusted(-2, -2, 2, 2), 4, 4);  // dashed: the battery's, not a column
        }
        for (int n = 0; n < sensors.size(); ++n) {
            if (sensors[n].slot < 0 || sensors[n].slot >= slots.size()) continue;
            QRectF box;
            for (const auto &pair : slots[sensors[n].slot].pairs)
                for (int lamp : pair) box |= cell(lamp);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(palette().color(QPalette::Highlight), 1.5));
            painter.drawRoundedRect(box.adjusted(-2, -2, 2, 2), 4, 4);
            painter.setPen(palette().color(QPalette::WindowText));
            painter.drawText(QRectF(box.left(), box.top() - key - 2, box.width(), key), Qt::AlignCenter, QString::number(n + 1));
        }
    }

private:
    SensorGraph &graph_;
};

SensorGraph::SensorGraph(LightingAccess &access, QObject *parent) : QObject(parent), access_(access) {
    clock_.start();
    const auto settings = guiSettings();
    config_ = fromJson(QJsonDocument::fromJson(settings.value(QLatin1String(ConfigKey)).toByteArray()).object());
    const auto cached = QJsonDocument::fromJson(settings.value(QLatin1String(LayoutKey)).toByteArray()).object();
    layout_ = lighting::streamLayout(cached);
    rebuildGeometry();
    for (const Sensor &s : config_.sensors) live_[s.id].since = clock_.elapsed();
    place();
    timer_.setInterval(SampleMs);
    connect(&timer_, &QTimer::timeout, this, &SensorGraph::sample);
    timer_.start();
    connect(&access_, &LightingAccess::changed, this, &SensorGraph::changed);
}

void SensorGraph::rebuildGeometry() {
    ++layoutRevision_;
    pitch_ = keyPitch(layout_);
    slots_ = plan(layout_, pitch_);
    numpad_ = numpadLevels(layout_, pitch_);
    resourceKeyIds_ = resourceKeyIds(layout_);
}

void SensorGraph::setLayout(const QJsonObject &status) {
    const auto layout = lighting::streamLayout(status);
    if (layout.lamps.isEmpty()) return;
    const QJsonObject keep{{"lamps", status.value("lamps")}, {"layout", status.value("layout")},
                           {"min_update_us", status.value("min_update_us")}};
    guiSettings().setValue(QLatin1String(LayoutKey), QJsonDocument(keep).toJson(QJsonDocument::Compact));
    if (layout.lamps == layout_.lamps && layout.keys == layout_.keys && layout.aspect == layout_.aspect) return;
    layout_ = layout;
    rebuildGeometry();
    place();
    guiSettings().setValue(QLatin1String(ConfigKey), QJsonDocument(toJson(config_)).toJson(QJsonDocument::Compact));
    Q_EMIT changed();
}

bool SensorGraph::usable(int slot) const {
    if (slot < 0 || slot >= slots_.size()) return false;
    if (!config_.battery) return true;
    for (const auto &row : numpad_)
        for (const auto &pair : slots_[slot].pairs)
            if (row.contains(pair[0]) || row.contains(pair[1])) return false;
    return true;
}

bool SensorGraph::free(int slot, int except) const {
    if (!usable(slot)) return false;
    for (int i = 0; i < config_.sensors.size(); ++i) {
        const int other = config_.sensors[i].slot;
        if (i != except && other >= 0 && other < slots_.size() && overlaps(slots_[other], slots_[slot])) return false;
    }
    return true;
}

// Sensors keep their saved place where it still exists and is not shared; the others get the first free one.
// Without a known layout the saved places are left as they are.
void SensorGraph::place() {
    for (int i = 0; !slots_.isEmpty() && i < config_.sensors.size(); ++i) {
        auto &s = config_.sensors[i];
        bool shared = !usable(s.slot);
        for (int j = 0; j < i && !shared; ++j) {
            const int other = config_.sensors[j].slot;
            shared = other >= 0 && other < slots_.size() && overlaps(slots_[other], slots_[s.slot]);
        }
        if (!shared) continue;
        s.slot = -1;
        for (int slot = 0; slot < slots_.size(); ++slot)
            if (free(slot, i)) { s.slot = slot; break; }
    }
    planResource();
}

void SensorGraph::planResource() {
    // The picker reserves the battery's keys only while the battery is shown, so a sensor may have taken keys
    // the hidden battery still remembers. The sensor's choice stays; the battery gives those keys up.
    if (config_.battery && !config_.batteryKeys.isEmpty()) {
        const QSet<int> taken = reservedResourceKeys({});
        config_.batteryKeys.removeIf([&](int key) { return taken.contains(key); });
    }
    const qsizetype battery = config_.sensors.size();
    resourceBands_ = QList<Bands>(battery + 1);
    QSet<int> occupied;
    const auto reserve = [&](qsizetype index, const Bands &bands) {
        for (const auto &band : bands)
            for (int lamp : band)
                if (occupied.contains(lamp)) return;
        for (const auto &band : bands)
            for (int lamp : band) occupied.insert(lamp);
        resourceBands_[index] = bands;
    };
    if (config_.battery && !config_.batteryKeys.isEmpty())
        reserve(battery, selectedBands(layout_, resourceKeyIds_, config_.batteryKeys, pitch_));
    for (qsizetype i = 0; i < battery; ++i)
        if (!config_.sensors[i].resourceKeys.isEmpty())
            reserve(i, selectedBands(layout_, resourceKeyIds_, config_.sensors[i].resourceKeys, pitch_));
    // A dark, saturated palette stands out on the white keyboard. Penalize reusing
    // similar colours for indicators that sit close to one another.
    static constexpr QRgb palette[] = {0x115bbb, 0x9e2028, 0x08755e, 0x673eb2,
                                      0x924613, 0x086e94, 0x891c70, 0x54620a};
    resourceColors_.fill(0, resourceBands_.size());
    QList<QVector<int>> lamps;
    for (const Bands &bands : resourceBands_) {
        QVector<int> group;
        for (const auto &band : bands) group.append(band);
        lamps.append(group);
    }
    const double pitch = std::max(0.001, pitch_);
    for (qsizetype i = 0; i < lamps.size(); ++i) {
        if (lamps[i].isEmpty()) continue;
        QVector<double> weight(i);
        for (qsizetype j = 0; j < i; ++j) {
            double nearest = INFINITY;
            for (int a : lamps[i])
                for (int b : lamps[j]) {
                    const auto delta = point(layout_, a) - point(layout_, b);
                    nearest = std::min(nearest, std::hypot(delta.x(), delta.y()));
                }
            weight[j] = 1.0 / (1.0 + nearest / pitch);
        }
        double best = INFINITY;
        for (QRgb candidate : palette) {
            double cost = 0;
            for (qsizetype j = 0; j < i; ++j)
                cost += weight[j] / (16.0 + colorDistance(candidate, resourceColors_[j]));
            if (cost < best) {
                best = cost;
                resourceColors_[i] = candidate;
            }
        }
    }
}

void SensorGraph::update(const std::function<void(Config &)> &edit) {
    if (!access_.granted()) {
        Q_EMIT changed();  // puts the refused edit back in the controls
        return;
    }
    const bool wasEnabled = config_.enabled;
    edit(config_);
    if (wasEnabled != config_.enabled) ++sampleGeneration_;
    place();  // the battery may have taken the numpad from a column
    if (config_.enabled && !wasEnabled)
        for (const Sensor &s : config_.sensors) live_[s.id] = {std::nullopt, std::nullopt, -1, clock_.elapsed()};
    guiSettings().setValue(QLatin1String(ConfigKey), QJsonDocument(toJson(config_)).toJson(QJsonDocument::Compact));
    Q_EMIT changed();
}

bool SensorGraph::addSensor(const QString &id) {
    int slot = -1;
    if (!slots_.isEmpty()) {
        for (int i = 0; i < slots_.size() && slot < 0; ++i)
            if (free(i, -1)) slot = i;
        if (slot < 0 && !resourceMode_) {
            notice_ = tr("No room for another column on the keyboard. Remove a sensor first.");
            Q_EMIT changed();
            return false;
        }
    }
    notice_.clear();
    live_[id] = {std::nullopt, std::nullopt, -1, clock_.elapsed()};
    const bool percent = percentSource(id);
    update([&](Config &c) {
        c.sensors.append({id, slot, percent ? PercentLow : DefaultLow, percent ? PercentHigh : DefaultHigh, {}});
    });
    return true;
}

void SensorGraph::setResourceMode(bool on) {
    if (resourceMode_ == on) return;
    ++sampleGeneration_;
    resourceMode_ = on;
    notice_.clear();
    Q_EMIT changed();
}

QSet<int> SensorGraph::reservedResourceKeys(const QString &id) const {
    QSet<int> keys;
    for (const Sensor &s : config_.sensors)
        if (s.id != id)
            for (int usage : s.resourceKeys) keys.insert(usage);
    if (!id.isEmpty() && config_.battery)
        for (int usage : config_.batteryKeys) keys.insert(usage);
    return keys;
}

void SensorGraph::chooseResourceKeys(QWidget *parent, const QString &id) {
    if (!resourceMode_ || !access_.granted() || layout_.keys.isEmpty()) return;
    const bool battery = id.isEmpty();
    const auto sensor = std::find_if(config_.sensors.cbegin(), config_.sensors.cend(),
                                     [&](const Sensor &s) { return s.id == id; });
    if (battery ? !config_.battery : sensor == config_.sensors.cend()) return;
    auto *dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Indicator keys · %1").arg(battery ? tr("Battery") : title(id)));
    auto *rows = new QVBoxLayout(dialog);
    auto *hint = new QLabel(tr("Select the keys for this indicator. They fill from the bottom up and left to right. An empty selection leaves this indicator off."), dialog);
    hint->setWordWrap(true);
    rows->addWidget(hint);
    auto *picker = new ResourceKeyPicker(layout_, pitch_, resourceKeyIds_, battery ? config_.batteryKeys : sensor->resourceKeys,
                                         reservedResourceKeys(id), dialog);
    auto *groups = new QHBoxLayout;
    rows->addLayout(groups);
    picker->addGroupButtons(groups);
    rows->addWidget(picker);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, dialog);
    auto *clear = buttons->addButton(tr("Clear selection"), QDialogButtonBox::ResetRole);
    connect(clear, &QPushButton::clicked, picker, &ResourceKeyPicker::clear);
    rows->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    const auto session = access_.session(), revision = layoutRevision_;
    const auto current = [this, session, revision] {
        return resourceMode_ && access_.session() == session && layoutRevision_ == revision;
    };
    connect(this, &SensorGraph::changed, dialog, [dialog, current] {
        if (!current()) dialog->reject();
    });
    connect(dialog, &QDialog::accepted, this, [this, current, picker, id, battery] {
        if (!current() || (battery && !config_.battery)) return;
        const auto keys = picker->selected();
        const auto reserved = reservedResourceKeys(id);
        if (std::any_of(keys.cbegin(), keys.cend(), [&](int usage) { return reserved.contains(usage); })) return;
        update([&](Config &config) {
            if (battery) config.batteryKeys = keys;
            else
                for (Sensor &s : config.sensors)
                    if (s.id == id) s.resourceKeys = keys;
        });
    });
    dialog->open();
}

bool SensorGraph::drawing() const {
    if (resourceMode_)
        return std::any_of(resourceBands_.cbegin(), resourceBands_.cend(), [](const Bands &bands) { return !bands.isEmpty(); });
    if (enabled() && config_.battery && !numpad_.isEmpty()) return true;
    return enabled() && std::any_of(config_.sensors.cbegin(), config_.sensors.cend(),
                                          [this](const Sensor &s) { return s.slot >= 0 && s.slot < slots_.size(); });
}

bool SensorGraph::stale(const QString &id) const {
    const auto it = live_.constFind(id);
    if (it == live_.cend()) return false;
    const qint64 from = it->sampledAt >= 0 ? it->sampledAt : it->since;
    return clock_.elapsed() - from > StaleMs;
}

QByteArray SensorGraph::compose(const QByteArray &frame) {
    const qint64 now = clock_.elapsed();
    const double seconds = composedAt_ >= 0 ? (now - composedAt_) / 1000.0 : 0;
    composedAt_ = now;
    if (!drawing()) return frame;
    QHash<int, QRgb> colors;
    for (qsizetype n = 0; n < config_.sensors.size(); ++n) {
        const Sensor &s = config_.sensors[n];
        if (resourceMode_ ? resourceBands_[n].isEmpty() : s.slot < 0 || s.slot >= slots_.size()) continue;
        Live &live = live_[s.id];
        // Until the first valid reading, and after StaleMs without one, the effect shows where the column was.
        if (!live.sample || now - live.sampledAt > StaleMs) {
            live.shown.reset();
            continue;
        }
        live.shown = config_.smooth && live.shown ? smooth(*live.shown, *live.sample, seconds) : *live.sample;
        const double p = scaled(*live.shown, s.low, s.high);
        if (resourceMode_) {
            const auto &bands = resourceBands_[n];
            const QRgb active = mix(0, resourceColors_[n], 0.65 + 0.35 * p);
            const QRgb idle = mix(resourceColors_[n], 0xffffff, 0.44);
            const int lit = height(p, int(bands.size()));
            for (qsizetype i = 0; i < bands.size(); ++i)
                for (int lamp : bands[i]) colors.insert(lamp, i < lit ? active : idle);
            continue;
        }
        const auto &pairs = slots_[s.slot].pairs;
        const QRgb c = color(p);
        for (int i = 0; i < height(p, int(pairs.size())); ++i) {
            colors.insert(pairs[i][0], c);
            colors.insert(pairs[i][1], c);
        }
    }
    // Battery: numpad rows fill from the bottom; while charging the top lit row breathes.
    const auto &batteryBands = resourceMode_ ? resourceBands_.last() : numpad_;
    if (config_.battery && charge_ && now - chargeAt_ <= StaleMs && !batteryBands.isEmpty()) {
        const double p = *charge_ / 100.0;
        const int lit = height(p, int(batteryBands.size()));
        const QRgb c = resourceMode_ ? mix(0, resourceColors_.last(), 0.65 + 0.35 * p) : batteryColor(p);
        const QRgb idle = resourceMode_ ? mix(resourceColors_.last(), 0xffffff, 0.44) : 0;
        const int shown = resourceMode_ ? int(batteryBands.size()) : lit;
        for (int i = 0; i < shown; ++i) {
            QRgb shade = i < lit ? c : idle;
            if (charging_ && i == lit - 1) {
                const double level = 0.35 + 0.65 * (0.5 + 0.5 * std::cos(2 * std::numbers::pi * now / 1600.0));
                shade = qRgb(int(qRed(c) * level), int(qGreen(c) * level), int(qBlue(c) * level));
            }
            for (int lamp : batteryBands[i]) colors.insert(lamp, shade);
        }
    }
    QByteArray out = frame;
    lighting::overlay(out, colors);
    return out;
}

void SensorGraph::shown(const QByteArray &frame) {
    if (shownFrame_ == frame) return;
    shownFrame_ = frame;
    for (const auto &panel : panels_)
        if (panel && panel->isVisible())
            for (auto *preview : panel->findChildren<QWidget *>(QStringLiteral("lampPreview"))) preview->update();
}

QVector<QRgb> SensorGraph::previewColors() const {
    return lighting::frameColors(shownFrame_);
}

// Readings are needed while the columns are drawn or the sensor list is on screen.
void SensorGraph::sample() {
    if (!enabled() || sampling_) return;
    const qint64 now = clock_.elapsed();
    const bool panelShown = std::any_of(panels_.cbegin(), panels_.cend(), [](const QPointer<QWidget> &p) { return p && p->isVisible(); });
    if (!panelShown && (composedAt_ < 0 || now - composedAt_ > 1000)) return;
    // After a pause the old readings say nothing about now: wait for fresh ones.
    if (sampledAt_ < 0 || now - sampledAt_ > 3 * SampleMs) {
        diskAt_ = -1;
        for (auto &live : live_) live = {std::nullopt, std::nullopt, -1, now};
    }
    sampledAt_ = now;
    sampling_ = true;
    QPointer<SensorGraph> self(this);
    QThreadPool::globalInstance()->start([self, generation = sampleGeneration_, now] {
        Raw raw;
        raw.temps = sysinfo::temperatureSensors();
        raw.meminfo = readAll(QStringLiteral("/proc/meminfo"));
        raw.diskstats = readAll(QStringLiteral("/proc/diskstats"));
        // Whole physical disks only: partitions are not in /sys/block, and loop, zram and dm devices have no device link.
        const QDir block(QStringLiteral("/sys/block"));
        for (const QString &disk : block.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name))
            if (QFileInfo::exists(block.filePath(disk) + QStringLiteral("/device"))) raw.disks.append(disk);
        raw.battery = sysinfo::batteryState();
        raw.at = steadyMs();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, raw, generation, now] {
            if (!self) return;
            self->sampling_ = false;
            if (self->sampleGeneration_ == generation && self->clock_.elapsed() - now <= StaleMs) self->sampled(raw, now);
        });
    });
}

void SensorGraph::sampled(const Raw &raw, qint64 captured) {
    // Memory first (its temperature where spd5118 / jc42 report it), then disks, then the other temperatures.
    QList<Source> memory, disks, other;
    for (const auto &t : raw.temps) {
        const bool dimm = t.hardware.startsWith(QLatin1String("spd5118")) || t.hardware.startsWith(QLatin1String("jc42"));
        (dimm ? memory : other).append({t.id, dimm ? tr("Memory") + QStringLiteral(" (%1)").arg(t.hardware) : t.hardware,
                                        t.name, false, t.celsius});
    }
    memory.append({QStringLiteral("memory/usage"), tr("Memory"), tr("Usage"), true, memoryPercent(raw.meminfo)});
    // Activity: the share of the time since the last reading that the disk spent doing I/O.
    const auto ticks = busyTicks(raw.diskstats, raw.disks);
    for (const QString &disk : raw.disks) {
        std::optional<double> busy;
        if (diskAt_ >= 0 && raw.at > diskAt_ && ticks.contains(disk) && diskTicks_.contains(disk) && ticks[disk] >= diskTicks_[disk])
            busy = std::clamp(100.0 * double(ticks[disk] - diskTicks_[disk]) / double(raw.at - diskAt_), 0.0, 100.0);
        disks.append({QStringLiteral("disk/%1/busy").arg(disk), tr("Disk"), tr("%1 activity").arg(disk), true, busy});
    }
    diskTicks_ = ticks;
    diskAt_ = raw.at;
    available_ = memory + disks + other;
    for (const auto &source : available_) {
        if (!valid(source.value, source.percent)) continue;
        auto &live = live_[source.id];
        live.sample = source.value;
        live.sampledAt = captured;
    }
    if (raw.battery.present && raw.battery.capacity >= 0 && raw.battery.capacity <= 100) {
        charge_ = raw.battery.capacity;
        charging_ = raw.battery.status == QLatin1String("Charging");
        chargeAt_ = captured;
    }
    Q_EMIT changed();
}

QString SensorGraph::title(const QString &id) const {
    for (const auto &s : available_)
        if (s.id == id) return QStringLiteral("%1 · %2").arg(s.hardware, s.name);
    return id.section('/', -2);
}

void SensorGraph::addRowControls(QWidget *row, QBoxLayout *layout) {
    auto *toggle = new QCheckBox(tr("Sensor graph"), row);
    toggle->setToolTip(tr("Draw sensor columns over the running live effect."));
    auto *preset = new QComboBox(row);
    preset->addItem(tr("Instant"), false);
    preset->addItem(tr("Smooth"), true);
    preset->setToolTip(tr("Instant shows the latest reading. Smooth follows it with a one-second time constant."));
    layout->addWidget(toggle);
    layout->addWidget(preset);
    connect(toggle, &QCheckBox::toggled, this, [this](bool on) { update([on](Config &c) { c.enabled = on; }); });
    connect(preset, &QComboBox::activated, this, [this, preset](int index) {
        const bool smooth = preset->itemData(index).toBool();
        update([smooth](Config &c) { c.smooth = smooth; });
    });
    const auto refresh = [this, toggle, preset] {
        const QSignalBlocker a(toggle), b(preset);
        toggle->setChecked(enabled());
        preset->setCurrentIndex(config_.smooth ? 1 : 0);
        toggle->setEnabled(access_.granted() && !resourceMode_);
        preset->setEnabled(access_.granted() && enabled());
    };
    connect(this, &SensorGraph::changed, toggle, refresh);
    refresh();
}

QWidget *SensorGraph::panel(QWidget *parent) {
    auto *panel = new QWidget(parent);
    panels_.append(panel);
    auto *outer = new QVBoxLayout(panel);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *columns = new QHBoxLayout;
    outer->addLayout(columns);

    auto *left = new QVBoxLayout;
    auto *list = new QTreeWidget(panel);
    list->setHeaderLabels({tr("Hardware"), tr("Sensor"), tr("Value")});
    list->setRootIsDecorated(false);
    list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    list->setMinimumHeight(150);
    auto *capacity = new QLabel(panel);
    capacity->setWordWrap(true);
    capacity->setProperty("role", "muted");
    auto *battery = new QCheckBox(tr("Show battery charge on the numpad"), panel);
    auto *batteryKeys = new QPushButton(panel);
    batteryKeys->setObjectName(QStringLiteral("batteryKeys"));
    batteryKeys->setAccessibleName(tr("Choose indicator keys for %1").arg(tr("Battery")));
    connect(batteryKeys, &QPushButton::clicked, this, [this, panel] { chooseResourceKeys(panel, {}); });
    auto *charge = new QLabel(panel);
    charge->setProperty("role", "muted");
    auto *batteryRow = new QHBoxLayout;
    batteryRow->addWidget(battery);
    batteryRow->addWidget(batteryKeys);
    batteryRow->addWidget(charge, 1);
    left->addWidget(list, 1);
    left->addWidget(capacity);
    left->addLayout(batteryRow);
    connect(battery, &QCheckBox::toggled, this, [this](bool on) { update([on](Config &c) { c.battery = on; }); });
    columns->addLayout(left, 1);
    // Right: the keyboard with its columns over the settings of each chosen sensor.
    auto *right = new QVBoxLayout;
    right->addWidget(new LampPreview(*this, panel), 1);
    auto *rows = new QWidget(panel);
    auto *grid = new QGridLayout(rows);
    grid->setContentsMargins(0, 0, 0, 0);
    right->addWidget(rows);
    columns->addLayout(right, 1);

    connect(list, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *item, int column) {
        if (column != 0) return;
        const QString id = item->data(0, Qt::UserRole).toString();
        const bool chosen = std::any_of(config_.sensors.cbegin(), config_.sensors.cend(), [&](const Sensor &s) { return s.id == id; });
        if (item->checkState(0) == Qt::Checked && !chosen) addSensor(id);
        else if (item->checkState(0) == Qt::Unchecked && chosen) {
            notice_.clear();
            const auto remove = [this, id] {
                update([&](Config &c) { c.sensors.removeIf([&](const Sensor &s) { return s.id == id; }); });
            };
            // An absent source loses its tree item on removal. Let Qt finish delivering itemChanged first.
            if (std::none_of(available_.cbegin(), available_.cend(), [&](const Source &s) { return s.id == id; }))
                QTimer::singleShot(0, this, remove);
            else
                remove();
        } else Q_EMIT changed();
    });

    // The per-sensor rows are rebuilt when sensors, places or the layout change, and only updated otherwise,
    // so a spin box being edited keeps its focus.
    auto structure = std::make_shared<QString>();
    const auto refresh = [this, panel, list, capacity, battery, batteryKeys, charge, rows, grid, structure] {
        panel->setVisible(enabled());
        panel->setEnabled(access_.granted());
        if (!enabled()) return;
        const bool assignable = std::any_of(layout_.keys.cbegin(), layout_.keys.cend(), [](int usage) { return usage != 0; });
        const auto keyButtonText = [this](qsizetype count) {
            return count ? tr("Choose keys (%n)", nullptr, int(count)) : tr("Choose keys…");
        };
        {
            const QSignalBlocker blocked(list);
            QHash<QString, QTreeWidgetItem *> items;
            for (int i = 0; i < list->topLevelItemCount(); ++i)
                items.insert(list->topLevelItem(i)->data(0, Qt::UserRole).toString(), list->topLevelItem(i));
            auto sources = available_;
            for (const Sensor &sensor : config_.sensors) {
                if (std::none_of(available_.cbegin(), available_.cend(), [&](const Source &s) { return s.id == sensor.id; }))
                    sources.append({sensor.id, {}, title(sensor.id), percentSource(sensor.id), std::nullopt});
            }
            int index = 0;
            for (const auto &s : sources) {
                auto *item = items.take(s.id);
                if (!item) {
                    item = new QTreeWidgetItem;
                    list->insertTopLevelItem(index, item);
                    item->setData(0, Qt::UserRole, s.id);
                    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                }
                if (list->indexOfTopLevelItem(item) != index) {
                    list->takeTopLevelItem(list->indexOfTopLevelItem(item));
                    list->insertTopLevelItem(index, item);
                }
                ++index;
                item->setText(0, s.hardware);
                item->setText(1, s.name);
                item->setText(2, valid(s.value, s.percent) ? withUnit(*s.value, s.percent) : QStringLiteral("—"));
                const bool chosen = std::any_of(config_.sensors.cbegin(), config_.sensors.cend(), [&](const Sensor &c) { return c.id == s.id; });
                item->setCheckState(0, chosen ? Qt::Checked : Qt::Unchecked);
            }
            qDeleteAll(items);
        }
        {
            const QSignalBlocker blocked(battery);
            battery->setChecked(config_.battery);
            // Before the first live effect the layout is unknown: the choice is kept until it is.
            const bool noNumpad = !layout_.lamps.isEmpty() && numpad_.isEmpty();
            battery->setText(resourceMode_ ? tr("Show battery charge") : tr("Show battery charge on the numpad"));
            battery->setEnabled(!noNumpad || config_.battery || (resourceMode_ && assignable));
            batteryKeys->setVisible(resourceMode_ && config_.battery);
            batteryKeys->setEnabled(assignable);
            batteryKeys->setText(keyButtonText(config_.batteryKeys.size()));
            const bool fresh = charge_ && clock_.elapsed() - chargeAt_ <= StaleMs;
            charge->setText(resourceMode_ && config_.battery && resourceBands_.last().isEmpty() && assignable
                            ? tr("Choose keys for the battery indicator.")
                            : noNumpad && (!resourceMode_ || config_.batteryKeys.isEmpty()) ? tr("This keyboard has no numpad.")
                            : !config_.battery ? QString()
                            : !fresh ? (chargeAt_ < 0 && clock_.elapsed() < StaleMs ? QStringLiteral("…") : tr("No battery found."))
                            : charging_ ? tr("Battery %1 %, charging").arg(*charge_) : tr("Battery %1 %").arg(*charge_));
        }
        int open = 0;
        for (int i = 0; i < slots_.size(); ++i)
            if (free(i, -1)) ++open;
        capacity->setText(!notice_.isEmpty() ? notice_
                          : resourceMode_ && assignable ? tr("Select a source, then choose its indicator keys.")
                          : slots_.isEmpty() ? tr("Columns are placed once the key layout is known.")
                          : open ? tr("%n available column position(s).", nullptr, open)
                                 : tr("No room for another column on the keyboard."));

        QString shape = QStringLiteral("%1/%2/%3").arg(layoutRevision_).arg(config_.battery).arg(resourceMode_);
        for (const Sensor &s : config_.sensors) shape += QStringLiteral("|%1@%2").arg(s.id).arg(s.slot);
        if (shape != *structure) {
            *structure = shape;
            while (auto *child = grid->takeAt(0)) {
                auto *widget = child->widget();
                widget->hide();
                widget->setParent(nullptr);
                widget->deleteLater();
                delete child;
            }
            if (!config_.sensors.isEmpty()) {
                int column = 0;
                for (const QString &h : {QString(), tr("Sensor"), resourceMode_ ? tr("Indicator keys") : tr("Place"),
                                         tr("Low"), tr("High"), tr("Reading")}) {
                    auto *head = new QLabel(h, rows);
                    head->setProperty("role", "muted");
                    grid->addWidget(head, 0, column++);
                }
            }
            for (int n = 0; n < config_.sensors.size(); ++n) {
                const Sensor &s = config_.sensors[n];
                const QString id = s.id;
                grid->addWidget(new QLabel(QString::number(n + 1), rows), n + 1, 0);
                auto *name = new QLabel(rows);
                name->setObjectName(QStringLiteral("title:") + id);
                grid->addWidget(name, n + 1, 1);
                if (resourceMode_) {
                    auto *keys = new QPushButton(rows);
                    keys->setObjectName(QStringLiteral("keys:") + id);
                    connect(keys, &QPushButton::clicked, this, [this, panel, id] { chooseResourceKeys(panel, id); });
                    grid->addWidget(keys, n + 1, 2);
                } else {
                    auto *place = new QComboBox(rows);
                    place->setObjectName(QStringLiteral("place"));
                    if (slots_.isEmpty()) place->addItem(tr("Waiting for the key layout"), -1);
                    for (int i = 0; i < slots_.size(); ++i)
                        if (i == s.slot || free(i, n)) place->addItem(tr("Column %1").arg(i + 1), i);
                    place->setCurrentIndex(std::max(0, place->findData(s.slot)));
                    connect(place, &QComboBox::activated, this, [this, place, id](int index) {
                        const int slot = place->itemData(index).toInt();
                        update([&](Config &c) {
                            for (auto &x : c.sensors) if (x.id == id) x.slot = slot;
                        });
                    });
                    grid->addWidget(place, n + 1, 2);
                }
                const bool percent = percentSource(id);
                auto *low = new QSpinBox(rows), *high = new QSpinBox(rows);
                low->setObjectName(QStringLiteral("low:") + id);
                high->setObjectName(QStringLiteral("high:") + id);
                low->setRange(percent ? 0 : -20, s.high - 1);
                high->setRange(s.low + 1, percent ? 100 : 150);
                low->setValue(s.low);
                high->setValue(s.high);
                for (auto *box : {low, high}) {
                    box->setSuffix(percent ? QStringLiteral(" %") : QStringLiteral(" °C"));
                    connect(box, &QSpinBox::valueChanged, this, [this, id, low, high] {
                        // The upper limit always stays above the lower one.
                        low->setMaximum(high->value() - 1);
                        high->setMinimum(low->value() + 1);
                        const int l = low->value(), h = high->value();
                        update([&](Config &c) {
                            for (auto &x : c.sensors) if (x.id == id) x.low = l, x.high = h;
                        });
                    });
                }
                grid->addWidget(low, n + 1, 3);
                grid->addWidget(high, n + 1, 4);
                auto *reading = new QLabel(rows);
                reading->setObjectName(QStringLiteral("reading:") + id);
                grid->addWidget(reading, n + 1, 5);
            }
            grid->setColumnStretch(6, 1);
        }
        for (const Sensor &s : config_.sensors) {
            if (auto *keys = rows->findChild<QPushButton *>(QStringLiteral("keys:") + s.id)) {
                keys->setEnabled(assignable);
                keys->setText(keyButtonText(s.resourceKeys.size()));
                keys->setAccessibleName(tr("Choose indicator keys for %1").arg(title(s.id)));
            }
            auto *low = rows->findChild<QSpinBox *>(QStringLiteral("low:") + s.id);
            auto *high = rows->findChild<QSpinBox *>(QStringLiteral("high:") + s.id);
            if (low && high) {
                const QSignalBlocker blockLow(low), blockHigh(high);
                low->setMaximum(s.high - 1);
                high->setMinimum(s.low + 1);
                if (low->value() != s.low) low->setValue(s.low);
                if (high->value() != s.high) high->setValue(s.high);
            }
            // Names arrive with the first reading of the sensor list.
            if (auto *name = rows->findChild<QLabel *>(QStringLiteral("title:") + s.id)) name->setText(title(s.id));
            auto *reading = rows->findChild<QLabel *>(QStringLiteral("reading:") + s.id);
            if (!reading) continue;
            const auto it = live_.constFind(s.id);
            const bool fresh = it != live_.cend() && it->sample && clock_.elapsed() - it->sampledAt <= StaleMs;
            reading->setText(fresh ? withUnit(*it->sample, percentSource(s.id))
                             : stale(s.id) ? tr("No data") : QStringLiteral("…"));
        }
        for (auto *preview : panel->findChildren<QWidget *>(QStringLiteral("lampPreview"))) preview->update();
    };
    connect(this, &SensorGraph::changed, panel, refresh);
    refresh();
    return panel;
}
