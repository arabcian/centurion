#pragma once
// A strip that says in one sentence how things are: a sign, the sentence, a remark, and at the right the time or a key.
#include "healthboard.h"

#include <QHBoxLayout>
#include <QHelpEvent>
#include <QPushButton>
#include <QToolTip>

namespace verdict {

enum class Sign { Tick, Cross, Bang, Query, Play };

/// A sign in a ring, for the size of a list row. The state is told by its shape, not by its colour alone.
inline void paintSign(QPainter &p, const QRectF &box, Sign sign, const QColor &ink) {
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    const double s = std::min(box.width(), box.height()), u = s * 0.18, wide = std::max(1.4, s * 0.075);
    const QPointF c = box.center();
    p.setPen(QPen(ink, std::max(1.1, s * 0.055)));
    p.setBrush(dials::alpha(ink, dials::light() ? 0.10 : 0.16));
    p.drawEllipse(c, s / 2 - 1, s / 2 - 1);
    const QColor mark = dials::light() ? dials::blend(ink, Qt::black, 0.20) : ink;
    QPainterPath path;
    p.setBrush(Qt::NoBrush);
    if (sign == Sign::Tick) {
        path.moveTo(c + QPointF(-u, u * 0.05));
        path.lineTo(c + QPointF(-u * 0.25, u * 0.75));
        path.lineTo(c + QPointF(u * 1.05, -u * 0.70));
    } else if (sign == Sign::Cross) {
        path.moveTo(c + QPointF(-u * 0.8, -u * 0.8));
        path.lineTo(c + QPointF(u * 0.8, u * 0.8));
        path.moveTo(c + QPointF(u * 0.8, -u * 0.8));
        path.lineTo(c + QPointF(-u * 0.8, u * 0.8));
    } else if (sign == Sign::Play) {
        path.moveTo(c + QPointF(-u * 0.55, -u * 0.9));
        path.lineTo(c + QPointF(u * 1.0, 0));
        path.lineTo(c + QPointF(-u * 0.55, u * 0.9));
        path.closeSubpath();
        p.setBrush(mark);
    } else if (sign == Sign::Query) {
        path.moveTo(c + QPointF(-u * 0.62, -u * 0.50));
        path.cubicTo(c + QPointF(-u * 0.55, -u * 1.45), c + QPointF(u * 0.75, -u * 1.40), c + QPointF(u * 0.66, -u * 0.45));
        path.cubicTo(c + QPointF(u * 0.60, u * 0.05), c + QPointF(0, u * 0.02), c + QPointF(0, u * 0.50));
    } else {
        path.moveTo(c + QPointF(0, -u * 1.2));
        path.lineTo(c + QPointF(0, u * 0.35));
    }
    p.setPen(QPen(mark, wide, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(path);
    if (sign == Sign::Query || sign == Sign::Bang) {
        p.setPen(Qt::NoPen);
        p.setBrush(mark);
        p.drawEllipse(c + QPointF(0, u * 1.15), wide * 0.62, wide * 0.62);
    }
    p.restore();
}

inline Sign signOf(healthboard::Mark mark) {
    using healthboard::Mark;
    return mark == Mark::Fine ? Sign::Tick : mark == Mark::Problem ? Sign::Cross : mark == Mark::Watch ? Sign::Bang : Sign::Query;
}

/// The sign alone as a widget.
class SignView final : public QWidget {
public:
    explicit SignView(int size, QWidget *parent = nullptr) : QWidget(parent) { setFixedSize(size, size); setAttribute(Qt::WA_TransparentForMouseEvents); }
    void set(Sign sign, const char *const &ink) { sign_ = sign; ink_ = &ink; update(); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        paintSign(p, QRectF(rect()).adjusted(1, 1, -1, -1), sign_, dials::token(*ink_));
    }
private:
    Sign sign_ = Sign::Query;
    const char *const *ink_ = &theme::MUTED;
};

/// Always one line high, so a longer sentence never moves what is under it: "…" cuts it and the tooltip has it all.
class Strip final : public QFrame {
public:
    explicit Strip(QWidget *parent = nullptr) : QFrame(parent), row_(new QHBoxLayout(this)) {
        setObjectName(QStringLiteral("healthCard"));
        setFixedHeight(std::max(46, fontMetrics().height() + 24));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        row_->setContentsMargins(theme::GAP_L, 0, theme::GAP_M, 0);
        row_->setSpacing(theme::GAP_S);
        row_->addStretch(1);
        aside_ = new QLabel;
        aside_->setProperty("role", "sensorDetail");
        row_->addWidget(aside_);
    }
    void say(healthboard::Mark mark, const QString &strong, const QString &text = {}, const QString &aside = {}, const QString &tip = {}) {
        mark_ = mark;
        strong_ = strong;
        text_ = text;
        tip_ = tip;
        aside_->setText(aside);
        aside_->setVisible(!aside.isEmpty());
        setAccessibleName(QString(strong_ + QLatin1Char(' ') + text_).trimmed());
        const QString alert = mark == healthboard::Mark::Problem ? QStringLiteral("problem") : mark == healthboard::Mark::Watch ? QStringLiteral("watch") : QString();
        if (property("alert").toString() != alert) {
            setProperty("alert", alert);
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }
    QString strong() const { return strong_; }
    healthboard::Mark mark() const { return mark_; }
    /// A key at the right end.
    void addKey(QPushButton *key) { row_->addWidget(key); }
    QSize minimumSizeHint() const override { return {200, height()}; }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip) {
            QString all = cut_ ? QStringLiteral("<b>%1</b> %2").arg(strong_.toHtmlEscaped(), text_.toHtmlEscaped()) : QString();
            if (!tip_.isEmpty()) all += (all.isEmpty() ? QString() : QStringLiteral("<br>")) + tip_.toHtmlEscaped();
            if (all.isEmpty()) QToolTip::hideText();
            else QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), QStringLiteral("<div style='max-width:460px;'>%1</div>").arg(all), this);
            return true;
        }
        return QFrame::event(e);
    }
    void changeEvent(QEvent *e) override {
        QFrame::changeEvent(e);
        if (e->type() == QEvent::FontChange) setFixedHeight(std::max(46, fontMetrics().height() + 24));
    }
    void paintEvent(QPaintEvent *e) override {
        QFrame::paintEvent(e);
        QPainter p(this);
        const double size = 22;
        paintSign(p, QRectF(theme::GAP_L, (height() - size) / 2, size, size), signOf(mark_), healthboard::Seal::ink(mark_));
        int right = width() - theme::GAP_M;
        for (int i = 0; i < row_->count(); ++i)
            if (const QWidget *w = row_->itemAt(i)->widget(); w && !w->isHidden()) right = std::min(right, w->x() - theme::GAP_M);
        QRect line(int(theme::GAP_L + size + theme::GAP_M), 0, 0, height());
        line.setRight(right);
        QFont bold = font();
        bold.setWeight(QFont::DemiBold);
        const QFontMetrics strong(bold), plain(font());
        const int first = strong.horizontalAdvance(strong_), gap = plain.horizontalAdvance(QLatin1Char(' ')) + 2;
        cut_ = first + gap + plain.horizontalAdvance(text_) > line.width();
        p.setFont(bold);
        p.setPen(dials::token(theme::FG));
        p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter, strong.elidedText(strong_, Qt::ElideRight, line.width()));
        line.setLeft(line.left() + first + gap);
        if (line.width() < 30 || text_.isEmpty()) return;
        p.setFont(font());
        p.setPen(dials::token(theme::FG_DIM));
        p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter, plain.elidedText(text_, Qt::ElideRight, line.width()));
    }
private:
    QHBoxLayout *row_;
    QLabel *aside_;
    healthboard::Mark mark_ = healthboard::Mark::Unknown;
    QString strong_, text_, tip_;
    bool cut_ = false;
};

}  // namespace verdict
