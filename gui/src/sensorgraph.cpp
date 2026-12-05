#include "sensorgraph.h"
#include "lampcanvas.h"
#include "lightingaccess.h"
#include "theme.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QTreeWidget>
#include <algorithm>
#include <cmath>
#include <memory>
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

QJsonObject toJson(const Config &config) {
    QJsonArray sensors;
    for (const Sensor &s : config.sensors)
        sensors.append(QJsonObject{{"id", s.id}, {"slot", s.slot}, {"low", s.low}, {"high", s.high}});
    return {{"enabled", config.enabled}, {"preset", config.smooth ? "smooth" : "instant"}, {"battery", config.battery},
            {"sensors", sensors}};
}

Config fromJson(const QJsonObject &o) {
    Config config;
    config.enabled = o.value("enabled").toBool(false);
    config.smooth = o.value("preset").toString() == QLatin1String("smooth");
    config.battery = o.value("battery").toBool(false);
    for (const auto &value : o.value("sensors").toArray()) {
        const auto s = value.toObject();
        const QString id = s.value("id").toString();
        const bool percent = percentSource(id);
        const int defaultLow = percent ? PercentLow : DefaultLow, defaultHigh = percent ? PercentHigh : DefaultHigh;
        Sensor sensor{id, s.value("slot").toInt(-1), s.value("low").toInt(defaultLow), s.value("high").toInt(defaultHigh)};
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

QString withUnit(double value, bool percent) {
    return percent ? SensorGraph::tr("%1 %").arg(value, 0, 'f', 0) : QStringLiteral("%1 °C").arg(value, 0, 'f', 0);
}
}

SensorGraph::SensorGraph(LightingAccess &access, LightingSources &sources, QObject *parent)
    : QObject(parent), access_(access), sources_(sources) {
    const auto settings = guiSettings();
    config_ = fromJson(QJsonDocument::fromJson(settings.value(QLatin1String(ConfigKey)).toByteArray()).object());
    // The battery has its own place (the numpad); it is not a column.
    config_.sensors.removeIf([](const Sensor &s) { return s.id.startsWith(QLatin1String("battery/")); });
    const auto cached = QJsonDocument::fromJson(settings.value(QLatin1String(LayoutKey)).toByteArray()).object();
    layout_ = lighting::streamLayout(cached);
    rebuildGeometry();
    for (const Sensor &s : config_.sensors) live_[s.id].since = sources_.now();
    place();
    connect(&sources_, &LightingSources::sampled, this, [this] {
        if (config_.enabled) Q_EMIT changed();
    });
    connect(&access_, &LightingAccess::changed, this, &SensorGraph::changed);
}

void SensorGraph::rebuildGeometry() {
    ++layoutRevision_;
    pitch_ = keyPitch(layout_);
    slots_ = plan(layout_, pitch_);
    numpad_ = numpadLevels(layout_, pitch_);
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
    if (slots_.isEmpty()) return;
    for (int i = 0; i < config_.sensors.size(); ++i) {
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
}

void SensorGraph::update(const std::function<void(Config &)> &edit) {
    if (!access_.granted()) {
        Q_EMIT changed();  // puts the refused edit back in the controls
        return;
    }
    const bool wasEnabled = config_.enabled;
    edit(config_);
    place();  // the battery may have taken the numpad from a column
    if (config_.enabled && !wasEnabled)
        for (const Sensor &s : config_.sensors) live_[s.id] = {std::nullopt, sources_.now()};
    guiSettings().setValue(QLatin1String(ConfigKey), QJsonDocument(toJson(config_)).toJson(QJsonDocument::Compact));
    Q_EMIT changed();
}

bool SensorGraph::addSensor(const QString &id) {
    int slot = -1;
    if (!slots_.isEmpty()) {
        for (int i = 0; i < slots_.size() && slot < 0; ++i)
            if (free(i, -1)) slot = i;
        if (slot < 0) {
            notice_ = tr("No room for another column on the keyboard. Remove a sensor first.");
            Q_EMIT changed();
            return false;
        }
    }
    notice_.clear();
    live_[id] = {std::nullopt, sources_.now()};
    const bool percent = percentSource(id);
    update([&](Config &c) {
        c.sensors.append({id, slot, percent ? PercentLow : DefaultLow, percent ? PercentHigh : DefaultHigh});
    });
    return true;
}

bool SensorGraph::drawing() const {
    if (!config_.enabled) return false;
    if (config_.battery && !numpad_.isEmpty()) return true;
    return std::any_of(config_.sensors.cbegin(), config_.sensors.cend(),
                       [this](const Sensor &s) { return s.slot >= 0 && s.slot < slots_.size(); });
}

bool SensorGraph::stale(const QString &id) const {
    if (const auto reading = sources_.reading(id)) return sources_.now() - reading->at > StaleMs;
    const auto it = live_.constFind(id);
    const qint64 from = std::max(it == live_.cend() ? 0 : it->since, sources_.restartedAt());
    return sources_.now() - from > StaleMs;
}

QByteArray SensorGraph::compose(const QByteArray &frame) {
    const qint64 now = sources_.now();
    const double seconds = composedAt_ >= 0 ? (now - composedAt_) / 1000.0 : 0;
    composedAt_ = now;
    if (!drawing()) return frame;
    sources_.demand();
    QHash<int, QRgb> colors;
    for (const Sensor &s : config_.sensors) {
        if (s.slot < 0 || s.slot >= slots_.size()) continue;
        Live &live = live_[s.id];
        const auto reading = sources_.reading(s.id);
        // Until the first valid reading, and after StaleMs without one, the effect shows where the column was.
        if (!reading || now - reading->at > StaleMs) {
            live.shown.reset();
            continue;
        }
        live.shown = config_.smooth && live.shown ? smooth(*live.shown, reading->value, seconds) : reading->value;
        const double p = scaled(*live.shown, s.low, s.high);
        const auto &pairs = slots_[s.slot].pairs;
        const QRgb c = color(p);
        for (int i = 0; i < height(p, int(pairs.size())); ++i) {
            colors.insert(pairs[i][0], c);
            colors.insert(pairs[i][1], c);
        }
    }
    // Battery: numpad rows fill from the bottom; while charging the top lit row breathes.
    const auto &battery = sources_.battery();
    if (config_.battery && sources_.batteryFresh() && !numpad_.isEmpty()) {
        const double p = battery.charge / 100.0;
        const int lit = height(p, int(numpad_.size()));
        const QRgb c = batteryColor(p);
        for (int i = 0; i < lit; ++i) {
            QRgb shade = c;
            if (battery.charging && i == lit - 1) {
                const double level = 0.35 + 0.65 * (0.5 + 0.5 * std::cos(2 * std::numbers::pi * now / 1600.0));
                shade = qRgb(int(qRed(c) * level), int(qGreen(c) * level), int(qBlue(c) * level));
            }
            for (int lamp : numpad_[i]) colors.insert(lamp, shade);
        }
    }
    QByteArray out = frame;
    lighting::overlay(out, colors);
    return out;
}

void SensorGraph::shown(const QByteArray &frame) {
    if (shownFrame_ == frame) return;
    shownFrame_ = frame;
    if (config_.enabled) Q_EMIT changed();
}

QVector<QRgb> SensorGraph::previewColors() const {
    return lighting::frameColors(shownFrame_);
}

QList<lightingsources::Source> SensorGraph::listed() const {
    QList<lightingsources::Source> out;
    for (const auto &s : sources_.sources())
        if (!s.id.startsWith(QLatin1String("battery/"))) out.append(s);
    return out;
}

void SensorGraph::addRowControls(QWidget *row, QBoxLayout *layout) {
    auto *toggle = new QCheckBox(tr("Sensor graph"), row);
    toggle->setObjectName(QStringLiteral("sensorGraphSwitch"));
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
        toggle->setChecked(config_.enabled);
        preset->setCurrentIndex(config_.smooth ? 1 : 0);
        toggle->setEnabled(access_.granted());
        preset->setEnabled(access_.granted() && config_.enabled);
    };
    connect(this, &SensorGraph::changed, toggle, refresh);
    refresh();
}

// The keyboard as the last frame sent to it, each column outlined in its sensor's colour and numbered
// on its top key; the battery's numpad gets a dashed-looking thin outline.
void SensorGraph::refreshPreview(LampCanvas *canvas) const {
    canvas->setLampLayout(layout_);
    canvas->setColors(previewColors());
    QHash<int, int> keyOf;  // lamp → key id
    for (const auto &key : canvas->keyCaps())
        for (int lamp : key.lamps) keyOf.insert(lamp, key.id);
    QHash<int, LampCanvas::Mark> marks;
    if (config_.battery)
        for (const auto &row : numpad_)
            for (int lamp : row)
                if (keyOf.contains(lamp)) marks.insert(keyOf[lamp], {QColor(QString::fromLatin1(theme::OK)), {}, false});
    for (int n = 0; n < config_.sensors.size(); ++n) {
        const int slot = config_.sensors[n].slot;
        if (slot < 0 || slot >= slots_.size()) continue;
        const QColor c = lampcanvas::identity(n);
        const auto &pairs = slots_[slot].pairs;
        for (int i = 0; i < pairs.size(); ++i)
            for (int lamp : pairs[i])
                if (keyOf.contains(lamp))
                    marks.insert(keyOf[lamp], {c, i == pairs.size() - 1 && lamp == pairs[i][0] ? QString::number(n + 1) : QString(), true});
    }
    canvas->setMarks(marks);
}

QWidget *SensorGraph::panel(QWidget *parent) {
    auto *panel = new QWidget(parent);
    panel->setObjectName(QStringLiteral("sensorGraphPanel"));
    auto *columns = new QHBoxLayout(panel);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(12);

    auto *left = new QVBoxLayout;
    auto *list = new QTreeWidget(panel);
    list->setHeaderLabels({tr("Hardware"), tr("Sensor"), tr("Value")});
    list->setRootIsDecorated(false);
    list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    list->setMinimumHeight(150);
    sources_.watch(list);
    auto *capacity = new QLabel(panel);
    capacity->setWordWrap(true);
    capacity->setProperty("role", "muted");
    auto *battery = new QCheckBox(tr("Show battery charge on the numpad"), panel);
    auto *charge = new QLabel(panel);
    charge->setProperty("role", "muted");
    auto *batteryRow = new QHBoxLayout;
    batteryRow->addWidget(battery);
    batteryRow->addWidget(charge, 1);
    left->addWidget(list, 1);
    left->addWidget(capacity);
    left->addLayout(batteryRow);
    connect(battery, &QCheckBox::toggled, this, [this](bool on) { update([on](Config &c) { c.battery = on; }); });
    columns->addLayout(left, 1);
    // Right: the keyboard with its columns over the settings of each chosen sensor.
    auto *right = new QVBoxLayout;
    auto *canvas = new LampCanvas(panel);
    canvas->setObjectName(QStringLiteral("lampPreview"));
    canvas->setPlaceholder(tr("The key layout is read when a live effect starts."));
    right->addWidget(canvas, 1);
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
            const auto sources = listed();
            if (std::none_of(sources.cbegin(), sources.cend(), [&](const auto &s) { return s.id == id; }))
                QTimer::singleShot(0, this, remove);
            else
                remove();
        } else Q_EMIT changed();
    });

    // The per-sensor rows are rebuilt when sensors, places or the layout change, and only updated otherwise,
    // so a spin box being edited keeps its focus.
    auto structure = std::make_shared<QString>();
    const auto refresh = [this, panel, list, capacity, battery, charge, canvas, rows, grid, structure] {
        panel->setVisible(config_.enabled);
        panel->setEnabled(access_.granted());
        if (!config_.enabled) return;
        {
            const QSignalBlocker blocked(list);
            QHash<QString, QTreeWidgetItem *> items;
            for (int i = 0; i < list->topLevelItemCount(); ++i)
                items.insert(list->topLevelItem(i)->data(0, Qt::UserRole).toString(), list->topLevelItem(i));
            const auto available = listed();
            auto sources = available;
            for (const Sensor &sensor : config_.sensors) {
                if (std::none_of(available.cbegin(), available.cend(), [&](const auto &s) { return s.id == sensor.id; }))
                    sources.append({sensor.id, {}, sources_.title(sensor.id), percentSource(sensor.id), std::nullopt});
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
                item->setText(2, lightingsources::valid(s.value, s.percent) ? withUnit(*s.value, s.percent) : QStringLiteral("—"));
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
            battery->setEnabled(!noNumpad || config_.battery);
            const auto &state = sources_.battery();
            charge->setText(noNumpad ? tr("This keyboard has no numpad.")
                            : !config_.battery ? QString()
                            : !sources_.batteryFresh() ? (sources_.now() - sources_.restartedAt() < StaleMs ? QStringLiteral("…") : tr("No battery found."))
                            : state.charging ? tr("Battery %1 %, charging").arg(state.charge) : tr("Battery %1 %").arg(state.charge));
        }
        int open = 0;
        for (int i = 0; i < slots_.size(); ++i)
            if (free(i, -1)) ++open;
        capacity->setText(!notice_.isEmpty() ? notice_
                          : slots_.isEmpty() ? tr("Columns are placed once the key layout is known.")
                          : open ? tr("%n available column position(s).", nullptr, open)
                                 : tr("No room for another column on the keyboard."));

        QString shape = QStringLiteral("%1/%2").arg(layoutRevision_).arg(config_.battery);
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
                for (const QString &h : {QString(), tr("Sensor"), tr("Place"), tr("Low"), tr("High"), tr("Reading")}) {
                    auto *head = new QLabel(h, rows);
                    head->setProperty("role", "muted");
                    grid->addWidget(head, 0, column++);
                }
            }
            for (int n = 0; n < config_.sensors.size(); ++n) {
                const Sensor &s = config_.sensors[n];
                const QString id = s.id;
                auto *number = new QLabel(QString::number(n + 1), rows);
                number->setAlignment(Qt::AlignCenter);
                number->setFixedWidth(20);
                number->setStyleSheet(QStringLiteral("QLabel{background:%1;color:#fff;border-radius:9px;font-weight:600}")
                                          .arg(lampcanvas::identity(n).name()));
                grid->addWidget(number, n + 1, 0);
                auto *name = new QLabel(rows);
                name->setObjectName(QStringLiteral("title:") + id);
                grid->addWidget(name, n + 1, 1);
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
                grid->addWidget(place, n + 1, 2);
                grid->addWidget(low, n + 1, 3);
                grid->addWidget(high, n + 1, 4);
                auto *reading = new QLabel(rows);
                reading->setObjectName(QStringLiteral("reading:") + id);
                grid->addWidget(reading, n + 1, 5);
            }
            grid->setColumnStretch(6, 1);
        }
        for (const Sensor &s : config_.sensors) {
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
            if (auto *name = rows->findChild<QLabel *>(QStringLiteral("title:") + s.id)) name->setText(sources_.title(s.id));
            auto *reading = rows->findChild<QLabel *>(QStringLiteral("reading:") + s.id);
            if (!reading) continue;
            const auto value = sources_.reading(s.id);
            reading->setText(sources_.fresh(s.id) ? withUnit(value->value, percentSource(s.id))
                             : stale(s.id) ? tr("No data") : QStringLiteral("…"));
        }
        refreshPreview(canvas);
    };
    connect(this, &SensorGraph::changed, panel, refresh);
    refresh();
    return panel;
}
