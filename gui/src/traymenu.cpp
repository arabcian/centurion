#include "traymenu.h"

#include "dials.h"
#include "theme.h"
#include "tray.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>

#include <algorithm>

namespace {
constexpr int CARD_WIDTH = 332, KEY_ICON = 20;  // the width at least: two keys with longer words widen the card
constexpr int HEAD = 40, ROW = 38, TILE = 26, SEPARATOR = 9;

/// One entry: picture, text, and its state or the way to its page.
class Row final : public QAbstractButton {
public:
    Row(QAction *action, bool key, bool indent, QWidget *parent) : QAbstractButton(parent), key_(key), indent_(indent) {
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::PointingHandCursor);
        setFixedHeight(ROW);
        bind(action);
    }
    void bind(QAction *action) {
        if (action_) action_->disconnect(this);
        action_ = action;
        sync();
        connect(action, &QAction::changed, this, [this] { sync(); });
    }
    QAction *action() const { return action_; }

protected:
    void paintEvent(QPaintEvent *) override {
        if (!action_) return;
        using namespace dials;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF box = QRectF(rect()).adjusted(0.5, 1.5, -0.5, -1.5);
        const bool lit = isEnabled() && (underMouse() || hasFocus()), on = action_->isChecked();
        if (key_ || lit || on) {
            const QColor ink = token(theme::ACCENT);
            QLinearGradient face(box.topLeft(), box.bottomLeft());
            const double base = key_ ? 0.10 : 0.04;
            face.setColorAt(0, alpha(ink, base + (lit ? 0.18 : on ? 0.10 : 0.06)));
            face.setColorAt(1, alpha(ink, base + (lit ? 0.09 : on ? 0.05 : 0)));
            p.setBrush(theme::shade(face));
            p.setPen(QPen(alpha(ink, isDown() ? 0.6 : lit ? 0.38 : 0.18), 1));
            p.drawRoundedRect(box, key_ ? box.height() / 2 : 11, key_ ? box.height() / 2 : 11);
        }
        if (!isEnabled()) p.setOpacity(0.45);
        const int gap = theme::GAP_M;
        const QIcon icon = action_->icon();
        QFont f = font();
        if (on || key_) f.setWeight(QFont::DemiBold);
        p.setFont(f);
        const QFontMetrics fm(f);
        if (key_) {  // picture and text together in the middle
            const int side = icon.isNull() ? 0 : KEY_ICON, space = side ? theme::GAP_S : 0;
            const QString text = fm.elidedText(this->text(), Qt::ElideRight, width() - side - space - 2 * theme::GAP_S);
            int x = (width() - side - space - fm.horizontalAdvance(text)) / 2;
            if (side) icon.paint(&p, QRect(x, (height() - side) / 2, side, side));
            x += side + space;
            p.setPen(token(theme::FG));
            p.drawText(QRect(x, 0, width() - x, height()), Qt::AlignVCenter | Qt::AlignLeft, text);
            return;
        }
        int left = 7, right = width() - gap;
        if (!icon.isNull()) icon.paint(&p, QRect(left, (height() - TILE) / 2, TILE, TILE));
        if (indent_) left += TILE;  // one column of texts on a page
        left += gap;
        const QPen line(token(on ? theme::ACCENT : theme::MUTED), 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        const double y = height() / 2.0;
        if (action_->menu()) {
            p.setPen(line);
            p.drawPolyline(QPolygonF{QPointF(right - 5, y - 4), QPointF(right - 1, y), QPointF(right - 5, y + 4)});
            right -= 5 + gap;
        } else if (on) {
            p.setPen(line);
            p.drawPolyline(QPolygonF{QPointF(right - 11, y), QPointF(right - 7, y + 4), QPointF(right, y - 4)});
            right -= 11 + gap;
        }
        const QString value = action_->property(TrayMenu::VALUE).toString();
        const int need = fm.horizontalAdvance(text()) + 2;
        if (!value.isEmpty()) {
            const int room = std::min(fm.horizontalAdvance(value) + 2, std::max(0, right - left - need - gap));
            p.setPen(token(theme::MUTED));
            p.drawText(QRect(right - room, 0, room, height()), Qt::AlignVCenter | Qt::AlignRight, fm.elidedText(value, Qt::ElideRight, room));
            right -= room ? room + gap : 0;
        }
        p.setPen(token(theme::FG));
        p.drawText(QRect(left, 0, right - left, height()), Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(text(), Qt::ElideRight, right - left));
    }

private:
    void sync() {
        setText(action_->text().remove(QLatin1Char('&')));
        setAccessibleName(text());
        setAccessibleDescription(action_->property(TrayMenu::VALUE).toString());
        setToolTip(action_->toolTip() == action_->text() ? QString() : action_->toolTip());
        setEnabled(action_->isEnabled());
        setVisible(action_->isVisible());
        update();
    }
    QPointer<QAction> action_;
    bool key_;
    bool indent_;
};

/// The way back to the page before.
class BackKey final : public QAbstractButton {
public:
    explicit BackKey(QWidget *parent) : QAbstractButton(parent) {
        setFixedSize(34, 34);
        setAttribute(Qt::WA_Hover);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::PointingHandCursor);
        setAccessibleName(TrayMenu::tr("Back"));
    }

protected:
    void paintEvent(QPaintEvent *) override {
        using namespace dials;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(alpha(token(theme::ACCENT), underMouse() ? 0.5 : 0.25), 1));
        p.setBrush(alpha(token(theme::ACCENT), underMouse() ? 0.22 : 0.10));
        p.drawEllipse(QRectF(rect()).adjusted(1, 1, -1, -1));
        p.setPen(QPen(token(theme::FG), 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(QPolygonF{QPointF(19, 12), QPointF(14, 17), QPointF(19, 22)});
    }
};

/// The entries of a page in the order of their rows: those with FOOTER last.
QList<QAction *> entries(const QMenu *menu) {
    QList<QAction *> out = menu->actions();
    out.removeIf([](const QAction *a) { return a->isSeparator(); });
    std::stable_partition(out.begin(), out.end(), [](const QAction *a) { return !a->property(TrayMenu::FOOTER).toBool(); });
    return out;
}
}

TrayMenu::TrayMenu(QMenu *model)
    : TrayPopup(new QFrame), model_(model) {
    auto *column = new QVBoxLayout(card_);
    column->setContentsMargins(theme::GAP_M, theme::GAP_M, theme::GAP_M, theme::GAP_M);
    column->setSpacing(theme::GAP_S);

    auto *top = new QWidget;
    top->setFixedHeight(HEAD);
    auto *head = new QHBoxLayout(top);  // the title stays in the middle: both sides are equally wide
    head->setContentsMargins(0, 0, 0, 0);
    head->setSpacing(0);
    backKey_ = new BackKey(card_);
    mark_ = new QLabel;
    mark_->setFixedSize(34, 34);
    auto *side = new QWidget;
    side->setFixedSize(34, 34);
    auto *words = new QVBoxLayout;
    words->setSpacing(0);
    title_ = new QLabel;
    title_->setProperty("role", "cardTitle");
    state_ = new QLabel;
    state_->setProperty("role", "muted");
    for (QLabel *l : {title_, state_}) {
        l->setTextFormat(Qt::PlainText);
        l->setAlignment(Qt::AlignCenter);
        words->addWidget(l);
    }
    head->addWidget(backKey_);
    head->addWidget(mark_);
    head->addLayout(words, 1);
    head->addWidget(side);
    column->addWidget(top);

    scroll_ = new QScrollArea;
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setFocusPolicy(Qt::NoFocus);
    scroll_->viewport()->setAutoFillBackground(false);
    column->addWidget(scroll_, 1);

    footer_ = new QFrame;
    footerRow_ = new QHBoxLayout(footer_);
    footerRow_->setContentsMargins(0, 0, 0, 0);
    footerRow_->setSpacing(theme::GAP_S);
    column->addWidget(footer_);

    connect(static_cast<QAbstractButton *>(backKey_), &QAbstractButton::clicked, this, &TrayMenu::back);
}

QMenu *TrayMenu::page() const {
    QMenu *menu = model_;
    for (const int at : path_) {
        const QAction *entry = menu->actions().value(at);
        menu = entry ? entry->menu() : nullptr;
        if (!menu) break;
    }
    return menu;
}

void TrayMenu::showState(const QMenu *menu) {
    const bool root = menu == model_;
    title_->setText(root ? QStringLiteral("Centurion") : menu->title().remove(QLatin1Char('&')));
    state_->setText(root ? model_->property(VALUE).toString() : QString());
    state_->setVisible(!state_->text().isEmpty());
    scroll_->widget()->setEnabled(menu->isEnabled());  // not while its last entry is still being applied
}

void TrayMenu::reload() {
    QMenu *menu = page();
    const QList<QAction *> now = menu ? entries(menu) : QList<QAction *>();
    if (!menu) path_.clear();
    if (now.isEmpty() || now.size() != rows_.size()) { open(); return; }
    // The rows stay, and with them the place in the list, the focus and a button that is held down.
    for (qsizetype i = 0; i < now.size(); ++i) static_cast<Row *>(rows_.at(i))->bind(now.at(i));
    showState(menu);
}

void TrayMenu::open() {
    QMenu *menu = page();
    if (!menu) { hide(); return; }
    const bool root = menu == model_;
    if (!root) Q_EMIT menu->aboutToShow();  // entries that follow a state are brought up to date by it
    backKey_->setVisible(!root);
    mark_->setVisible(root);

    rows_.clear();
    while (QLayoutItem *item = footerRow_->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    auto *sheet = new QWidget;
    sheet->setObjectName(QStringLiteral("trayPage"));
    auto *list = new QVBoxLayout(sheet);
    list->setContentsMargins(0, 0, 0, 0);
    list->setSpacing(0);
    QList<QWidget *> keys;
    QWidget *current = nullptr;
    bool line = false;
    const QList<QAction *> actions = menu->actions();
    const bool pictures = std::any_of(actions.begin(), actions.end(), [](const QAction *a) { return !a->icon().isNull(); });
    for (QAction *a : actions) {
        if (a->isSeparator()) { line = list->count() > 0; continue; }
        const bool key = a->property(FOOTER).toBool();
        if (line && !key) {
            auto *rule = new QFrame;
            rule->setObjectName(QStringLiteral("trayRule"));
            rule->setFixedHeight(1);
            list->addSpacing(SEPARATOR / 2);
            list->addWidget(rule);
            list->addSpacing(SEPARATOR - SEPARATOR / 2 - 1);
            line = false;
        }
        auto *row = new Row(a, key, pictures, sheet);
        connect(row, &QAbstractButton::clicked, this, [this, row] { if (row->action()) activate(row->action()); });
        if (key) { footerRow_->addWidget(row, 1); keys << row; }
        else { list->addWidget(row); rows_ << row; }
        if (!root && !current && a->isChecked()) current = row;
    }
    list->addStretch(1);
    rows_ << keys;
    footer_->setVisible(root && !keys.isEmpty());
    if (QWidget *before = scroll_->takeWidget()) before->deleteLater();  // its entry may be the one that was clicked
    scroll_->setWidget(sheet);
    showState(menu);
    if (current) QTimer::singleShot(0, current, [this, current] { scroll_->ensureWidgetVisible(current, 0, ROW * 2); });
}

void TrayMenu::activate(QAction *action) {
    if (!action->isEnabled()) return;
    if (action->menu()) {
        if (const QMenu *from = page()) path_ << int(from->actions().indexOf(action));
        open();
        return;
    }
    const QPointer<QAction> chosen(action);
    if (action->property(CLOSES).toBool()) hide();  // before the window comes
    if (chosen) chosen->trigger();
    if (isVisible()) Q_EMIT acted();
}

void TrayMenu::back() {
    if (path_.isEmpty()) { hide(); return; }
    path_.removeLast();
    open();
}

void TrayMenu::popup(const QPoint &anchor) {
    if (isVisible()) hide();
    path_.clear();
    mark_->setPixmap(appIcon().pixmap(mark_->size()));
    open();
    int height = HEAD + (footer_->isHidden() ? 0 : theme::GAP_S + ROW) + theme::GAP_S + 2 * theme::GAP_M + 2;  // and the hairline
    for (const QAction *a : model_->actions())
        if (a->isVisible() && !a->property(FOOTER).toBool()) height += a->isSeparator() ? SEPARATOR : ROW;
    int width = CARD_WIDTH, keys = 0, widest = 0;
    QFont bold = card_->font();
    bold.setWeight(QFont::DemiBold);
    for (const QWidget *w : rows_)
        if (w->parentWidget() == footer_ && !w->isHidden()) {
            ++keys;
            widest = std::max(widest, QFontMetrics(bold).horizontalAdvance(static_cast<const QAbstractButton *>(w)->text()) + KEY_ICON + 3 * theme::GAP_S + 2);
        }
    width = std::max(width, keys * widest + (keys - 1) * theme::GAP_S + 2 * theme::GAP_M + 2);
    TrayPopup::popup(anchor, {width, height});
}

void TrayMenu::step(int by) {
    QList<QWidget *> live;
    for (QWidget *w : rows_) if (w->isEnabled() && !w->isHidden()) live << w;
    if (live.isEmpty()) return;
    const qsizetype at = live.indexOf(QApplication::focusWidget());
    const qsizetype next = at < 0 ? (by > 0 ? 0 : live.size() - 1) : (at + by + live.size()) % live.size();
    live.at(next)->setFocus();
    if (scroll_->widget()->isAncestorOf(live.at(next))) scroll_->ensureWidgetVisible(live.at(next), 0, 0);
}

void TrayMenu::keyPressEvent(QKeyEvent *e) {
    auto *row = qobject_cast<QAbstractButton *>(QApplication::focusWidget());
    const bool onRow = row && rows_.contains(row);
    switch (e->key()) {
    case Qt::Key_Down: step(1); return;
    case Qt::Key_Up: step(-1); return;
    case Qt::Key_Return: case Qt::Key_Enter: if (onRow) row->click(); return;
    case Qt::Key_Right: if (onRow && static_cast<Row *>(row)->action() && static_cast<Row *>(row)->action()->menu()) row->click(); return;
    case Qt::Key_Left: case Qt::Key_Backspace: if (!path_.isEmpty()) back(); return;
    case Qt::Key_Escape: back(); return;
    default: QWidget::keyPressEvent(e);
    }
}
