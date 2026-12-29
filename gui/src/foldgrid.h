#pragma once
// Equal columns that fold where the page is too narrow for them: eight across, then four, two, one.
// The arrangement follows from the width alone, so laying out never changes what the page measures. Layout only.
#include <QLayout>
#include <QWidget>
#include <algorithm>
#include <functional>

namespace pageparts {

class FoldGrid final : public QLayout {
public:
    FoldGrid(int columns, int gap) : columns_(columns) { setContentsMargins(0, 0, 0, 0); setSpacing(gap); }
    ~FoldGrid() override { while (QLayoutItem *item = takeAt(0)) delete item; }

    /// `wants`: the width under which the part takes a whole row instead of one column.
    void add(QWidget *part, std::function<int()> wants = {}) {
        addChildWidget(part);
        parts_.append(Part{new QWidgetItem(part), std::move(wants)});
        invalidate();
    }
    /// The width that holds every part in one row.
    int unfolded() const {
        int widest = 0, shown = 0;
        for (const Part &p : parts_) if (!p.item->isEmpty()) { widest = std::max(widest, p.item->minimumSize().width()); ++shown; }
        const int n = std::min(columns_, shown);
        return n * widest + std::max(0, n - 1) * spacing();
    }

    void addItem(QLayoutItem *item) override { parts_.append(Part{item, {}}); invalidate(); }
    int count() const override { return int(parts_.size()); }
    QLayoutItem *itemAt(int i) const override { return i >= 0 && i < parts_.size() ? parts_[i].item : nullptr; }
    QLayoutItem *takeAt(int i) override { return i >= 0 && i < parts_.size() ? parts_.takeAt(i).item : nullptr; }
    Qt::Orientations expandingDirections() const override { return Qt::Horizontal; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return flow({0, 0, w, 0}, false); }
    QSize minimumSize() const override {
        QSize least;
        for (const Part &p : parts_) if (!p.item->isEmpty()) least = least.expandedTo(p.item->minimumSize());
        return least;
    }
    QSize sizeHint() const override { const int w = unfolded(); return {w, heightForWidth(w)}; }
    void setGeometry(const QRect &r) override { QLayout::setGeometry(r); flow(r, true); }

private:
    struct Part { QLayoutItem *item; std::function<int()> wants; };

    int share(int room, int columns) const { return (room - (columns - 1) * spacing()) / columns; }
    static bool whole(const Part &p, int share) { return p.wants && p.wants() > share; }
    int across(int room) const {
        int n = std::max(1, std::min<int>(columns_, int(parts_.size())));
        for (; n > 1; n = (n + 1) / 2) {
            const int each = share(room, n);
            if (std::all_of(parts_.cbegin(), parts_.cend(), [&](const Part &p) {
                    return p.item->isEmpty() || p.item->minimumSize().width() <= each || whole(p, each); })) break;
        }
        return n;
    }
    static int tall(QLayoutItem *item, int w) {
        return std::max(item->hasHeightForWidth() ? item->heightForWidth(w) : item->sizeHint().height(), item->minimumSize().height());
    }
    /// Places the rows, or only measures them; gives back their height. The parts of a row share one height, and a part
    /// that is alone in its row has the whole of it.
    int flow(const QRect &room, bool place) const {
        const int n = across(room.width()), each = share(room.width(), n);
        int widest = 0;  // parts that stop growing stand together at the left
        for (const Part &p : parts_) widest = std::max(widest, p.item->maximumSize().width());
        const int step = std::min(each, widest) + spacing();
        int y = room.y();
        QList<QLayoutItem *> row;
        const auto end = [&] {
            if (row.isEmpty()) return;
            const int wide = row.size() == 1 ? room.width() : each;
            int high = 0;
            for (QLayoutItem *item : std::as_const(row)) high = std::max(high, tall(item, std::min(wide, item->maximumSize().width())));
            for (qsizetype i = 0; place && i < row.size(); ++i)
                row[i]->setGeometry({room.x() + int(i) * step, y, std::min(wide, row[i]->maximumSize().width()), high});
            y += high + spacing();
            row.clear();
        };
        for (const Part &p : parts_) {
            if (p.item->isEmpty()) continue;
            const bool alone = whole(p, each);
            if (alone || row.size() == n) end();
            row << p.item;
            if (alone) end();
        }
        end();
        return std::max(0, y - spacing() - room.y());
    }

    const int columns_;
    QList<Part> parts_;
};

}  // namespace pageparts
