#include "knobrow.h"

#include "dials.h"
#include "glyphs.h"
#include "theme.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QStyle>
#include <QToolTip>
#include <QVBoxLayout>

using effectwords::Verdict;

namespace knobs {

static QString tr(const char *text) { return QCoreApplication::translate("knobs", text); }

static bool sameEffects(const effectwords::Effects &a, const effectwords::Effects &b) {
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].has_value() != b[i].has_value() || (a[i] && (a[i]->mean != b[i]->mean || a[i]->sd != b[i]->sd))) return false;
    return true;
}
bool Known::operator==(const Known &o) const {
    for (std::size_t i = 0; i < guess.size(); ++i)
        if (guess[i].has_value() != o.guess[i].has_value() || (guess[i] && guess[i]->arrows != o.guess[i]->arrows)) return false;
    return kind == o.kind && sameEffects(effects, o.effects);
}
bool Face::operator==(const Face &o) const {
    return title == o.title && brief == o.brief && advice == o.advice && stock == o.stock && stockInk == o.stockInk && live == o.live && caution == o.caution && staged == o.staged
        && chosen == o.chosen && undo == o.undo && dim == o.dim && known == o.known;
}

void paintVerdict(QPainter &p, const QRectF &cell, const std::optional<Verdict> &v, bool chip, bool guess) {
    const QPointF c = cell.center();
    if (!v || v->unclear) {
        p.setPen(dials::alpha(dials::token(theme::MUTED), v ? 0.9 : 0.5));
        p.drawText(cell, Qt::AlignCenter, v ? QStringLiteral("?") : QStringLiteral("–"));
        return;
    }
    if (!v->arrows) {
        p.setPen(Qt::NoPen);
        p.setBrush(dials::alpha(dials::token(theme::MUTED), 0.6));
        p.drawEllipse(c, 2.2, 2.2);
        p.setBrush(Qt::NoBrush);
        return;
    }
    const QColor ink = dials::token(v->arrows > 0 ? theme::OK : theme::WARN);
    if (chip) {
        const double w = std::min(44.0, cell.width() - 6);  // neighbours keep a gap
        const QRectF pill(c.x() - w / 2, c.y() - 10, w, 20);
        p.setPen(QPen(dials::alpha(ink, guess ? 0.55 : 0.38), 1, guess ? Qt::DashLine : Qt::SolidLine));
        p.setBrush(guess ? QBrush(Qt::NoBrush) : QBrush(dials::alpha(ink, 0.13)));
        p.drawRoundedRect(pill, 10, 10);
        p.setBrush(Qt::NoBrush);
    }
    p.setPen(QPen(ink, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const int count = std::abs(v->arrows);
    const double rise = v->arrows > 0 ? 2.5 : -2.5;
    for (int i = 0; i < count; ++i) {
        const double x = c.x() + (i - (count - 1) / 2.0) * 9;
        p.drawPolyline(QPolygonF({{x - 3.5, c.y() + rise}, {x, c.y() - rise}, {x + 3.5, c.y() + rise}}));
    }
}

void paintKnown(QPainter &p, const QRectF &area, const Known &known, bool chip) {
    if (known.kind == Known::NoCalibration) return;
    if (known.kind == Known::Estimated) {
        for (int i = 0; i < 4; ++i) paintVerdict(p, QRectF(area.x() + i * area.width() / 4, area.y(), area.width() / 4, area.height()), known.guess[std::size_t(i)], chip, true);
        return;
    }
    if (known.kind != Known::Measured) {
        p.setPen(dials::token(theme::MUTED));
        p.drawText(area, Qt::AlignCenter, p.fontMetrics().elidedText(known.kind == Known::Grouped ? tr("Measured as a group") : tr("Not measured"), Qt::ElideRight, int(area.width())));
        return;
    }
    const double w = area.width() / 4;
    for (int i = 0; i < 4; ++i) {
        const auto &e = known.effects[std::size_t(i)];
        paintVerdict(p, QRectF(area.x() + i * w, area.y(), w, area.height()), e ? std::optional(effectwords::judge(*e, effectwords::KNOB)) : std::nullopt, chip);
    }
}

QString spoken(const Known &known) {
    if (known.kind == Known::NoCalibration) return {};
    if (known.kind == Known::Grouped) return tr("Measured as a group");
    if (known.kind == Known::NotMeasured) return tr("Not measured");
    QStringList parts;
    if (known.kind == Known::Estimated) {
        for (int i = 0; i < 4; ++i) if (const auto &v = known.guess[std::size_t(i)]) parts << effectwords::objective(i) + QStringLiteral(": ") + effectwords::word(*v);
        return tr("Estimate") + QStringLiteral(": ") + parts.join(QStringLiteral(", "));
    }
    for (int i = 0; i < 4; ++i)
        if (const auto &e = known.effects[std::size_t(i)]) parts << effectwords::objective(i) + QStringLiteral(": ") + effectwords::word(effectwords::judge(*e, effectwords::KNOB));
    return parts.join(QStringLiteral(", "));
}

Columns Columns::setting(int width, Kind kind) {
    Columns c;
    if (kind == Option) { c.stock = width >= 560 ? 120 : 0; c.value = c.editor = 40; return c; }
    if (kind == Launch) { c.value = c.editor = width >= 780 ? 300 : width >= 560 ? 220 : 170; return c; }
    if (width >= 1200) { const int more = std::min(180, (width - 1200) / 3); c.stock = 160; c.value = 362 + more; c.editor = 202 + more; c.effects = EFFECTS; c.undo = 48; }
    else if (width >= 1000) { c.stock = 116; c.value = 300; c.editor = 202; c.effects = EFFECTS; c.undo = 48; }
    else if (width >= 780) { c.stock = 84; c.value = 190; c.editor = 156; c.effects = 216; c.undo = 46; }
    else { c.value = 200; c.editor = 150; c.effects = width >= 600 ? 180 : 0; c.undo = c.effects ? 46 : 36; }
    return c;
}

Columns Columns::change_(int width, bool switches, bool tags) {
    Columns c;
    c.take = switches ? 40 : 0;
    c.cells = width >= 1000 ? EFFECTS : width >= 760 ? 216 : width >= 560 ? 180 : 0;
    c.tag = tags && width >= 640 ? 90 : 0;
    const int rest = width - 2 * PAD - c.take - c.cells - c.tag;
    c.why = rest >= 680 ? rest * 37 / 100 : 0;
    c.change = std::min(250, (rest - c.why) * 43 / 100);
    c.title = rest - c.why - c.change;
    return c;
}

int rowHeight(const QWidget *w) { return std::max(48, 2 * w->fontMetrics().height() + 14); }

static QFont strongFont(const QWidget *w) { QFont f = w->font(); f.setWeight(QFont::DemiBold); return f; }
QFont smallFont(const QWidget *w) { QFont f = w->font(); if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * 0.89); return f; }

/// The ground of a row: a wash when it holds a change or lies under the pointer, a frame when it is the chosen one.
static void paintGround(QPainter &p, const QRect &rect, bool staged, bool hovered, bool chosen, bool focused) {
    const QRectF box = QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5);
    if (staged || hovered) {
        p.setPen(Qt::NoPen);
        p.setBrush(dials::alpha(dials::token(theme::ACCENT), staged ? 0.13 : 0.05));
        p.drawRoundedRect(box, 11, 11);
    } else if (!chosen) {
        p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.07), 1));
        p.drawLine(QPointF(0, rect.height() - 0.5), QPointF(rect.width(), rect.height() - 0.5));
    }
    if (chosen || focused) {
        p.setPen(QPen(focused ? dials::alpha(dials::token(theme::ACCENT), 0.8) : dials::alpha(dials::token(theme::FG), 0.28), 1));
        p.setBrush(chosen && !staged ? QBrush(dials::alpha(dials::token(theme::FG), 0.05)) : QBrush(Qt::NoBrush));
        p.drawRoundedRect(box, 11, 11);
    }
    p.setBrush(Qt::NoBrush);
}

static void paintPill(QPainter &p, const QRectF &cell, const QString &text, const QColor &ink, bool left, double least = 0) {
    const double w = std::max(least, p.fontMetrics().horizontalAdvance(text) + 18.0), h = p.fontMetrics().height() + 5;
    const QRectF pill(left ? cell.x() : cell.center().x() - w / 2, cell.center().y() - h / 2, std::min(w, cell.width()), h);
    p.setPen(Qt::NoPen);
    p.setBrush(dials::alpha(ink, 0.15));
    p.drawRoundedRect(pill, h / 2, h / 2);
    p.setBrush(Qt::NoBrush);
    p.setPen(ink);
    p.drawText(pill, Qt::AlignCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, int(pill.width()) - 10));
}

// ── a setting ───────────────────────────────────────────────────────────────

Row::Row(QWidget *editor, QWidget *parent, Columns::Kind kind) : QWidget(parent), editor_(editor), undo_(new QPushButton(this)), kind_(kind) {
    setFixedHeight(rowHeight(this));
    setAttribute(Qt::WA_Hover);
    editor_->setParent(this);
    editor_->setFocusPolicy(Qt::StrongFocus);
    editor_->installEventFilter(this);
    for (QWidget *inner : editor_->findChildren<QWidget *>()) inner->installEventFilter(this);
    // The column decides the width. A drop-down that follows its content makes itself narrower a moment after every new list.
    if (auto *combo = qobject_cast<QComboBox *>(editor_)) combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    editor_->setMinimumWidth(0);
    editor_->setMaximumWidth(QWIDGETSIZE_MAX);
    undo_->setObjectName(QStringLiteral("knobUndo"));
    undo_->setIcon(glyphs::icon(QStringLiteral("undo")));
    undo_->setFlat(true);
    undo_->setCursor(Qt::PointingHandCursor);
    undo_->hide();
    connect(undo_, &QPushButton::clicked, this, [this] { Q_EMIT picked(false); Q_EMIT undoPressed(); });
}

void Row::setFace(const Face &face) {
    if (face == face_) return;
    face_ = face;
    // The key goes while it has the focus: the editor beside it takes it, not some other row the list would scroll to.
    if (!face_.undo && undo_->hasFocus()) editor_->setFocus(Qt::OtherFocusReason);
    undo_->setVisible(face_.undo);
    const QString what = face_.staged ? tr("Take the waiting change back") : tr("Put the stock value in the editor");
    undo_->setToolTip(what);
    undo_->setAccessibleName(face_.title + QStringLiteral(": ") + what);
    QStringList said{face_.title};
    if (const auto *combo = qobject_cast<QComboBox *>(editor_)) said << combo->currentText();
    if (face_.staged) said << tr("waiting");
    if (const QString effects = spoken(face_.known); !effects.isEmpty()) said << effects;
    editor_->setAccessibleName(said.join(QStringLiteral(", ")));
    editor_->setAccessibleDescription(face_.brief);
    if (editor_->property("staged").toBool() != face_.staged) {
        editor_->setProperty("staged", face_.staged);
        editor_->style()->unpolish(editor_);
        editor_->style()->polish(editor_);
    }
    update();
}

void Row::setChosen(bool on) {
    if (face_.chosen == on) return;
    face_.chosen = on;
    update();
}

void Row::place() {
    // The way back stands beside the value it changes; the effects end where they end in the other lists.
    const Columns c = Columns::setting(width(), kind_);
    const int effects = width() - PAD - c.effects;
    editor_->setGeometry(effects - c.undo - c.editor, (height() - theme::CONTROL_H) / 2, c.editor, theme::CONTROL_H);
    undo_->setGeometry(effects - c.undo + 6, (height() - 30) / 2, 30, 30);
}
void Row::resizeEvent(QResizeEvent *) { place(); }
void Row::mousePressEvent(QMouseEvent *e) { if (e->button() == Qt::LeftButton) Q_EMIT picked(true); }

bool Row::eventFilter(QObject *watched, QEvent *e) {
    // The wheel scrolls the list; it turns a value only in the editor that has the focus.
    if (e->type() == QEvent::Wheel && !editor_->hasFocus() && !(editor_->focusProxy() && editor_->focusProxy()->hasFocus())) {
        e->ignore();
        QCoreApplication::sendEvent(this, e);
        return true;
    }
    if (e->type() == QEvent::FocusIn) Q_EMIT picked(false);
    return QWidget::eventFilter(watched, e);
}

bool Row::event(QEvent *e) {
    if (e->type() == QEvent::ToolTip) {
        const Columns c = Columns::setting(width(), kind_);
        const int x = static_cast<QHelpEvent *>(e)->pos().x(), effects = width() - PAD - c.effects;
        QString text;
        if (c.effects && x >= effects) text = spoken(face_.known);
        else if (kind_ != Columns::Tuning || x < effects - c.undo - c.value - c.stock) text = face_.title + QLatin1Char('\n') + face_.brief + (face_.advice.isEmpty() ? QString() : QStringLiteral("\n\n") + face_.advice);
        else text = tr("Stock: %1\nNow: %2").arg(face_.stock.isEmpty() ? tr("unknown") : face_.stock, face_.live.isEmpty() ? tr("unknown") : face_.live);
        QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), text, this);
        return true;
    }
    if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) { setFixedHeight(rowHeight(this)); place(); }
    return QWidget::event(e);
}

void Row::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    paintGround(p, rect(), face_.staged, underMouse(), face_.chosen, false);
    if (face_.dim) p.setOpacity(0.55);
    const Columns c = Columns::setting(width(), kind_);
    const double effectX = width() - PAD - c.effects, editorX = effectX - c.undo - c.editor, valueX = effectX - c.undo - c.value, stockX = valueX - c.stock;
    const QFont strong = strongFont(this), small = smallFont(this);
    const QFontMetricsF fm(font());
    const QString live = face_.live.isEmpty() ? QStringLiteral("?") : face_.live;
    const double arrowed = fm.horizontalAdvance(live + QStringLiteral(" →")) + 4;  // the running value of a changed row matters more than the stock value
    // In a narrow list the running value of a changed row takes the end of the text's place instead of being cut to a digit.
    const double borrowed = face_.staged && !c.stock ? std::clamp(arrowed - (editorX - valueX - 8), 0.0, 90.0) : 0;
    const double room = stockX - PAD - 14 - borrowed, line = height() / 2.0;
    p.setFont(strong);
    p.setPen(dials::token(face_.staged ? theme::ACCENT : theme::FG));
    const QString title = QFontMetricsF(strong).elidedText(face_.title, Qt::ElideRight, room - (face_.caution ? 22 : 0));
    p.drawText(QRectF(PAD, line - 18, room, 19), Qt::AlignLeft | Qt::AlignVCenter, title);
    if (face_.caution)
        glyphs::paint(p, QRectF(PAD + QFontMetricsF(strong).horizontalAdvance(title) + 7, line - 15.5, 14, 14), QStringLiteral("notice"), dials::token(theme::WARN));
    p.setFont(small);
    p.setPen(dials::token(theme::MUTED));
    p.drawText(QRectF(PAD, line + 1, room, 17), Qt::AlignLeft | Qt::AlignVCenter, QFontMetricsF(small).elidedText(face_.brief, Qt::ElideRight, room));
    p.setFont(font());
    const double stockRoom = c.now() ? c.stock - 8 : !face_.staged ? editorX - stockX - 12 : std::clamp(editorX - stockX - arrowed - 22, 0.0, std::max(0.0, c.stock - 8.0));  // up to where the running value stands
    if (face_.stockInk) p.setPen(dials::token(face_.stockInk));
    const QString stock = fm.elidedText(face_.stock.isEmpty() ? QStringLiteral("—") : face_.stock, Qt::ElideRight, stockRoom);
    if (c.stock) p.drawText(QRectF(stockX, 0, stockRoom, height()), Qt::AlignLeft | Qt::AlignVCenter, stock);
    if (kind_ == Columns::Tuning && c.now()) {
        const double w = c.now() - 10;
        const QString arrow = face_.staged ? QStringLiteral(" →") : QString();
        const bool away = !face_.live.isEmpty() && !face_.stock.isEmpty() && face_.live != face_.stock;
        p.setPen(dials::token(away ? theme::WARN : theme::FG_DIM));
        p.drawText(QRectF(valueX, 0, w, height()), Qt::AlignLeft | Qt::AlignVCenter,
                   fm.elidedText(live, Qt::ElideRight, w - fm.horizontalAdvance(arrow)) + arrow);
    } else if (face_.staged) {  // the running value may use what the stock value leaves free
        const double from = c.stock ? std::min(valueX, stockX + fm.horizontalAdvance(stock) + 14) : valueX - borrowed, w = editorX - from - 8;
        p.setPen(dials::token(theme::FG_DIM));
        p.drawText(QRectF(from, 0, w, height()), Qt::AlignRight | Qt::AlignVCenter, fm.elidedText(live, Qt::ElideRight, w - fm.horizontalAdvance(QStringLiteral(" →"))) + QStringLiteral(" →"));
    }
    if (c.effects) { p.setFont(small); paintKnown(p, QRectF(effectX, 0, c.effects, height()), face_.known); }
}

// ── a change ────────────────────────────────────────────────────────────────

ChangeRow::ChangeRow(const ChangeFace &face, bool tags, QWidget *parent) : QAbstractButton(parent), face_(face), tags_(tags) {
    setAttribute(Qt::WA_Hover);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QStringList said{face.title, tr("%1 to %2").arg(face.from, face.to)};
    if (!face.use.isEmpty()) said << face.use;
    if (const QString effects = spoken(face.known); !effects.isEmpty()) said << effects;
    setAccessibleName(said.join(QStringLiteral(", ")));
    setToolTip(QStringLiteral("<div style='max-width:420px;'><b>%1</b><br>%2 → %3%4</div>").arg(face.title.toHtmlEscaped(), face.from.toHtmlEscaped(), face.to.toHtmlEscaped(),
        (face.use.isEmpty() ? QString() : QStringLiteral("<br><i>") + face.use.toHtmlEscaped() + QStringLiteral("</i>")) + (face.why.isEmpty() ? QString() : QStringLiteral("<br>") + face.why.toHtmlEscaped())));
}
QSize ChangeRow::sizeHint() const { return {400, rowHeight(this)}; }
void ChangeRow::setChosen(bool on) { if (face_.chosen != on) { face_.chosen = on; update(); } }
void ChangeRow::setTaken(bool on) { if (face_.take && *face_.take != on) { face_.take = on; update(); } }
void ChangeRow::choose(bool on) { if (face_.take && *face_.take != on) { setTaken(on); Q_EMIT taken(on); } }

ChangeRow::Values ChangeRow::values(const Columns &c) const {
    const QFontMetricsF sm(strongFont(this)), fm(font());
    // The new value keeps its room, the old one is cut first. Values to choose from stand on a ground each.
    const double x = PAD + c.take + c.title, wide = c.change - 12, arrow = fm.horizontalAdvance(QStringLiteral("  →  ")) + (face_.take ? 16 : 0);
    Values v;
    v.to = sm.elidedText(face_.to, Qt::ElideRight, wide * 0.55);
    v.from = fm.elidedText(face_.from, Qt::ElideRight, std::max(24.0, wide - arrow - sm.horizontalAdvance(v.to)));
    const double from = fm.horizontalAdvance(v.from), h = fm.height() + 7, y = (height() - h) / 2;
    v.fromBox = QRectF(x - 8, y, from + 16, h);
    v.toBox = QRectF(x + from + arrow - 8, y, sm.horizontalAdvance(v.to) + 16, h);
    return v;
}
std::optional<bool> ChangeRow::valueAt(const QPointF &at) const {
    if (!face_.take) return {};
    const Values v = values(Columns::change_(width(), true, tags_));
    for (const bool to : {false, true}) if (const QRectF &box = to ? v.toBox : v.fromBox; at.x() >= box.left() && at.x() <= box.right()) return to;
    return {};
}
bool ChangeRow::event(QEvent *e) {
    if (face_.take && (e->type() == QEvent::HoverMove || e->type() == QEvent::HoverEnter || e->type() == QEvent::HoverLeave)) {
        const auto hot = e->type() == QEvent::HoverLeave ? std::nullopt : valueAt(static_cast<QHoverEvent *>(e)->position());
        if (hot != hot_) {
            hot_ = hot;
            if (hot) setCursor(Qt::PointingHandCursor); else unsetCursor();
            update();
        }
    }
    return QAbstractButton::event(e);
}
void ChangeRow::mousePressEvent(QMouseEvent *e) {
    // The switch and the values are no click on the row, which opens the setting.
    if (e->button() == Qt::LeftButton && face_.take) {
        if (!face_.aside && e->position().x() < PAD + 40) { choose(!*face_.take); return; }
        if (const auto to = valueAt(e->position())) { choose(*to); return; }
    }
    QAbstractButton::mousePressEvent(e);
}
void ChangeRow::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Space && face_.take) { choose(!*face_.take); return; }
    if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Down) { if (focusNextPrevChild(e->key() == Qt::Key_Down)) if (auto *next = qobject_cast<ChangeRow *>(window()->focusWidget())) next->click(); return; }
    QAbstractButton::keyPressEvent(e);
}

static void paintSwitch(QPainter &p, const QRectF &box, bool on) {
    p.setPen(Qt::NoPen);
    p.setBrush(on ? dials::token(theme::ACCENT) : dials::alpha(dials::token(theme::FG), dials::light() ? 0.28 : 0.20));
    p.drawRoundedRect(box, box.height() / 2, box.height() / 2);
    p.setBrush(on ? QColor(Qt::white) : dials::alpha(QColor(Qt::white), 0.8));
    const double r = box.height() / 2 - 2.5;
    p.drawEllipse(QPointF(on ? box.right() - box.height() / 2 : box.x() + box.height() / 2, box.center().y()), r, r);
    p.setBrush(Qt::NoBrush);
}

void ChangeRow::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    paintGround(p, rect(), false, underMouse(), face_.chosen, hasFocus() && !face_.chosen);
    const Columns c = Columns::change_(width(), face_.take.has_value() || face_.aside, tags_);
    double x = PAD;
    if (face_.take && !face_.aside) paintSwitch(p, QRectF(x, height() / 2.0 - 8.5, 29, 17), *face_.take);
    x += c.take;
    const double shade = face_.take && !*face_.take && !face_.aside ? 0.45 : 1;
    p.setOpacity(shade);
    const QFont strong = strongFont(this), small = smallFont(this);
    const QFontMetricsF sm(strong);
    p.setFont(strong);
    p.setPen(dials::token(theme::FG));
    const QString title = sm.elidedText(face_.title, Qt::ElideRight, c.title - 12 - (face_.caution ? 22 : 0));
    // Under the title: what it was chosen for, and the reason too where that has no column of its own.
    QStringList under{face_.use, c.why ? QString() : face_.why};
    under.removeAll(QString());
    const double line = height() / 2.0;
    p.drawText(under.isEmpty() ? QRectF(x, 0, c.title - 12, height()) : QRectF(x, line - 18, c.title - 12, 19), Qt::AlignLeft | Qt::AlignVCenter, title);
    if (face_.caution) glyphs::paint(p, QRectF(x + sm.horizontalAdvance(title) + 7, under.isEmpty() ? line - 7 : line - 15.5, 14, 14), QStringLiteral("notice"), dials::token(theme::WARN));
    if (!under.isEmpty()) {
        p.setFont(small);
        p.setPen(dials::token(theme::MUTED));
        p.drawText(QRectF(x, line + 1, c.title - 12, 17), Qt::AlignLeft | Qt::AlignVCenter, QFontMetricsF(small).elidedText(under.join(QStringLiteral(" · ")), Qt::ElideRight, c.title - 12));
    }
    x += c.title;
    // Old value, arrow, new value. The chosen one has a frame, the one under the pointer a ground.
    const Values v = values(c);
    if (face_.take) {
        p.setOpacity(1);
        for (const bool to : {false, true}) {
            const bool chosen = *face_.take == to, hot = hot_ == to;
            if (!chosen && !hot) continue;
            const QColor ink = dials::token(to ? theme::ACCENT : theme::FG);
            p.setPen(chosen ? QPen(dials::alpha(ink, to ? 0.65 : 0.35), 1) : QPen(Qt::NoPen));
            p.setBrush(dials::alpha(ink, hot ? 0.18 : 0.10));
            const QRectF &box = to ? v.toBox : v.fromBox;
            p.drawRoundedRect(box, box.height() / 2, box.height() / 2);
        }
        p.setBrush(Qt::NoBrush);
    }
    p.setFont(font());
    p.setPen(dials::token(face_.take && !*face_.take ? theme::FG : theme::FG_DIM));
    p.drawText(v.fromBox, Qt::AlignCenter, v.from);
    p.setPen(dials::token(theme::FG_DIM));
    p.drawText(QRectF(v.fromBox.right(), 0, v.toBox.left() - v.fromBox.right(), height()), Qt::AlignCenter, QStringLiteral("→"));
    p.setFont(strong);
    p.setPen(dials::token(theme::ACCENT));
    p.drawText(v.toBox, Qt::AlignCenter, v.to);
    p.setOpacity(shade);
    x += c.change;
    if (c.why) {
        p.setFont(small);
        p.setPen(dials::token(theme::FG_DIM));
        const QFontMetrics m(small);
        const int room = c.why - 18;
        // At most two lines; the rest stands in the panel beside the list.
        QString text = face_.why;
        if (m.horizontalAdvance(text) > room) {
            qsizetype cut = text.size();
            while (cut > 0 && m.horizontalAdvance(text.left(cut)) > room) cut = text.lastIndexOf(QLatin1Char(' '), cut - 1);
            if (cut <= 0) cut = text.size();
            const QString second = text.mid(cut + 1);
            text = text.left(cut) + (second.isEmpty() ? QString() : QLatin1Char('\n') + m.elidedText(second, Qt::ElideRight, room));
        }
        p.drawText(QRectF(x, 0, room, height()), Qt::AlignLeft | Qt::AlignVCenter, text);
        x += c.why;
    }
    p.setFont(small);
    if (c.tag) {
        if (!face_.tag.isEmpty()) paintPill(p, QRectF(x, 0, c.tag - 10, height()), face_.tag, dials::token(face_.measured ? theme::OK : face_.estimated ? theme::MUTED : theme::INFO), true);
        x += c.tag;
    }
    if (c.cells) paintKnown(p, QRectF(x, 0, c.cells, height()), face_.known);
}

// ── an event ────────────────────────────────────────────────────────────────

static constexpr int EVENT_TEXT = 94, EVENT_TAG = 116;  // where the text starts; every result is a pill of one width

EventRow::EventRow(const EventFace &face, QWidget *parent) : QAbstractButton(parent), face_(face) {
    setAttribute(Qt::WA_Hover);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(QStringList{face.time, face.title, face.detail, face.tag}.join(QStringLiteral(", ")));
}
QSize EventRow::sizeHint() const { return {400, rowHeight(this)}; }
void EventRow::setChosen(bool on) { if (chosen_ != on) { chosen_ = on; update(); } }
void EventRow::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    paintGround(p, rect(), false, underMouse(), chosen_, hasFocus() && !chosen_);
    const double line = height() / 2.0;
    p.setPen(dials::token(theme::FG_DIM));
    p.drawText(QRectF(PAD, 0, 48, height()), Qt::AlignLeft | Qt::AlignVCenter, face_.time);
    dials::tile(p, QRectF(PAD + 52, line - 15, 30, 30), face_.glyph, glyphs::ink(face_.glyph));
    const double tag = width() >= 520 ? EVENT_TAG : 0, x = PAD + EVENT_TEXT, room = width() - PAD - tag - x - 12;
    p.setFont(strongFont(this));
    p.setPen(dials::token(theme::FG));
    p.drawText(QRectF(x, line - 18, room, 19), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(face_.title, Qt::ElideRight, int(room)));
    p.setFont(smallFont(this));
    p.setPen(dials::token(theme::MUTED));
    p.drawText(QRectF(x, line + 1, room, 17), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(face_.detail, Qt::ElideRight, int(room)));
    if (tag && !face_.tag.isEmpty())
        paintPill(p, QRectF(width() - PAD - tag, 0, tag, height()), face_.tag, dials::token(face_.tone == EventFace::Good ? theme::OK : face_.tone == EventFace::Warn ? theme::WARN : theme::MUTED), false, tag);
}

// ── a game ──────────────────────────────────────────────────────────────────

ScoreRow::ScoreRow(const ScoreFace &face, QWidget *parent) : QWidget(parent), face_(face) {
    setFixedHeight(rowHeight(this));
    setAccessibleName(QStringList{face.title, face.detail, face.scores[0], face.scores[1], face.scores[2]}.join(QStringLiteral(", ")));
}
int ScoreRow::column(int width) { return width >= 900 ? 170 : width >= 600 ? 120 : 90; }
void ScoreRow::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    paintGround(p, rect(), false, false, false, false);
    const double column = ScoreRow::column(width()), room = width() - 2 * PAD - 3 * column - 12, line = height() / 2.0;
    p.setFont(strongFont(this));
    p.setPen(dials::token(theme::FG));
    p.drawText(QRectF(PAD, line - 18, room, 19), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(face_.title, Qt::ElideRight, int(room)));
    for (int i = 0; i < 3; ++i)
        p.drawText(QRectF(width() - PAD - (3 - i) * column, 0, column, height()), Qt::AlignCenter, p.fontMetrics().elidedText(face_.scores[std::size_t(i)], Qt::ElideRight, int(column) - 8));
    p.setFont(smallFont(this));
    p.setPen(dials::token(theme::MUTED));
    p.drawText(QRectF(PAD, line + 1, room, 17), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(face_.detail, Qt::ElideRight, int(room)));
}

// ── the names over the columns ──────────────────────────────────────────────

Heads::Heads(Kind kind, QWidget *parent) : QWidget(parent), kind_(kind) { setFixedHeight(std::max(30, fontMetrics().height() + 14)); }

void Heads::setMissing(bool on, std::function<void()> calibrate) {
    if (calibrate) calibrate_ = std::move(calibrate);
    if (!missing_) {
        missing_ = new QLabel(this);
        missing_->setTextFormat(Qt::RichText);
        missing_->setAlignment(Qt::AlignCenter);
        missing_->setProperty("role", "muted");
        connect(missing_, &QLabel::linkActivated, this, [this] { if (calibrate_) calibrate_(); });
    }
    missing_->setVisible(on);
    place();
    update();
}
void Heads::place() {
    if (!missing_) return;
    int room = span() / 2;
    if (kind_ == Settings || kind_ == Launch || kind_ == Options) {  // what the name of the editor's column leaves
        const Columns c = Columns::setting(span(), kind_ == Settings ? Columns::Tuning : kind_ == Launch ? Columns::Launch : Columns::Option);
        const int name = QFontMetrics(smallFont(this)).horizontalAdvance(kind_ == Options ? tr("Add") : tr("Value"));
        room = c.effects + c.undo + c.editor - name - theme::GAP_M;
    }
    const QString why = tr("Effects were not measured on this computer.");
    const QString link = QStringLiteral("<a href='c' style='color:%2'>%1</a>").arg(tr("Calibrate…").toHtmlEscaped(), QLatin1String(theme::ACCENT));
    missing_->setText(why.toHtmlEscaped() + QLatin1Char(' ') + link);
    const bool whole = missing_->sizeHint().width() + 8 <= room;
    if (!whole) missing_->setText(link);
    missing_->setToolTip(whole ? QString() : why);
    const int w = std::min(room, missing_->sizeHint().width() + 8);
    missing_->setGeometry(inset_ + span() - PAD - w, 0, w, height());
}
void Heads::resizeEvent(QResizeEvent *) { place(); }

void Heads::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.translate(inset_, 0);
    p.setFont(smallFont(this));
    p.setPen(dials::token(theme::MUTED));
    const auto put = [&p, this](double x, double w, const QString &text, Qt::Alignment side = Qt::AlignLeft) {
        if (w > 0) p.drawText(QRectF(x, 0, w, height()), side | Qt::AlignVCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, int(w)));
    };
    const bool missing = missing_ && !missing_->isHidden();
    const auto objectives = [&](double x, double w) {
        if (missing) return;
        for (int i = 0; i < 4; ++i) put(x + i * w / 4, w / 4, effectwords::objective(i), Qt::AlignHCenter);
    };
    if (kind_ == Settings || kind_ == Launch || kind_ == Options) {
        const Columns c = Columns::setting(span(), kind_ == Settings ? Columns::Tuning : kind_ == Launch ? Columns::Launch : Columns::Option);
        const double effectX = span() - PAD - c.effects, valueX = effectX - c.undo - c.value;
        put(PAD, valueX - c.stock - PAD, kind_ == Options ? tr("Option") : tr("Setting"));
        put(valueX - c.stock, c.stock, kind_ == Options ? tr("State") : tr("Stock"));
        if (kind_ == Settings) put(valueX, c.now(), tr("Now"));
        put(effectX - c.undo - c.editor, c.editor, kind_ == Options ? tr("Add") : tr("Value"));
        objectives(effectX, c.effects);
        return;
    }
    if (kind_ == Events) {
        const int tag = span() >= 520 ? EVENT_TAG : 0;
        put(PAD, 48, tr("Time"));
        put(PAD + EVENT_TEXT, span() - 2 * PAD - tag - EVENT_TEXT, tr("What happened"));
        put(span() - PAD - tag, tag, tr("Result"), Qt::AlignHCenter);
        return;
    }
    if (kind_ == Scores) {
        const int column = ScoreRow::column(span());
        put(PAD, span() - 2 * PAD - 3 * column, tr("Game"));
        put(span() - PAD - 3 * column, column, tr("Frame time shorter by"), Qt::AlignHCenter);
        put(span() - PAD - 2 * column, column, tr("Slowest 1% shorter by"), Qt::AlignHCenter);
        put(span() - PAD - column, column, tr("Steadier by"), Qt::AlignHCenter);
        return;
    }
    const Columns c = Columns::change_(span(), kind_ == Changes, kind_ == Changes);
    double x = PAD;
    put(x, c.take, tr("Take"));
    x += c.take;
    put(x, c.title, tr("Setting"));
    x += c.title;
    put(x, c.change, kind_ == Changes ? tr("Now → proposed") : tr("Now → then"));
    x += c.change;
    put(x, missing ? 0 : c.why, kind_ == Changes ? tr("Why") : tr("What it does"));
    x += c.why;
    if (!missing) put(x, c.tag, tr("Based on"));
    objectives(x + c.tag, c.cells);
}

// ── the list ────────────────────────────────────────────────────────────────

void steadyBar(QScrollArea *area) {
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    QScrollBar *bar = area->verticalScrollBar();
    bar->setProperty("idle", true);  // nothing to scroll: no handle
    QObject::connect(bar, &QScrollBar::rangeChanged, area, [bar](int, int max) {
        if (bar->property("idle").toBool() == (max == 0)) return;
        bar->setProperty("idle", max == 0);
        bar->style()->unpolish(bar);
        bar->style()->polish(bar);
    });
}

List::List(QWidget *parent) : QScrollArea(parent), host_(new QWidget), column_(new QVBoxLayout(host_)) {
    steadyBar(this);
    column_->setContentsMargins(0, 0, 0, 0);
    column_->setSpacing(0);
    column_->addStretch(1);
    setWidget(host_);
}

void List::resizeEvent(QResizeEvent *e) {
    QScrollArea::resizeEvent(e);
    // What the bar takes at the right is left free at the left too, so the rows stand in the middle of the panel.
    const int bar = width() - viewport()->width();
    column_->setContentsMargins(bar, 0, 0, 0);
    if (heads_) heads_->setInset(bar);
}

void holdFocus(QScrollArea *area) {
    const QWidget *has = area->window()->focusWidget();
    if (has && area->widget() && area->widget()->isAncestorOf(has)) area->setFocus(Qt::OtherFocusReason);
}
void placeNow(QScrollArea *area, const std::function<int()> &at) {
    QWidget *host = area->widget();
    // Qt would show new widgets and place them one event later, which is one picture too late.
    const auto parts = host->findChildren<QWidget *>(Qt::FindDirectChildrenOnly);
    for (QWidget *w : parts) if (!w->testAttribute(Qt::WA_WState_ExplicitShowHide)) w->show();
    host->layout()->activate();
    QEvent placed(QEvent::LayoutRequest);
    QCoreApplication::sendEvent(area, &placed);  // the area gives its content the new height
    area->verticalScrollBar()->setValue(at());
}

void List::arrange(const QList<QWidget *> &order) {
    const bool top = std::exchange(toTop_, false);
    if (order == shown_) { if (top) verticalScrollBar()->setValue(0); return; }
    setUpdatesEnabled(false);
    const QSet<QWidget *> keep(order.begin(), order.end());
    const int before = verticalScrollBar()->value();
    QWidget *anchor = nullptr;
    for (QWidget *w : std::as_const(shown_)) if (!anchor && keep.contains(w) && w->geometry().bottom() >= before) anchor = w;
    const int offset = anchor ? anchor->y() - before : 0;
    if (const QWidget *has = window()->focusWidget(); has && host_->isAncestorOf(has)
        && std::none_of(order.cbegin(), order.cend(), [has](const QWidget *w) { return w == has || w->isAncestorOf(has); })) holdFocus(this);
    for (QWidget *w : std::as_const(shown_)) { column_->removeWidget(w); if (!keep.contains(w)) w->hide(); }
    int at = 0;
    bool alone = false;  // a picture and its sentence take the whole height
    for (QWidget *w : order) {
        const bool picture = w->property("alone").toBool();
        column_->insertWidget(at++, w, picture ? 1 : 0);
        alone = alone || picture;
        w->show();
    }
    column_->setStretch(column_->count() - 1, alone ? 0 : 1);
    shown_ = order;
    placeNow(this, [&] { return top ? 0 : anchor && before > 0 ? anchor->y() - offset : before; });
    setUpdatesEnabled(true);
}
void List::forget(QWidget *w) { column_->removeWidget(w); shown_.removeAll(w); }
void List::clear() {
    holdFocus(this);
    for (QWidget *w : host_->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) { column_->removeWidget(w); w->hide(); w->deleteLater(); }
    shown_.clear();
    texts_.clear();
}

QWidget *List::caption(const QString &text) {
    QWidget *&w = texts_[QLatin1Char('#') + text];
    if (!w) {
        auto *l = new QLabel(text, host_);
        l->setProperty("role", "cardTitle");
        theme::setLiveSheet(l, [] { return QStringLiteral("color:%1; font-size:10pt;").arg(QLatin1String(theme::ACCENT)); });
        l->setContentsMargins(PAD, 10, PAD, 5);
        w = l;
    }
    return w;
}
QWidget *List::empty(const QString &glyph, const QString &text, const QString &note) {
    QWidget *&w = texts_[QLatin1Char('!') + glyph + text + note];
    if (!w) {
        w = new QWidget(host_);
        w->setProperty("alone", true);
        auto *column = new QVBoxLayout(w);
        column->setSpacing(14);
        column->addStretch(1);
        column->addWidget(new dials::GlyphTile(glyph, 56), 0, Qt::AlignHCenter);
        for (const auto &[words, role] : {std::pair(text, "sensorName"), std::pair(note, "muted")}) {
            if (words.isEmpty()) continue;
            auto *l = new QLabel(words);
            l->setTextFormat(Qt::PlainText);
            l->setProperty("role", role);
            l->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
            l->setWordWrap(true);
            l->setMaximumWidth(560);
            auto *middle = new QHBoxLayout;
            middle->addStretch(1);
            middle->addWidget(l, 100);
            middle->addStretch(1);
            column->addLayout(middle);
        }
        column->addStretch(1);
    }
    return w;
}
QWidget *List::remark(const QString &id, const QString &html, std::function<void()> link) {
    QWidget *&w = texts_[id];
    auto *l = static_cast<QLabel *>(w);
    if (!l) {
        w = l = new QLabel(host_);
        l->setTextFormat(Qt::RichText);
        l->setProperty("role", "muted");
        l->setAlignment(Qt::AlignCenter);
        l->setWordWrap(true);
        l->setContentsMargins(PAD, 12, PAD, 12);
        if (link) connect(l, &QLabel::linkActivated, l, [link] { link(); });
    }
    if (l->text() != html) l->setText(html);
    return w;
}

}  // namespace knobs
