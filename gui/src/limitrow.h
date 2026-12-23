#pragma once
// Parts of the Experimental Firmware page: one row per limit, its picture, its rail and the power scale over a
// panel. Presentation only: nothing here reads or writes hardware. Everything is drawn from the palette at paint
// time, so it follows theme and scale. Two colours tell the panels apart: processor = accent, graphics = purple.
#include "glyphs.h"
#include "theme.h"

#include <QCoreApplication>
#include <QFrame>
#include <QFontMetrics>
#include <QGridLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QSlider>
#include <QStyleOptionSlider>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <optional>

namespace limitui {

inline QColor domainColor(bool gpu) { return QColor(QLatin1String(gpu ? theme::PURPLE : theme::ACCENT)); }

/// A two-tone picture on a tinted tile. The three package limits are one family: the same time axis with a
/// steady, a slow and a short burst of power, over the dashed level the burst falls back to.
class LimitIcon final : public QWidget {
public:
    LimitIcon(const QString &picture, bool gpu, bool tile = true) : picture_(picture), gpu_(gpu), tile_(tile) {
        setMinimumSize(36, 36);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    QSize sizeHint() const override { return {36, 36}; }

protected:
    void paintEvent(QPaintEvent *) override {
        const auto is = [this](const char *name) { return picture_ == QLatin1String(name); };
        const QColor ink = isEnabled() ? domainColor(gpu_) : QColor(QLatin1String(theme::MUTED));
        const QColor fg(QLatin1String(theme::FG));
        const QColor bright = isEnabled() ? QColor((ink.red() + 2 * fg.red()) / 3, (ink.green() + 2 * fg.green()) / 3,
                                                   (ink.blue() + 2 * fg.blue()) / 3) : ink;
        const auto wash = [&ink](int alpha) { QColor c = ink; c.setAlpha(alpha); return c; };
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double side = std::min(width(), height());
        p.translate((width() - side) / 2, (height() - side) / 2);
        p.scale(side / 36, side / 36);
        if (tile_) {
            QLinearGradient face(0, 0, 0, 36);
            face.setColorAt(0, wash(56));
            face.setColorAt(1, wash(20));
            p.setPen(QPen(wash(72), 1));
            p.setBrush(face);
            p.drawRoundedRect(QRectF(0.5, 0.5, 35, 35), 9.5, 9.5);
        }
        const auto stroke = [](const QColor &c, double w) { return QPen(c, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin); };
        const QPen line = stroke(ink, 1.7), lit = stroke(bright, 1.7);
        const QBrush soft(wash(70));
        p.setPen(line);
        p.setBrush(soft);
        const auto dot = [&](double x, double y, double r, const QColor &c) {
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            p.drawEllipse(QPointF(x, y), r, r);
            p.setPen(line);
            p.setBrush(soft);
        };
        const auto bolt = [&](double x, double y, double s) {  // centred on x, y; s = half its height
            QPolygonF b{{0.25, -1}, {-0.62, 0.16}, {-0.08, 0.16}, {-0.25, 1}, {0.62, -0.2}, {0.08, -0.2}};
            for (QPointF &at : b) at = QPointF(x, y) + at * s;
            p.setPen(stroke(bright, 0.8));
            p.setBrush(bright);
            p.drawPolygon(b);
            p.setPen(line);
            p.setBrush(soft);
        };
        const auto arrow = [&](double x1, double x2, double y) {
            const double d = x2 > x1 ? -2.6 : 2.6;
            p.drawLine(QPointF(x1, y), QPointF(x2, y));
            p.setBrush(Qt::NoBrush);
            p.drawPolyline(QPolygonF{{x2 + d, y - 2.6}, {x2, y}, {x2 + d, y + 2.6}});
            p.setBrush(soft);
        };
        const auto fan = [&](double x, double y, double r) {
            for (int i = 0; i < 3; ++i) {
                p.save();
                p.translate(x, y);
                p.rotate(i * 120);
                QPainterPath blade(QPointF(0, 0));
                blade.cubicTo(-r * 0.8, -r * 0.4, -r * 0.45, -r, r * 0.2, -r * 0.92);
                blade.cubicTo(r * 0.5, -r * 0.7, r * 0.25, -r * 0.3, 0, 0);
                p.fillPath(blade, bright);
                p.restore();
            }
        };

        if (is("sustained") || is("slow") || is("fast")) {
            QPainterPath curve;
            if (is("sustained")) {
                curve.moveTo(8, 26);
                curve.cubicTo(10.5, 26, 10, 14.5, 13.5, 14.5);
                curve.lineTo(28, 14.5);
            } else if (is("slow")) {
                curve.moveTo(8, 26);
                curve.cubicTo(11, 26, 10.5, 10, 16.5, 10);
                curve.cubicTo(22, 10, 21.5, 19, 28, 19);
            } else {
                curve.moveTo(8, 26);
                curve.lineTo(11, 26);
                curve.cubicTo(13, 26, 13, 8, 14.8, 8);
                curve.cubicTo(16.6, 8, 16.4, 19, 20, 19);
                curve.lineTo(28, 19);
            }
            QPainterPath area = curve;
            area.lineTo(28, 27.5);
            area.lineTo(8, 27.5);
            area.closeSubpath();
            QLinearGradient under(0, 8, 0, 27.5);
            under.setColorAt(0, wash(150));
            under.setColorAt(1, wash(20));
            p.fillPath(area, under);
            if (!is("sustained")) {  // the level it falls back to
                QPen dash = stroke(wash(170), 1.2);
                dash.setDashPattern({0.4, 2.6});
                p.setPen(dash);
                p.drawLine(QPointF(8, 19), QPointF(28, 19));
            }
            p.setPen(lit);
            p.setBrush(Qt::NoBrush);
            p.drawPath(curve);
            p.setPen(line);
            p.drawLine(QPointF(7.5, 28), QPointF(28.5, 28));
        } else if (is("cross")) {  // two chips under load that share one budget
            p.drawRoundedRect(QRectF(7.5, 7.5, 14, 14), 3.2, 3.2);
            p.drawRoundedRect(QRectF(14.5, 14.5, 14, 14), 3.2, 3.2);
            bolt(18, 18, 5);
        } else if (is("temp")) {
            QPainterPath glass;
            glass.moveTo(12, 20.5);
            glass.lineTo(12, 10.5);
            glass.arcTo(QRectF(12, 7.2, 6.6, 6.6), 180, -180);
            glass.lineTo(18.6, 20.5);
            glass.arcTo(QRectF(9.8, 18.5, 11, 11), 53, -286);
            glass.closeSubpath();
            p.drawPath(glass);
            p.setPen(stroke(bright, 2.4));
            p.drawLine(QPointF(15.3, 14.5), QPointF(15.3, 23));
            dot(15.3, 24, 3, bright);
            for (double y : {10.0, 14.0, 18.0}) p.drawLine(QPointF(23, y), QPointF(y == 14 ? 25.6 : 27.6, y));
        } else if (is("clock")) {  // a stopwatch with the window marked on it
            p.drawEllipse(QPointF(18, 19.6), 9, 9);
            p.setPen(Qt::NoPen);
            p.setBrush(wash(190));
            p.drawPie(QRectF(12, 13.6, 12, 12), 90 * 16, -125 * 16);
            p.setPen(line);
            p.drawLine(QPointF(15.6, 7), QPointF(20.4, 7));
            p.drawLine(QPointF(18, 7), QPointF(18, 10.4));
            p.drawLine(QPointF(25.2, 11.2), QPointF(26.6, 9.8));
            p.setPen(lit);
            p.drawLine(QPointF(18, 19.6), QPointF(18, 14.8));
        } else if (is("card") || is("gpu")) {  // a graphics card seen from its fan
            p.drawPolyline(QPolygonF{{6.6, 9}, {8.4, 9}, {8.4, 27.5}});
            p.drawRoundedRect(QRectF(8.4, 11, 21, 12.6), 2.6, 2.6);
            p.setBrush(QColor(QLatin1String(theme::BG1)));
            p.drawEllipse(QPointF(16.2, 17.3), 4.3, 4.3);
            fan(16.2, 17.3, 3.6);
            if (is("card")) bolt(25, 17.3, 4.4);
            else {
                p.setPen(stroke(bright, 1.5));
                for (double y : {15.0, 17.3, 19.6}) p.drawLine(QPointF(23.6, y), QPointF(26.6, y));
                p.setPen(line);
            }
            for (double x : {13.0, 16.0, 19.0, 22.0}) p.drawLine(QPointF(x, 24.2), QPointF(x, 26.6));
        } else if (is("gauge")) {  // a gauge driven into its upper end
            const QRectF dial(7.5, 9.5, 21, 21);
            p.setBrush(Qt::NoBrush);
            p.setPen(stroke(wash(110), 3));
            p.drawArc(dial, 200 * 16, -220 * 16);
            p.setPen(stroke(bright, 3));
            p.drawArc(dial, 50 * 16, -70 * 16);
            p.setPen(stroke(ink, 2));
            p.drawLine(QPointF(18, 20), QPointF(22.6, 14.8));
            dot(18, 20, 2.3, ink);
        } else if (is("transfer")) {  // power handed from the graphics chip to the processor
            p.drawRoundedRect(QRectF(6.6, 11, 9, 14), 2.4, 2.4);
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(20.4, 11, 9, 14), 2.4, 2.4);
            p.setPen(stroke(bright, 1.9));
            arrow(10.6, 25, 18);
        } else if (is("plug")) {  // the mains plug, and more of it
            p.drawLine(QPointF(12.4, 7.6), QPointF(12.4, 12));
            p.drawLine(QPointF(18.6, 7.6), QPointF(18.6, 12));
            QPainterPath plug(QPointF(8.6, 12.4));
            plug.lineTo(22.4, 12.4);
            plug.lineTo(22.4, 15.5);
            plug.cubicTo(22.4, 24, 8.6, 24, 8.6, 15.5);
            plug.closeSubpath();
            p.drawPath(plug);
            p.setBrush(Qt::NoBrush);
            p.drawLine(QPointF(15.5, 22), QPointF(15.5, 28));
            p.setPen(stroke(bright, 2));
            p.drawLine(QPointF(25.5, 20.6), QPointF(25.5, 27.4));
            p.drawLine(QPointF(22.1, 24), QPointF(28.9, 24));
        } else if (is("rom")) {  // a firmware chip with a write going in
            p.drawRoundedRect(QRectF(10.5, 8, 15, 20), 2.6, 2.6);
            for (double y : {12.0, 18.0, 24.0}) {
                p.drawLine(QPointF(7, y), QPointF(10.5, y));
                p.drawLine(QPointF(25.5, y), QPointF(29, y));
            }
            p.setPen(stroke(bright, 1.8));
            p.setBrush(Qt::NoBrush);
            p.drawPolyline(QPolygonF{{16, 14.6}, {13.6, 18}, {16, 21.4}});
            p.drawPolyline(QPolygonF{{20, 14.6}, {22.4, 18}, {20, 21.4}});
        } else if (is("cpu")) {
            for (double at : {13.6, 18.0, 22.4}) {
                p.drawLine(QPointF(at, 6.4), QPointF(at, 9.6));
                p.drawLine(QPointF(at, 26.4), QPointF(at, 29.6));
                p.drawLine(QPointF(6.4, at), QPointF(9.6, at));
                p.drawLine(QPointF(26.4, at), QPointF(29.6, at));
            }
            p.drawRoundedRect(QRectF(9.6, 9.6, 16.8, 16.8), 3.4, 3.4);
            p.setPen(stroke(bright, 1.5));
            p.setBrush(wash(120));
            p.drawRoundedRect(QRectF(14.2, 14.2, 7.6, 7.6), 1.8, 1.8);
        } else {  // any other attribute: two sliders
            for (const QPointF &knob : {QPointF(22, 13.5), QPointF(14, 22.5)}) {
                p.drawLine(QPointF(8, knob.y()), QPointF(28, knob.y()));
                dot(knob.x(), knob.y(), 2.9, bright);
            }
        }
    }

private:
    const QString picture_;
    const bool gpu_, tile_;
};

/// The limit's slider, with the factory value marked on the rail where it lies.
class LimitRail final : public QSlider {
public:
    LimitRail(bool gpu, std::optional<int> factory) : QSlider(Qt::Horizontal), factory_(factory) {
        setObjectName(QStringLiteral("limitRail"));
        setProperty("domain", gpu ? "gpu" : "cpu");
        setMinimumWidth(110);
        setMinimumHeight(18);
    }
    std::optional<int> factory() const { return factory_ && *factory_ >= minimum() && *factory_ <= maximum() ? factory_ : std::nullopt; }
    /// The knob's centre when the slider stands at `v`.
    double xOf(int v) const {
        QStyleOptionSlider o;
        initStyleOption(&o);
        o.sliderPosition = o.sliderValue = v;
        return style()->subControlRect(QStyle::CC_Slider, &o, QStyle::SC_SliderHandle, this).toRectF().center().x();
    }

protected:
    void paintEvent(QPaintEvent *event) override {
        QSlider::paintEvent(event);
        const auto at = factory();
        if (!at || std::abs(xOf(*at) - xOf(value())) < 9) return;  // under the knob
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        QColor mark(QLatin1String(theme::FG_DIM));
        mark.setAlpha(isEnabled() ? 210 : 110);
        p.setBrush(mark);
        p.drawRoundedRect(QRectF(xOf(*at) - 1, height() / 2.0 - 7, 2, 14), 1, 1);
    }

private:
    const std::optional<int> factory_;
};

/// The ends of a rail and its factory value, each under its own place. An end that would touch the factory
/// value's text is left out.
class RailScale final : public QWidget {
public:
    explicit RailScale(const LimitRail *rail) : rail_(rail) {
        setProperty("role", "muted");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        connect(rail, &QSlider::rangeChanged, this, qOverload<>(&QWidget::update));
    }
    QSize sizeHint() const override { return {80, QFontMetrics(small()).height()}; }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setFont(small());
        const QFontMetrics fm(p.font());
        p.setPen(QColor(QLatin1String(theme::MUTED)));
        const QString from = QString::number(rail_->minimum()), to = QString::number(rail_->maximum());
        const double toLeft = width() - fm.horizontalAdvance(to);
        double left = 1e9, right = -1e9;
        if (const auto factory = rail_->factory()) {
            const QString text = tr_(*factory);
            const double w = fm.horizontalAdvance(text);
            left = std::clamp(rail_->xOf(*factory) - w / 2, 0.0, std::max(0.0, width() - w));
            right = left + w;
            p.drawText(QPointF(left, fm.ascent()), text);
        }
        const int gap = 6;
        if (fm.horizontalAdvance(from) + gap <= left) p.drawText(QPointF(0, fm.ascent()), from);
        if (toLeft - gap >= right) p.drawText(QPointF(toLeft, fm.ascent()), to);
    }

private:
    static QString tr_(int v) { return QCoreApplication::translate("FwattrTab", "default %1").arg(v); }
    QFont small() const {
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * theme::SMALL_PT / theme::BODY_PT);
        return f;
    }
    const LimitRail *rail_;
};

/// The limits of one panel on one power scale, in the order of their values.
class PowerScale final : public QWidget {
public:
    struct Mark { QString name; int watts; };
    explicit PowerScale(bool gpu) : gpu_(gpu) {
        setMinimumWidth(120);
        setMinimumHeight(2 * QFontMetrics(font()).height() + 18);
    }
    void set(QList<Mark> marks, int full) {
        std::stable_sort(marks.begin(), marks.end(), [](const Mark &a, const Mark &b) { return a.watts < b.watts; });
        marks_ = std::move(marks);
        full_ = full;
        QStringList said;
        for (const Mark &m : std::as_const(marks_)) said << QStringLiteral("%1 %2 W").arg(m.name).arg(m.watts);
        setAccessibleName(said.join(QStringLiteral(", ")));
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QFont plain = font();
        plain.setPointSizeF(plain.pointSizeF() * theme::SMALL_PT / theme::BODY_PT);
        QFont strong = plain;
        strong.setWeight(QFont::DemiBold);
        const QFontMetrics fm(plain), fs(strong);
        const QColor muted(QLatin1String(theme::MUTED)), fg(QLatin1String(isEnabled() ? theme::FG : theme::MUTED));
        const QColor ink = isEnabled() ? domainColor(gpu_) : QColor(QLatin1String(theme::BORDER));
        const QString end = full_ > 0 ? QStringLiteral("%1 W").arg(full_) : QString();
        const double h = 8, y = (height() - h) / 2.0, w = width() - (end.isEmpty() ? 0 : fm.horizontalAdvance(end) + 12);
        p.setPen(QPen(QColor(QLatin1String(theme::BORDER_SOFT)), 1));
        p.setBrush(QColor(QLatin1String(theme::WELL)));
        const QRectF rail(0.5, y, w - 1, h);
        p.drawRoundedRect(rail, h / 2, h / 2);
        if (marks_.isEmpty() || full_ <= 0) return;
        p.setFont(plain);
        p.setPen(muted);
        p.drawText(QPointF(w + 12, y + h / 2 + fm.capHeight() / 2.0), end);

        const auto x = [&](int watts) { return rail.left() + rail.width() * std::clamp(double(watts) / full_, 0.0, 1.0); };
        QPainterPath shape;
        shape.addRoundedRect(rail, h / 2, h / 2);
        p.save();
        p.setClipPath(shape);
        for (qsizetype i = marks_.size() - 1; i >= 0; --i) {  // the lowest limit is the solid one, on top
            QColor c = ink;
            c.setAlpha(i == 0 ? 255 : i == 1 ? 120 : 65);
            QLinearGradient fill(rail.left(), 0, x(marks_[0].watts), 0);
            QColor start = c;
            start.setAlpha(c.alpha() * 45 / 100);
            fill.setColorAt(0, start);
            fill.setColorAt(1, c);
            const double from = i ? x(marks_[i - 1].watts) : rail.left();
            p.fillRect(QRectF(from, y, x(marks_[i].watts) - from, h), i ? QBrush(c) : QBrush(fill));
        }
        p.restore();
        p.setPen(Qt::NoPen);
        p.setBrush(fg);
        for (const Mark &m : std::as_const(marks_)) p.drawRoundedRect(QRectF(x(m.watts) - 1, y - 3, 2, h + 6), 1, 1);

        // First and last above the rail, away from each other; those between them below it.
        const auto wide = [&](const Mark &m) { return fm.horizontalAdvance(m.name + QLatin1Char(' ')) + fs.horizontalAdvance(QStringLiteral("%1 W").arg(m.watts)); };
        const auto text = [&](const Mark &m, double left, double base) {
            p.setFont(plain);
            p.setPen(muted);
            p.drawText(QPointF(left, base), m.name);
            p.setFont(strong);
            p.setPen(fg);
            p.drawText(QPointF(left + fm.horizontalAdvance(m.name + QLatin1Char(' ')), base), QStringLiteral("%1 W").arg(m.watts));
        };
        const double above = y - 6 - fm.descent(), below = y + h + 5 + fm.ascent();
        double limit = width();
        if (marks_.size() > 1) {
            const Mark &last = marks_.last();
            const double left = std::max(0.0, std::min(x(last.watts) - 1, width() - double(wide(last))));
            text(last, left, above);
            limit = left - 12;
        }
        const double firstLeft = std::min(x(marks_[0].watts) + 1, limit) - wide(marks_[0]);
        if (firstLeft >= 0) text(marks_[0], firstLeft, above);
        if (marks_.size() == 3)
            text(marks_[1], std::clamp(x(marks_[1].watts) - wide(marks_[1]) / 2.0, 0.0, std::max(0.0, width() - double(wide(marks_[1])))), below);
    }

private:
    const bool gpu_;
    QList<Mark> marks_;
    int full_ = 0;
};

/// A small square key that shows a glyph (glyphs.h) instead of a word; the word is its tooltip.
class GlyphKey final : public QPushButton {
public:
    GlyphKey(const QString &glyph, const QString &tip) : glyph_(glyph) {
        setObjectName(QStringLiteral("limitKey"));
        setToolTip(tip);
        setAccessibleName(tip);
        setFixedWidth(30);
    }
protected:
    void paintEvent(QPaintEvent *event) override {
        QPushButton::paintEvent(event);
        QPainter p(this);
        glyphs::paint(p, QRectF((width() - 14) / 2.0, (height() - 15) / 2.0 + (isDown() ? 1 : 0), 14, 14), glyph_, isEnabled());
    }
private:
    const QString glyph_;
};

/// One limit: picture, name, rail, value and keys on one line; in a narrow panel the rail takes a line of its own.
class LimitRow final : public QFrame {
public:
    struct Parts {
        QWidget *icon = nullptr, *name = nullptr, *rail = nullptr, *value = nullptr, *keys = nullptr;
        QLabel *delta = nullptr;
    };
    explicit LimitRow(const Parts &parts) : parts_(parts), grid_(new QGridLayout(this)) {
        setObjectName(QStringLiteral("limitRow"));
        grid_->setContentsMargins(theme::GAP_M, theme::GAP_XS, theme::GAP_M, theme::GAP_XS);
        grid_->setHorizontalSpacing(theme::GAP_M);
        grid_->setVerticalSpacing(theme::GAP_XS);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);  // the wide line's minimum must not hold the page open
        if (parts_.delta) parts_.delta->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
        arrange();
    }
    /// One width for the same column of every row, so rails and values line up down the page.
    void setColumns(int name, int delta, int value, int keys) {
        parts_.name->setFixedWidth(name);
        if (parts_.delta) parts_.delta->setFixedWidth(delta);
        if (parts_.value) parts_.value->setFixedWidth(value);
        if (parts_.keys) parts_.keys->setFixedWidth(keys);
        lineWidth_ = 36 + name + 150 + delta + value + keys + 5 * theme::GAP_M + 2 * theme::GAP_M;
        shortWidth_ = 36 + name + value + keys + 3 * theme::GAP_M + 2 * theme::GAP_M;
        fit();
    }
    void setDirty(bool on) {
        if (property("dirty").toBool() == on) return;
        setProperty("dirty", on);
        QList<QWidget *> all{this};
        if (parts_.keys)
            for (QPushButton *key : parts_.keys->findChildren<QPushButton *>()) all.append(key);
        for (QWidget *w : std::as_const(all)) { w->style()->unpolish(w); w->style()->polish(w); w->update(); }
    }
    const Parts &parts() const { return parts_; }
    QSize minimumSizeHint() const override { return {shortWidth_, grid_->minimumSize().height()}; }
    QSize sizeHint() const override { return minimumSizeHint(); }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QFrame::resizeEvent(event);
        fit();
        const int side = narrow_ ? 36 : std::clamp((height() - 48) / 4 * 4, 36, 48);  // the picture grows with a taller row
        parts_.icon->setFixedSize(side, side);
    }

private:
    void fit() {
        if (!isVisible()) return;
        const bool narrow = width() < lineWidth_;
        if (narrow == narrow_) return;
        narrow_ = narrow;
        arrange();
        updateGeometry();
    }
    void arrange() {
        while (grid_->count()) delete grid_->takeAt(0);
        for (int c = 0; c < 6; ++c) grid_->setColumnStretch(c, 0);
        const auto put = [this](QWidget *w, int r, int c, int span = 1) { if (w) grid_->addWidget(w, r, c, 1, span, span > 1 || w == parts_.rail ? Qt::Alignment() : Qt::AlignVCenter); };
        put(parts_.icon, 0, 0);
        put(parts_.name, 0, 1);
        put(parts_.value, 0, 4);
        put(parts_.keys, 0, 5);
        grid_->setColumnStretch(2, 1);
        if (parts_.delta) parts_.delta->setVisible(!narrow_);
        if (narrow_) put(parts_.rail, 1, 0, 6);
        else { put(parts_.rail, 0, 2); put(parts_.delta, 0, 3); }
    }
    const Parts parts_;
    QGridLayout *grid_;
    int lineWidth_ = 0, shortWidth_ = 0;
    bool narrow_ = false;
};
}  // namespace limitui
