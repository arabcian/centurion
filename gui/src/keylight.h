#pragma once
// The keyboard as Experimental draws it: a dark case under glass, keys lit from below in their own colour. It is dark
// in light themes too, as the real one is, so every legend is read against the dark cap and never against the light.
#include "dials.h"

#include <QPainterPath>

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
    p.setBrush(shell);
    p.drawRoundedRect(r, round, round);
}

/// The light one key throws on the case: an oval that follows it, long under the space bar.
inline void spill(QPainter &p, const QRectF &r, const QColor &c, double keyHeight, bool strip) {
    if (!shines(c)) return;
    const double reach = keyHeight * (strip ? 0.9 : 0.55);
    QRadialGradient spot(QPointF(0, 0), 1);
    spot.setColorAt(0, dials::alpha(c, strip ? 0.55 : 0.46));
    spot.setColorAt(0.55, dials::alpha(c, strip ? 0.24 : 0.22));
    spot.setColorAt(1, dials::alpha(c, 0));
    p.save();
    p.translate(r.center());
    p.scale(r.width() / 2 + reach, r.height() / 2 + reach);
    p.setPen(Qt::NoPen);
    p.setBrush(spot);
    p.drawEllipse(QPointF(0, 0), 1, 1);
    p.restore();
}

inline void strip(QPainter &p, const QPainterPath &shape, const QColor &c) {
    const bool lit = c.isValid() && shines(c);
    if (lit) p.strokePath(shape, QPen(dials::alpha(c, 0.22), 6));
    p.fillPath(shape, lit ? c : dials::blend(night(), cream(), 0.12));
}

/// An invalid or black colour is an unlit key.
inline void cap(QPainter &p, const QPainterPath &shape, const QColor &c) {
    const bool lit = c.isValid() && shines(c);
    const QColor edge = lit ? c : dials::blend(night(), cream(), 0.30), base = dials::blend(night(), cream(), 0.05);
    const QRectF box = shape.boundingRect();
    QLinearGradient face(box.topLeft(), box.bottomLeft());
    face.setColorAt(0, dials::blend(base, cream(), 0.09));
    face.setColorAt(0.5, base);
    face.setColorAt(1, lit ? dials::blend(base, edge, 0.30) : dials::blend(base, Qt::black, 0.15));
    if (lit) p.strokePath(shape, QPen(dials::alpha(edge, 0.20), 5));
    p.fillPath(shape, face);
    p.strokePath(shape, QPen(dials::alpha(edge, lit ? 0.92 : 0.45), lit ? 1.4 : 1));
}

inline QColor legend(const QColor &c) {
    return c.isValid() && shines(c) ? dials::blend(c, cream(), std::clamp(0.80 - c.lightnessF(), 0.25, 0.75)) : dials::blend(night(), cream(), 0.62);
}

}  // namespace keylight
