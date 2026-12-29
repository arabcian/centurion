#include "operationevents.h"
#include "onscreen.h"
#include "glyphs.h"
#include "lightingtab.h"
#include "spectrumzone4.h"
#include "lightingfit.h"
#include "keygroups.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QMessageBox>
#include "lightingpages.h"
#include "lightingpreview.h"
#include "diagsources.h"
#include "unlock.h"
#include <QHideEvent>
#include "theme.h"
#include "experimentalui.h"
#include "pageparts.h"
#include "wraprow.h"
#include "keylight.h"
#include <QCheckBox>
#include <QColorDialog>
#include <QCryptographicHash>
#include <QEvent>
#include <QFrame>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QInputDialog>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QSettings>
#include <QSysInfo>
#include <QMenu>
#include <QRegularExpression>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QSplitter>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTabWidget>
#include <QResizeEvent>
#include <cmath>

using namespace lighting;

static constexpr double KEY_ASPECT = 0.86;  // key height / column width of the controller matrix
static constexpr double LOGO_ROWS = 1.4;    // extra space under the grid for the logo
static constexpr int BRIGHT_DEBOUNCE_MS = 300, MAX_COLORS = 8, MAX_EFFECTS = 64;
static constexpr int READ_RETRIES = 2, READ_RETRY_MS = 1500;
static constexpr int PREVIEW_MS = 60;

static QString keyMapCachePath() {
    return diagsrc::stateDir() + QStringLiteral("/lighting-keymap.json");
}

static QByteArray keyMapHost() {
    const auto id = QSysInfo::machineUniqueId();
    return id.isEmpty() ? QByteArray() : QCryptographicHash::hash(id, QCryptographicHash::Sha256).toHex();
}

static int keyMapProduct(const QJsonValue &value) {
    const int product = value.toInt();
    return product > 0 && product <= 65535 ? product : 0;
}

static QLabel *muted(const QString &t) {
    auto *l = new QLabel(t);
    l->setProperty("role", "muted");
    return l;
}
static QPushButton *mini(const QString &t, const QString &tip = {}) {
    auto *b = new QPushButton(t);
    b->setObjectName("btnMini");
    if (!tip.isEmpty()) b->setToolTip(tip);
    return b;
}
static QColor readable(const QColor &bg) {
    return bg.lightnessF() > 0.55 ? QColor(QString::fromLatin1(theme::BG0)) : QColor(QString::fromLatin1(theme::FG));
}
static QIcon swatch(const Effect &e, int size = 14) {
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient g(0, 0, size, 0);
    if (e.colorMode == ColorList && !e.colors.isEmpty()) {
        for (int i = 0; i < e.colors.size(); ++i) g.setColorAt(e.colors.size() == 1 ? 0 : double(i) / (e.colors.size() - 1), e.colors[i]);
        if (e.colors.size() == 1) g.setColorAt(1, e.colors[0]);
    } else {
        for (int i = 0; i <= 6; ++i) g.setColorAt(i / 6.0, QColor::fromHsv(i * 60 % 360, 200, 240));
    }
    p.setBrush(g);
    p.setPen(Qt::NoPen);
    const double round = theme::experimentalEnabled() ? size / 2.0 - 1 : 3;
    p.drawRoundedRect(QRectF(1, 1, size - 2, size - 2), round, round);
    return QIcon(pm);
}

// ── keyboard drawing ────────────────────────────────────────────────────────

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

// ── tab ─────────────────────────────────────────────────────────────────────

namespace {
/// Experimental: what just happened, in the keyboard's own box at its lower edge. It lies over the page and takes no
/// room in it, so nothing moves when it comes and goes.
class KeyboardNote final : public QLabel {
public:
    explicit KeyboardNote(QWidget *keyboard) : QLabel(keyboard->parentWidget()), keyboard_(keyboard) {
        setWordWrap(true);
        setAlignment(Qt::AlignCenter);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        keyboard->installEventFilter(this);
        hide();
    }
    void pop() {
        setVisible(!text().isEmpty());
        place();
    }
protected:
    bool eventFilter(QObject *, QEvent *e) override {
        if (isVisible() && (e->type() == QEvent::Resize || e->type() == QEvent::Move)) place();
        return false;
    }
private:
    void place() {
        if (isHidden()) return;
        ensurePolished();
        const QRect area = keyboard_->geometry();
        const int widest = std::max(200, area.width() * 3 / 4), pad = 2 * 17 + 2;
        const int line = fontMetrics().horizontalAdvance(text()) + pad;
        const int wide = std::min(line, widest);
        const int high = heightForWidth(wide);
        setGeometry(area.center().x() - wide / 2, area.bottom() - high - 2, wide, high);
        raise();
    }
    QWidget *const keyboard_;
};
}

LightingTab::LightingTab(LightingAccess &access, QWidget *parent) : QWidget(parent), access_(access) {
    buildUi();
    brightDebounce_ = new QTimer(this);
    brightDebounce_->setSingleShot(true);
    brightDebounce_->setInterval(BRIGHT_DEBOUNCE_MS);
    connect(brightDebounce_, &QTimer::timeout, this, [this] {
        setBrightness(bright_->value());
        operations::notifyChanged();
    });
    statusTimer_ = new QTimer(this);
    statusTimer_->setSingleShot(true);
    connect(statusTimer_, &QTimer::timeout, this, [this] { status_->clear(); if (theme::experimentalEnabled()) status_->hide(); });
    const auto host = keyMapHost();
    const auto cache = diagsrc::loadJson(keyMapCachePath(), 1 << 20);
    if (!host.isEmpty() && cache.value("version").toInt() == 1 && cache.value("host").toString().toLatin1() == host) {
        map_ = KeyMap::fromJson(cache.value("keymap").toObject());
        if (!map_.isEmpty()) {
            mapProduct_ = keyMapProduct(cache.value("product"));
            kb_->setKeyMap(map_);
        }
    }
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this] { setBusy(busy_); });
    connect(&access_, &LightingAccess::changed, this, [this] {
        if (!access_.granted() && (brightDebounce_->isActive() || queuedBrightness_ >= 0 || queuedLogo_)) {
            brightDebounce_->stop();
            queuedBrightness_ = -1;
            queuedLogo_.reset();
            filling_ = true;
            bright_->setValue(brightness_);
            logoCheck_->setChecked(logo_);
            filling_ = false;
        }
        setBusy(busy_);
        if (access_.granted() && !ready_ && !dirty()) reload();
    });
    setBusy(false);
    // Startup read for the tray: as the user only — never a password prompt at login.
    QTimer::singleShot(0, this, [this] { reload(); });
}

void LightingTab::addPage(QWidget *page, const QString &key, const QString &title, const QString &subtitle) {
    pages_->addPage(page, key, title, subtitle);
}

void LightingTab::restorePage() { pages_->restore(); }

void LightingTab::setAccess(QWidget *controls) { pages_->setWings(controls, nullptr); }

void LightingTab::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(theme::GAP_XS);

    auto *bannerFrame = new QFrame;
    bannerFrame->setObjectName("lightBanner");
    theme::setLiveSheet(bannerFrame, [] { return theme::banner(theme::WARN, QStringLiteral("#lightBanner")); });
    auto *bannerRow = new QHBoxLayout(bannerFrame);
    bannerRow->setContentsMargins(10, theme::experimentalEnabled() ? 6 : 3, 6, theme::experimentalEnabled() ? 6 : 3);
    banner_ = new QLabel;
    banner_->setWordWrap(true);
    bannerRow->addWidget(banner_, 1);
    root->addWidget(bannerFrame);
    bannerFrame->hide();

    // ── device: profile / brightness / logo ──
    const bool studio = theme::experimentalEnabled();
    auto *dev = new QGroupBox(tr("Keyboard"));
    glyphs::title(dev, "keyboard");
    auto *dl = studio ? nullptr : new QHBoxLayout(dev);
    if (dl) dl->setSpacing(5);
    profile_ = new QComboBox;
    for (int p = MIN_PROFILE; p <= MAX_PROFILE; ++p) profile_->addItem(tr("Profile %1").arg(p), p);
    profile_->setToolTip(tr("The controller keeps six lighting profiles (shared with Windows / Legion Space). "
                         "Choosing one activates it and loads it into the editor."));
    bright_ = new QSlider(Qt::Horizontal);
    bright_->setRange(0, MAX_BRIGHTNESS);
    bright_->setPageStep(1);
    bright_->setMinimumWidth(fontMetrics().horizontalAdvance(QStringLiteral("100%")) + 32);
    bright_->setMaximumWidth(220);
    bright_->setToolTip(tr("Backlight brightness (0 = off). Applies immediately."));
    brightLabel_ = new QLabel("–");
    brightLabel_->setMinimumWidth(fontMetrics().horizontalAdvance(QStringLiteral("100%")) + 4);
    logoCheck_ = new QCheckBox(tr("Lid logo"));
    logoCheck_->setToolTip(tr("Turns the LEGION logo on the lid on or off (its colour is set like a key below)."));
    reloadBtn_ = mini(tr("Reload"), tr("Read the current lighting settings from the keyboard"));
    detectLayout_ = mini(tr("Detect layout again"), tr("Read the key map and the keyboard language again, after the keyboard or the desktop's layout was changed."));
    if (dl) {
        dl->addWidget(muted(tr("Profile")));
        dl->addWidget(profile_);
        dl->addSpacing(12);
        dl->addWidget(muted(tr("Brightness")));
        dl->addWidget(bright_);
        dl->addWidget(brightLabel_);
        dl->addSpacing(12);
        dl->addWidget(logoCheck_);
        dl->addSpacing(12);
    }
    legends_ = studio ? new pageparts::Choice : new QComboBox;
    legends_->setObjectName(QStringLiteral("keyLegends"));
    legends_->setToolTip(tr("What is printed on the keys, for the keyboard drawings on these pages. Automatic asks the desktop, the "
                            "keyboard and the system settings; choose a layout if the drawing differs from your keyboard. "
                            "This does not change what the keys type."));
    legends_->addItem(QString(), QString());
    for (const auto &[id, title] : kblayout::layoutChoices()) legends_->addItem(title, id);
    legends_->setCurrentIndex(std::max(0, legends_->findData(kblayout::preferredLayout())));
    const auto nameAutomatic = [this] {
        const auto &active = kblayout::activeLayout();
        const int known = legends_->findData(active.id());
        legends_->setItemText(0, kblayout::preferredLayout().isEmpty()
            ? tr("Automatic (%1)").arg(known > 0 ? legends_->itemText(known) : active.id()) : tr("Automatic"));
    };
    nameAutomatic();
    connect(&kblayout::notifier(), &kblayout::Notifier::detected, legends_, nameAutomatic);
    connect(legends_, &QComboBox::activated, this, [this] { kblayout::setPreferredLayout(legends_->currentData().toString()); });
    if (dl) {
        dl->addWidget(muted(tr("Key legends")));
        dl->addWidget(legends_);
        dl->addStretch(1);
        dl->addWidget(reloadBtn_);
        dl->addWidget(detectLayout_);
        root->addWidget(dev);
    }

    // ── sections: the profile editor here; live effects and Resource Reactive join it (addPage) ──
    pages_ = new LightingPages;
    root->addWidget(pages_, 1);
    if (studio) for (QPushButton *b : {detectLayout_, reloadBtn_}) b->setObjectName(QString());
    if (studio) pages_->setWings(nullptr, pageparts::strip({detectLayout_, reloadBtn_}));
    auto *editorPage = new QWidget;
    editorPage->setObjectName(QStringLiteral("profileEditorPage"));
    auto *editor = new QVBoxLayout(editorPage);
    editor->setContentsMargins(0, 0, 0, 0);
    editor->setSpacing(6);
    pages_->addPage(editorPage, QStringLiteral("profiles"), tr("Profile editor"),
                    tr("Effects stored in the keyboard's six profiles"));

    // ── keyboard + effects ──
    auto *kbBox = studio ? new QGroupBox : new QGroupBox(tr("Layout"));
    if (studio) { kbBox->setAccessibleName(tr("Layout")); kbBox->setProperty("bare", true); }
    else glyphs::title(kbBox, "keyboard");
    auto *kl = new QVBoxLayout(kbBox);
    kb_ = new KeyboardView;
    animatePreview_=new QCheckBox(tr("Animate draft preview"));
    animatePreview_->setToolTip(tr("Shows roughly what the effects do on the keyboard. Ripple and Type lighting answer your key presses there; here some typing is made up. Sound and Aurora effects stay still. Nothing is sent to the keyboard."));
    auto *zoomOut=mini(QStringLiteral("−"),tr("Zoom keyboard out"));
    auto *zoomIn=mini(QStringLiteral("+"),tr("Zoom keyboard in"));
    auto *fit=mini(tr("Fit keyboard"));
    connect(zoomOut,&QPushButton::clicked,kb_,[this]{kb_->zoomView(1/1.2);});
    connect(zoomIn,&QPushButton::clicked,kb_,[this]{kb_->zoomView(1.2);});
    connect(fit,&QPushButton::clicked,kb_,&KeyboardView::resetView);
    layoutNote_ = muted({});
    layoutNote_->setWordWrap(true);
    auto *selKb = mini(tr("Keys")), *selEdge = mini(tr("Edge"), tr("Rear and front/side accent lights")),
         *selLogo = mini(tr("Logo")), *selAll = mini(tr("All")), *selNone = mini(tr("None"));
    auto *groupsBtn = mini(tr("Groups…"), tr("Named key groups: save the selection under a name, then select, paint or "
                                              "assign the group to the current effect with one click."));
    selLabel_ = muted(QString());
    paintColor_ = new QToolButton;
    paintColor_->setToolTip(tr("Paint colour"));
    paintColor_->setFixedSize(26, 22);
    auto *paintBtn = mini(tr("Paint selection"), tr("Selected keys become a static colour (taken out of any other effect)"));
    auto *offBtn = mini(tr("Turn off selection"), tr("Selected keys are removed from every effect and stay dark"));
    auto *savedColors = new QPushButton(tr("Saved Colors…"));
    auto *zonePreview = new QPushButton(tr("4-zone preview…"));
    zonePreview->setToolTip(tr("How this profile would look on a 4-zone RGB keyboard: the static key colours averaged over four "
                               "column bands. Animated effects and random colours cannot be carried over and are counted."));
    connect(zonePreview, &QPushButton::clicked, this, &LightingTab::showZone4Preview);
    if (studio) {
        using namespace pageparts;
        // The profile and the view at the ends, what selects keys in the middle; the paint tools centred under the keys.
        groupsBtn->setObjectName(QString());
        auto *select = rail({selKb, selEdge, selLogo, selAll, selNone});
        kl->addWidget((new ActionBar(strip({muted(tr("Profile")), profile_, selLabel_}), select, strip({groupsBtn, zoomOut, zoomIn, fit})))->bare(HEAD_ROW));
        layoutNote_->setAlignment(Qt::AlignCenter);
        kl->addWidget(layoutNote_);
        kl->addWidget(kb_, 1);
        // As much room under the keys as the note takes above them: they do not move when the note goes.
        noteBalance_ = muted(QStringLiteral(" "));
        kl->addWidget(noteBalance_);
        for (QPushButton *b : {paintBtn, offBtn, zoomOut, zoomIn, fit}) b->setObjectName(QString());
        fit->setText(tr("Fit"));
        fit->setToolTip(tr("Fit keyboard"));
        paintColor_->setObjectName(QStringLiteral("paintSwatch"));
        paintColor_->setFixedSize(34, 32);
        auto *paint = strip({zonePreview, savedColors, paintColor_, paintBtn, offBtn});
        kl->addWidget((new ActionBar(nullptr, paint, nullptr))->bare(HEAD_ROW));
        editParts_ = {kb_, select, groupsBtn, zoomOut, zoomIn, fit, paint};
    } else {
        auto *viewControls = new QHBoxLayout;
        viewControls->addWidget(animatePreview_);
        viewControls->addStretch(1);
        for (auto *button : {zoomOut, zoomIn, fit}) viewControls->addWidget(button);
        kl->addLayout(viewControls);
        kl->addWidget(layoutNote_);
        kl->addWidget(kb_);
        auto *selRow = new QHBoxLayout;
        selRow->setSpacing(4);
        selRow->addWidget(muted(tr("Select")));
        for (QPushButton *b : {selKb, selEdge, selLogo, selAll, selNone, groupsBtn}) selRow->addWidget(b);
        selRow->addSpacing(6);
        selRow->addWidget(selLabel_);
        selRow->addStretch(1);
        kl->addLayout(selRow);
        auto *paintRow = new QHBoxLayout;
        paintRow->setSpacing(4);
        for (QWidget *w : std::initializer_list<QWidget *>{paintColor_, savedColors, zonePreview, paintBtn, offBtn}) paintRow->addWidget(w);
        paintRow->addStretch(1);
        kl->addLayout(paintRow);
        kl->addStretch(1);
        editParts_ = {kbBox};
    }

    auto *fxBox = new QGroupBox(studio ? tr("Effects") : tr("Effects in This Profile"));
    glyphs::title(fxBox, "list");
    fxBox->setAccessibleName(tr("Effects in This Profile"));
    if (!studio) fxBox->setFixedWidth(260 + style()->pixelMetric(QStyle::PM_ScrollBarExtent));
    editParts_.append(fxBox);
    auto *fl = new QVBoxLayout(fxBox);
    fl->setSpacing(studio ? theme::GAP_S : 4);
    list_ = studio ? LightingPages::effectList() : new QListWidget;
    if (!studio) list_->setMinimumHeight(90);
    fl->addWidget(list_, 1);
    auto *addBtn = mini(tr("Add"), tr("New effect on the selected keys (they leave their current effect)"));
    auto *delBtn = mini(tr("Remove"));
    auto *upBtn = mini("▲"), *downBtn = mini("▼");
    if (studio) {
        upBtn->setText(tr("Move up"));
        downBtn->setText(tr("Move down"));
        auto *pairs = new QGridLayout;
        pairs->setSpacing(theme::GAP_S);
        int at = 0;
        for (QPushButton *b : {addBtn, delBtn, upBtn, downBtn}) { b->setObjectName(QString()); pairs->addWidget(b, at / 2, at % 2); ++at; }
        fl->addLayout(pairs);
    } else {
        auto *listBtns = new QHBoxLayout;
        listBtns->setSpacing(4);
        for (QPushButton *b : {addBtn, delBtn, upBtn, downBtn}) listBtns->addWidget(b);
        listBtns->addStretch(1);
        fl->addLayout(listBtns);
    }

    editor_ = new QGroupBox(tr("Effect"));
    auto *eg = new QGridLayout(editor_);
    eg->setVerticalSpacing(4);
    eg->setColumnStretch(1, 1);
    int row = 0;
    QList<QLabel *> captions;
    if (studio) glyphs::title(editor_, "sliders");
    auto addRow = [&](const QString &label, QWidget *w, QWidget **host) {
        auto *h = new QWidget;
        auto *hl = new QHBoxLayout(h);
        hl->setContentsMargins(0, 0, 0, 0);
        captions << muted(label);
        hl->addWidget(captions.last());
        hl->addWidget(w, 1);
        eg->addWidget(h, row++, 0, 1, 2);
        if (host) *host = h;
    };
    type_ = new QComboBox;
    for (int t : editableTypes()) type_->addItem(typeName(t), t);
    addRow(tr("Type"), type_, nullptr);
    speed_ = new QComboBox;
    speed_->addItem(tr("Slow"), 1);
    speed_->addItem(tr("Medium"), 2);
    speed_->addItem(tr("Fast"), 3);
    addRow(tr("Speed"), speed_, &speedRow_);
    dir_ = new QComboBox;
    dir_->addItem(tr("Left → right"), 4);
    dir_->addItem(tr("Right → left"), 3);
    dir_->addItem(tr("Bottom → top"), 1);
    dir_->addItem(tr("Top → bottom"), 2);
    addRow(tr("Direction"), dir_, &dirRow_);
    cw_ = new QComboBox;
    cw_->addItem(tr("Clockwise"), 1);
    cw_->addItem(tr("Counter-clockwise"), 2);
    addRow(tr("Rotation"), cw_, &cwRow_);
    colorRow_ = new QWidget;
    auto *cl = new QVBoxLayout(colorRow_);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setSpacing(3);
    random_ = new QCheckBox(tr("Random colours"));
    cl->addWidget(random_);
    auto *chipHost = new QWidget;
    chips_ = new QHBoxLayout(chipHost);
    chips_->setContentsMargins(0, 0, 0, 0);
    chips_->setSpacing(3);
    cl->addWidget(chipHost, 0, studio ? Qt::AlignHCenter : Qt::Alignment());
    eg->addWidget(colorRow_, row++, 0, 1, 2);
    keysLabel_ = muted(QString());
    if (studio) {  // which lights it has stands at the foot, across from the keys of the list
        keysLabel_->setAlignment(Qt::AlignCenter);
        eg->setRowStretch(row++, 1);
    }
    eg->addWidget(keysLabel_, row++, 0, 1, 2);
    auto *keysRow = new QHBoxLayout;
    keysRow->setSpacing(studio ? theme::GAP_S : 4);
    auto *assign = mini(tr("Use selection"), tr("This effect takes the selected keys (they leave any other effect)"));
    auto *show = mini(tr("Select them"), tr("Select the lights this effect uses"));
    keysRow->addWidget(assign, 1);
    keysRow->addWidget(show, 1);
    eg->addLayout(keysRow, row++, 0, 1, 2);
    if (!studio) {
        // In a low window the settings of the effect scroll; they were pressed to stripes.
        auto *body = new QWidget;
        auto *settings = new QVBoxLayout(body);
        settings->setContentsMargins(0, 0, 0, 0);
        settings->addWidget(editor_);
        auto *low = new pageparts::LowPage(body);
        low->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        fl->addWidget(low);
        auto *mid = new QHBoxLayout;
        mid->setSpacing(5);
        mid->addWidget(kbBox, 1);
        mid->addWidget(fxBox);
        editor->addLayout(mid, 1);
    }

    // ── bottom bar ──
    budget_ = muted(QString());
    budget_->setToolTip(tr("The whole profile has to fit one 960-byte report to the controller. "
                        "Each colour group costs ~19 bytes, each key 2 — roughly 36 distinct colours "
                        "when every light is used."));
    reset_ = new QPushButton(tr("Factory reset profile"));
    reset_->setObjectName("btnDanger");
    revert_ = new QPushButton(tr("Revert"));
    apply_ = new QPushButton(tr("Apply to profile"));
    apply_->setObjectName("btnAccent");
    apply_->setToolTip(tr("Writes the effect list into the keyboard controller. It is stored there "
                       "(survives reboots and Windows), so apply when done rather than after every click."));
    fit_ = new QPushButton(tr("Fit to 960 bytes…"));
    fit_->setToolTip(tr("Merges static effects of the same colour (nothing changes on the keyboard). If that is not "
                        "enough, proposes merging the closest colours and lists the keys that would change."));
    connect(fit_, &QPushButton::clicked, this, &LightingTab::fitToReport);
    undo_ = new QPushButton(tr("Undo"));
    redo_ = new QPushButton(tr("Redo"));
    undo_->setToolTip(tr("Undo a draft effect change; nothing is written to the keyboard."));
    if (studio) {
        glyphs::button(undo_, "undo");
        glyphs::button(redo_, "redo");
    }
    redo_->setToolTip(tr("Redo a draft effect change; nothing is written to the keyboard."));
    connect(undo_, &QPushButton::clicked, this, [this] { stepEditHistory(-1); });
    connect(redo_, &QPushButton::clicked, this, [this] { stepEditHistory(1); });
    if (studio) {
        using namespace pageparts;
        // One width for the captions, so the fields line up.
        QList<QLabel *> right{muted(tr("Brightness")), muted(tr("Legends"))};
        for (QList<QLabel *> group : {captions, right}) {
            int widest = 0;
            for (QLabel *l : std::as_const(group)) { l->ensurePolished(); widest = std::max(widest, l->sizeHint().width()); }
            for (QLabel *l : std::as_const(group)) l->setFixedWidth(widest);
        }
        eg->setVerticalSpacing(theme::GAP_S);
        for (QPushButton *b : {assign, show}) b->setObjectName(QString());
        editor_->setProperty("tint", "purple");
        fxBox->setProperty("tint", "purple");
        auto *settings = new QWidget;
        auto *sl = new QVBoxLayout(settings);
        sl->setContentsMargins(0, 0, 0, 0);
        sl->addWidget(editor_);
        editParts_.append(settings);

        // Left foot: how full the controller's memory is. Right foot: the keyboard itself, written at once.
        auto *memory = new QGroupBox(tr("Keyboard memory"));
        glyphs::title(memory, "memory");
        auto *ml = new QVBoxLayout(memory);
        auto *line = new QHBoxLayout;
        memory_ = new dials::Ring(theme::ACCENT, 60);
        budget_->setWordWrap(true);
        line->addWidget(budget_, 1);
        line->addWidget(memory_);
        ml->addLayout(line, 1);
        ml->addWidget(fit_);
        bright_->setMaximumWidth(QWIDGETSIZE_MAX);
        legends_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        legends_->setMinimumContentsLength(8);
        auto *device = new QVBoxLayout(dev);
        const auto lay = [device](std::initializer_list<QWidget *> parts, QWidget *wide) {
            auto *h = new QHBoxLayout;
            for (QWidget *w : parts) h->addWidget(w, w == wide ? 1 : 0);
            device->addLayout(h);
        };
        lay({right[0], bright_, brightLabel_}, bright_);
        lay({right[1], legends_}, legends_);
        animatePreview_->setToolTip(animatePreview_->text() + QLatin1Char('\n') + animatePreview_->toolTip());
        animatePreview_->setAccessibleName(animatePreview_->text());
        animatePreview_->setText(tr("Animate"));
        auto *toggles = new QHBoxLayout;
        toggles->addWidget(logoCheck_);
        toggles->addStretch(1);
        toggles->addWidget(animatePreview_);
        device->addLayout(toggles);

        new EqualHeight(memory, dev);  // equal feet
        auto *deck = new Flanks(LightingPages::side(fxBox, memory), kbBox, LightingPages::side(settings, dev), KEYBOARD_SIDE, KEYBOARD_MIDDLE);
        deck->setObjectName(QStringLiteral("lightingWorkspace"));
        auto *page = new QWidget;
        auto *pl = new QVBoxLayout(page);
        pl->setContentsMargins(0, 0, 0, 0);
        pl->addWidget(deck);
        auto *scroll = even(new QScrollArea);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(page);
        editor->addWidget(scroll, 1);
        apply_->setText(tr("Apply to keyboard"));
        editor->addWidget(new ActionBar(strip({reset_}), new Keys(undo_, apply_, redo_), strip({revert_})));
    } else {
        auto *bottom = new QHBoxLayout;
        bottom->addWidget(budget_);
        bottom->addStretch(1);
        for (QPushButton *b : {fit_, undo_, redo_, reset_, revert_, apply_}) bottom->addWidget(b);
        editor->addLayout(bottom);
    }
    if (studio) status_ = new KeyboardNote(kb_);
    else {
        status_ = new QLabel;
        status_->setWordWrap(true);
        root->addWidget(status_);
    }

    // ── wiring ──
    connect(reloadBtn_, &QPushButton::clicked, this, [this] {
        if (confirmDiscard()) reload();
    });
    connect(detectLayout_, &QPushButton::clicked, this, [this] {
        kblayout::redetect();
        if (confirmDiscard()) reload(true);
    });
    connect(profile_, &QComboBox::activated, this, [this] {
        const int p = profile_->currentData().toInt();
        if (p == editProfile_) return;
        if (!confirmDiscard()) { filling_ = true; profile_->setCurrentIndex(profile_->findData(editProfile_)); filling_ = false; return; }
        activateProfile(p);
    });
    connect(bright_, &QSlider::valueChanged, this, [this](int v) {
        brightLabel_->setText(QString::number(v));
        if (!filling_) {
            brightDebounce_->start();
            operations::notifyChanged();
        }
    });
    connect(logoCheck_, &QCheckBox::toggled, this, [this](bool on) {
        if (!filling_) setLogo(on);
    });
    connect(kb_, &KeyboardView::selectionChanged, this, [this] {
        selLabel_->setText(kb_->selection().isEmpty() ? QString() : tr("%1 selected").arg(kb_->selection().size()));
    });
    connect(selKb, &QPushButton::clicked, this, [this] { kb_->setSelection(zoneKeys(Zone::Keyboard)); });
    connect(selEdge, &QPushButton::clicked, this, [this] { kb_->setSelection(zoneKeys(Zone::Perimeter)); });
    connect(selLogo, &QPushButton::clicked, this, [this] { kb_->setSelection(zoneKeys(Zone::Logo)); });
    connect(selAll, &QPushButton::clicked, this, [this] {
        const QList<int> all = map_.unique();
        kb_->setSelection(QSet<int>(all.cbegin(), all.cend()));
    });
    connect(selNone, &QPushButton::clicked, this, [this] { kb_->setSelection({}); });
    auto updatePaintIcon = [this] {
        const bool studio = theme::experimentalEnabled();
        QPixmap pm(18, 12);
        pm.fill(paint_);
        if (studio) {
            pm = LightingPages::colorDisc(paint_);
            paintColor_->setIconSize({22, 22});
            paintColor_->setToolTip(tr("Paint colour") + QStringLiteral(" · ") + paint_.name());
        }
        paintColor_->setIcon(QIcon(pm));
    };
    updatePaintIcon();
    connect(paintColor_, &QToolButton::clicked, this, [this, updatePaintIcon] {
        const QColor c = QColorDialog::getColor(paint_, this, tr("Paint colour"));
        if (c.isValid()) { paint_ = c; updatePaintIcon(); }
    });
    connect(savedColors,&QPushButton::clicked,this,[this,savedColors,updatePaintIcon] {
        QSettings s(QSettings::IniFormat,QSettings::UserScope,QStringLiteral("centurion"),QStringLiteral("gui"));
        const QString key=QStringLiteral("lighting/paintPalette");
        QStringList palette;
        static const QRegularExpression rgb(QStringLiteral("^#[0-9a-fA-F]{6}$"));
        for (const auto &color:s.value(key).toStringList())
            if(rgb.match(color).hasMatch() && !palette.contains(color.toLower()) && palette.size()<32) palette<<color.toLower();
        QMenu menu(this);
        auto *save=menu.addAction(tr("Save current paint color")); save->setEnabled(palette.size()<32 && !palette.contains(paint_.name()));
        auto *clear=menu.addAction(tr("Clear saved colors")); clear->setEnabled(!palette.isEmpty());
        auto *import=menu.addAction(tr("Import HEX palette…"));
        menu.addSeparator();
        for(const auto &color:palette) { QPixmap swatch(20,14); swatch.fill(QColor(color)); auto *a=menu.addAction(QIcon(swatch),color); a->setData(color); }
        auto *chosen=menu.exec(savedColors->mapToGlobal(QPoint(0,savedColors->height())));
        if (!chosen) return;
        if (chosen==save) { palette<<paint_.name(); s.setValue(key,palette); }
        else if(chosen==import) {
            bool accepted=false;
            const auto input=QInputDialog::getMultiLineText(this,tr("Import HEX palette"),tr("Enter up to 32 opaque #RRGGBB colors, separated by spaces, commas or newlines. This replaces only the saved paint palette."),palette.join(QLatin1Char('\n')),&accepted);
            if(!accepted) return;
            if(input.size()>4096) { QMessageBox::warning(this,tr("Import HEX palette"),tr("Palette is too large.")); return; }
            QStringList proposed;
            for(const auto &part:input.split(QRegularExpression(QStringLiteral("[\\s,]+")),Qt::SkipEmptyParts)) {
                if(!rgb.match(part).hasMatch()) { QMessageBox::warning(this,tr("Import HEX palette"),tr("Invalid HEX color: %1").arg(part)); return; }
                if(!proposed.contains(part.toLower())) proposed<<part.toLower();
            }
            if(proposed.isEmpty()||proposed.size()>32) { QMessageBox::warning(this,tr("Import HEX palette"),tr("Palette must contain 1–32 unique colors.")); return; }
            if(QMessageBox::question(this,tr("Import HEX palette"),tr("Replace saved palette with %1 colors?\n%2").arg(proposed.size()).arg(proposed.join(QStringLiteral(", "))))!=QMessageBox::Yes) return;
            s.setValue(key,proposed); s.sync();
            if(s.status()!=QSettings::NoError) QMessageBox::warning(this,tr("Import HEX palette"),tr("Could not save palette."));
        }
        else if(chosen==clear) { if(QMessageBox::question(this,tr("Saved Colors"),tr("Clear the saved paint colors?"))==QMessageBox::Yes) s.remove(key); }
        else { const QColor color(chosen->data().toString()); if(color.isValid()) { paint_=color; updatePaintIcon(); } }
    });
    connect(groupsBtn, &QPushButton::clicked, this, [this, groupsBtn] {
        QSettings st(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
        const QString key = QStringLiteral("lighting/keyGroups");
        auto groups = keygroups::parse(st.value(key).toString());
        const auto store = [&] {
            st.setValue(key, keygroups::serialize(groups));
            st.sync();
            if (st.status() == QSettings::NoError) return true;
            showStatus(tr("Could not save the key groups."), theme::DANGER);
            return false;
        };
        const QList<int> mapKeys = map_.unique();
        QMenu menu(this);
        auto *save = menu.addAction(tr("Save selection as group…"));
        save->setEnabled(!kb_->selection().isEmpty());
        if (!groups.isEmpty()) menu.addSeparator();
        const bool edit = canEditEffects();
        for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
            const QString name = it.key();
            const QList<int> keys = keygroups::present(it.value(), mapKeys);
            auto *sub = menu.addMenu(tr("%1 (%2 keys)").arg(QString(name).replace('&', QLatin1String("&&"))).arg(keys.size()));
            const QSet<int> set(keys.cbegin(), keys.cend());
            auto *select = sub->addAction(tr("Select"), this, [this, set] { kb_->setSelection(set); });
            QPixmap swatch(14, 10);
            swatch.fill(paint_);
            auto *paint = sub->addAction(QIcon(swatch), tr("Paint with the paint colour"), this, [this, set] {
                kb_->setSelection(set);
                paintSelection(paint_);
            });
            const int effect = current();
            auto *assign = sub->addAction(effect >= 0 ? tr("Give to effect %1").arg(effect + 1) : tr("Give to the current effect"),
                                          this, [this, set, effect] {
                if (effect < 0 || effect >= work_.size() || !canEditEffects()) return;
                kb_->setSelection(set);
                moveKeys(set, effect);
                refreshAll();
            });
            select->setEnabled(!keys.isEmpty());
            paint->setEnabled(edit && !keys.isEmpty());
            assign->setEnabled(edit && !keys.isEmpty() && effect >= 0 && !needsHost(work_[effect].type));
            sub->addSeparator();
            sub->addAction(tr("Delete group"), this, [&groups, name, store, this] {
                if (QMessageBox::question(this, tr("Key groups"), tr("Delete the key group \"%1\"?").arg(name)) != QMessageBox::Yes) return;
                groups.remove(name);
                store();
            });
        }
        auto *chosen = menu.exec(groupsBtn->mapToGlobal(QPoint(0, groupsBtn->height())));
        if (chosen != save) return;
        bool ok = false;
        const QString name = keygroups::cleanName(QInputDialog::getText(this, tr("Save key group"),
            tr("Name for the %1 selected key(s), e.g. FPS or My shortcuts:").arg(kb_->selection().size()), QLineEdit::Normal, {}, &ok));
        if (!ok) return;
        if (name.isEmpty()) { showStatus(tr("A group name needs 1–%1 characters.").arg(keygroups::MaxName), theme::WARN); return; }
        if (!groups.contains(name) && groups.size() >= keygroups::MaxGroups) {
            showStatus(tr("At most %1 key groups can be saved.").arg(keygroups::MaxGroups), theme::WARN);
            return;
        }
        if (groups.contains(name) && QMessageBox::question(this, tr("Save key group"), tr("Replace the key group \"%1\"?").arg(name))
                                         != QMessageBox::Yes)
            return;
        QList<int> keys;
        for (int k : mapKeys) if (kb_->selection().contains(k)) keys << k;  // physical order
        keys = keygroups::cleanKeys(keys);
        if (keys.isEmpty()) { showStatus(tr("The selection cannot be saved as a group."), theme::WARN); return; }
        groups.insert(name, keys);
        if (!store()) return;
        showStatus(tr("Key group \"%1\" saved (%2 keys).").arg(name).arg(keys.size()), theme::OK);
    });
    connect(paintBtn, &QPushButton::clicked, this, [this] { paintSelection(paint_); });
    connect(offBtn, &QPushButton::clicked, this, [this] {
        if (kb_->selection().isEmpty()) { showStatus(tr("Select some keys first.")); return; }
        moveKeys(kb_->selection(), -1);
        refreshAll();
    });
    connect(list_, &QListWidget::currentRowChanged, this, [this] { if (!filling_) refreshEditor(); });
    connect(addBtn, &QPushButton::clicked, this, &LightingTab::addEffect);
    connect(delBtn, &QPushButton::clicked, this, &LightingTab::removeEffect);
    connect(upBtn, &QPushButton::clicked, this, [this] { shiftEffect(-1); });
    connect(downBtn, &QPushButton::clicked, this, [this] { shiftEffect(1); });
    connect(type_, &QComboBox::activated, this, [this] {
        const int t = type_->currentData().toInt();
        editCurrent([&](Effect &e) {
            e.type = t;
            e.speed = hasSpeed(t) ? (e.speed ? e.speed : 2) : 0;
            e.direction = hasDirection(t) ? (e.direction ? e.direction : 4) : 0;
            e.clockwise = hasClockwise(t) ? (e.clockwise ? e.clockwise : 1) : 0;
            if (!hasColorMode(t)) { e.colorMode = NoColors; e.colors.clear(); return; }
            if (e.colorMode == NoColors) e.colorMode = ColorList;
            if (e.colorMode == ColorList && e.colors.isEmpty()) e.colors = {paint_};
            if (!multiColor(t) && e.colors.size() > 1) e.colors = {e.colors.first()};
        });
    });
    connect(speed_, &QComboBox::activated, this, [this] { editCurrent([&](Effect &e) { e.speed = speed_->currentData().toInt(); }); });
    connect(dir_, &QComboBox::activated, this, [this] { editCurrent([&](Effect &e) { e.direction = dir_->currentData().toInt(); }); });
    connect(cw_, &QComboBox::activated, this, [this] { editCurrent([&](Effect &e) { e.clockwise = cw_->currentData().toInt(); }); });
    connect(random_, &QCheckBox::toggled, this, [this](bool on) {
        if (filling_) return;
        editCurrent([&](Effect &e) {
            e.colorMode = on ? RandomColors : ColorList;
            if (on) e.colors.clear();
            else if (e.colors.isEmpty()) e.colors = {paint_};
        });
    });
    connect(assign, &QPushButton::clicked, this, [this] {
        const int i = current();
        if (i < 0) return;
        if (kb_->selection().isEmpty()) { showStatus(tr("Select some keys first.")); return; }
        moveKeys(kb_->selection(), i);
        refreshAll();
    });
    connect(show, &QPushButton::clicked, this, [this] {
        const int i = current();
        if (i < 0) return;
        const QList<int> k = work_[i].allKeys() ? map_.unique() : work_[i].keys;
        kb_->setSelection(QSet<int>(k.cbegin(), k.cend()));
    });
    connect(revert_, &QPushButton::clicked, this, [this] { work_ = loaded_; refreshAll(); });
    connect(apply_, &QPushButton::clicked, this, &LightingTab::write);
    connect(reset_, &QPushButton::clicked, this, &LightingTab::factoryReset);

    previewTimer_=new QTimer(this);previewTimer_->setInterval(PREVIEW_MS);
    connect(previewTimer_,&QTimer::timeout,this,[this]{if(!pause_->skip())refreshPreview();});
    pause_=new onscreen::PollPause(this,[this]{previewTimer_->stop();},[this]{syncPreviewTimer();});
    connect(animatePreview_,&QCheckBox::toggled,this,[this]{syncPreviewTimer();refreshPreview();});
    refreshAll();
}

void LightingTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    // Windows / Fn+Space may have changed profile or brightness meanwhile.
    refreshIfClean();
    syncPreviewTimer();
}

void LightingTab::hideEvent(QHideEvent *e) {
    if(previewTimer_)previewTimer_->stop();
    QWidget::hideEvent(e);
}

void LightingTab::syncPreviewTimer() {
    if(!previewTimer_)return;
    const bool supported=std::any_of(work_.cbegin(),work_.cend(),[](const Effect &e){return lightingpreview::animated(e.type);});
    if(isVisible() && !map_.isEmpty() && animatePreview_->isChecked() && supported){
        if(!previewTimer_->isActive()){previewClock_.start();previewTimer_->start();}
    } else previewTimer_->stop();
}

QSet<int> LightingTab::zoneKeys(Zone z) const {
    const QList<int> k = map_.zone(z);
    return QSet<int>(k.cbegin(), k.cend());
}

int LightingTab::current() const {
    const int i = list_->currentRow();
    return i >= 0 && i < work_.size() ? i : -1;
}

bool LightingTab::canEditEffects() const {
    return ready_ && !busy_ && access_.granted() && unlock::Manager::instance().unlocked();
}

void LightingTab::setBusy(bool b) {
    busy_ = b;
    operations::notifyChanged();
    const bool en = ready_ && !b && access_.granted();
    for (QWidget *w : std::initializer_list<QWidget *>{profile_, bright_, logoCheck_})
        w->setEnabled(en);
    detectLayout_->setEnabled(ready_ && !b);
    reloadBtn_->setEnabled(!b);
    const bool edit = canEditEffects();
    for (QWidget *part : std::as_const(editParts_)) part->setEnabled(edit);
    reset_->setEnabled(edit);
    QString note;
    if (!map_.isEmpty()) {
        if (!ready_) note = tr("Saved keyboard layout · read-only until the keyboard can be accessed.");
        else if (!access_.granted()) note = tr("Keyboard layout is read-only while lighting is locked.");
        else if (!unlock::Manager::instance().unlocked()) note = tr("Saved keyboard layout · unlock Centurion to edit key effects.");
    }
    layoutNote_->setText(note);
    layoutNote_->setVisible(!note.isEmpty());
    if (noteBalance_) noteBalance_->setVisible(!note.isEmpty());
    syncPreviewTimer();refreshBudget();
}

void LightingTab::showStatus(const QString &msg, const char *color) {
    const bool studio = theme::experimentalEnabled();
    theme::setLiveSheet(status_, [color, studio] {
        if (studio) return QStringLiteral("QLabel { color: %1; background: %2; border: 1px solid %3; border-radius: 13px; padding: 5px 16px; }")
            .arg(QLatin1String(color ? color : theme::FG), QLatin1String(theme::BG2), QLatin1String(color ? color : theme::BORDER));
        return color ? QStringLiteral("color: %1;").arg(color) : QString();
    });
    status_->setText(msg);
    if (studio) static_cast<KeyboardNote *>(status_)->pop();
    statusTimer_->start(color == theme::DANGER ? 15000 : 5000);
}

void LightingTab::showBanner(const QString &msg) {
    banner_->setText(msg);
    banner_->parentWidget()->setVisible(!msg.isEmpty());  // the callout frame
}

bool LightingTab::confirmDiscard() {
    if (!dirty()) return true;
    return QMessageBox::question(this, tr("Lighting"), tr("Discard the changes not applied to the keyboard yet?"),
                                 QMessageBox::Discard | QMessageBox::Cancel) == QMessageBox::Discard;
}

void LightingTab::reload(bool detectLayout) {
    if (busy_) return;
    setBusy(true);
    QJsonObject req{{"op", "state"}};
    if (editProfile_ >= MIN_PROFILE && editProfile_ != active_) req["profile"] = editProfile_;
    const bool requireKeyMap = detectLayout || map_.isEmpty() || !mapProduct_;
    if (!requireKeyMap) req["cached_keymap_product"] = mapProduct_;
    const auto session = access_.session();
    run(req, this, [this, session, requireKeyMap](const privileged::Result &r) {
        const bool replied = r.reached && r.json.value("ok").toBool();
        if (replied && applyState(r.json, requireKeyMap)) {
            showBanner({});
            readRetries_ = 0;
        } else {
            ready_ = false;
            if (replied) showBanner(tr("The controller did not return a valid keyboard layout."));
            else if (r.reached && r.json.value("denied").toBool())
                showBanner(tr("Administrator rights are required to read the keyboard controller."));
            else if (r.reached && r.json.contains("present") && !r.json.value("present").toBool())
                showBanner(tr("The Spectrum keyboard controller is not responding."));
            else showBanner(tr("Could not read the keyboard. %1").arg(r.message()));
        }
        setBusy(false);
        Q_EMIT stateChanged();
        if (ready_ || !access_.granted() || dirty()) return;
        if (access_.session() != session) { readRetries_ = 0; reload(); return; }
        // One answer that could not be used must not leave every lighting control grey until the next unlock.
        if (readRetries_ >= READ_RETRIES) return;
        ++readRetries_;
        QTimer::singleShot(READ_RETRY_MS, this, [this] { if (!ready_ && access_.granted() && !dirty()) reload(); });
    }, &access_);
}

bool LightingTab::applyState(const QJsonObject &j, bool requireKeyMap) {
    const int product = keyMapProduct(j.value("keymap_product"));
    if (j.contains("keymap")) {
        const auto layout = j.value("keymap").toObject();
        const KeyMap fresh = KeyMap::fromJson(layout);
        if (fresh.isEmpty()) return false;
        if (fresh != map_) {
            map_ = fresh;
            kb_->setKeyMap(map_);
        }
        mapProduct_ = product;
        if (const auto host = keyMapHost(); !host.isEmpty()) {
            const auto error = diagsrc::saveJson(keyMapCachePath(), {
                {"version", 1}, {"host", QString::fromLatin1(host)}, {"product", product}, {"keymap", layout}
            });
            if (!error.isEmpty()) showStatus(tr("Could not save the keyboard layout: %1").arg(error), theme::WARN);
        }
    } else if (requireKeyMap || !product || product != mapProduct_ || map_.isEmpty()) {
        return false;
    }
    active_ = j.value("active_profile").toInt(active_);
    editProfile_ = j.value("profile").toInt(active_);
    brightness_ = j.value("brightness").toInt();
    if (brightness_ > 0) lastOn_ = brightness_;
    logo_ = j.value("logo").toBool();
    loaded_.clear();
    for (const QJsonValue &v : j.value("effects").toArray()) loaded_ << fromJson(v.toObject());
    work_ = loaded_;
    resetEditHistory();
    ready_ = true;

    filling_ = true;
    if (profile_->findData(editProfile_) < 0)  // profile 0 exists on some firmware
        profile_->insertItem(0, tr("Profile %1").arg(editProfile_), editProfile_);
    profile_->setCurrentIndex(profile_->findData(editProfile_));
    if (!brightnessPending()) {
        bright_->setValue(brightness_);
        brightLabel_->setText(QString::number(brightness_));
    }
    if (!logoPending()) logoCheck_->setChecked(logo_);
    filling_ = false;
    refreshAll();
    return true;
}

bool LightingTab::operationActive() const {
    return busy_ || pendingSets_ > 0 || brightnessPending() || logoPending();
}

bool LightingTab::brightnessPending() const {
    return (brightDebounce_ && brightDebounce_->isActive()) || brightnessInFlight_ || queuedBrightness_ >= 0;
}

bool LightingTab::sendSet(const QJsonObject &fields, const QString &what, std::function<void()> done) {
    if (!ready_ || !access_.granted()) return false;
    QJsonObject req = fields;
    req["op"] = "set";
    ++pendingSets_;
    operations::notifyChanged();
    run(req, this, [this, fields, what, done](const privileged::Result &r) {
        --pendingSets_;
        operations::notifyChanged();
        if (r.ok()) {
            active_ = r.json.value("profile").toInt(active_);
            // What the keyboard confirmed, for the setting this request wrote: the rest of the reply can be older
            // than another request's.
            if (fields.contains("brightness")) brightness_ = r.json.value("brightness").toInt(brightness_);
            if (brightness_ > 0) lastOn_ = brightness_;
            if (fields.contains("logo")) logo_ = r.json.value("logo").toBool(logo_);
        }
        if (done) done();  // may send the queued brightness or logo choice
        filling_ = true;
        if (!brightnessPending()) bright_->setValue(brightness_);
        if (!logoPending()) logoCheck_->setChecked(logo_);
        filling_ = false;
        if (!r.ok()) {
            const QString error = tr("%1 failed: %2").arg(what, r.message());
            showStatus(error, theme::DANGER);
            if (!dirty()) reload();
            Q_EMIT stateChanged();  // back to what the keyboard has
            Q_EMIT failed(error);
            return;
        }
        showStatus(what + ".", theme::OK);
        Q_EMIT stateChanged();
    }, &access_);
    return true;
}

void LightingTab::activateProfile(int p) {
    if (!ready_ || busy_ || !access_.granted() || p < 0 || p > MAX_PROFILE) {
        profile_->setCurrentIndex(profile_->findData(editProfile_));
        return;
    }
    setBusy(true);
    run({{"op", "set"}, {"profile", p}}, this, [this, p](const privileged::Result &r) {
        if (!r.ok()) {
            setBusy(false);
            profile_->setCurrentIndex(profile_->findData(editProfile_));
            const QString error = tr("Switching profile failed: %1").arg(r.message());
            showStatus(error, theme::DANGER);
            Q_EMIT stateChanged();
            Q_EMIT failed(error);
            return;
        }
        active_ = editProfile_ = p;
        // The old profile's effects go now: if the read fails they must not stand under the new number or block a retry.
        loaded_.clear();
        work_.clear();
        resetEditHistory();
        refreshAll();
        profile_->setCurrentIndex(profile_->findData(p));
        showStatus(tr("Profile %1 active.").arg(p), theme::OK);
        busy_ = false;  // reload() takes over at once
        reload();  // loads that profile's effects (and emits stateChanged)
    }, &access_);
}

// One brightness write at a time; a choice made meanwhile replaces any earlier queued one and goes out
// when the write in flight answers, so a late reply never undoes the newest choice.
void LightingTab::setBrightness(int b) {
    b = std::clamp(b, 0, MAX_BRIGHTNESS);
    if (ready_ && access_.granted()) brightDebounce_->stop();  // an older slider choice must not follow this one
    if (brightnessInFlight_) {
        if (ready_ && access_.granted()) queuedBrightness_ = b;
        operations::notifyChanged();
        Q_EMIT stateChanged();
        return;
    }
    brightnessInFlight_ = true;
    writingBrightness_ = b;
    const bool sent = sendSet({{"brightness", b}}, b ? tr("Brightness %1").arg(b) : tr("Lights off"), [this] {
        brightnessInFlight_ = false;
        if (queuedBrightness_ >= 0) setBrightness(std::exchange(queuedBrightness_, -1));
    });
    if (!sent) brightnessInFlight_ = false;
    else Q_EMIT stateChanged();
}

// Like the brightness: one write at a time, then the newest choice made meanwhile.
void LightingTab::setLogo(bool on) {
    if (logoInFlight_) {
        if (ready_ && access_.granted()) queuedLogo_ = on;
        operations::notifyChanged();
        return;
    }
    logoInFlight_ = true;
    const bool sent = sendSet({{"logo", on}}, on ? tr("Logo on") : tr("Logo off"), [this] {
        logoInFlight_ = false;
        if (const auto next = std::exchange(queuedLogo_, std::nullopt)) setLogo(*next);
    });
    if (!sent) logoInFlight_ = false;
}

void LightingTab::setLightsOn(bool on) { setBrightness(on ? std::max(1, lastOn_) : 0); }

void LightingTab::write() {
    if (!canEditEffects() || !dirty() || !draftFits()) return;
    const int p = editProfile_;
    QJsonArray fx;
    for (const Effect &e : work_) fx.append(toJson(e));
    setBusy(true);
    const QList<Effect> sent = work_;
    run({{"op", "write"}, {"profile", p}, {"effects", fx}, {"activate", true}}, this, [this, p, sent](const privileged::Result &r) {
        setBusy(false);
        if (!r.ok() && r.json.value("written").toBool()) { writePartial(p, sent, r.message()); return; }
        if (!r.ok()) { showStatus(tr("Writing the profile failed: %1").arg(r.message()), theme::DANGER); return; }
        loaded_ = sent;
        resetEditHistory();
        active_ = p;
        showStatus(tr("Profile %1 sent (%2 / %3 bytes); independent readback not verified.").arg(p).arg(r.json.value("bytes").toInt()).arg(REPORT_LEN), theme::OK);
        refreshAll();
        Q_EMIT stateChanged();
    }, &access_);
}

// The effects are stored but the keyboard did not switch to the profile: keep the draft as applied,
// try only the switch once more, and read the profile back from the keyboard (activateProfile reloads).
void LightingTab::writePartial(int p, const QList<Effect> &sent, const QString &error) {
    loaded_ = sent;
    work_ = sent;
    resetEditHistory();
    refreshAll();
    showStatus(tr("Profile %1 written; switching to it failed (%2). Trying the switch again…").arg(p).arg(error), theme::WARN);
    activateProfile(p);
}

void LightingTab::factoryReset() {
    if (!canEditEffects()) return;
    const int p = editProfile_;
    if (QMessageBox::warning(this, tr("Lighting"), tr("Put profile %1 back to its factory effects?").arg(p),
                             QMessageBox::Reset | QMessageBox::Cancel) != QMessageBox::Reset || !canEditEffects())
        return;
    setBusy(true);
    run({{"op", "reset"}, {"profile", p}}, this, [this, p](const privileged::Result &r) {
        setBusy(false);
        if (!r.ok()) { showStatus(tr("Reset failed: %1").arg(r.message()), theme::DANGER); return; }
        loaded_.clear();
        work_.clear();  // so reload() does not ask to discard
        resetEditHistory();
        showStatus(tr("Profile %1 reset to factory defaults.").arg(p), theme::OK);
        reload();
    }, &access_);
}

// ── editing ─────────────────────────────────────────────────────────────────

void LightingTab::moveKeys(const QSet<int> &keys, int into) {
    for (int i = 0; i < work_.size(); ++i) {
        if (i == into) continue;
        Effect &e = work_[i];
        if (e.allKeys()) {  // audio/Aurora "all lights": expand so single keys can leave it
            if (!needsHost(e.type)) e.keys = map_.unique();
            else continue;
        }
        e.keys.removeIf([&](int k) { return keys.contains(k); });
    }
    if (into >= 0) {
        QList<int> &k = work_[into].keys;
        if (work_[into].allKeys()) k.clear();
        for (int code : map_.unique())  // physical order, not click order
            if (keys.contains(code) && !k.contains(code)) k << code;
    }
    const Effect *keep = into >= 0 ? &work_[into] : nullptr;
    const Effect kept = keep ? *keep : Effect{};
    work_.removeIf([](const Effect &e) { return e.keys.isEmpty(); });
    if (keep) for (int i = 0; i < work_.size(); ++i) if (work_[i] == kept) { list_->setCurrentRow(i); break; }
}

void LightingTab::paintSelection(const QColor &c) {
    if (kb_->selection().isEmpty()) { showStatus(tr("Select some keys first.")); return; }
    int into = -1;
    for (int i = 0; i < work_.size(); ++i)
        if (work_[i].type == Static && work_[i].colorMode == ColorList && work_[i].colors == QList<QColor>{c}) { into = i; break; }
    if (into < 0) {
        if (work_.size() >= MAX_EFFECTS) { showStatus(tr("Too many effects in one profile.")); return; }
        work_.append(Effect{Static, 0, 0, 0, ColorList, {c}, {}});
        into = int(work_.size()) - 1;
    }
    // An effect on all lights keeps every other key too (moveKeys would narrow it to the selection).
    if (work_[into].allKeys()) work_[into].keys = map_.unique();
    moveKeys(kb_->selection(), into);
    refreshAll();
}

void LightingTab::addEffect() {
    if (work_.size() >= MAX_EFFECTS) { showStatus(tr("Too many effects in one profile.")); return; }
    QSet<int> keys = kb_->selection();
    if (keys.isEmpty()) keys = zoneKeys(Zone::Keyboard);
    work_.append(Effect{RainbowWave, 2, 4, 0, NoColors, {}, {}});
    moveKeys(keys, int(work_.size()) - 1);
    refreshAll();
    list_->setCurrentRow(int(work_.size()) - 1);
}

void LightingTab::removeEffect() {
    const int i = current();
    if (i < 0) return;
    work_.removeAt(i);
    refreshAll();
    list_->setCurrentRow(std::min(i, int(work_.size()) - 1));
}

void LightingTab::shiftEffect(int d) {
    const int i = current(), j = i + d;
    if (i < 0 || j < 0 || j >= work_.size()) return;
    work_.swapItemsAt(i, j);
    refreshAll();
    list_->setCurrentRow(j);
}

void LightingTab::editCurrent(const std::function<void(Effect &)> &f) {
    const int i = current();
    if (i < 0 || filling_) return;
    f(work_[i]);
    refreshAll();
}

// The profile may be read again while the dialog is open (Fn+Space, a scene step), so the effect it was opened for can be gone.
void LightingTab::pickEffectColor(const QColor &initial, const std::function<void(Effect &, const QColor &)> &f) {
    const int i = current();
    if (i < 0) return;
    const Effect before = work_[i];
    const QColor picked = QColorDialog::getColor(initial, this, tr("Effect colour"));
    if (!picked.isValid()) return;
    if (!canEditEffects()) {
        showStatus(tr("The effects can no longer be edited; the colour was not used."), theme::WARN);
        return;
    }
    if (current() != i || work_[i] != before) {
        showStatus(tr("The effect changed while the colour was being chosen; the colour was not used."), theme::WARN);
        return;
    }
    editCurrent([&](Effect &e) { f(e, picked); });
}

void LightingTab::resetEditHistory() {
    editHistory_.clear();
    editHistory_.append(work_);
    editHistoryPos_ = 0;
}

void LightingTab::stepEditHistory(int delta) {
    const int next = editHistoryPos_ + delta;
    if (!ready_ || busy_ || next < 0 || next >= editHistory_.size()) return;
    editHistoryPos_ = next;
    work_ = editHistory_.at(next);
    refreshAll();  // no helper call: the profile is written only by Apply
}

void LightingTab::refreshAll() {
    if (editHistoryPos_ < 0) resetEditHistory();
    else if (editHistory_.at(editHistoryPos_) != work_) {
        editHistory_ = editHistory_.mid(0, editHistoryPos_ + 1);
        editHistory_.append(work_);
        if (editHistory_.size() > 32) editHistory_.removeFirst();
        editHistoryPos_ = int(editHistory_.size()) - 1;
    }
    refreshList();
    refreshEditor();
    syncPreviewTimer();
    refreshPreview();
    refreshBudget();
}

void LightingTab::refreshList() {
    filling_ = true;
    const int keep = list_->currentRow();
    list_->clear();
    int step=0;
    for (const Effect &e : work_) {
        ++step;
        const QString keys = e.allKeys() ? tr("all lights") : tr("%1 lights").arg(e.keys.size());
        auto *it = new QListWidgetItem(swatch(e, theme::experimentalEnabled() ? 30 : 14), QStringLiteral("%1. ").arg(step) + typeName(e.type) + (theme::experimentalEnabled() ? QStringLiteral("\n") : QStringLiteral("  ·  ")) + keys);
        QStringList details;
        if(hasSpeed(e.type))details<<tr("Speed: %1").arg(e.speed);
        if(hasDirection(e.type))details<<tr("Direction code: %1").arg(e.direction);
        if(hasClockwise(e.type))details<<tr("Rotation code: %1").arg(e.clockwise);
        if(e.colorMode==ColorList)details<<tr("Colors: %1").arg(e.colors.size());
        if(needsHost(e.type))details<<tr("Host effect — kept unchanged; software animation unavailable.");
        else if(e.type==Ripple||e.type==TypeLighting)details<<tr("Lights up when you press a key; the animation makes up some typing.");
        if(!details.isEmpty())it->setToolTip(details.join(QLatin1Char('\n')));
        list_->addItem(it);
    }
    list_->setCurrentRow(std::clamp(keep, work_.isEmpty() ? -1 : 0, int(work_.size()) - 1));
    filling_ = false;
}

void LightingTab::rebuildColorChips() {
    while (QLayoutItem *it = chips_->takeAt(0)) {
        delete it->widget();
        delete it;
    }
    const int i = current();
    if (i < 0) return;
    const Effect &e = work_[i];
    if (e.colorMode != ColorList) return;
    const bool studio = theme::experimentalEnabled();
    const auto round = [](QToolButton *b, const QPixmap &face) {
        b->setObjectName(QStringLiteral("paintSwatch"));
        b->setFixedSize(34, 32);
        b->setIconSize({22, 22});
        if (!face.isNull()) b->setIcon(QIcon(face));
    };
    for (int c = 0; c < e.colors.size(); ++c) {
        auto *b = new QToolButton;
        if (studio) round(b, LightingPages::colorDisc(e.colors[c]));
        else {
            b->setFixedSize(26, 22);
            QPixmap pm(18, 12);
            pm.fill(e.colors[c]);
            b->setIcon(QIcon(pm));
        }
        b->setToolTip(e.colors[c].name() + (multiColor(e.type) ? tr("  — click to change, right-click to remove") : tr("  — click to change")));
        b->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(b, &QToolButton::clicked, this, [this, c] {
            const int i = current();
            if (i < 0 || c >= work_[i].colors.size()) return;
            pickEffectColor(work_[i].colors[c], [c](Effect &e, const QColor &n) { e.colors[c] = n; });
        });
        connect(b, &QToolButton::customContextMenuRequested, this, [this, c] {
            editCurrent([&](Effect &e) { if (e.colors.size() > 1 && c < e.colors.size()) e.colors.removeAt(c); });
        });
        chips_->addWidget(b);
    }
    if (multiColor(e.type) && e.colors.size() < MAX_COLORS) {
        auto *add = new QToolButton;
        add->setText("+");
        if (studio) round(add, {});
        else add->setFixedSize(26, 22);
        add->setToolTip(tr("Add a colour"));
        connect(add, &QToolButton::clicked, this, [this] {
            pickEffectColor(paint_, [](Effect &e, const QColor &n) { e.colors << n; });
        });
        chips_->addWidget(add);
    }
    chips_->addStretch(1);
}

void LightingTab::refreshEditor() {
    const int i = current();
    const bool has = i >= 0;
    const bool editable = has && !needsHost(work_[i].type);
    editor_->setEnabled(editable && ready_);
    filling_ = true;
    if (has) {
        const Effect &e = work_[i];
        int ti = type_->findData(e.type);
        if (ti < 0) {  // audio/Aurora/unknown: shown, not selectable
            type_->addItem(typeName(e.type), e.type);
            ti = type_->count() - 1;
        }
        type_->setCurrentIndex(ti);
        speed_->setCurrentIndex(std::max(0, speed_->findData(e.speed)));
        dir_->setCurrentIndex(std::max(0, dir_->findData(e.direction)));
        cw_->setCurrentIndex(std::max(0, cw_->findData(e.clockwise)));
        random_->setChecked(e.colorMode == RandomColors);
        speedRow_->setVisible(hasSpeed(e.type));
        dirRow_->setVisible(hasDirection(e.type));
        cwRow_->setVisible(hasClockwise(e.type));
        colorRow_->setVisible(hasColorMode(e.type));
        keysLabel_->setText(e.allKeys() ? tr("All lights") : tr("%1 lights").arg(e.keys.size()));
        editor_->setTitle(tr("Effect %1").arg(i + 1));
    } else {
        keysLabel_->clear();
        editor_->setTitle(tr("Effect"));
    }
    // Drop stale non-editable entries appended for a previous selection.
    for (int t = type_->count() - 1; t >= 0; --t)
        if (!editableTypes().contains(type_->itemData(t).toInt()) && t != type_->currentIndex()) type_->removeItem(t);
    filling_ = false;
    rebuildColorChips();
}

void LightingTab::refreshPreview() {
    QHash<int, QColor> colors;
    QSet<int> animated;
    const QList<int> order = map_.unique();
    QHash<int,int> ranks;
    for(int i=0;i<order.size();++i)ranks.insert(order[i],i);
    const bool animate=previewTimer_ && previewTimer_->isActive();
    const auto places=animate ? kb_->positions() : QHash<int,QPointF>();
    const double time=animate?previewClock_.elapsed()/1000.:0.;
    for (const Effect &e : work_) {
        const QList<int> keys = e.allKeys() ? order : e.keys;
        const bool moving=animate && lightingpreview::animated(e.type);
        for (int n = 0; n < keys.size(); ++n) {
            const int k = keys[n];
            if(!ranks.contains(k))continue;
            QColor c;
            const double position=double(ranks.value(k))/std::max<qsizetype>(1,order.size());
            if(moving){
                const QPointF at=places.value(k,QPointF(.5,.5));
                const auto frame=lightingpreview::frame(e.type,e.speed,e.direction,e.clockwise,time,at.x(),at.y(),std::size_t(e.colors.size()));
                if(e.colorMode==ColorList&&!e.colors.isEmpty()){
                    const QColor from=e.colors.at(qsizetype(frame.color)),to=e.colors.at(qsizetype(frame.next));
                    const auto between=[&](float a,float b){return float(std::lerp(double(a),double(b),frame.blend));};
                    c=QColor::fromRgbF(between(from.redF(),to.redF()),between(from.greenF(),to.greenF()),between(from.blueF(),to.blueF()));
                }
                else c=QColor::fromHsvF(frame.hue,.75,.92);
                // In whole steps: a key that looks the same as in the frame before is not painted again.
                if(c.isValid())c=QColor::fromRgb(qRound(c.redF()*frame.brightness*255),qRound(c.greenF()*frame.brightness*255),qRound(c.blueF()*frame.brightness*255));
            } else if (e.colorMode == ColorList && !e.colors.isEmpty()) c = e.colors[n % std::max<qsizetype>(1, e.type == Static ? 1 : e.colors.size())];
            else c = QColor::fromHsv(int(position*360.)%360,190,235);
            if(!c.isValid())c=Qt::black;
            colors.insert(k, c);  // later effects draw over earlier ones
            if (e.type != Static && !moving) animated.insert(k); else animated.remove(k);  // the mark is for keys that stand still here
        }
    }
    kb_->setPreview(colors, animated);
}

bool LightingTab::draftFits() const {
    if(work_.size()>MAX_EFFECTS)return false;
    for(const auto &e:work_){
        // Mirror the helper's structural limits, including preserved host effects.
        if(e.type<1||e.type>13||e.speed<0||e.speed>3||e.direction<0||e.direction>4||e.clockwise<0||e.clockwise>2||e.colorMode<0||e.colorMode>2||e.colors.size()>32||e.keys.isEmpty()||e.keys.size()>255)return false;
        for(const auto &c:e.colors)if(!c.isValid())return false;
        for(int key:e.keys)if(key<1||key>65535)return false;
    }
    return encodedLen(work_)<=REPORT_LEN;
}

void LightingTab::refreshBudget() {
    const int used = encodedLen(work_);
    const bool fits = draftFits();
    budget_->setText(tr("%1 / %2 bytes · %3 effect(s)%4").arg(used).arg(REPORT_LEN).arg(work_.size())
                         .arg(dirty() ? tr(" · not applied") : QString()));
    theme::setLiveSheet(budget_, [fits] { return fits ? QString() : QStringLiteral("color: %1;").arg(theme::DANGER); });
    if (memory_) {
        budget_->setText(tr("%1 of %2 bytes").arg(used).arg(REPORT_LEN) + QLatin1Char('\n') + (dirty() ? tr("Not applied yet") : tr("As on the keyboard")));
        memory_->setInk(fits ? theme::ACCENT : theme::DANGER);
        memory_->setValue(std::min(1.0, double(used) / REPORT_LEN), QStringLiteral("%1%").arg(qRound(100.0 * used / REPORT_LEN)));
    }
    budget_->setToolTip(!fits?tr("Draft exceeds controller capacity or contains invalid effect fields."):tr("Draft report size; Apply sends the effect list to the controller."));
    const bool edit = canEditEffects();
    apply_->setEnabled(edit && dirty() && fits);
    fit_->setEnabled(edit && used > REPORT_LEN);
    revert_->setEnabled(edit && dirty());
    undo_->setEnabled(edit && editHistoryPos_ > 0);
    redo_->setEnabled(edit && editHistoryPos_ + 1 < editHistory_.size());
}

void LightingTab::fitToReport() {
    if (!canEditEffects()) return;
    const auto draft = work_;
    const int profile = editProfile_;
    const auto p = lightingfit::plan(draft);
    if (p.bytesSaved <= 0) {
        showStatus(tr("No static effects can be merged safely; remove an effect or some keys instead."), theme::WARN);
        return;
    }
    const auto legends = kblayout::legends(kblayout::forMap(map_));
    const auto keyName = [&legends](int code) { const QString l = legends.value(code, keyLabel(code)); return l.isEmpty() ? QStringLiteral("0x%1").arg(code, 0, 16) : l; };
    if (p.changedKeys.isEmpty()) {  // same-colour merges only: the keyboard looks the same
        work_ = p.effects;
        refreshAll();
        showStatus(tr("Merged same-colour effects: %1 bytes saved, nothing changes on the keyboard.%2")
                       .arg(p.bytesSaved).arg(p.fits ? QString() : tr(" Still too large.")), p.fits ? theme::OK : theme::WARN);
        return;
    }
    QStringList rows;
    for (const auto &s : p.steps) {
        if (!s.from.isValid()) rows << tr("<li>Same-colour effects merged: %1 bytes, no visible change</li>").arg(s.bytes);
        else rows << tr("<li><span style='background:%1'>&nbsp;&nbsp;&nbsp;</span> %1 → <span style='background:%2'>&nbsp;&nbsp;&nbsp;</span> %2: "
                        "%3 key(s), %4 bytes</li>").arg(s.from.name(), s.into.name()).arg(s.keys).arg(s.bytes);
    }
    QStringList names;
    for (int code : p.changedKeys) names << keyName(code).toHtmlEscaped();
    const QString verdict = p.fits ? tr("The profile then takes %1 of %2 bytes.").arg(encodedLen(p.effects)).arg(REPORT_LEN)
                                   : tr("Even then it takes %1 of %2 bytes: remove an effect or some keys as well.")
                                         .arg(encodedLen(p.effects)).arg(REPORT_LEN);
    QMessageBox box(QMessageBox::Question, tr("Fit to 960 bytes"),
                    tr("Same-colour merges are not enough. Merging the closest colours saves %1 bytes:<ul>%2</ul>"
                       "Keys that change colour (%3): %4<br><br>%5<br>Only the draft changes; Undo takes it back.")
                        .arg(p.bytesSaved).arg(rows.join(QString())).arg(names.size()).arg(names.join(QStringLiteral(", "))).arg(verdict),
                    QMessageBox::Apply | QMessageBox::Cancel, this);
    box.setTextFormat(Qt::RichText);
    if (box.exec() != QMessageBox::Apply || !canEditEffects()) return;
    if (editProfile_ != profile || work_ != draft) {
        showStatus(tr("The profile changed while the merge was waiting for confirmation; nothing was merged."), theme::WARN);
        return;
    }
    work_ = p.effects;
    refreshAll();
    kb_->setSelection(QSet<int>(p.changedKeys.cbegin(), p.changedKeys.cend()));  // show what changed
    showStatus(tr("Merged colours: %1 bytes saved, %2 key(s) changed colour.").arg(p.bytesSaved).arg(p.changedKeys.size()),
               p.fits ? theme::OK : theme::WARN);
}

void LightingTab::showZone4Preview() {
    using namespace spectrumzone4;
    int dropped = 0;
    for (const auto &e : work_) if (e.type != lighting::Static || e.colorMode != lighting::ColorList || e.colors.isEmpty()) ++dropped;
    std::vector<Key> keys;
    const int cols = std::max(1, map_.cols);
    std::vector<Span> spans;
    for (const auto &span : map_.spans())
        if (map_.zoneOf(span.code) == lighting::Zone::Keyboard) spans.push_back({span.code, span.col, span.width});
    for (const auto &[code, column] : keyCentres(spans, cols)) {  // a key over two rows counts once
        std::optional<Rgb> color;
        for (const auto &e : work_)  // later effects paint over earlier ones, as on the keyboard
            if (e.type == lighting::Static && e.colorMode == lighting::ColorList && !e.colors.isEmpty()
                && (e.allKeys() || e.keys.contains(code)))
                color = Rgb{e.colors.first().red(), e.colors.first().green(), e.colors.first().blue()};
        keys.push_back({column, color});
    }
    const auto r = convert(keys, dropped);
    QStringList cells, hex;
    for (int i = 0; i < 4; ++i) {
        const QString name = r.zones[i] ? QColor(r.zones[i]->r, r.zones[i]->g, r.zones[i]->b).name() : QString();
        hex << (name.isEmpty() ? QStringLiteral("-") : name);
        cells << (name.isEmpty() ? tr("<td>Zone %1<br>(no static colour)</td>").arg(i + 1)
                                 : tr("<td style='background:%1;padding:12px'>&nbsp;</td><td>Zone %2<br>%1</td>").arg(name).arg(i + 1));
    }
    QMessageBox box(this);
    box.setWindowTitle(tr("4-zone preview"));
    box.setText(QStringLiteral("<table><tr>%1</tr></table><br>").arg(cells.join(QString()))
                + tr("%1 keys coloured, %2 keys without a static colour, %3 effect(s) that a 4-zone keyboard cannot show.")
                      .arg(r.keysUsed).arg(r.keysWithoutColor).arg(r.effectsDropped));
    auto *copy = box.addButton(tr("Copy colours"), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Close);
    box.exec();
    if (box.clickedButton() == copy) QGuiApplication::clipboard()->setText(hex.join(QLatin1Char(' ')));
}
