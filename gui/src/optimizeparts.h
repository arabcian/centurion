#pragma once
// Parts of the Experimental Optimize page that only paint or place: rows with an exact middle, the balance boxes,
// the bars and the measured values of one setting, the bar at the bottom.
#include "dials.h"
#include "effectwords.h"
#include "homeparts.h"
#include "knobrow.h"
#include "pageparts.h"
#include "trialbar.h"
#include "weightgraph.h"

#include <QAbstractButton>
#include <QFrame>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QTextDocumentFragment>
#include <QTimer>
#include <functional>

namespace optimizeparts {

/// A link inside a sentence, in the colour of the keys.
inline QString linked(const QString &to, const QString &text) {
    return QStringLiteral("<a href='%1' style='color:%2; text-decoration:none;'><b>%3</b></a>").arg(to, QLatin1String(theme::ACCENT), text.toHtmlEscaped());
}

/// A key with a picture and a name. Where its name has no room, only the picture stands in it and the tooltip starts with
/// the name.
class ShortKey final : public QPushButton {
public:
    using QPushButton::QPushButton;
    /// Asks for the room of the picture alone.
    void setShort(bool on) { if (on == short_) return; short_ = on; updateGeometry(); }
    QSize sizeHint() const override { return short_ ? bare() : QPushButton::sizeHint(); }
    QSize minimumSizeHint() const override { return bare(); }
    QSize whole() const { return QPushButton::sizeHint(); }
    bool cut() const { return width() < whole().width(); }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip && cut()) {
            QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), toolTip().isEmpty() ? text() : text() + QStringLiteral("\n\n") + toolTip(), this);
            return true;
        }
        return QPushButton::event(e);
    }
    void paintEvent(QPaintEvent *e) override {
        if (!cut()) { QPushButton::paintEvent(e); return; }
        QStylePainter p(this);
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        p.drawControl(QStyle::CE_PushButton, option);
    }
private:
    QSize bare() const {
        const int arrow = menu() ? style()->pixelMetric(QStyle::PM_MenuButtonIndicator, nullptr, this) : 0;
        return {iconSize().width() + arrow + 2 * theme::GAP_S, QPushButton::sizeHint().height()};
    }
    bool short_ = false;
};

/// Three parts beside each other: the middle one on the axis of the page whatever the sides hold. A side takes the
/// room that is left and shortens its own text; nothing is ever moved to a second line.
class Trio : public QFrame {
public:
    Trio(QWidget *left, QWidget *centre, QWidget *right, int height, int edge = 0) : parts_{left, centre, right}, edge_(edge) {
        for (QWidget *part : parts_) if (part) { part->setParent(this); part->installEventFilter(this); }
        setFixedHeight(height);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    void setEdge(int edge) { if (edge != edge_) { edge_ = edge; place(); } }
    /// The least width of the middle part; it gives way to the sides down to this.
    void setCentreFloor(int floor) { floor_ = floor; place(); }
    /// What a side has beside a middle of its least width, without its distance to it.
    int sideRoom() const { return std::max(0, (width() - 2 * edge_ - (floor_ ? floor_ : parts_[1] ? need(parts_[1]).width() : 0)) / 2 - theme::GAP_M); }
    QSize sizeHint() const override { return {900, height()}; }
    QSize minimumSizeHint() const override { return {320, height()}; }
protected:
    void resizeEvent(QResizeEvent *e) override { QFrame::resizeEvent(e); place(); }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::LayoutRequest || e->type() == QEvent::ShowToParent || e->type() == QEvent::HideToParent) place();
        return false;
    }
    /// Where the left part is cut beside a middle on the axis, the right one goes and the middle moves over.
    void setRightYields() { yields_ = true; }
private:
    static QSize need(const QWidget *w) { return w->sizeHint().expandedTo(w->minimumSizeHint()).expandedTo(w->minimumSize()).boundedTo(w->maximumSize()); }
    void place() {
        const int wide = width() - 2 * edge_;
        int middle = parts_[1] ? need(parts_[1]).width() : 0;
        if (floor_ && parts_[0] && parts_[2]) {
            const int sides = 2 * std::max(std::min(need(parts_[0]).width(), wide / 3), need(parts_[2]).width()) + 2 * theme::GAP_L;
            middle = std::clamp(wide - sides, floor_, std::max(floor_, middle));
        }
        const int side = std::max(0, (wide - middle) / 2 - (parts_[1] ? theme::GAP_M : 0));
        const bool give = yields_ && parts_[0] && parts_[1] && parts_[2] && need(parts_[0]).width() > side;
        if (yields_ && parts_[2] && parts_[2]->isHidden() != give) parts_[2]->setVisible(!give);
        const auto put = [this](QWidget *w, int x, int width) {
            const int h = std::min(w->sizePolicy().verticalPolicy() == QSizePolicy::Expanding ? height() : need(w).height(), height());
            w->setGeometry(x, (height() - h) / 2, width, h);
        };
        if (give) {
            const int left = std::max(0, std::min(need(parts_[0]).width(), wide - middle - theme::GAP_M));
            put(parts_[0], edge_, left);
            put(parts_[1], edge_ + left + std::max(theme::GAP_M, (wide - left - middle) / 2), middle);
            return;
        }
        if (parts_[1]) put(parts_[1], (width() - middle) / 2, middle);
        if (parts_[0]) put(parts_[0], edge_, parts_[1] || !parts_[2] ? side : wide - need(parts_[2]).width() - theme::GAP_M);
        if (parts_[2]) {
            const int w = std::min(side, parts_[2]->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding ? side : need(parts_[2]).width());
            put(parts_[2], width() - edge_ - w, w);
        }
    }
    QWidget *parts_[3];
    int edge_, floor_ = 0;
    bool yields_ = false;
};

/// A bar with zero in its middle: right of it is better, left of it worse. `then`: a white line where a plan leads.
inline void paintBalance(QPainter &p, const QRectF &track, const std::optional<effectwords::Effect> &now, const std::optional<effectwords::Effect> &then, const effectwords::Limits &limits) {
    p.setPen(Qt::NoPen);
    p.setBrush(dials::pit());
    p.drawRoundedRect(track, track.height() / 2, track.height() / 2);
    const double middle = track.center().x(), half = track.width() / 2;
    if (now) {
        const effectwords::Verdict v = effectwords::judge(*now, limits);
        const double reach = effectwords::share(*now, limits) * half;
        if (std::abs(reach) > 1) {
            p.setBrush(dials::token(v.arrows > 0 ? theme::OK : v.arrows < 0 ? theme::WARN : theme::MUTED));
            p.drawRoundedRect(QRectF(std::min(middle, middle + reach), track.y(), std::abs(reach), track.height()), 2, 2);
        }
    }
    p.setBrush(dials::alpha(dials::token(theme::FG), 0.35));
    p.drawRect(QRectF(middle - 0.5, track.y() - 2.5, 1, track.height() + 5));
    if (then) {
        const double x = std::clamp(middle + effectwords::share(*then, limits) * half, track.left() + 1.5, track.right() - 1.5);
        p.setBrush(dials::light() ? dials::token(theme::FG) : QColor(Qt::white));
        p.drawRoundedRect(QRectF(x - 1.5, track.y() - 3, 3, track.height() + 6), 1.5, 1.5);
    }
    p.setBrush(Qt::NoBrush);
}

/// How the machine stands against stock: four boxes for four objectives.
class Balance final : public QWidget {
public:
    struct State {
        effectwords::Effects now;
        std::optional<effectwords::Effects> then;
        QString word;  ///< instead of the verdicts: not measured, could not be worked out, working it out
        bool ask = false;  ///< a press offers the calibration
    };
    explicit Balance(std::function<void()> calibrate) : calibrate_(std::move(calibrate)) { setFixedHeight(48); setMouseTracking(true); }
    void set(const State &state) {
        state_ = state;
        setCursor(state_.ask ? Qt::PointingHandCursor : Qt::ArrowCursor);
        QStringList said;
        for (int i = 0; i < 4; ++i) said << effectwords::objective(i) + QStringLiteral(": ") + wording(i);
        setAccessibleName(said.join(QStringLiteral(", ")));
        update();
    }
    QSize sizeHint() const override { return {4 * 176 + 3 * 8, 48}; }
    QSize minimumSizeHint() const override { return {4 * 92 + 3 * 8, 48}; }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip) {
            const int i = std::clamp(int(static_cast<QHelpEvent *>(e)->pos().x() / (width() / 4.0)), 0, 3);
            const char *context = "optimizestudio::Page";
            QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), QStringLiteral("<div style='max-width:340px;'><b>%1: %2</b><br>%3<br>%4</div>").arg(effectwords::objective(i), wording(i), effectwords::meaning(i),
                QCoreApplication::translate(context, state_.ask ? QT_TRANSLATE_NOOP("optimizestudio::Page", "Nothing was measured on this computer yet. Press to calibrate.")
                    : QT_TRANSLATE_NOOP("optimizestudio::Page", "The bar compares the running settings with the stock ones, the white line shows where the waiting changes lead. It is the calibration's model of your computer, not FPS and not percent."))), this);
            return true;
        }
        return QWidget::event(e);
    }
    void mousePressEvent(QMouseEvent *e) override { if (state_.ask && e->button() == Qt::LeftButton && calibrate_) calibrate_(); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QFont small = knobs::smallFont(this);
        QFont strong = small;
        strong.setWeight(QFont::DemiBold);
        const double w = (width() - 3 * 8) / 4.0, inset = w < 160 ? 9 : 11;
        // Boxes too narrow for both say the name; the bar and its colour say the rest.
        bool both = true;
        for (int i = 0; i < 4; ++i)
            both = both && QFontMetricsF(small).horizontalAdvance(effectwords::objective(i)) + QFontMetricsF(strong).horizontalAdvance(wording(i)) + 5 <= w - 1 - 2 * inset;
        bool dash = !both && !state_.word.isEmpty();  // the tooltip says the word whole
        for (int i = 0; i < 4; ++i)
            dash = dash && QFontMetricsF(small).horizontalAdvance(effectwords::objective(i)) + QFontMetricsF(strong).horizontalAdvance(QStringLiteral("–")) + 5 <= w - 1 - 2 * inset;
        for (int i = 0; i < 4; ++i) {
            const QRectF box(i * (w + 8) + 0.5, 0.5, w - 1, height() - 1);
            p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.06), 1));
            p.setBrush(dials::pit());
            p.drawRoundedRect(box, 11, 11);
            p.setBrush(Qt::NoBrush);
            const auto &now = state_.now[std::size_t(i)];
            const auto then = state_.then ? (*state_.then)[std::size_t(i)] : std::nullopt;
            const QRectF line = box.adjusted(inset, 5, -inset, -(box.height() - 24));
            const auto &shown = then ? then : now;
            const effectwords::Verdict v = shown ? effectwords::judge(*shown, effectwords::STATE) : effectwords::Verdict{};
            const QString word = both ? wording(i) : dash ? QStringLiteral("–") : QString();
            p.setFont(strong);
            const double wordWidth = std::min(line.width(), QFontMetricsF(strong).horizontalAdvance(word));
            p.setPen(dials::token(!state_.word.isEmpty() || !shown || !v.arrows ? theme::FG_DIM : v.arrows > 0 ? theme::OK : theme::WARN));
            p.drawText(line, Qt::AlignRight | Qt::AlignVCenter, QFontMetricsF(strong).elidedText(word, Qt::ElideRight, wordWidth + 1));
            p.setFont(small);
            p.setPen(dials::token(theme::FG));
            p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter, QFontMetricsF(small).elidedText(effectwords::objective(i), Qt::ElideRight, line.width() - (word.isEmpty() ? 0 : wordWidth + 4)));
            paintBalance(p, QRectF(line.x(), box.bottom() - 15, line.width(), 5), now, then, effectwords::STATE);
        }
    }
private:
    QString wording(int i) const {
        if (!state_.word.isEmpty()) return state_.word;
        const auto &now = state_.now[std::size_t(i)];
        const auto then = state_.then ? (*state_.then)[std::size_t(i)] : std::nullopt;
        if (!now && !then) return QStringLiteral("–");
        const QString was = now ? effectwords::word(effectwords::judge(*now, effectwords::STATE)) : QString();
        if (!then) return was;
        const QString will = effectwords::word(effectwords::judge(*then, effectwords::STATE));
        return will == was ? will : QStringLiteral("→ ") + will;
    }
    State state_;
    std::function<void()> calibrate_;
};

/// The six weights as bars with a word: the panel beside the list. Solid is measured, hatched is estimated. The white
/// line is the waiting value; the paler part of a bar is what it adds to the running one.
class WeightBars final : public QWidget {
public:
    struct Line {
        QString name, word, under, tip;            ///< under: a second, smaller line
        std::optional<weightgraph::Mark> bar, opposite, then;  ///< opposite: a second bar, to the other side
        int tone = 0;                              ///< of the word: better, worse, neither
    };
    explicit WeightBars(const QList<Line> &lines, QWidget *parent = nullptr) : QWidget(parent), lines_(lines) {
        QStringList said;
        for (const Line &l : lines_) {
            said << l.name + QStringLiteral(": ") + l.word + (l.under.isEmpty() ? QString() : QStringLiteral(" (") + l.under + QLatin1Char(')'));
            for (const auto &m : {l.bar, l.opposite, l.then}) if (m && m->verdict.arrows) (m->measured ? solid_ : hatched_) = true;
            line_ = line_ || l.then;
        }
        setAccessibleName(said.join(QStringLiteral(", ")));
        QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setSizePolicy(policy);
        setFixedHeight(tall());
    }
protected:
    void changeEvent(QEvent *e) override { QWidget::changeEvent(e); if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) setFixedHeight(tall()); }
    bool event(QEvent *e) override {
        if (e->type() != QEvent::ToolTip) return QWidget::event(e);
        const auto *help = static_cast<QHelpEvent *>(e);
        int y = 0;
        for (const Line &l : lines_) {
            y += height(l);
            if (help->pos().y() >= y) continue;
            QToolTip::showText(help->globalPos(), QStringLiteral("<div style='max-width:340px;'><b>%1: %2</b><br>%3</div>").arg(l.name.toHtmlEscaped(), l.word.toHtmlEscaped(), l.tip.toHtmlEscaped()), this);
            return true;
        }
        QToolTip::hideText();
        return true;
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        // The bar gets what the longest name and the longest word leave.
        double name = 0, said = 0;
        for (const Line &l : lines_) { name = std::max(name, fontMetrics().horizontalAdvance(l.name) + 8.0); said = std::max(said, fontMetrics().horizontalAdvance(l.word) + 9.0); }
        name = std::min(name, width() * 0.40);
        const double bar = std::clamp(width() - name - said, 40.0, width() * 0.40);
        double y = 0;
        for (const Line &l : lines_) {
            const QRectF row(0, y, width(), line());
            y += height(l);
            p.setFont(font());
            p.setPen(dials::token(theme::FG));
            p.drawText(row, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(l.name, Qt::ElideRight, int(name - 4)));
            const QRectF track(name, row.center().y() - 4, bar, 8);
            p.setPen(Qt::NoPen);
            p.setBrush(dials::pit());
            p.drawRoundedRect(track, 4, 4);
            const double middle = track.center().x(), half = track.width() / 2;
            for (const auto &m : {l.bar, l.opposite}) if (m) {
                const double reach = m->share * half;
                if (std::abs(reach) > 1) fill(p, QRectF(std::min(middle, middle + reach), track.y(), std::abs(reach), track.height()), *m);
            }
            if (l.then) {
                const double now = l.bar && l.bar->share * l.then->share > 0 ? l.bar->share * half : 0, will = l.then->share * half;
                if (std::abs(will) > std::abs(now) + 1) {
                    p.setOpacity(0.6);
                    fill(p, QRectF(middle + std::min(now, will), track.y(), std::abs(will - now), track.height()), *l.then);
                    p.setOpacity(1);
                }
            }
            p.setPen(Qt::NoPen);
            p.setBrush(dials::alpha(dials::token(theme::FG), 0.35));
            p.drawRect(QRectF(middle - 0.5, track.y() - 2, 1, track.height() + 4));
            if (l.then) stroke(p, std::clamp(middle + l.then->share * half, track.left() + 1.5, track.right() - 1.5), track);
            p.setBrush(Qt::NoBrush);
            p.setPen(dials::token(l.tone > 0 ? theme::OK : l.tone < 0 ? theme::WARN : theme::FG_DIM));
            p.drawText(row, Qt::AlignRight | Qt::AlignVCenter, p.fontMetrics().elidedText(l.word, Qt::ElideRight, int(width() - name - bar - 8)));
            if (l.under.isEmpty()) continue;
            p.setFont(knobs::smallFont(this));
            p.setPen(dials::token(theme::MUTED));
            p.drawText(QRectF(8, row.bottom(), width() - 8, small()), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(l.under, Qt::ElideRight, width() - 8));
        }
        legend(&p, y + 6);
    }
    void resizeEvent(QResizeEvent *e) override { QWidget::resizeEvent(e); setFixedHeight(tall()); }
private:
    static void fill(QPainter &p, const QRectF &r, const weightgraph::Mark &m) {
        const QColor ink = dials::token(m.verdict.arrows > 0 ? theme::OK : m.verdict.arrows < 0 ? theme::WARN : theme::MUTED);
        QPainterPath shape;
        shape.addRoundedRect(r, 2, 2);
        if (m.measured) { p.fillPath(shape, ink); return; }
        p.save();
        p.setClipPath(shape, Qt::IntersectClip);
        p.setPen(QPen(ink, 1.3));
        for (double x = r.left() - r.height(); x < r.right(); x += 4) p.drawLine(QPointF(x, r.bottom()), QPointF(x + r.height(), r.top()));
        p.restore();
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ink, 1));
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 2, 2);
        p.setPen(Qt::NoPen);
    }
    static void stroke(QPainter &p, double x, const QRectF &track) {
        p.setPen(Qt::NoPen);
        p.setBrush(dials::light() ? dials::token(theme::FG) : QColor(Qt::white));
        p.drawRoundedRect(QRectF(x - 1.5, track.y() - 3, 3, track.height() + 6), 1.5, 1.5);
    }
    /// What the marks mean, only those that are there, on as many lines as they need. Returns the height; `p`: also paints.
    int legend(QPainter *p, double top) const {
        const QFont font = knobs::smallFont(this);
        const QFontMetrics metrics(font);
        weightgraph::Mark solid, hatched;
        solid.measured = true;
        double x = 0, y = top;
        bool any = false;
        const auto entry = [&](bool there, const char *text, const auto &draw) {
            if (!there) return;
            const QString said = weightgraph::tr(text);
            const double wide = 21 + metrics.horizontalAdvance(said) + 2;
            if (x > 0 && x + wide > width()) { x = 0; y += small() + 2; }
            any = true;
            if (p) {
                draw(QRectF(x, y + (small() - 8) / 2.0, 16, 8));
                p->setBrush(Qt::NoBrush);
                p->setFont(font);
                p->setPen(dials::token(theme::MUTED));
                p->drawText(QRectF(x + 21, y, wide - 21, small()), Qt::AlignLeft | Qt::AlignVCenter, said);
            }
            x += wide + 12;
        };
        entry(solid_, QT_TRANSLATE_NOOP("WeightGraph", "measured"), [&](const QRectF &r) { fill(*p, r, solid); });
        entry(hatched_, QT_TRANSLATE_NOOP("WeightGraph", "estimate"), [&](const QRectF &r) { fill(*p, r, hatched); });
        entry(line_, QT_TRANSLATE_NOOP("WeightGraph", "waiting"), [&](const QRectF &r) { stroke(*p, r.center().x(), r); });
        return any ? int(y - top) + small() : 0;
    }
    int line() const { return fontMetrics().height() + 6; }
    int small() const { return QFontMetrics(knobs::smallFont(this)).height(); }
    int height(const Line &l) const { return line() + (l.under.isEmpty() ? 0 : small() + 3); }
    int tall() const {
        const int signs = legend(nullptr, 0);
        int all = signs ? signs + 8 : 0;
        for (const Line &l : lines_) all += height(l);
        return all;
    }
    using QWidget::height;
    QList<Line> lines_;
    bool solid_ = false, hatched_ = false, line_ = false;
};

/// One measured value with its four verdicts; a press puts the value in the editor.
class ValueKey final : public QAbstractButton {
public:
    ValueKey(const QString &value, const QString &remark, const effectwords::Effects &effects, bool current, QWidget *parent = nullptr)
        : QAbstractButton(parent), value_(value), remark_(remark), current_(current) {
        known_.kind = knobs::Known::Measured;
        known_.effects = effects;
        setFixedHeight(fontMetrics().height() + 9);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_Hover);
        setAccessibleName(value + (remark.isEmpty() ? QString() : QLatin1Char(' ') + remark) + QStringLiteral(", ") + knobs::spoken(known_));
        setToolTip(knobs::spoken(known_));
    }
    static double columns(int width) { return width * 0.60; }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (current_ || underMouse() || hasFocus()) {
            p.setPen(hasFocus() ? QPen(dials::token(theme::ACCENT), 1) : QPen(Qt::NoPen));
            p.setBrush(dials::alpha(dials::token(theme::ACCENT), current_ ? 0.16 : 0.07));
            p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
        }
        const double cells = columns(width()), room = width() - cells - 10;
        QFont strong = font();
        strong.setWeight(QFont::DemiBold);
        p.setFont(strong);
        p.setPen(dials::token(current_ ? theme::ACCENT : theme::FG));
        const QString shown = p.fontMetrics().elidedText(value_, Qt::ElideRight, int(room));
        p.drawText(QRectF(6, 0, room, height()), Qt::AlignLeft | Qt::AlignVCenter, shown);
        const double used = p.fontMetrics().horizontalAdvance(shown) + 5;
        p.setFont(font());
        p.setPen(dials::token(theme::MUTED));
        if (room - used > 12) p.drawText(QRectF(6 + used, 0, room - used, height()), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(remark_, Qt::ElideRight, int(room - used)));
        knobs::paintKnown(p, QRectF(width() - cells, 0, cells, height()), known_, false);
    }
private:
    QString value_, remark_;
    bool current_;
    knobs::Known known_;
};
class ValueHeads final : public QWidget {
public:
    explicit ValueHeads(QWidget *parent = nullptr) : QWidget(parent) { setFixedHeight(fontMetrics().height() + 2); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setFont(knobs::smallFont(this));
        p.setPen(dials::token(theme::MUTED));
        const double cells = ValueKey::columns(width()), w = cells / 4;
        for (int i = 0; i < 4; ++i)
            p.drawText(QRectF(width() - cells + i * w, 0, w, height()), Qt::AlignCenter, p.fontMetrics().elidedText(effectwords::objective(i), Qt::ElideRight, int(w) - 2));
    }
};

/// A name and what stands for it. Both on one line when they fit, else the value under the name: never a narrow column
/// of single words. `under`: always on two lines, for a list whose entries should all look the same.
class Fact final : public QFrame {
public:
    Fact(const QString &name, const QString &value, bool under = false, QWidget *parent = nullptr) : QFrame(parent), name_(new QLabel(name, this)), value_(new QLabel(value, this)), under_(under) {
        setObjectName(QStringLiteral("healthFact"));
        name_->setProperty("role", "sensorDetail");
        value_->setProperty("role", "factValue");
        for (QLabel *l : {name_, value_}) { l->setTextFormat(Qt::PlainText); l->setWordWrap(true); l->setTextInteractionFlags(Qt::TextSelectableByMouse); }
        QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
    }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override {
        return 2 * EDGE + (stacked(width) ? name_->heightForWidth(width) + 1 + value_->heightForWidth(width) : std::max(wide(name_).height(), wide(value_).height()));
    }
    QSize sizeHint() const override { return {200, heightForWidth(200)}; }
    QSize minimumSizeHint() const override { return {80, 2 * EDGE + wide(name_).height()}; }
protected:
    void resizeEvent(QResizeEvent *e) override {
        QFrame::resizeEvent(e);
        setMinimumHeight(heightForWidth(width()));  // a full column would take the room for a long name's last line
        place();
    }
    void changeEvent(QEvent *e) override { QFrame::changeEvent(e); if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) updateGeometry(); }
private:
    static constexpr int EDGE = 5;
    static QSize wide(const QLabel *l) { l->ensurePolished(); const QFontMetrics m(l->font()); return {m.horizontalAdvance(l->text()) + 2, m.height()}; }
    bool stacked(int width) const { return under_ || wide(name_).width() + 12 + wide(value_).width() > width; }
    void place() {
        const bool two = stacked(width());
        value_->setAlignment((two ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
        if (two) {
            const int h = name_->heightForWidth(width());
            name_->setGeometry(0, EDGE, width(), h);
            value_->setGeometry(0, EDGE + h + 1, width(), value_->heightForWidth(width()));
        } else {
            const int name = wide(name_).width();
            name_->setGeometry(0, 0, name, height());
            value_->setGeometry(name, 0, width() - name, height());
        }
    }
    QLabel *name_, *value_;
    bool under_;
};

/// The bar under the page: two quiet keys, the one action, one sentence. During a trial its edge turns amber and a
/// line under it runs down; nothing else of the page moves.
class Bar final : public Trio {
public:
    Bar() : Bar(new QPushButton, new QPushButton, new QPushButton, new QLabel, new QLabel) {}
    QPushButton *const first, *const second, *const primary;
    void setPrimary(const QString &text, bool enabled) { if (primary->text() != text) primary->setText(text); primary->setEnabled(enabled); }
    void setSides(const QString &one, const QString &two, bool on) {
        for (const auto &[key, text] : {std::pair(first, one), std::pair(second, two)}) {
            if (!text.isEmpty() && key->text() != text) key->setText(text);
            key->setVisible(!text.isEmpty());
            key->setEnabled(on);
        }
    }
    /// Puts a key at each side of the primary one. Both have one width, so the primary stays on the axis.
    void flank(QPushButton *before, QPushButton *after) {
        auto *row = static_cast<QHBoxLayout *>(primary->parentWidget()->layout());
        row->insertWidget(0, before, 0, Qt::AlignVCenter);
        row->addWidget(after, 0, Qt::AlignVCenter);
    }
    /// `html` may hold a link. The badge says how much of the forecast was measured.
    void say(const QString &html, const char *tone, const QString &badge = {}) {
        const QString text = tone ? QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(tone), html) : html;
        if (sentence_->text() != text) sentence_->setText(text);
        if (badge_->text() != badge) badge_->setText(badge);
        badge_->setVisible(!badge.isEmpty());
        // The bar itself says it where a narrow page has no room for the sentence.
        const QString said = QTextDocumentFragment::fromHtml(html).toPlainText();
        setToolTip(badge.isEmpty() ? said : said + QStringLiteral("\n") + badge);
    }
    void onLink(std::function<void(const QString &)> then) { QObject::connect(sentence_, &QLabel::linkActivated, this, [then = std::move(then)](const QString &to) { then(to); }); }
    /// 0 ends the trial's look.
    void setDeadline(qint64 deadlineMs, qint64 totalMs) {
        if (deadlineMs == deadline_) return;
        deadline_ = deadlineMs;
        total_ = std::max<qint64>(1, totalMs);
        setProperty("trial", deadline_ > 0);
        style()->unpolish(this);
        style()->polish(this);
        if (deadline_) clock_.start(50); else clock_.stop();
        update();
    }
protected:
    void paintEvent(QPaintEvent *e) override {
        Trio::paintEvent(e);
        if (!deadline_) return;
        const double left = std::clamp(double(deadline_ - TrialBar::nowMs()) / double(total_), 0.0, 1.0);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(dials::token(theme::WARN));
        const double room = width() - 56.0;
        p.drawRoundedRect(QRectF(28, height() - 4, room * left, 2.5), 1.2, 1.2);
    }
private:
    Bar(QPushButton *one, QPushButton *two, QPushButton *main, QLabel *sentence, QLabel *badge)
        : Trio(keys(one, two), pageparts::strip({main}), side(sentence, badge), 58, 18), first(one), second(two), primary(main), sentence_(sentence), badge_(badge) {
        setObjectName(QStringLiteral("actionBar"));
        pageparts::primary(main);
        main->setMinimumWidth(216);
        badge->setObjectName(QStringLiteral("healthPill"));
        badge->setProperty("state", "fine");
        badge->hide();
        setRightYields();
        QObject::connect(&clock_, &QTimer::timeout, this, [this] { update(0, height() - 6, width(), 6); });
    }
    static QWidget *keys(QPushButton *one, QPushButton *two) {
        auto *host = pageparts::strip({one, two});
        static_cast<QHBoxLayout *>(host->layout())->addStretch(1);
        return host;
    }
    static QWidget *side(QLabel *sentence, QLabel *badge) {
        auto *host = new QWidget;
        host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        auto *row = new QHBoxLayout(host);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(theme::GAP_S);
        sentence->setTextFormat(Qt::RichText);
        sentence->setWordWrap(true);
        sentence->setProperty("role", "sensorDetail");
        sentence->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        sentence->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        row->addWidget(sentence, 1);
        row->addWidget(badge, 0, Qt::AlignVCenter);
        return host;
    }
    QLabel *sentence_, *badge_;
    QTimer clock_;
    qint64 deadline_ = 0, total_ = 1;
};

/// A few choices side by side in one rail; a list to open where they have no room.
class Segments final : public homeparts::SegmentCombo {
public:
    Segments(const QStringList &names, std::function<void(int)> chosen) {
        addItems(names);
        setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        setMinimumContentsLength(1);
        QObject::connect(this, &QComboBox::activated, this, [chosen = std::move(chosen)](int i) { chosen(i); });
    }
    void choose(int index) { setCurrentIndex(index); }
    int index() const { return currentIndex(); }
};

}  // namespace optimizeparts
