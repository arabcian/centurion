#pragma once
// Columns that fit: each as wide as its longest cell and its own name. What is left over goes to one of them, so the
// row of names never ends in the middle of the table, and where it is too narrow the table scrolls instead of cutting.
#include <QEvent>
#include <QHeaderView>
#include <QTableView>
#include <QTableWidget>
#include <QTreeView>

#include <algorithm>

class TableFit final : public QObject {
public:
    /// `grow` takes what is left over; -1 is the last column.
    static void apply(QTableView *view, int grow = -1) { new TableFit(view, view->horizontalHeader(), grow); }
    static void apply(QTreeView *view, int grow = -1) { new TableFit(view, view->header(), grow); }
    /// Shows only the rows with `text` in one of their cells; all of them when it is empty.
    static void filter(QTableWidget *table, const QString &text) {
        for (int row = 0; row < table->rowCount(); ++row) {
            bool match = text.isEmpty();
            for (int column = 0; column < table->columnCount(); ++column) match |= table->item(row, column)->text().contains(text, Qt::CaseInsensitive);
            table->setRowHidden(row, !match);
        }
    }

protected:
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show) fit();
        return false;
    }

private:
    TableFit(QAbstractItemView *view, QHeaderView *header, int grow) : QObject(view), view_(view), header_(header), grow_(grow) {
        header_->setStretchLastSection(false);
        header_->setSectionResizeMode(QHeaderView::ResizeToContents);
        view_->viewport()->installEventFilter(this);
        // The header follows its cells by itself; only the column that grows has to be told.
        connect(header_, &QHeaderView::sectionResized, this, [this](int column) { if (column != grower()) fit(); });
        connect(header_, &QHeaderView::sectionCountChanged, this, [this] { fit(); });
        if (auto *tree = qobject_cast<QTreeView *>(view)) {
            connect(tree, &QTreeView::expanded, this, [this] { fit(); });
            connect(tree, &QTreeView::collapsed, this, [this] { fit(); });
        }
        fit();
    }
    int grower() const { return grow_ < 0 ? header_->count() - 1 : grow_; }
    void fit() {
        const int grow = grower();
        if (busy_ || grow < 0 || grow >= header_->count()) return;
        busy_ = true;
        int others = 0;
        for (int c = 0; c < header_->count(); ++c) if (c != grow) others += header_->sectionSize(c);
        const int own = std::max(header_->sectionSizeHint(grow), view_->sizeHintForColumn(grow));
        header_->setSectionResizeMode(grow, view_->viewport()->width() - others > own ? QHeaderView::Stretch : QHeaderView::ResizeToContents);
        busy_ = false;
    }
    QAbstractItemView *view_;
    QHeaderView *header_;
    const int grow_;
    bool busy_ = false;
};
