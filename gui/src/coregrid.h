#pragma once
// One cell per processor core, a line per CCD: which core differs from the others is seen at once.
#include "dials.h"

#include <QCoreApplication>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QToolTip>

class CoreGrid final : public QWidget {
public:
    struct Cell {
        QString name;   ///< "C3"
        QString group;  ///< "CCD0"; empty where the processor has one group
        std::optional<double> value;
        QString text;   ///< the value as it is read; "–" stands for none
        QString tip;
        bool alarm = false;  ///< past a limit: outlined
        QString brief = {};  ///< the name where the cells are narrow: "C3"
    };
    explicit CoreGrid(QWidget *parent = nullptr) : QWidget(parent) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAccessibleName(QCoreApplication::translate("CoreGrid", "Processor cores"));
    }
    /// Large cells with the name over the value, for a card that has room.
    /// The cells grow with the card up to a limit.
    void setRoomy() { roomy_ = true; setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding); place(); update(); }
    /// Cells of one group stand together. `full`: the value whose cell has the full colour.
    void setCells(const QList<Cell> &cells, double full, bool names = true) {
        cells_ = cells;
        full_ = full;
        names_ = names;
        if (chosen_ >= cells_.size()) chosen_ = -1;
        QStringList all;
        for (const Cell &c : cells_) all << QString(c.group + QLatin1Char(' ') + c.name).trimmed() + QStringLiteral(": ") + shown(c);
        all_ = all.join(QStringLiteral("; "));
        setAccessibleDescription(all_);
        place();
        update();
    }
    int columns() const { return columns_; }
    QSize sizeHint() const override { return {400, roomy_ ? maximumHeight() : minimumHeight()}; }
    QSize minimumSizeHint() const override { return {120, minimumHeight()}; }
protected:
    void resizeEvent(QResizeEvent *) override { place(); }
    void changeEvent(QEvent *e) override { QWidget::changeEvent(e); if (e->type() == QEvent::FontChange) place(); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QFontMetrics fm(font());
        QFont strong = font();
        if (!theme::displayFamily().isEmpty()) strong.setFamily(theme::displayFamily());
        strong.setWeight(QFont::DemiBold);
        const QFontMetrics sm(strong);
        QString before;
        for (int i = 0; i < cells_.size(); ++i) {
            const Cell &c = cells_.at(i);
            const QRectF box = boxes_.at(i);
            if (!c.group.isEmpty() && c.group != before) {
                p.setFont(font());
                p.setPen(dials::token(theme::FG_DIM));
                if (above_) p.drawText(QRectF(box.left(), box.top() - above_, wide_, above_), Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(c.group, Qt::ElideRight, int(wide_)));
                else p.drawText(QRectF(0, box.top(), label_ - 6, box.height()), Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(c.group, Qt::ElideRight, label_ - 6));
            }
            before = c.group;
            const QColor ink = dials::token(c.alarm && roomy_ ? theme::WARN : hue(c.group));
            const double share = c.value && full_ > 0 ? std::clamp(std::abs(*c.value) / full_, 0.0, 1.0) : 0;
            p.setPen(QPen(c.alarm ? dials::token(theme::WARN) : dials::alpha(ink, 0.30 + 0.25 * share), c.alarm ? 1.6 : 1));
            p.setBrush(c.value ? dials::alpha(ink, 0.08 + 0.34 * share) : dials::pit());
            const double round = small_ ? 3 : 7;
            p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), round, round);
            if (i == chosen_ && hasFocus()) {
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(dials::token(theme::ACCENT), 1.6));
                p.drawRoundedRect(box.adjusted(1.5, 1.5, -1.5, -1.5), round, round);
            }
            if (small_) continue;
            const QString text = shown(c);
            if (roomy_) {  // the name on top, the value under it, its unit quieter
                const QRectF in = box.adjusted(10, 7, -6, -7);
                p.setFont(font());
                p.setPen(dials::token(theme::FG_DIM));
                p.drawText(in, Qt::AlignLeft | Qt::AlignTop, fm.elidedText(fits_ || c.brief.isEmpty() ? c.name : c.brief, Qt::ElideRight, int(in.width())));
                const qsizetype cut = c.value ? text.lastIndexOf(QLatin1Char(' ')) : -1;
                const QString number = cut < 0 ? text : text.left(cut), unit = cut < 0 ? QString() : text.mid(cut + 1);
                QFont large = strong;
                large.setPointSizeF(strong.pointSizeF() + (box.height() >= 72 ? 3 : 1.5));
                const QFontMetrics lm(large);
                p.setFont(large);
                p.setPen(dials::token(c.value ? theme::FG : theme::MUTED));
                p.drawText(in, Qt::AlignLeft | Qt::AlignBottom, lm.elidedText(number, Qt::ElideRight, int(in.width())));
                const int from = lm.horizontalAdvance(number) + 5;
                if (!unit.isEmpty() && from + fm.horizontalAdvance(unit) <= in.width()) {
                    p.setFont(font());
                    p.setPen(dials::token(theme::FG_DIM));
                    p.drawText(QPointF(in.left() + from, in.bottom() - lm.descent()), unit);
                }
                continue;
            }
            const bool name = names_ && fits_ && !c.name.isEmpty();
            if (name) {
                p.setFont(font());
                p.setPen(dials::token(theme::FG_DIM));
                p.drawText(box.adjusted(8, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, c.name);
            }
            p.setFont(strong);
            p.setPen(dials::token(c.value ? theme::FG : theme::MUTED));
            p.drawText(box.adjusted(4, 0, name ? -8 : -4, 0), int(name ? Qt::AlignRight : Qt::AlignHCenter) | Qt::AlignVCenter, sm.elidedText(text, Qt::ElideRight, int(box.width()) - 8));
        }
    }
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip) {
            const int i = at(static_cast<QHelpEvent *>(e)->pos());
            if (i < 0) QToolTip::hideText();
            else QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), words(i), this, boxes_.at(i).toRect());
            return true;
        }
        return QWidget::event(e);
    }
    void mousePressEvent(QMouseEvent *e) override {
        const int i = at(e->position().toPoint());
        if (i >= 0) choose(i);
        else QWidget::mousePressEvent(e);
    }
    void focusOutEvent(QFocusEvent *e) override { QWidget::focusOutEvent(e); update(); }
    void keyPressEvent(QKeyEvent *e) override {
        const int k = e->key(), n = int(cells_.size());
        const int by = k == Qt::Key_Left ? -1 : k == Qt::Key_Right ? 1 : k == Qt::Key_Up ? -columns_ : k == Qt::Key_Down ? columns_ : 0;
        if (!n || (!by && k != Qt::Key_Home && k != Qt::Key_End)) { QWidget::keyPressEvent(e); return; }
        choose(k == Qt::Key_End ? n - 1 : k == Qt::Key_Home || chosen_ < 0 ? 0 : std::clamp(chosen_ + by, 0, n - 1));
    }
private:
    static QString shown(const Cell &c) { return c.text.isEmpty() || !c.value ? QStringLiteral("–") : c.text; }
    QString words(int i) const {
        const Cell &c = cells_.at(i);
        return QString(c.group + QLatin1Char(' ') + c.name).trimmed() + QStringLiteral(": ") + shown(c) + (c.tip.isEmpty() ? QString() : QLatin1Char('\n') + c.tip);
    }
    const char *hue(const QString &group) const {
        const char *const inks[] = {theme::INFO, theme::PURPLE, theme::OK, theme::ACCENT};
        return inks[std::max<qsizetype>(0, groups_.indexOf(group)) % 4];
    }
    void choose(int i) {
        chosen_ = i;
        setAccessibleDescription(words(i) + QStringLiteral(". ") + all_);
        QToolTip::showText(mapToGlobal(boxes_.at(i).bottomLeft().toPoint()), words(i), this);
        update();
    }
    int at(const QPoint &p) const {
        for (int i = 0; i < boxes_.size(); ++i) if (boxes_.at(i).contains(p)) return i;
        return -1;
    }
    void place() {
        groups_.clear();
        for (const Cell &c : std::as_const(cells_)) if (!groups_.contains(c.group)) groups_ << c.group;
        const QFontMetrics fm(font());
        label_ = 0;
        for (const QString &g : std::as_const(groups_)) if (!g.isEmpty()) label_ = std::max(label_, std::min(fm.horizontalAdvance(g) + 14, 110));
        small_ = cells_.size() > 64;
        int widest = 44;
        QFont strong = font();
        strong.setWeight(QFont::DemiBold);
        for (const Cell &c : std::as_const(cells_)) widest = std::max(widest, QFontMetrics(strong).horizontalAdvance(shown(c)) + 14);
        above_ = 0;
        if (roomy_ && !small_) { placeRoomy(widest); return; }
        const int gap = 4, room = std::max(40, width() - label_);
        const int tall = small_ ? 16 : std::max(28, fm.height() + 12);
        columns_ = small_ ? std::max(8, (room + gap) / 26) : (room + gap) / 8 >= widest + gap ? 8 : (room + gap) / 4 >= widest + gap ? 4 : 2;
        const double wide = double(room - (columns_ - 1) * gap) / columns_;
        // Either every cell has room for its name or none shows it.
        fits_ = std::all_of(cells_.cbegin(), cells_.cend(), [&](const Cell &c) { return fm.horizontalAdvance(c.name) + QFontMetrics(strong).horizontalAdvance(shown(c)) + 20 <= wide; });
        boxes_.clear();
        double y = 0;
        int column = 0;
        for (int i = 0; i < cells_.size(); ++i) {
            if (i && (column == columns_ || cells_.at(i).group != cells_.at(i - 1).group)) { y += tall + gap; column = 0; }
            boxes_ << QRectF(label_ + column * (wide + gap), y, wide, tall);
            ++column;
        }
        const int need = cells_.isEmpty() ? 0 : int(y) + tall;
        if (minimumHeight() != need) { setMinimumHeight(need); setMaximumHeight(std::max(1, need)); updateGeometry(); }
    }
    // Large cells: the groups stand side by side where each has room for four cells in a row, else one under the other.
    void placeRoomy(int widest) {
        const QFontMetrics fm(font());
        const int gap = 5, apart = 14, floor = std::max(56, 2 * fm.height() + 26), least = std::max(68, widest + 12), many = int(groups_.size());
        const bool titled = many > 1 || (many == 1 && !groups_.constFirst().isEmpty());
        const bool beside = many > 1 && many <= 4 && (width() - (many - 1) * apart) / many >= 4 * least + 3 * gap;
        above_ = titled ? fm.height() + 6 : 0;
        label_ = 0;
        wide_ = beside ? double(width() - (many - 1) * apart) / many : width();
        columns_ = (wide_ + gap) / 8 >= least + gap && !beside ? 8 : (wide_ + gap) / 4 >= least + gap ? 4 : 2;
        int largest = 1;  // a short group fills its line
        for (const QString &g : std::as_const(groups_)) largest = std::max(largest, int(std::count_if(cells_.cbegin(), cells_.cend(), [&g](const Cell &c) { return c.group == g; })));
        columns_ = std::min(columns_, largest);
        const double wide = (wide_ - (columns_ - 1) * gap) / columns_;
        fits_ = std::all_of(cells_.cbegin(), cells_.cend(), [&](const Cell &c) { return fm.horizontalAdvance(c.name) + 16 <= wide; });
        int rows = 0, titles = 0;
        for (const QString &g : std::as_const(groups_)) {
            const int cells = int(std::count_if(cells_.cbegin(), cells_.cend(), [&g](const Cell &c) { return c.group == g; })), lines = (cells + columns_ - 1) / columns_;
            rows = beside ? std::max(rows, lines) : rows + lines;
            titles = beside ? 1 : titles + 1;
        }
        if (!rows) { boxes_.clear(); return; }
        const int high = std::max(floor, std::clamp(int(wide * 0.8), 88, 130));
        const int fixed = titles * above_ + (rows - 1) * gap, lowest = fixed + rows * floor, most = fixed + rows * high;
        const int tall = std::clamp((height() - fixed) / rows, floor, high);
        boxes_.clear();
        double y = above_, left = 0;
        int column = 0;
        for (int i = 0; i < cells_.size(); ++i) {
            if (i && cells_.at(i).group != cells_.at(i - 1).group) {
                column = 0;
                if (beside) { y = above_; left += wide_ + apart; }
                else y += tall + gap + above_;
            } else if (i && column == columns_) { y += tall + gap; column = 0; }
            boxes_ << QRectF(left + column++ * (wide + gap), y, wide, tall);
        }
        if (minimumHeight() != lowest || maximumHeight() != most) { setMinimumHeight(lowest); setMaximumHeight(most); updateGeometry(); }
    }
    QList<Cell> cells_;
    QList<QRectF> boxes_;
    QStringList groups_;
    QString all_;
    double full_ = 1;
    int columns_ = 8, chosen_ = -1, label_ = 0;
    bool names_ = true, small_ = false;
    bool roomy_ = false;
    int above_ = 0;     // the line of a group's name over its cells
    double wide_ = 0;   // the width of one group
    bool fits_ = false;  // the names have room beside the values
};
