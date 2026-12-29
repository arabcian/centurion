#include "dials.h"
#include "dither.h"
#include "vfcurvewidget.h"
#include "theme.h"
#include "charts.h"
#include "vfshape.h"
#include <QContextMenuEvent>
#include <QMenu>
#include <QHelpEvent>
#include <QToolTip>
#include <QKeyEvent>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QtMath>
#include <QPolygonF>
#include <QPainterPath>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <utility>

static QColor C(const char *s) { return QColor(QString::fromLatin1(s)); }

VfCurveWidget::VfCurveWidget(QWidget *parent) : QWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(tr("V/F curve editor"));
    setAccessibleDescription(tr("Voltage/frequency points. Left/Right extend the selection, Up/Down change the "
                                "selected points by 1 MHz (Ctrl: 5, Shift: 15), Ctrl+A selects all, Esc clears."));
    setMinimumHeight(200);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(true);  // hover highlight
}

static constexpr double DRAG_START = 4;  // px

static double niceStep(double range, int targetTicks) {
    const double raw = range / std::max(1, targetTicks);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0}) if (m * mag >= raw) return m * mag;
    return 10 * mag;
}

void VfCurveWidget::setReferenceCurves(const QVector<QPointF> &base, const QVector<QPointF> &readback) {
    background_ = QPixmap();
    baseRef_ = base;
    readRef_ = readback;
    if (!pts_.isEmpty()) applyView();
    update();
}

void VfCurveWidget::setReferenceVisibility(bool base, bool readback) {
    background_ = QPixmap();
    showBase_ = base;
    showRead_ = readback;
    if (!pts_.isEmpty()) applyView();
    update();
}

void VfCurveWidget::fitAxes() {
    if (pts_.isEmpty()) return;
    double x0 = pts_[0].x(), x1 = x0, y1 = pts_[0].y();
    for (const QPointF &p : pts_) { x0 = std::min(x0, p.x()); x1 = std::max(x1, p.x()); y1 = std::max(y1, p.y()); }
    fullX0_ = x0 - 50; fullX1_ = x1 + 50; fullY1_ = y1 + 200;
    zoom_ = 1.0;
    pan_ = 0.5;
    applyView();
}

void VfCurveWidget::applyView() {
    const auto previous = QRectF(xMin_, yMin_, xMax_, yMax_);
    const double full = fullX1_ - fullX0_;
    const double span = full / zoom_;
    xMin_ = fullX0_ + pan_ * (full - span);
    xMax_ = xMin_ + span;
    if (zoom_ <= 1.0001) {
        yMin_ = 0;
        yMax_ = fullY1_;
        for (const auto &pt : pts_) yMax_ = std::max(yMax_, pt.y() + 100);
        if (showBase_) for (const auto &pt : baseRef_) yMax_ = std::max(yMax_, pt.y() + 100);
        if (showRead_) for (const auto &pt : readRef_) yMax_ = std::max(yMax_, pt.y() + 100);
    } else {
        // Frequency follows the visible points, otherwise a zoomed-in
        // stretch of the curve would be a flat line at the top.
        double lo = 1e9, hi = -1e9;
        for (const QPointF &p : pts_) {
            if (p.x() < xMin_ - 1 || p.x() > xMax_ + 1) continue;
            lo = std::min(lo, p.y());
            hi = std::max(hi, p.y());
        }
        const auto include = [&](const QVector<QPointF> &ref) {
            for (const auto &pt : ref) if (pt.x() >= xMin_ - 1 && pt.x() <= xMax_ + 1) {
                lo = std::min(lo, pt.y()); hi = std::max(hi, pt.y());
            }
        };
        if (showBase_) include(baseRef_);
        if (showRead_) include(readRef_);
        if (lo > hi) { yMin_ = 0; yMax_ = fullY1_; }
        else {
            const double pad = std::max(60.0, (hi - lo) * 0.15);
            yMin_ = std::max(0.0, lo - pad);
            yMax_ = hi + pad;
        }
    }
    if (previous != QRectF(xMin_, yMin_, xMax_, yMax_)) background_ = QPixmap();
    update();
    Q_EMIT viewChanged();
}

void VfCurveWidget::setZoom(double z) {
    z = std::clamp(z, 1.0, MAX_ZOOM);
    if (std::abs(z - zoom_) < 1e-6) return;
    zoomAt(z / zoom_, (xMin_ + xMax_) / 2);
}

void VfCurveWidget::setPan(double p) {
    p = std::clamp(p, 0.0, 1.0);
    if (std::abs(p - pan_) < 1e-6) return;
    pan_ = p;
    applyView();
}

void VfCurveWidget::zoomAt(double factor, double anchorMv) {
    const double z = std::clamp(zoom_ * factor, 1.0, MAX_ZOOM);
    const double full = fullX1_ - fullX0_;
    const double frac = (anchorMv - xMin_) / std::max(1e-9, xMax_ - xMin_);  // anchor's screen position
    const double span = full / z;
    const double newMin = anchorMv - frac * span;
    zoom_ = z;
    pan_ = full - span > 1e-9 ? std::clamp((newMin - fullX0_) / (full - span), 0.0, 1.0) : 0.5;
    applyView();
}

void VfCurveWidget::cancelDrag() {
    if (!dragging()) return;
    if (dragIndex_ >= 0 && dragIndex_ < pts_.size()) pts_[dragIndex_].setY(dragStart_);
    dragIndex_ = -1;
    groupDrag_ = band_ = false;
    unsetCursor();
    if (!pts_.isEmpty()) applyView();
}

void VfCurveWidget::select(const QSet<int> &points, int current) {
    sel_.clear();
    for (int i : points) if (i >= 0 && i < pts_.size()) sel_.insert(i);
    cur_ = anchor_ = std::clamp(current, 0, std::max(0, int(pts_.size()) - 1));
    update();
    Q_EMIT selectionChanged();
}

void VfCurveWidget::wheelEvent(QWheelEvent *e) {
    if (dragging()) { e->accept(); return; }  // a drag is measured on the axes it began on
    if (pts_.isEmpty()) return QWidget::wheelEvent(e);
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0) return QWidget::wheelEvent(e);
    if (e->modifiers() & Qt::ShiftModifier) {
        setPan(pan_ - steps * 0.1 / zoom_ * 2);
    } else {
        zoomAt(std::pow(1.25, steps), toValue(e->position()).x());
    }
    e->accept();
}

void VfCurveWidget::setPoints(const QVector<QPointF> &pts) {
    const bool reshaped = pts.size() != pts_.size();
    if (reshaped) { background_ = QPixmap(); hover_ = -1; }
    invalidPoints_.clear();
    if (reshaped) live_.clear();
    // The point under the mouse may not exist any more, and a single point's preview is overwritten here.
    if (dragIndex_ >= 0 || (reshaped && groupDrag_)) {
        dragIndex_ = -1;
        groupDrag_ = false;
        unsetCursor();
    }
    pts_ = pts;
    if (reshaped) { sel_.clear(); cur_ = 0; anchor_ = 0; band_ = false; fitAxes(); }
    else if (!groupDrag_) applyView();  // keep edited points in frame
    update();
    Q_EMIT selectionChanged();
}

bool VfCurveWidget::liveInView(const QVector<QPointF> &points) const {
    return std::any_of(points.cbegin(), points.cend(), [this](const QPointF &v) {
        return v.x() >= xMin_ && v.x() <= xMax_ && v.y() >= yMin_ && v.y() <= yMax_;
    });
}

void VfCurveWidget::revealLive() {
    revealLive_ = live_.isEmpty();
    if (!revealLive_ && zoom_ > 1.0001 && !dragging() && !liveInView(live_)) fitAxes();
}

void VfCurveWidget::setLivePoints(const QVector<QPointF> &points) {
    if (live_ == points) return;
    if (!dragging() && zoom_ <= 1.0001 && points.size() == 1 && points.first().y() > yMax_) {
        // A measured clock can exceed the draft and the visible references.
        yMax_ = points.first().y() + 100;
        background_ = QPixmap();
        update();
    }
    if (revealLive_ && !points.isEmpty() && !dragging()) {
        revealLive_ = false;
        if (zoom_ > 1.0001 && !liveInView(points)) fitAxes();
    }
    // The bubble of a selected point comes and goes with the single live mark, and it can be anywhere.
    if (theme::experimentalEnabled() && sel_.size() == 1 && (live_.size() == 1) != (points.size() == 1)) update();
    const QRectF area = plotRect();
    const auto invalidate = [&](const QVector<QPointF> &values) {
        for (const auto &v : values) {
            const auto px = toPixel(v, area);
            if (values.size() == 1) {
                update(0, int(px.y()) - 24, width(), 50);  // with the axis numbers the tag covers
                update(int(px.x()) - 90, 0, 182, height());
            }
            update(QRectF(px.x() - 20, px.y() - 20, 40, 40).toAlignedRect());
        }
    };
    invalidate(live_);
    live_ = points;
    invalidate(live_);
}

void VfCurveWidget::setInvalidPoints(const QSet<int> &indices) {
    invalidPoints_.clear();
    for (int i : indices) if (i >= 0 && i < pts_.size()) invalidPoints_.insert(i);
    update();
}

void VfCurveWidget::setCapComp(int capMhz, int compMhz) {
    if (capMhz == capMhz_ && compMhz == compMhz_) return;
    capMhz_ = capMhz;
    compMhz_ = compMhz;
    update();
}

bool VfCurveWidget::compSpan(double *ref, int *from, int *to) const {
    if (compMhz_ <= 0 || pts_.isEmpty()) return false;
    const int n = pts_.size();
    int s = -1;
    if (!sel_.isEmpty()) {
        s = sel_.contains(cur_) ? cur_ : *std::min_element(sel_.begin(), sel_.end());
        if (s >= n) return false;
        *ref = pts_[s].y();
    } else if (capMhz_ >= 210) {
        *ref = capMhz_;
        // The cap lands on the lowest-voltage point that reaches it (or the top of the curve).
        int top = 0;
        for (int i = 0; i < n; ++i) {
            if (pts_[i].y() > pts_[top].y()) top = i;
            if (s < 0 && pts_[i].y() >= capMhz_) s = i;
        }
        if (s < 0) s = top;
    } else {
        return false;
    }
    // With the clock locked at ref+comp the GPU runs the lowest-voltage point that reaches
    // it; if none does, it tops out at the highest point of the curve.
    const double want = *ref + compMhz_;
    int e = -1, top = s;
    for (int i = s; i < n; ++i) {
        if (pts_[i].y() > pts_[top].y()) top = i;
        if (pts_[i].y() >= want) { e = i; break; }
    }
    *from = s;
    *to = e < 0 ? top : e;
    return true;
}

void VfCurveWidget::selectAll() {
    sel_.clear();
    for (int i = 0; i < pts_.size(); ++i) sel_.insert(i);
    cur_ = 0;
    update();
    Q_EMIT selectionChanged();
}

void VfCurveWidget::clearSelection() {
    sel_.clear();
    cur_ = 0;
    update();
    Q_EMIT selectionChanged();
}

static constexpr double TITLE = 17;  ///< the strip at the left that the upright title of the axis takes

QRectF VfCurveWidget::plotRect() const {
    const QFontMetrics fm(font());
    const int left = std::max(52, fm.horizontalAdvance(QStringLiteral("00000")) + fm.height() + 12);
    const int bottom = std::max(44, fm.height() * 2 + 10);
    return QRectF(left, 10, std::max(1, width() - left - 12), std::max(1, height() - bottom - 10));
}

QPointF VfCurveWidget::toPixel(QPointF v, const QRectF &r) const {
    return {r.left() + (v.x() - xMin_) / (xMax_ - xMin_) * r.width(),
            r.bottom() - (v.y() - yMin_) / (yMax_ - yMin_) * r.height()};
}

QPointF VfCurveWidget::toValue(QPointF px) const {
    const QRectF r = plotRect();
    return {xMin_ + (px.x() - r.left()) / r.width() * (xMax_ - xMin_),
            yMin_ + (r.bottom() - px.y()) / r.height() * (yMax_ - yMin_)};
}

int VfCurveWidget::hitTest(QPointF px) const {
    const auto area=plotRect();
    if(!area.contains(px))return -1;
    int best = -1;
    double bestD = 16 * 16;  // px radius
    for (int i = 0; i < pts_.size(); ++i) {
        const QPointF point=toPixel(pts_[i], area);
        if(!area.contains(point))continue;
        const QPointF d = point - px;
        const double dd = d.x() * d.x() + d.y() * d.y();
        if (dd < bestD) { bestD = dd; best = i; }
    }
    return best;
}

/// Where the numbers of the axes stand, and the boxes with the measured point's values. A number that a box would cover is
/// left out, and the box at the left starts beside the upright title of the axis.
VfCurveWidget::Scale VfCurveWidget::scale() const {
    Scale out;
    const QRectF r = plotRect();
    QFont small = font();
    small.setPointSizeF(7.5);
    const QFontMetricsF fm(small);
    if (live_.size() == 1 && r.contains(toPixel(live_.first(), r))) {
        const QPointF v = live_.first(), at = toPixel(v, r);
        const QString clock = QString::number(v.y(), 'f', 0), volts = QString::number(v.x(), 'f', 1);
        const double high = fm.height() + 4, left = std::min(r.left() - TITLE, fm.horizontalAdvance(clock) + 8), wide = std::min(76., fm.horizontalAdvance(volts) + 8);
        out.tags = {{QRectF(r.left() - left, at.y() - high / 2, left, high), clock},
                    {QRectF(std::clamp(at.x() - wide / 2, 0., std::max(0., width() - wide)), r.bottom() + 1, wide, 15), volts}};
    }
    const auto add = [&](const QRectF &box, const QString &number) {
        if (std::none_of(out.tags.cbegin(), out.tags.cend(), [&](const auto &tag) { return tag.first.intersects(box); })) out.numbers.append({box, number});
    };
    const double xs = niceStep(xMax_ - xMin_, 10), ys = niceStep(yMax_ - yMin_, 8);
    for (double x = std::ceil(xMin_ / xs) * xs; x <= xMax_; x += xs) {
        const QString number = QString::number(x, 'f', 0);
        const double wide = fm.horizontalAdvance(number) + 4;
        add(QRectF(toPixel({x, 0}, r).x() - wide / 2, r.bottom() + 2, wide, 14), number);
    }
    for (double y = std::ceil(yMin_ / ys) * ys; y <= yMax_; y += ys) {
        const QString number = QString::number(y, 'f', 0);
        const double wide = fm.horizontalAdvance(number) + 2;
        add(QRectF(r.left() - 4 - wide, toPixel({0, y}, r).y() - 7, wide, 14), number);
    }
    return out;
}

void VfCurveWidget::paintBackground(QPainter &p) {
    p.setRenderHint(QPainter::Antialiasing);
    const bool glass = theme::experimentalEnabled();  // the card behind shows through; no frame, a faint grid
    const QRectF r = plotRect();
    const auto pixel = [&](QPointF v) { return toPixel(v, r); };
    if (!glass) {
        p.fillRect(rect(), C(theme::BG1));
        p.fillRect(r, C(theme::BG0));
    }
    const QColor grid = glass ? dials::alpha(C(theme::FG), dials::light() ? 0.14 : 0.09) : C(theme::BORDER_SOFT);
    const QColor words = C(glass ? theme::FG_DIM : theme::MUTED);

    QFont f = font();
    f.setPointSizeF(7.5);
    p.setFont(f);

    // The numbers at the lines change with the measured point and are not part of this picture: scale().
    const double xs = niceStep(xMax_ - xMin_, 10), ys = niceStep(yMax_ - yMin_, 8);
    p.setPen(QPen(grid, 1));
    for (double x = std::ceil(xMin_ / xs) * xs; x <= xMax_; x += xs) {
        const double px = pixel({x, 0}).x();
        p.drawLine(QPointF(px, r.top()), QPointF(px, r.bottom()));
    }
    for (double y = std::ceil(yMin_ / ys) * ys; y <= yMax_; y += ys) {
        const double py = pixel({0, y}).y();
        p.drawLine(QPointF(r.left(), py), QPointF(r.right(), py));
    }
    p.setPen(glass ? words : C(theme::WARN));
    p.drawText(QRectF(r.left(), r.bottom() + 16, r.width(), 14), Qt::AlignHCenter, tr("Voltage (mV)"));
    p.save();
    p.translate(10, r.center().y());  // within TITLE
    p.rotate(-90);
    p.drawText(QRectF(-60, -8, 120, 14), Qt::AlignCenter, tr("Frequency (MHz)"));
    p.restore();
    p.setPen(QPen(C(theme::BORDER), 1));
    p.setBrush(Qt::NoBrush);
    if (!glass) p.drawRect(r);
    if (zoom_ > 1.0001) {
        // Overview strip: where the visible window sits on the whole curve.
        const double full = fullX1_ - fullX0_;
        const QRectF strip(r.left() + 1, r.top() + 1, r.width() - 2, 3);
        p.fillRect(strip, C(theme::BG2));
        p.fillRect(QRectF(strip.left() + (xMin_ - fullX0_) / full * strip.width(), strip.top(),
                          strip.width() / zoom_, strip.height()), C(theme::ACCENT_SOFT));
        p.setPen(C(theme::MUTED));
        p.drawText(r.adjusted(0, 6, -6, 0), Qt::AlignRight | Qt::AlignTop, QStringLiteral("%1×").arg(zoom_, 0, 'f', 1));
    }

    if (pts_.isEmpty()) {
        p.setPen(C(theme::MUTED));
        p.drawText(r, Qt::AlignCenter, tr("No curve loaded — press “Read Curve”."));
        return;
    }
    p.setClipRect(r.adjusted(-6, -6, 6, 6));
    const auto reference = [&](const QVector<QPointF> &points, const char *color, Qt::PenStyle style) {
        if (points.isEmpty()) return;
        QPainterPath ref(pixel(points.first()));
        for (int i = 1; i < points.size(); ++i) ref.lineTo(pixel(points[i]));
        p.setPen(QPen(C(color), 1.6, style));
        p.setBrush(Qt::NoBrush);
        p.drawPath(ref);
    };
    if (showBase_) reference(baseRef_, glass ? theme::FG_DIM : theme::MUTED, Qt::DashLine);
    if (showRead_) reference(readRef_, theme::PURPLE, Qt::DotLine);
}

// Experimental: the one selected or pointed-at point, named beside itself.
void VfCurveWidget::paintBubble(QPainter &p, const QRectF &r) {
    const int i = dragIndex_ >= 0 ? dragIndex_ : hover_ >= 0 ? hover_ : sel_.size() == 1 ? *sel_.cbegin() : -1;
    // One live point has its own crosshair and tags: only a point the user holds or points at is named then.
    if (i < 0 || i >= pts_.size() || (live_.size() == 1 && dragIndex_ < 0 && hover_ < 0)) return;
    const QPointF at = toPixel(pts_[i], r);
    if (!r.contains(at)) return;
    const QColor ink = C(theme::ACCENT);
    p.setPen(QPen(dials::alpha(ink, 0.8), 1.2, Qt::DashLine));
    p.drawLine(at + QPointF(0, 8), QPointF(at.x(), r.bottom()));
    const QString first = QStringLiteral("#%1 · ").arg(i) + tr("%1 mV · %2 MHz").arg(pts_[i].x()).arg(pts_[i].y());
    const QStringList notes = pointNotes(i);
    QFont big = font(), small = font();
    if (!theme::displayFamily().isEmpty()) big.setFamily(theme::displayFamily());
    big.setPointSizeF(font().pointSizeF() * 1.2);
    big.setWeight(QFont::DemiBold);
    small.setPointSizeF(font().pointSizeF() * 0.9);
    const QFontMetrics bm(big), sm(small);
    int widest = bm.horizontalAdvance(first);
    for (const QString &note : notes) widest = std::max(widest, sm.horizontalAdvance(note));
    const double w = widest + 28, h = bm.height() + notes.size() * (sm.height() + 2) + 16;
    QRectF box(std::clamp(at.x() - w / 2, r.left(), std::max(r.left(), r.right() - w)), at.y() + 20, w, h);
    if (box.bottom() > r.bottom() - 4) box.moveBottom(at.y() - 20);
    if (box.top() < r.top()) box.moveTop(r.top());
    p.setPen(QPen(dials::alpha(ink, 0.75), 1.2));
    QColor face = C(theme::BG1);
    face.setAlphaF(0.94f);
    p.setBrush(face);
    p.drawRoundedRect(box, 12, 12);
    p.setPen(C(theme::FG));
    p.setFont(big);
    p.drawText(QRectF(box.left(), box.top() + 8, w, bm.height()), Qt::AlignCenter, first);
    p.setPen(C(theme::FG_DIM));
    p.setFont(small);
    double y = box.top() + 10 + bm.height();
    for (const QString &note : notes) {
        p.drawText(QRectF(box.left(), y, w, sm.height()), Qt::AlignCenter, note);
        y += sm.height() + 2;
    }
}

// What there is to say about a point besides its own voltage and clock, a line each.
QStringList VfCurveWidget::pointNotes(int i) const {
    const QPointF point = pts_.at(i);
    QStringList notes;
    if (i < baseRef_.size() && baseRef_[i].x() == point.x())
        notes << tr("Base %1 MHz · offset %2 MHz").arg(baseRef_[i].y()).arg(point.y() - baseRef_[i].y());
    if (i < readRef_.size() && readRef_[i].x() == point.x())
        notes << tr("Last read %1 MHz · difference %2 MHz").arg(readRef_[i].y()).arg(point.y() - readRef_[i].y());
    if (analysis_ && !anomaly(i).isEmpty()) notes << anomaly(i);
    return notes;
}

QString VfCurveWidget::anomaly(int i) const {
    switch (vfshape::anomaly(pts_, baseRef_, i)) {
    case vfshape::Anomaly::Reversal: return tr("Frequency reversal");
    case vfshape::Anomaly::AbruptRise: return tr("Abrupt rise");
    case vfshape::Anomaly::SharpTransition: return tr("Sharp offset transition");
    case vfshape::Anomaly::None: break;
    }
    return {};
}

bool VfCurveWidget::event(QEvent *event) {
    if (event->type() != QEvent::ToolTip || toolTip().isEmpty()) return QWidget::event(event);
    auto *help = static_cast<QHelpEvent *>(event);
    const int i = hitTest(help->pos());
    if (i < 0) return QWidget::event(event);
    if (theme::experimentalEnabled()) {  // paintBubble() names the point: no second box over it
        QToolTip::hideText();
        return true;
    }
    const auto point = pts_.at(i);
    QString tip = tr("#%1 · %2 mV · draft %3 MHz").arg(i).arg(point.x()).arg(point.y());
    for (const QString &note : pointNotes(i)) tip += QLatin1Char('\n') + note;
    QToolTip::showText(help->globalPos(), tip, this);
    return true;
}

void VfCurveWidget::paintEvent(QPaintEvent *) {
    const auto dpr = devicePixelRatioF();
    const QSize pixels(qCeil(width()*dpr), qCeil(height()*dpr));
    if (background_.size() != pixels || background_.devicePixelRatio() != dpr ||
        revision_ != theme::revision() || cachedFont_ != font()) {
        background_ = QPixmap(pixels);
        background_.setDevicePixelRatio(dpr);
        cachedFont_ = font();
        revision_ = theme::revision();
        if (theme::experimentalEnabled()) background_.fill(Qt::transparent);
        QPainter layer(&background_);
        paintBackground(layer);
    }
    QPainter p(this);
    p.drawPixmap(0,0,background_);
    const Scale marks = scale();
    {
        QFont numbers = font();
        numbers.setPointSizeF(7.5);
        p.setFont(numbers);
        p.setPen(C(theme::experimentalEnabled() ? theme::FG_DIM : theme::MUTED));
        for (const auto &[box, number] : marks.numbers) p.drawText(box, Qt::AlignCenter, number);
    }
    if (pts_.isEmpty()) return;
    p.setRenderHint(QPainter::Antialiasing);
    const auto r = plotRect();
    const auto pixel = [&](QPointF v) { return toPixel(v, r); };
    p.setClipRect(r.adjusted(-6,-6,6,6));
    QFont small = font();
    small.setPointSizeF(7.5);
    p.setFont(small);
    double cRef = 0;
    int cFrom = -1, cTo = -1;
    const bool comp = compSpan(&cRef, &cFrom, &cTo);
    if (comp) {
        // Band between the reference and reference + compensation.
        const double y0 = pixel({0, cRef}).y(), y1 = pixel({0, cRef + compMhz_}).y();
        QColor band = C(theme::WARN);
        band.setAlpha(26);
        p.fillRect(QRectF(QPointF(r.left(), y1), QPointF(r.right(), y0)), band);
        p.setPen(QPen(C(theme::MUTED), 1, Qt::DashLine));
        p.drawLine(QPointF(r.left(), y0), QPointF(r.right(), y0));
        p.setPen(QPen(C(theme::WARN), 1.3, Qt::DashLine));
        p.drawLine(QPointF(r.left(), y1), QPointF(r.right(), y1));
        p.drawText(QRectF(r.right() - 64, y1 - 14, 60, 12), Qt::AlignRight | Qt::AlignBottom,
                   QStringLiteral("+%1").arg(compMhz_));
    }
    QPainterPath path(pixel(pts_[0]));
    for (int i = 1; i < pts_.size(); ++i) path.lineTo(pixel(pts_[i]));
    const bool glass = theme::experimentalEnabled();
    const QColor line = C(glass ? theme::OK : theme::ACCENT);
    p.setBrush(Qt::NoBrush);
    if (glass) {
        QPainterPath under(path);
        under.lineTo(pixel(pts_.last()).x(), r.bottom());
        under.lineTo(pixel(pts_.first()).x(), r.bottom());
        under.closeSubpath();
        dither::fill(p, under, r.top(), r.bottom(), dials::alpha(line, dials::light() ? 0.34 : 0.46), dials::alpha(line, 0.02), theme::ground());
        dials::glow(p, path, line, 2.4);
    } else {
        p.setPen(QPen(line, 2.2));
        p.drawPath(path);
    }
    if (comp && cTo > cFrom) {
        // Curve stretch the compensation adds on top of the reference point.
        QPainterPath seg(pixel(pts_[cFrom]));
        for (int i = cFrom + 1; i <= cTo; ++i) seg.lineTo(pixel(pts_[i]));
        QPen sp(C(theme::WARN), 4.5);
        sp.setCapStyle(Qt::RoundCap);
        p.setPen(sp);
        p.drawPath(seg);
    }

    p.setPen(QPen(C(theme::BG0), 1.2));
    p.setBrush(C(theme::INFO));
    if (glass) {  // light dots on the lit line, as large as their spacing allows
        const double dot = std::clamp(r.width() / (xMax_ - xMin_) * 6.25 * 0.24, 2.0, 4.0);
        p.setPen(QPen(dials::blend(line, C(theme::BG0), 0.55), 1));
        p.setBrush(dials::light() ? dials::blend(line, Qt::black, 0.35) : dials::blend(line, Qt::white, 0.80));
        for (const QPointF &v : pts_) p.drawEllipse(pixel(v), dot, dot);
    } else {
        for (const QPointF &v : pts_) p.drawEllipse(pixel(v), 4.2, 4.2);
    }
    if (comp) {
        p.setPen(QPen(C(theme::BG0), 1.2));
        p.setBrush(C(theme::WARN));
        for (int i = cFrom + 1; i <= cTo; ++i) p.drawEllipse(pixel(pts_[i]), 4.6, 4.6);
        // Point the GPU actually reaches with the compensated cap.
        p.setPen(QPen(C(theme::DANGER), 2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(pixel(pts_[cTo]), 9.5, 9.5);
    }
    p.setPen(QPen(C(theme::DANGER), 2));
    p.setBrush(C(theme::WARN));
    for (int i : sel_) if (i < pts_.size()) p.drawEllipse(pixel(pts_[i]), 6.5, 6.5);
    if (hover_ >= 0 && hover_ < pts_.size() && dragIndex_ < 0) {
        p.setPen(QPen(C(theme::FG), 2));
        p.setBrush(sel_.contains(hover_) ? C(theme::WARN) : C(theme::ACCENT));
        p.drawEllipse(pixel(pts_[hover_]), 7.5, 7.5);
    }
    // Cross markers remain distinct from editable selection, even without colour.
    p.setPen(QPen(C(theme::DANGER), 2.5));
    for (int i : invalidPoints_) {
        const auto px = pixel(pts_[i]);
        p.drawLine(px + QPointF(-8, -8), px + QPointF(8, 8));
        p.drawLine(px + QPointF(-8, 8), px + QPointF(8, -8));
    }
    if (band_) {
        QColor fill = C(theme::ACCENT);
        fill.setAlpha(40);
        p.setPen(QPen(C(theme::ACCENT), 1, Qt::DashLine));
        p.setBrush(fill);
        p.drawRect(QRectF(bandStart_, bandEnd_).normalized());
    }
    if (hasFocus() && cur_ < pts_.size()) {
        p.setPen(QPen(C(theme::FG), 1, Qt::DotLine));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(pixel(pts_[cur_]), 10, 10);
    }
    if (analysis_) {
        p.setPen(QPen(C(theme::BG0), 1));
        p.setBrush(C(theme::WARN));
        for (int i = 1; i < pts_.size(); ++i) if (!anomaly(i).isEmpty()) {
            const auto pos = pixel(pts_[i]);
            p.drawPolygon(QPolygonF{pos+QPointF(-5,-16),pos+QPointF(5,-16),pos+QPointF(0,-8)});
        }
    }
    if (!marks.tags.isEmpty()) {
        const auto pos = pixel(live_.first());
        p.save();
        p.setClipping(false);
        p.setPen(QPen(C(theme::OK), 1.2, Qt::DashLine));
        p.drawLine(pos, QPointF(r.left(), pos.y()));
        p.drawLine(pos, QPointF(pos.x(), r.bottom()));
        const auto tag = [&](QRectF box, const QString &text) {
            p.fillRect(box, C(theme::BG0));
            p.setPen(C(theme::OK));
            p.drawText(box, Qt::AlignCenter, text);
        };
        for (const auto &[box, number] : marks.tags) tag(box, number);
        p.restore();
    }
    // Keep the point centre free for selection and validation markers.
    p.setBrush(Qt::NoBrush);
    for (const auto &value : std::as_const(live_)) {
        const auto px = pixel(value);
        if (!r.contains(px)) continue;
        const double radius = live_.size() == 1 ? 13 : 7;
        QColor glow = C(theme::OK);
        glow.setAlpha(75);
        p.setPen(QPen(glow, 10));
        p.drawEllipse(px, radius, radius);
        p.setPen(QPen(C(theme::BG0), 5));
        p.drawEllipse(px, radius, radius);
        p.setPen(QPen(C(theme::OK), 3));
        p.drawEllipse(px, radius, radius);
    }
    if (glass) paintBubble(p, r);  // over the live rings
}

void VfCurveWidget::mousePressEvent(QMouseEvent *e) {
    if(e->button()!=Qt::LeftButton || !plotRect().contains(e->position())){e->ignore();return;}
    setFocus();
    const int hit = hitTest(e->position());
    const bool ctrl = e->modifiers() & Qt::ControlModifier;
    const bool shift = e->modifiers() & Qt::ShiftModifier;
    dragIndex_ = -1;
    groupDrag_ = false;
    band_ = false;
    pressAt_ = e->position();
    moved_ = false;
    if (hit >= 0 && shift && e->button() == Qt::LeftButton) {
        // Shift+click: every point from the anchor to this one (Ctrl+Shift adds to the selection).
        if (!ctrl) sel_.clear();
        const int a = std::clamp(anchor_, 0, int(pts_.size()) - 1);
        for (int i = std::min(a, hit); i <= std::max(a, hit); ++i) sel_.insert(i);
        cur_ = hit;
        Q_EMIT selectionChanged();
    } else if (hit >= 0 && ctrl && e->button() == Qt::LeftButton) {
        // Ctrl+click toggles one point.
        if (sel_.contains(hit)) sel_.remove(hit); else sel_.insert(hit);
        cur_ = anchor_ = hit;
        Q_EMIT selectionChanged();
    } else if (hit >= 0) {
        if (sel_.contains(hit)) {
            // One of several selected points takes the others along, as the arrow keys do.
            if (editable_ && sel_.size() > 1) {
                groupDrag_ = true;
            } else if (editable_) {
                dragIndex_ = hit;
                dragFreq_ = dragStart_ = pts_[hit].y();
            }
        } else {
            sel_.clear();
            sel_.insert(hit);
        }
        // Also for another point of the same selection: the readout names the one that was pressed.
        cur_ = anchor_ = hit;
        Q_EMIT selectionChanged();
    } else if ((ctrl || shift) && e->button() == Qt::LeftButton && !pts_.isEmpty()) {
        // Ctrl/Shift + drag on empty space: rubber band, added to the current selection.
        band_ = true;
        bandStart_ = bandEnd_ = e->position();
        bandBase_ = sel_;
    } else if (editable_ && sel_.size() == pts_.size() && !pts_.isEmpty()) {
        groupDrag_ = true;
    } else {
        sel_.clear();
        Q_EMIT selectionChanged();
    }
    groupApplied_ = 0;
    if (dragIndex_ >= 0 || groupDrag_) setCursor(Qt::ClosedHandCursor);
    if (band_) setCursor(Qt::CrossCursor);
    update();
}

void VfCurveWidget::mouseMoveEvent(QMouseEvent *e) {
    if (e->buttons() == Qt::NoButton) {
        const int h = hitTest(e->position());
        if (h != hover_) {
            hover_ = h;
            if (h >= 0) setCursor(Qt::PointingHandCursor); else unsetCursor();
            update();
        }
        return;
    }
    if (band_) {
        bandEnd_ = e->position();
        const auto area = plotRect();
        const QRectF box = QRectF(bandStart_, bandEnd_).normalized().intersected(area);
        QSet<int> s = bandBase_;
        for (int i = 0; i < pts_.size(); ++i) if (box.contains(toPixel(pts_[i], area))) s.insert(i);
        if (s != sel_) { sel_ = s; Q_EMIT selectionChanged(); }
        update();
        return;
    }
    // A hand that trembles during a click does not drag. A drag counts from where it was pressed, not from the point's
    // centre: a point can be held up to 16 px beside it.
    if (!moved_ && (e->position() - pressAt_).manhattanLength() < DRAG_START) return;
    const bool first = !std::exchange(moved_, true);
    const double shift = toValue(e->position()).y() - toValue(pressAt_).y();
    if (dragIndex_ >= 0) {
        const bool known = dragIndex_ < baseRef_.size();
        const double base = known ? baseRef_[dragIndex_].y() : 0;
        const double lo = known ? std::max(0., base + lowest_) : 0, hi = known ? base + highest_ : std::max(fullY1_, yMax_);
        dragFreq_ = std::clamp(dragStart_ + shift, lo, std::max(lo, hi));
        if (pts_[dragIndex_].y() == std::round(dragFreq_)) return;
        pts_[dragIndex_].setY(std::round(dragFreq_));  // local preview; model updates on release
        update();
    } else if (groupDrag_) {
        const int total = int(std::lround(shift));
        if (first || total != groupApplied_) { groupApplied_ = total; Q_EMIT curveDragged(total, first); }
    }
}

void VfCurveWidget::leaveEvent(QEvent *e) {
    QWidget::leaveEvent(e);
    if (hover_ >= 0) { hover_ = -1; unsetCursor(); update(); }
}

void VfCurveWidget::mouseReleaseEvent(QMouseEvent *e) {
    if(e->button()!=Qt::LeftButton){e->ignore();return;}
    // A click on a selected point, or a drag that ends where it began, is not an edit.
    if (dragIndex_ >= 0 && std::lround(dragFreq_) != std::lround(dragStart_)) Q_EMIT pointEdited(dragIndex_, int(std::lround(dragFreq_)));
    dragIndex_ = -1;
    groupDrag_ = false;
    if (band_) {
        band_ = false;
        if (!sel_.isEmpty() && !sel_.contains(cur_)) cur_ = anchor_ = *std::min_element(sel_.cbegin(), sel_.cend());
        update();
    }
    unsetCursor();
    if (!pts_.isEmpty()) applyView();  // the edited points may stand above the frame
}

void VfCurveWidget::keyPressEvent(QKeyEvent *e) {
    if (pts_.isEmpty()) return QWidget::keyPressEvent(e);
    if (dragging()) {  // no other edit or zoom under a held mouse button; Esc takes the drag back
        if (e->key() != Qt::Key_Escape) return;
        if (groupDrag_ && groupApplied_) Q_EMIT curveDragged(0, false);
        return cancelDrag();
    }
    const int step = (e->modifiers() & Qt::ShiftModifier) ? 15 : (e->modifiers() & Qt::ControlModifier) ? 5 : 1;
    switch (e->key()) {
    // With nothing selected the first arrow takes the point the ring stands on.
    case Qt::Key_Right: if (!sel_.isEmpty()) cur_ = (cur_ + 1) % pts_.size(); sel_.insert(cur_); Q_EMIT selectionChanged(); break;
    case Qt::Key_Left: if (!sel_.isEmpty()) cur_ = (cur_ - 1 + pts_.size()) % pts_.size(); sel_.insert(cur_); Q_EMIT selectionChanged(); break;
    case Qt::Key_Up: if (editable_ && !sel_.isEmpty()) Q_EMIT selectionShifted(step); break;
    case Qt::Key_Down: if (editable_ && !sel_.isEmpty()) Q_EMIT selectionShifted(-step); break;
    case Qt::Key_Space:
        if (sel_.contains(cur_)) sel_.remove(cur_); else sel_.insert(cur_);
        Q_EMIT selectionChanged();
        break;
    case Qt::Key_Escape: clearSelection(); break;
    case Qt::Key_Plus: case Qt::Key_Equal: setZoom(zoom_ * 1.25); break;
    case Qt::Key_Minus: setZoom(zoom_ / 1.25); break;
    case Qt::Key_0: fitAxes(); break;
    case Qt::Key_A:
        if (e->modifiers() & Qt::ControlModifier) { selectAll(); break; }
        [[fallthrough]];
    default: return QWidget::keyPressEvent(e);
    }
    update();
}

void VfCurveWidget::contextMenuEvent(QContextMenuEvent *e) {
    if(pts_.isEmpty()||dragIndex_>=0||groupDrag_||band_)return;
    // Freeze the displayed curves before any nested modal event loop.
    const auto draft=pts_,base=baseRef_,read=readRef_;
    const auto invalid=invalidPoints_,selection=sel_;
    const double lo=xMin_,hi=xMax_;
    QMenu menu(this);
    auto *table=menu.addAction(tr("Inspect visible curve points"));
    menu.addAction(tr("Export visible curve points"));  // neither of the other two: the visible range
    auto *all=menu.addAction(tr("Export all curve points"));
    const auto chosen=menu.exec(e->globalPos());if(!chosen)return;
    QList<QStringList> rows;
    const auto num=[](double n){return std::isfinite(n)?QString::number(n,'g',17):QString();};
    // Only same-length, same-voltage displayed reference layouts can be aligned.
    // This is presentation, not a hardware identity or Apply validation.
    const auto aligned=[&draft](const QVector<QPointF> &ref){
        if(ref.size()!=draft.size())return false;
        for(qsizetype i=0;i<draft.size();++i)if(!std::isfinite(ref[i].x())||ref[i].x()!=draft[i].x())return false;
        return true;
    };
    const bool b=aligned(base),r=aligned(read);
    for(qsizetype i=0;i<draft.size();++i){
        const auto p=draft[i];if(chosen!=all&&(p.x()<lo||p.x()>hi))continue;
        rows.append(QStringList{QString::number(i),num(p.x()),num(p.y()),b?num(base[i].y()):QString(),r?num(read[i].y()):QString(),b?num(p.y()-base[i].y()):QString(),r?num(read[i].y()-p.y()):QString(),selection.contains(int(i))?QStringLiteral("1"):QStringLiteral("0"),invalid.contains(int(i))?QStringLiteral("1"):QStringLiteral("0")});
    }
    if(chosen==table)chartdata::table(this,{tr("Display index"),tr("Voltage (mV)"),tr("Draft (MHz)"),tr("Base (MHz)"),tr("Readback (MHz)"),tr("Draft − base (MHz)"),tr("Readback − draft (MHz)"),tr("Selected (0/1)"),tr("Validator marker (0/1)")},rows);
    else chartdata::exportRows(this,QStringLiteral("display_index,voltage_mv,draft_mhz,base_mhz,readback_mhz,draft_minus_base_mhz,readback_minus_draft_mhz,selected,validator_marker"),rows,0);
}
