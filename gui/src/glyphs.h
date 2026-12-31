#pragma once
// Small line pictures for card titles, tabs and tile captions, in the stroke of the page icons
// (experimentalui.h). Drawn from the palette at paint time, so they follow theme and scale.
// Decoration beside a text that says the same: never the only carrier of a state.
#include "theme.h"

#include <QAbstractButton>
#include <QComboBox>
#include <QEvent>
#include <QGroupBox>
#include <QHash>
#include <QIcon>
#include <QIconEngine>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QStyle>
#include <QStyleOptionGroupBox>
#include <QTreeWidgetItem>
#include <QTabWidget>

#include <algorithm>
#include <initializer_list>

namespace glyphs {

inline const char *color(const QString &name) {
    const auto any = [&name](std::initializer_list<const char *> names) {
        for (const char *n : names) if (name == QLatin1String(n)) return true;
        return false;
    };
    if (any({"temp"})) return theme::DANGER;
    if (any({"offset", "power"})) return theme::WARN;
    if (any({"pulse", "curve", "chip", "gpu", "check", "battery"})) return theme::OK;
    if (any({"boost", "memory", "ranges", "keyboard", "list"})) return theme::PURPLE;
    if (any({"sync", "shaper", "clock", "sliders", "fan", "switch", "save"})) return theme::INFO;
    if (any({"terminal", "undo", "redo", "back", "forward"})) return theme::FG_DIM;
    // States: the word beside them says the same.
    if (any({"ok", "play", "plus"})) return theme::OK;
    if (any({"notice"})) return theme::WARN;
    if (any({"missing", "stop", "trash"})) return theme::DANGER;
    if (any({"off"})) return theme::MUTED;
    if (any({"copy"})) return theme::INFO;
    if (any({"compare", "export"})) return theme::PURPLE;
    return theme::ACCENT;
}

/// The colour a picture is drawn in: a hue of its own for the parts of the computer (as in areaicon.h), else color().
inline QColor ink(const QString &name) {
    static const QHash<QString, int> HUES = {
        {QStringLiteral("overview"), 158}, {QStringLiteral("lens"), 205}, {QStringLiteral("bell"), 42}, {QStringLiteral("wrench"), 24},
        {QStringLiteral("moon"), 262}, {QStringLiteral("battery"), 140}, {QStringLiteral("card"), 95}, {QStringLiteral("disk"), 218},
        {QStringLiteral("shield"), 175}, {QStringLiteral("archive"), 28}, {QStringLiteral("checklist"), 190}, {QStringLiteral("flask"), 300},
        {QStringLiteral("bug"), 352}, {QStringLiteral("usb"), 230}, {QStringLiteral("wifi"), 198}, {QStringLiteral("globe"), 210},
        {QStringLiteral("audio"), 320}, {QStringLiteral("display"), 215}, {QStringLiteral("lock"), 45}, {QStringLiteral("keyboard"), 280},
        {QStringLiteral("link"), 60}, {QStringLiteral("history"), 250}, {QStringLiteral("folder"), 40}, {QStringLiteral("star"), 48},
        {QStringLiteral("note"), 32}, {QStringLiteral("plug"), 30}};
    const auto hue = HUES.constFind(name);
    if (hue == HUES.constEnd()) return QColor(QLatin1String(color(name)));
    const bool light = QColor(QLatin1String(theme::BG0)).lightnessF() > 0.5;
    return QColor::fromHsl(*hue, light ? 150 : 165, light ? 82 : 170);
}

inline void paint(QPainter &p, const QRectF &box, const QString &name, const QColor &ink) {
    const auto is = [&name](const char *n) { return name == QLatin1String(n); };
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(box.topLeft());
    p.scale(box.width() / 16.0, box.height() / 16.0);
    p.setPen(QPen(ink, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const auto dot = [&](double x, double y, double r) {
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawEllipse(QPointF(x, y), r, r);
        p.restore();
    };
    if (is("offset")) {  // a level line with an arrow down from it
        p.drawLine(QPointF(2, 3), QPointF(14, 3));
        p.drawLine(QPointF(8, 6), QPointF(8, 13.5));
        p.drawPolyline(QPolygonF{{4.8, 10.4}, {8, 13.6}, {11.2, 10.4}});
    } else if (is("sync")) {
        p.drawArc(QRectF(2.5, 2.5, 11, 11), 30 * 16, 130 * 16);
        p.drawArc(QRectF(2.5, 2.5, 11, 11), 210 * 16, 130 * 16);
        p.drawPolyline(QPolygonF{{13.6, 2}, {13.2, 5.6}, {9.8, 5}});
        p.drawPolyline(QPolygonF{{2.4, 14}, {2.8, 10.4}, {6.2, 11}});
    } else if (is("pulse")) {
        p.drawPolyline(QPolygonF{{1.5, 8.5}, {4.5, 8.5}, {6.3, 3}, {9.4, 13}, {11.3, 8.5}, {14.5, 8.5}});
    } else if (is("cores")) {
        for (const QPointF &at : {QPointF(2, 2), QPointF(9, 2), QPointF(2, 9), QPointF(9, 9)})
            p.drawRoundedRect(QRectF(at, QSizeF(5, 5)), 1.2, 1.2);
    } else if (is("terminal")) {
        p.drawRoundedRect(QRectF(1.5, 2.5, 13, 11), 2, 2);
        p.drawPolyline(QPolygonF{{4.2, 6}, {6.6, 8}, {4.2, 10}});
        p.drawLine(QPointF(8.4, 10.4), QPointF(11.6, 10.4));
    } else if (is("power")) {
        p.drawPolygon(QPolygonF{{9.2, 1.8}, {3.4, 9}, {7.4, 9}, {6.6, 14.2}, {12.6, 6.8}, {8.5, 6.8}});
    } else if (is("boost") || is("load")) {  // a gauge
        p.drawArc(QRectF(1.8, 3, 12.4, 12.4), -10 * 16, 200 * 16);
        p.drawLine(QPointF(8, 9.6), QPointF(11, 6));
        dot(8, 9.6, 1.4);
    } else if (is("shaper")) {  // bands of different height
        const double tops[] = {9, 6, 3.5, 5.5, 8.5};
        for (int i = 0; i < 5; ++i) p.drawLine(QPointF(2.5 + i * 2.75, tops[i]), QPointF(2.5 + i * 2.75, 13.5));
    } else if (is("chip")) {
        p.drawRoundedRect(QRectF(4, 4, 8, 8), 1.4, 1.4);
        for (double at : {6.3, 9.7}) {
            p.drawLine(QPointF(at, 1.6), QPointF(at, 4));
            p.drawLine(QPointF(at, 12), QPointF(at, 14.4));
            p.drawLine(QPointF(1.6, at), QPointF(4, at));
            p.drawLine(QPointF(12, at), QPointF(14.4, at));
        }
    } else if (is("ranges")) {  // a ruler
        p.drawRoundedRect(QRectF(1.5, 5, 13, 6.5), 1.2, 1.2);
        for (int i = 0; i < 4; ++i) p.drawLine(QPointF(4.1 + i * 2.6, 5), QPointF(4.1 + i * 2.6, i % 2 ? 7 : 8.4));
    } else if (is("sliders")) {
        for (const QPointF &knob : {QPointF(10.5, 3.5), QPointF(5, 8), QPointF(9, 12.5)}) {
            p.drawLine(QPointF(2, knob.y()), QPointF(14, knob.y()));
            dot(knob.x(), knob.y(), 2);
        }
    } else if (is("curve")) {  // a V/F curve with its flat top
        p.drawPolyline(QPolygonF{{2, 2}, {2, 14}, {14, 14}});
        QPainterPath path(QPointF(4, 11.5));
        path.cubicTo(7, 11, 7, 5, 10, 5);
        path.lineTo(14, 5);
        p.drawPath(path);
    } else if (is("temp")) {
        p.drawArc(QRectF(5.6, 1.5, 4.8, 4.8), 0, 180 * 16);
        p.drawLine(QPointF(5.6, 3.9), QPointF(5.6, 9));
        p.drawLine(QPointF(10.4, 3.9), QPointF(10.4, 9));
        p.drawArc(QRectF(4.4, 8.1, 7.2, 7.2), 132 * 16, 276 * 16);
        dot(8, 11.7, 1.7);
    } else if (is("memory")) {
        p.drawRoundedRect(QRectF(1.5, 4, 13, 6.5), 1, 1);
        for (double x : {4.0, 8.0, 12.0}) {
            p.drawLine(QPointF(x, 6.4), QPointF(x, 8.2));
            p.drawLine(QPointF(x, 10.5), QPointF(x, 12.8));
        }
    } else if (is("clock")) {  // a square wave
        p.drawPolyline(QPolygonF{{1.5, 12}, {4, 12}, {4, 4}, {8, 4}, {8, 12}, {12, 12}, {12, 4}, {14.5, 4}});
    } else if (is("fan")) {
        for (int i = 0; i < 3; ++i) {
            p.save();
            p.translate(8, 8);
            p.rotate(i * 120);
            QPainterPath blade(QPointF(0, -1.5));
            blade.cubicTo(-3.6, -3, -2.8, -6.6, 0.4, -6.4);
            blade.cubicTo(2.4, -6.2, 2.2, -3.4, 0, -1.5);
            p.drawPath(blade);
            p.restore();
        }
        dot(8, 8, 1.3);
    } else if (is("undo") || is("redo")) {  // back, or its mirror image: forward again
        if (is("redo")) p.setTransform(QTransform(-1, 0, 0, 1, 16, 0), true);
        p.drawPolyline(QPolygonF{{5.8, 2.6}, {2.6, 5.8}, {5.8, 9}});
        QPainterPath path(QPointF(2.8, 5.8));
        path.lineTo(9.4, 5.8);
        path.arcTo(QRectF(5.6, 5.8, 7.8, 7.8), 90, -180);
        path.lineTo(6.4, 13.6);
        p.drawPath(path);
    } else if (is("limit")) {  // a line held under a ceiling
        p.drawLine(QPointF(2, 3), QPointF(14, 3));
        p.drawPolyline(QPolygonF{{2, 13}, {5.5, 9}, {8.5, 11}, {13.5, 6}});
    } else if (is("overview")) {  // a heart with a beat
        QPainterPath heart(QPointF(8, 14));
        heart.cubicTo(-2.5, 7.6, 3.2, -0.6, 8, 4.6);
        heart.cubicTo(12.8, -0.6, 18.5, 7.6, 8, 14);
        p.drawPath(heart);
        p.drawPolyline(QPolygonF{{4.4, 8}, {6.6, 8}, {7.8, 6}, {9.2, 9.8}, {10, 8}, {11.6, 8}});
    } else if (is("lens")) {
        p.drawEllipse(QPointF(6.8, 6.8), 4.8, 4.8);
        p.drawLine(QPointF(10.4, 10.4), QPointF(14.2, 14.2));
        p.drawLine(QPointF(6.8, 4.8), QPointF(6.8, 8.8));
        p.drawLine(QPointF(4.8, 6.8), QPointF(8.8, 6.8));
    } else if (is("bell")) {
        QPainterPath bell(QPointF(2.6, 11.6));
        bell.cubicTo(4.6, 9.6, 3.4, 2.4, 8, 2.4);
        bell.cubicTo(12.6, 2.4, 11.4, 9.6, 13.4, 11.6);
        bell.closeSubpath();
        p.drawPath(bell);
        p.drawLine(QPointF(6.9, 14), QPointF(9.1, 14));
    } else if (is("wrench")) {
        p.drawLine(QPointF(3, 13), QPointF(8.6, 7.4));
        p.drawArc(QRectF(7.6, 1.6, 6.8, 6.8), 150 * 16, 240 * 16);
        p.drawPolyline(QPolygonF{{8.1, 3.3}, {10.6, 5.4}, {12.7, 7.9}});
    } else if (is("moon")) {
        QPainterPath moon, bite;
        moon.addEllipse(QPointF(7.4, 8.6), 5.8, 5.8);
        bite.addEllipse(QPointF(10.4, 5.8), 5, 5);
        p.drawPath(moon.subtracted(bite));
        dot(12.6, 4, 1);
    } else if (is("battery")) {
        p.drawRoundedRect(QRectF(1.6, 4.4, 11.2, 7.2), 1.6, 1.6);
        p.drawLine(QPointF(14.6, 6.9), QPointF(14.6, 9.1));
        p.drawLine(QPointF(4.4, 7), QPointF(4.4, 9));
        p.drawLine(QPointF(7.2, 7), QPointF(7.2, 9));
    } else if (is("card")) {  // a graphics card with its fan
        p.drawPolyline(QPolygonF{{1.4, 2.6}, {2.6, 2.6}, {2.6, 13.6}});
        p.drawRoundedRect(QRectF(2.6, 4, 12, 7.4), 1.2, 1.2);
        p.drawEllipse(QPointF(9, 7.7), 2.3, 2.3);
        p.drawLine(QPointF(6, 13.6), QPointF(11, 13.6));
    } else if (is("disk")) {
        p.drawRoundedRect(QRectF(1.6, 4, 12.8, 8), 1.4, 1.4);
        p.drawRoundedRect(QRectF(4, 6.4, 3.2, 3.2), 0.6, 0.6);
        dot(10, 8, 0.9);
        dot(12.2, 8, 0.9);
    } else if (is("shield") || is("ok") || is("missing") || is("notice") || is("off")) {
        if (is("shield")) {
            QPainterPath shield(QPointF(8, 1.8));
            shield.lineTo(13.4, 3.8);
            shield.cubicTo(13.4, 9, 12, 12.2, 8, 14.4);
            shield.cubicTo(4, 12.2, 2.6, 9, 2.6, 3.8);
            shield.closeSubpath();
            p.drawPath(shield);
        } else if (is("notice")) {
            p.drawPolygon(QPolygonF{{8, 2}, {14.4, 13.4}, {1.6, 13.4}});
            p.drawLine(QPointF(8, 6.4), QPointF(8, 9.2));
            dot(8, 11.4, 0.9);
        } else {
            p.save();
            QColor wash = ink;
            wash.setAlpha(48);
            p.setBrush(wash);
            p.drawEllipse(QPointF(8, 8), 6.2, 6.2);
            p.restore();
        }
        if (is("ok") || is("shield")) p.drawPolyline(QPolygonF{{5.2, 8.2}, {7.2, 10.2}, {10.8, 6.2}});
        if (is("off")) p.drawLine(QPointF(5.4, 8), QPointF(10.6, 8));
        if (is("missing")) {
            p.drawLine(QPointF(5.8, 5.8), QPointF(10.2, 10.2));
            p.drawLine(QPointF(10.2, 5.8), QPointF(5.8, 10.2));
        }
    } else if (is("archive")) {
        p.drawRoundedRect(QRectF(1.6, 2.4, 12.8, 3.6), 0.8, 0.8);
        p.drawPolyline(QPolygonF{{2.8, 6}, {2.8, 13.6}, {13.2, 13.6}, {13.2, 6}});
        p.drawLine(QPointF(6.4, 9), QPointF(9.6, 9));
    } else if (is("checklist")) {
        for (double y : {3.6, 8.0, 12.4}) {
            p.drawPolyline(QPolygonF{{1.8, y}, {3, y + 1.2}, {5, y - 1.2}});
            p.drawLine(QPointF(7.6, y), QPointF(14.2, y));
        }
    } else if (is("list")) {
        for (double y : {3.6, 6.6, 9.6, 12.6}) {
            dot(2.6, y, 0.9);
            p.drawLine(QPointF(5.2, y), QPointF(y > 6 && y < 7 ? 11 : 14, y));
        }
    } else if (is("flask")) {
        p.drawLine(QPointF(5.4, 1.8), QPointF(10.6, 1.8));
        p.drawPolyline(QPolygonF{{6.4, 1.8}, {6.4, 6.4}, {2.8, 13}, {3.6, 14.2}, {12.4, 14.2}, {13.2, 13}, {9.6, 6.4}, {9.6, 1.8}});
        p.drawLine(QPointF(4.8, 10.4), QPointF(11.2, 10.4));
    } else if (is("bug")) {
        p.drawEllipse(QRectF(4.6, 5, 6.8, 9));
        p.drawLine(QPointF(8, 5), QPointF(8, 14));
        p.drawArc(QRectF(5.6, 2.2, 4.8, 5), 20 * 16, 140 * 16);
        for (double y : {6.6, 9.5, 12.4}) {
            p.drawLine(QPointF(4.8, y), QPointF(2, y + (y - 9.5) * 0.35));
            p.drawLine(QPointF(11.2, y), QPointF(14, y + (y - 9.5) * 0.35));
        }
    } else if (is("usb")) {
        p.drawLine(QPointF(8, 2.4), QPointF(8, 13));
        p.drawPolyline(QPolygonF{{6.4, 4}, {8, 1.8}, {9.6, 4}});
        p.drawPolyline(QPolygonF{{4, 6.8}, {4, 8.6}, {8, 11}});
        p.drawPolyline(QPolygonF{{12, 5.6}, {12, 7.4}, {8, 9.6}});
        dot(8, 13.4, 1.4);
        dot(4, 6.4, 1.2);
        dot(12, 5.2, 1.2);
    } else if (is("wifi")) {
        for (double r : {3.2, 6.2, 9.2}) p.drawArc(QRectF(8 - r, 12.6 - r, 2 * r, 2 * r), 48 * 16, 84 * 16);
        dot(8, 12.6, 1.3);
    } else if (is("globe")) {
        p.drawEllipse(QPointF(8, 8), 6.2, 6.2);
        p.drawEllipse(QPointF(8, 8), 2.7, 6.2);
        p.drawLine(QPointF(1.8, 8), QPointF(14.2, 8));
    } else if (is("audio")) {
        p.drawPolygon(QPolygonF{{2, 6}, {4.6, 6}, {8, 3}, {8, 13}, {4.6, 10}, {2, 10}});
        p.drawArc(QRectF(7.6, 5.4, 4, 5.2), -70 * 16, 140 * 16);
        p.drawArc(QRectF(7.6, 3, 6.8, 10), -65 * 16, 130 * 16);
    } else if (is("display")) {
        p.drawRoundedRect(QRectF(1.6, 2.6, 12.8, 8.6), 1.2, 1.2);
        p.drawLine(QPointF(8, 11.2), QPointF(8, 13.8));
        p.drawLine(QPointF(5, 13.8), QPointF(11, 13.8));
    } else if (is("lock")) {
        p.drawRoundedRect(QRectF(3, 7, 10, 7), 1.4, 1.4);
        p.drawArc(QRectF(5, 2, 6, 7), 0, 180 * 16);
        p.drawLine(QPointF(5, 5.5), QPointF(5, 7));
        p.drawLine(QPointF(11, 5.5), QPointF(11, 7));
        dot(8, 10.4, 1.1);
    } else if (is("keyboard")) {
        p.drawRoundedRect(QRectF(1.4, 4, 13.2, 8.4), 1.4, 1.4);
        for (double x : {4.0, 6.7, 9.3, 12.0}) dot(x, 6.8, 0.8);
        p.drawLine(QPointF(5, 9.8), QPointF(11, 9.8));
    } else if (is("link")) {
        p.save();
        p.translate(8, 8);
        p.rotate(-45);
        p.drawRoundedRect(QRectF(-6.8, -2.2, 6.4, 4.4), 2.2, 2.2);
        p.drawRoundedRect(QRectF(0.4, -2.2, 6.4, 4.4), 2.2, 2.2);
        p.drawLine(QPointF(-2.4, 0), QPointF(2.4, 0));
        p.restore();
    } else if (is("history")) {  // a clock running back
        p.drawArc(QRectF(2.2, 2.2, 11.6, 11.6), -150 * 16, 320 * 16);
        p.drawPolyline(QPolygonF{{1.4, 4.2}, {2.2, 7.4}, {5.2, 6.4}});
        p.drawPolyline(QPolygonF{{8, 4.8}, {8, 8.2}, {10.6, 9.6}});
    } else if (is("folder")) {
        p.drawPolygon(QPolygonF{{1.8, 12.8}, {1.8, 3.4}, {6, 3.4}, {7.6, 5.4}, {14.2, 5.4}, {14.2, 12.8}});
    } else if (is("star")) {
        p.drawPolygon(QPolygonF{{8, 1.8}, {9.8, 5.8}, {14.2, 6.2}, {10.9, 9.2}, {11.8, 13.6}, {8, 11.4}, {4.2, 13.6}, {5.1, 9.2}, {1.8, 6.2}, {6.2, 5.8}});
    } else if (is("question")) {
        p.drawEllipse(QPointF(8, 8), 6.4, 6.4);
        QPainterPath hook(QPointF(6.1, 6.6));
        hook.cubicTo(6.1, 3.9, 10, 4, 9.9, 6.5);
        hook.cubicTo(9.8, 7.9, 8, 7.8, 8, 9.3);
        p.drawPath(hook);
        dot(8, 11.5, 0.95);
    } else if (is("note")) {
        p.drawPolygon(QPolygonF{{3, 1.8}, {10, 1.8}, {13, 4.8}, {13, 14.2}, {3, 14.2}});
        for (double y : {6.6, 9.0, 11.4}) p.drawLine(QPointF(5.4, y), QPointF(y > 11 ? 8.6 : 10.6, y));
    } else if (is("plug")) {
        p.drawLine(QPointF(5.8, 1.8), QPointF(5.8, 4.8));
        p.drawLine(QPointF(10.2, 1.8), QPointF(10.2, 4.8));
        QPainterPath plug(QPointF(3.4, 5));
        plug.lineTo(12.6, 5);
        plug.cubicTo(12.6, 12.4, 3.4, 12.4, 3.4, 5);
        p.drawPath(plug);
        p.drawLine(QPointF(8, 10.8), QPointF(8, 14.4));
    } else if (is("play")) {
        p.drawPolygon(QPolygonF{{4.4, 2.8}, {13, 8}, {4.4, 13.2}});
    } else if (is("stop")) {
        p.drawRoundedRect(QRectF(3.6, 3.6, 8.8, 8.8), 1.2, 1.2);
    } else if (is("copy")) {
        p.drawRoundedRect(QRectF(5.4, 5.4, 8.4, 8.8), 1.2, 1.2);
        p.drawPolyline(QPolygonF{{3.6, 10.6}, {2.2, 10.6}, {2.2, 1.8}, {10.6, 1.8}, {10.6, 3.2}});
    } else if (is("save") || is("export")) {  // an arrow into, or out of, a tray
        p.drawPolyline(QPolygonF{{2.4, 10}, {2.4, 13.8}, {13.6, 13.8}, {13.6, 10}});
        p.drawLine(QPointF(8, 2), QPointF(8, 10));
        if (is("save")) p.drawPolyline(QPolygonF{{5, 7.2}, {8, 10.2}, {11, 7.2}});
        else p.drawPolyline(QPolygonF{{5, 4.8}, {8, 1.8}, {11, 4.8}});
    } else if (is("trash")) {
        p.drawLine(QPointF(2.4, 4), QPointF(13.6, 4));
        p.drawPolyline(QPolygonF{{6, 4}, {6, 2}, {10, 2}, {10, 4}});
        p.drawPolyline(QPolygonF{{3.8, 4}, {4.6, 14}, {11.4, 14}, {12.2, 4}});
    } else if (is("filter")) {
        p.drawPolygon(QPolygonF{{2, 2.6}, {14, 2.6}, {9.6, 8}, {9.6, 13.4}, {6.4, 11.6}, {6.4, 8}});
    } else if (is("plus")) {
        p.drawLine(QPointF(8, 2.8), QPointF(8, 13.2));
        p.drawLine(QPointF(2.8, 8), QPointF(13.2, 8));
    } else if (is("up") || is("down")) {
        const double tip = is("up") ? 3 : 13, back = is("up") ? 7 : 9;
        p.drawLine(QPointF(8, 3), QPointF(8, 13));
        p.drawPolyline(QPolygonF{{4, back}, {8, tip}, {12, back}});
    } else if (is("back") || is("forward")) {
        const double tip = is("back") ? 3 : 13, wing = is("back") ? 7 : 9;
        p.drawLine(QPointF(3, 8), QPointF(13, 8));
        p.drawPolyline(QPolygonF{{wing, 4}, {tip, 8}, {wing, 12}});
    } else if (is("compare")) {
        p.drawRoundedRect(QRectF(1.8, 2.6, 4.8, 10.8), 1, 1);
        p.drawRoundedRect(QRectF(9.4, 2.6, 4.8, 10.8), 1, 1);
        p.drawLine(QPointF(8, 1.6), QPointF(8, 14.4));
    } else if (is("gpu")) {  // a card with its fan
        p.drawRoundedRect(QRectF(1.5, 3.5, 13, 8), 1.4, 1.4);
        p.drawEllipse(QPointF(8, 7.5), 2.3, 2.3);
        p.drawLine(QPointF(4, 11.5), QPointF(4, 13.8));
        p.drawLine(QPointF(8, 11.5), QPointF(8, 13.8));
    } else if (is("switch")) {
        p.drawRoundedRect(QRectF(1.5, 4, 13, 8), 4, 4);
        dot(10.5, 8, 2.2);
    } else if (is("check")) {
        p.drawEllipse(QPointF(8, 8), 6.2, 6.2);
        p.drawPolyline(QPolygonF{{5.2, 8.2}, {7.2, 10.2}, {10.9, 6}});
    } else {  // "table"
        p.drawRoundedRect(QRectF(2, 2.5, 12, 11), 1.5, 1.5);
        p.drawLine(QPointF(2, 6.4), QPointF(14, 6.4));
        p.drawLine(QPointF(6.4, 6.4), QPointF(6.4, 13.5));
    }
    p.restore();
}

inline void paint(QPainter &p, const QRectF &box, const QString &name, bool enabled = true) {
    paint(p, box, name, enabled ? ink(name) : QColor(QLatin1String(theme::MUTED)));
}

/// The picture on a rounded tile washed in its own colour.
inline void paintTile(QPainter &p, const QRectF &box, const QString &name) {
    const auto wash = [c = ink(name)](int alpha) { return QColor(c.red(), c.green(), c.blue(), alpha); };
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient face(box.topLeft(), box.bottomLeft());
    face.setColorAt(0, wash(64));
    face.setColorAt(1, wash(22));
    p.setPen(QPen(wash(90), 1));
    p.setBrush(theme::shade(face));
    const double radius = box.width() * 0.26, inset = box.width() * 0.2;
    p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    p.restore();
    paint(p, box.adjusted(inset, inset, -inset, -inset), name);
}

// Paints at the size and in the palette of the moment, so an icon set once follows theme and scale.
class Engine final : public QIconEngine {
public:
    enum Look { Plain, Tile, OnAccent };
    Engine(const QString &name, Look look) : name_(name), look_(look) {}
    void paint(QPainter *p, const QRect &rect, QIcon::Mode mode, QIcon::State) override {
        const int side = std::min(rect.width(), rect.height());
        const QRectF box(rect.x() + (rect.width() - side) / 2.0, rect.y() + (rect.height() - side) / 2.0, side, side);
        if (mode == QIcon::Disabled) glyphs::paint(*p, box, name_, false);
        else if (look_ == Tile) paintTile(*p, box, name_);
        else if (look_ == OnAccent) glyphs::paint(*p, box, name_, theme::contrastingTextColor(QColor(QLatin1String(theme::ACCENT))));
        else glyphs::paint(*p, box, name_);
    }
    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap px(size);
        px.fill(Qt::transparent);
        QPainter p(&px);
        paint(&p, px.rect(), mode, state);
        return px;
    }
    QIconEngine *clone() const override { return new Engine(*this); }
private:
    const QString name_;
    const Look look_;
};

inline QIcon icon(const QString &name, Engine::Look look = Engine::Plain) { return QIcon(new Engine(name, look)); }

/// A picture before a button's text (Experimental); the primary button takes the colour of its text.
inline void button(QAbstractButton *b, const char *glyph) {
    if (!theme::experimentalEnabled()) return;
    const auto show = [b, name = QString::fromLatin1(glyph)] {
        b->setIcon(icon(name, b->objectName() == QLatin1String("btnAccent") ? Engine::OnAccent : Engine::Plain));
    };
    show();
    b->setIconSize({19, 14});  // the picture stands in the middle: some air before the text
    QObject::connect(b, &QObject::objectNameChanged, b, show);
}

/// The picture of a report's level (diag::Level, in its order).
inline QString level(int level) {
    static constexpr const char *names[] = {"ok", "note", "off", "notice", "missing"};
    return QString::fromLatin1(level >= 0 && level < 5 ? names[level] : "off");
}

/// The picture of a kernel event's component ("kind" in health.log).
inline QString eventKind(const QString &kind) {
    static const QHash<QString, const char *> KINDS = {
        {QStringLiteral("xid"), "card"}, {QStringLiteral("gsp"), "chip"}, {QStringLiteral("amdgpu"), "card"}, {QStringLiteral("igpu"), "display"},
        {QStringLiteral("d3cold"), "power"}, {QStringLiteral("mce"), "cores"}, {QStringLiteral("lockup"), "clock"}, {QStringLiteral("aer"), "link"},
        {QStringLiteral("nvme"), "disk"}, {QStringLiteral("fs"), "folder"}, {QStringLiteral("f2fs"), "folder"}, {QStringLiteral("wifi"), "wifi"},
        {QStringLiteral("bluetooth"), "wifi"}, {QStringLiteral("thermal"), "temp"}, {QStringLiteral("oom"), "memory"}, {QStringLiteral("oops"), "bug"}};
    return QString::fromLatin1(KINDS.value(kind.toLower(), "notice"));
}

/// A picture before the text of a list's cell (Experimental).
inline void cell(QTreeWidgetItem *item, int column, const QString &name) {
    if (theme::experimentalEnabled() && !name.isEmpty()) item->setIcon(column, icon(name));
}

/// The tile on its own: in front of a page's, a tool's or a card's name.
class Tile final : public QWidget {
public:
    explicit Tile(const QString &name, int size = 28) : name_(name) {
        setFixedSize(size, size);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void setName(const QString &name) { name_ = name; update(); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        paintTile(p, rect(), name_);
    }
private:
    QString name_;
};

/// One picture per tab, in tab order (Experimental); an empty name leaves a tab as it is.
inline void tabs(QTabWidget *w, std::initializer_list<const char *> names) {
    if (!theme::experimentalEnabled()) return;
    int i = 0;
    for (const char *name : names) {
        if (*name && i < w->count()) w->setTabIcon(i, icon(QString::fromLatin1(name)));
        ++i;
    }
}

/// One picture per entry of a drop-down, in its order (Experimental).
inline void items(QComboBox *box, std::initializer_list<const char *> names) {
    if (!theme::experimentalEnabled()) return;
    int i = 0;
    for (const char *name : names) if (i < box->count()) box->setItemIcon(i++, icon(QString::fromLatin1(name)));
}

/// A caption with its glyph in front.
class Caption final : public QLabel {
public:
    explicit Caption(const QString &text, const QString &glyph, int size = 12) : QLabel(text), glyph_(glyph), size_(size) {
        setIndent(size_ + (size_ > 14 ? 8 : 5));
    }
    QSize minimumSizeHint() const override { return QLabel::minimumSizeHint().expandedTo({0, size_}); }
    QSize sizeHint() const override { return QLabel::sizeHint().expandedTo({0, size_}); }
protected:
    void paintEvent(QPaintEvent *event) override {
        QLabel::paintEvent(event);
        QPainter p(this);
        paint(p, QRectF(0, (height() - size_) / 2.0, size_, size_), glyph_, isEnabled());
    }
private:
    const QString glyph_;
    const int size_;
};

/// A group inside another card. Its title stands at the left, a card's own in the middle (theme.cpp, CardTitle).
inline bool nested(const QWidget *card) {
    for (const QWidget *w = card->parentWidget(); w && !w->isWindow(); w = w->parentWidget())
        if (qobject_cast<const QGroupBox *>(w)) return true;
    return false;
}

/// The glyph before a nested group's title (Experimental). The style sheet leaves room for it: [titleGlyph="true"].
class CardGlyph final : public QWidget {
public:
    CardGlyph(QGroupBox *card, const QString &glyph) : QWidget(card), glyph_(glyph) {
        card->setProperty("titleGlyph", true);
        card->setProperty("glyph", glyph);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        resize(SIZE, SIZE);
        card->installEventFilter(this);
        place();
    }
    static constexpr int SIZE = 16;
protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == parent() && (event->type() == QEvent::Show || event->type() == QEvent::Resize ||
                                    event->type() == QEvent::StyleChange)) place();
        return false;
    }
    void paintEvent(QPaintEvent *) override {
        if (!nested(parentWidget())) return;  // the title paints it
        QPainter p(this);
        paint(p, rect(), glyph_, isEnabled());
    }
private:
    void place() {
        const auto *card = static_cast<QGroupBox *>(parentWidget());
        QStyleOptionGroupBox option;
        option.initFrom(card);
        option.text = card->title();
        option.subControls = QStyle::SC_GroupBoxLabel | QStyle::SC_GroupBoxFrame;
        const QRect title = card->style()->subControlRect(QStyle::CC_GroupBox, &option, QStyle::SC_GroupBoxLabel, card);
        // Nested sections start at the left edge, card titles stand in the middle: the glyph goes with the words.
        move(title.left() - 21, title.center().y() + 1 - SIZE / 2);
        raise();
    }
    const QString glyph_;
};

inline void title(QGroupBox *card, const char *glyph) {
    if (theme::experimentalEnabled()) new CardGlyph(card, QString::fromLatin1(glyph));
}
}  // namespace glyphs
