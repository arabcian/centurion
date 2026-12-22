#include "lampcanvas.h"
#include "kblayout.h"
#include "theme.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>

namespace lampcanvas {

QVector<int> keyIds(const lighting::LampLayout &layout) {
    QVector<int> ids(layout.keys.size());
    std::array<QVector<int>, 256> groups;
    for (int lamp = 0; lamp < layout.keys.size(); ++lamp)
        if (const int usage = layout.keys[lamp]; usage > 0 && usage < 256 && lamp < layout.lamps.size()) groups[usage].append(lamp);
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

QColor identity(int index) {
    // Saturated hues that read on dark panels and on white keys alike, neighbours far apart on the wheel.
    static constexpr QRgb colors[] = {0x2f7df6, 0xe5484d, 0x12a77a, 0x9b5cf0, 0xe8900c, 0x0ea5c6, 0xdb3d93, 0x6aa312};
    return QColor(colors[((index % 8) + 8) % 8]);
}

QString legend(int usage) {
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
        {0x65, QStringLiteral("Menu")}, {0x67, QStringLiteral("=")},
        {0xe0, QStringLiteral("Ctrl")}, {0xe1, QStringLiteral("Shift")}, {0xe2, QStringLiteral("Alt")},
        {0xe3, QStringLiteral("Super")}, {0xe4, QStringLiteral("Ctrl")}, {0xe5, QStringLiteral("Shift")},
        {0xe6, QStringLiteral("AltGr")}, {0xe7, QStringLiteral("Super")}};
    return labels.value(usage, QStringLiteral("%1").arg(usage, 2, 16, QLatin1Char('0')).toUpper());
}

QHash<int, QString> localLegends() {
    // HID usages 0x04–0x38 (A … /) as Linux key codes; 0 = the same on every layout.
    static constexpr std::uint8_t codes[] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17,
                                             45, 21, 44, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 0, 0, 0, 0, 12, 13, 26, 27, 43, 43, 39,
                                             40, 41, 51, 52, 53};
    QList<kblayout::Key> keys;
    for (int i = 0; i < int(std::size(codes)); ++i)
        if (codes[i]) keys.append({0x04 + i, {}, codes[i], legend(0x04 + i)});
    keys.append({0x64, {}, 86, legend(0x64)});  // the key beside the left Shift on ISO keyboards
    return kblayout::legends(keys);
}

QList<Key> keys(const lighting::LampLayout &layout) {
    const bool usages = std::any_of(layout.keys.cbegin(), layout.keys.cend(), [](int usage) { return usage != 0; });
    const auto ids = keyIds(layout);
    QList<Key> out;
    QHash<int, qsizetype> index;
    QList<QPointF> sums;
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        // Without key usages (older helpers, or a keyboard that reports none) every lamp is a cap of its own.
        const int id = usages ? ids.value(lamp) : -(lamp + 1);
        if (id == 0) continue;
        auto it = index.constFind(id);
        if (it == index.cend()) {
            it = index.insert(id, out.size());
            out.append({id, usages ? layout.keys[lamp] : 0, {}, {}});
            sums.append(QPointF());
        }
        out[*it].lamps.append(lamp);
        sums[*it] += QPointF(layout.lamps[lamp].x() * layout.aspect, layout.lamps[lamp].y());
    }
    if (out.isEmpty()) return out;
    QVector<QPointF> centre(out.size());
    for (qsizetype i = 0; i < out.size(); ++i) centre[i] = sums[i] / double(out[i].lamps.size());
    // Key pitch: the median distance from a cap to its nearest neighbour.
    double pitch = 0.1;
    if (out.size() > 1) {
        QVector<double> nearest;
        for (qsizetype a = 0; a < out.size(); ++a) {
            double best = INFINITY;
            for (qsizetype b = 0; b < out.size(); ++b)
                if (a != b) best = std::min(best, std::hypot(centre[a].x() - centre[b].x(), centre[a].y() - centre[b].y()));
            nearest.append(best);
        }
        std::nth_element(nearest.begin(), nearest.begin() + nearest.size() / 2, nearest.end());
        if (nearest[nearest.size() / 2] > 0) pitch = nearest[nearest.size() / 2];
    }
    double left = INFINITY, right = -INFINITY;
    for (const auto &c : centre) left = std::min(left, c.x()), right = std::max(right, c.x());
    left -= pitch / 2;
    right += pitch / 2;
    QVector<double> x0(out.size()), x1(out.size());
    for (qsizetype k = 0; k < out.size(); ++k) {
        // The neighbours in its row: caps less than 0.6 keys higher or lower, so a tall key that sits between
        // two rows (numpad + and Enter) bounds the keys beside it in both.
        const double x = centre[k].x();
        std::optional<double> before, after;
        for (qsizetype o = 0; o < out.size(); ++o) {
            if (o == k || std::abs(centre[o].y() - centre[k].y()) >= 0.6 * pitch) continue;
            const double dx = centre[o].x() - x;
            if (dx < -pitch / 10) before = std::min(before.value_or(INFINITY), -dx);
            else if (dx > pitch / 10) after = std::min(after.value_or(INFINITY), dx);
        }
        // Half way to a neighbour, less a sliver where a wide gap parts two blocks (main keys and numpad).
        // At the ends of a row a cap reaches the keyboard's edge when it is near it (Tab, Shift, Enter).
        const auto half = [pitch](double distance) { return distance / 2 - (distance > 1.6 * pitch ? pitch / 8 : 0); };
        const double toLeft = x - left, toRight = right - x;
        const double l = before ? half(*before) : toLeft <= 2.25 * pitch ? toLeft : pitch / 2;
        const double r = after ? half(*after) : toRight <= 2.25 * pitch ? toRight : pitch / 2;
        x0[k] = x - std::min(l, 3.5 * pitch);
        x1[k] = x + std::min(r, 3.5 * pitch);
    }
    for (qsizetype k = 0; k < out.size(); ++k) {
        // Half way to the nearest cap above and below that shares a good part of this cap's width.
        std::optional<double> up, down;
        for (qsizetype o = 0; o < out.size(); ++o) {
            const double shared = std::min(x1[k], x1[o]) - std::max(x0[k], x0[o]);
            if (o == k || shared < 0.25 * std::min(x1[k] - x0[k], x1[o] - x0[o])) continue;
            const double dy = centre[o].y() - centre[k].y();
            if (dy < -pitch / 3) up = std::min(up.value_or(INFINITY), -dy / 2);
            else if (dy > pitch / 3) down = std::min(down.value_or(INFINITY), dy / 2);
        }
        const double u = std::clamp(up.value_or(down.value_or(pitch / 2)), pitch / 4, 1.25 * pitch);
        const double d = std::clamp(down.value_or(up.value_or(pitch / 2)), pitch / 4, 1.25 * pitch);
        out[k].rect = QRectF(QPointF(x0[k], centre[k].y() - u), QPointF(x1[k], centre[k].y() + d));
    }
    return out;
}

QList<Key> strips(const lighting::LampLayout &layout, const QList<Key> &keys) {
    QList<Key> out;
    if (keys.isEmpty() || keys.first().id < 0) return out;  // every lamp is a cap already
    QVector<double> heights;
    for (const Key &k : keys) heights.append(k.rect.height());
    std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
    const double unit = heights[heights.size() / 2];
    double above = INFINITY, below = -INFINITY;
    for (const Key &k : keys) above = std::min(above, k.rect.top()), below = std::max(below, k.rect.bottom());
    const auto ids = keyIds(layout);
    QList<QPointF> at;
    for (int lamp = 0; lamp < layout.lamps.size(); ++lamp) {
        if (ids.value(lamp)) continue;
        out.append({0, 0, {lamp}, {}});
        at.append(QPointF(layout.lamps[lamp].x() * layout.aspect, layout.lamps[lamp].y()));
    }
    for (qsizetype i = 0; i < out.size(); ++i) {
        // A bar runs towards the nearest lamp of the strip and meets it half way (a little over, against rounding seams).
        QPointF nearest(unit, 0);
        for (qsizetype o = 0; o < out.size(); ++o) {
            const QPointF d = at[o] - at[i];
            if (!d.isNull() && std::hypot(d.x(), d.y()) < std::hypot(nearest.x(), nearest.y())) nearest = d;
        }
        const double length = std::hypot(nearest.x(), nearest.y()) * 1.1, thickness = unit * 0.2;
        const QSizeF size = std::abs(nearest.x()) >= std::abs(nearest.y()) ? QSizeF(length, thickness) : QSizeF(thickness, length);
        // The real strips lie far from the keys (the front one a hand's width): drawn to scale they would shrink the keys.
        // They hug the keys here, and lights that lie between them (a logo) go above the rear strip.
        if (!layout.roles.isEmpty()) {
            const lighting::LampRole role = layout.role(out[i].lamps.first());
            out[i].id = role == lighting::LampRole::Rear ? RearStrip : role == lighting::LampRole::Front ? FrontStrip : 0;
            at[i].setY(role == lighting::LampRole::Rear ? above - 0.4 * unit : role == lighting::LampRole::Front ? below + 0.4 * unit : above - 0.9 * unit);
        }
        out[i].rect = QRectF(at[i] - QPointF(size.width() / 2, size.height() / 2), size);
    }
    return out;
}

} // namespace lampcanvas

using namespace lampcanvas;

namespace {
QColor themed(const char *hex) { return QColor(QString::fromLatin1(hex)); }

double luminance(const QColor &c) { return 0.2126 * c.redF() + 0.7152 * c.greenF() + 0.0722 * c.blueF(); }
}

LampCanvas::LampCanvas(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("lampCanvas"));
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setFocusPolicy(Qt::StrongFocus);
    legends_ = localLegends();
    // The X11 layout may arrive after the first legends.
    connect(&kblayout::notifier(), &kblayout::Notifier::detected, this, [this] {
        legends_ = localLegends();
        update();
    });
}

void LampCanvas::setLampLayout(const lighting::LampLayout &layout) {
    if (layout.lamps == layout_.lamps && layout.keys == layout_.keys && layout.aspect == layout_.aspect) return;
    layout_ = layout;
    keys_ = keys(layout_);
    strips_ = strips(layout_, keys_);
    targets_ = keys_;
    for (int id : {RearStrip, FrontStrip}) {
        Key strip{id, 0, {}, {}};
        for (const Key &k : strips_)
            if (k.id == id) strip.lamps += k.lamps, strip.rect |= k.rect;
        if (!strip.lamps.isEmpty()) targets_.append(strip);
    }
    bounds_ = {};
    for (const Key &k : keys_ + strips_) bounds_ = bounds_.isNull() ? k.rect : bounds_.united(k.rect);
    hover_ = dragLast_ = 0;
    view_.reset();
    update();
}

void LampCanvas::setColors(const QVector<QRgb> &colors) {
    if (colors_ == colors) return;
    colors_ = colors;
    update();
}

void LampCanvas::setMarks(const QHash<int, Mark> &marks) {
    bool same = marks.size() == marks_.size();
    for (auto it = marks.cbegin(); same && it != marks.cend(); ++it) {
        const auto old = marks_.constFind(it.key());
        same = old != marks_.cend() && old->color == it->color && old->badge == it->badge && old->strong == it->strong;
    }
    if (same) return;
    marks_ = marks;
    update();
}

void LampCanvas::setPlaceholder(const QString &text) {
    placeholder_ = text;
    update();
}

void LampCanvas::setInteractive(bool on) {
    interactive_ = on;
    if (!on) dragging_ = false;
    setCursor(on ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
}

void LampCanvas::zoomBy(double factor) {
    view_.zoomAt(factor, {0.5, 0.5});
    update();
}

void LampCanvas::fit() {
    view_.reset();
    update();
}

QRectF LampCanvas::deck() const {
    if (bounds_.isEmpty()) return {};
    const QRectF area = QRectF(rect()).adjusted(18, 16, -18, -16);
    const double scale = std::min(area.width() / bounds_.width(), area.height() / bounds_.height());
    const QSizeF size = bounds_.size() * scale;
    return QRectF(area.center() - QPointF(size.width() / 2, size.height() / 2), size);
}

QRectF LampCanvas::place(const QRectF &units) const {
    const QRectF d = deck();
    if (d.isEmpty() || width() <= 0 || height() <= 0) return {};
    const double scale = d.width() / bounds_.width();
    const auto map = [&](QPointF u) {
        const QPointF px = d.topLeft() + (u - bounds_.topLeft()) * scale;
        const auto n = view_.map({px.x() / width(), px.y() / height()});
        return QPointF(n.x * width(), n.y * height());
    };
    return QRectF(map(units.topLeft()), map(units.bottomRight()));
}

int LampCanvas::keyAt(const QPointF &p) const {
    for (const Key &k : targets_) {
        // A strip is thin: a few pixels beside it count too (keys come first).
        const double slack = k.usage || k.id < 0 ? 0 : 5;
        if (place(k.rect).adjusted(0, -slack, 0, slack).contains(p)) return k.id;
    }
    return 0;
}

QString LampCanvas::label(int usage) const {
    const auto local = legends_.constFind(usage);
    return local != legends_.cend() ? *local : legend(usage);
}

std::optional<QColor> LampCanvas::color(const Key &k) const {
    int r = 0, g = 0, b = 0, n = 0;
    for (int lamp : k.lamps)
        if (lamp < colors_.size()) r += qRed(colors_[lamp]), g += qGreen(colors_[lamp]), b += qBlue(colors_[lamp]), ++n;
    if (!n) return std::nullopt;
    return QColor(r / n, g / n, b / n);
}

void LampCanvas::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    if (keys_.isEmpty()) {
        painter.setPen(themed(theme::MUTED));
        painter.drawText(rect().adjusted(16, 16, -16, -16), Qt::AlignCenter | Qt::TextWordWrap, placeholder_);
        return;
    }
    // The keyboard deck: a recessed plate the caps sit on.
    const QRectF plate = place(bounds_).adjusted(-12, -12, 12, 12);
    QLinearGradient deckFill(plate.topLeft(), plate.bottomLeft());
    deckFill.setColorAt(0, themed(theme::WELL));
    deckFill.setColorAt(1, themed(theme::BG1));
    painter.setPen(QPen(themed(theme::BORDER), 1));
    painter.setBrush(deckFill);
    painter.drawRoundedRect(plate, 14, 14);

    const double unit = place(QRectF(0, 0, 1, 1)).width();
    const double gap = std::max(1.2, unit * 0.0055);  // the space between caps, half on each side
    QFont font = this->font();
    for (const Key &k : keys_) {
        const QRectF cap = place(k.rect).adjusted(gap, gap, -gap, -gap);
        if (cap.width() < 2 || cap.height() < 2) continue;
        const double radius = std::min(cap.width(), cap.height()) * 0.2;
        // Unlit caps take the panel colour.
        const auto light = color(k);
        const bool lit = light.has_value();
        const QColor fill = light.value_or(themed(theme::BG3));
        if (lit && luminance(fill) > 0.04) {
            // A soft halo around a lit cap, as the LED light spills around a real key.
            QColor halo = fill;
            halo.setAlphaF(0.22);
            painter.setPen(Qt::NoPen);
            painter.setBrush(halo);
            painter.drawRoundedRect(cap.adjusted(-gap * 1.2, -gap * 1.2, gap * 1.2, gap * 1.2), radius * 1.3, radius * 1.3);
        }
        QLinearGradient face(cap.topLeft(), cap.bottomLeft());
        face.setColorAt(0, fill.lighter(lit ? 112 : 118));
        face.setColorAt(1, fill.darker(lit ? 108 : 104));
        painter.setPen(QPen(lit ? fill.darker(135) : themed(theme::BORDER), 1));
        painter.setBrush(face);
        painter.drawRoundedRect(cap, radius, radius);
        if (k.id == hover_ && interactive_ && isEnabled()) {
            painter.setPen(QPen(themed(theme::ACCENT), 2));
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(cap.adjusted(-1, -1, 1, 1), radius, radius);
        }
        const auto mark = marks_.constFind(k.id);
        if (mark != marks_.cend()) {
            painter.setPen(QPen(mark->color, mark->strong ? 3 : 1.6));
            painter.setBrush(Qt::NoBrush);
            const double out = mark->strong ? 2.5 : 1.2;
            painter.drawRoundedRect(cap.adjusted(-out, -out, out, out), radius + out, radius + out);
        }
        // Legend, shrunk to fit the cap (and elided if even the smallest size does not).
        if (k.usage) {
            const QString text = label(k.usage);
            const double fitted = std::min(cap.height() * 0.34, 15.0);
            font.setPixelSize(std::max(7, int(fitted)));
            QFontMetricsF metrics(font);
            while (font.pixelSize() > 7 && metrics.horizontalAdvance(text) > cap.width() * 0.86) {
                font.setPixelSize(font.pixelSize() - 1);
                metrics = QFontMetricsF(font);
            }
            painter.setFont(font);
            const QColor ink = luminance(fill) > 0.5 ? QColor(20, 22, 28) : QColor(242, 242, 246);
            painter.setPen(ink);
            painter.drawText(cap, Qt::AlignCenter, metrics.elidedText(text, Qt::ElideRight, cap.width() * 0.92));
        }
        if (mark != marks_.cend() && !mark->badge.isEmpty()) {
            const double size = std::clamp(cap.height() * 0.42, 11.0, 18.0);
            const QRectF dot(cap.left() - size * 0.28, cap.top() - size * 0.28, size, size);
            painter.setPen(QPen(themed(theme::BG1), 1));
            painter.setBrush(mark->color);
            painter.drawEllipse(dot);
            QFont small = this->font();
            small.setPixelSize(std::max(7, int(size * 0.6)));
            small.setBold(true);
            painter.setFont(small);
            painter.setPen(luminance(mark->color) > 0.5 ? QColor(20, 22, 28) : QColor(250, 250, 252));
            painter.drawText(dot, Qt::AlignCenter, mark->badge);
        }
    }
    painter.setRenderHint(QPainter::Antialiasing, false);  // the bars of a strip join without seams
    for (const Key &k : strips_) painter.fillRect(place(k.rect), color(k).value_or(themed(theme::BG3)));
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    for (const Key &strip : targets_.mid(keys_.size())) {
        const QRectF bar = place(strip.rect);
        if (const auto mark = marks_.constFind(strip.id); mark != marks_.cend()) {
            painter.setPen(QPen(mark->color, mark->strong ? 3 : 1.6));
            painter.drawRoundedRect(bar.adjusted(-3, -3, 3, 3), 3, 3);
        }
        if (strip.id == hover_ && interactive_ && isEnabled()) {
            painter.setPen(QPen(themed(theme::ACCENT), 2));
            painter.drawRoundedRect(bar.adjusted(-1, -1, 1, 1), 2, 2);
        }
    }
}

void LampCanvas::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::MiddleButton) {
        panning_ = true;
        panFrom_ = e->position();
        return;
    }
    if (e->button() != Qt::LeftButton || !interactive_) return;
    const int id = keyAt(e->position());
    if (!id) return;
    dragging_ = true;
    dragFrom_ = e->position();
    dragLast_ = id;
    Q_EMIT keyPressed(id);
}

void LampCanvas::mouseMoveEvent(QMouseEvent *e) {
    if (panning_) {
        const QPointF delta = e->position() - panFrom_;
        panFrom_ = e->position();
        view_.pan({delta.x() / std::max(1, width()), delta.y() / std::max(1, height())});
        update();
        return;
    }
    const int id = keyAt(e->position());
    if (id != hover_) {
        hover_ = id;
        const auto key = std::find_if(keys_.cbegin(), keys_.cend(), [id](const Key &k) { return k.id == id; });
        setToolTip(id == RearStrip ? tr("Rear light strip") : id == FrontStrip ? tr("Front light strip")
                   : key != keys_.cend() && key->usage ? label(key->usage) : QString());
        update();
    }
    if (!dragging_ || !(e->buttons() & Qt::LeftButton)) return;
    canvasviewport::along(std::exchange(dragFrom_, e->position()), e->position(), [this](QPointF at) {
        const int id = keyAt(at);
        if (!id || id == dragLast_) return;
        dragLast_ = id;
        Q_EMIT keyDragged(id);
    });
}

void LampCanvas::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() == Qt::MiddleButton) panning_ = false;
    if (e->button() == Qt::LeftButton) dragging_ = false;
}

void LampCanvas::mouseDoubleClickEvent(QMouseEvent *e) {
    // A double click on a key is two clicks on it; on the free space around the keys it fits the view.
    if (keyAt(e->position())) mousePressEvent(e);
    else if (e->button() == Qt::LeftButton) fit();
}

void LampCanvas::wheelEvent(QWheelEvent *e) {
    if (!(e->modifiers() & Qt::ControlModifier)) {
        e->ignore();
        return;
    }
    const double factor = std::pow(1.0015, e->angleDelta().y());
    view_.zoomAt(factor, {e->position().x() / std::max(1, width()), e->position().y() / std::max(1, height())});
    update();
    e->accept();
}

void LampCanvas::keyPressEvent(QKeyEvent *e) {
    const int dx = (e->key() == Qt::Key_Right) - (e->key() == Qt::Key_Left), dy = (e->key() == Qt::Key_Down) - (e->key() == Qt::Key_Up);
    if (!interactive_ || keys_.isEmpty() || (!dx && !dy && e->key() != Qt::Key_Space)) return QWidget::keyPressEvent(e);
    const auto at = std::find_if(targets_.cbegin(), targets_.cend(), [this](const Key &k) { return k.id == hover_; });
    if (!dx && !dy) {
        if (at != targets_.cend()) Q_EMIT keyPressed(hover_);
    } else if (at == targets_.cend()) {
        hover_ = keys_.first().id;
    } else {
        QList<QRectF> rects;
        for (const Key &k : targets_) rects.append(k.rect);
        hover_ = targets_[canvasviewport::neighbour(rects, int(at - targets_.cbegin()), dx, dy)].id;
    }
    update();
    e->accept();
}

void LampCanvas::leaveEvent(QEvent *e) {
    QWidget::leaveEvent(e);
    if (hover_) {
        hover_ = 0;
        update();
    }
}
