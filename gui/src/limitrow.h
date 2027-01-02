#pragma once
// Parts of the Experimental Firmware page: one row per limit, its picture, its rail, and the power budget between the
// two sides. Presentation only: nothing here reads or writes hardware. Everything is drawn from the palette at paint
// time, so it follows theme and scale. Two colours tell the panels apart: processor = accent, graphics = purple.
#include "dials.h"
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
#include <QTimer>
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
        const QColor fg{QLatin1String(theme::FG)};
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
            p.setBrush(theme::shade(face));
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
            p.fillPath(area, theme::shade(under));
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
        setMinimumHeight(26);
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
        if (!at || std::abs(xOf(*at) - xOf(value())) < 13) return;  // under the knob
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        QColor mark{QLatin1String(theme::FG_DIM)};
        mark.setAlpha(isEnabled() ? 210 : 110);
        p.setBrush(mark);
        p.drawRoundedRect(QRectF(xOf(*at) - 1, height() / 2.0 - 10, 2, 20), 1, 1);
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

/// One limit: picture, name, value and keys on one line, the rail under them over the full width. A narrow panel leaves out
/// the difference to the factory value.
class LimitRow final : public QFrame {
public:
    struct Parts {
        QWidget *icon = nullptr, *name = nullptr, *rail = nullptr, *value = nullptr, *keys = nullptr;
        QLabel *delta = nullptr;
    };
    /// `mirrored`: the picture stands at the right end, for the side right of the page's centre.
    explicit LimitRow(const Parts &parts, bool mirrored = false) : parts_(parts), grid_(new QGridLayout(this)), mirrored_(mirrored) {
        setObjectName(QStringLiteral("limitRow"));
        grid_->setContentsMargins(theme::GAP_M, theme::GAP_XS, theme::GAP_M, theme::GAP_XS);
        grid_->setHorizontalSpacing(theme::GAP_M);
        grid_->setVerticalSpacing(theme::GAP_XS);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
        if (parts_.delta) parts_.delta->setAlignment((mirrored_ ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
        setMaximumHeight(150);  // a few rows share the wing without pulling their parts away from each other
        grid_->setColumnStretch(mirrored_ ? 3 : 2, 1);
        for (int r : {0, 3}) grid_->setRowStretch(r, 1);  // empty: they take the height that is left
        arrange();
    }
    /// One width for the same column of every row, so rails and values line up down the page.
    void setColumns(int name, int delta, int value, int keys) {
        parts_.name->setFixedWidth(name);
        if (parts_.delta) parts_.delta->setFixedWidth(delta);
        if (parts_.value) parts_.value->setFixedWidth(value);
        if (parts_.keys) parts_.keys->setFixedWidth(keys);
        shortWidth_ = 36 + name + value + keys + 3 * theme::GAP_M + 2 * theme::GAP_M;
        lineWidth_ = shortWidth_ + (MAX_ICON - 36) + delta + 2 * theme::GAP_M;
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
        const int side = narrow_ ? 36 : std::clamp((height() - 64) / 4 * 4, 36, MAX_ICON);  // the picture grows with a taller row, the rail keeps its room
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
        const auto put = [this](QWidget *w, int c) { if (w) grid_->addWidget(w, 1, mirrored_ ? 5 - c : c, Qt::AlignVCenter); };
        put(parts_.icon, 0);
        put(parts_.name, 1);
        if (parts_.delta) parts_.delta->setVisible(!narrow_);
        if (!narrow_) put(parts_.delta, 3);
        put(parts_.value, 4);
        put(parts_.keys, 5);
        grid_->addWidget(parts_.rail, 2, 0, 1, 6);
    }
    static constexpr int MAX_ICON = 48;
    const Parts parts_;
    QGridLayout *grid_;
    const bool mirrored_;
    int lineWidth_ = 0, shortWidth_ = 0;
    bool narrow_ = false;
};

/// What the firmware allows the processor and the graphics chip, as the two halves of one ring. Each half fills from
/// the top by its share of the highest limit; a dot marks a value that is set in the rows but not applied.
class BudgetDial final : public QWidget {
public:
    struct Half { std::optional<int> watts, draft; int full = 0; };
    BudgetDial() {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void set(const Half &cpu, const Half &gpu) {
        cpu_ = cpu;
        gpu_ = gpu;
        const auto say = [](const Half &h) { return h.watts ? QStringLiteral("%1 W").arg(*h.watts) : QStringLiteral("—"); };
        setAccessibleName(QStringLiteral("CPU %1, GPU %2").arg(say(cpu), say(gpu)));
        update();
    }
    QSize sizeHint() const override { return {270, 270}; }
    QSize minimumSizeHint() const override { return {200, 200}; }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double size = std::min({double(width()), double(height()), 300.0});
        const QPointF c = QRectF(rect()).center();
        const double pen = size * 0.072, r = size / 2 - pen * 1.6, gap = std::asin(pen * 0.62 / r) * 180 / M_PI, sweep = 180 - 2 * gap;
        const bool light = dials::light();
        for (const bool gpu : {false, true}) {
            const Half &h = gpu ? gpu_ : cpu_;
            const double from = gpu ? -90 + gap : -90 - gap, way = gpu ? 1 : -1;
            p.strokePath(dials::arc(c, r, from, way * sweep), QPen(light ? dials::alpha(dials::token(theme::BORDER), 0.55) : dials::alpha(dials::token(theme::FG), 0.13), pen, Qt::SolidLine, Qt::RoundCap));
            if (!h.full) continue;
            const auto share = [&h](int watts) { return std::clamp(double(watts) / h.full, 0.0, 1.0); };
            if (h.watts) dials::halo(p, dials::arc(c, r, from, way * sweep * share(*h.watts)), domainColor(gpu), pen, pen * 1.05);
            if (h.draft && h.draft != h.watts) {
                const double a = (from + way * sweep * share(*h.draft)) * M_PI / 180;
                p.setPen(QPen(dials::token(theme::BG0), pen * 0.16));
                p.setBrush(dials::token(theme::FG));
                p.drawEllipse(c + QPointF(std::cos(a), std::sin(a)) * r, pen * 0.30, pen * 0.30);
            }
        }
        const double inner = r - pen * 1.25;
        const QColor ground = light ? QColor(Qt::white) : dials::token(theme::BG0);
        QRadialGradient face(c - QPointF(0, inner * 0.7), inner * 1.9);
        face.setColorAt(0, dials::alpha(dials::blend(ground, light ? dials::token(theme::BG2) : QColor(Qt::white), light ? 0.10 : 0.20), 0.75));
        face.setColorAt(1, dials::alpha(dials::blend(ground, light ? dials::token(theme::BORDER) : QColor(Qt::black), light ? 0.25 : 0.30), 0.55));
        p.setPen(QPen(dials::alpha(dials::token(theme::FG), light ? 0.16 : 0.20), 1));
        p.setBrush(theme::shade(face));
        p.drawEllipse(c, inner, inner);
        p.drawLine(c - QPointF(0, inner * 0.62), c + QPointF(0, inner * 0.62));
        QFont big = font(), small = font();
        if (!theme::displayFamily().isEmpty()) big.setFamily(theme::displayFamily());
        big.setPixelSize(int(size * 0.125));
        big.setWeight(QFont::DemiBold);
        small.setPixelSize(std::max(10, int(size * 0.048)));
        for (const bool gpu : {false, true}) {
            const Half &h = gpu ? gpu_ : cpu_;
            const double x = c.x() + (gpu ? 1 : -1) * inner * 0.47, w = inner * 0.86;
            const auto text = [&](const QString &t, const QFont &f, const QColor &ink, double y) {
                p.setFont(f);
                p.setPen(ink);
                p.drawText(QRectF(x - w / 2, c.y() + y - size * 0.1, w, size * 0.2), Qt::AlignCenter, t);
            };
            text(gpu ? QStringLiteral("GPU") : QStringLiteral("CPU"), small, dials::token(theme::FG_DIM), -size * 0.115);
            text(h.watts ? QString::number(*h.watts) : QStringLiteral("—"), big, light ? dials::blend(domainColor(gpu), dials::token(theme::FG), 0.15) : domainColor(gpu), 0);
            if (h.full) text(QCoreApplication::translate("FwattrTab", "of %1 W").arg(h.full), small, dials::token(theme::FG_DIM), size * 0.115);
        }
    }

private:
    Half cpu_, gpu_;
};

/// The panel between the two sides: the budget dial, the three levels under it, one key at its foot.
class BudgetCard final : public QFrame {
public:
    explicit BudgetCard(QPushButton *key) : box_(new QBoxLayout(QBoxLayout::TopToBottom, this)), dial_(new BudgetDial) {
        setObjectName(QStringLiteral("ccdCard"));
        setProperty("tint", "cpu");
        const auto t = [](const char *s) { return QCoreApplication::translate("FwattrTab", s); };
        box_->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
        box_->setSpacing(theme::GAP_M);
        auto *title = new QLabel(t("Power budget"));
        title->setProperty("role", "cardTitle");
        auto *hint = new QLabel(t("What the firmware allows now"));
        hint->setProperty("role", "muted");
        for (QLabel *l : {title, hint}) l->setAlignment(Qt::AlignCenter);
        head_ = new QVBoxLayout;
        head_->setSpacing(2);
        head_->addWidget(title);
        head_->addWidget(hint);
        rows_ = new QGridLayout;
        rows_->setHorizontalSpacing(theme::GAP_L);
        rows_->setVerticalSpacing(theme::GAP_S);
        rows_->setColumnStretch(0, 1);
        rows_->setColumnStretch(2, 1);
        int r = 0;
        for (const char *name : {"sustained", "slow / boost", "thermal"}) {
            auto *caption = new QLabel(t(name));
            caption->setProperty("role", "muted");
            caption->setAlignment(Qt::AlignCenter);
            rows_->addWidget(caption, r, 1);
            for (const bool gpu : {false, true}) {
                auto *value = new QLabel(QStringLiteral("—"));
                value->setProperty("role", "limitHead");
                value->setProperty("domain", gpu ? "gpu" : "cpu");
                value->setAlignment((gpu ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
                rows_->addWidget(value, r, gpu ? 2 : 0);
                values_[r][gpu] = value;
            }
            ++r;
        }
        words_ = new QVBoxLayout;
        words_->setSpacing(theme::GAP_L);
        words_->addStretch(1);
        words_->addLayout(rows_);
        words_->addStretch(1);
        words_->addWidget(key, 0, Qt::AlignHCenter);
        box_->addLayout(head_);
        box_->addWidget(dial_, 3);
        box_->addLayout(words_, 2);
    }
    void set(const BudgetDial::Half &cpu, const BudgetDial::Half &gpu, const QString (&levels)[3][2]) {
        dial_->set(cpu, gpu);
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 2; ++c) values_[r][c]->setText(levels[r][c].isEmpty() ? QStringLiteral("—") : levels[r][c]);
    }
    /// Over the two sides instead of between them: the dial at the left, the words at the right.
    void setAcross(bool on) {
        if (on == across_) return;
        across_ = on;
        box_->removeItem(head_);
        words_->removeItem(head_);
        if (on) words_->insertLayout(0, head_);
        else box_->insertLayout(0, head_);
        box_->setDirection(on ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
        box_->setStretchFactor(dial_, on ? 1 : 3);
        box_->setStretchFactor(words_, on ? 1 : 2);
        setMaximumHeight(on ? 226 : QWIDGETSIZE_MAX);
    }

private:
    QBoxLayout *box_;
    BudgetDial *dial_;
    QVBoxLayout *head_, *words_;
    QGridLayout *rows_;
    QLabel *values_[3][2];
    bool across_ = false;
};

/// The processor's rows, the budget, the graphics rows: two equal wings around one centre. Without the room the
/// centre stands over the wings, then all three stack.
class LimitBoard final : public QWidget {
public:
    explicit LimitBoard(BudgetCard *centre) : grid_(new QGridLayout(this)), centre_(centre) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(theme::GAP_M);
        grid_->setSizeConstraint(QLayout::SetNoConstraint);
        for (QWidget *&side : sides_) {
            side = new QWidget(this);
            auto *column = new QVBoxLayout(side);
            column->setContentsMargins(0, 0, 0, 0);
            column->setSpacing(theme::GAP_S);
        }
        if (centre_) centre_->setParent(this);
    }
    LimitRow *add(LimitRow *row, bool right) {
        static_cast<QVBoxLayout *>(sides_[right]->layout())->addWidget(row, 1);
        ++count_[right];
        lines_[right].append(row);
        return row;
    }
    int rows(bool right) const { return count_[right]; }
    /// The same column widths in every row, from the widest text each column has to hold.
    void align() {
        const QList<LimitRow *> lines = lines_[0] + lines_[1];
        int name = 0, value = 0, keys = 0, delta = 0;
        for (LimitRow *line : lines) {
            for (QWidget *w : line->findChildren<QWidget *>()) w->ensurePolished();
            const auto &p = line->parts();
            p.name->layout()->invalidate();
            name = std::max(name, p.name->sizeHint().width());
            if (p.value) value = std::max(value, p.value->sizeHint().width());
            keys = std::max(keys, p.keys->sizeHint().width());
            if (p.delta) delta = std::max(delta, p.delta->fontMetrics().horizontalAdvance(QStringLiteral("+000 °C")));
        }
        for (LimitRow *line : lines) line->setColumns(std::min(name, 260), delta, value, keys);
    }
    QSize minimumSizeHint() const override { return {std::max(need(false), need(true)), grid_->minimumSize().height()}; }
    QSize sizeHint() const override { return minimumSizeHint(); }

protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) arrange();
        // Started in the tray, the page is built before the sheet with its fonts is there; the rows get theirs after this event.
        if (e->type() == QEvent::StyleChange) QTimer::singleShot(0, this, &LimitBoard::align);
        return QWidget::event(e);
    }

private:
    static constexpr int CENTRE = 300;
    int need(bool right) const { return count_[right] ? sides_[right]->minimumSizeHint().width() : 0; }
    void arrange() {
        const int side = std::max(need(false), need(true)), gap = theme::GAP_M;
        // A machine that offers one wing only: that wing and the centre share the row evenly.
        const bool lone = centre_ && (!count_[0] || !count_[1]);
        const int mode = lone ? (width() >= 2 * std::max(side, 460) + gap ? 4 : 3)
                              : width() >= 2 * std::max(side, 460) + CENTRE + 2 * gap ? 1 : width() >= 2 * side + gap ? 2 : 3;
        if (mode == mode_) return;
        mode_ = mode;
        for (int i : {0, 1}) sides_[i]->setVisible(!lone || count_[i]);
        for (QWidget *w : {static_cast<QWidget *>(centre_), sides_[0], sides_[1]}) if (w) grid_->removeWidget(w);
        for (int i = 0; i < 3; ++i) { grid_->setColumnStretch(i, 0); grid_->setColumnMinimumWidth(i, 0); grid_->setRowStretch(i, 0); }
        if (centre_) centre_->setAcross(mode == 2 || mode == 3);
        if (mode == 1) {
            grid_->addWidget(sides_[0], 0, 0);
            if (centre_) grid_->addWidget(centre_, 0, 1);
            grid_->addWidget(sides_[1], 0, 2);
            grid_->setColumnMinimumWidth(1, centre_ ? CENTRE : 0);
            for (int c : {0, 2}) { grid_->setColumnStretch(c, 1); grid_->setColumnMinimumWidth(c, 1); }
            grid_->setRowStretch(0, 1);
        } else if (mode == 4) {
            grid_->addWidget(sides_[count_[0] ? 0 : 1], 0, count_[0] ? 0 : 1);
            grid_->addWidget(centre_, 0, count_[0] ? 1 : 0);
            for (int c : {0, 1}) { grid_->setColumnStretch(c, 1); grid_->setColumnMinimumWidth(c, 1); }
            grid_->setRowStretch(0, 1);
        } else {
            if (centre_) grid_->addWidget(centre_, 0, 0, 1, mode == 2 ? 2 : 1);
            grid_->addWidget(sides_[0], 1, 0);
            if (mode == 2) grid_->addWidget(sides_[1], 1, 1);
            else grid_->addWidget(sides_[1], 2, 0);
            for (int c = 0; c < (mode == 2 ? 2 : 1); ++c) { grid_->setColumnStretch(c, 1); grid_->setColumnMinimumWidth(c, 1); }
            grid_->setRowStretch(1, 1);
            if (mode == 3) grid_->setRowStretch(2, 1);
        }
        updateGeometry();
    }
    QGridLayout *grid_;
    BudgetCard *centre_;
    QWidget *sides_[2];
    QList<LimitRow *> lines_[2];
    int count_[2] = {0, 0}, mode_ = 0;
};
}  // namespace limitui
