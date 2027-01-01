#include "livetiles.h"
#include "dither.h"
#include "dials.h"
#include "glyphs.h"

#include "theme.h"
#ifdef CENTURION_HOME_TEST
#include "sysinfo.h"
#endif
#include <time.h>
#include <chrono>

#include <QEvent>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QResizeEvent>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace livetiles {
static qint64 sampleClock() {
#ifdef CENTURION_HOME_TEST
    return sysinfo::presentationClock().count();
#else
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) == 0) return qint64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

QList<int> rowSizes(int count, int fit) {
    if (count <= 0) return {};
    fit = std::max(1, fit);
    // A divisor can waste whole rows: ten sensors at four across need
    // 4 + 3 + 3, not five pairs. Keep the widest tiles at the end for detail.
    const int rows = 1 + (count - 1) / fit;
    QList<int> out;
    for (int r = 0; r < rows; ++r) out.append(count / rows + (r < count % rows ? 1 : 0));
    return out;
}

std::optional<double> number(const QString &text, const QString &unit, bool largest) {
    // Every tile asks on every sample, always with one of a few fixed units. GUI thread only.
    static QHash<QString, QRegularExpression> patterns;
    QRegularExpression &re = patterns[unit];
    if (re.pattern().isEmpty()) re.setPattern(QStringLiteral("(-?\\d+(?:[.,]\\d+)?)\\s*") + QRegularExpression::escape(unit));
    std::optional<double> out;
    for (auto it = re.globalMatch(text); it.hasNext();) {
        bool ok = false;
        const double v = it.next().captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
        if (!ok) continue;
        if (!largest) return v;
        if (!out || v > *out) out = v;
    }
    return out;
}

Headline headline(const QString &text, const QString &unit, bool largest) {
    QStringList parts = text.split(QStringLiteral("  ·  "));
    const auto wanted = unit.isEmpty() ? std::nullopt : number(text, unit, largest);
    if (!largest || !wanted) return {parts.takeFirst(), parts.join(QStringLiteral("  ·  "))};
    const QString big = QStringLiteral("%1 %2").arg(QString::number(*wanted), unit);
    // The unit stands once, beside the big number.
    for (QString &part : parts) part = part.replace(unit, unit == QLatin1String("°C") ? QStringLiteral("°") : QString()).trimmed();
    return {big, parts.join(QStringLiteral("  ·  "))};
}

Sparkline::Sparkline(QWidget *parent)
    : QWidget(parent), warn_(std::numeric_limits<double>::infinity()), danger_(std::numeric_limits<double>::infinity()) {
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    setAttribute(Qt::WA_TransparentForMouseEvents);
}

QSize Sparkline::minimumSizeHint() const { return {0, std::max(20, fontMetrics().height() + 4)}; }
QSize Sparkline::sizeHint() const { return {60, minimumSizeHint().height()}; }

void Sparkline::push(std::optional<double> value, std::optional<qint64> capturedMs) {
    const qint64 now = sampleClock();
    const qint64 at = capturedMs.value_or(now);
    const QList<double> before = values_;
    const QList<bool> breaks = breaks_;
    const bool missing = !value || !std::isfinite(*value), gap = gap_;
    if (missing) gap_ = true;
    else if (at > latestAt_ && at <= now) {
        breaks_.append(gap_ || (!times_.isEmpty() && at - times_.last() > std::max(5000, 3 * step_)));
        times_.append(at);
        values_.append(*value);
        latestAt_ = at;
        gap_ = false;
    }
    while (!times_.isEmpty() && (times_.first() <= now - qint64(history_) * 2000 || times_.size() > 8192)) {
        times_.removeFirst(); values_.removeFirst(); breaks_.removeFirst();
    }
    // The place is taken once there is something to draw, and given back when the last reading has left the time axis.
    if (values_.isEmpty()) { if (!isHidden()) hide(); return; }
    if (isHidden() && parentWidget()) show();
    // A reading that never moved leaves a full trace as it was.
    if (missing || gap != gap_ || values_ != before || breaks_ != breaks) update();
}

void Sparkline::paintEvent(QPaintEvent *) {
    if (values_.isEmpty()) return;
    double lo = values_.first(), hi = lo;
    for (double v : std::as_const(values_)) { lo = std::min(lo, v); hi = std::max(hi, v); }
    // A flat reading draws a level line in the middle instead of noise blown up to full height.
    const double span = std::max(hi - lo, std::max(minSpan_, std::max(1.0, std::abs(hi) * 0.05)));
    const double mid = (hi + lo) / 2;
    QRectF r = QRectF(rect()).adjusted(3, 3, -3, -3);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (flood_) {
        // The card's corners cut the wash; a caption line above holds what the trace covers.
        QPainterPath corners;
        const double round = 19;
        corners.addRoundedRect(QRectF(0, -2 * round, width(), height() + 2 * round), round, round);
        p.setClipPath(corners);
        const int line = fontMetrics().height();
        const int seconds = int((times_.last() - times_.first()) / 1000);
        p.setPen(QColor(theme::FG_DIM));
        const QRectF caption(theme::GAP_L, 0, width() - 2 * theme::GAP_L, line);
        if (values_.size() > 1) p.drawText(caption, Qt::AlignLeft | Qt::AlignVCenter, seconds < 60 ? QObject::tr("%1 s").arg(seconds) : QObject::tr("%1 min").arg(seconds / 60));
        if (values_.size() > 1) p.drawText(caption, Qt::AlignRight | Qt::AlignVCenter, QObject::tr("%1 to %2 °C").arg(lo, 0, 'f', 0).arg(hi, 0, 'f', 0));
        r = QRectF(0, line + 4, width(), height() - line - 12);
    } else if (minSpan_ > 0) {
        const QString top = QString::number(mid + span / 2, 'f', 0), bottom = QString::number(mid - span / 2, 'f', 0);
        const int width = std::max(fontMetrics().horizontalAdvance(top), fontMetrics().horizontalAdvance(bottom));
        const QRectF scale(r.right() - width, 0, width, height());
        p.setPen(QColor(theme::MUTED));
        p.drawText(scale, Qt::AlignRight | Qt::AlignTop, top);
        if (height() >= 2 * fontMetrics().height()) p.drawText(scale, Qt::AlignRight | Qt::AlignBottom, bottom);
        r.setRight(scale.left() - theme::GAP_S);
        p.setPen(QPen(QColor(theme::BORDER_SOFT), 1));
        for (const double y : {r.top(), r.center().y(), r.bottom()}) p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
    }
    if (r.width() <= 0 || r.height() <= 0) return;
    // A fixed time axis; never join across missing readings or a polling hiatus.
    const qint64 now = sampleClock();
    const qint64 range = std::max<qint64>(1, qint64(history_) * 2000);
    QList<QPainterPath> segments;
    for (qsizetype i = 0; i < values_.size(); ++i) {
        if (times_[i] < now - range) continue;
        const double x = r.right() - r.width() * double(now - times_[i]) / range;
        const double y = r.center().y() - (values_[i] - mid) / span * r.height();
        if (segments.isEmpty() || breaks_[i]) {
            QPainterPath segment; segment.moveTo(x, y); segments.append(segment);
        } else segments.last().lineTo(x, y);
    }
    if (segments.isEmpty()) return;
    const double last = values_.last();
    // Match the two temperature series in the main plot. Thermal limits
    // always take priority and palette changes are picked up at paint time.
    const char *normal = ink_ ? *ink_ : series_ == Series::Cpu ? theme::INFO : series_ == Series::Gpu ? theme::OK : theme::ACCENT;
    const QColor ink(last >= danger_ ? theme::DANGER : last >= warn_ ? theme::WARN : normal);
    const QPointF end = segments.last().currentPosition();
    for (const auto &path : segments) {
        if (path.elementCount() < 2) continue;
        QPainterPath area(path);
        area.lineTo(path.currentPosition().x(), height());
        area.lineTo(path.elementAt(0).x, height());
        area.closeSubpath();
        QColor tint = ink, none = ink;
        tint.setAlpha(theme::experimentalEnabled() ? 105 : 52);
        none.setAlpha(0);
        if (theme::experimentalEnabled()) dither::fill(p, area, r.top(), height(), tint, none, theme::ground());
        else {
            QLinearGradient wash(0, r.top(), 0, height());
            wash.setColorAt(0, tint);
            wash.setColorAt(1, none);
            p.fillPath(area, theme::shade(wash));
        }
        if (theme::experimentalEnabled()) dials::glow(p, path, ink, 1.7, 0.8);
        else p.strokePath(path, QPen(ink, 1.6, Qt::SolidLine, Qt::FlatCap, Qt::BevelJoin));
    }
    if (flood_ || gap_ || now - latestAt_ > std::max(5000, 3 * step_)) return;
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    p.drawEllipse(end, 2.4, 2.4);
}

// ── crest dial ──────────────────────────────────────────────────────────────

static constexpr double DIAL_LO = 30, DIAL_HI = 105;  // °C from the left end of the crest to the right end
static constexpr int DIAL_TICKS = 73;
static constexpr double DIAL_FROM = -205, DIAL_SPAN = 230;  // degrees, clockwise from the right as on screen
static constexpr double dialTick(int i) { return DIAL_LO + double(i) / (DIAL_TICKS - 1) * (DIAL_HI - DIAL_LO); }

CrestDial::CrestDial(Sparkline::Series series, QLabel *value, QWidget *parent)
    : QWidget(parent), series_(series), value_(value), note_(new QLabel(this)) {
    value->setParent(this);
    value->setProperty("role", "dialValue");
    note_->setProperty("role", "sensorDetail");
    for (QLabel *l : {value_, note_}) l->setAlignment(Qt::AlignCenter);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void CrestDial::setReading(const QString &text) {
    if (value_->text() != text) value_->setText(text);
}

void CrestDial::setValue(std::optional<double> celsius) {
    // Painting the crest is most of what an idle Home costs: only when the picture changes.
    const auto picture = [this] { return std::tuple(litTicks(), zone(), peak_); };
    const auto before = picture();
    const QColor light = glow();
    now_ = celsius;
    if (parentWidget() && glow() != light) parentWidget()->update();  // its light falls on the card
    if (celsius && (!peak_ || *celsius > *peak_)) peak_ = celsius;
    if (picture() != before) updateNote();
}

int CrestDial::litTicks() const {
    int lit = 0;
    while (now_ && lit < DIAL_TICKS && dialTick(lit) <= *now_) ++lit;
    return lit;
}

// 2: at the limit, 1: close to it.
int CrestDial::zone() const {
    if (!now_) return 0;
    const double limit = limit_.value_or(DIAL_HI + 1);
    return limit_ && *now_ >= limit - 2 ? 2 : *now_ >= limit - 8 ? 1 : 0;
}

void CrestDial::setLimit(std::optional<double> celsius) {
    if (limit_ == celsius) return;
    const QColor light = glow();
    limit_ = celsius;
    if (parentWidget() && glow() != light) parentWidget()->update();
    updateNote();
}

void CrestDial::updateNote() {
    QStringList note;
    if (limit_) note << QObject::tr("limit %1").arg(*limit_, 0, 'f', 0);
    if (peak_) note << QObject::tr("peak %1").arg(*peak_, 0, 'f', 0);
    const QString text = note.join(QStringLiteral(" · "));
    if (note_->text() != text) note_->setText(text);
    update();
}

bool CrestDial::event(QEvent *e) {
    const bool done = QWidget::event(e);
    if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest) arrange();
    return done;
}

// The side of the square the crest is laid out in; four fifths of its height are used.
double CrestDial::size() const { return std::min({double(width()), height() / 0.815, 330.0}); }

QPointF CrestDial::centre() const { return {width() / 2.0, (height() - size() * 0.815) / 2 + size() / 2}; }
QColor CrestDial::ink() const {
    const int state = zone();
    return QColor(QString::fromLatin1(state == 2 ? theme::DANGER : state == 1 ? theme::WARN
                                      : ink_ ? *ink_ : series_ == Sparkline::Series::Cpu ? theme::INFO : theme::OK));
}
QColor CrestDial::glow() const { return now_ ? ink() : QColor(); }

void CrestDial::arrange() {
    const double s = size(), cy = (height() - s * 0.815) / 2 + s / 2;
    const int number = value_->sizeHint().height(), note = note_->sizeHint().height();
    // Number and note as one block in the middle of the disc.
    const int top = int(cy - (number + note) / 2.0);
    value_->setGeometry(0, top, width(), number);
    note_->setGeometry(0, top + number - 2, width(), note);
}

void CrestDial::paintEvent(QPaintEvent *) {
    const double s = size();
    if (s < 90) return;
    const QPointF c(width() / 2.0, (height() - s * 0.815) / 2 + s / 2);
    const double limit = limit_.value_or(DIAL_HI + 1), inner = s * 0.355, rail = inner - s * 0.032;
    const int lit = litTicks();
    const QColor live = ink();
    const bool light = dials::light();
    const QColor rest = dials::alpha(QColor(light ? theme::MUTED : theme::FG), light ? 0.35 : 0.20);
    const QColor over = dials::alpha(QColor(ink_ ? theme::WARN : theme::DANGER), 0.50);
    const auto share = [](double celsius) { return std::clamp((celsius - DIAL_LO) / (DIAL_HI - DIAL_LO), 0.0, 1.0); };
    const auto at = [&](double part, double r) {
        const double a = (DIAL_FROM + DIAL_SPAN * part) * M_PI / 180;
        return c + QPointF(std::cos(a), std::sin(a)) * r;
    };
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const double thick = std::max(1.8, s * 0.0125);
    for (int i = 0; i < DIAL_TICKS; ++i) {
        const double part = double(i) / (DIAL_TICKS - 1);
        // Longest at the top, like the hair of the crest.
        const double tip = inner + s * (0.052 + 0.078 * std::pow(std::max(0.0, std::cos((part - 0.5) * M_PI)), 1.5));
        QPainterPath tick(at(part, inner));
        tick.lineTo(at(part, tip));
        if (i < lit) {
            const double along = lit > 1 ? double(i) / (lit - 1) : 1;
            dials::glow(p, tick, dials::blend(dials::blend(live, QColor(theme::BG0), ink_ ? 0.28 : 0.40),
                                             dials::blend(live, light ? live : QColor(Qt::white), ink_ ? 0.06 : 0.35), along), thick, 0.7);
        } else {
            p.strokePath(tick, QPen(dialTick(i) >= limit ? over : rest, thick, Qt::SolidLine, Qt::RoundCap));
        }
    }
    // The disc: dark glass, lit from above.
    const double disc = s * 0.292;
    p.setPen(QPen(dials::alpha(QColor(light ? theme::BORDER : theme::FG), light ? 0.8 : 0.24), 1));
    p.setBrush(light ? QColor(255, 255, 255, 190) : QColor(0, 0, 0, 120));
    p.drawEllipse(c, disc, disc);
    if (!light && theme::richGraphics()) {
        QRadialGradient sheen(c - QPointF(0, disc * 0.8), disc * 1.9);
        sheen.setColorAt(0, dials::alpha(QColor(theme::FG), 0.17));
        sheen.setColorAt(0.6, dials::alpha(QColor(theme::FG), 0.03));
        sheen.setColorAt(1, dials::alpha(QColor(theme::FG), 0));
        p.setPen(Qt::NoPen);
        p.setBrush(sheen);
        p.drawEllipse(c, disc, disc);
    }
    if (ink_ && zone() == 2) {
        QPainterPath rim;
        rim.addEllipse(c, disc, disc);
        p.fillPath(rim, dials::alpha(live, 0.28));
        dials::glow(p, rim, live, 2.5);
    }
    p.setBrush(Qt::NoBrush);
    p.strokePath(dials::arc(c, rail, DIAL_FROM, DIAL_SPAN), QPen(dials::alpha(rest, 0.22), 3, Qt::SolidLine, Qt::RoundCap));
    if (now_) {
        // Up to the last lit tick, so the picture changes only when a tick does.
        const double end = lit > 0 ? double(lit - 1) / (DIAL_TICKS - 1) : 0;
        dials::glow(p, dials::arc(c, rail, DIAL_FROM, std::max(0.1, DIAL_SPAN * end)), live, 3, 0.7);
        p.setPen(QPen(live, 2.5));
        p.setBrush(Qt::white);
        p.drawEllipse(at(end, rail), 5, 5);
    }
    if (peak_) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(theme::WARN));
        p.drawEllipse(at(share(*peak_), rail), 2.7, 2.7);
    }
}

// ── processor card ──────────────────────────────────────────────────────────

SensorCard::SensorCard(const QString &title, const char *glyph, Sparkline::Series series, QLabel *value, QWidget *parent)
    : QFrame(parent), title_(new glyphs::Caption(title, QString::fromLatin1(glyph), 18)), subtitle_(new QLabel(this)),
      dial_(new CrestDial(series, value, this)), trace_(new Sparkline(this)) {
    setProperty("homeCard", true);
    setProperty("tint", series == Sparkline::Series::Cpu ? "cpu" : "gpu");
    title_->setParent(this);
    title_->setProperty("role", "cardTitle");
    subtitle_->setProperty("role", "sensorDetail");
    subtitle_->setAlignment(Qt::AlignCenter);
    trace_->setSeries(series);
    trace_->setScale(10);
    trace_->setFlood(true);
    trace_->setHistory(300);  // 10 min
    trace_->setToolTip(QObject::tr("Temperature over the last 10 minutes"));
    trace_->setAttribute(Qt::WA_TransparentForMouseEvents, false);
}

// The light of the crest falls on the panel behind it.
void SensorCard::paintEvent(QPaintEvent *event) {
    QFrame::paintEvent(event);
    QColor hue = dial_->glow();
    if (!hue.isValid() || dials::light()) return;
    if (dial_->calm()) hue = theme::pageLight();  // no green or red cast over the card
    const QPointF c = QPointF(dial_->pos()) + dial_->centre();
    const double r = dial_->size() * 0.78;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath face;
    face.addRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 19, 19);
    const double most = theme::readableTint(theme::pigment(hue), 0.5);
    QRadialGradient halo(c, r);
    halo.setColorAt(0.30, dials::alpha(theme::pigment(hue), most));
    halo.setColorAt(0.62, dials::alpha(theme::pigment(hue), most * 0.45));
    halo.setColorAt(1, dials::alpha(theme::pigment(hue), 0));
    dither::fill(p, face, QRectF(c.x() - r, c.y() - r, 2 * r, 2 * r), halo, theme::ground());
}

void FactLine::paintEvent(QPaintEvent *event) {
    if (sizeHint().width() <= width()) { QLabel::paintEvent(event); return; }
    QPainter p(this);
    p.setPen(palette().color(foregroundRole()));
    p.setFont(font());
    p.drawText(contentsRect(), Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(text(), Qt::ElideRight, contentsRect().width()));
}

void SensorCard::setSubtitle(const QString &text) { subtitle_->setText(text); }

void SensorCard::setRyzen() {
    setProperty("brand", "ryzen");
    dial_->setRedInk(theme::RYZEN);
    trace_->setInk(theme::RYZEN);
}

void SensorCard::addRow(QLabel *name, QLabel *value, QLabel *detail) {
    // The groups before may have come in another order than the names: "CCD1" can report first.
    for (QLabel *l : {name, value, detail}) if (l) {
        l->setParent(this);
        l->setAlignment(Qt::AlignCenter);
        l->setWordWrap(false);
    }
    name->setProperty("role", "sensorName");
    if (detail) detail->setProperty("role", "sensorDetail");
    value->setProperty("domain", property("tint"));
    value->setProperty("brand", property("brand"));
    groups_.append({name, value, detail});
    std::stable_sort(groups_.begin(), groups_.end(), [](const Group &a, const Group &b) {
        const bool x = a.name->text().startsWith(QLatin1String("CCD")), y = b.name->text().startsWith(QLatin1String("CCD"));
        return x != y ? x : x && a.name->text() < b.name->text();
    });
    if (!isHidden() && isVisible()) for (QLabel *l : {name, value, detail}) if (l) l->show();
    arrange();
}

void SensorCard::setDetail(QLabel *detail, const QString &text) {
    if (detail->property("facts").toString() == text) return;
    detail->setProperty("facts", text);
    detail->setText(text);
    arrange();
}

QList<SensorCard::Group> SensorCard::shown() const {
    QList<Group> out;
    for (const Group &g : groups_) if (!g.value->isHidden()) out.append(g);
    return out;
}

bool SensorCard::wide(int width) const { return width >= 430; }  // narrower, the crest between the wings has no room for its own words
int SensorCard::headHeight() const {
    return theme::GAP_M + title_->sizeHint().height() + (subtitle_->text().isEmpty() ? 0 : subtitle_->sizeHint().height());
}

namespace {
constexpr int TRACE = 74;  // caption line and curve along the foot
int groupHeight(const QLabel *name, const QLabel *value, const QLabel *detail, bool lines) {
    const int facts = detail && !detail->property("facts").toString().isEmpty()
        ? lines ? int(detail->property("facts").toString().count(QStringLiteral(" · ")) + 1) : 1 : 0;
    return name->sizeHint().height() + value->sizeHint().height() + facts * (detail ? detail->fontMetrics().lineSpacing() : 0) + (facts ? 6 : 0);
}
}  // namespace

// What stands under the crest: single lines, plus the two wings where the card is too narrow for them.
int SensorCard::feet(const QList<Group> &groups, bool wings) const {
    int all = 0;
    if (!wings && groups.size() >= 2)
        all += theme::GAP_S + std::max(groupHeight(groups[0].name, groups[0].value, groups[0].detail, true), groupHeight(groups[1].name, groups[1].value, groups[1].detail, true));
    const qsizetype first = groups.size() >= 2 ? 2 : 0;
    if (groups.size() > first) all += int(groups.size() - first) * (fontMetrics().height() + 6);
    return all;
}

SensorCard::Parts SensorCard::own() const {
    const auto groups = shown();
    const int wing = groups.size() < 2 ? 0 : std::max(groupHeight(groups[0].name, groups[0].value, groups[0].detail, true),
                                                      groupHeight(groups[1].name, groups[1].value, groups[1].detail, true));
    return {headHeight(), wing, feet(groups, wide(width()))};
}

SensorCard::Parts SensorCard::common() const {
    const Parts mine = own();
    if (!peer_ || peer_->isHidden()) return mine;
    const Parts other = peer_->own();
    return {std::max(mine.head, other.head), std::max(mine.wing, other.wing), std::max(mine.foot, other.foot)};
}

void SensorCard::setPeer(SensorCard *peer) {
    peer_ = peer;
    arrange();
}

QSize SensorCard::minimumSizeHint() const {
    const Parts parts = common();
    return {260, parts.head + dial_->minimumSizeHint().height() + parts.foot + TRACE + theme::GAP_S};
}
QSize SensorCard::sizeHint() const {
    const QSize least = minimumSizeHint();
    return {std::max(420, least.width()), least.height() + 40};
}

bool SensorCard::event(QEvent *e) {
    const bool done = QFrame::event(e);
    if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show) arrange();
    return done;
}

void SensorCard::arrange() {
    const auto groups = shown();
    const bool side = wide(width());
    const QSize need = minimumSizeHint();
    if (need != need_) { need_ = need; updateGeometry(); }
    // Once for each change here: what the peer has of its own does not depend on this card, so it does not answer.
    if (const Parts mine = own(); mine != told_) {
        told_ = mine;
        if (peer_ && !peer_->isHidden()) peer_->arrange();
    }
    const Parts parts = common();
    const int inset = theme::GAP_M, titleHeight = title_->sizeHint().height();
    const int titleWidth = std::min(title_->sizeHint().width(), width() - 2 * inset);
    title_->setGeometry((width() - titleWidth) / 2, theme::GAP_M, titleWidth, titleHeight);
    subtitle_->setGeometry(inset, theme::GAP_M + titleHeight, width() - 2 * inset, subtitle_->sizeHint().height());
    subtitle_->setVisible(!subtitle_->text().isEmpty());
    trace_->setGeometry(1, height() - TRACE - 1, width() - 2, TRACE);
    const int head = parts.head, foot = parts.foot;
    const QRect room(inset, head, width() - 2 * inset, std::max(0, height() - head - TRACE - foot - theme::GAP_XS));
    const bool wings = groups.size() >= 2;
    // Equal wings leave the crest exactly on the card's axis.
    const int crest = std::min(330, int(room.height() / 0.815)) + theme::GAP_S;
    const int wing = side && wings ? std::max(104, (room.width() - crest) / 2) : 0;
    dial_->setGeometry(room.x() + wing, room.y(), room.width() - 2 * wing, room.height());
    const int tallest = parts.wing;
    const auto place = [tallest](const Group &g, const QRect &box, bool centred) {
        const QString facts = g.detail ? g.detail->property("facts").toString() : QString();
        if (g.detail) {
            // "balance_performance" may break where its words meet.
            const QString lines = QString(facts).replace(QStringLiteral(" · "), QStringLiteral("\n")).replace(QLatin1Char('_'), QLatin1Char(' '));
            // Setting the same value again asks for another arrangement, which would never come to rest.
            if (!g.detail->wordWrap()) g.detail->setWordWrap(true);
            if (g.detail->toolTip() != facts) g.detail->setToolTip(facts);
            if (g.detail->text() != lines) g.detail->setText(lines);
            g.detail->setVisible(!facts.isEmpty());
        }
        const int name = g.name->sizeHint().height(), value = g.value->sizeHint().height();
        // Both wings start on one line, whatever each has to say.
        int y = centred ? box.y() + std::max(0, (box.height() - tallest) / 2) : box.y();
        g.name->setGeometry(box.x(), y, box.width(), name);
        y += name;
        g.value->setGeometry(box.x(), y, box.width(), value);
        y += value + 6;
        if (g.detail) g.detail->setGeometry(box.x(), y, box.width(), std::max(g.detail->heightForWidth(box.width()), g.detail->fontMetrics().height()));
        g.name->show();
    };
    const auto role = [](QLabel *l, const char *name) {
        if (l->property("role").toString() == QLatin1String(name)) return;
        l->setProperty("role", name);
        l->style()->unpolish(l);
        l->style()->polish(l);
    };
    int y = room.bottom() + 1;
    if (wings) {
        role(groups[0].value, "wingValue");
        role(groups[1].value, "wingValue");
        if (side) {
            place(groups[0], {room.x(), room.y(), wing, room.height()}, true);
            place(groups[1], {room.right() + 1 - wing, room.y(), wing, room.height()}, true);
        } else {
            const int half = room.width() / 2;
            const int tall = std::max(groupHeight(groups[0].name, groups[0].value, groups[0].detail, true),
                                      groupHeight(groups[1].name, groups[1].value, groups[1].detail, true));
            place(groups[0], {room.x(), y, half, tall}, false);
            place(groups[1], {room.x() + room.width() - half, y, half, tall}, false);
            y += tall;
        }
    }
    // The other readings: "name  value  fact · fact", as one centred line each.
    const int line = fontMetrics().height() + 6;
    for (qsizetype i = wings ? 2 : 0; i < groups.size(); ++i, y += line) {
        const Group &g = groups[i];
        role(g.value, "sensorValue");
        const QString facts = g.detail ? g.detail->property("facts").toString() : QString();
        if (g.detail) {
            if (g.detail->wordWrap()) g.detail->setWordWrap(false);
            if (g.detail->text() != facts) g.detail->setText(facts);
            g.detail->setVisible(!facts.isEmpty());
        }
        const int gap = theme::GAP_S, name = g.name->sizeHint().width(), value = g.value->sizeHint().width();
        const int rest = facts.isEmpty() ? 0 : g.detail->sizeHint().width() + gap;
        int x = std::max(inset, (width() - name - gap - value - rest) / 2);
        g.name->setGeometry(x, y, name, line);
        x += name + gap;
        g.value->setGeometry(x, y, value, line);
        x += value + gap;
        if (rest) g.detail->setGeometry(x, y, std::max(0, std::min(rest, width() - inset - x)), line);
        g.name->show();
    }
    for (const Group &g : std::as_const(groups_)) if (g.value->isHidden()) {
        g.name->hide();
        if (g.detail) g.detail->hide();
    }
}

TileGrid::TileGrid(QWidget *parent) : QWidget(parent), rows_(new QVBoxLayout(this)) {
    setObjectName(QStringLiteral("liveTiles"));  // the style sheet sizes these readings
    rows_->setContentsMargins(0, 0, 0, 0);
    rows_->setSpacing(theme::GAP_S);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

namespace {
// Caption, reading and trace on top of each other. Not a QLayout: every new reading would then mark all
// layouts up to the page as changed and measure the whole page again, every two seconds. Here the page
// only hears of a reading that needs a different height.
class TileFrame final : public QFrame {
public:
    TileFrame(QWidget *parent, QLabel *caption, QLabel *value, QLabel *detail, const QString &glyph)
        : QFrame(parent), caption_(caption), value_(value), detail_(detail), spark_(new Sparkline(this)) {
        if (!glyph.isEmpty()) picture_ = new dials::GlyphTile(glyph, 40, nullptr, this);
        caption->setParent(this);
        value->setParent(this);
        if (detail) detail->setParent(this);
        spark_->hide();
    }
    Sparkline *spark() const { return spark_; }
    void setRing(dials::Ring *ring) {
        ring_ = ring;
        ring->setParent(this);
        ring->show();
    }

protected:
    bool event(QEvent *e) override {
        const bool done = QFrame::event(e);
        if (e->type() == QEvent::Resize && static_cast<QResizeEvent *>(e)->oldSize().width() != width()) widest_ = 0;
        if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show) arrange();
        return done;
    }

private:
    void arrange() {
        const bool roomy = theme::experimentalEnabled();
        QRect r = contentsRect().adjusted(roomy ? theme::GAP_M : theme::GAP_S, roomy ? theme::GAP_S : theme::GAP_XS,
                                          roomy ? -theme::GAP_M : -theme::GAP_S, roomy ? -theme::GAP_S : -theme::GAP_XS);
        if (picture_) {
            // The picture gives way first where the tile is too narrow for its words.
            const bool fits = r.width() >= 250;
            picture_->setVisible(fits);
            if (fits) {
                picture_->move(r.x(), r.y() + (r.height() - picture_->height()) / 2);
                r.setLeft(r.left() + picture_->width() + theme::GAP_M);
            }
        }
        if (r.width() <= 0) return;
        constexpr int gap = 2;
        const auto height = [&r](const QLabel *l) {
            return l->hasHeightForWidth() ? l->heightForWidth(r.width()) : l->sizeHint().height();
        };
        const bool plot = !spark_->isHidden();
        const int title = height(caption_);
        if (detail_) {
            const int reading = height(value_);
            // Caption, the big number with its trace beside it, the detail line under both.
            const int below = detail_->sizeHint().height();  // one line; the rest of it is in the tooltip
            const int needed = title + gap + reading + gap + below + this->height() - r.height();
            if (needed != minimumHeight()) setMinimumHeight(needed);
            const int middle = std::max(reading, r.height() - title - below - 2 * gap);
            const int number = std::min(value_->sizeHint().width(), r.width());
            caption_->setGeometry(r.x(), r.y(), r.width(), title);
            // Trace or ring at the right, as high as the tile; the words keep what is left.
            int words = r.width();
            if (ring_) {
                const int size = std::min(ring_->width(), r.height());
                words -= ring_->width() + theme::GAP_M;
                ring_->setVisible(words >= number);
                ring_->move(r.right() + 1 - ring_->width(), r.y() + (r.height() - size) / 2);
            } else if (plot) {
                widest_ = std::max(widest_, number);  // not this reading's own width: the trace would stretch and shrink with every digit
                const int trace = std::clamp(r.width() - widest_ - theme::GAP_L, 0, std::max(120, r.width() * 2 / 5));
                spark_->setGeometry(r.right() + 1 - trace, r.y() + 2, trace, r.height() - below - 4);
            }
            value_->setGeometry(r.x(), r.y() + title + gap, std::max(number, words), middle);
            detail_->setGeometry(r.x(), r.bottom() + 1 - below, std::max(0, words), below);
            return;
        }
        const int reading = height(value_);
        const int plotTop = title + gap + reading + gap;
        const int needed = plotTop - gap + (plot ? gap + spark_->minimumSizeHint().height() : 0)
                         + this->height() - r.height();
        // The enclosing tab stack can lose height-for-width information: a plain minimum always arrives.
        if (needed != minimumHeight()) setMinimumHeight(needed);
        caption_->setGeometry(r.x(), r.y(), r.width(), title);
        // Without a trace the reading gets the spare height; it stays directly under the caption.
        value_->setGeometry(r.x(), r.y() + title + gap, r.width(),
                            plot ? reading : std::max(reading, r.height() - title - gap));
        if (plot) spark_->setGeometry(r.x(), r.y() + plotTop, r.width(), std::max(0, r.height() - plotTop));
    }
    QLabel *caption_, *value_, *detail_;
    Sparkline *spark_;
    int widest_ = 0;  // of the numbers shown at this size
    dials::GlyphTile *picture_ = nullptr;
    dials::Ring *ring_ = nullptr;
};
}

dials::Ring *TileGrid::addRing(QLabel *value, const char *const &ink) {
    auto *ring = new dials::Ring(ink);
    static_cast<TileFrame *>(value->parentWidget())->setRing(ring);
    return ring;
}

Sparkline *TileGrid::add(QLabel *caption, QLabel *value, QLabel *detail, const QString &glyph) {
    auto *frame = new TileFrame(this, caption, value, detail, glyph);
    frame->setObjectName(QStringLiteral("telemetryReading"));
    // Ignored: the row, not the text, decides the width, so every tile in a row is equally wide.
    frame->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    value->setProperty("role", "telemetryValue");
    value->setWordWrap(!detail);  // a big number never wraps
    value->setAlignment(Qt::AlignLeading | (detail ? Qt::AlignVCenter : Qt::AlignTop));
    if (detail) {
        value->setProperty("role", "tileValue");
        detail->setProperty("role", "muted");
        detail->setWordWrap(!theme::experimentalEnabled());
    }
    value->setAccessibleDescription(caption->text());
    frame->hide();  // placed by reflow()
    tiles_.append({frame, value});
    value->installEventFilter(this);
    scheduleReflow();
    return frame->spark();
}

bool TileGrid::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::ShowToParent || event->type() == QEvent::HideToParent) scheduleReflow();
    return QWidget::eventFilter(watched, event);
}

void TileGrid::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    reflow();
}

void TileGrid::scheduleReflow() {
    if (pending_) return;
    pending_ = true;
    QTimer::singleShot(0, this, [this] { pending_ = false; reflow(); });
}

void TileGrid::reflow() {
    QList<QFrame *> visible;
    for (const Tile &t : std::as_const(tiles_)) if (!t.value->isHidden()) visible.append(t.frame);
    const int minWidth = std::max(152, fontMetrics().horizontalAdvance(QLatin1Char('M')) * 15)
                       + 2 * theme::GAP_S;
    const int gap = rows_->spacing();
    // At most five a row: wider tiles keep two-value readings on one line.
    const int fit = std::clamp((width() + gap) / (minWidth + gap), 1, 5);
    const QList<int> sizes = rowSizes(int(visible.size()), fit);
    if (visible == placed_ && sizes == placedSizes_) return;
    placed_ = visible;
    placedSizes_ = sizes;
    while (rows_->count()) {
        QLayoutItem *item = rows_->takeAt(0);
        if (auto *row = item->layout()) while (QLayoutItem *child = row->takeAt(0)) delete child;
        delete item;
    }
    for (const Tile &t : std::as_const(tiles_)) if (!visible.contains(t.frame)) t.frame->hide();
    int next = 0;
    for (int r = 0; r < sizes.size(); ++r) {
        auto *row = new QHBoxLayout;
        row->setSpacing(gap);
        for (int i = 0; i < sizes.at(r); ++i) {
            QFrame *frame = visible.at(next++);
            row->addWidget(frame, 1);
            frame->show();
        }
        rows_->addLayout(row, 1);
    }
}

}  // namespace livetiles
