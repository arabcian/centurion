#pragma once
// The keyboard as Experimental draws it: a dark case under glass, keys lit from below in their own colour. It is dark
// in light themes too, as the real one is, so every legend is read against the dark cap and never against the light.
#include "dials.h"

#include <QImage>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QRegion>
#include <QStaticText>
#include <algorithm>
#include <cmath>

namespace keylight {

inline QColor night() { return dials::light() ? QColor(0x25, 0x29, 0x31) : dials::blend(dials::token(theme::BG0), Qt::black, 0.45); }
inline QColor cream() { return {0xf6, 0xf1, 0xea}; }
inline bool shines(const QColor &c) { return c.valueF() >= 0.05; }

inline void deck(QPainter &p, const QRectF &r, double round) {
    QLinearGradient shell(r.topLeft(), r.bottomLeft());
    shell.setColorAt(0, dials::blend(night(), cream(), 0.13));
    shell.setColorAt(0.08, dials::blend(night(), cream(), 0.06));
    shell.setColorAt(1, night());
    p.setPen(QPen(dials::alpha(cream(), 0.24), 1));
    p.setBrush(theme::shade(shell));
    p.drawRoundedRect(r, round, round);
}

/// The legend on a key lit in colour `c`; an invalid or black one is unlit.
inline QColor legend(const QColor &c) {
    return c.isValid() && shines(c) ? dials::blend(c, cream(), std::clamp(0.80 - c.lightnessF(), 0.25, 0.75)) : dials::blend(night(), cream(), 0.62);
}

/// The room between the case and the edge of its page. Every page fits its keyboard with this, so it keeps its place and
/// size from one page to the next.
inline double margin(double width) { return std::clamp(width * 0.02, 10.0, 24.0); }
/// The size of one unit of a keyboard `units` large on a page of `size`.
inline double unit(QSizeF size, QSizeF units) {
    const double pad = margin(size.width());
    return std::min(std::max(1.0, size.width() - 2 * pad) / units.width(), std::max(0.0, size.height() - 2 - 2 * pad) / units.height());
}
/// The space on each side of a key.
inline double gap(double unit) { return std::min(unit * 0.20, std::max(1.5, unit * 0.06)); }

/// A key's outline; `foot` is the lower part of an ISO Enter.
inline QPainterPath outline(const QRectF &cap, QRectF foot, double radius) {
    QPainterPath path;
    path.addRoundedRect(cap, radius, radius);
    if (foot.isEmpty()) return path;
    foot.setTop(cap.center().y());  // reaches into the upper part, so no seam is left
    QPainterPath lower;
    lower.addRoundedRect(foot, radius, radius);
    return path.united(lower).simplified();
}

/// The one drawing of the keyboard behind every page that shows it. What stays the same from frame to frame (outlines,
/// rims, fitted legends) is worked out once per size; a frame only fills it with colour, and only where a colour
/// changed. The light between the keys is soft, so it is mixed at an eighth of the size: some kilobytes and a few
/// thousand pixels instead of a hundred large gradients.
class Board {
public:
    struct Cap {
        QRectF rect;
        QRectF foot{};
        bool bar = false;
        QString label{};
        // worked out by lay()
        QPainterPath shape{}, halo{}, rim{};
        QStaticText text{};
        QPointF at{};
        int size = 0;
    };

    bool isEmpty() const { return caps_.isEmpty(); }
    const QList<Cap> &caps() const { return caps_; }
    const QRectF &deck() const { return deck_; }
    /// A page out of sight gives its drawing back: however many pages show a keyboard, one drawing is in memory.
    void clear() { *this = {}; }

    /// `keyHeight`: a regular key's, which sizes the legends and the light. `pad`: the case around the keys.
    /// `frame`: what the case holds besides the caps, for a keyboard whose side lights are not drawn here.
    void lay(QList<Cap> caps, double keyHeight, double pad, QFont font, const QRectF &frame = {}) {
        caps_ = std::move(caps);
        keyHeight_ = keyHeight;
        font.setWeight(QFont::DemiBold);
        font_ = font;
        QPainterPathStroker rim;
        rim.setWidth(1.4);
        QRectF all = frame;
        for (Cap &c : caps_) {
            all |= c.rect | c.foot;
            const double radius = c.bar ? std::min(c.rect.height(), c.rect.width()) / 2 : std::min(9.0, c.rect.height() * 0.20);
            c.shape = outline(c.rect, c.foot, radius);
            const double grow = c.bar ? 3 : 2.5;
            c.halo = outline(c.rect.adjusted(-grow, -grow, grow, grow), c.foot.isEmpty() ? QRectF() : c.foot.adjusted(-grow, -grow, grow, grow), radius + grow);
            if (!c.bar) c.rim = rim.createStroke(c.shape);
            if (c.label.isEmpty()) continue;
            c.size = std::clamp(int(keyHeight * 0.27), 7, 16);
            font.setPixelSize(c.size);
            while (c.size > 6 && QFontMetricsF(font).horizontalAdvance(c.label) > c.rect.width() * 0.84) font.setPixelSize(--c.size);
            c.text.setTextFormat(Qt::PlainText);
            c.text.setText(QFontMetricsF(font).elidedText(c.label, Qt::ElideRight, c.rect.width() * 0.92));
            c.text.prepare({}, font);
            c.at = c.rect.center() - QPointF(c.text.size().width() / 2, c.text.size().height() / 2);
        }
        deck_ = all.adjusted(-pad, -pad, pad, pad);
    }

    /// Everything on the page that cap `i` colours: the cap, the light around it, and the neighbours whose ring takes
    /// on some of that light.
    QRegion reach(qsizetype i) const {
        const Cap &c = caps_[i];
        const double around = spread(c.bar) + Coarse;
        const QRectF lit = (c.rect | c.foot).adjusted(-around, -around, around, around);
        QRegion all(lit.toAlignedRect());
        for (const Cap &other : caps_)
            if (other.rect.intersects(lit)) all += other.halo.boundingRect().toAlignedRect().adjusted(-1, -1, 1, 1);
        return all;
    }

    /// The case, the light on it and the caps, as far as `dirty` (in the widget's pixels) goes; `light(i)` is the colour
    /// of cap i, an invalid one for none.
    template <class Light> void paint(QPainter &p, const QRegion &dirty, const Light &light) const {
        QList<QColor> colors(caps_.size());
        for (qsizetype i = 0; i < caps_.size(); ++i) colors[i] = light(i);
        keylight::deck(p, deck_, Round);
        p.save();
        QPainterPath inside;
        inside.addRoundedRect(deck_.adjusted(1, 1, -1, -1), Round, Round);
        p.setClipPath(inside, Qt::IntersectClip);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        // Plain graphics: no light between the keys, so the picture stays empty.
        const QImage glow = theme::richGraphics() ? mix(colors) : mix(QList<QColor>(colors.size()));
        p.drawImage(QRectF(deck_.topLeft(), QSizeF(glow.size()) * Coarse), glow);
        p.restore();
        // The ring of light around a cap, as it looks on the case where the cap stands. Solid colours: a hundred
        // see-through fills would take longer than all the rest of the picture.
        const auto on = [&](const QRectF &r, const QColor &c, double strength) {
            double red = 0, green = 0, blue = 0;
            for (const QPointF &at : {QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()), QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y())}) {
                const int row = std::clamp(int((at.y() - deck_.top()) / Coarse), 0, glow.height() - 1);
                const QRgb dot = reinterpret_cast<const QRgb *>(glow.constScanLine(row))[std::clamp(int((at.x() - deck_.left()) / Coarse), 0, glow.width() - 1)];
                const double left = 1 - qAlpha(dot) / 255.0, high = std::clamp((at.y() - deck_.top()) / deck_.height(), 0.0, 1.0);
                const QColor under = dials::blend(night(), cream(), 0.06 * (1 - high));
                red += qRed(dot) + left * under.red();
                green += qGreen(dot) + left * under.green();
                blue += qBlue(dot) + left * under.blue();
            }
            return dials::blend(QColor(int(red / 4), int(green / 4), int(blue / 4)), c, strength);
        };
        const QTransform view = p.worldTransform();
        const auto seen = [&](const QRectF &r) { return dirty.intersects(view.mapRect(r).toAlignedRect().adjusted(-1, -1, 1, 1)); };
        for (qsizetype i = 0; i < caps_.size(); ++i) {
            const Cap &c = caps_[i];
            if (!seen(c.halo.boundingRect())) continue;
            const bool lit = colors[i].isValid() && shines(colors[i]);
            if (lit && theme::richGraphics()) p.fillPath(c.halo, on(c.rect, colors[i], c.bar ? 0.22 : 0.20));
            if (c.bar) {
                p.fillPath(c.shape, lit ? colors[i] : dials::blend(night(), cream(), 0.12));
                continue;
            }
            const QColor edge = lit ? colors[i] : dials::blend(night(), cream(), 0.30), base = dials::blend(night(), cream(), 0.05);
            QLinearGradient face(c.rect.topLeft(), (c.rect | c.foot).bottomLeft());
            face.setColorAt(0, dials::blend(base, cream(), 0.09));
            face.setColorAt(0.5, base);
            face.setColorAt(1, lit ? dials::blend(base, edge, 0.30) : dials::blend(base, Qt::black, 0.15));
            p.fillPath(c.shape, theme::shade(face));
            p.fillPath(c.rim, dials::blend(base, edge, lit ? 0.92 : 0.45));
        }
        // Legends after all caps, by size: the font changes a few times instead of a hundred.
        QFont font = font_;
        for (int size = 6; size <= 16; ++size) {
            bool set = false;
            for (qsizetype i = 0; i < caps_.size(); ++i) {
                const Cap &c = caps_[i];
                if (c.size != size || !seen(c.rect)) continue;
                if (!set) font.setPixelSize(size), p.setFont(font), set = true;
                p.setPen(legend(colors[i]));
                p.drawStaticText(c.at, c.text);
            }
        }
    }

private:
    static constexpr double Coarse = 8, Round = 20;

    double spread(bool bar) const { return keyHeight_ * (bar ? 0.9 : 0.55); }

    /// The light the caps throw on the case, one picture dot per 8 x 8 pixels: ovals that follow the caps.
    QImage mix(const QList<QColor> &colors) const {
        const int wide = std::max(1, int(std::ceil(deck_.width() / Coarse))), high = std::max(1, int(std::ceil(deck_.height() / Coarse)));
        QList<float> sum(qsizetype(wide) * high * 4, 0.0f);
        for (qsizetype i = 0; i < caps_.size(); ++i) {
            const QColor &c = colors[i];
            if (!c.isValid() || !shines(c)) continue;
            const QRectF r = caps_[i].rect | caps_[i].foot;
            const bool bar = caps_[i].bar;
            const double cx = (r.center().x() - deck_.left()) / Coarse, cy = (r.center().y() - deck_.top()) / Coarse;
            const double rx = (r.width() / 2 + spread(bar)) / Coarse, ry = (r.height() / 2 + spread(bar)) / Coarse;
            const double middle = bar ? 0.55 : 0.46, knee = bar ? 0.24 : 0.22;
            const float red = float(c.redF()), green = float(c.greenF()), blue = float(c.blueF());
            for (int y = std::max(0, int(cy - ry)); y < std::min(high, int(cy + ry) + 1); ++y) {
                const double dy = (y + 0.5 - cy) / ry;
                float *dot = sum.data() + (qsizetype(y) * wide + std::max(0, int(cx - rx))) * 4;
                for (int x = std::max(0, int(cx - rx)); x < std::min(wide, int(cx + rx) + 1); ++x, dot += 4) {
                    const double dx = (x + 0.5 - cx) / rx, far = std::sqrt(dx * dx + dy * dy);
                    if (far >= 1) continue;
                    const float a = float(far < 0.55 ? middle + (knee - middle) * far / 0.55 : knee * (1 - far) / 0.45);
                    dot[0] = red * a + dot[0] * (1 - a);
                    dot[1] = green * a + dot[1] * (1 - a);
                    dot[2] = blue * a + dot[2] * (1 - a);
                    dot[3] = a + dot[3] * (1 - a);
                }
            }
        }
        QImage out(wide, high, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < high; ++y) {
            auto *line = reinterpret_cast<QRgb *>(out.scanLine(y));
            const float *dot = sum.constData() + qsizetype(y) * wide * 4;
            for (int x = 0; x < wide; ++x, dot += 4)
                line[x] = qRgba(int(dot[0] * 255 + 0.5f), int(dot[1] * 255 + 0.5f), int(dot[2] * 255 + 0.5f), int(dot[3] * 255 + 0.5f));
        }
        return out;
    }

    QList<Cap> caps_;
    QRectF deck_;
    QFont font_;
    double keyHeight_ = 20;
};

}  // namespace keylight
