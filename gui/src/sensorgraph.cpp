#include "sensorgraph.h"
#include "lightingaccess.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPainter>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QThreadPool>
#include <QTreeWidget>
#include <algorithm>
#include <cmath>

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

QList<Slot> plan(const lighting::LampLayout &layout) {
    const double pitch = keyPitch(layout);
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

bool overlaps(const Slot &a, const Slot &b) {
    for (const auto &p : a.pairs)
        for (const auto &q : b.pairs)
            if (p[0] == q[0] || p[0] == q[1] || p[1] == q[0] || p[1] == q[1]) return true;
    return false;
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

double smooth(double shown, double sample, double seconds) {
    return shown + (sample - shown) * (1.0 - std::exp(-std::max(0.0, seconds) / 1.0));
}

QJsonObject toJson(const Config &config) {
    QJsonArray sensors;
    for (const Sensor &s : config.sensors)
        sensors.append(QJsonObject{{"id", s.id}, {"slot", s.slot}, {"low", s.low}, {"high", s.high}});
    return {{"enabled", config.enabled}, {"preset", config.smooth ? "smooth" : "instant"}, {"sensors", sensors}};
}

Config fromJson(const QJsonObject &o) {
    Config config;
    config.enabled = o.value("enabled").toBool(false);
    config.smooth = o.value("preset").toString() == QLatin1String("smooth");
    for (const auto &value : o.value("sensors").toArray()) {
        const auto s = value.toObject();
        Sensor sensor{s.value("id").toString(), s.value("slot").toInt(-1), s.value("low").toInt(DefaultLow),
                      s.value("high").toInt(DefaultHigh)};
        if (sensor.id.isEmpty() || std::any_of(config.sensors.cbegin(), config.sensors.cend(),
                                               [&](const Sensor &c) { return c.id == sensor.id; })) continue;
        if (sensor.high <= sensor.low) sensor.low = DefaultLow, sensor.high = DefaultHigh;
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

bool valid(const std::optional<double> &celsius) {
    return celsius && std::isfinite(*celsius) && *celsius > -40 && *celsius < 150;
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
        const double pitch = keyPitch(layout);
        // One key of room around the keys and another above them for the column numbers.
        const double width = layout.aspect + pitch, height = 1 + 2 * pitch;
        const double scale = std::min((this->width() - 8) / width, (this->height() - 8) / height);
        const QPointF origin((this->width() - width * scale) / 2 + pitch * scale / 2,
                             (this->height() - height * scale) / 2 + 1.5 * pitch * scale);
        const auto at = [&](int lamp) {
            return origin + QPointF(layout.lamps[lamp].x() * layout.aspect, layout.lamps[lamp].y()) * scale;
        };
        const double key = std::max(2.0, pitch * scale * 0.82);
        const auto colors = graph_.previewColors();
        const QColor dark = palette().color(QPalette::Mid);
        for (int i = 0; i < layout.lamps.size(); ++i) {
            if (!layout.keys.isEmpty() && layout.keys[i] == 0) continue;
            const QPointF c = at(i);
            painter.setPen(Qt::NoPen);
            painter.setBrush(i < colors.size() ? QColor(colors[i]) : dark);
            painter.drawRoundedRect(QRectF(c.x() - key / 2, c.y() - key / 2, key, key), key / 5, key / 5);
        }
        const auto &slots = graph_.columns();
        const auto &sensors = graph_.config().sensors;
        QSet<int> taken;
        for (const Sensor &s : sensors)
            if (s.slot >= 0 && s.slot < slots.size()) taken.insert(s.slot);
        for (int i = 0; i < slots.size(); ++i) {
            if (taken.contains(i) || std::any_of(taken.cbegin(), taken.cend(), [&](int t) { return overlaps(slots[t], slots[i]); }))
                continue;
            painter.setPen(QPen(palette().color(QPalette::PlaceholderText), 1, Qt::DotLine));
            const auto &pairs = slots[i].pairs;
            painter.drawLine((at(pairs.first()[0]) + at(pairs.first()[1])) / 2, (at(pairs.last()[0]) + at(pairs.last()[1])) / 2);
        }
        for (int n = 0; n < sensors.size(); ++n) {
            if (sensors[n].slot < 0 || sensors[n].slot >= slots.size()) continue;
            QRectF box;
            for (const auto &pair : slots[sensors[n].slot].pairs)
                for (int lamp : pair) box |= QRectF(at(lamp) - QPointF(key / 2, key / 2), QSizeF(key, key));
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
    slots_ = plan(layout_);
    for (const Sensor &s : config_.sensors) live_[s.id].since = clock_.elapsed();
    place();
    timer_.setInterval(SampleMs);
    connect(&timer_, &QTimer::timeout, this, &SensorGraph::sample);
    timer_.start();
    connect(&access_, &LightingAccess::changed, this, &SensorGraph::changed);
}

void SensorGraph::setLayout(const QJsonObject &status) {
    const auto layout = lighting::streamLayout(status);
    if (layout.lamps.isEmpty()) return;
    const QJsonObject keep{{"lamps", status.value("lamps")}, {"layout", status.value("layout")},
                           {"min_update_us", status.value("min_update_us")}};
    guiSettings().setValue(QLatin1String(LayoutKey), QJsonDocument(keep).toJson(QJsonDocument::Compact));
    if (layout.lamps == layout_.lamps && layout.keys == layout_.keys) return;
    layout_ = layout;
    slots_ = plan(layout_);
    place();
    guiSettings().setValue(QLatin1String(ConfigKey), QJsonDocument(toJson(config_)).toJson(QJsonDocument::Compact));
    Q_EMIT changed();
}

bool SensorGraph::free(int slot, int except) const {
    if (slot < 0 || slot >= slots_.size()) return false;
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
        bool shared = s.slot < 0 || s.slot >= slots_.size();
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
        if (slot < 0) {
            notice_ = tr("No room for another column on the keyboard. Remove a sensor first.");
            Q_EMIT changed();
            return false;
        }
    }
    notice_.clear();
    live_[id] = {std::nullopt, std::nullopt, -1, clock_.elapsed()};
    update([&](Config &c) { c.sensors.append({id, slot, DefaultLow, DefaultHigh}); });
    return true;
}

bool SensorGraph::drawing() const {
    return config_.enabled && std::any_of(config_.sensors.cbegin(), config_.sensors.cend(),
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
    for (const Sensor &s : config_.sensors) {
        if (s.slot < 0 || s.slot >= slots_.size()) continue;
        Live &live = live_[s.id];
        // Until the first valid reading, and after StaleMs without one, the effect shows where the column was.
        if (!live.sample || now - live.sampledAt > StaleMs) {
            live.shown.reset();
            continue;
        }
        live.shown = config_.smooth && live.shown ? smooth(*live.shown, *live.sample, seconds) : *live.sample;
        const double p = scaled(*live.shown, s.low, s.high);
        const auto &pairs = slots_[s.slot].pairs;
        const QRgb c = color(p);
        for (int i = 0; i < height(p, int(pairs.size())); ++i) {
            colors.insert(pairs[i][0], c);
            colors.insert(pairs[i][1], c);
        }
    }
    QByteArray out = frame;
    lighting::overlay(out, colors);
    return out;
}

void SensorGraph::shown(const QByteArray &frame) {
    shownFrame_ = frame;
    shownAt_ = clock_.elapsed();
    for (const auto &panel : panels_)
        if (panel && panel->isVisible())
            for (auto *preview : panel->findChildren<QWidget *>(QStringLiteral("lampPreview"))) preview->update();
}

QVector<QRgb> SensorGraph::previewColors() const {
    if (shownAt_ < 0 || clock_.elapsed() - shownAt_ > 1000) return {};
    return lighting::frameColors(shownFrame_);
}

// Readings are needed while the columns are drawn or the sensor list is on screen.
void SensorGraph::sample() {
    if (!config_.enabled || sampling_) return;
    const qint64 now = clock_.elapsed();
    const bool panelShown = std::any_of(panels_.cbegin(), panels_.cend(), [](const QPointer<QWidget> &p) { return p && p->isVisible(); });
    if (!panelShown && (composedAt_ < 0 || now - composedAt_ > 1000)) return;
    // After a pause the old readings say nothing about now: wait for fresh ones.
    if (sampledAt_ < 0 || now - sampledAt_ > 3 * SampleMs)
        for (auto &live : live_) live = {std::nullopt, std::nullopt, -1, now};
    sampledAt_ = now;
    sampling_ = true;
    QPointer<SensorGraph> self(this);
    QThreadPool::globalInstance()->start([self] {
        const auto sensors = sysinfo::temperatureSensors();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, sensors] {
            if (self) self->sampled(sensors);
        });
    });
}

void SensorGraph::sampled(const QList<sysinfo::TemperatureSensor> &sensors) {
    sampling_ = false;
    available_ = sensors;
    const qint64 now = clock_.elapsed();
    for (const auto &sensor : sensors) {
        if (!valid(sensor.celsius)) continue;
        auto &live = live_[sensor.id];
        live.sample = sensor.celsius;
        live.sampledAt = now;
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
    toggle->setToolTip(tr("Draw temperature columns over the running live effect."));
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

QWidget *SensorGraph::panel(QWidget *parent) {
    auto *panel = new QWidget(parent);
    panels_.append(panel);
    auto *outer = new QVBoxLayout(panel);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *columns = new QHBoxLayout;
    outer->addLayout(columns);

    auto *left = new QVBoxLayout;
    auto *list = new QTreeWidget(panel);
    list->setHeaderLabels({tr("Hardware"), tr("Sensor"), tr("°C")});
    list->setRootIsDecorated(false);
    list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    list->setMinimumHeight(150);
    auto *capacity = new QLabel(panel);
    capacity->setWordWrap(true);
    capacity->setProperty("role", "muted");
    left->addWidget(list, 1);
    left->addWidget(capacity);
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
            update([&](Config &c) { c.sensors.removeIf([&](const Sensor &s) { return s.id == id; }); });
        } else Q_EMIT changed();
    });

    // The per-sensor rows are rebuilt when sensors, places or the layout change, and only updated otherwise,
    // so a spin box being edited keeps its focus.
    auto structure = std::make_shared<QString>();
    const auto refresh = [this, panel, list, capacity, rows, grid, structure] {
        panel->setVisible(config_.enabled);
        panel->setEnabled(access_.granted());
        if (!config_.enabled) return;
        {
            const QSignalBlocker blocked(list);
            QHash<QString, QTreeWidgetItem *> items;
            for (int i = 0; i < list->topLevelItemCount(); ++i)
                items.insert(list->topLevelItem(i)->data(0, Qt::UserRole).toString(), list->topLevelItem(i));
            for (const auto &s : available_) {
                auto *item = items.take(s.id);
                if (!item) {
                    item = new QTreeWidgetItem(list, {s.hardware, s.name, {}});
                    item->setData(0, Qt::UserRole, s.id);
                    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                }
                item->setText(2, valid(s.celsius) ? QString::number(*s.celsius, 'f', 0) : QStringLiteral("—"));
                const bool chosen = std::any_of(config_.sensors.cbegin(), config_.sensors.cend(), [&](const Sensor &c) { return c.id == s.id; });
                item->setCheckState(0, chosen ? Qt::Checked : Qt::Unchecked);
            }
            qDeleteAll(items);
        }
        int open = 0;
        for (int i = 0; i < slots_.size(); ++i)
            if (free(i, -1)) ++open;
        capacity->setText(!notice_.isEmpty() ? notice_
                          : slots_.isEmpty() ? tr("Columns are placed once the key layout is known.")
                          : open ? tr("Room for %n more column(s) on the keyboard.", nullptr, open)
                                 : tr("No room for another column on the keyboard."));

        QString shape = QString::number(slots_.size());
        for (const Sensor &s : config_.sensors) shape += QStringLiteral("|%1@%2").arg(s.id).arg(s.slot);
        if (shape != *structure) {
            *structure = shape;
            while (auto *child = grid->takeAt(0)) {
                delete child->widget();
                delete child;
            }
            if (!config_.sensors.isEmpty()) {
                int column = 0;
                for (const QString &h : {QString(), tr("Sensor"), tr("Place"), tr("Low °C"), tr("High °C"), tr("Reading")}) {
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
                auto *low = new QSpinBox(rows), *high = new QSpinBox(rows);
                low->setRange(-20, s.high - 1);
                high->setRange(s.low + 1, 150);
                low->setValue(s.low);
                high->setValue(s.high);
                for (auto *box : {low, high}) {
                    box->setSuffix(QStringLiteral(" °C"));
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
            // Names arrive with the first reading of the sensor list.
            if (auto *name = rows->findChild<QLabel *>(QStringLiteral("title:") + s.id)) name->setText(title(s.id));
            auto *reading = rows->findChild<QLabel *>(QStringLiteral("reading:") + s.id);
            if (!reading) continue;
            const auto it = live_.constFind(s.id);
            const bool fresh = it != live_.cend() && it->sample && clock_.elapsed() - it->sampledAt <= StaleMs;
            reading->setText(fresh ? QStringLiteral("%1 °C").arg(*it->sample, 0, 'f', 0)
                             : stale(s.id) ? tr("No data") : QStringLiteral("…"));
        }
        for (auto *preview : panel->findChildren<QWidget *>(QStringLiteral("lampPreview"))) preview->update();
    };
    connect(this, &SensorGraph::changed, panel, refresh);
    refresh();
    return panel;
}
