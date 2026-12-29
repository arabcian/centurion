#include "resourcereactive.h"
#include "pageparts.h"
#include "glyphs.h"
#include "lightingaccess.h"
#include "onscreen.h"
#include "theme.h"

#include <QButtonGroup>
#include <QColorDialog>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QSlider>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <memory>

namespace resourcereactive {

namespace {
QJsonObject encodeStyle(const Style &s) {
    QJsonArray colors;
    for (QRgb color : s.colors) colors.append(QColor(color).name());
    return {{"colors", colors}, {"midpoint", s.midpoint}, {"idle", s.idle},
            {"reverse", s.reverse}, {"middle", s.middle}, {"display", int(s.display)}};
}

Style decodeStyle(const QJsonObject &o) {
    Style s;
    const auto colors = o.value("colors").toArray();
    if (colors.size() == 2 || colors.size() == 3) {
        for (const auto &item : colors) {
            const QColor color(item.toString());
            if (!color.isValid()) {
                s.colors.clear();
                break;
            }
            s.colors.append(color.rgb());
        }
    }
    s.midpoint = std::clamp(o.value("midpoint").toInt(50), 1, 99);
    s.idle = std::clamp(o.value("idle").toInt(30), 0, 100);
    s.reverse = o.value("reverse").toBool();
    s.middle = o.value("middle").toBool();
    const int display = o.value("display").toInt();
    if (display >= 0 && display <= int(Display::Solid)) s.display = Display(display);
    return s;
}

QList<int> parseKeys(const QJsonValue &value) {
    QList<int> keys;
    for (const auto &item : value.toArray()) {
        const int key = item.toInt();
        // Negative ids are lamps of a keyboard that reports no key usages (lampcanvas::keys()).
        const bool valid = lampcanvas::stripOf(key) || (key > 0 ? key <= 0x400ff && (key & 0xff) : key < 0 && key >= -lighting::MaxLamps);
        // Older settings name a strip as a whole: all its lights.
        for (int id : lampcanvas::lightsOf(key) ? lampcanvas::lightIds(key) : valid ? QList<int>{key} : QList<int>{})
            if (!keys.contains(id)) keys.append(id);
    }
    return keys;
}

QJsonArray keyArray(const QList<int> &keys) {
    QJsonArray out;
    for (int key : keys) out.append(key);
    return out;
}

// The range a source can be set to: percentages 0–100, temperatures -20–150 °C.
bool validRange(const QString &id, int low, int high) {
    const bool percent = lightingsources::percentSource(id);
    return high > low && low >= (percent ? 0 : -20) && high <= (percent ? 100 : 150);
}

// Each key belongs to one indicator: the first that names it keeps it.
void dropShared(QList<Indicator> &indicators) {
    QSet<int> taken;
    for (Indicator &indicator : indicators) {
        indicator.keys.removeIf([&](int key) { return taken.contains(key); });
        for (int key : indicator.keys) taken.insert(key);
    }
}
}

QJsonObject toJson(const Config &config) {
    QJsonArray indicators;
    for (const Indicator &i : config.indicators)
        indicators.append(QJsonObject{{"id", i.id}, {"low", i.low}, {"high", i.high}, {"keys", keyArray(i.keys)},
                                      {"style", encodeStyle(i.style)}});
    return {{"indicators", indicators}, {"preset", config.smooth ? "smooth" : "instant"},
            {"background", QColor(config.background).name()}};
}

Config fromJson(const QJsonObject &o) {
    Config config;
    config.smooth = o.value("preset").toString(QStringLiteral("smooth")) != QLatin1String("instant");
    const QColor background(o.value("background").toString());
    if (background.isValid()) config.background = background.rgb();
    for (const auto &value : o.value("indicators").toArray()) {
        const auto entry = value.toObject();
        Indicator i = indicator(entry.value("id").toString());
        if (i.id.isEmpty() || std::any_of(config.indicators.cbegin(), config.indicators.cend(),
                                          [&](const Indicator &c) { return c.id == i.id; }))
            continue;
        const int low = entry.value("low").toInt(i.low), high = entry.value("high").toInt(i.high);
        if (validRange(i.id, low, high)) i.low = low, i.high = high;
        i.style = decodeStyle(entry.value("style").toObject());
        i.keys = parseKeys(entry.value("keys"));
        config.indicators.append(i);
    }
    dropShared(config.indicators);
    return config;
}

std::optional<Config> migrate(const QJsonObject &sensorGraph) {
    Config config;
    config.smooth = sensorGraph.value("preset").toString() == QLatin1String("smooth");
    for (const auto &value : sensorGraph.value("sensors").toArray()) {
        const auto sensor = value.toObject();
        const auto keys = parseKeys(sensor.value("resource_keys"));
        const QString id = sensor.value("id").toString();
        if (keys.isEmpty() || id.isEmpty()) continue;
        Indicator i = indicator(id);
        const int low = sensor.value("low").toInt(i.low), high = sensor.value("high").toInt(i.high);
        if (validRange(id, low, high)) i.low = low, i.high = high;
        i.keys = keys;
        config.indicators.append(i);
    }
    const auto battery = parseKeys(sensorGraph.value("battery_keys"));
    if (sensorGraph.value("battery").toBool() && !battery.isEmpty()) {
        Indicator i = indicator(QStringLiteral("battery/charge"));
        i.keys = battery;
        config.indicators.append(i);
    }
    if (config.indicators.isEmpty()) return std::nullopt;
    dropShared(config.indicators);
    return config;
}

Config defaults() {
    Config config;
    Indicator cpu = indicator(QStringLiteral("cpu/usage"));
    for (int usage = 0x1e; usage <= 0x27; ++usage) cpu.keys.append(usage);  // 1 … 0
    Indicator memory = indicator(QStringLiteral("memory/usage"));
    memory.keys = {0x14, 0x1a, 0x08, 0x15, 0x17, 0x1c, 0x18, 0x0c, 0x12, 0x13};  // Q … P
    config.indicators = {cpu, memory};
    return config;
}

Indicator indicator(const QString &id) {
    if (lightingsources::percentSource(id)) return {id, 0, 100, {}};
    return {id, 40, 90, {}};
}

QList<QVector<int>> fillOrder(const QList<lampcanvas::Key> &caps, const QList<int> &keys, bool middle) {
    QList<const lampcanvas::Key *> chosen;
    QVector<double> heights;
    for (const auto &cap : caps) {
        heights.append(cap.rect.height());
        if (keys.contains(cap.id)) chosen.append(&cap);
    }
    if (chosen.isEmpty()) return {};
    std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
    const double rowStep = heights[heights.size() / 2] / 3;
    // Bottom row first; a new row starts where the centres step up by more than a third of a key.
    std::sort(chosen.begin(), chosen.end(), [](const auto *a, const auto *b) {
        return a->rect.center().y() != b->rect.center().y() ? a->rect.center().y() > b->rect.center().y()
                                                            : a->rect.center().x() < b->rect.center().x();
    });
    QList<QVector<int>> out;
    for (qsizetype start = 0; start < chosen.size();) {
        qsizetype end = start + 1;
        while (end < chosen.size() && chosen[end - 1]->rect.center().y() - chosen[end]->rect.center().y() <= rowStep) ++end;
        std::sort(chosen.begin() + start, chosen.begin() + end,
                  [](const auto *a, const auto *b) { return a->rect.center().x() < b->rect.center().x(); });
        if (middle) {
            // The key in the middle (or the two beside it), then outwards one key on either side.
            for (qsizetype l = (start + end - 1) / 2, h = (start + end) / 2; h < end; --l, ++h)
                out.append(l == h ? chosen[l]->lamps : chosen[l]->lamps + chosen[h]->lamps);
        } else {
            for (qsizetype i = start; i < end; ++i) out.append(chosen[i]->lamps);
        }
        start = end;
    }
    return out;
}

void addStrips(QList<QVector<int>> &order, const QList<lampcanvas::Key> &strips, const QList<int> &keys, bool middle) {
    for (int strip : {lampcanvas::RearStrip, lampcanvas::FrontStrip}) {
        QList<const lampcanvas::Key *> lights;
        for (const auto &light : strips)
            if (lampcanvas::stripOf(light.id) == strip && keys.contains(light.id)) lights.append(&light);
        const qsizetype n = lights.size();
        if (order.isEmpty()) order.resize(middle ? (n + 1) / 2 : n);
        // A light joins the step its middle lies in; from the middle, both halves count outwards.
        for (qsizetype i = 0; i < n; ++i)
            order[middle ? std::abs(2 * i + 1 - n) * order.size() / n : (2 * i + 1) * order.size() / (2 * n)] += lights[i]->lamps;
    }
}

double level(double value, int low, int high) {
    if (high <= low || !std::isfinite(value)) return 0;
    return std::clamp((value - low) / double(high - low), 0.0, 1.0);
}

QRgb blend(QRgb a, QRgb b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    const auto channel = [t](int from, int to) { return int(std::lround(from + (to - from) * t)); };
    return qRgb(channel(qRed(a), qRed(b)), channel(qGreen(a), qGreen(b)), channel(qBlue(a), qBlue(b)));
}

QRgb levelColor(double p, bool battery) {
    static constexpr QRgb stops[] = {0x16c45a, 0xf2cc0c, 0xf47a12, 0xe8262e};  // green, yellow, orange, red
    double at = std::clamp(battery ? 1.0 - p : p, 0.0, 1.0) * 3;
    const int i = std::min(2, int(at));
    return blend(stops[i], stops[i + 1], at - i);
}

QRgb scaleColor(double p, bool battery, const Style &style) {
    if (style.colors.size() == 2) return blend(style.colors.first(), style.colors.last(), p);
    if (style.colors.size() != 3) return levelColor(p, battery);
    const double mid = std::clamp(style.midpoint, 1, 99) / 100.0;
    return p <= mid ? blend(style.colors[0], style.colors[1], p / mid)
                    : blend(style.colors[1], style.colors[2], (p - mid) / (1.0 - mid));
}

static bool liveColor(const Style &style, bool battery, qsizetype count) {
    return count == 1 || style.display == Display::Solid || style.display == Display::LiveBar
        || (style.display == Display::Automatic && (battery || !style.colors.isEmpty()));
}

QRgb idleColor(QRgb identity) {
    return blend(0x000000, identity, 0.3);
}

// Shared by the real lamps and the editor's simulated keys. Keep the legacy
// meter's centre samples, but include both endpoints for a custom scale.
static QRgb keyColor(const Style &style, bool battery, QRgb idle, qsizetype k, qsizetype n, double fill) {
    double place = fill / double(n);
    if (!liveColor(style, battery, n))
        place = style.colors.isEmpty() ? (k + 0.5) / double(n) : double(k) / double(n - 1);
    const double coverage = style.display == Display::Solid ? 1.0 : fill - double(k);
    return blend(idle, scaleColor(place, battery, style), coverage);
}

QHash<int, QRgb> paint(const lighting::LampLayout &layout, const QList<QList<QVector<int>>> &orders,
                       const QList<std::optional<double>> &fills, const QList<bool> &battery, QRgb background,
                       const QList<Indicator> &indicators) {
    const Style standard;
    QHash<int, QRgb> colors;
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) colors.insert(lamp, background);
    for (qsizetype i = 0; i < orders.size(); ++i) {
        const auto &order = orders[i];
        const qsizetype n = order.size();
        const Style &style = i < indicators.size() ? indicators[i].style : standard;
        const QRgb idle = blend(0, lampcanvas::identity(int(i)).rgb(), style.idle / 100.0);
        const bool reading = i < fills.size() && fills[i].has_value();
        const double fill = reading ? *fills[i] : 0.0;
        const bool isBattery = i < battery.size() && battery[i];
        for (qsizetype k = 0; k < n; ++k) {
            const QRgb c = reading ? keyColor(style, isBattery, idle, k, n, fill) : idle;
            for (int lamp : order[k])
                if (lamp >= 0 && lamp < layout.lamps.size()) colors.insert(lamp, c);
        }
    }
    return colors;
}

double glide(double shown, double target, double seconds) {
    return target + (shown - target) * std::exp(-std::max(0.0, seconds) / (target > shown ? 0.4 : 1.2));
}

double breath(double seconds) { return 0.8 + 0.2 * std::cos(std::numbers::pi * seconds); }

} // namespace resourcereactive

using namespace resourcereactive;

namespace {
constexpr auto ConfigKey = "lighting/resource_reactive";
constexpr auto SensorGraphKey = "lighting/sensor_graph";
constexpr auto LayoutKey = "lighting/lamp_layout";

QSettings guiSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}

// Calls `tick` every `ms` only while `page` can be seen, and once at once when it appears.
void whileShown(QWidget *page, int ms, std::function<void()> tick) {
    auto *timer = new QTimer(page);
    timer->setInterval(ms);
    QObject::connect(timer, &QTimer::timeout, page, [page, timer, tick] {
        if (onscreen::visible(page)) tick();
        else timer->stop();
    });
    onscreen::whenShown(page, [timer, tick] {
        timer->start();
        tick();
    });
}

QString withUnit(double value, bool percent) {
    return percent ? ResourceReactive::tr("%1 %").arg(value, 0, 'f', 0) : QStringLiteral("%1 °C").arg(value, 0, 'f', 0);
}

// A percent spin box in the language's own order, as withUnit writes it ("50 %", in Turkish "%50").
void percentAffixes(QSpinBox *box) {
    const QString pattern = ResourceReactive::tr("%1 %");
    const qsizetype at = pattern.indexOf(QLatin1String("%1"));
    box->setPrefix(at < 0 ? QString() : pattern.left(at));
    box->setSuffix(at < 0 ? QStringLiteral(" %") : pattern.mid(at + 2));
}

QColor themed(const char *hex) { return QColor(QString::fromLatin1(hex)); }

// The keys of the quick selection buttons, by HID usage range.
QList<QPair<QString, std::function<bool(int)>>> keyGroups() {
    return {{ResourceReactive::tr("Number row"), [](int u) { return u >= 0x1e && u <= 0x27; }},
            {ResourceReactive::tr("Letters"), [](int u) { return u >= 0x04 && u <= 0x1d; }},
            {ResourceReactive::tr("Function keys"), [](int u) { return (u >= 0x3a && u <= 0x45) || (u >= 0x68 && u <= 0x73); }},
            {ResourceReactive::tr("Numpad"), [](int u) { return (u >= 0x53 && u <= 0x63) || u == 0x67; }},
            {ResourceReactive::tr("Arrow keys"), [](int u) { return u >= 0x4f && u <= 0x52; }}};
}

// A horizontal bar: the indicator's level over a track, in the colours the keys get.
class Gauge : public QWidget {
public:
    explicit Gauge(QWidget *parent) : QWidget(parent) { setFixedHeight(8); }
    void set(std::optional<double> p, bool battery, const Style &style, qsizetype count) {
        const bool live = liveColor(style, battery, count);
        if (p == p_ && battery == battery_ && style == style_ && live == live_) return;
        style_ = style;
        live_ = live;
        p_ = p;
        battery_ = battery;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(Qt::NoPen);
        painter.setBrush(themed(theme::WELL));
        painter.drawRoundedRect(r, r.height() / 2, r.height() / 2);
        if (!p_) return;
        const bool solid = style_.display == resourcereactive::Display::Solid;
        const bool reverse = style_.reverse && !solid;
        QLinearGradient fill(reverse ? r.topRight() : r.topLeft(), reverse ? r.topLeft() : r.topRight());
        for (double at : {0.0, 1.0 / 3, style_.midpoint / 100.0, 2.0 / 3, 1.0})
            fill.setColorAt(at, QColor(scaleColor(live_ ? *p_ : at, battery_, style_)));
        painter.setBrush(theme::richGraphics() ? QBrush(fill) : QBrush(QColor(scaleColor(*p_, battery_, style_))));
        const double width = r.width() * (solid ? 1.0 : *p_);
        painter.setClipRect(QRectF(reverse ? r.right() - width : r.left(), r.top(), width, r.height()));
        painter.drawRoundedRect(r, r.height() / 2, r.height() / 2);
    }

private:
    std::optional<double> p_;
    bool battery_ = false;
    bool live_ = false;
    Style style_;
};

// One indicator in the list: click it to edit its keys.
class IndicatorCard : public QFrame {
public:
    IndicatorCard(std::function<void()> chosen, QWidget *parent) : QFrame(parent), chosen_(std::move(chosen)) {
        setObjectName(QStringLiteral("rrIndicator"));
        setCursor(Qt::PointingHandCursor);
    }

protected:
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && chosen_) chosen_();
        QFrame::mousePressEvent(e);
    }

private:
    std::function<void()> chosen_;
};

QString cardSheet() {
    // Experimental: a glass card on the panel; the chosen one is lit and rimmed in the accent.
    if (theme::experimentalEnabled())
        return QStringLiteral(
                   "QFrame#rrIndicator{background:rgba(%1,18);border:1px solid rgba(%1,30);border-radius:14px}"
                   "QFrame#rrIndicator[selected=\"true\"]{background:rgba(%1,34);border:1px solid %2}"
                   "QFrame#rrIndicator QLabel{background:transparent;border:none}")
            .arg([] { const QColor c = dials::light() ? QColor(255, 255, 255) : dials::token(theme::FG);
                      return QStringLiteral("%1,%2,%3").arg(c.red()).arg(c.green()).arg(c.blue()); }(), theme::ACCENT);
    return QStringLiteral(
               "QFrame#rrIndicator{background:%1;border:1px solid %2;border-radius:10px}"
               "QFrame#rrIndicator[selected=\"true\"]{background:%3;border:2px solid %4}"
               "QFrame#rrIndicator QLabel{background:transparent;border:none}")
        .arg(theme::BG2, theme::BORDER_SOFT, theme::BG3, theme::ACCENT);
}
}

ResourceReactive::ResourceReactive(LightingAccess &access, LightingSources &sources, QObject *parent)
    : QObject(parent), access_(access), sources_(sources) {
    auto settings = guiSettings();
    const QByteArray saved = settings.value(QLatin1String(ConfigKey)).toByteArray();
    // Saved text that is not a JSON object is damaged: start over as if nothing had been saved.
    const QJsonDocument document = QJsonDocument::fromJson(saved);
    if (document.isObject()) {
        config_ = fromJson(document.object());
    } else {
        const auto old = QJsonDocument::fromJson(settings.value(QLatin1String(SensorGraphKey)).toByteArray()).object();
        config_ = migrate(old).value_or(defaults());
        settings.setValue(QLatin1String(ConfigKey), QJsonDocument(toJson(config_)).toJson(QJsonDocument::Compact));
    }
    layout_ = lighting::streamLayout(QJsonDocument::fromJson(settings.value(QLatin1String(LayoutKey)).toByteArray()).object());
    rebuild();
    connect(&sources_, &LightingSources::sampled, this, &ResourceReactive::changed);
    connect(&access_, &LightingAccess::changed, this, &ResourceReactive::changed);
}

void ResourceReactive::rebuild() {
    caps_ = lampcanvas::keys(layout_);
    lights_ = lampcanvas::strips(layout_, caps_);
    orders_.clear();
    for (const Indicator &i : config_.indicators) {
        auto order = fillOrder(caps_, i.keys, i.style.middle);
        addStrips(order, lights_, i.keys, i.style.middle);
        if (i.style.reverse) std::reverse(order.begin(), order.end());
        orders_.append(order);
    }
    selected_ = std::clamp(selected_, 0, std::max(0, int(config_.indicators.size()) - 1));
}

QList<int> ResourceReactive::lightsOf(int strip) const {
    QList<int> ids;
    for (const auto &light : lights_)
        if (lampcanvas::stripOf(light.id) == strip) ids.append(light.id);
    return ids;
}

void ResourceReactive::setLayout(const lighting::LampLayout &layout) {
    if (layout.lamps.isEmpty() || (layout.lamps == layout_.lamps && layout.keys == layout_.keys && layout.aspect == layout_.aspect))
        return;
    layout_ = layout;
    rebuild();
    Q_EMIT changed();
}

QByteArray ResourceReactive::compose() {
    if (layout_.lamps.isEmpty()) return {};
    const qint64 now = sources_.now();
    const double seconds = composedAt_ >= 0 ? (now - composedAt_) / 1000.0 : 0;
    composedAt_ = now;
    sources_.demand();
    QList<std::optional<double>> fills;
    QList<bool> battery;
    for (qsizetype i = 0; i < config_.indicators.size(); ++i) {
        const Indicator &indicator = config_.indicators[i];
        battery.append(indicator.id.startsWith(QLatin1String("battery/")));
        const auto reading = sources_.reading(indicator.id);
        // No reading (yet, or for StaleMs): the indicator's keys only show where it is.
        if (!reading || now - reading->at > lightingsources::StaleMs) {
            shown_.remove(indicator.id);
            over_.remove(indicator.id);
            fills.append(std::nullopt);
            continue;
        }
        const auto previous = shown_.constFind(indicator.id);
        const double value = config_.smooth && previous != shown_.cend()
            ? glide(*previous, reading->value, seconds)
            : reading->value;
        shown_[indicator.id] = value;
        // Over the end of its range the gauge breathes until it is 5 % of the range below it. A battery has no such end.
        if (reading->value > indicator.high && !battery.last()) {
            if (!over_.contains(indicator.id)) over_[indicator.id] = now;
        } else if (reading->value < indicator.high - 0.05 * (indicator.high - indicator.low)) {
            over_.remove(indicator.id);
        }
        fills.append(level(value, indicator.low, indicator.high) * double(orders_.value(i).size()));
    }
    QByteArray frame(layout_.lamps.size() * 6, '0');
    frame += '\n';
    auto colors = paint(layout_, orders_, fills, battery, config_.background, config_.indicators);
    for (qsizetype i = 0; i < orders_.size(); ++i) {
        const auto since = over_.constFind(config_.indicators[i].id);
        if (since == over_.cend()) continue;
        for (const auto &lamps : orders_[i])
            for (int lamp : lamps) colors[lamp] = blend(0, colors[lamp], breath((now - *since) / 1000.0));
    }
    lighting::overlay(frame, colors);
    return frame;
}

void ResourceReactive::shown(const QByteArray &frame) {
    shownFrame_ = frame;
}

void ResourceReactive::setRunning(bool running) {
    if (running_ == running) return;
    running_ = running;
    if (!running) shownFrame_.clear();
    Q_EMIT changed();
}

QVector<QRgb> ResourceReactive::previewColors() {
    if (running_ && !shownFrame_.isEmpty()) return lighting::frameColors(shownFrame_);
    return lighting::frameColors(compose());
}

void ResourceReactive::update(const std::function<void(Config &)> &edit) {
    if (!access_.granted()) {
        Q_EMIT changed();  // puts the refused edit back in the controls
        return;
    }
    Config next = config_;
    edit(next);
    if (next == config_) return;
    const QString chosen = selected_ < config_.indicators.size() ? config_.indicators[selected_].id : QString();
    config_ = next;
    for (qsizetype i = 0; i < config_.indicators.size(); ++i)
        if (config_.indicators[i].id == chosen) selected_ = int(i);  // one before it may have been removed
    rebuild();
    guiSettings().setValue(QLatin1String(ConfigKey), QJsonDocument(toJson(config_)).toJson(QJsonDocument::Compact));
    Q_EMIT changed();
}

void ResourceReactive::addIndicator(const QString &id) {
    const auto it = std::find_if(config_.indicators.cbegin(), config_.indicators.cend(), [&](const Indicator &i) { return i.id == id; });
    if (it != config_.indicators.cend()) {
        select(int(it - config_.indicators.cbegin()));
        return;
    }
    const auto before = config_.indicators.size();
    update([&](Config &c) { c.indicators.append(indicator(id)); });
    if (config_.indicators.size() > before) select(int(config_.indicators.size()) - 1);
}

void ResourceReactive::removeIndicator(const QString &id) {
    update([&](Config &c) { c.indicators.removeIf([&](const Indicator &i) { return i.id == id; }); });
}

void ResourceReactive::select(int index) {
    index = std::clamp(index, 0, std::max(0, int(config_.indicators.size()) - 1));
    if (index == selected_) return;
    selected_ = index;
    Q_EMIT changed();
}

void ResourceReactive::assign(int key, bool on) {
    if (selected_ < 0 || selected_ >= config_.indicators.size()) return;
    const int target = selected_;
    update([&](Config &c) {
        if (!on) {
            c.indicators[target].keys.removeAll(key);
            return;
        }
        for (Indicator &i : c.indicators) i.keys.removeAll(key);
        c.indicators[target].keys.append(key);
    });
}

void ResourceReactive::toggleKeys(const QList<int> &keys) {
    if (selected_ < 0 || selected_ >= config_.indicators.size() || keys.isEmpty()) return;
    const int target = selected_;
    const auto &own = config_.indicators[target].keys;
    const bool all = std::all_of(keys.cbegin(), keys.cend(), [&](int key) { return own.contains(key); });
    update([&](Config &c) {
        for (Indicator &i : c.indicators) i.keys.removeIf([&](int key) { return keys.contains(key); });
        if (!all) c.indicators[target].keys.append(keys);
    });
}

void ResourceReactive::setRange(const QString &id, int low, int high) {
    if (!validRange(id, low, high)) return;
    update([&](Config &c) {
        for (Indicator &i : c.indicators)
            if (i.id == id) i.low = low, i.high = high;
    });
}

void ResourceReactive::setSmooth(bool smooth) {
    update([smooth](Config &c) { c.smooth = smooth; });
}

void ResourceReactive::setBackground(QRgb color) {
    update([color](Config &c) { c.background = qRgb(qRed(color), qGreen(color), qBlue(color)); });
}

void ResourceReactive::editStyle(const QString &id, QWidget *parent) {
    if (!access_.granted() || selected_ < 0 || selected_ >= config_.indicators.size()) return;
    const Indicator source = config_.indicators.at(selected_);
    if (source.id != id) return;
    const bool battery = id.startsWith(QLatin1String("battery/"));
    const bool percent = lightingsources::percentSource(id);
    const qsizetype count = orders_.at(selected_).size();
    QDialog dialog(parent->window());
    dialog.setObjectName(QStringLiteral("rrStyle"));
    dialog.setWindowTitle(tr("Colours and fill — %1").arg(sources_.title(id)));
    auto *box = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    box->addLayout(form);
    auto *palette = new QComboBox(&dialog);
    palette->setObjectName(QStringLiteral("rrPalette"));
    palette->addItems({tr("Classic"), tr("Two colours"), tr("Three colours")});
    form->addRow(tr("Palette"), palette);
    auto *swatches = new QHBoxLayout;
    form->addRow(swatches);
    QList<QPushButton *> buttons;
    for (const auto &label : {tr("Low"), tr("Middle"), tr("High")}) {
        auto *button = new QPushButton(label, &dialog);
        button->setObjectName(QStringLiteral("rrColor%1").arg(buttons.size()));
        buttons.append(button);
        swatches->addWidget(button);
    }
    auto *ramp = new QLabel(&dialog);
    ramp->setObjectName(QStringLiteral("rrRamp"));
    ramp->setScaledContents(true);
    ramp->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    ramp->setFixedHeight(16);
    form->addRow(ramp);
    auto *midpoint = new QSpinBox(&dialog);
    midpoint->setObjectName(QStringLiteral("rrMidpoint"));
    midpoint->setRange(1, 99);
    percentAffixes(midpoint);
    auto *middleValue = new QLabel(&dialog);
    middleValue->setObjectName(QStringLiteral("rrMiddleValue"));
    auto *position = new QHBoxLayout;
    position->addWidget(midpoint);
    position->addWidget(middleValue);
    form->addRow(tr("Middle of range"), position);
    auto *display = new QComboBox(&dialog);
    display->setObjectName(QStringLiteral("rrDisplay"));
    display->addItems({tr("Automatic"), tr("Fixed colour per step"), tr("Bar in current colour"),
                       tr("All keys in current colour")});
    form->addRow(tr("Display"), display);
    auto *idle = new QSpinBox(&dialog);
    idle->setObjectName(QStringLiteral("rrIdle"));
    idle->setRange(0, 100);
    percentAffixes(idle);
    form->addRow(tr("Idle brightness"), idle);
    auto *reverse = new QCheckBox(tr("Reverse fill order"), &dialog);
    reverse->setObjectName(QStringLiteral("rrReverse"));
    box->addWidget(reverse);
    auto *middle = new QCheckBox(tr("Fill from the middle to both sides"), &dialog);
    middle->setObjectName(QStringLiteral("rrMiddle"));
    middle->setToolTip(tr("Every row of keys and every light strip fills symmetrically from its middle."));
    box->addWidget(middle);
    auto *sample = new QSlider(Qt::Horizontal, &dialog);
    sample->setObjectName(QStringLiteral("rrSample"));
    sample->setRange(0, 100);
    sample->setValue(50);
    auto *value = new QLabel(&dialog);
    value->setObjectName(QStringLiteral("rrSampleValue"));
    auto *preview = new QHBoxLayout;
    preview->addWidget(new QLabel(tr("Preview"), &dialog));
    preview->addWidget(sample, 1);
    preview->addWidget(value);
    box->addLayout(preview);
    const QRgb identity = lampcanvas::identity(selected_).rgb();
    auto *keys = new QLabel(&dialog);
    keys->setObjectName(QStringLiteral("rrKeys"));
    keys->setScaledContents(true);
    keys->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    keys->setFixedHeight(24);
    box->addWidget(keys);
    auto *actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel
                                         | QDialogButtonBox::RestoreDefaults, &dialog);
    box->addWidget(actions);
    connect(actions, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QList<QRgb> colors;
    const auto load = [&](const Style &s) {
        colors = {scaleColor(0, battery, s), scaleColor(s.midpoint / 100.0, battery, s), scaleColor(1, battery, s)};
        palette->setCurrentIndex(s.colors.isEmpty() ? 0 : int(s.colors.size()) - 1);
        midpoint->setValue(s.midpoint);
        display->setCurrentIndex(int(s.display));
        idle->setValue(s.idle);
        reverse->setChecked(s.reverse);
        middle->setChecked(s.middle);
    };
    load(source.style);
    const auto draft = [&] {
        Style s;
        if (palette->currentIndex() == 1) s.colors = {colors.first(), colors.last()};
        if (palette->currentIndex() == 2) s.colors = colors;
        s.midpoint = midpoint->value();
        s.display = static_cast<resourcereactive::Display>(display->currentIndex());
        s.idle = idle->value();
        s.reverse = reverse->isChecked();
        s.middle = middle->isChecked();
        return s;
    };
    const auto units = [&](double p) {
        return withUnit(source.low + (source.high - source.low) * p, percent);
    };
    const auto refresh = [&] {
        const Style s = draft();
        const bool three = s.colors.size() == 3;
        midpoint->setEnabled(three);
        middleValue->setText(three ? units(s.midpoint / 100.0) : QString());
        for (auto *box : {reverse, middle}) box->setEnabled(s.display != resourcereactive::Display::Solid);
        for (int i = 0; i < 3; ++i) {
            buttons[i]->setVisible(!s.colors.isEmpty() && (i != 1 || three));
            QPixmap icon(24, 16);
            icon.fill(QColor(colors[i]));
            buttons[i]->setIcon(QIcon(icon));
            buttons[i]->setToolTip(QColor(colors[i]).name());
        }
        QPixmap gradient(301, 16);
        {
            QPainter painter(&gradient);
            for (int x = 0; x <= 300; ++x) {
                painter.setPen(QColor(scaleColor(x / 300.0, battery, s)));
                painter.drawLine(x, 0, x, 15);
            }
        }
        ramp->setPixmap(gradient);
        const double p = sample->value() / 100.0;
        value->setText(units(p) + QStringLiteral(" · ") + QColor(scaleColor(p, battery, s)).name());
        // Show a sample row even before the user has assigned keys.
        const int n = !count ? 10 : source.style.middle ? 2 * int(count) : int(count);
        const int pitch = std::max(6, 600 / n);
        QPixmap row(n * pitch, 36);
        row.fill(Qt::transparent);
        QPainter painter(&row);
        painter.setPen(Qt::NoPen);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRgb dim = blend(0, identity, s.idle / 100.0);
        const int steps = s.middle ? (n + 1) / 2 : n;
        for (int i = 0; i < n; ++i) {
            const int x = i * pitch, at = s.middle ? std::abs(2 * i + 1 - n) / 2 : i, k = s.reverse ? steps - at - 1 : at;
            painter.setBrush(QColor(keyColor(s, battery, dim, k, steps, p * steps)));
            painter.drawRoundedRect(QRect(x + 1, 0, pitch - 2, 36), 4, 4);
        }
        painter.end();
        keys->setPixmap(row);
    };
    for (int i = 0; i < 3; ++i) {
        connect(buttons[i], &QPushButton::clicked, &dialog, [&, i] {
            const QColor color = QColorDialog::getColor(QColor(colors[i]), &dialog, buttons[i]->text());
            if (!color.isValid()) return;
            colors[i] = color.rgb();
            refresh();
        });
    }
    for (auto *combo : {palette, display}) connect(combo, &QComboBox::currentIndexChanged, &dialog, refresh);
    for (auto *spin : {midpoint, idle}) connect(spin, &QSpinBox::valueChanged, &dialog, refresh);
    for (auto *check : {reverse, middle}) connect(check, &QCheckBox::toggled, &dialog, refresh);
    connect(sample, &QSlider::valueChanged, &dialog, refresh);
    connect(actions->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dialog, [&] {
        load(Style{});
        refresh();
    });
    refresh();
    // Locked lighting or a removed indicator ends the edit: OK could no longer save it.
    connect(this, &ResourceReactive::changed, &dialog, [this, &dialog, id] {
        if (!access_.granted() || std::none_of(config_.indicators.cbegin(), config_.indicators.cend(),
                                               [&](const Indicator &i) { return i.id == id; }))
            dialog.reject();
    });
    if (dialog.exec() != QDialog::Accepted) return;
    const Style style = draft();
    update([&](Config &c) {
        for (Indicator &i : c.indicators)
            if (i.id == id) i.style = style;
    });
}

QWidget *ResourceReactive::page(QWidget *parent, QWidget *header) {
    auto *page = new QWidget(parent);
    page->setObjectName(QStringLiteral("resourceReactivePage"));
    sources_.watch(page);
    auto *root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(theme::experimentalEnabled() ? theme::GAP_S : theme::GAP_M);

    // ── top: start / stop, response and background ──
    auto *top = new QGroupBox(tr("Resource Reactive"), page);
    glyphs::title(top, "pulse");
    const bool studio = theme::experimentalEnabled();
    auto *topRow = studio ? nullptr : new QHBoxLayout(top);
    if (topRow) {
        topRow->setSpacing(theme::GAP_M);
        topRow->addWidget(header, 1);
    }
    auto *responseLabel = new QLabel(tr("Response"), top);
    responseLabel->setProperty("role", "muted");
    auto *instant = new QPushButton(tr("Instant"), top), *smooth = new QPushButton(tr("Smooth"), top);
    instant->setObjectName(QStringLiteral("rrInstant"));
    smooth->setObjectName(QStringLiteral("rrSmooth"));
    instant->setToolTip(tr("The gauges jump to each new reading."));
    smooth->setToolTip(tr("The gauges glide to each new reading (up in 0.4 s, down in 1.2 s)."));
    auto *response = new QButtonGroup(top);
    for (auto *b : {instant, smooth}) {
        b->setCheckable(true);
        response->addButton(b);
    }
    auto *backgroundLabel = new QLabel(tr("Background"), top);
    backgroundLabel->setProperty("role", "muted");
    auto *background = new QToolButton(top);
    background->setObjectName(QStringLiteral("rrBackground"));
    background->setFixedSize(52, 24);
    background->setToolTip(tr("The colour of every key that is not part of a gauge."));
    background->setPopupMode(QToolButton::MenuButtonPopup);
    auto *backgroundMenu = new QMenu(background);
    backgroundMenu->addAction(tr("White"), this, [this] { setBackground(0xffffff); });
    backgroundMenu->addAction(tr("Warm white"), this, [this] { setBackground(0xffd9a8); });
    backgroundMenu->addAction(tr("Dim white"), this, [this] { setBackground(0x606060); });
    backgroundMenu->addAction(tr("Off"), this, [this] { setBackground(0x000000); });
    background->setMenu(backgroundMenu);
    connect(background, &QToolButton::clicked, page, [this, page] {
        const QColor color = QColorDialog::getColor(QColor(config_.background), page, tr("Background colour"));
        if (color.isValid()) setBackground(color.rgb());
    });
    if (topRow) {
        for (QWidget *w : std::initializer_list<QWidget *>{responseLabel, instant, smooth}) topRow->addWidget(w);
        topRow->addSpacing(theme::GAP_M);
        topRow->addWidget(backgroundLabel);
        topRow->addWidget(background);
    }
    connect(instant, &QPushButton::clicked, this, [this] { setSmooth(false); });
    connect(smooth, &QPushButton::clicked, this, [this] { setSmooth(true); });
    if (!studio) root->addWidget(top);

    // ── body: indicators | keyboard ──
    auto *body = new QHBoxLayout;
    body->setSpacing(theme::GAP_M);
    auto *left = new QGroupBox(tr("Indicators"), page);
    glyphs::title(left, "list");
    left->setObjectName(QStringLiteral("rrIndicators"));
    if (!studio) left->setFixedWidth(400);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setSpacing(theme::GAP_XS);
    auto *add = new QPushButton(tr("Add source…"), left);
    add->setObjectName(QStringLiteral("rrAdd"));
    auto *addMenu = new QMenu(add);
    add->setMenu(addMenu);
    leftLayout->addWidget(add);
    auto *scroll = studio ? pageparts::even(new QScrollArea(left)) : new QScrollArea(left);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *cards = new QWidget(scroll);
    cards->setObjectName(QStringLiteral("rrCards"));
    auto *cardList = new QVBoxLayout(cards);
    cardList->setContentsMargins(0, 0, studio ? 0 : 4, 0);
    cardList->setSpacing(studio ? theme::GAP_S : 6);
    theme::setLiveSheet(cards, cardSheet);
    scroll->setWidget(cards);
    leftLayout->addWidget(scroll, 1);
    auto *empty = new QLabel(tr("Add a source, then click keys on the keyboard to make its gauge."), left);
    empty->setWordWrap(true);
    empty->setProperty("role", "muted");
    leftLayout->addWidget(empty);
    if (!studio) body->addWidget(left);

    auto *right = new QGroupBox(studio ? QString() : tr("Keys"), page);
    if (!studio) glyphs::title(right, "keyboard");
    right->setAccessibleName(tr("Keys"));
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setSpacing(theme::GAP_S);
    auto *editing = studio ? new pageparts::Note(520) : new QLabel(right);
    editing->setParent(right);
    editing->setObjectName(QStringLiteral("rrEditing"));
    editing->setTextFormat(Qt::RichText);
    editing->setWordWrap(true);
    rightLayout->addWidget(editing);
    auto *canvas = new LampCanvas(right);
    canvas->setObjectName(QStringLiteral("rrCanvas"));
    canvas->setPlaceholder(tr("The key layout is read when a live effect starts. Start Resource Reactive once to "
                              "choose keys."));
    rightLayout->addWidget(canvas, 1);
    // Experimental: the key groups stand in a panel of their own, right of the keys as the indicators are left of them.
    auto *groups = studio ? new QGroupBox(tr("Key groups"), page) : nullptr;
    if (groups) glyphs::title(groups, "table");
    QBoxLayout *tools = studio ? static_cast<QBoxLayout *>(new QVBoxLayout(groups)) : new QHBoxLayout;
    tools->setSpacing(studio ? theme::GAP_S : theme::GAP_XS);
    QList<QPushButton *> groupButtons;
    for (const auto &[name, test] : keyGroups()) {
        auto *button = new QPushButton(name, right);
        button->setToolTip(tr("Give these keys to the selected indicator, or take them away if it has them all."));
        if (!studio) tools->addWidget(button, 1);
        button->setProperty("usageGroup", int(groupButtons.size()));
        groupButtons.append(button);
        connect(button, &QPushButton::clicked, this, [this, test = test] {
            QList<int> keys;
            for (const auto &cap : caps_)
                if (cap.usage && test(cap.usage)) keys.append(cap.id);
            toggleKeys(keys);
        });
    }
    // Only on keyboards that have them.
    auto *rearStrip = new QPushButton(tr("Rear strip"), right), *frontStrip = new QPushButton(tr("Front strip"), right);
    rearStrip->setObjectName(QStringLiteral("rrRearStrip"));
    frontStrip->setObjectName(QStringLiteral("rrFrontStrip"));
    for (auto *button : {rearStrip, frontStrip}) {
        button->setToolTip(tr("Give every light of this strip to the selected indicator, or take them away if it has them all. The lights can also be chosen one by one on the drawing; together they show the whole gauge."));
        if (!studio) tools->addWidget(button, 1);
        groupButtons.append(button);
        connect(button, &QPushButton::clicked, this, [this, strip = button == rearStrip ? lampcanvas::RearStrip : lampcanvas::FrontStrip] { toggleKeys(lightsOf(strip)); });
    }
    auto *clear = new QPushButton(tr("Clear"), right);
    clear->setObjectName(QStringLiteral("rrClear"));
    clear->setToolTip(tr("Take every key away from the selected indicator."));
    if (studio) {  // tiles as on the live effects page; a lit one belongs to the selected indicator as a whole
        auto *grid = new QGridLayout;
        grid->setSpacing(theme::GAP_S);
        for (int i = 0; i < groupButtons.size(); ++i) {
            QPushButton *tile = groupButtons[i];
            tile->setCheckable(true);
            tile->setProperty("tile", true);
            tile->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
            tile->setMinimumHeight(34);
            tile->setMaximumHeight(96);
            const bool last = i + 1 == groupButtons.size() && i % 2 == 0;  // an odd one takes the whole row
            grid->addWidget(tile, i / 2, i % 2, 1, last ? 2 : 1);
        }
        for (int c = 0; c < 2; ++c) grid->setColumnStretch(c, 1);
        tools->addLayout(grid, 1);
        tools->addStretch(0);
    }
    tools->addWidget(clear, studio ? 0 : 1);
    connect(clear, &QPushButton::clicked, this, [this] {
        if (selected_ < 0 || selected_ >= config_.indicators.size()) return;
        const int target = selected_;
        update([target](Config &c) { c.indicators[target].keys.clear(); });
    });
    if (!studio) tools->addSpacing(theme::GAP_M);
    const auto zoomKey = [&]() -> QAbstractButton * { return studio ? static_cast<QAbstractButton *>(new QPushButton(right)) : new QToolButton(right); };
    auto *zoomOut = zoomKey(), *zoomIn = zoomKey(), *fit = zoomKey();
    zoomOut->setText(QStringLiteral("−"));
    zoomIn->setText(QStringLiteral("+"));
    fit->setText(tr("Fit"));
    zoomOut->setToolTip(tr("Zoom out (Ctrl+wheel)"));
    zoomIn->setToolTip(tr("Zoom in (Ctrl+wheel)"));
    fit->setToolTip(tr("Show the whole keyboard (double click beside the keys)"));
    if (studio) {
        // The rows above and below the keys stand as on the other two pages, so the keyboard keeps its place.
        using namespace pageparts;
        right->setProperty("bare", true);
        rightLayout->removeWidget(editing);
        rightLayout->insertWidget(0, (new ActionBar(nullptr, editing, strip({zoomOut, zoomIn, fit})))->bare(HEAD_ROW));
        editing->setAlignment(Qt::AlignCenter);
        auto *hint = new Note(560);
        hint->setText(tr("Click keys or strip lights to add or remove them, or drag across several. Numbers show the fill order."));
        hint->setProperty("role", "muted");
        hint->setAlignment(Qt::AlignCenter);
        rightLayout->addWidget((new ActionBar(nullptr, hint, nullptr))->bare(HEAD_ROW));
    } else {
        for (auto *b : {zoomOut, zoomIn, fit}) tools->addWidget(b);
    }
    connect(zoomOut, &QAbstractButton::clicked, canvas, [canvas] { canvas->zoomBy(1 / 1.2); });
    connect(zoomIn, &QAbstractButton::clicked, canvas, [canvas] { canvas->zoomBy(1.2); });
    connect(fit, &QAbstractButton::clicked, canvas, &LampCanvas::fit);
    if (studio) {
        using namespace pageparts;
        delete body;
        canvas->setMinimumHeight(240);
        scroll->setMinimumHeight(210);
        auto *deck = even(new QScrollArea(page));
        deck->setFrameShape(QFrame::NoFrame);
        deck->setWidgetResizable(true);
        deck->setWidget(new Flanks(left, right, groups, KEYBOARD_SIDE, KEYBOARD_MIDDLE));
        root->addWidget(deck, 1);
        for (auto *b : {instant, smooth}) b->setProperty("segmented", true);
        QWidget *state = nullptr;
        for (QWidget *w : header->findChildren<QWidget *>()) if (w->property("rrState").toBool()) state = w;
        root->addWidget(new ActionBar(state, header, strip({responseLabel, instant, smooth, backgroundLabel, background})));
        top->deleteLater();
    } else {
        rightLayout->addLayout(tools);
        body->addWidget(right, 1);
        root->addLayout(body, 1);
    }

    // A press on a key decides what the drag does: add the keys it passes over, or take them away.
    auto adding = std::make_shared<bool>(true);
    connect(canvas, &LampCanvas::keyPressed, this, [this, adding](int key) {
        if (selected_ < 0 || selected_ >= config_.indicators.size()) return;
        *adding = !config_.indicators[selected_].keys.contains(key);
        assign(key, *adding);
    });
    connect(canvas, &LampCanvas::keyDragged, this, [this, adding](int key) { assign(key, *adding); });

    connect(addMenu, &QMenu::aboutToShow, this, [this, addMenu] {
        addMenu->clear();
        const auto &sources = sources_.sources();
        if (sources.isEmpty()) addMenu->addAction(tr("Reading the sensors…"))->setEnabled(false);
        QString group;
        for (const auto &s : sources) {
            if (std::any_of(config_.indicators.cbegin(), config_.indicators.cend(), [&](const Indicator &i) { return i.id == s.id; }))
                continue;
            const QString kind = s.id.section('/', 0, 0);
            const QString section = kind == QLatin1String("cpu") ? tr("Load")
                                  : kind == QLatin1String("gpu") ? tr("GPU")
                                  : kind == QLatin1String("battery") ? tr("Battery")
                                  : kind == QLatin1String("memory") ? tr("Memory")
                                  : kind == QLatin1String("disk") ? tr("Disks") : tr("Temperatures");
            if (section != group) {
                addMenu->addSection(section);
                group = section;
            }
            const QString value = lightingsources::valid(s.value, s.percent) ? withUnit(*s.value, s.percent) : QStringLiteral("—");
            addMenu->addAction(QStringLiteral("%1 · %2\t%3").arg(s.hardware, s.name, value), this, [this, id = s.id] { addIndicator(id); });
        }
    });

    // Cards are rebuilt when the list of indicators changes and only updated otherwise, so a spin box
    // being edited keeps its focus.
    auto structure = std::make_shared<QString>();
    const auto refresh = [this, page, instant, smooth, background, add, cards, cardList, empty, editing, canvas, groupButtons,
                          clear, rearStrip, frontStrip, structure] {
        const bool granted = access_.granted();
        for (QWidget *w : std::initializer_list<QWidget *>{instant, smooth, background, add, cards, clear}) w->setEnabled(granted);
        for (auto *b : groupButtons) b->setEnabled(granted && !config_.indicators.isEmpty() && !caps_.isEmpty());
        if (theme::experimentalEnabled()) {
            const auto &tests = keyGroups();
            const auto mine = config_.indicators.isEmpty() ? QList<int>() : config_.indicators[std::clamp(selected_, 0, int(config_.indicators.size()) - 1)].keys;
            for (auto *b : groupButtons) {
                QList<int> keys;
                if (b == rearStrip || b == frontStrip) keys = lightsOf(b == rearStrip ? lampcanvas::RearStrip : lampcanvas::FrontStrip);
                else for (const auto &cap : caps_)
                    if (cap.usage && std::next(tests.begin(), b->property("usageGroup").toInt())->second(cap.usage)) keys.append(cap.id);
                b->setChecked(!keys.isEmpty() && std::all_of(keys.cbegin(), keys.cend(), [&](int key) { return mine.contains(key); }));
            }
        }
        clear->setEnabled(granted && !config_.indicators.isEmpty());
        rearStrip->setVisible(!lightsOf(lampcanvas::RearStrip).isEmpty());
        frontStrip->setVisible(!lightsOf(lampcanvas::FrontStrip).isEmpty());
        {
            const QSignalBlocker a(instant), b(smooth);
            instant->setChecked(!config_.smooth);
            smooth->setChecked(config_.smooth);
        }
        QPixmap swatch(36, 14);
        swatch.fill(QColor(config_.background));
        background->setIcon(QIcon(swatch));
        background->setIconSize(swatch.size());

        QString shape;
        for (const Indicator &i : config_.indicators) shape += i.id + '|';
        if (shape != *structure) {
            *structure = shape;
            while (auto *child = cardList->takeAt(0)) {
                if (auto *widget = child->widget()) {
                    widget->hide();
                    widget->deleteLater();
                }
                delete child;
            }
            for (int n = 0; n < config_.indicators.size(); ++n) {
                const QString id = config_.indicators[n].id;
                auto *card = new IndicatorCard([this, n] { select(n); }, cards);
                card->setProperty("indicator", id);
                auto *grid = new QGridLayout(card);
                grid->setContentsMargins(10, 5, 8, 5);
                grid->setHorizontalSpacing(theme::GAP_S);
                grid->setVerticalSpacing(theme::GAP_XS);
                auto *chip = new QLabel(card);
                chip->setFixedSize(12, 12);
                chip->setStyleSheet(QStringLiteral("background:%1;border-radius:6px;").arg(lampcanvas::identity(n).name()));
                auto *name = new QLabel(card);
                name->setObjectName(QStringLiteral("name"));
                QFont bold = name->font();
                bold.setBold(true);
                name->setFont(bold);
                auto *value = new QLabel(card);
                value->setObjectName(QStringLiteral("value"));
                QFont big = value->font();
                big.setBold(true);
                big.setPointSizeF(big.pointSizeF() * 1.25);
                value->setFont(big);
                value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                auto *remove = new QToolButton(card);
                remove->setObjectName(QStringLiteral("remove:") + id);
                remove->setText(QStringLiteral("✕"));
                remove->setAutoRaise(true);
                remove->setToolTip(tr("Remove this indicator"));
                connect(remove, &QToolButton::clicked, this, [this, id] { removeIndicator(id); });
                auto *gauge = new Gauge(card);
                gauge->setObjectName(QStringLiteral("gauge"));
                const bool percent = lightingsources::percentSource(id);
                auto *low = new QSpinBox(card), *high = new QSpinBox(card);
                low->setObjectName(QStringLiteral("low:") + id);
                high->setObjectName(QStringLiteral("high:") + id);
                for (auto *box : {low, high}) {
                    box->setRange(percent ? 0 : -20, percent ? 100 : 150);
                    if (percent)
                        percentAffixes(box);
                    else
                        box->setSuffix(QStringLiteral(" °C"));
                    box->setKeyboardTracking(false);
                    connect(box, &QSpinBox::valueChanged, this, [this, id, low, high] {
                        // The upper limit always stays above the lower one.
                        low->setMaximum(high->value() - 1);
                        high->setMinimum(low->value() + 1);
                        setRange(id, low->value(), high->value());
                    });
                }
                auto *range = new QLabel(tr("Range"), card);
                range->setProperty("role", "muted");
                auto *dash = new QLabel(QStringLiteral("–"), card);
                auto *count = new QLabel(card);
                count->setObjectName(QStringLiteral("count"));
                count->setProperty("role", "muted");
                count->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                count->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // never widens the card
                if (theme::experimentalEnabled()) {
                    // Three even rows: whose card it is, its gauge, the range in the middle; what it lights stands under it.
                    grid->setContentsMargins(12, 10, 12, 10);
                    grid->setVerticalSpacing(theme::GAP_S);
                    auto *head = new QHBoxLayout;
                    for (QWidget *w : std::initializer_list<QWidget *>{chip, name}) head->addWidget(w);
                    name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                    head->setStretch(1, 1);
                    head->addWidget(value);
                    head->addWidget(remove);
                    auto *limits = new QHBoxLayout;
                    range->hide();
                    low->setToolTip(tr("Range"));
                    high->setToolTip(tr("Range"));
                    limits->addWidget(low, 1);
                    limits->addWidget(dash);
                    limits->addWidget(high, 1);
                    count->setAlignment(Qt::AlignCenter);
                    grid->addLayout(head, 0, 0);
                    grid->addWidget(gauge, 1, 0);
                    grid->addLayout(limits, 2, 0);
                    grid->addWidget(count, 3, 0);
                } else {
                grid->addWidget(chip, 0, 0);
                grid->addWidget(name, 0, 1, 1, 4);
                grid->addWidget(value, 0, 5);
                grid->addWidget(remove, 0, 6);
                grid->addWidget(gauge, 1, 0, 1, 7);
                grid->addWidget(range, 2, 1);
                grid->addWidget(low, 2, 2);
                grid->addWidget(dash, 2, 3);
                grid->addWidget(high, 2, 4);
                grid->addWidget(count, 2, 5, 1, 2);
                grid->setColumnStretch(1, 1);
                grid->setColumnStretch(5, 1);
                }
                auto *appearance = new QPushButton(tr("Colours and fill…"), card);
                appearance->setObjectName(QStringLiteral("style:") + id);
                connect(appearance, &QPushButton::clicked, this, [this, id, cards, n] {
                    select(n);
                    editStyle(id, cards);
                });
                if (theme::experimentalEnabled()) grid->addWidget(appearance, 4, 0);
                else grid->addWidget(appearance, 3, 0, 1, 7);
                cardList->addWidget(card);
            }
            cardList->addStretch(1);
        }
        empty->setVisible(config_.indicators.isEmpty());
        const qint64 now = sources_.now();
        for (int n = 0; n < config_.indicators.size(); ++n) {
            const Indicator &i = config_.indicators[n];
            auto *card = cardList->itemAt(n) ? qobject_cast<QFrame *>(cardList->itemAt(n)->widget()) : nullptr;
            if (!card) continue;
            if (card->property("selected").toBool() != (n == selected_)) {
                card->setProperty("selected", n == selected_);
                card->style()->unpolish(card);
                card->style()->polish(card);
            }
            const bool percent = lightingsources::percentSource(i.id);
            card->findChild<QLabel *>(QStringLiteral("name"))->setText(sources_.title(i.id));
            const auto reading = sources_.reading(i.id);
            const bool fresh = reading && now - reading->at <= lightingsources::StaleMs;
            const bool waiting = !reading && now - sources_.restartedAt() <= lightingsources::StaleMs;
            card->findChild<QLabel *>(QStringLiteral("value"))
                ->setText(fresh ? withUnit(reading->value, percent) : waiting ? QStringLiteral("…") : tr("No data"));
            static_cast<Gauge *>(card->findChild<QWidget *>(QStringLiteral("gauge")))
                ->set(fresh ? std::optional<double>(level(reading->value, i.low, i.high)) : std::nullopt,
                      i.id.startsWith(QLatin1String("battery/")), i.style, orders_.at(n).size());
            auto *low = card->findChild<QSpinBox *>(QStringLiteral("low:") + i.id);
            auto *high = card->findChild<QSpinBox *>(QStringLiteral("high:") + i.id);
            if (low && high) {
                const QSignalBlocker a(low), b(high);
                low->setMaximum(i.high - 1);
                high->setMinimum(i.low + 1);
                if (low->value() != i.low) low->setValue(i.low);
                if (high->value() != i.high) high->setValue(i.high);
            }
            const auto placed = caps_.isEmpty() ? std::count_if(i.keys.cbegin(), i.keys.cend(), [](int key) { return !lampcanvas::stripOf(key); })
                : std::count_if(caps_.cbegin(), caps_.cend(), [&](const auto &cap) { return i.keys.contains(cap.id); });
            QStringList owned;
            int lights = 0;
            for (int strip : {lampcanvas::RearStrip, lampcanvas::FrontStrip}) {
                const auto all = lightsOf(strip);
                const auto own = std::count_if(all.cbegin(), all.cend(), [&](int id) { return i.keys.contains(id); });
                if (!own) continue;
                lights += int(own);
                owned << (strip == lampcanvas::RearStrip ? tr("Rear strip: %1 of %2 lights") : tr("Front strip: %1 of %2 lights")).arg(own).arg(all.size());
            }
            if (placed || !lights) owned.prepend(i.keys.isEmpty() ? tr("No keys yet") : tr("%n key(s)", nullptr, int(placed)));
            auto *count = card->findChild<QLabel *>(QStringLiteral("count"));
            const QString lightCount = tr("%n light(s)", nullptr, lights);
            count->setText(!lights ? owned.first() : placed ? QString::number(placed) + QStringLiteral(" + ") + lightCount : lightCount);
            count->setToolTip(owned.join(QStringLiteral(" · ")));
        }

        // The keyboard: the frame it shows (or would show), every gauge outlined in its colour; the selected
        // one bold and numbered in the order its keys fill.
        canvas->setLampLayout(layout_);
        canvas->setInteractive(granted && !config_.indicators.isEmpty());
        // Only while shown: a preview asks for new readings, and each reading changes the page again, so a
        // hidden page kept the sensors sampling for good. The animation below draws it as soon as it is shown.
        if (onscreen::visible(page)) canvas->setColors(previewColors());
        QHash<int, LampCanvas::Mark> marks;
        QHash<int, int> keyOfLamp;
        for (const auto &cap : caps_)
            for (int lamp : cap.lamps) keyOfLamp.insert(lamp, cap.id);
        for (int n = 0; n < orders_.size(); ++n) {
            const QColor color = lampcanvas::identity(n);
            for (int k = 0; k < orders_[n].size(); ++k) {
                for (int lamp : orders_[n][k])
                    if (const int key = keyOfLamp.value(lamp))  // the lights of a strip have no numbers
                        marks.insert(key, {color, n == selected_ ? QString::number(k + 1) : QString(), n == selected_});
            }
        }
        for (int n = 0; n < config_.indicators.size(); ++n)
            for (int key : config_.indicators[n].keys)
                if (lampcanvas::stripOf(key)) marks.insert(key, {lampcanvas::identity(n), {}, n == selected_});
        canvas->setMarks(marks);
        if (config_.indicators.isEmpty()) {
            editing->setText(tr("No indicators yet. Use <b>Add source…</b> on the left."));
        } else if (theme::experimentalEnabled()) {
            editing->setText(QStringLiteral("<span style='color:%1'>●</span> <b>%2</b>")
                                 .arg(lampcanvas::identity(selected_).name(), sources_.title(config_.indicators[std::clamp(selected_, 0, int(config_.indicators.size()) - 1)].id).toHtmlEscaped()));
        } else {
            const auto &i = config_.indicators[std::clamp(selected_, 0, int(config_.indicators.size()) - 1)];
            editing->setText(tr("<span style='color:%1'>●</span> <b>%2</b> — click keys or strip lights to add or remove them, or "
                                "drag across several. Numbers show the fill order.")
                                 .arg(lampcanvas::identity(selected_).name(), sources_.title(i.id).toHtmlEscaped()));
        }
    };
    connect(this, &ResourceReactive::changed, page, refresh);
    refresh();
    // The keyboard follows the gauges at about 12 frames a second while the page is open.
    whileShown(page, 80, [this, canvas] { canvas->setColors(previewColors()); });
    return page;
}
