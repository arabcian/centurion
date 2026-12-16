#include "livetiles.h"

#include "theme.h"

#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>
#include <limits>

namespace livetiles {

static constexpr int HISTORY = 60;  // 2 min at the Home poll interval

QList<int> rowSizes(int count, int fit) {
    if (count <= 0) return {};
    fit = std::max(1, fit);
    if (count <= fit) return {count};
    // Equal rows when a divisor fits (8 → 4 + 4, 9 → 3 + 3 + 3) …
    int columns = 1;
    for (int c = fit; c >= 2; --c) if (count % c == 0) { columns = c; break; }
    if (columns >= 2) return QList<int>(count / columns, columns);
    // … otherwise as even as possible, the longer rows first (7 → 4 + 3).
    const int rows = (count + fit - 1) / fit;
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
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setFixedHeight(fontMetrics().height() + 4);
    setAttribute(Qt::WA_TransparentForMouseEvents);
}

QSize Sparkline::sizeHint() const { return {60, height()}; }

void Sparkline::push(std::optional<double> value) {
    // A missing reading breaks nothing: the trace keeps its last shape.
    if (!value || !std::isfinite(*value)) return;
    values_.append(*value);
    while (values_.size() > HISTORY) values_.removeFirst();
    update();
}

void Sparkline::paintEvent(QPaintEvent *) {
    if (values_.size() < 2) return;
    double lo = values_.first(), hi = lo;
    for (double v : std::as_const(values_)) { lo = std::min(lo, v); hi = std::max(hi, v); }
    // A flat reading draws a level line in the middle instead of noise blown up to full height.
    const double span = std::max(hi - lo, std::max(1.0, std::abs(hi) * 0.05));
    const double mid = (hi + lo) / 2;
    const QRectF r = QRectF(rect()).adjusted(1, 2, -1, -2);
    QPainterPath path;
    for (int i = 0; i < values_.size(); ++i) {
        const double x = r.left() + r.width() * i / (HISTORY - 1) + r.width() * (HISTORY - values_.size()) / (HISTORY - 1);
        const double y = r.center().y() - (values_.at(i) - mid) / span * r.height();
        if (i == 0) path.moveTo(x, y); else path.lineTo(x, y);
    }
    const double last = values_.last();
    const char *tone = last >= danger_ ? theme::DANGER : last >= warn_ ? theme::WARN : theme::ACCENT;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(QString::fromLatin1(tone)), 1.5));
    p.drawPath(path);
}

TileGrid::TileGrid(QWidget *parent) : QWidget(parent), rows_(new QVBoxLayout(this)) {
    setObjectName(QStringLiteral("liveTiles"));  // the style sheet sizes these readings
    rows_->setContentsMargins(0, 0, 0, 0);
    rows_->setSpacing(theme::GAP_S);
    rows_->addStretch(1);
}

Sparkline *TileGrid::add(QLabel *caption, QLabel *value) {
    auto *frame = new QFrame(this);
    frame->setObjectName(QStringLiteral("telemetryReading"));
    // Ignored: the row, not the text, decides the width, so every tile in a row is equally wide.
    frame->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *v = new QVBoxLayout(frame);
    v->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
    v->setSpacing(2);
    value->setProperty("role", "telemetryValue");
    value->setWordWrap(true);
    value->setAccessibleDescription(caption->text());
    // The trace shares the caption's line, so a reading that wraps grows the tile
    // downwards and never runs into the trace.
    auto *spark = new Sparkline(frame);
    auto *head = new QHBoxLayout;
    head->setSpacing(theme::GAP_S);
    head->addWidget(caption);
    head->addWidget(spark, 1);
    v->addLayout(head);
    v->addWidget(value);
    v->addStretch(1);
    frame->hide();  // placed by reflow()
    tiles_.append({frame, value});
    value->installEventFilter(this);
    scheduleReflow();
    return spark;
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
    const int minWidth = fontMetrics().horizontalAdvance(QLatin1Char('M')) * 17;
    const int gap = rows_->spacing();
    // At most five a row: wider tiles keep two-value readings on one line.
    const int fit = std::clamp((width() + gap) / (minWidth + gap), 1, 5);
    const QList<int> sizes = rowSizes(int(visible.size()), fit);
    if (visible == placed_ && sizes == placedSizes_) return;
    placed_ = visible;
    placedSizes_ = sizes;
    while (rows_->count() > 1) {  // the trailing stretch stays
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
        rows_->insertLayout(r, row);
    }
}

}  // namespace livetiles
