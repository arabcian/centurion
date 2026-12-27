#pragma once
// Painted parts of the Experimental interface that style sheets cannot draw: lit rings, tile pictures, fan rotors.
// Decoration of a value that also stands beside them as text. Colours come from the palette at paint time.
#include "glyphs.h"
#include "theme.h"

#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <optional>

namespace dials {

inline QColor token(const char *hex) { return QColor(QString::fromLatin1(hex)); }
inline QColor alpha(QColor c, double a) { c.setAlphaF(float(std::clamp(a, 0.0, 1.0))); return c; }
inline QColor blend(const QColor &a, const QColor &b, double t) {
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t));
}
inline bool light() { return token(theme::BG0).lightnessF() > 0.62; }
/// The recessed ground under a dial or a rail.
inline QColor pit() { return light() ? alpha(token(theme::BORDER), 0.55) : QColor(0, 0, 0, 90); }

/// A stroke with a soft halo, instead of a blur: three wider, fainter passes under the line itself.
inline void glow(QPainter &p, const QPainterPath &path, const QColor &ink, double width, double strength = 1) {
    if (!light() && theme::richGraphics())
        for (const auto &[wider, faint] : {std::pair(5.0, 0.07), std::pair(3.2, 0.11), std::pair(1.9, 0.18)})
            p.strokePath(path, QPen(alpha(ink, faint * strength), width * wider, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.strokePath(path, QPen(ink, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
}

/// The same for a broad band, where three passes would show as steps.
inline void halo(QPainter &p, const QPainterPath &path, const QColor &ink, double width, double reach, double strength = 1) {
    if (!light() && theme::richGraphics())
        for (int i = 14; i > 0; --i) {
            const double t = i / 14.0;
            p.strokePath(path, QPen(alpha(ink, 0.034 * strength * (1.25 - t)), width + 2 * reach * t, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        }
    p.strokePath(path, QPen(ink, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
}

/// An arc from `from` over `span` degrees, clockwise from the right as on screen.
inline QPainterPath arc(const QPointF &c, double r, double from, double span) {
    QPainterPath path;
    const QRectF box(c.x() - r, c.y() - r, 2 * r, 2 * r);
    path.arcMoveTo(box, -from);
    path.arcTo(box, -from, -span);
    return path;
}

/// A share of a whole as a closed ring, filled from the top.
inline void ring(QPainter &p, const QRectF &box, double share, const QColor &ink, double width) {
    const double r = std::min(box.width(), box.height()) / 2 - width * 1.35;
    p.setBrush(Qt::NoBrush);
    p.strokePath(arc(box.center(), r, -90, 359.99), QPen(pit(), width));
    if (share > 0) glow(p, arc(box.center(), r, -90, 359.99 * std::clamp(share, 0.0, 1.0)), ink, width, 0.6);
}

/// A picture on a lit tile of its own colour.
inline void tile(QPainter &p, const QRectF &box, const QString &glyph, const QColor &ink) {
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient face(box.topLeft(), box.bottomLeft());
    face.setColorAt(0, alpha(ink, 0.40));
    face.setColorAt(1, alpha(ink, 0.12));
    p.setPen(QPen(alpha(ink, 0.45), 1));
    p.setBrush(theme::shade(face));
    p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), box.width() * 0.32, box.width() * 0.32);
    p.setBrush(Qt::NoBrush);
    const double inset = box.width() * 0.23;
    glyphs::paint(p, box.adjusted(inset, inset, -inset, -inset), glyph, ink);
}

/// The tile of a card or a reading as a widget.
class GlyphTile final : public QWidget {
public:
    GlyphTile(const QString &glyph, int size, const char *const *ink = nullptr, QWidget *parent = nullptr) : QWidget(parent), glyph_(glyph), ink_(ink) {
        setFixedSize(size, size);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void setGlyph(const QString &glyph) { glyph_ = glyph; update(); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        if (!isEnabled()) p.setOpacity(0.5);
        tile(p, rect(), glyph_, ink_ ? token(*ink_) : glyphs::ink(glyph_));
    }
private:
    QString glyph_;
    const char *const *ink_;
};

/// A share (0…1) as a ring with its number inside. No value: an empty ring and a dash.
class Ring final : public QWidget {
public:
    explicit Ring(const char *const &ink, int size = 54, QWidget *parent = nullptr) : QWidget(parent), ink_(&ink) {
        setFixedSize(size, size);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void setInk(const char *const &ink) { if (ink_ != &ink) { ink_ = &ink; update(); } }
    void setValue(std::optional<double> share, const QString &text) {
        if (share == share_ && text == text_) return;
        share_ = share;
        text_ = text;
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        ring(p, rect(), share_.value_or(0), token(*ink_), width() * 0.085);
        QFont f = font();
        if (!theme::displayFamily().isEmpty()) f.setFamily(theme::displayFamily());
        f.setPixelSize(int(width() * (text_.size() > 4 ? 0.17 : 0.25)));
        f.setWeight(QFont::DemiBold);
        p.setFont(f);
        p.setPen(token(theme::FG));
        p.drawText(rect(), Qt::AlignCenter, text_.isEmpty() ? QStringLiteral("—") : text_);
    }
private:
    const char *const *ink_;
    std::optional<double> share_;
    QString text_;
};

/// A fan seen from above, with its speed as a ring round it. It does not turn: a moving picture would keep the
/// page repainting.
class Rotor final : public QWidget {
public:
    explicit Rotor(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumSize(66, 66);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    QSize sizeHint() const override { return {72, 72}; }
    void setShare(double share) {
        if (std::abs(share - share_) < 0.004) return;
        share_ = share;
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double size = std::min({width(), height(), 96});
        const QPointF c(width() / 2.0, height() / 2.0);
        const QColor ink = token(theme::INFO);
        p.setPen(Qt::NoPen);
        p.setBrush(light() ? alpha(Qt::white, 0.7) : QColor(0, 0, 0, 84));
        p.drawEllipse(c, size * 0.45, size * 0.45);
        ring(p, QRectF(c.x() - size / 2, c.y() - size / 2, size, size), share_, ink, size * 0.045);
        const double u = size / 88;
        p.save();
        p.translate(c);
        p.scale(u, u);
        QPainterPath blade;
        blade.moveTo(0, 0);
        blade.cubicTo(4, -12, 0, -22, 10, -27);
        blade.cubicTo(16, -25, 20, -21, 22, -16);
        blade.cubicTo(18, -10, 12, -4, 0, 0);
        p.setPen(QPen(alpha(ink, 0.65), 0.9));
        p.setBrush(alpha(ink, 0.30));
        for (int i = 0; i < 7; ++i) {
            p.drawPath(blade);
            p.rotate(360.0 / 7);
        }
        p.setBrush(blend(ink, token(theme::BG0), 0.5));
        p.setPen(QPen(ink, 1.2));
        p.drawEllipse(QPointF(0, 0), 8, 8);
        p.restore();
    }
private:
    double share_ = 0;
};

}  // namespace dials
