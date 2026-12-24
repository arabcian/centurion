#include "livetiles.h"
#include "glyphs.h"

#include "theme.h"

#include <QEvent>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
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

void Sparkline::push(std::optional<double> value) {
    // Keep the history, but never present the old endpoint as a live reading.
    if (!value || !std::isfinite(*value)) {
        if (!isHidden()) hide();
        return;
    }
    if (isHidden() && parentWidget()) show();
    values_.append(*value);
    steps_.append(step_);
    covered_ += step_;
    while (values_.size() > 2 && covered_ > qint64(history_) * 2000) {
        values_.removeFirst();
        covered_ -= steps_.takeFirst();
    }
    update();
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
    if (minSpan_ > 0) {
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
    QPainterPath path;
    for (int i = 0; i < values_.size(); ++i) {
        const double x = r.right() - r.width() * (values_.size() - 1 - i) / (std::max<qsizetype>(qint64(history_) * 2000 / step_, values_.size()) - 1);
        const double y = r.center().y() - (values_.at(i) - mid) / span * r.height();
        if (i == 0) path.moveTo(x, y); else path.lineTo(x, y);
    }
    const double last = values_.last();
    // Match the two temperature series in the main plot. Thermal limits
    // always take priority and palette changes are picked up at paint time.
    const char *normal = series_ == Series::Cpu ? theme::INFO : series_ == Series::Gpu ? theme::OK : theme::ACCENT;
    const QColor ink(last >= danger_ ? theme::DANGER : last >= warn_ ? theme::WARN : normal);
    const QPointF end = path.currentPosition();
    if (values_.size() > 1) {
        QPainterPath area(path);
        area.lineTo(end.x(), height());
        area.lineTo(path.elementAt(0).x, height());
        area.closeSubpath();
        QLinearGradient wash(0, r.top(), 0, height());
        QColor tint = ink;
        tint.setAlpha(52);
        wash.setColorAt(0, tint);
        tint.setAlpha(0);
        wash.setColorAt(1, tint);
        p.fillPath(area, wash);
        p.setPen(QPen(ink, 1.6, Qt::SolidLine, Qt::FlatCap, Qt::BevelJoin));
        p.drawPath(path);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    p.drawEllipse(end, 2.4, 2.4);
}

// ── crest dial ──────────────────────────────────────────────────────────────

static constexpr double DIAL_LO = 30, DIAL_HI = 105;  // °C from the left end of the crest to the right end
static constexpr int DIAL_TICKS = 61;
static constexpr double dialTick(int i) { return DIAL_LO + double(i) / (DIAL_TICKS - 1) * (DIAL_HI - DIAL_LO); }

CrestDial::CrestDial(Sparkline::Series series, QLabel *value, QWidget *parent)
    : QWidget(parent), series_(series), value_(value), note_(new QLabel(this)) {
    value->setParent(this);
    value->setProperty("role", "dialValue");
    note_->setProperty("role", "muted");
    for (QLabel *l : {value_, note_}) l->setAlignment(Qt::AlignCenter);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

QSize CrestDial::minimumSizeHint() const {
    return {std::max(170, note_->sizeHint().width()), 74 + value_->sizeHint().height() / 2 + note_->sizeHint().height()};
}

void CrestDial::setReading(const QString &text) {
    if (value_->text() != text) value_->setText(text);
}

void CrestDial::setValue(std::optional<double> celsius) {
    // Painting the crest is most of what an idle Home costs: only when the picture changes.
    const auto picture = [this] { return std::tuple(litTicks(), zone(), peak_); };
    const auto before = picture();
    now_ = celsius;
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
    limit_ = celsius;
    updateNote();
}

void CrestDial::updateNote() {
    QStringList note;
    if (limit_) note << QObject::tr("limit %1 °C").arg(*limit_, 0, 'f', 0);
    if (peak_) note << QObject::tr("peak %1 °C").arg(*peak_, 0, 'f', 0);
    const QString text = note.join(QStringLiteral("  ·  "));
    if (note_->text() != text) note_->setText(text);
    update();
}

bool CrestDial::event(QEvent *e) {
    const bool done = QWidget::event(e);
    if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest) arrange();
    return done;
}

void CrestDial::arrange() {
    const int number = value_->sizeHint().height(), note = note_->sizeHint().height();
    // As large as the width allows, in the middle of what height is left over.
    const int crest = std::min(width() / 2, height() - note - number / 2);
    const int bottom = (height() + crest + number / 2 + note) / 2;
    note_->setGeometry(0, bottom - note, width(), note);
    value_->setGeometry(0, bottom - note - number, width(), number);
}

void CrestDial::paintEvent(QPaintEvent *) {
    // The number stands inside the half circle, on its base line.
    const QPointF c(width() / 2.0, value_->geometry().center().y() + value_->height() * 0.30);
    const double outer = std::min(width() / 2.0 - 2, c.y() - 2);
    if (outer < 40) return;
    const double inner = outer * 0.73;
    const double limit = limit_.value_or(DIAL_HI + 1);
    const int lit = litTicks(), state = zone();
    const QColor live(state == 2 ? theme::DANGER : state == 1 ? theme::WARN
                      : series_ == Sparkline::Series::Cpu ? theme::INFO : theme::OK);
    QColor rest(theme::BORDER), over(theme::DANGER);
    over.setAlphaF(0.55f);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const auto draw = [&](double celsius, const QColor &color, double from, double to, double thick) {
        const double at = std::clamp((celsius - DIAL_LO) / (DIAL_HI - DIAL_LO), 0.0, 1.0);
        const double a = M_PI * (1 - at);
        const QPointF dir(std::cos(a), -std::sin(a));
        p.setPen(QPen(color, thick, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(c + dir * from, c + dir * to);
    };
    const double thick = std::max(2.0, outer * 0.022);
    for (int i = 0; i < DIAL_TICKS; ++i) {
        const double at = double(i) / (DIAL_TICKS - 1), t = dialTick(i);
        // Longest at the top, like the hair of the crest.
        const double tip = inner + (outer - inner) * (0.55 + 0.45 * std::sin(M_PI * at));
        draw(t, i < lit ? live : t >= limit ? over : rest, inner, tip, thick);
    }
    if (peak_) draw(*peak_, QColor(theme::FG), inner - 7, inner - 3, thick);
}

// ── processor card ──────────────────────────────────────────────────────────

SensorCard::SensorCard(const QString &title, const char *glyph, Sparkline::Series series, QLabel *value, QWidget *parent)
    : QFrame(parent), dial_(new CrestDial(series, value)), trace_(new Sparkline), body_(new QBoxLayout(QBoxLayout::LeftToRight)),
      rows_(new QGridLayout) {
    setProperty("homeCard", true);
    auto *outer = new QVBoxLayout(this);
    // The top inset puts the title on the line of the group box titles beside it (Power Profile).
    outer->setContentsMargins(theme::GAP_M, 1, theme::GAP_M, theme::GAP_S);
    outer->setSpacing(theme::GAP_S);
    auto *head = new glyphs::Caption(title, QString::fromLatin1(glyph), glyphs::CardGlyph::SIZE);
    head->setProperty("role", "cardTitle");
    outer->addWidget(head);
    rows_->setHorizontalSpacing(theme::GAP_S);
    rows_->setVerticalSpacing(1);
    rows_->setColumnStretch(0, 1);
    auto *side = new QVBoxLayout;
    side->addStretch(1);
    side->addLayout(rows_);
    side->addStretch(1);
    body_->setSpacing(theme::GAP_L);
    body_->addWidget(dial_, 21);
    body_->addLayout(side, 19);
    outer->addLayout(body_, 1);
    trace_->setSeries(series);
    trace_->setScale(10);
    trace_->setHistory(300);  // 10 min
    trace_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    trace_->setMinimumHeight(44);
    trace_->setToolTip(QObject::tr("Temperature over the last 10 minutes"));
    trace_->setAttribute(Qt::WA_TransparentForMouseEvents, false);
    outer->addWidget(trace_);
}

void SensorCard::addRow(QLabel *name, QLabel *value, QLabel *detail) {
    const int row = rows_->rowCount();
    name->setProperty("role", "sensorName");
    name->setWordWrap(false);
    value->setProperty("role", "sensorValue");
    value->setAlignment(Qt::AlignTrailing | Qt::AlignVCenter);
    rows_->addWidget(name, row, 0);
    rows_->addWidget(value, row, 1);
    if (!detail) return;
    detail->setProperty("role", "sensorDetail");
    detail->setWordWrap(true);
    detail->setContentsMargins(0, 0, 0, theme::GAP_S);
    rows_->addWidget(detail, row + 1, 0, 1, 2);
}

void SensorCard::resizeEvent(QResizeEvent *event) {
    QFrame::resizeEvent(event);
    body_->setDirection(width() >= 380 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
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
    TileFrame(QWidget *parent, QLabel *caption, QLabel *value, QLabel *detail)
        : QFrame(parent), caption_(caption), value_(value), detail_(detail), spark_(new Sparkline(this)) {
        caption->setParent(this);
        value->setParent(this);
        if (detail) detail->setParent(this);
        spark_->hide();
    }
    Sparkline *spark() const { return spark_; }

protected:
    bool event(QEvent *e) override {
        const bool done = QFrame::event(e);
        if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show) arrange();
        return done;
    }

private:
    void arrange() {
        const QRect r = contentsRect().adjusted(theme::GAP_S, theme::GAP_XS, -theme::GAP_S, -theme::GAP_XS);
        if (r.width() <= 0) return;
        constexpr int gap = 2;
        const auto height = [&r](const QLabel *l) {
            return l->hasHeightForWidth() ? l->heightForWidth(r.width()) : l->sizeHint().height();
        };
        const bool plot = !spark_->isHidden();
        const int title = height(caption_);
        if (detail_) {
            // Two lines of scale fit beside the number.
            const int reading = std::max(height(value_), 2 * fontMetrics().height());
            // Caption, the big number with its trace beside it, the detail line under both.
            const int below = height(detail_);
            const int needed = title + gap + reading + gap + below + this->height() - r.height();
            if (needed != minimumHeight()) setMinimumHeight(needed);
            const int middle = std::max(reading, r.height() - title - below - 2 * gap);
            const int number = std::min(value_->sizeHint().width(), r.width());
            caption_->setGeometry(r.x(), r.y(), r.width(), title);
            value_->setGeometry(r.x(), r.y() + title + gap, plot ? number : r.width(), middle);
            detail_->setGeometry(r.x(), r.bottom() + 1 - below, r.width(), below);
            if (plot) spark_->setGeometry(r.x() + number + theme::GAP_L, r.y() + title + gap,
                                          std::max(0, r.width() - number - theme::GAP_L), middle);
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
};
}

Sparkline *TileGrid::add(QLabel *caption, QLabel *value, QLabel *detail) {
    auto *frame = new TileFrame(this, caption, value, detail);
    frame->setObjectName(QStringLiteral("telemetryReading"));
    // Ignored: the row, not the text, decides the width, so every tile in a row is equally wide.
    frame->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    value->setProperty("role", "telemetryValue");
    value->setWordWrap(!detail);  // a big number never wraps
    value->setAlignment(Qt::AlignLeading | (detail ? Qt::AlignVCenter : Qt::AlignTop));
    if (detail) {
        value->setProperty("role", "tileValue");
        detail->setProperty("role", "muted");
        detail->setWordWrap(true);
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
