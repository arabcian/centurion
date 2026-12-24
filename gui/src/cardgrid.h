#pragma once
// Cards beside each other in as many equal columns as fit, and the parts every card of the Diagnostics pages has.
#include "pageparts.h"

namespace cards {

/// `least`: the narrowest a card may get; `most`: the largest number of columns. The columns always divide the cards
/// evenly where that is possible, so no row is left with a hole.
class Grid final : public QWidget {
public:
    Grid(int least, int most, QWidget *parent = nullptr) : QWidget(parent), grid_(new QGridLayout(this)), least_(least), most_(most) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_S);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
    }
    /// `growing`: its row takes the spare height.
    void add(QWidget *card, bool growing = false) {
        card->setParent(this);
        card->installEventFilter(this);
        parts_.append({card, growing});
        columns_ = 0;
        place();
    }
    int columns() const { return columns_; }
    QSize minimumSizeHint() const override { return {std::min(least_, 200), grid_->minimumSize().height()}; }
    QSize sizeHint() const override { return minimumSizeHint(); }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) place();
        return QWidget::event(e);
    }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::ShowToParent || e->type() == QEvent::HideToParent) { columns_ = 0; place(); }
        return false;
    }
private:
    struct Part { QWidget *card; bool growing; };
    void place() {
        QList<Part> shown;
        for (const Part &p : std::as_const(parts_)) if (!pageparts::dropped(p.card)) shown << p;
        if (shown.isEmpty()) return;
        const int n = int(shown.size());
        int columns = std::clamp((width() + theme::GAP_S) / (least_ + theme::GAP_S), 1, std::min(most_, n));
        while (columns > 2 && n % columns) --columns;
        if (columns == columns_) return;
        columns_ = columns;
        for (const Part &p : std::as_const(parts_)) grid_->removeWidget(p.card);
        for (int c = 0; c < std::max(most_, grid_->columnCount()); ++c) { grid_->setColumnStretch(c, c < columns); grid_->setColumnMinimumWidth(c, c < columns); }
        for (int r = 0; r < grid_->rowCount(); ++r) grid_->setRowStretch(r, 0);
        for (int i = 0; i < n; ++i) {
            const bool alone = i == n - 1 && i % columns == 0;  // the last one takes the whole row
            grid_->addWidget(shown.at(i).card, i / columns, i % columns, 1, alone ? columns : 1);
            if (shown.at(i).growing) grid_->setRowStretch(i / columns, 1);
        }
        updateGeometry();
    }
    QGridLayout *grid_;
    QList<Part> parts_;
    const int least_, most_;
    int columns_ = 0;
};

inline QLabel *title(const QString &text) {
    auto *l = new QLabel(text);
    l->setProperty("role", "cardTitle");
    return l;
}
inline QLabel *remark(const QString &text = {}) {
    auto *l = new QLabel(text);
    l->setProperty("role", "sensorDetail");
    l->setWordWrap(true);
    return l;
}

/// A titled card. `aside` stands dim beside the title.
class Card final : public QFrame {
public:
    explicit Card(const QString &name, const QString &aside = {}, QWidget *parent = nullptr) : QFrame(parent), body_(new QVBoxLayout(this)) {
        setObjectName(QStringLiteral("healthCard"));
        body_->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
        body_->setSpacing(theme::GAP_S);
        auto *line = new QHBoxLayout;
        line->setSpacing(theme::GAP_S);
        name_ = title(name);
        aside_ = remark(aside);
        aside_->setWordWrap(false);
        aside_->setMinimumWidth(1);
        line->addWidget(name_);
        line->addWidget(aside_, 1);
        body_->addLayout(line);
        line_ = line;
    }
    /// Stands at the right end of the title's line.
    void addKey(QWidget *key) { line_->addWidget(key); }
    QVBoxLayout *body() const { return body_; }
    void setTitle(const QString &text) { name_->setText(text); }
    void setAside(const QString &text) { aside_->setText(text); }
private:
    QVBoxLayout *body_;
    QHBoxLayout *line_;
    QLabel *name_, *aside_;
};

}  // namespace cards
