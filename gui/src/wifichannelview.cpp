#include "wifichannelview.h"

#include "dials.h"
#include "glyphs.h"
#include "homeparts.h"
#include "pageparts.h"
#include "tablefit.h"
#include "theme.h"

#include <QCheckBox>
#include <QHeaderView>
#include <QHelpEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

using namespace wifichannels;

namespace {

constexpr double TOP_DBM = -20, FLOOR_DBM = -100;
constexpr int SortRole = Qt::UserRole + 1, KeyRole = Qt::UserRole + 2;
enum Column { Name, Signal, Primary, Band, Width, Shared, Age, Address, Frequency, Centre, Source, Freshness, Columns };

class Row final : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &other) const override {
        const int column = treeWidget() ? treeWidget()->sortColumn() : 0;
        const QVariant a = data(column, SortRole), b = other.data(column, SortRole);
        if (a.isValid() && b.isValid()) return a.toDouble() < b.toDouble();
        return text(column).localeAwareCompare(other.text(column)) < 0;
    }
};

/// Where the frequencies of a band stand. The part of 5 GHz between channel 64 and 100 has no Wi-Fi and is cut short.
class Scale {
public:
    Scale(int band, const QRectF &plot) : plot_(plot) {
        if (band == 0) parts_ = {{2400, 2486}};
        else if (band == 1) parts_ = {{5165, 5335}, {5485, 5900}};
        else parts_ = {{5940, 7125}};
        for (const auto &[low, high] : std::as_const(parts_)) sum_ += high - low;
        sum_ += GAP * double(parts_.size() - 1);
    }
    double x(double mhz) const {
        double before = 0;
        for (qsizetype i = 0; i < parts_.size(); ++i) {
            const auto &[low, high] = parts_.at(i);
            if (mhz <= high || i == parts_.size() - 1) return plot_.left() + plot_.width() * (before + std::clamp<double>(mhz - low, i ? -GAP : 0, high - low)) / sum_;
            before += high - low + GAP;
        }
        return plot_.left();
    }
    /// The middle of the cut, where there is one.
    std::optional<double> cut() const {
        if (parts_.size() < 2) return {};
        return (x(parts_.at(0).second) + x(parts_.at(1).first)) / 2;
    }
private:
    static constexpr double GAP = 18;
    QRectF plot_;
    QList<QPair<double, double>> parts_;
    double sum_ = 0;
};

/// The own network has the accent; the others a colour that stands apart from it.
QColor othersInk() {
    const QColor accent = dials::token(theme::ACCENT);
    for (const char *hex : {theme::PURPLE, theme::INFO}) {
        const QColor c = dials::token(hex);
        const int apart = std::abs(c.hslHue() - accent.hslHue());
        if (accent.hslHue() < 0 || c.hslHue() < 0 || std::min(apart, 360 - apart) >= 40) return c;
    }
    return dials::token(theme::FG_DIM);
}

QColor crowdInk(Crowd c) {
    return dials::token(c == Crowd::Many ? theme::DANGER : c == Crowd::Some ? theme::WARN : c == Crowd::Few ? theme::OK : theme::MUTED);
}

QString nameOf(const Net &n) { return n.ssid.isEmpty() ? WifiChannelView::tr("(hidden network)") : n.ssid; }

QString widthText(const Net &n) {
    if (!n.range) return WifiChannelView::tr("Unknown");
    if (n.range->second) return QStringLiteral("80 + 80 MHz");
    const QString width = QStringLiteral("%1 MHz").arg(n.range->first.width);
    return n.range->first.disabled ? WifiChannelView::tr("%1 (%2 disabled)").arg(width).arg(std::popcount(n.range->first.disabled)) : width;
}

}  // namespace

// ── the chart ────────────────────────────────────────────────────────────────

WifiChannelChart::WifiChannelChart(QWidget *parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(true);
    setAccessibleName(tr("Networks on each channel"));
    theme::bindPresentation(this, [this] { update(); });
}

QSize WifiChannelChart::minimumSizeHint() const { return {620, 13 * fontMetrics().height() + 60}; }

void WifiChannelChart::setNets(const QList<Net> &nets) {
    nets_ = distinct(nets);
    // The strongest are painted last, the own network on top of all.
    std::stable_sort(nets_.begin(), nets_.end(), [](const Net &a, const Net &b) {
        return a.associated != b.associated ? b.associated : a.signal.value_or(-200) < b.signal.value_or(-200);
    });
    QStringList said;
    for (int band = 0; band < BANDS; ++band)
        said << QStringLiteral("%1: %2").arg(QLatin1String(BAND_NAMES[band]), sentence(summary(nets_, band), band).replace(QLatin1Char('\n'), QLatin1Char(' ')));
    setAccessibleDescription(said.join(QLatin1Char(' ')));
    update();
}

void WifiChannelChart::setBand(int band) {
    band_ = band;
    update();
}

void WifiChannelChart::select(const QString &key) {
    if (key == selected_) return;
    selected_ = key;
    update();
}

QString WifiChannelChart::sentence(const Summary &s, int band, int most) {
    if (!s.networks) return tr("No network seen on this band.");
    QString first = !s.shared ? tr("Your network is not on this band.")
                  : *s.shared ? tr("Other networks on your channels: %1").arg(*s.shared)
                              : tr("No other network seen on your channels.");
    if (s.best) return first + QLatin1Char('\n') + tr("Your channel is already one with the fewest others.");
    QStringList names;
    const auto &spots = s.emptiest;
    const qsizetype shown = spots.size() > most + 1 ? most : spots.size();  // never "and 1 more"
    for (qsizetype i = 0; i < shown; ++i)
        names << (band == 0 ? QString::number(spots.at(i).first) : QStringLiteral("%1–%2").arg(spots.at(i).first).arg(spots.at(i).last));
    QString list = names.join(QStringLiteral(", "));
    if (shown < spots.size()) list = tr("%1 and %2 more places").arg(list).arg(spots.size() - shown);
    return first + QLatin1Char('\n') + tr("Fewest others: channel %1 (%2)").arg(list).arg(s.least);
}

QString WifiChannelChart::tipFor(const Net &n) const {
    QStringList lines{QStringLiteral("<b>%1</b>").arg(nameOf(n).toHtmlEscaped())};
    if (n.associated) lines << tr("Your network");
    lines << tr("Channel %1 · %2 MHz").arg(n.channel > 0 ? QString::number(n.channel) : tr("unknown")).arg(n.freq);
    if (n.signal) lines << tr("Signal %1 dBm (%2)").arg(*n.signal).arg(*n.signal >= -60 ? tr("strong") : *n.signal >= -75 ? tr("fair") : tr("weak"));
    if (!n.range) lines << tr("Width unknown. Only the 20 MHz of its channel are drawn.");
    else {
        QStringList parts;
        for (const auto &[low, high] : spans(n)) parts << QStringLiteral("%1–%2").arg(low).arg(high);
        lines << tr("Width %1: %2 MHz").arg(widthText(n), parts.join(QStringLiteral(", ")));
    }
    lines << WifiChannelView::ageText(n.age);
    if (!n.bssid.isEmpty()) lines << n.bssid.toHtmlEscaped();
    return lines.join(QStringLiteral("<br>"));
}

void WifiChannelChart::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    shapes_.clear();
    cells_.clear();
    const double legend = fontMetrics().height() + theme::GAP_S;
    const QRectF room = QRectF(rect()).adjusted(0, 0, 0, -legend - theme::GAP_S);
    if (band_ >= 0) paintBand(p, room, band_);
    else {
        const double gap = theme::GAP_XL, wide = (room.width() - (BANDS - 1) * gap) / BANDS;
        for (int band = 0; band < BANDS; ++band) paintBand(p, QRectF(room.left() + band * (wide + gap), room.top(), wide, room.height()), band);
    }
    paintLegend(p, QRectF(0, height() - legend, width(), legend));
}

void WifiChannelChart::paintBand(QPainter &p, const QRectF &area, int band) {
    const QColor fg = dials::token(theme::FG), dim = dials::token(theme::FG_DIM), muted = dials::token(theme::MUTED);
    const QColor accent = dials::token(theme::ACCENT), others = othersInk();
    const QFontMetricsF fm(font());
    QFont small = font();
    small.setPointSizeF(std::max(7.0, font().pointSizeF() - 1));
    const QFontMetricsF sm(small);
    QFont strong = font();
    strong.setWeight(QFont::DemiBold);
    QFont title = strong;
    title.setPointSizeF(font().pointSizeF() + 2);
    if (!theme::displayFamily().isEmpty()) title.setFamily(theme::displayFamily());

    const Summary sum = summary(nets_, band);
    const double line = fm.height(), head = QFontMetricsF(title).height() + 6, words = 2 * line + 4, axis = sm.height() + 4, strip = sm.height() + 6;
    // Equal margins at both sides, so title, plot and sentence share one middle.
    const double edge = sm.horizontalAdvance(QStringLiteral("−100")) + 6;
    p.setFont(title);
    p.setPen(fg);
    p.drawText(QRectF(area.left(), area.top(), area.width(), head), Qt::AlignHCenter | Qt::AlignTop, QLatin1String(BAND_NAMES[band]));
    p.setFont(small);
    p.setPen(dim);
    p.drawText(QRectF(area.left() + edge, area.top(), area.width() - 2 * edge, head - 6), Qt::AlignRight | Qt::AlignVCenter, tr("Networks: %1").arg(sum.networks));

    const QRectF plot(area.left() + edge, area.top() + head, area.width() - 2 * edge, area.height() - head - axis - strip - words - 3 * 4);
    if (plot.height() < 30 || plot.width() < 60) return;
    p.setPen(Qt::NoPen);
    p.setBrush(dials::light() ? dials::alpha(dials::token(theme::BORDER), 0.16) : dials::pit());  // broad: the full depth is a grey slab on a light card
    p.drawRoundedRect(plot, 8, 8);
    const auto y = [&](double dbm) { return plot.bottom() - (std::clamp(dbm, FLOOR_DBM, TOP_DBM) - FLOOR_DBM) / (TOP_DBM - FLOOR_DBM) * plot.height(); };
    for (int dbm : {-40, -60, -80}) {
        p.setPen(QPen(dials::alpha(fg, 0.10), 1));
        p.drawLine(QPointF(plot.left(), y(dbm)), QPointF(plot.right(), y(dbm)));
        p.setPen(muted);
        p.drawText(QRectF(plot.left() - edge, y(dbm) - sm.height() / 2, edge - 5, sm.height()), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("−%1").arg(-dbm));
    }
    const Scale scale(band, plot);
    if (const auto cut = scale.cut()) {
        p.setPen(QPen(dials::alpha(fg, 0.22), 1, Qt::DotLine));
        p.drawLine(QPointF(*cut, plot.top() + 6), QPointF(*cut, plot.bottom()));
    }

    // Channel numbers, and under them how many networks each channel has.
    const auto list = channels(band);
    const double half = band == 0 ? 2.5 : 10;
    const double cell = scale.x(list.at(1).centre) - scale.x(list.at(0).centre);
    const double label = sm.horizontalAdvance(QString::number(list.last().number)) + 6;
    int every = 1;
    while (cell * every < label) every *= 2;
    const Net *own = nullptr;
    for (const Net &n : std::as_const(nets_)) if (n.associated && n.band() == band) own = &n;
    QList<Net> here;
    for (const Net &n : std::as_const(nets_)) if (n.band() == band) here.append(n);
    int highest = 0;
    for (const Channel &c : list) highest = std::max(highest, countOn(here, c.centre - 10, c.centre + 10));
    const bool numbers = sm.horizontalAdvance(QString::number(highest)) + 2 <= scale.x(list.first().centre + half) - scale.x(list.first().centre - half) - 1.5;  // all of them or none
    const double axisTop = plot.bottom() + 4, stripTop = axisTop + axis;
    double freeFrom = -1e9;
    for (qsizetype i = 0; i < list.size(); ++i) {
        const Channel &c = list.at(i);
        const double x0 = scale.x(c.centre - half), x1 = scale.x(c.centre + half), middle = (x0 + x1) / 2;
        const bool mine = own && own->channel == c.number;
        // The own channel is always named; its neighbours give way.
        const bool near = own && !mine && std::abs(scale.x(own->freq) - middle) < label;
        if (mine || (i % every == 0 && !near && middle - label / 2 >= freeFrom)) {
            p.setFont(mine ? strong : small);
            p.setPen(mine ? accent : dim);
            p.drawText(QRectF(middle - 30, axisTop, 60, axis), Qt::AlignCenter, QString::number(c.number));
            freeFrom = middle + label / 2;
        }
        const int count = countOn(here, c.centre - 10, c.centre + 10);
        const Crowd level = crowd(count);
        const QRectF box(x0 + 0.75, stripTop, std::max(1.0, x1 - x0 - 1.5), strip);
        p.setPen(Qt::NoPen);
        p.setBrush(level == Crowd::None ? dials::alpha(fg, 0.06) : dials::alpha(crowdInk(level), dials::light() ? 0.30 : 0.34));
        p.drawRoundedRect(box, 3, 3);
        const QString number = QString::number(count);
        if (numbers) {
            p.setFont(small);
            p.setPen(count ? fg : muted);
            p.drawText(box, Qt::AlignCenter, number);
        }
        cells_.append({box.adjusted(-0.75, 0, 0.75, 0), QString(), tr("Channel %1: %2 of the networks seen reach into it").arg(c.number).arg(count)});
    }

    // The networks: as wide as the channels they take, as high as they are strong.
    p.save();
    p.setClipRect(plot);
    struct Tag { const Net *net; double x, y; bool own, chosen; };
    QList<Tag> tags;
    for (const Net &n : std::as_const(here)) {
        if (!n.signal) continue;
        const bool chosen = !selected_.isEmpty() && n.key() == selected_;
        const QColor ink = n.associated ? accent : others;
        const double top = y(*n.signal), base = plot.bottom(), fade = !selected_.isEmpty() && !chosen ? 0.55 : 1.0;
        QRectF all;
        for (const auto &[low, high] : spans(n)) {
            const double x0 = scale.x(low), x1 = scale.x(high), shoulder = std::min((x1 - x0) * 0.28, 16.0);
            QPainterPath dome;
            dome.moveTo(x0, base);
            dome.cubicTo(x0 + shoulder * 0.45, base, x0 + shoulder * 0.35, top, x0 + shoulder, top);
            dome.lineTo(x1 - shoulder, top);
            dome.cubicTo(x1 - shoulder * 0.35, top, x1 - shoulder * 0.45, base, x1, base);
            QLinearGradient fill(0, top, 0, base);
            fill.setColorAt(0, dials::alpha(ink, (n.associated || chosen ? 0.42 : 0.20) * fade));
            fill.setColorAt(1, dials::alpha(ink, (n.associated || chosen ? 0.10 : 0.03) * fade));
            p.fillPath(dome, theme::shade(fill));
            const double pen = n.associated || chosen ? 2.0 : 1.3;
            if (n.recent()) {
                if (n.associated || chosen) dials::glow(p, dome, ink, pen, 0.6);
                else p.strokePath(dome, QPen(dials::alpha(ink, 0.85 * fade), pen));
            } else {
                QPen dashed(dials::alpha(ink, fade), pen);
                dashed.setDashPattern({4, 3});
                p.strokePath(dome, dashed);
            }
            const QRectF box(x0, top, x1 - x0, base - top);
            shapes_.append({box, n.key(), tipFor(n)});
            all = all.isNull() ? box : all.united(box);
        }
        tags.append({&n, all.center().x(), top, n.associated, chosen});
    }
    // Names: the chosen one, the own one, then the strongest, as long as none covers another.
    std::stable_sort(tags.begin(), tags.end(), [](const Tag &a, const Tag &b) {
        const auto rank = [](const Tag &t) { return t.chosen ? 2 : t.own ? 1 : 0; };
        return rank(a) != rank(b) ? rank(a) > rank(b) : a.y < b.y;
    });
    QList<QRectF> taken;
    for (const Tag &t : std::as_const(tags)) {
        const bool loud = t.own || t.chosen;
        p.setFont(loud ? strong : small);
        const QFontMetricsF m(loud ? strong : small);
        const QString name = m.elidedText(nameOf(*t.net), Qt::ElideRight, std::min(150.0, plot.width() / 2));
        const double w = m.horizontalAdvance(name) + 6, h = m.height();
        QRectF box(std::clamp(t.x - w / 2, plot.left() + 2, std::max(plot.left() + 2, plot.right() - w - 2)), std::max(plot.top() + 2, t.y - h - 1), w, h);
        if (std::any_of(taken.begin(), taken.end(), [&](const QRectF &r) { return r.intersects(box); })) continue;
        taken.append(box);
        p.setPen(Qt::NoPen);
        p.setBrush(dials::alpha(dials::token(theme::BG0), 0.62));
        p.drawRoundedRect(box, 4, 4);
        p.setPen(t.own ? accent : t.chosen ? fg : dim);
        p.drawText(box, Qt::AlignCenter, name);
    }
    p.restore();
    if (here.isEmpty()) {
        p.setFont(font());
        p.setPen(muted);
        p.drawText(plot.adjusted(8, 0, -8, 0), Qt::AlignCenter | Qt::TextWordWrap, tr("No network seen here"));
        return;
    }

    // What it means.
    QStringList said = sentence(sum, band).split(QLatin1Char('\n'));
    if (said.size() > 1 && fm.horizontalAdvance(said.at(1)) > area.width()) said = sentence(sum, band, 1).split(QLatin1Char('\n'));
    const double wordsTop = stripTop + strip + 8;
    for (int i = 0; i < said.size(); ++i) {
        const bool good = i == 0 ? sum.shared && *sum.shared == 0 : sum.best;
        const bool poor = i == 0 && sum.shared && !sum.best && crowd(*sum.shared) >= Crowd::Some;
        p.setFont(i == 0 ? strong : font());
        p.setPen(poor ? dials::token(theme::WARN) : good ? dials::token(theme::OK) : i == 0 ? fg : dim);
        const QFontMetricsF m(p.font());
        p.drawText(QRectF(area.left(), wordsTop + i * line, area.width(), line), Qt::AlignCenter, m.elidedText(said.at(i), Qt::ElideRight, area.width()));
    }
    cells_.append({QRectF(area.left(), wordsTop, area.width(), 2 * line), QString(),
                   tr("Counted from the networks in the scan results. It says nothing about how busy they are, and not every channel is allowed in every country.")});
}

void WifiChannelChart::paintLegend(QPainter &p, const QRectF &area) const {
    struct Entry { QColor ink; bool dashed, block; QString text; };
    QList<Entry> entries{{dials::token(theme::ACCENT), false, false, tr("Your network")}, {othersInk(), false, false, tr("Others")},
                         {othersInk(), true, false, tr("Old or unconfirmed")},
                         {crowdInk(Crowd::Few), false, true, tr("1–2 on a channel")}, {crowdInk(Crowd::Some), false, true, tr("3–4")}, {crowdInk(Crowd::Many), false, true, tr("5 or more")}};
    QFont f = font();
    f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1));
    p.setFont(f);
    const QFontMetricsF m(f);
    constexpr double MARK = 18, NEAR = 6;
    double gap = theme::GAP_L, sum = 0;
    for (const Entry &e : std::as_const(entries)) sum += MARK + NEAR + m.horizontalAdvance(e.text);
    gap = std::clamp((area.width() - sum) / double(entries.size()), 6.0, double(theme::GAP_XL));
    double x = area.center().x() - (sum + gap * double(entries.size() - 1)) / 2;
    for (const Entry &e : std::as_const(entries)) {
        const double middle = area.center().y();
        if (e.block) {
            p.setPen(Qt::NoPen);
            p.setBrush(dials::alpha(e.ink, dials::light() ? 0.45 : 0.55));
            p.drawRoundedRect(QRectF(x, middle - 5, MARK, 10), 3, 3);
        } else {
            QPen pen(e.ink, 2);
            if (e.dashed) pen.setDashPattern({3, 2});
            p.setPen(pen);
            p.drawLine(QPointF(x, middle), QPointF(x + MARK, middle));
        }
        x += MARK + NEAR;
        const double w = m.horizontalAdvance(e.text);
        p.setPen(dials::token(theme::FG_DIM));
        p.drawText(QRectF(x, area.top(), w + 2, area.height()), Qt::AlignLeft | Qt::AlignVCenter, e.text);
        x += w + gap;
    }
}

const WifiChannelChart::Shape *WifiChannelChart::at(const QPointF &pos) const {
    // The narrowest and lowest one under the pointer: a large one would hide all inside it.
    const Shape *best = nullptr;
    for (const Shape &s : shapes_)
        if (s.box.contains(pos) && (!best || s.box.width() * s.box.height() < best->box.width() * best->box.height())) best = &s;
    if (!best) for (const Shape &s : cells_) if (s.box.contains(pos)) return &s;
    return best;
}

void WifiChannelChart::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) { QWidget::mousePressEvent(event); return; }
    const Shape *hit = at(event->position());
    Q_EMIT picked(hit ? hit->key : QString());
}

bool WifiChannelChart::event(QEvent *event) {
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        if (const Shape *hit = at(help->pos())) QToolTip::showText(help->globalPos(), hit->tip, this, hit->box.toAlignedRect());
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

// ── the window ───────────────────────────────────────────────────────────────

WifiChannelView::WifiChannelView(QWidget *parent) : QDialog(parent) {
    using namespace pageparts;
    setObjectName(QStringLiteral("wifiChannelStudio"));  // its size is remembered apart from the classic window's
    setWindowTitle(tr("Wi-Fi Channel View"));
    resize(1280, 820);
    auto *page = new QVBoxLayout(this);
    page->setContentsMargins(theme::GAP_L, theme::GAP_L, theme::GAP_L, theme::GAP_L);
    page->setSpacing(theme::GAP_M);

    auto *tiles = new ReadingTiles;
    adapter_ = tiles->add(tr("Adapter"), new dials::GlyphTile(QStringLiteral("chip"), 40));
    own_ = tiles->add(tr("Your network"), new dials::GlyphTile(QStringLiteral("wifi"), 40));
    seen_ = tiles->add(tr("Networks seen"), new dials::GlyphTile(QStringLiteral("globe"), 40));
    read_ = tiles->add(tr("List read at"), new dials::GlyphTile(QStringLiteral("history"), 40), tr("The ages in this window count up to this moment."));
    for (QLabel *value : {adapter_, own_, seen_, read_}) value->setTextFormat(Qt::PlainText);
    page->addWidget(tiles);

    bands_ = new homeparts::SegmentCombo;
    bands_->addItem(tr("All bands"));
    for (const char *name : BAND_NAMES) bands_->addItem(QLatin1String(name));
    bands_->setFixedWidth(440);
    bands_->setAccessibleName(tr("Band"));
    page->addWidget(bands_, 0, Qt::AlignHCenter);

    body_ = new QStackedWidget;
    auto *content = new QWidget;
    auto *column = new QVBoxLayout(content);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(theme::GAP_M);
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("healthCard"));
    auto *inside = new QVBoxLayout(card);
    inside->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
    chart_ = new WifiChannelChart;
    inside->addWidget(chart_);
    column->addWidget(card, 3);
    table_ = new QTreeWidget;
    table_->setObjectName(QStringLiteral("wifiChannelTable"));
    table_->setColumnCount(Columns);
    table_->setHeaderLabels({tr("Network"), tr("Signal"), tr("Channel"), tr("Band"), tr("Width"), tr("Share its channels"), tr("Last seen"), tr("Address (BSSID)"),
                             tr("Frequency (MHz)"), tr("Center (MHz)"), tr("Range source"), tr("Freshness")});
    table_->headerItem()->setToolTip(Shared, tr("Other networks of this list whose advertised channels overlap those of this one."));
    table_->setRootIsDecorated(false);
    table_->setAlternatingRowColors(true);
    table_->setUniformRowHeights(true);
    table_->setMinimumHeight(130);
    TableFit::apply(table_, Name);
    table_->setSortingEnabled(true);
    table_->sortByColumn(Signal, Qt::DescendingOrder);
    column->addWidget(table_, 2);
    note_ = new QLabel;
    note_->setProperty("role", "muted");
    note_->setAlignment(Qt::AlignCenter);
    note_->setWordWrap(true);
    column->addWidget(note_);
    body_->addWidget(content);

    auto *empty = new QFrame;
    empty->setObjectName(QStringLiteral("healthCard"));
    auto *middle = new QVBoxLayout(empty);
    middle->setContentsMargins(theme::GAP_XL, theme::GAP_XL, theme::GAP_XL, theme::GAP_XL);
    middle->setSpacing(theme::GAP_M);
    middle->addStretch(1);
    middle->addWidget(new dials::GlyphTile(QStringLiteral("wifi"), 72), 0, Qt::AlignHCenter);
    emptyTitle_ = new QLabel;
    emptyTitle_->setProperty("role", "title");
    emptyText_ = new QLabel;
    emptyText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    for (QLabel *l : {emptyTitle_, emptyText_}) {
        l->setTextFormat(Qt::PlainText);
        l->setAlignment(Qt::AlignCenter);
        l->setWordWrap(true);
        middle->addWidget(l);
    }
    middle->addStretch(1);
    body_->addWidget(empty);
    page->addWidget(body_, 1);

    recent_ = new QCheckBox(tr("Only the last 60 s"));
    recent_->setToolTip(tr("Shows only networks that the kernel itself saw less than a minute before the list was read."));
    details_ = new QCheckBox(tr("Technical details"));
    details_->setToolTip(tr("Adds frequency, center, the source of the width and how sure the age is to the table."));
    refresh_ = new QPushButton(tr("Refresh"));
    glyphs::button(refresh_, "sync");
    refresh_->setToolTip(tr("Reads the results the system already has again."));
    rescan_ = new QPushButton(tr("Rescan"));
    glyphs::button(rescan_, "wifi");
    auto *close = new QPushButton(tr("Close"));
    for (QPushButton *key : {refresh_, rescan_, close}) key->setAutoDefault(false);
    page->addWidget(new ActionBar(recent_, new Keys(refresh_, primary(rescan_), close), details_));

    connect(refresh_, &QPushButton::clicked, this, &WifiChannelView::refreshWanted);
    connect(rescan_, &QPushButton::clicked, this, &WifiChannelView::rescanWanted);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(recent_, &QCheckBox::toggled, this, &WifiChannelView::render);
    connect(bands_, &QComboBox::currentIndexChanged, this, &WifiChannelView::render);
    const auto columns = [this](bool on) { for (int c : {Frequency, Centre, Source, Freshness}) table_->setColumnHidden(c, !on); };
    connect(details_, &QCheckBox::toggled, this, columns);
    columns(false);
    connect(table_, &QTreeWidget::itemSelectionChanged, this, [this] {
        const auto rows = table_->selectedItems();
        chart_->select(rows.isEmpty() ? QString() : rows.first()->data(0, KeyRole).toString());
    });
    connect(chart_, &WifiChannelChart::picked, this, [this](const QString &key) {
        table_->clearSelection();
        for (int i = 0; !key.isEmpty() && i < table_->topLevelItemCount(); ++i) {
            if (table_->topLevelItem(i)->data(0, KeyRole).toString() != key) continue;
            table_->setCurrentItem(table_->topLevelItem(i));
            table_->scrollToItem(table_->topLevelItem(i));
            break;
        }
    });
    setScan({});
}

QString WifiChannelView::ageText(const wifiage::Age &age) {
    if (!age.ms) return tr("Age unknown");
    const auto seconds = static_cast<qulonglong>(*age.ms / 1000);
    return age.observed ? tr("%1 s ago").arg(seconds) : tr("At least %1 s ago").arg(seconds);
}

void WifiChannelView::setScan(const Scan &scan) {
    scan_ = scan;
    render();
}

void WifiChannelView::render() {
    const QString dash = QStringLiteral("—");
    const bool ready = scan_.state == Scan::Ready, shown = ready && !scan_.nets.isEmpty();
    adapter_->setText(scan_.iface.isEmpty() ? dash : scan_.iface);
    read_->setText(ready && scan_.received.isValid() ? scan_.received.toLocalTime().time().toString(QStringLiteral("HH:mm:ss")) : dash);
    seen_->setText(ready ? QString::number(std::max<qint64>(scan_.total, scan_.nets.size())) : dash);
    QString own = dash;
    for (const Net &n : std::as_const(scan_.nets)) if (n.associated) {
        own = own_->fontMetrics().elidedText(nameOf(n), Qt::ElideRight, 130);
        if (n.channel > 0) own += QStringLiteral(" · ") + tr("ch. %1").arg(n.channel);
        own_->setToolTip(nameOf(n).toHtmlEscaped());
        break;
    }
    own_->setText(own);

    refresh_->setEnabled(!scan_.scanning);
    rescan_->setEnabled(scan_.canRescan && !scan_.scanning);
    rescan_->setText(scan_.scanning ? tr("Scanning…") : tr("Rescan"));
    rescan_->setToolTip(scan_.canRescan ? tr("Asks NetworkManager for a fresh scan. It takes a few seconds.")
                                        : tr("Needs NetworkManager (nmcli). The list shows the results the system already has."));
    for (QWidget *w : std::initializer_list<QWidget *>{bands_, recent_, details_}) w->setEnabled(shown);
    body_->setCurrentIndex(shown ? 0 : 1);
    if (!shown) {
        QString title, text;
        switch (scan_.state) {
        case Scan::Reading:
            title = tr("Reading the scan results…");
            break;
        case Scan::NoAdapter:
            title = tr("No wireless adapter");
            text = tr("This computer has no wireless adapter, or it is switched off.");
            break;
        case Scan::NoTool:
            title = tr("The iw program is missing");
            text = tr("Centurion reads nearby networks with it. Install it, then press Refresh:") + QLatin1Char('\n') + scan_.error;
            break;
        case Scan::Changed:
            title = tr("The wireless adapter changed");
            text = tr("The old results belong to another adapter and were dropped. Press Refresh.");
            break;
        case Scan::Failed:
            title = tr("The scan results could not be read");
            text = scan_.error;
            break;
        case Scan::Ready:
            title = tr("No networks in the scan results yet");
            text = !scan_.error.isEmpty() ? scan_.error : scan_.canRescan ? tr("The system has not looked for networks lately. Press Rescan.")
                 : tr("The system has not looked for networks lately. Without NetworkManager it cannot be asked to from here.");
            break;
        }
        if (scan_.scanning) { title = tr("Scanning…"); text = tr("The results appear here in a few seconds."); }
        emptyTitle_->setText(title);
        emptyText_->setText(text);
        emptyText_->setVisible(!text.isEmpty());
        table_->clear();
        chart_->setNets({});
        return;
    }

    const int band = bands_->currentIndex() - 1;
    QList<Net> nets;
    for (const Net &n : std::as_const(scan_.nets)) {
        if (recent_->isChecked() && !n.recent()) continue;
        nets.append(n);
    }
    chart_->setBand(band);
    chart_->setNets(nets);
    fillTable(nets);

    QStringList said;
    if (!scan_.error.isEmpty()) said << scan_.error;
    const bool alone = scan_.nets.size() == 1 && scan_.nets.first().associated;
    if (alone && scan_.canRescan) said << tr("The system remembers only your own network right now. Press Rescan to see the others.");
    if (scan_.total > scan_.nets.size()) said << tr("%1 of %2 networks are shown; the counts leave out the rest.").arg(scan_.nets.size()).arg(scan_.total);
    said << tr("The counts come from the channels that networks advertise, not from measured traffic. Click a network to find it in the chart or the table.");
    note_->setText(said.join(QLatin1Char(' ')));
}

void WifiChannelView::fillTable(const QList<Net> &nets) {
    const auto rows = table_->selectedItems();
    const QString keep = rows.isEmpty() ? QString() : rows.first()->data(0, KeyRole).toString();
    const int scroll = table_->verticalScrollBar()->value(), band = bands_->currentIndex() - 1;
    const QString unknown = tr("Unknown");
    constexpr double LAST = std::numeric_limits<double>::infinity();
    {
        const QSignalBlocker quiet(table_);
        table_->setSortingEnabled(false);
        table_->clear();
        for (qsizetype i = 0; i < nets.size(); ++i) {
            const Net &n = nets.at(i);
            if (band >= 0 && n.band() != band) continue;
            auto *row = new Row(table_);
            row->setData(0, KeyRole, n.key());
            row->setText(Name, nameOf(n));
            row->setText(Signal, n.signal ? tr("%1 dBm").arg(*n.signal) : unknown);
            row->setData(Signal, SortRole, n.signal.value_or(-LAST));
            row->setText(Primary, n.channel > 0 ? QString::number(n.channel) : unknown);
            row->setData(Primary, SortRole, n.channel > 0 ? double(n.channel) : LAST);
            row->setText(Band, n.band() >= 0 ? QString::fromLatin1(BAND_NAMES[n.band()]) : unknown);
            row->setData(Band, SortRole, n.band() >= 0 ? double(n.band()) : LAST);
            row->setText(Width, widthText(n));
            row->setData(Width, SortRole, n.range ? double(n.range->first.width + (n.range->second ? n.range->second->width : 0)) : LAST);
            const auto o = overlap(nets, i);
            row->setText(Shared, !o ? unknown : o->unknown ? tr("%1 (+%2 unknown)").arg(o->shared).arg(o->unknown) : QString::number(o->shared));
            row->setData(Shared, SortRole, o ? double(o->shared) : LAST);
            if (o) row->setToolTip(Shared, tr("%1 / %2 known; %3 unknown rows").arg(o->shared).arg(o->known).arg(o->unknown));
            row->setText(Age, ageText(n.age));
            row->setData(Age, SortRole, n.age.ms ? double(*n.age.ms) : LAST);
            row->setText(Address, n.bssid);
            row->setText(Frequency, n.band() >= 0 ? QString::number(n.freq) : unknown);
            row->setData(Frequency, SortRole, n.band() >= 0 ? double(n.freq) : LAST);
            row->setText(Centre, !n.range ? unknown : n.range->second ? QStringLiteral("%1 / %2").arg(n.range->first.center).arg(n.range->second->center)
                                                                      : QString::number(n.range->first.center));
            row->setData(Centre, SortRole, n.range ? double(n.range->first.center) : LAST);
            row->setText(Source, n.source.isEmpty() ? unknown : n.source);
            row->setText(Freshness, !n.age.ms ? unknown : *n.age.ms >= wifiage::staleMs ? tr("Stale (≥ 60 s)")
                                    : n.age.observed ? tr("Observed within 60 s") : tr("Age bound below 60 s"));
            if (n.associated) {
                QFont bold = table_->font();
                bold.setBold(true);
                for (int c = 0; c < Columns; ++c) row->setFont(c, bold);
                row->setToolTip(Name, tr("Your network"));
            }
            if (!keep.isEmpty() && n.key() == keep) row->setSelected(true);
        }
        table_->setSortingEnabled(true);
    }
    table_->verticalScrollBar()->setValue(scroll);
    const auto now = table_->selectedItems();
    chart_->select(now.isEmpty() ? QString() : now.first()->data(0, KeyRole).toString());
}
