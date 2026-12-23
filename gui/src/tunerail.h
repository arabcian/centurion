#pragma once
// Experimental Optimize: the groups of settings as a list beside the table, driving the tab widget that holds the pages.
#include "dials.h"

#include <QFrame>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTabWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace tunerail {

/// One group: its picture on a tile, its name, and how many settings it offers.
class Key final : public QPushButton {
public:
    explicit Key(const QString &glyph) : glyph_(glyph) {
        setObjectName(QStringLiteral("groupKey"));
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumHeight(36);
        setMaximumHeight(54);
    }
    void setEntry(const QString &name, const QString &count) {
        if (name == name_ && count == count_) return;
        name_ = name;
        count_ = count;
        setText(QString(name).replace(QLatin1Char('&'), QStringLiteral("&&")));
        setAccessibleName(count.isEmpty() ? name : name + QLatin1Char(' ') + count);
        setToolTip(accessibleName());
        update();
    }
    QSize sizeHint() const override { return {200, 46}; }
    QSize minimumSizeHint() const override { return {150, 36}; }
protected:
    void paintEvent(QPaintEvent *) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        QPainter p(this);
        style()->drawControl(QStyle::CE_PushButton, &option, &p, this);
        if (!isEnabled()) p.setOpacity(0.55);
        const double size = std::min(32.0, height() - 8.0);
        dials::tile(p, QRectF(10, (height() - size) / 2, size, size), glyph_, glyphs::ink(glyph_));
        QRectF line = QRectF(rect()).adjusted(10 + size + 11, 0, -13, 0);
        QFont f = font();
        f.setWeight(QFont::DemiBold);
        p.setFont(f);
        p.setPen(dials::token(isChecked() ? theme::FG : theme::FG_DIM));
        p.drawText(line, Qt::AlignRight | Qt::AlignVCenter, count_);
        line.setRight(line.right() - QFontMetricsF(f).horizontalAdvance(count_) - 6);
        f.setWeight(isChecked() ? QFont::DemiBold : QFont::Medium);
        p.setFont(f);
        p.setPen(dials::token(theme::FG));
        p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter, QFontMetricsF(f).elidedText(name_, Qt::ElideRight, line.width()));
    }
private:
    const QString glyph_;
    QString name_, count_;
};

class Rail final : public QFrame {
public:
    explicit Rail(QTabWidget *pages) : pages_(pages), host_(new QWidget), column_(new QVBoxLayout(host_)) {
        setObjectName(QStringLiteral("tunePanel"));
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(8, 8, 8, 8);
        auto *scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setWidget(host_);
        root->addWidget(scroll);
        column_->setContentsMargins(0, 0, 0, 0);
        column_->setSpacing(2);
        column_->addStretch(1);
        connect(pages_, &QTabWidget::currentChanged, this, [this] { mark(); });
    }
    /// After the pages were built: one key per tab. A tab says "Name  count"; its page may name a picture ("glyph").
    void sync() {
        while (keys_.size() > pages_->count()) { keys_.last()->hide(); keys_.takeLast()->deleteLater(); }
        for (int i = 0; i < pages_->count(); ++i) {
            const QString glyph = pages_->widget(i)->property("glyph").toString();
            if (i >= keys_.size() || keys_.at(i)->property("glyph").toString() != glyph) {
                auto *key = new Key(glyph.isEmpty() ? QStringLiteral("sliders") : glyph);
                key->setProperty("glyph", glyph);
                connect(key, &QPushButton::clicked, this, [this, key] {
                    pages_->setCurrentIndex(int(keys_.indexOf(key)));
                    mark();
                });
                if (i < keys_.size()) { keys_.at(i)->hide(); keys_.at(i)->deleteLater(); column_->removeWidget(keys_.at(i)); keys_[i] = key; }
                else keys_ << key;
                column_->insertWidget(i, key, 100);
            }
            const QStringList words = pages_->tabText(i).split(QStringLiteral("  "));
            keys_.at(i)->setEntry(words.first(), words.size() > 1 ? words.last() : QString());
        }
        mark();
    }
private:
    void mark() { for (int i = 0; i < keys_.size(); ++i) keys_.at(i)->setChecked(i == pages_->currentIndex()); }
    QTabWidget *pages_;
    QWidget *host_;
    QVBoxLayout *column_;
    QList<Key *> keys_;
};

}  // namespace tunerail
