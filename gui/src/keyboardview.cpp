#include "keyboardview.h"

#include "keylight.h"
#include "spectrumzone4.h"
#include "theme.h"

#include <QEvent>
#include <QHideEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QWheelEvent>

#include <cmath>

using namespace lighting;

static constexpr double KEY_ASPECT = 0.86;  // key height / column width of the controller matrix
static constexpr double LOGO_ROWS = 1.4;    // extra space under the grid for the logo

static QColor readable(const QColor &bg) {
    return bg.lightnessF() > 0.55 ? QColor(QString::fromLatin1(theme::BG0)) : QColor(QString::fromLatin1(theme::FG));
}

KeyboardView::KeyboardView(QWidget *parent) : QWidget(parent) {
    setAccessibleName(tr("Keyboard lighting layout"));
    setMouseTracking(false);
    setFocusPolicy(Qt::StrongFocus);
    QSizePolicy sp(QSizePolicy::Expanding, QSizePolicy::Preferred);
    // Experimental: the drawing takes the room its panel has and stays in the middle of it.
    if (theme::experimentalEnabled()) sp.setVerticalPolicy(QSizePolicy::Expanding);
    else sp.setHeightForWidth(true);
    setSizePolicy(sp);
    setToolTip(tr("Click a key to select it · drag to select several · Ctrl/Shift-click to add or remove"));
    // The X11 layout arrives after the first legends were drawn with the fallback.
    connect(&kblayout::notifier(), &kblayout::Notifier::detected, this, [this] {
        legends_ = kblayout::legends(phys_);
        updateToolTip();
        layoutCells();
        update();
    });
}

void KeyboardView::setKeyMap(const KeyMap &m) {
    map_ = m;
    kblayout::setBoard(kblayout::formOf(m));
    phys_ = kblayout::forMap(m);
    legends_ = kblayout::legends(phys_);
    updateToolTip();
    sel_.clear();
    viewport_.reset();
    layoutCells();
    updateGeometry();
    update();
}

void KeyboardView::updateToolTip() {
    if (!isEnabled()) { setToolTip(tr("Read-only keyboard layout")); return; }
    setToolTip(tr("Click a key to select it · drag to select several · Ctrl/Shift-click to add or remove")
               + (phys_.isEmpty() ? tr("\nLayout: controller matrix (unknown board)")
                                  : tr("\nLayout: %1 · legends: %2")
                                        .arg(kblayout::formName(kblayout::formOf(map_)), kblayout::activeLayoutName()))
               + tr("\nArrow keys: move between keys; Space: select. Ctrl+wheel: zoom; middle drag or Ctrl+arrow keys: pan; Home: fit."));
}

void KeyboardView::changeEvent(QEvent *e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::FontChange) layoutCells();
    if (e->type() != QEvent::EnabledChange) return;
    dragging_ = panning_ = false;
    updateToolTip();
    update();
}

void KeyboardView::setPreview(const QHash<int, QColor> &c, const QSet<int> &a) {
    if (colors_ == c && animated_ == a) return;
    if (!theme::experimentalEnabled() || board_.isEmpty() || viewport_.zoom() != 1) {
        colors_ = c;
        animated_ = a;
        update();
        return;
    }
    // Only the keys that changed, and the light around them.
    QRegion changed;
    for (qsizetype i = 0; i < cells_.size(); ++i) {
        const int code = cells_[i].code;
        if (colors_.value(code) != c.value(code) || animated_.contains(code) != a.contains(code)) changed += board_.reach(i);
    }
    colors_ = c;
    animated_ = a;
    update(changed);
}

void KeyboardView::setSelection(const QSet<int> &s) {
    if (s == sel_) return;
    sel_ = s;
    update();
    Q_EMIT selectionChanged();
}

bool KeyboardView::hasHeightForWidth() const { return !theme::experimentalEnabled(); }
QSize KeyboardView::sizeHint() const { return theme::experimentalEnabled() ? QSize(520, 300) : QSize(520, heightForWidth(520)); }
QSize KeyboardView::minimumSizeHint() const { return theme::experimentalEnabled() ? QSize(300, 280) : QSize(300, heightForWidth(300)); }

double KeyboardView::inset() const { return theme::experimentalEnabled() && !map_.isEmpty() ? keylight::margin(width()) : 0; }

int KeyboardView::heightForWidth(int w) const {
    if (map_.isEmpty()) return 160;
    const bool logo = map_.extra.count(0) < map_.extra.size();
    if (!phys_.isEmpty()) {
        const QRectF b = physBounds();
        const double u = double(w) / b.width();
        return int(std::ceil(u * kblayout::KeyAspect * (b.height() + (logo ? LOGO_ROWS : 0)))) + 2;
    }
    const double u = double(w) / map_.cols;
    return int(std::ceil(u * KEY_ASPECT * (map_.rows + (logo ? LOGO_ROWS : 0)))) + 2;
}

QRectF KeyboardView::physBounds() const {
    QRectF b;
    for (const kblayout::Key &k : phys_) b = b.isNull() ? k.rect : b.united(k.rect);
    return b.adjusted(-0.1, -0.1, 0.1, 0.1);
}

void KeyboardView::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    layoutCells();
}

void KeyboardView::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    board_.clear();
}

void KeyboardView::layoutCells() {
    cells_.clear();
    board_.clear();
    if (map_.isEmpty() || width()<=2 || height()<=2) return;
    if (!phys_.isEmpty()) layoutPhysical();
    else layoutMatrix();
}

void KeyboardView::layBoard() {
    double keyHeight = 20;
    QList<keylight::Board::Cap> caps;
    for (const Cell &c : std::as_const(cells_)) {
        caps.append({c.rect, c.foot, c.bar, c.label});
        if (!c.bar && c.code == 0x42) keyHeight = c.rect.height();
    }
    board_.lay(std::move(caps), keyHeight, inset() * 0.92, font());
}

void KeyboardView::layoutPhysical() {
    const bool logo = map_.extra.count(0) < map_.extra.size();
    const QRectF b = physBounds();
    const double rowsTotal = b.height() + (logo ? LOGO_ROWS : 0);
    const double pad = inset();
    const double u = std::min(std::max(1.0, width() - 2 * pad) / b.width(), std::max(0.0, height() - 2 - 2 * pad) / (rowsTotal * kblayout::KeyAspect));
    const double rh = u * kblayout::KeyAspect, gap = std::min(u*0.20,std::max(1.5, u * 0.06));
    const double x0 = (width() - u * b.width()) / 2.0, y0 = pad > 0 ? (height() - rowsTotal * rh) / 2 : 1;
    auto px = [&](const QRectF &r) {
        return QRectF(x0 + (r.x() - b.x()) * u, y0 + (r.y() - b.y()) * rh, r.width() * u, r.height() * rh);
    };
    // One cell per code; a code with several rects (ISO Enter) becomes one outline.
    QHash<int, int> index;
    for (const kblayout::Key &k : phys_) {
        QRectF r = px(k.rect);
        if (!k.bar) r.adjust(gap, gap, -gap, -gap);
        if (const auto it = index.constFind(k.code); it != index.cend()) {
            Cell &c = cells_[*it];
            c.foot = r.adjusted(0, -2 * gap, 0, 0);
            const double rad = std::min(5.0, r.height() * 0.18);
            QPainterPath part;
            // extend the part up into the first rect so the union has no seam
            part.addRoundedRect(r.adjusted(0, -2 * gap - 2 * rad, 0, 0), rad, rad);
            if (c.shape.isEmpty()) c.shape.addRoundedRect(c.rect, rad, rad);
            c.shape = c.shape.united(part).simplified();
            continue;
        }
        index.insert(k.code, int(cells_.size()));
        cells_.append({k.code, r, k.bar, k.bar ? QString() : legends_.value(k.code, k.label), {}, {}});
    }
    if (logo) {
        const QList<int> codes = [&] { QList<int> v; for (int k : map_.extra) if (k) v << k; return v; }();
        const double w = u * 4, top = y0 + b.height() * rh + rh * 0.35;
        double x = x0 + (u * b.width() - codes.size() * (w + u)) / 2.0 + u / 2;
        for (int k : codes) {
            cells_.append({k, QRectF(x, top, w, rh * 0.8), false, QStringLiteral("LOGO"), {}, {}});
            x += w + u;
        }
    }
}

void KeyboardView::layoutMatrix() {
    const bool logo = map_.extra.count(0) < map_.extra.size();
    const double rowsTotal = map_.rows + (logo ? LOGO_ROWS : 0);
    const double u = std::min(double(width()) / map_.cols, double(std::max(0,height()-2)) / (rowsTotal * KEY_ASPECT));
    const double h = u * KEY_ASPECT, gap = std::min(u*0.20,std::max(1.5, u * 0.06));
    const double x0 = (width() - u * map_.cols) / 2.0, y0 = 1;
    for (const KeyMap::Span &s : map_.spans()) {
        QRectF r(x0 + s.col * u + gap, y0 + s.row * h + gap, s.width * u - 2 * gap, h - 2 * gap);
        const bool bar = isPerimeter(s.code);
        if (bar) {
            const bool horizontal = s.row == 0 || s.row == map_.rows - 1 || s.width > 1;
            r = horizontal ? QRectF(r.left(), r.center().y() - h * 0.14, r.width(), h * 0.28)
                           : QRectF(r.center().x() - u * 0.14, r.top(), u * 0.28, r.height());
        }
        cells_.append({s.code, r, bar, bar ? QString() : keyLabel(s.code), {}, {}});
    }
    if (logo) {
        const QList<int> codes = [&] { QList<int> v; for (int k : map_.extra) if (k) v << k; return v; }();
        const double w = u * 4, top = y0 + map_.rows * h + h * 0.35;
        double x = x0 + (u * map_.cols - codes.size() * (w + u)) / 2.0 + u / 2;
        for (int k : codes) {
            cells_.append({k, QRectF(x, top, w, h * 0.8), false, QStringLiteral("LOGO"), {}, {}});
            x += w + u;
        }
    }
}

void KeyboardView::paintEvent(QPaintEvent *e) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (cells_.isEmpty()) {
        p.setPen(QColor(QString::fromLatin1(theme::MUTED)));
        p.drawText(rect(), Qt::AlignCenter, tr("No key map yet"));
        return;
    }
    const auto shift=viewport_.offset();
    p.translate(width()*(0.5+shift.x),height()*(0.5+shift.y));
    p.scale(viewport_.zoom(),viewport_.zoom());
    p.translate(-width()*0.5,-height()*0.5);
    if (theme::experimentalEnabled()) { paintStudio(p, e->region()); return; }
    const bool interactive = isEnabled();
    const QColor off(QString::fromLatin1(interactive ? theme::BG3 : theme::BG2)),
        border(QString::fromLatin1(interactive ? theme::BORDER : theme::BORDER_SOFT)),
        accent(QString::fromLatin1(theme::ACCENT));
    QFont f = font();
    double keyH = 20;  // a regular 1u key sets the legend size (the F-row and arrows are shorter)
    for (const Cell &c : cells_) if (!c.bar && c.code == 0x42) { keyH = c.rect.height(); break; }
    const int legendSize = std::clamp(int(keyH * 0.34), 7, 13);
    for (const Cell &c : cells_) {
        const auto it = colors_.constFind(c.code);
        const bool lit = interactive && it != colors_.cend();
        const QColor fill = lit ? *it : off;
        const bool selected = interactive && sel_.contains(c.code);
        p.setPen(QPen(border, 1));
        p.setBrush(fill);
        const double rad = c.bar ? 2 : std::min(5.0, c.rect.height() * 0.18);
        if (!c.shape.isEmpty()) p.drawPath(c.shape);
        else p.drawRoundedRect(c.rect, rad, rad);
        if (selected) {  // two-tone ring: readable on any key colour, amber included
            p.setBrush(Qt::NoBrush);
            const QPen outer(QColor(QString::fromLatin1(theme::BG0)), 3),
                inner(fill.lightnessF() > 0.6 ? QColor(QString::fromLatin1(theme::FG)) : accent, 1.6);
            for (const QPen &pen : {outer, inner}) {
                p.setPen(pen);
                if (!c.shape.isEmpty()) {
                    p.drawPath(c.shape);
                } else {
                    p.drawRoundedRect(c.rect.adjusted(-1.5, -1.5, 1.5, 1.5), rad + 1, rad + 1);
                }
            }
        }
        if (interactive && c.code == cursor_ && hasFocus()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(QString::fromLatin1(theme::FG)), 1.6, Qt::DashLine));
            p.drawRoundedRect(c.rect.adjusted(1.5, 1.5, -1.5, -1.5), rad, rad);
        }
        if (!c.label.isEmpty()) {
            p.setPen(lit ? readable(fill) : QColor(QString::fromLatin1(theme::MUTED)));
            f.setPixelSize(legendSize);
            while (f.pixelSize() > 6 && QFontMetricsF(f).horizontalAdvance(c.label) > c.rect.width() * 0.88) f.setPixelSize(f.pixelSize() - 1);
            p.setFont(f);
            p.drawText(c.rect, Qt::AlignCenter, c.label);
        }
        if (interactive && animated_.contains(c.code) && !c.bar) {  // animated effect: dotted line along the bottom edge
            QPen pen(readable(fill), 1.2, Qt::DotLine);
            p.setPen(pen);
            const double y = c.rect.bottom() - 3;
            p.drawLine(QPointF(c.rect.left() + 4, y), QPointF(c.rect.right() - 4, y));
        }
    }
}

void KeyboardView::paintStudio(QPainter &p, const QRegion &dirty) {
    const bool on = isEnabled();
    if (!on) p.setOpacity(0.72);
    if (board_.isEmpty()) layBoard();
    board_.paint(p, dirty, [this](qsizetype i) { return colors_.value(cells_[i].code); });
    if (!on) return;
    for (qsizetype i = 0; i < cells_.size(); ++i) {
        const Cell &c = cells_[i];
        const auto &shape = board_.caps()[i].shape;
        if (sel_.contains(c.code)) {
            p.fillPath(shape, dials::alpha(keylight::cream(), 0.16));
            p.strokePath(shape, QPen(keylight::night(), 5));
            p.strokePath(shape, QPen(keylight::cream(), 2.4));
            p.setPen(keylight::cream());
            QFont f = font();
            f.setWeight(QFont::DemiBold);
            f.setPixelSize(std::max(6, board_.caps()[i].size));
            p.setFont(f);
            p.drawStaticText(board_.caps()[i].at, board_.caps()[i].text);
        }
        if (c.code == cursor_ && hasFocus()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(dials::token(theme::ACCENT), 1.8, Qt::DashLine));
            const double rad = std::min(9.0, c.rect.height() * 0.20);
            p.drawRoundedRect(c.rect.adjusted(3, 3, -3, -3), rad, rad);
        }
        if (!c.bar && animated_.contains(c.code)) {  // an animated effect: a dotted line along the bottom edge
            p.setPen(QPen(dials::alpha(keylight::cream(), 0.55), 1.2, Qt::DotLine));
            const double y = c.rect.bottom() - 4;
            p.drawLine(QPointF(c.rect.left() + c.rect.width() * 0.3, y), QPointF(c.rect.right() - c.rect.width() * 0.3, y));
        }
    }
}

QHash<int, QPointF> KeyboardView::positions() const {
    QRectF all;
    for (const Cell &c : cells_) all = all.isNull() ? c.rect : all.united(c.rect);
    QHash<int, QPointF> out;
    if (all.isEmpty()) return out;
    for (const Cell &c : cells_)
        out.insert(c.code, QPointF((c.rect.center().x() - all.left()) / all.width(), (c.rect.center().y() - all.top()) / all.height()));
    return out;
}

int KeyboardView::codeAt(const QPointF &pt) const {
    if (width()<=0 || height()<=0 || !rect().contains(pt.toPoint())) return 0;
    const auto inv=viewport_.inverse({pt.x()/width(),pt.y()/height()});
    const QPointF base(inv.x*width(),inv.y*height());
    // Exact physical geometry first; no overlapping padded hit areas at zoom.
    for (const Cell &c : cells_)
        if (c.shape.isEmpty() ? c.rect.contains(base) : c.shape.contains(base)) return c.code;
    return 0;
}

void KeyboardView::touch(int code) {
    if (!code || code == lastCode_) return;
    lastCode_ = code;
    if (dragAdd_) sel_.insert(code); else sel_.remove(code);
    update();
    Q_EMIT selectionChanged();
}

void KeyboardView::mousePressEvent(QMouseEvent *e) {
    if (e->button()==Qt::MiddleButton) { panning_=true; dragging_=false; panStart_=e->position(); e->accept(); return; }
    if (e->button() != Qt::LeftButton) return;
    const int code = codeAt(e->position());
    const bool additive = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    if (!additive) sel_.clear();
    cursor_ = 0;
    dragAdd_ = !(additive && sel_.contains(code));
    dragging_ = true;
    dragFrom_ = e->position();
    lastCode_ = 0;
    if (code) touch(code);
    else { update(); Q_EMIT selectionChanged(); }
}

void KeyboardView::mouseMoveEvent(QMouseEvent *e) {
    if(panning_ && width()>0 && height()>0) { const auto d=e->position()-panStart_; panStart_=e->position(); viewport_.pan({d.x()/width(),d.y()/height()}); update(); return; }
    if (dragging_)
        canvasviewport::along(std::exchange(dragFrom_, e->position()), e->position(), [this](QPointF at) { touch(codeAt(at)); });
}
void KeyboardView::mouseReleaseEvent(QMouseEvent *e) {
    if(e->button()==Qt::MiddleButton) panning_=false;
    if(e->button()==Qt::LeftButton) dragging_=false;
}
void KeyboardView::zoomView(double factor) { viewport_.zoomAt(factor,{0.5,0.5}); update(); }
void KeyboardView::resetView() { viewport_.reset(); update(); }
void KeyboardView::wheelEvent(QWheelEvent *e) {
    if (!(e->modifiers()&Qt::ControlModifier) || width()<=0 || height()<=0 || !e->angleDelta().y()) { e->ignore(); return; }
    viewport_.zoomAt(std::pow(1.2,e->angleDelta().y()/120.0),{e->position().x()/width(),e->position().y()/height()}); update(); e->accept();
}
void KeyboardView::keyPressEvent(QKeyEvent *e) {
    const int dx=(e->key()==Qt::Key_Right)-(e->key()==Qt::Key_Left), dy=(e->key()==Qt::Key_Down)-(e->key()==Qt::Key_Up);
    if((dx||dy) && !(e->modifiers()&Qt::ControlModifier) && !cells_.isEmpty()) {
        const auto at=std::find_if(cells_.cbegin(),cells_.cend(),[this](const Cell &c){ return c.code==cursor_; });
        QList<QRectF> rects;
        for(const Cell &c : cells_) rects.append(c.rect);
        cursor_=cells_[at==cells_.cend() ? 0 : canvasviewport::neighbour(rects,int(at-cells_.cbegin()),dx,dy)].code;
        update(); e->accept(); return;
    }
    switch(e->key()) {
    case Qt::Key_Space:
        if(!cursor_) break;
        if(!sel_.remove(cursor_)) sel_.insert(cursor_);
        Q_EMIT selectionChanged();
        break;
    case Qt::Key_Plus: case Qt::Key_Equal: zoomView(1.2); break;
    case Qt::Key_Minus: zoomView(1/1.2); break;
    case Qt::Key_Home: resetView(); break;
    case Qt::Key_Left: viewport_.pan({0.1,0}); break;
    case Qt::Key_Right: viewport_.pan({-0.1,0}); break;
    case Qt::Key_Up: viewport_.pan({0,0.1}); break;
    case Qt::Key_Down: viewport_.pan({0,-0.1}); break;
    default: QWidget::keyPressEvent(e); return;
    }
    update(); e->accept();
}
