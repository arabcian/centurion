#pragma once
// A row of controls that breaks into centred lines where the page is too narrow, instead of cutting its words.
// With the room it is the plain row it is made from. Layout only.
#include "theme.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QEvent>
#include <QMetaObject>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QWidget>
#include <algorithm>

namespace pageparts {

class WrapRow final : public QHBoxLayout {
public:
    using QHBoxLayout::QHBoxLayout;
    /// Folded lines start at the left, for a row that follows a caption.
    void setLeading(bool on) { leading_ = on; }
    void setGeometry(const QRect &r) override {
        const QRect room = r.marginsRemoved(contentsMargins());
        const bool fold = !fits(room.width());
        if (fold) {
            QLayout::setGeometry(r);
            flow(room, true);
        } else {
            if (held_) invalidate();  // the row was placed by hand before
            QHBoxLayout::setGeometry(r);
        }
        // The page learns the new height once, after this pass; it depends on the width alone.
        const int held = fold ? tall(room.width()) : 0;
        if (held == held_) return;
        held_ = held;
        QMetaObject::invokeMethod(this, [this] { update(); }, Qt::QueuedConnection);
    }
    QSize minimumSize() const override {
        int widest = 0;
        for (int i = 0; i < count(); ++i) if (used(itemAt(i))) widest = std::max(widest, least(itemAt(i)));
        const QMargins m = contentsMargins();
        return {widest + m.left() + m.right(), held_ ? held_ : QHBoxLayout::minimumSize().height()};
    }
    QSize sizeHint() const override {
        const QSize row = QHBoxLayout::sizeHint();
        return {row.width(), held_ ? held_ : row.height()};
    }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return height(w, false); }
    int minimumHeightForWidth(int w) const override { return height(w, true); }

private:
    static constexpr int WORDS = 220;  // a text narrower than this gets a line of its own
    static bool used(const QLayoutItem *item) { return !item->isEmpty() && item->sizeHint().width() > 0; }
    static const QLabel *words(QLayoutItem *item) {
        const auto *label = qobject_cast<const QLabel *>(item->widget());
        return label && label->wordWrap() ? label : nullptr;
    }
    static const QLineEdit *field(QLayoutItem *item) { return qobject_cast<const QLineEdit *>(item->widget()); }
    static int least(QLayoutItem *item) {
        const int hint = item->sizeHint().width();
        if (words(item)) return std::min(hint, 120);
        if (field(item)) return std::max(item->minimumSize().width(), 120);
        return std::max(hint, item->minimumSize().width());
    }
    static int wanted(QLayoutItem *item) { return words(item) ? std::min(item->sizeHint().width(), WORDS) : least(item); }
    static int tallAt(QLayoutItem *item, int w) {
        return std::max(item->hasHeightForWidth() ? item->heightForWidth(w) : item->sizeHint().height(), item->minimumSize().height());
    }
    int height(int w, bool minimum) const {
        const QMargins m = contentsMargins();
        const int room = w - m.left() - m.right();
        if (!fits(room)) return tall(room);
        if (QHBoxLayout::hasHeightForWidth()) return minimum ? QHBoxLayout::minimumHeightForWidth(w) : QHBoxLayout::heightForWidth(w);
        return minimum ? QHBoxLayout::minimumSize().height() : QHBoxLayout::sizeHint().height();
    }
    bool fits(int room) const {
        int sum = -spacing();
        for (int i = 0; i < count(); ++i) if (used(itemAt(i))) sum += wanted(itemAt(i)) + spacing();
        return sum <= room;
    }
    int tall(int room) const {
        const QMargins m = contentsMargins();
        return flow({0, 0, room, 0}, false) + m.top() + m.bottom();
    }
    /// Places the lines, or only measures them; gives back their height.
    int flow(const QRect &room, bool place) const {
        int y = room.y();
        QList<QLayoutItem *> line;
        int taken = -spacing();
        const auto end = [&] {
            if (line.isEmpty()) return;
            const auto grows = [](QLayoutItem *i) { return field(i) || words(i); };
            const int growing = int(std::count_if(line.cbegin(), line.cend(), grows));
            const int spare = std::max(0, room.width() - taken);
            int x = room.x() + (growing || leading_ ? 0 : spare / 2), high = 0;
            QList<int> wide;
            for (QLayoutItem *item : std::as_const(line)) {
                wide << std::min(wanted(item) + (grows(item) ? spare / growing : 0), room.width());
                high = std::max(high, tallAt(item, wide.last()));
            }
            for (qsizetype i = 0; place && i < line.size(); ++i) {
                const int h = std::min(high, tallAt(line[i], wide[i]));
                line[i]->setGeometry({x, y + (high - h) / 2, wide[i], h});
                x += wide[i] + spacing();
            }
            y += high + theme::GAP_XS;
            line.clear();
            taken = -spacing();
        };
        for (int i = 0; i < count(); ++i) {
            QLayoutItem *item = itemAt(i);
            if (!used(item)) {
                if (place && item->widget() && !item->widget()->isHidden()) item->setGeometry({room.x(), y, 0, 0});
                continue;
            }
            const int own = wanted(item) + spacing();
            // A longer text is easier to read across the page than beside the keys.
            const bool alone = words(item) && item->sizeHint().width() > WORDS / 2;
            if (alone || taken + own > room.width()) end();
            line << item;
            taken += own;
            if (alone) end();
        }
        end();
        return std::max(0, y - theme::GAP_XS - room.y());
    }
    int held_ = 0;
    bool leading_ = false;
};

/// A page that takes the whole room there is, and scrolls once that is lower than its parts can be.
class LowPage final : public QScrollArea {
public:
    explicit LowPage(QWidget *body) {
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWidget(body);
        body->installEventFilter(this);
    }
    QSize minimumSizeHint() const override { return {widget()->minimumSizeHint().width(), 120}; }
    QSize sizeHint() const override { return widget()->sizeHint().expandedTo(minimumSizeHint()); }

protected:
    void resizeEvent(QResizeEvent *e) override {
        QScrollArea::resizeEvent(e);
        fit();
    }
    bool eventFilter(QObject *watched, QEvent *e) override {
        if (watched == widget() && e->type() == QEvent::LayoutRequest) fit();
        return QScrollArea::eventFilter(watched, e);
    }

private:
    /// The bar is there when the page does not fit without it, whatever the page measures beside the bar: a row of keys can be
    /// lower in less width, and a bar that asked for itself would come and go without end.
    void fit() {
        if (fitting_) return;
        const QScopedValueRollback busy(fitting_, true);
        const QLayout *page = widget()->layout();
        const auto least = [page](int width) { return page->hasHeightForWidth() ? page->totalMinimumHeightForWidth(width) : page->totalMinimumSize().height(); };
        const QSize full = contentsRect().size();  // maximumViewportSize() takes the bar off once it is switched on
        const bool bar = least(full.width()) > full.height();
        setVerticalScrollBarPolicy(bar ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff);
        const int wide = viewport()->width();
        widget()->resize(wide, std::max(least(wide), viewport()->height()));
    }
    bool fitting_ = false;
};

/// The row of a page's controls. It wraps in both interfaces: centred in Experimental, from the left in Classic.
inline QHBoxLayout *wrapRow() {
    auto *row = new WrapRow;
    row->setLeading(!theme::experimentalEnabled());
    return row;
}

}  // namespace pageparts
