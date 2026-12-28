#pragma once
// Experimental Health overview: the verdict as an emblem in the middle, the area cards mirrored left and right of it.
#include "dials.h"
#include "pageparts.h"

#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QPainter>
#include <QPainterPath>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QStyle>
#include <QStyleOptionButton>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace healthboard {

enum class Mark { Fine, Watch, Problem, Unknown, Look };

/// The verdict as a lit seal: a tick, an exclamation mark or a question mark in the colour of the state.
class Seal final : public QWidget {
public:
    static constexpr int MaxDiameter = 280;
    explicit Seal(QWidget *parent = nullptr) : QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    void setMark(Mark mark) { if (mark != mark_) { mark_ = mark; update(); } }
    /// The verdict is of an earlier reading: the seal stands without its light.
    void setFaded(bool on) { if (on != faded_) { faded_ = on; update(); } }
    QSize sizeHint() const override { return {240, 240}; }
    QSize minimumSizeHint() const override { return {120, 132}; }
    static QColor ink(Mark mark) {
        return dials::token(mark == Mark::Fine ? theme::OK : mark == Mark::Watch ? theme::WARN : mark == Mark::Problem ? theme::DANGER
                            : mark == Mark::Look ? theme::INFO : theme::MUTED);
    }
protected:
    void paintEvent(QPaintEvent *) override {
        const double s = std::min({double(width()), double(height()), double(MaxDiameter)});
        const QPointF c(width() / 2.0, height() / 2.0);
        const bool light = dials::light();
        const QColor ink = Seal::ink(mark_), ground = light ? QColor(Qt::white) : dials::token(theme::BG0);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (faded_) p.setOpacity(0.55);
        QRadialGradient halo(c, s * 0.5);
        halo.setColorAt(0.62, dials::alpha(ink, light ? 0.16 : 0.30));
        halo.setColorAt(1, dials::alpha(ink, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(halo);
        if (theme::richGraphics()) p.drawEllipse(c, s * 0.5, s * 0.5);
        p.setPen(QPen(dials::alpha(ink, 0.75), std::max(1.4, s * 0.008), Qt::SolidLine, Qt::RoundCap));
        for (int i = 0; i < 60; ++i) {
            const double a = i * M_PI / 30, from = s * 0.435, to = s * (i % 5 ? 0.458 : 0.482);
            const QPointF d(std::cos(a), std::sin(a));
            p.drawLine(c + d * from, c + d * to);
        }
        const double r = s * 0.365, rim = s * 0.034;
        QRadialGradient face(c - QPointF(0, r * 0.8), r * 2);
        face.setColorAt(0, dials::blend(ink, ground, light ? 0.72 : 0.42));
        face.setColorAt(0.65, dials::blend(ink, ground, light ? 0.88 : 0.80));
        face.setColorAt(1, dials::blend(ink, ground, light ? 0.94 : 0.90));
        QLinearGradient edge(c - QPointF(0, r), c + QPointF(0, r));
        edge.setColorAt(0, dials::blend(ink, Qt::white, 0.60));
        edge.setColorAt(0.5, ink);
        edge.setColorAt(1, dials::blend(ink, Qt::black, 0.50));
        p.setBrush(theme::shade(face));
        p.setPen(QPen(theme::shade(edge), rim));
        p.drawEllipse(c, r, r);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, light ? 90 : 18));
        if (theme::richGraphics()) p.drawEllipse(c - QPointF(0, r * 0.52), r * 0.62, r * 0.30);

        const QColor mark = light ? dials::blend(ink, Qt::black, 0.15) : dials::blend(ink, Qt::white, 0.72);
        const double u = r * 0.36;
        if (mark_ == Mark::Look) {
            glyphs::paint(p, QRectF(c.x() - u * 1.25, c.y() - u * 1.25, u * 2.5, u * 2.5), QStringLiteral("lens"), mark);
            return;
        }
        QPainterPath sign;
        if (mark_ == Mark::Fine) {
            sign.moveTo(c + QPointF(-u, u * 0.05));
            sign.lineTo(c + QPointF(-u * 0.25, u * 0.75));
            sign.lineTo(c + QPointF(u * 1.05, -u * 0.70));
        } else if (mark_ == Mark::Unknown) {
            sign.moveTo(c + QPointF(-u * 0.62, -u * 0.50));
            sign.cubicTo(c + QPointF(-u * 0.55, -u * 1.45), c + QPointF(u * 0.75, -u * 1.40), c + QPointF(u * 0.66, -u * 0.45));
            sign.cubicTo(c + QPointF(u * 0.60, u * 0.05), c + QPointF(0, u * 0.02), c + QPointF(0, u * 0.62));
        } else {
            sign.moveTo(c + QPointF(0, -u * 1.05));
            sign.lineTo(c + QPointF(0, u * 0.40));
        }
        const double wide = std::max(2.4, r * 0.085);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(mark, wide, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(sign);
        if (mark_ != Mark::Fine) {
            p.setPen(Qt::NoPen);
            p.setBrush(mark);
            p.drawEllipse(c + QPointF(0, u * 1.12), wide * 0.68, wide * 0.68);
        }
    }
private:
    Mark mark_ = Mark::Unknown;
    bool faded_ = true;
};

// The live reading and its expiry message share one footprint, even at a wrap boundary.
class TemperatureLabel final : public QLabel {
public:
    TemperatureLabel(const QString &sample, const QString &missing) : sample_(sample), missing_(missing) {
        setObjectName(QStringLiteral("healthTemperature"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        QFont digits = font();
        digits.setFeature("tnum", 1);
        setFont(digits);
#endif
    }
    QSize minimumSizeHint() const override { return {0, fontMetrics().height()}; }
    QSize sizeHint() const override {
        const auto fm = fontMetrics();
        return {std::max(fm.horizontalAdvance(sample_), fm.horizontalAdvance(missing_)), fm.height()};
    }
    int heightForWidth(int width) const override {
        const auto height = [this, width](const QString &s) {
            return fontMetrics().boundingRect(0, 0, std::max(1, width), QWIDGETSIZE_MAX, Qt::TextWordWrap, s).height();
        };
        return std::max(height(sample_), height(missing_));
    }
private:
    const QString sample_, missing_;
};

/// Cards in two columns on each side of the emblem. With less room the emblem stands above four, two or one column.
class Board final : public QWidget {
public:
    static constexpr int WideMinimum = 980;
    /// Not a layout item: it lies over the free column of the cards.
    explicit Board(QWidget *emblem) : grid_(new QGridLayout(this)), emblem_(emblem) {
        emblem_->setParent(this);
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_M);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
    }
    /// Holds the cards alone; the emblem lies over the free column.
    QGridLayout *grid() const { return grid_; }
    void arrange(const QList<QFrame *> &cards, bool measure, int room = QWIDGETSIZE_MAX) {
        const int gap = grid_->spacing(), wide = width();
        const bool around = wide >= WideMinimum && cards.size() > 1;
        const int capacity = around ? 5 : wide >= 760 ? 4 : wide >= 440 ? 2 : 1;
        const int columns = cards.size() == 1 ? 1 : capacity, across = around ? 4 : columns;
        const int n = int(cards.size()), rows = (n + across - 1) / across;
        if (columns != columns_ || cards != cards_) {
            columns_ = columns;
            cards_ = cards;
            while (QLayoutItem *item = grid_->takeAt(0)) delete item;
            const int left = n % across;
            for (int i = 0; i < n; ++i) {
                int at = i % across, span = 1;
                // A short last row keeps both sides: two cards take a side each, a third shares the left one.
                if (around && left && i >= n - left) {
                    if (left <= 2) { span = 2; at = at * 2; }
                    else if (at == 2) span = 2;
                }
                grid_->addWidget(cards.at(i), i / across, around && at > 1 ? at + 1 : at, 1, span);
            }
            for (int c = 0; c < 5; ++c) {
                grid_->setColumnStretch(c, c >= columns ? 0 : around && c == 2 ? 14 : 10);
                grid_->setColumnMinimumWidth(c, c >= columns ? 0 : 1);
            }
        }
        const int middle = around ? std::max(emblem_->minimumSizeHint().width(), int(wide * 0.235)) : wide;
        if (grid_->columnMinimumWidth(2) != (around ? middle : columns > 2)) grid_->setColumnMinimumWidth(2, around ? middle : columns > 2);
        // Measure at the actual column widths. The stretched middle can be wider than its minimum.
        grid_->activate();
        const int centreWidth = around && measure ? centreRect().width() : middle;
        const int seal = std::max(emblem_->minimumSizeHint().height(), emblem_->heightForWidth(std::max(1, centreWidth)));
        QList<int> heights(rows, 0);
        int tallest = 0;
        if (measure && n) {
            for (int i = 0; i < n; ++i) {
                QFrame *card = cards.at(i);
                const QSize need = card->minimumSizeHint();
                int &row = heights[i / across];
                row = std::max({row, need.height(), card->heightForWidth(std::max(card->width(), need.width()))});
                tallest = std::max(tallest, row);
            }
            if (around) tallest = std::max(tallest, (seal - (rows - 1) * gap + rows - 1) / rows);
        }
        // Keep matching rows unless equalizing them would force the wide board to scroll.
        const int gaps = std::max(0, rows - 1) * gap;
        if (!around || rows * tallest + gaps <= room) heights.fill(tallest);
        const int stack = std::accumulate(heights.cbegin(), heights.cend(), gaps);
        for (int r = 0; r < std::max(rows, grid_->rowCount()); ++r) {
            // Setting an identical minimum invalidates the layout again in some Qt versions.
            if (const int height = r < rows ? heights.at(r) : 0; grid_->rowMinimumHeight(r) != height) grid_->setRowMinimumHeight(r, height);
            if (grid_->rowStretch(r) != (r < rows)) grid_->setRowStretch(r, r < rows);
        }
        const int top = around || !n ? 0 : seal + gap;
        if (grid_->contentsMargins().top() != top) grid_->setContentsMargins(0, top, 0, 0);
        const int least = around || !n ? std::max(seal, stack) : top + stack;
        if (minimumHeight() != least) setMinimumHeight(least);
        rows_ = rows;
        grid_->activate();
        place();
    }
    QSize sizeHint() const override { return {900, minimumHeight()}; }
    QSize minimumSizeHint() const override { return {260, minimumHeight()}; }
protected:
    bool event(QEvent *e) override {
        const bool done = QWidget::event(e);
        if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest) place();
        return done;
    }
private:
    void place() {
        if (!rows_ || columns_ != 5) {
            const int wide = !rows_ ? std::min(width(), 460) : width();
            emblem_->setGeometry((width() - wide) / 2, 0, wide, rows_ ? grid_->contentsMargins().top() - grid_->spacing() : height());
            return;
        }
        const QRect centre = centreRect();
        if (centre.isValid()) emblem_->setGeometry(centre);
    }
    QRect centreRect() const {
        const QRect left = grid_->cellRect(0, 1), right = grid_->cellRect(0, 3);
        const int inset = std::max(left.right() + 1, width() - right.left()) + grid_->spacing();
        return {inset, 0, width() - 2 * inset, height()};
    }
    QGridLayout *grid_;
    QWidget *emblem_;
    QList<QFrame *> cards_;
    int columns_ = 0, rows_ = 0;
};

/// One subject of a check as a wide key: its picture on the outer edge, its result on the inner one.
class Cell final : public QPushButton {
public:
    /// `side`: -1 stands left of the emblem, 1 right of it, 0 under it.
    Cell(const QString &glyph, const QString &name, int side) : glyph_(glyph), side_(side) {
        setText(QString(name).replace(QLatin1Char('&'), QStringLiteral("&&")));
        setAccessibleName(name);
        setObjectName(QStringLiteral("scanCell"));
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumHeight(44);
        setMaximumHeight(110);
        name_ = name;
    }
    void setResult(const QString &text, const char *const &ink) {
        result_ = text;
        ink_ = &ink;
        setAccessibleDescription(text);
        update();
    }
    QSize sizeHint() const override { return {240, 72}; }
    QSize minimumSizeHint() const override { return {150, 44}; }
protected:
    void paintEvent(QPaintEvent *) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        QPainter p(this);
        style()->drawControl(QStyle::CE_PushButton, &option, &p, this);
        const double size = std::min(42.0, height() - 14.0);
        const QRectF box = QRectF(rect()).adjusted(16, 0, -16, 0);
        const bool right = side_ > 0;
        if (!isEnabled()) p.setOpacity(0.55);
        dials::tile(p, QRectF(right ? box.right() - size : box.left(), (height() - size) / 2, size, size), glyph_, glyphs::ink(glyph_));
        p.setRenderHint(QPainter::Antialiasing);
        QRectF line = box.adjusted(right ? 0 : size + 13, 0, right ? -(size + 13) : 0, 0);
        QFont f = font();
        f.setWeight(QFont::DemiBold);
        p.setFont(f);
        const QFontMetricsF m(f);
        const double said = result_.isEmpty() ? 0 : std::min(line.width() * 0.5, m.horizontalAdvance(result_) + 2);
        p.setPen(dials::token(*ink_));
        if (said > 0) p.drawText(line, int(right ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter, m.elidedText(result_, Qt::ElideRight, said));
        line.adjust(right ? said + 10 : 0, 0, right ? 0 : -said - 10, 0);
        p.setPen(dials::token(theme::FG));
        p.drawText(line, int(right ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, m.elidedText(name_, Qt::ElideRight, line.width()));
    }
private:
    QString glyph_, name_, result_;
    int side_;
    const char *const *ink_ = &theme::FG_DIM;
};

/// The subjects of a check, half of them on each side of the emblem that starts it; an odd last one under the button.
/// Three rows, so the report has its place under them: more than three a side stand in two columns there. With less room
/// each side is one column, then the emblem stands above two columns, then above one.
class Deck final : public QWidget {
public:
    Deck(const QList<std::pair<QString, QString>> &subjects, const QString &title, const QString &note, QPushButton *start)
        : grid_(new QGridLayout(this)), centre_(new QFrame), middle_(new QVBoxLayout(centre_)) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_S);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
        centre_->setObjectName(QStringLiteral("healthEmblem"));
        centre_->setProperty("tint", "cpu");
        centre_->setParent(this);
        middle_->setContentsMargins(16, 8, 16, 8);
        middle_->setSpacing(6);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        seal_ = new Seal;
        seal_->setMark(Mark::Look);
        seal_->setFaded(false);
        seal_->setMinimumSize(90, 90);
        middle_->addWidget(seal_, 1);
        title_ = new QLabel(title);
        title_->setProperty("role", "hero");
        note_ = new QLabel(note);
        note_->setProperty("role", "muted");
        for (QLabel *l : {title_, note_}) {
            l->setAlignment(Qt::AlignCenter);
            l->setWordWrap(true);
            middle_->addWidget(l);
        }
        if (start) {
            start->setObjectName(QStringLiteral("btnAccent"));
            start->setProperty("pill", true);
            middle_->addWidget(start, 0, Qt::AlignHCenter);
        }
        const int half = int(subjects.size()) / 2;
        for (int i = 0; i < subjects.size(); ++i) {
            const bool odd = i == 2 * half;
            auto *cell = new Cell(subjects.at(i).first, subjects.at(i).second, odd ? 0 : i < half ? -1 : 1);
            cell->setParent(this);
            cells_ << cell;
            if (odd) { cell->setFixedHeight(44); middle_->addWidget(cell); }
        }
        arrange();
    }
    const QList<Cell *> &cells() const { return cells_; }
    Seal *seal() const { return seal_; }
    void say(const QString &title, const QString &note) { title_->setText(title); if (!note.isNull()) note_->setText(note); }
    QLabel *note() const { return note_; }
    /// Extra controls under the start button.
    void addToCentre(QWidget *w) { middle_->insertWidget(middle_->count() - 1, w, 0, Qt::AlignHCenter); }
    QSize minimumSizeHint() const override { return {320, grid_->minimumSize().height()}; }
    QSize sizeHint() const override { return {1200, minimumSizeHint().height()}; }
    bool hasHeightForWidth() const override { return false; }  // the emblem takes what the rows leave, not more
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) arrange();
        return QWidget::event(e);
    }
private:
    void arrange() {
        const int mode = !isVisible() || width() >= 900 ? 1 : width() >= 480 ? 2 : 3;
        const int half = int(cells_.size()) / 2, columns = mode == 1 && half > 3 && (!isVisible() || width() >= 1150) ? 2 : 1;
        if (mode == mode_ && columns == columns_) return;
        mode_ = mode;
        columns_ = columns;
        while (QLayoutItem *item = grid_->takeAt(0)) delete item;
        for (int c = 0; c < 5; ++c) { grid_->setColumnStretch(c, 0); grid_->setColumnMinimumWidth(c, 0); }
        for (int row = 0; row < grid_->rowCount(); ++row) { grid_->setRowStretch(row, 0); grid_->setRowMinimumHeight(row, 0); }
        const int rows = (half + columns - 1) / columns;
        const auto put = [this](Cell *cell, int row, int column) { grid_->addWidget(cell, row, column); };
        for (int i = 0; i < half; ++i) {
            if (mode == 1) { put(cells_[i], i / columns, i % columns); put(cells_[i + half], i / columns, columns + 1 + i % columns); }
            else if (mode == 2) { put(cells_[i], i + 1, 0); put(cells_[i + half], i + 1, 1); }
            else { put(cells_[i], i + 1, 0); put(cells_[i + half], i + 1 + half, 0); }
        }
        if (mode == 1) {
            grid_->addWidget(centre_, 0, columns, rows, 1);
            for (int c = 0; c <= 2 * columns; ++c) {
                grid_->setColumnStretch(c, c == columns ? 20 : 26 / columns);
                grid_->setColumnMinimumWidth(c, 1);
            }
            // One height whatever the subjects are: the report under it starts at the same place on every tab.
            for (int row = 0; row < rows; ++row) { grid_->setRowStretch(row, 1); grid_->setRowMinimumHeight(row, rows > 3 ? 44 : 76); }
        } else {
            grid_->addWidget(centre_, 0, 0, 1, mode == 2 ? 2 : 1);
            for (int c = 0; c < (mode == 2 ? 2 : 1); ++c) grid_->setColumnStretch(c, 1);
            grid_->setRowStretch(0, 1);
        }
        updateGeometry();
    }
    QGridLayout *grid_;
    QFrame *centre_;
    QVBoxLayout *middle_;
    Seal *seal_;
    QLabel *title_, *note_;
    QList<Cell *> cells_;
    int mode_ = 0, columns_ = 0;
};

}  // namespace healthboard
