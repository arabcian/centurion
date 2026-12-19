#include "livetiles.h"

#include "theme.h"

#include <QEvent>
#include <QFrame>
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
#include <utility>

namespace livetiles {

static constexpr int HISTORY = 60;  // 2 min at the Home poll interval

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
    const QRegularExpression re(QStringLiteral("(-?\\d+(?:[.,]\\d+)?)\\s*") + QRegularExpression::escape(unit));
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
    while (values_.size() > HISTORY) values_.removeFirst();
    update();
}

void Sparkline::paintEvent(QPaintEvent *) {
    if (values_.isEmpty()) return;
    double lo = values_.first(), hi = lo;
    for (double v : std::as_const(values_)) { lo = std::min(lo, v); hi = std::max(hi, v); }
    // A flat reading draws a level line in the middle instead of noise blown up to full height.
    const double span = std::max(hi - lo, std::max(1.0, std::abs(hi) * 0.05));
    const double mid = (hi + lo) / 2;
    const QRectF r = QRectF(rect()).adjusted(3, 3, -3, -3);
    if (r.isEmpty()) return;
    QPainterPath path;
    for (int i = 0; i < values_.size(); ++i) {
        const double x = r.right() - r.width() * (values_.size() - 1 - i) / (HISTORY - 1);
        const double y = r.center().y() - (values_.at(i) - mid) / span * r.height();
        if (i == 0) path.moveTo(x, y); else path.lineTo(x, y);
    }
    const double last = values_.last();
    // Match the two temperature series in the main plot. Thermal limits
    // always take priority and palette changes are picked up at paint time.
    const char *normal = series_ == Series::Cpu ? theme::INFO : series_ == Series::Gpu ? theme::OK : theme::ACCENT;
    const QColor ink(last >= danger_ ? theme::DANGER : last >= warn_ ? theme::WARN : normal);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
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
        p.setPen(QPen(ink, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    p.drawEllipse(end, 2.4, 2.4);
}

TileGrid::TileGrid(QWidget *parent) : QWidget(parent), rows_(new QVBoxLayout(this)) {
    setObjectName(QStringLiteral("liveTiles"));  // the style sheet sizes these readings
    rows_->setContentsMargins(0, 0, 0, 0);
    rows_->setSpacing(theme::spacing().small);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

Sparkline *TileGrid::add(QLabel *caption, QLabel *value) {
    auto *frame = new QFrame(this);
    frame->setObjectName(QStringLiteral("telemetryReading"));
    // Ignored: the row, not the text, decides the width, so every tile in a row is equally wide.
    frame->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    auto *v = new QVBoxLayout(frame);
    v->setContentsMargins(theme::spacing().small, theme::spacing().xs, theme::spacing().small, theme::spacing().xs);
    v->setSpacing(2);
    value->setProperty("role", "telemetryValue");
    value->setWordWrap(true);
    auto valuePolicy = value->sizePolicy();
    valuePolicy.setVerticalPolicy(QSizePolicy::Expanding);
    value->setSizePolicy(valuePolicy);
    // Without a trace the reading gets the spare height: keep it under the caption.
    value->setAlignment(Qt::AlignLeading | Qt::AlignTop);
    value->setAccessibleDescription(caption->text());
    // Let both labels wrap at the full tile width. Only the plot gets the
    // spare height. Text-only sensors never reserve a strip for an empty plot.
    auto *spark = new Sparkline(frame);
    spark->hide();
    auto titlePolicy = caption->sizePolicy();
    titlePolicy.setVerticalPolicy(QSizePolicy::Maximum);
    caption->setSizePolicy(titlePolicy);
    v->addWidget(caption);
    v->addWidget(value);
    v->addWidget(spark, 1);
    frame->installEventFilter(this);
    frame->hide();  // placed by reflow()
    tiles_.append({frame, value});
    value->installEventFilter(this);
    scheduleReflow();
    return spark;
}

bool TileGrid::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::ShowToParent || event->type() == QEvent::HideToParent) {
        if (qobject_cast<QLabel *>(watched)) scheduleReflow();
    }
    // The enclosing tab stack can lose height-for-width information. Pass
    // wrapped text + minimum plot height up to the dashboard scroll area.
    if (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest) {
        auto *frame = qobject_cast<QFrame *>(watched);
        if (frame && frame->layout() && !frame->isHidden() && frame->width() > 0) {
            const int needed = frame->layout()->totalHeightForWidth(frame->width());
            if (needed > 0 && needed != frame->minimumHeight()) frame->setMinimumHeight(needed);
        }
    }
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
                       + 2 * theme::spacing().small;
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
