#pragma once
// Experimental Optimize: the list at the left of every view, one key per group, goal, preset or author of a change.
#include "dials.h"
#include "knobrow.h"

#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionButton>
#include <QVBoxLayout>
#include <algorithm>

namespace tunerail {

/// What stands on a key beside its picture.
struct Entry {
    QString name, detail;  ///< detail: a second, smaller line
    QString count, badge;  ///< count: a quiet number at the right; badge: waiting changes
    QStringList marks;     ///< small pictures at the right: used at boot, for games, in a scene
    bool operator==(const Entry &) const = default;
};

/// In a narrow window the list keeps only the pictures; the names are in the tooltips.
class Key final : public QPushButton {
public:
    static constexpr int NARROW = 110;  ///< below this only the picture
    explicit Key(const QString &glyph, QWidget *parent = nullptr) : QPushButton(parent), glyph_(glyph) {
        setObjectName(QStringLiteral("groupKey"));
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    void setEntry(const Entry &entry) {
        if (entry == entry_ && !text().isEmpty()) return;
        entry_ = entry;
        setText(QString(entry.name).replace(QLatin1Char('&'), QStringLiteral("&&")));
        QStringList said{entry.name};
        for (const QString &more : {entry.detail, entry.badge, entry.count}) if (!more.isEmpty()) said << more;
        setAccessibleName(said.join(QStringLiteral(", ")));
        if (toolTip().isEmpty() || toolTip() == tip_) setToolTip(tip_ = said.join(QStringLiteral(" · ")));
        updateGeometry();
        update();
    }
    const Entry &entry() const { return entry_; }
    /// One height, with a second line or without: the keys of all views stand at the same places.
    QSize sizeHint() const override { return {200, std::max(46, fontMetrics().height() * 2 + 12)}; }
    QSize minimumSizeHint() const override { return {40, sizeHint().height()}; }
protected:
    void paintEvent(QPaintEvent *) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        QPainter p(this);
        style()->drawControl(QStyle::CE_PushButton, &option, &p, this);
        if (!isEnabled()) p.setOpacity(0.55);
        const double size = std::min(30.0, height() - 8.0);
        const bool narrow = width() < NARROW;
        dials::tile(p, QRectF(narrow ? (width() - size) / 2 : 9, (height() - size) / 2, size, size), glyph_, glyphs::ink(glyph_));
        if (narrow) return;
        QRectF line = QRectF(rect()).adjusted(9 + size + 10, 0, -13, 0);
        QFont strong = font();
        strong.setWeight(QFont::DemiBold);
        const QFont small = knobs::smallFont(this);
        p.setFont(strong);
        if (!entry_.count.isEmpty()) {
            p.setPen(dials::token(isChecked() ? theme::FG : theme::FG_DIM));
            p.drawText(line, Qt::AlignRight | Qt::AlignVCenter, entry_.count);
            line.setRight(line.right() - QFontMetricsF(strong).horizontalAdvance(entry_.count) - 9);
        }
        for (const QString &mark : entry_.marks) {
            glyphs::paint(p, QRectF(line.right() - 14, height() / 2.0 - 7, 14, 14), mark, dials::token(theme::FG_DIM));
            line.setRight(line.right() - 20);
        }
        if (!entry_.badge.isEmpty()) {
            p.setFont(small);
            const double w = QFontMetricsF(small).horizontalAdvance(entry_.badge) + 14, h = QFontMetricsF(small).height() + 3;
            const QRectF pill(line.right() - w, (height() - h) / 2, w, h);
            p.setPen(Qt::NoPen);
            p.setBrush(dials::token(theme::ACCENT));
            p.drawRoundedRect(pill, h / 2, h / 2);
            p.setBrush(Qt::NoBrush);
            p.setPen(dials::token(theme::BG0));
            p.drawText(pill, Qt::AlignCenter, entry_.badge);
            line.setRight(pill.left() - 8);
        }
        strong.setWeight(isChecked() ? QFont::DemiBold : QFont::Medium);
        p.setFont(strong);
        p.setPen(dials::token(theme::FG));
        const QFontMetricsF fm(strong);
        const QString name = fm.elidedText(entry_.name, Qt::ElideRight, line.width());
        if (entry_.detail.isEmpty()) { p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter, name); return; }
        const double middle = height() / 2.0;
        p.drawText(QRectF(line.x(), middle - fm.height(), line.width(), fm.height()), Qt::AlignLeft | Qt::AlignVCenter, name);
        p.setFont(small);
        p.setPen(dials::token(theme::MUTED));
        p.drawText(QRectF(line.x(), middle + 1, line.width(), QFontMetricsF(small).height()), Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetricsF(small).elidedText(entry_.detail, Qt::ElideRight, line.width()));
    }
private:
    const QString glyph_;
    QString tip_;
    Entry entry_;
};

/// Keys and captions under each other, scrolling when there are many.
class Side final : public QScrollArea {
public:
    explicit Side(QWidget *parent = nullptr) : QScrollArea(parent), host_(new QWidget), column_(new QVBoxLayout(host_)) {
        setFrameShape(QFrame::NoFrame);
        setWidgetResizable(true);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        column_->setContentsMargins(0, 0, 0, 0);
        column_->setSpacing(2);
        column_->addStretch(1);
        setWidget(host_);
    }
    bool isEmpty() const { return column_->count() <= 1; }
    void clear() {
        keys_.clear();
        for (QWidget *w : host_->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) { column_->removeWidget(w); w->hide(); w->deleteLater(); }
    }
    void caption(const QString &text) {
        auto *l = new QLabel(text, host_);
        l->setProperty("role", "muted");
        l->setContentsMargins(10, keys_.isEmpty() ? 6 : 12, 4, 4);
        l->setProperty("caption", true);
        add(l);
        l->setVisible(width() >= Key::NARROW);
    }
    void line() {
        auto *rule = new QFrame(host_);
        rule->setFixedHeight(17);
        rule->setObjectName(QStringLiteral("sideRule"));
        add(rule);
    }
    /// `id` finds the key again.
    Key *key(const QString &id, const QString &glyph, const Entry &entry) {
        auto *k = new Key(glyph, host_);
        k->setEntry(entry);
        k->setProperty("id", id);
        keys_ << k;
        add(k);
        return k;
    }
    void own(QWidget *w) { w->setParent(host_); add(w); }
    Key *find(const QString &id) const {
        for (Key *k : keys_) if (k->property("id").toString() == id) return k;
        return nullptr;
    }
    void mark(const QString &id) { for (Key *k : std::as_const(keys_)) k->setChecked(k->property("id").toString() == id); }
protected:
    void resizeEvent(QResizeEvent *e) override {
        // Beside pictures alone a caption would be cut, and make the list wider than its place.
        for (QLabel *l : host_->findChildren<QLabel *>(Qt::FindDirectChildrenOnly))
            if (l->property("caption").toBool()) l->setVisible(width() >= Key::NARROW);
        QScrollArea::resizeEvent(e);
    }
private:
    void add(QWidget *w) { column_->insertWidget(column_->count() - 1, w); w->show(); }
    QWidget *host_;
    QVBoxLayout *column_;
    QList<Key *> keys_;
};

}  // namespace tunerail
