#pragma once
// Parts the Experimental hardware pages share: the action bar, reading tiles, the round dial over a number field,
// the stepper field and page tabs with equal corners. Layout and painting only.
#include "dials.h"
#include "livetiles.h"
#include "theme.h"

#include <cmath>
#include <QComboBox>
#include <QStyleOption>
#include <QStylePainter>
#include <QPushButton>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QHeaderView>
#include <QPointer>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTextDocument>
#include <QTextLayout>
#include <QHelpEvent>
#include <QPainter>
#include <QStyle>
#include <QToolTip>
#include <QTreeWidget>
#include <QWheelEvent>

namespace pageparts {

/// A row of controls that keeps its own size inside an action bar or a tab corner.
inline QWidget *strip(std::initializer_list<QWidget *> parts, int spacing = theme::GAP_S) {
    auto *host = new QWidget;
    auto *row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(spacing);
    for (QWidget *part : parts) if (part) row->addWidget(part, 0, Qt::AlignVCenter);
    return host;
}

/// A scrolling page keeps its middle: what the bar takes at the right is left free at the left too.
inline QScrollArea *even(QScrollArea *area) {
    QObject::connect(area->verticalScrollBar(), &QScrollBar::rangeChanged, area, [area](int, int max) {
        QLayout *page = area->widget() ? area->widget()->layout() : nullptr;
        if (!page) return;
        QMargins m = page->contentsMargins();
        const int bar = max > 0 || area->verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOn ? area->verticalScrollBar()->sizeHint().width() : 0;
        if (m.left() == m.right() + bar) return;
        m.setLeft(m.right() + bar);
        page->setContentsMargins(m);
    });
    return area;
}

/// Hidden by the page, not merely not shown yet.
inline bool dropped(const QWidget *w) { return !w || (w->isHidden() && w->testAttribute(Qt::WA_WState_ExplicitShowHide)); }

/// The pages that show the keyboard give it one place and size: equal panels beside it, one row above and one below.
inline constexpr int KEYBOARD_SIDE = 304, KEYBOARD_MIDDLE = 600;

/// A remark in a strip: one line while it fits `limit`, else as many as it needs.
class Note final : public QLabel {
public:
    explicit Note(int limit = 360) : limit_(limit) { setWordWrap(true); }
    QSize sizeHint() const override {
        ensurePolished();
        int wide = 0;
        for (const QString &line : text().split(QLatin1Char('\n'))) wide = std::max(wide, fontMetrics().horizontalAdvance(line) + 4);
        wide = std::min(wide, limit_);
        return {wide, heightForWidth(wide)};
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
private:
    const int limit_;
};

/// A remark that always takes one line: what does not fit is cut with "…" and stands in the tooltip. For places where
/// a text that changes must not move what is under it.
class Line : public QLabel {
public:
    Line() { setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); setAlignment(Qt::AlignCenter); }
    QSize sizeHint() const override { ensurePolished(); return {200, fontMetrics().height() + 4}; }
    QSize minimumSizeHint() const override { return {40, sizeHint().height()}; }
    bool hasHeightForWidth() const override { return false; }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip && toolTip().isEmpty() && fontMetrics().horizontalAdvance(plain()) > width() - lead_)
            QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), QStringLiteral("<div style='max-width:420px;'>%1</div>").arg(plain().toHtmlEscaped()), this);
        return QLabel::event(e);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        style()->drawItemText(&p, rect().adjusted(lead_, 0, 0, 0), int(alignment()), palette(), isEnabled(), fontMetrics().elidedText(plain(), Qt::ElideRight, width() - lead_), foregroundRole());
    }
    int lead_ = 0;  ///< room kept free before the text
private:
    QString plain() const { return text().simplified(); }
};

/// The same with a second line where one is too short for it.
class TwoLines final : public Line {
public:
    QSize sizeHint() const override { return {200, Line::sizeHint().height() + (lines() - 1) * fontMetrics().lineSpacing()}; }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Resize && lines() != lines_) { lines_ = lines(); updateGeometry(); }
        return Line::event(e);
    }
    void paintEvent(QPaintEvent *e) override {
        if (lines() == 1) return Line::paintEvent(e);
        QTextLayout words(text().simplified(), font());
        QPainter p(this);
        p.setPen(palette().color(foregroundRole()));
        words.beginLayout();
        const QTextLine first = words.createLine();
        QTextLine(first).setLineWidth(width());
        words.endLayout();
        const int end = first.textStart() + first.textLength(), high = fontMetrics().lineSpacing(), top = (height() - 2 * high) / 2;
        p.drawText(QRect(0, top, width(), high), alignment(), words.text().left(end).trimmed());
        p.drawText(QRect(0, top + high, width(), high), alignment(), fontMetrics().elidedText(words.text().mid(end).trimmed(), Qt::ElideRight, width()));
    }
private:
    int lines() const { return fontMetrics().horizontalAdvance(text().simplified()) > width() ? 2 : 1; }
    int lines_ = 1;
};

/// A reading for ActionBar::readings(): as wide as its text and the gap before it, nothing while it is empty, cut
/// with "…" (all of it in the tooltip) where the row ends.
class Reading final : public Line {
public:
    Reading() { lead_ = theme::GAP_S; setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed); setAlignment(Qt::AlignLeft | Qt::AlignVCenter); }
    QSize sizeHint() const override {
        ensurePolished();
        const QString words = text().simplified();
        return {words.isEmpty() ? 0 : fontMetrics().horizontalAdvance(words) + 4 + theme::GAP_S, fontMetrics().height() + 4};
    }
    QSize minimumSizeHint() const override { return {std::min(48, sizeHint().width()), sizeHint().height()}; }
};

/// Two sets of controls for one place, of which one is shown. The place is as large as the larger set, so the row
/// around it does not move when they change.
class Swap final : public QStackedWidget {
public:
    Swap(QWidget *first, QWidget *second, Qt::Alignment side) {
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        for (QWidget *part : {first, second}) {
            auto *page = new QWidget;
            auto *row = new QHBoxLayout(page);
            row->setContentsMargins(0, 0, 0, 0);
            row->addWidget(part, 0, side | Qt::AlignVCenter);
            addWidget(page);
        }
    }
};

/// A group that takes more lines when a bar has no room for it on one.
class Folding : public QWidget {
public:
    virtual void fold(int room) = 0;
    virtual int narrow() const = 0;  ///< the least width it can take
};

/// The primary action with its two companions, which are equally wide, so the primary stays on the middle axis.
/// Without room for three beside each other the companions stand under it. Without a second companion its place stays free.
class Keys final : public Folding {
public:
    Keys(QWidget *before, QWidget *primary, QWidget *after) : sides_{before, after ? after : new QWidget}, single_(!after), primary_(primary), grid_(new QGridLayout(this)) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_S);
        place();
    }
    void fold(int room) override {
        const bool two = room < 2 * side() + own(primary_) + 2 * theme::GAP_S, even = !two || room >= 2 * side() + theme::GAP_S;
        if (even != even_) {
            even_ = even;
            for (QWidget *w : sides_) w->setMinimumWidth(even ? side() : 0);
        }
        if (two == two_) return;
        two_ = two;
        place();
    }
    int narrow() const override { return std::max(sides_[0]->sizeHint().width() + sides_[1]->sizeHint().width() + theme::GAP_S, own(primary_)); }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show) {
            const int wide = side();
            if (even_) for (QWidget *w : sides_) if (w->minimumWidth() != wide) w->setMinimumWidth(wide);
        }
        return QWidget::event(e);
    }
private:
    static int own(const QWidget *w) { return std::max(w->sizeHint().width(), w->minimumWidth()); }
    int side() const { return std::max(sides_[0]->sizeHint().width(), sides_[1]->sizeHint().width()); }
    void place() {
        for (QWidget *w : {sides_[0], primary_, sides_[1]}) grid_->removeWidget(w);
        if (two_) {
            grid_->addWidget(primary_, 0, 0, 1, 2, Qt::AlignCenter);
            if (single_) grid_->addWidget(sides_[0], 1, 0, 1, 2, Qt::AlignCenter);
            else for (int i : {0, 1}) grid_->addWidget(sides_[i], 1, i, Qt::AlignVCenter);
        } else {
            int column = 0;
            for (QWidget *w : {sides_[0], primary_, sides_[1]}) grid_->addWidget(w, 0, column++, Qt::AlignVCenter);
        }
    }
    QWidget *sides_[2];
    const bool single_;
    QWidget *primary_;
    QGridLayout *grid_;
    bool two_ = false, even_ = true;
};

/// Switches or tiles in one line, in two columns (an even number of them), or under each other.
class FoldRow final : public Folding {
public:
    explicit FoldRow(const QList<QWidget *> &parts, int spacing = theme::GAP_L) : parts_(parts), columns_(int(parts.size())), grid_(new QGridLayout(this)) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setHorizontalSpacing(spacing);
        grid_->setVerticalSpacing(theme::GAP_XS);
        place();
    }
    void fold(int room) override {
        int columns = 1;
        for (int c : {int(parts_.size()), parts_.size() % 2 ? 1 : 2}) if (wide(c) <= room) { columns = c; break; }
        if (columns == columns_) return;
        columns_ = columns;
        place();
    }
    int narrow() const override { return wide(1); }
    QSize sizeHint() const override { return {wide(columns_), grid_->sizeHint().height()}; }
    QSize minimumSizeHint() const override { return {narrow(), grid_->minimumSize().height()}; }
protected:
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        if (!qobject_cast<QFrame *>(parentWidget())) fold(width());  // in a bar, the bar decides
    }
private:
    int wide(int columns) const {
        int sum = (columns - 1) * grid_->horizontalSpacing();
        for (int c = 0; c < columns; ++c) {
            int own = 0;
            for (int i = c; i < parts_.size(); i += columns) own = std::max(own, std::max(parts_.at(i)->sizeHint().width(), parts_.at(i)->minimumWidth()));
            sum += own;
        }
        return sum;
    }
    void place() {
        for (QWidget *w : parts_) grid_->removeWidget(w);
        for (int i = 0; i < parts_.size(); ++i) grid_->addWidget(parts_.at(i), i / columns_, i % columns_);
        updateGeometry();
    }
    const QList<QWidget *> parts_;
    int columns_;
    QGridLayout *grid_;
};

/// The one action a page is for.
inline QPushButton *primary(QPushButton *key) {
    key->setObjectName(QStringLiteral("btnAccent"));
    key->setProperty("pill", true);
    key->setMinimumWidth(180);
    return key;
}

/// Text that belongs to the whole page stands on its middle axis.
inline void centred(std::initializer_list<QLabel *> labels) { for (QLabel *l : labels) l->setAlignment(Qt::AlignCenter); }

/// The bar under a page: what takes away at the left, the page's one primary action in the exact middle, the
/// rest at the right. Too narrow for that, the middle gets a row of its own, then every group does.
class ActionBar final : public QFrame {
public:
    ActionBar(QWidget *left, QWidget *centre, QWidget *right, QWidget *parent = nullptr) : QFrame(parent), parts_{left, centre, right} {
        setObjectName(QStringLiteral("actionBar"));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        for (QWidget *part : parts_) {
            if (!part) continue;
            part->setParent(this);
            part->installEventFilter(this);
        }
    }
    /// The same three groups without the bar behind them: a row of a page or a card.
    /// `low` is its least height, for pages whose parts must start at one height on every tab.
    ActionBar *bare(int low = 0) {
        setObjectName(QStringLiteral("trio"));
        side_ = edge_ = 0;
        low_ = low;
        return this;
    }
    /// Texts that change while the page is open, after the left group. They take the room that is left there and never
    /// have a say in how the bar folds, so a longer text cannot move the page. `least` is kept free for them.
    ActionBar *readings(std::initializer_list<QWidget *> texts, int least) {
        readings_ = strip(texts, 0);
        static_cast<QHBoxLayout *>(readings_->layout())->addStretch(1);
        readings_->setParent(this);
        least_ = theme::GAP_S + least;
        return this;
    }
    QSize minimumSizeHint() const override {
        int widest = 0;
        for (const QWidget *part : parts_) if (shown(part)) {
            const auto *folding = dynamic_cast<const Folding *>(part);
            widest = std::max(widest, folding ? folding->narrow() : std::min(need(part).width(), part->hasHeightForWidth() ? 240 : QWIDGETSIZE_MAX));
        }
        return {widest + 2 * side_, height_};
    }
    QSize sizeHint() const override { return {600, height_}; }
protected:
    bool event(QEvent *e) override {
        const bool done = QFrame::event(e);
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) arrange();
        return done;
    }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::LayoutRequest || e->type() == QEvent::ShowToParent || e->type() == QEvent::HideToParent) arrange();
        return false;
    }
private:
    static bool shown(const QWidget *part) { return !dropped(part); }
    static QSize need(const QWidget *part) {
        return part->sizeHint().expandedTo(part->minimumSizeHint()).expandedTo(part->minimumSize()).boundedTo(part->maximumSize());
    }
    void arrange() {
        const int wide = width() - 2 * side_;
        QSize size[3];
        for (QWidget *part : parts_) if (auto *folding = dynamic_cast<Folding *>(part)) folding->fold(wide);
        for (int i = 0; i < 3; ++i) if (shown(parts_[i])) size[i] = need(parts_[i]);
        const auto put = [this](int i, int x, int y, int w, int row, const QSize &own) {
            if (shown(parts_[i])) parts_[i]->setGeometry(x, y + (row - own.height()) / 2, w, own.height());
        };
        const auto read = [&](int y, int row, int end) {  // from the left group to what stands next in its row
            if (!readings_) return;
            const int x = side_ + size[0].width(), tall = std::min(row, readings_->sizeHint().height());
            readings_->setGeometry(x, y + (row - tall) / 2, std::max(0, end - x), tall);
        };
        const int half = (wide - size[1].width()) / 2 - theme::GAP_M, first = size[0].width() + least_;
        int y = edge_;
        if (first <= half && size[2].width() <= half) {
            const int row = std::max({size[0].height(), size[1].height(), size[2].height(), low_});
            put(0, side_, y, size[0].width(), row, size[0]);
            put(1, (width() - size[1].width()) / 2, y, size[1].width(), row, size[1]);
            put(2, width() - side_ - size[2].width(), y, size[2].width(), row, size[2]);
            read(y, row, (width() - size[1].width()) / 2 - theme::GAP_XS);
            y += row;
        } else {
            for (int i = 0; i < 3; ++i)  // text in it wraps to the room there is
                if (size[i].width() > wide && parts_[i]->hasHeightForWidth()) size[i] = {wide, parts_[i]->heightForWidth(wide)};
            const bool sides = first + size[2].width() + theme::GAP_L <= wide, single = sides && size[1].height() <= 0;
            const auto line = [&](std::initializer_list<int> group) {
                int tall = 0;
                for (int i : group) tall = std::max(tall, size[i].height());
                if (!tall) return;
                if (single) tall = std::max(tall, low_);  // its round ends need the usual height
                if (group.size() == 2) {
                    put(0, side_, y, size[0].width(), tall, size[0]);
                    put(2, width() - side_ - size[2].width(), y, size[2].width(), tall, size[2]);
                    read(y, tall, width() - side_ - size[2].width() - theme::GAP_M);
                } else {
                    const int i = *group.begin(), w = std::min(size[i].width(), wide);
                    const bool leads = i == 0 && readings_;
                    put(i, leads ? side_ : (width() - w) / 2, y, w, tall, size[i]);
                    if (leads) read(y, tall, width() - side_);
                }
                y += tall + theme::GAP_S;
            };
            line({1});
            const bool pair = size[0].height() > 0 && size[2].height() > 0;
            if (sides && (pair || readings_)) line({0, 2});  // one of them alone stands in the middle, as the keys over it
            else { line({0}); line({2}); }
            y -= theme::GAP_S;
        }
        if (y + edge_ == height_) return;
        height_ = y + edge_;
        updateGeometry();
    }
    QWidget *parts_[3], *readings_ = nullptr;
    int least_ = 0;
    int side_ = 18, edge_ = 9, low_ = 38, height_ = 56;
};

/// Closes a page with its bar. In a low window everything above the bar scrolls, so no control is out of reach.
inline void finish(QVBoxLayout *page, ActionBar *bar) {
    auto *body = new QWidget;
    auto *column = new QVBoxLayout(body);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(page->spacing());
    for (int n = page->count(), i = 0; i < n; ++i) {
        const int stretch = page->stretch(0);
        QLayoutItem *item = page->takeAt(0);
        if (QWidget *w = item->widget()) {
            if (qobject_cast<QAbstractScrollArea *>(w) && w->minimumHeight() < 130 && w->maximumHeight() > 130) w->setMinimumHeight(130);
            // The old item goes first: a widget tells only the item it met first when its size changes, and the
            // new one would keep the height the text had on the day the page was built.
            const Qt::Alignment alignment = item->alignment();
            delete item;
            column->addWidget(w, stretch, alignment);
        } else if (QLayout *l = item->layout()) {
            l->setParent(nullptr);
            column->addLayout(l, stretch);
        } else column->addItem(item);
    }
    auto *scroll = even(new QScrollArea);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    body->setMinimumWidth(1);  // as wide as the page: what has too little room shortens itself
    scroll->setWidget(body);
    page->addWidget(scroll, 1);
    page->addWidget(bar);
}

/// The height every tab of a table page keeps for the row over its table, so the table does not move between tabs.
inline constexpr int HEAD_ROW = 38;

/// The one order of a table page: the row of choices, the table as it stands in `page`, the remarks on the middle
/// axis, the bar. `head` may be plain text.
inline void tablePage(QVBoxLayout *page, QWidget *head, std::initializer_list<QLabel *> remarks, ActionBar *bar) {
    if (head) {
        if (auto *text = qobject_cast<QLabel *>(head)) text->setAlignment(Qt::AlignCenter);
        head->setMinimumHeight(HEAD_ROW);
        page->insertWidget(0, head);
    }
    for (QLabel *remark : remarks) {
        remark->setAlignment(Qt::AlignCenter);
        remark->setWordWrap(true);
        page->addWidget(remark);
    }
    if (bar) page->addWidget(bar);
}

/// "Label: value" lines as a table of two columns. A line without a label stands in the second one.
class Facts final : public QTreeWidget {
public:
    explicit Facts(const QStringList &headers) {
        setColumnCount(2);
        setHeaderLabels(headers);
        setRootIsDecorated(false);
        setAlternatingRowColors(true);
        setUniformRowHeights(true);
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        header()->setStretchLastSection(true);
        header()->setSectionResizeMode(0, QHeaderView::Fixed);
        header()->resizeSection(0, 260);
    }
    /// Rich text lines divided by <br>; a colour in a line colours its value. Rows are kept while their number is.
    void setLines(const QString &html) {
        const QStringList lines = html.split(QStringLiteral("<br>"), Qt::SkipEmptyParts);
        while (topLevelItemCount() > lines.size()) delete takeTopLevelItem(topLevelItemCount() - 1);
        while (topLevelItemCount() < lines.size()) addTopLevelItem(new QTreeWidgetItem);
        static const QRegularExpression ink(QStringLiteral("color:(#[0-9A-Fa-f]{6})"));
        for (int i = 0; i < lines.size(); ++i) {
            QTextDocument text;
            text.setHtml(lines.at(i));
            QString label, value = text.toPlainText().simplified();
            const qsizetype cut = value.indexOf(QStringLiteral(": "));
            if (cut > 0) { label = value.left(cut); value = value.mid(cut + 2); }
            QTreeWidgetItem *row = topLevelItem(i);
            const int column = cut > 0 ? 1 : 0;  // a line without a label takes the whole row
            row->setFirstColumnSpanned(column == 0);
            row->setText(0, column ? label : value);
            row->setText(1, column ? value : QString());
            const auto colour = ink.match(lines.at(i));
            row->setForeground(0, QBrush());
            row->setForeground(1, QBrush());
            if (colour.hasMatch()) row->setForeground(column, QBrush(QColor(colour.captured(1))));
            row->setToolTip(column, value);
        }
    }
};

/// "56 °C" with a small unit, as rich text. No number: a dash alone.
inline QString figure(const QString &reading) {
    const qsizetype cut = reading.lastIndexOf(QLatin1Char(' '));
    if (cut < 0) return reading.toHtmlEscaped();
    if (reading.startsWith(QChar(0x2014))) return QStringLiteral("—");
    return QStringLiteral("%1<span style='font-size:9pt; font-weight:400;'> %2</span>").arg(reading.left(cut).toHtmlEscaped(), reading.mid(cut + 1).toHtmlEscaped());
}

/// A card's title as part of a row of controls.
inline QWidget *cardTitle(const QString &text, const char *glyph) {
    auto *title = new glyphs::Caption(text, QString::fromLatin1(glyph), 17);
    title->setProperty("role", "cardTitle");
    return strip({title});
}

/// Readings as equal tiles: the caption over the number at the left, a ring or a trace at the right. All in one row
/// where they fit, else in rows of four, three or two.
class ReadingTiles final : public QWidget {
public:
    explicit ReadingTiles(QWidget *parent = nullptr) : QWidget(parent), grid_(new QGridLayout(this)) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_S);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    /// `value` may be an existing label. `picture` (a ring, a trace, a glyph tile) is optional; a glyph tile stands
    /// at the left. `beside` follows the caption.
    QLabel *add(const QString &caption, QWidget *picture = nullptr, const QString &tip = {}, QLabel *value = nullptr, QWidget *beside = nullptr) {
        const bool leads = dynamic_cast<dials::GlyphTile *>(picture);
        auto *tile = new QFrame(this);
        tile->setObjectName(QStringLiteral("telemetryReading"));
        tile->setToolTip(tip);
        tile->installEventFilter(this);
        auto *row = new QHBoxLayout(tile);
        row->setContentsMargins(theme::GAP_L, theme::GAP_S, theme::GAP_M, theme::GAP_S);
        row->setSpacing(theme::GAP_S);
        if (leads) {
            row->setContentsMargins(theme::GAP_M, theme::GAP_S, theme::GAP_M, theme::GAP_S);
            row->setSpacing(theme::GAP_M);
            row->addWidget(picture);
        }
        auto *words = new QVBoxLayout;
        words->setSpacing(2);
        auto *name = new QLabel(caption);
        name->setProperty("role", "sensorName");
        if (!value) value = new QLabel(QStringLiteral("—"));
        value->setProperty("role", "telemetryValue");
        value->setAccessibleDescription(caption);
        words->addStretch(1);
        if (beside) {
            auto *line = new QHBoxLayout;
            line->setSpacing(theme::GAP_XS);
            line->addWidget(name);
            line->addWidget(beside);
            line->addStretch(1);
            words->addLayout(line);
        } else {
            words->addWidget(name);
        }
        words->addWidget(value);
        words->addStretch(1);
        row->addLayout(words, picture && !leads ? 0 : 1);
        if (picture && !leads && !dynamic_cast<livetiles::Sparkline *>(picture)) row->addStretch(1);
        if (picture && !leads) row->addWidget(picture, dynamic_cast<livetiles::Sparkline *>(picture) ? 1 : 0, Qt::Alignment());
        tiles_.append(tile);
        values_[tile] = value;
        if (auto *ring = dynamic_cast<dials::Ring *>(picture)) rings_[tile] = ring;
        place();
        return value;
    }
    /// The longest text a live value takes (as set on the label): its room is kept from the start.
    void reserve(QLabel *value, const QString &longest) { longest_[value] = longest; place(); }
    QSize minimumSizeHint() const override {
        const int rows = tileRows();
        return {2 * 120, rows * tall() + std::max(0, rows - 1) * theme::GAP_S};
    }
    QSize sizeHint() const override { return minimumSizeHint(); }
    /// The least height of a tile, and the height a page with room to spare gives it. Rings and numbers grow along.
    int floorTall() const { return std::max(68, fontMetrics().height() * 3 + 22); }
    void setTall(int height) {
        if (height == wish_) return;
        wish_ = height;
        for (QWidget *t : std::as_const(tiles_)) { t->setMinimumHeight(tall()); enlarge(t); }
        updateGeometry();
    }
    int tileRows() const { return columns_ ? int((shown() + columns_ - 1) / columns_) : 1; }
    static livetiles::Sparkline *trace(livetiles::Sparkline::Series series = livetiles::Sparkline::Series::Other) {
        auto *line = new livetiles::Sparkline;
        line->setHistory(120);
        line->setSeries(series);
        return line;
    }
protected:
    bool event(QEvent *e) override {
        // Only another font, style or visit measures the tiles anew; see place().
        if (e->type() == QEvent::Show || e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) widest_ = 0;
        if (isVisible() && (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest)) place();
        return QWidget::event(e);
    }
    bool eventFilter(QObject *o, QEvent *e) override {
        if (e->type() == QEvent::ShowToParent || e->type() == QEvent::HideToParent) place();
        if (wish_ && e->type() == QEvent::Resize) enlarge(static_cast<QWidget *>(o));
        return false;
    }
private:
    void enlarge(QWidget *tile) {
        const bool more = tall() > floorTall();
        if (dials::Ring *ring = rings_.value(tile)) {
            const int size = more ? std::max(50, int(std::min({tall() - 18.0, tile->width() * 0.34, 76.0}))) : 50;
            if (ring->width() != size) ring->setFixedSize(size, size);
        }
        QLabel *value = values_.value(tile);
        const bool big = more && tall() >= 84 && tile->width() >= 14 * fontMetrics().height();  // in a narrow tile a big number leaves the trace no room
        if (value->property("grown").toBool() == big) return;
        value->setProperty("grown", big);
        value->style()->unpolish(value);
        value->style()->polish(value);
        value->updateGeometry();
    }
    int shown() const { return int(std::count_if(tiles_.begin(), tiles_.end(), [](const QWidget *t) { return !dropped(t); })); }
    int tall() const { return std::max(floorTall(), wish_); }
    /// What the longest text of a value needs beyond the text it shows now.
    int spare(const QLabel *value) const {
        const auto longest = longest_.constFind(value);
        if (longest == longest_.cend()) return 0;
        const auto wide = [value](const QString &text) {
            QTextDocument d;
            d.setDocumentMargin(0);
            d.setDefaultFont(value->font());
            d.setHtml(text);
            return int(std::ceil(d.idealWidth()));
        };
        return std::max(0, wide(*longest) - wide(value->text()));
    }
    void place() {
        const int count = shown();
        if (!count) return;
        // Enlarged contents must not push tiles into a second row, where they would shrink and fit again.
        // Nor may a live value: "27%" is a pixel wider than "26%", and at the wrong window width each reading would
        // move the whole page. So the width only grows while the page is open.
        if (count != placed_) widest_ = 0;
        if (tall() == floorTall() || !widest_)
            for (QWidget *t : std::as_const(tiles_)) if (!dropped(t)) widest_ = std::max(widest_, t->layout()->minimumSize().width() + spare(values_.value(t)));
        const int widest = widest_;
        const int fit = std::max(1, (width() + theme::GAP_S) / (std::max(widest, 150) + theme::GAP_S));
        int columns = count;
        // Whole rows only: eight as 4 + 4 or 2 × 4, never 7 + 1.
        while (columns > 1 && (columns > fit || (count % columns && columns > 2))) --columns;
        if (columns == columns_ && count == placed_) return;
        for (int c = 0; c < grid_->columnCount(); ++c) grid_->setColumnStretch(c, 0);
        int i = 0;
        for (QWidget *t : std::as_const(tiles_)) {
            grid_->removeWidget(t);
            if (dropped(t)) continue;
            t->setMinimumHeight(tall());
            grid_->addWidget(t, i / columns, i % columns);
            ++i;
        }
        for (int c = 0; c < columns; ++c) { grid_->setColumnStretch(c, 1); grid_->setColumnMinimumWidth(c, 1); }
        columns_ = columns;
        placed_ = count;
        updateGeometry();
    }
    QGridLayout *grid_;
    QList<QWidget *> tiles_;
    QHash<QWidget *, QLabel *> values_;
    QHash<QWidget *, dials::Ring *> rings_;
    QHash<const QLabel *, QString> longest_;
    int columns_ = 0, placed_ = 0, wish_ = 0, widest_ = 0;
};

/// A number field in the middle of a round dial. The dial writes into the field and nothing else: dragging it,
/// or the wheel while the field has the focus, is the same as typing the number.
class FieldDial final : public QWidget {
public:
    FieldDial(QLineEdit *field, int low, int high, QWidget *parent = nullptr) : QWidget(parent), field_(field), low_(low), high_(high) {
        field->setParent(this);
        field->setObjectName(QStringLiteral("dialField"));
        field->setMinimumWidth(0);
        field->setMaximumWidth(QWIDGETSIZE_MAX);
        field->installEventFilter(this);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        QObject::connect(field, &QLineEdit::textChanged, this, [this] { update(); });
    }
    QSize sizeHint() const override { return {200, 196}; }
    QSize minimumSizeHint() const override { return {150, 150}; }
protected:
    void resizeEvent(QResizeEvent *) override { place(); }
    void changeEvent(QEvent *e) override { QWidget::changeEvent(e); if (e->type() == QEvent::EnabledChange) update(); }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Wheel && field_->hasFocus() && field_->isEnabled()) {
            step(static_cast<QWheelEvent *>(e)->angleDelta().y() > 0 ? 1 : -1);
            return true;
        }
        if (e->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent *>(e)->key();
            if (key == Qt::Key_Up || key == Qt::Key_Down) { step(key == Qt::Key_Up ? 1 : -1); return true; }
        }
        if (e->type() == QEvent::EnabledChange || e->type() == QEvent::FocusIn || e->type() == QEvent::FocusOut) update();
        return false;
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton || !field_->isEnabled() || !onRail(e->position())) { QWidget::mousePressEvent(e); return; }
        dragging_ = false;  // the first point places the hand, the next ones turn it
        field_->setFocus(Qt::MouseFocusReason);
        drag(e->position());
        dragging_ = true;
    }
    void mouseMoveEvent(QMouseEvent *e) override { if (dragging_) drag(e->position()); }
    void mouseReleaseEvent(QMouseEvent *) override { dragging_ = false; }
    void paintEvent(QPaintEvent *) override {
        const double s = size();
        const QPointF c = middle();
        const bool light = dials::light();
        const QColor ink = dials::token(theme::ACCENT);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!field_->isEnabled()) p.setOpacity(0.62);
        bool has = false;
        const int value = field_->text().toInt(&has);
        constexpr int TICKS = 57;
        const auto angle = [](double share) { return (135 + 270 * share) * M_PI / 180; };
        const double zero = double(0 - low_) / (high_ - low_), now = std::clamp(double(value - low_) / (high_ - low_), 0.0, 1.0);
        for (int i = 0; i < TICKS; ++i) {
            const double share = double(i) / (TICKS - 1);
            const bool lit = has && share >= std::min(zero, now) - 0.004 && share <= std::max(zero, now) + 0.004;
            const QPointF d(std::cos(angle(share)), std::sin(angle(share)));
            QPainterPath tick;
            tick.moveTo(c + d * s * 0.435);
            tick.lineTo(c + d * s * 0.49);
            if (lit) dials::glow(p, tick, ink, s * 0.0115, 0.5);
            else p.strokePath(tick, QPen(dials::alpha(dials::token(theme::FG), light ? 0.30 : 0.24), s * 0.0115, Qt::SolidLine, Qt::RoundCap));
        }
        // Where stock is.
        const QPointF stock(std::cos(angle(zero)), std::sin(angle(zero)));
        p.setPen(Qt::NoPen);
        p.setBrush(dials::token(theme::FG_DIM));
        p.drawEllipse(c + stock * s * 0.405, s * 0.011, s * 0.011);
        const double r = s * 0.345;
        QRadialGradient drop(c + QPointF(0, s * 0.03), r * 1.25);
        drop.setColorAt(0.7, QColor(0, 0, 0, light ? 40 : 120));
        drop.setColorAt(1, QColor(0, 0, 0, 0));
        p.setBrush(drop);
        if (theme::richGraphics()) p.drawEllipse(c + QPointF(0, s * 0.03), r * 1.25, r * 1.25);
        const QColor ground = light ? QColor(Qt::white) : dials::token(theme::BG0);
        QRadialGradient face(c - QPointF(0, r * 0.7), r * 1.9);
        face.setColorAt(0, dials::blend(ground, light ? dials::token(theme::BG2) : QColor(Qt::white), light ? 0.10 : 0.16));
        face.setColorAt(1, dials::blend(ground, light ? dials::token(theme::BORDER) : QColor(Qt::black), light ? 0.30 : 0.35));
        QLinearGradient rim(c - QPointF(0, r), c + QPointF(0, r));
        rim.setColorAt(0, dials::alpha(dials::token(theme::FG), light ? 0.30 : 0.50));
        rim.setColorAt(1, dials::alpha(dials::token(theme::FG), 0.10));
        p.setBrush(theme::shade(face));
        p.setPen(QPen(field_->hasFocus() ? QBrush(ink) : theme::shade(rim), s * 0.018));
        p.drawEllipse(c, r, r);
        if (!has) return;
        const QPointF d(std::cos(angle(now)), std::sin(angle(now)));
        p.setPen(Qt::NoPen);
        p.setBrush(dials::alpha(ink, 0.30));
        p.drawEllipse(c + d * r * 0.80, s * 0.034, s * 0.034);
        p.setBrush(ink);
        p.drawEllipse(c + d * r * 0.80, s * 0.02, s * 0.02);
    }
private:
    double size() const { return std::min({double(width()), height() * 1.08, 250.0}); }
    QPointF middle() const { return {width() / 2.0, height() / 2.0 + size() * 0.03}; }
    void place() {
        const int w = int(size() * 0.66), h = field_->sizeHint().height();
        field_->setGeometry(int(middle().x()) - w / 2, int(middle().y()) - h / 2, w, h);
    }
    bool onRail(const QPointF &at) const {
        const QPointF d = at - middle();
        return std::hypot(d.x(), d.y()) < size() * 0.54;
    }
    void write(int value) { field_->setText(QString::number(std::clamp(value, low_, high_))); }
    void step(int by) { write(field_->text().toInt() + by); }
    void drag(const QPointF &at) {
        const QPointF d = at - middle();
        if (std::hypot(d.x(), d.y()) < size() * 0.12) return;
        double a = std::atan2(d.y(), d.x()) * 180 / M_PI - 135;
        while (a < 0) a += 360;
        // A press in the open foot belongs to the nearer end. A drag past an end stays there: it never jumps to the other one.
        turn_ = dragging_ ? turn_ + std::remainder(a - turn_, 360.0) : a > 315 ? a - 360 : a;
        write(low_ + int(std::lround(std::clamp(turn_, 0.0, 270.0) / 270 * (high_ - low_))));
    }
    QLineEdit *field_;
    const int low_, high_;
    double turn_ = 0;  // degrees from the low end, not cut at the ends while dragging
    bool dragging_ = false;
};

/// A number field with − and + inside its ends. Same field, same keys; an empty one starts from 0.
class StepField final : public QLineEdit {
public:
    StepField(int low, int high, QWidget *parent = nullptr) : QLineEdit(parent), low_(low), high_(high) { setMouseTracking(true); }
protected:
    void paintEvent(QPaintEvent *e) override {
        QLineEdit::paintEvent(e);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double y = height() / 2.0;
        for (int side : {-1, 1}) {
            const double x = side < 0 ? KEY / 2.0 : width() - KEY / 2.0;
            const bool hot = isEnabled() && hover_ == side;
            p.setPen(QPen(dials::token(!isEnabled() ? theme::MUTED : hot ? theme::FG : theme::FG_DIM), hot ? 1.8 : 1.4, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(x - 3.5, y), QPointF(x + 3.5, y));
            if (side > 0) p.drawLine(QPointF(x, y - 3.5), QPointF(x, y + 3.5));
        }
    }
    void mousePressEvent(QMouseEvent *e) override {
        const int side = at(e->position().x());
        if (!side || e->button() != Qt::LeftButton) { QLineEdit::mousePressEvent(e); return; }
        setFocus(Qt::MouseFocusReason);
        step(side);
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override {
        if (const int side = at(e->position().x())) step(side);
        else QLineEdit::mouseDoubleClickEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        const int side = at(e->position().x());
        if (side != hover_) { hover_ = side; setCursor(side ? Qt::PointingHandCursor : Qt::IBeamCursor); update(); }
        QLineEdit::mouseMoveEvent(e);
    }
    void leaveEvent(QEvent *e) override { hover_ = 0; update(); QLineEdit::leaveEvent(e); }
    void keyPressEvent(QKeyEvent *e) override {
        if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Down) step(e->key() == Qt::Key_Up ? 1 : -1);
        else QLineEdit::keyPressEvent(e);
    }
private:
    static constexpr int KEY = 22;
    int at(double x) const { return x < KEY ? -1 : x > width() - KEY ? 1 : 0; }
    void step(int by) { setText(QString::number(std::clamp(text().toInt() + by, low_, high_))); }
    const int low_, high_;
    int hover_ = 0;
};

/// One end of a tab row. The tab widget places a corner by its size hint, not by its minimum.
class Wing final : public QWidget {
public:
    Wing() : row_(new QHBoxLayout(this)) { row_->setContentsMargins(0, 0, 0, 0); row_->setSpacing(theme::GAP_S); }
    QHBoxLayout *row() const { return row_; }
    int need() const { return row_->minimumSize().width(); }
    void hold(int side) { if (side_ != side) { side_ = side; updateGeometry(); } }
    QSize sizeHint() const override { return {std::max(side_, need()), row_->sizeHint().height()}; }
    QSize minimumSizeHint() const override { return {need(), row_->minimumSize().height()}; }
private:
    QHBoxLayout *row_;
    int side_ = 0;
};

/// Controls at both ends of a page's tab row, equally wide so the tabs stand in the exact middle. Without the room
/// they form a row of their own above the tabs.
class TabWings final : public QObject {
public:
    TabWings(QTabWidget *tabs, QBoxLayout *above, Wing *left, Wing *right) : QObject(tabs), tabs_(tabs), left_(left), right_(right) {
        row_ = new QWidget;
        auto *line = new QHBoxLayout(row_);
        line->setContentsMargins(theme::GAP_S, 0, theme::GAP_S, 0);
        line->addWidget(left_);
        line->addStretch(1);
        line->addWidget(right_);
        above->insertWidget(above->indexOf(tabs), row_);
        for (QWidget *w : std::initializer_list<QWidget *>{tabs, left_, right_}) w->installEventFilter(this);
    }
    void fit() {
        const int side = std::max(left_->need(), right_->need());
        const bool beside = tabs_->width() >= tabs_->tabBar()->sizeHint().width() + 2 * side + 2 * theme::GAP_L;
        for (Wing *w : {left_, right_}) w->hold(beside ? side : 0);
        if (beside == beside_) return;
        beside_ = beside;
        if (beside) {
            tabs_->setCornerWidget(left_, Qt::TopLeftCorner);
            tabs_->setCornerWidget(right_, Qt::TopRightCorner);
        } else {
            tabs_->setCornerWidget(nullptr, Qt::TopLeftCorner);
            tabs_->setCornerWidget(nullptr, Qt::TopRightCorner);
            auto *line = static_cast<QHBoxLayout *>(row_->layout());
            line->insertWidget(0, left_);
            line->addWidget(right_);
        }
        row_->setVisible(!beside);
        left_->show();
        right_->show();
    }
protected:
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) fit();
        return false;
    }
private:
    QTabWidget *tabs_;
    Wing *left_, *right_;
    QWidget *row_;
    bool beside_ = false;
};

/// Three equal panels in a row. Without the room the two sides stand together and the middle one goes under them, then
/// all three stack.
class Triptych final : public QWidget {
public:
    Triptych(QWidget *left, QWidget *centre, QWidget *right, int least = 0) : grid_(new QGridLayout(this)), parts_{left, centre, right}, least_(least) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_M);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
        for (QWidget *w : parts_) w->setParent(this);
        arrange();
    }
    QSize minimumSizeHint() const override { return {need(), grid_->minimumSize().height()}; }
    QSize sizeHint() const override { return minimumSizeHint(); }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) arrange();
        return QWidget::event(e);
    }
private:
    int need() const {
        int widest = 0;
        for (const QWidget *w : parts_) widest = std::max(widest, w->minimumSizeHint().width());
        return widest;
    }
    void arrange() {
        const int each = std::max(need(), least_), gap = theme::GAP_M;
        const int mode = !isVisible() || width() >= 3 * each + 2 * gap ? 1 : width() >= 2 * each + gap ? 2 : 3;
        if (mode == mode_) return;
        mode_ = mode;
        for (QWidget *w : parts_) grid_->removeWidget(w);
        for (int i = 0; i < 3; ++i) { grid_->setColumnStretch(i, 0); grid_->setColumnMinimumWidth(i, 0); grid_->setRowStretch(i, 0); }
        if (mode == 1) for (int i = 0; i < 3; ++i) grid_->addWidget(parts_[i], 0, i);
        else if (mode == 2) { grid_->addWidget(parts_[0], 0, 0); grid_->addWidget(parts_[2], 0, 1); grid_->addWidget(parts_[1], 1, 0, 1, 2); }
        else { grid_->addWidget(parts_[0], 0, 0); grid_->addWidget(parts_[2], 1, 0); grid_->addWidget(parts_[1], 2, 0); }
        for (int c = 0; c < 4 - mode; ++c) { grid_->setColumnStretch(c, 1); grid_->setColumnMinimumWidth(c, 1); }
        for (int row = 0; row < mode; ++row) grid_->setRowStretch(row, 1);
        updateGeometry();
    }
    QGridLayout *grid_;
    QWidget *parts_[3];
    const int least_;
    int mode_ = 0;
};

/// Gives two cards that stand in different columns the height of the taller one, also after a change of font or text.
class EqualHeight final : public QObject {
public:
    EqualHeight(QWidget *one, QWidget *other) : QObject(one), cards_{one, other} {
        for (QWidget *w : cards_) w->installEventFilter(this);
        fit();
    }
protected:
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show || e->type() == QEvent::Resize) fit();
        return false;
    }
private:
    void fit() {
        int tall = 0;
        for (const QWidget *w : cards_) {
            if (!w) return;
            tall = std::max({tall, w->sizeHint().height(), w->hasHeightForWidth() && w->isVisible() ? w->heightForWidth(w->width()) : 0});
        }
        for (QWidget *w : cards_) if (w->minimumHeight() != tall) w->setMinimumHeight(tall);
    }
    QPointer<QWidget> cards_[2];
};

/// A wide middle between two narrow sides of one width. Without the room the middle stands over both sides, then all
/// three stack.
class Flanks final : public QWidget {
public:
    Flanks(QWidget *left, QWidget *centre, QWidget *right, int side, int middle) : grid_(new QGridLayout(this)), parts_{left, centre, right}, side_(side), middle_(middle) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_M);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
        for (QWidget *w : parts_) w->setParent(this);
        arrange();
    }
    /// 1 side by side, 2 the middle on top, 3 stacked.
    int mode() const { return mode_; }
    QSize minimumSizeHint() const override { return {std::max({need(0), need(1), need(2)}), grid_->minimumSize().height()}; }
    QSize sizeHint() const override { return minimumSizeHint(); }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) arrange();
        return QWidget::event(e);
    }
private:
    int need(int i) const { return parts_[i]->minimumSizeHint().width(); }
    void arrange() {
        const int side = std::max({side_, need(0), need(2)}), gap = theme::GAP_M;
        const int mode = width() >= 2 * side + std::max(middle_, need(1)) + 2 * gap ? 1 : width() >= 2 * side + gap ? 2 : 3;
        if (mode == mode_ && side == held_) return;
        mode_ = mode;
        held_ = side;
        for (QWidget *w : parts_) grid_->removeWidget(w);
        for (int i = 0; i < 3; ++i) { grid_->setColumnStretch(i, 0); grid_->setColumnMinimumWidth(i, 0); grid_->setRowStretch(i, 0); }
        if (mode == 1) {
            for (int i = 0; i < 3; ++i) grid_->addWidget(parts_[i], 0, i);
            grid_->setColumnMinimumWidth(0, side);
            grid_->setColumnMinimumWidth(2, side);
            grid_->setColumnStretch(1, 1);
            grid_->setRowStretch(0, 1);
        } else {
            grid_->addWidget(parts_[1], 0, 0, 1, mode == 2 ? 2 : 1);
            grid_->addWidget(parts_[0], 1, 0);
            if (mode == 2) grid_->addWidget(parts_[2], 1, 1);
            else grid_->addWidget(parts_[2], 2, 0);
            for (int c = 0; c < (mode == 2 ? 2 : 1); ++c) { grid_->setColumnStretch(c, 1); grid_->setColumnMinimumWidth(c, 1); }
            grid_->setRowStretch(0, 2);
            grid_->setRowStretch(1, 1);
        }
        for (int i : {0, 2}) parts_[i]->setMaximumWidth(mode == 1 ? side : QWIDGETSIZE_MAX);
        updateGeometry();
    }
    QGridLayout *grid_;
    QWidget *parts_[3];
    const int side_, middle_;
    int mode_ = 0, held_ = 0;
};

/// Two parts beside each other with `one` : `two` of the width, or under each other where the two have less than `least`.
class Halves final : public QWidget {
public:
    Halves(QWidget *first, int one, QWidget *second, int two, int least, int spacing) : box_(new QBoxLayout(QBoxLayout::LeftToRight, this)), least_(least) {
        box_->setContentsMargins(0, 0, 0, 0);
        box_->setSpacing(spacing);
        box_->setSizeConstraint(QLayout::SetNoConstraint);
        for (QWidget *w : {first, second}) w->setMinimumWidth(1);
        box_->addWidget(first, one);
        box_->addWidget(second, two);
    }
    bool stacked() const { return box_->direction() == QBoxLayout::TopToBottom; }
    QSize minimumSizeHint() const override { return {1, box_->minimumSize().height()}; }
protected:
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        const auto want = width() < least_ ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
        if (box_->direction() == want) return;
        box_->setDirection(want);
        updateGeometry();
    }
private:
    QBoxLayout *box_;
    const int least_;
};

/// A choice whose text is cut with "…" instead of at the edge; the tooltip then starts with all of it.
class Choice : public QComboBox {
public:
    using QComboBox::QComboBox;
    /// The text as it is written in the box.
    QString shownText() const { return fontMetrics().elidedText(currentText(), Qt::ElideRight, room()); }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip && shownText() != currentText()) {
            const QString more = toolTip();
            QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), more.isEmpty() ? currentText() : currentText() + QStringLiteral("\n\n") + more, this);
            return true;
        }
        return QComboBox::event(e);
    }
    void paintEvent(QPaintEvent *) override {
        QStylePainter p(this);
        QStyleOptionComboBox o;
        initStyleOption(&o);
        p.drawComplexControl(QStyle::CC_ComboBox, o);
        o.currentText = shownText();
        p.drawControl(QStyle::CE_ComboBoxLabel, o);
    }
    /// What the text has of the width.
    int room() const {
        QStyleOptionComboBox o;
        initStyleOption(&o);
        const int icon = o.currentIcon.isNull() ? 0 : o.iconSize.width() + 4;
        return style()->subControlRect(QStyle::CC_ComboBox, &o, QStyle::SC_ComboBoxEditField, this).width() - 6 - icon;
    }
};

/// Momentary keys in one rail, as the segments of a choice are.
inline QFrame *rail(std::initializer_list<QPushButton *> keys) {
    auto *host = new QFrame;
    host->setObjectName(QStringLiteral("segmentRail"));
    auto *row = new QHBoxLayout(host);
    row->setContentsMargins(3, 3, 3, 3);
    row->setSpacing(2);
    for (QPushButton *key : keys) { key->setObjectName(QStringLiteral("segmentKey")); row->addWidget(key); }
    return host;
}

}  // namespace pageparts
