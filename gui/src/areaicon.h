#pragma once

#include "theme.h"

#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QWidget>

#include <utility>

// A small two-tone picture on a tinted tile, for cards about one part of the computer. Drawn at paint time
// from the palette, so it follows theme and scale; the card's own text names the area.
class AreaIcon final : public QWidget {
public:
    explicit AreaIcon(const QString &area, int size = 44, QWidget *parent = nullptr) : QWidget(parent), area_(area) {
        setFixedSize(size, size);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        const auto is = [this](const char *name) { return area_ == QLatin1String(name); };
        // A hue of its own for every area and a second one for its details; the lightness follows the palette.
        // Decoration only: the state of a card is told by its word, never by this colour.
        const auto [hue, detailHue] = is("cooling") ? std::pair(190, 225) : is("dgpu") ? std::pair(95, 60)
                                    : is("sleep") ? std::pair(262, 48) : is("kernel") ? std::pair(352, 20)
                                    : is("unclean") ? std::pair(45, 15) : is("battery") ? std::pair(158, 52)
                                    : is("disk") ? std::pair(218, 180) : is("backup") ? std::pair(24, 330)
                                    : is("memory") ? std::pair(300, 265) : std::pair(205, 35);
        const bool light = QColor(QLatin1String(theme::BG0)).lightnessF() > 0.5;
        const auto tone = [light](int h) { return QColor::fromHsl(h, light ? 150 : 175, light ? 82 : 172); };
        const QColor ink = tone(hue), detail = tone(detailHue);
        const auto wash = [&ink](int alpha) { QColor c = ink; c.setAlpha(alpha); return c; };
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(width() / 44.0, height() / 44.0);
        QLinearGradient tile(0, 0, 0, 44);
        tile.setColorAt(0, wash(58));
        tile.setColorAt(1, wash(22));
        p.setPen(QPen(wash(80), 1));
        p.setBrush(theme::shade(tile));
        p.drawRoundedRect(QRectF(0.5, 0.5, 43, 43), 11, 11);

        const QPen line(ink, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        const QBrush soft(wash(75));
        p.setPen(line);
        p.setBrush(soft);
        const auto dot = [&](double x, double y, double r) {
            p.setPen(Qt::NoPen);
            p.setBrush(detail);
            p.drawEllipse(QPointF(x, y), r, r);
            p.setPen(line);
            p.setBrush(soft);
        };
        const auto fan = [&](double x, double y, double r, int blades) {
            for (int i = 0; i < blades; ++i) {
                p.save();
                p.translate(x, y);
                p.rotate(i * 360.0 / blades);
                QPainterPath blade;
                blade.moveTo(0, 0);
                blade.cubicTo(-r * 0.75, -r * 0.45, -r * 0.45, -r * 1.05, r * 0.15, -r);
                blade.cubicTo(r * 0.5, -r * 0.8, r * 0.3, -r * 0.35, 0, 0);
                p.drawPath(blade);
                p.restore();
            }
            dot(x, y, r * 0.2);
        };

        if (is("cooling")) {
            fan(22, 22, 13, 4);
        } else if (is("dgpu")) {  // a graphics card: bracket, board with two fans, edge connector
            p.drawLine(QPointF(8, 12), QPointF(8, 33));
            p.drawRoundedRect(QRectF(11, 13, 26, 15), 3, 3);
            for (double x : {18.0, 30.0}) {
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(QPointF(x, 20.5), 4, 4);
                dot(x, 20.5, 1.3);
            }
            p.drawLine(QPointF(16, 32), QPointF(28, 32));
        } else if (is("sleep")) {  // a moon and two stars
            QPainterPath moon, bite;
            moon.addEllipse(QPointF(20, 23), 12, 12);
            bite.addEllipse(QPointF(26, 18), 10.5, 10.5);
            p.drawPath(moon.subtracted(bite));
            for (const QPointF &at : {QPointF(27, 17), QPointF(34, 25)}) {
                const double r = at.x() < 30 ? 4.5 : 3;
                QPainterPath star(at + QPointF(0, -r));
                for (const QPointF &tip : {QPointF(r, 0), QPointF(0, r), QPointF(-r, 0), QPointF(0, -r)}) star.quadTo(at, at + tip);
                p.fillPath(star, detail);
            }
        } else if (is("kernel")) {  // a ladybird
            p.drawArc(QRectF(13, 6, 8, 9), 0, 100 * 16);
            p.drawArc(QRectF(23, 6, 8, 9), 80 * 16, 100 * 16);
            p.setBrush(ink);
            p.drawChord(QRectF(16, 10, 12, 12), 0, 180 * 16);
            p.setBrush(soft);
            p.drawEllipse(QPointF(22, 26), 10, 10.5);
            p.drawLine(QPointF(22, 16), QPointF(22, 36));
            for (const QPointF &at : {QPointF(17, 23), QPointF(27, 23), QPointF(17.5, 30), QPointF(26.5, 30)}) dot(at.x(), at.y(), 1.8);
            for (double y : {21.0, 27.0, 32.0}) {
                p.drawLine(QPointF(11.5, y), QPointF(8.5, y + (y > 27 ? 2 : y < 27 ? -2 : 0)));
                p.drawLine(QPointF(32.5, y), QPointF(35.5, y + (y > 27 ? 2 : y < 27 ? -2 : 0)));
            }
        } else if (is("unclean")) {  // an unplugged plug
            p.drawLine(QPointF(17.5, 8), QPointF(17.5, 14));
            p.drawLine(QPointF(26.5, 8), QPointF(26.5, 14));
            QPainterPath plug(QPointF(12, 15));
            plug.lineTo(32, 15);
            plug.lineTo(32, 19);
            plug.cubicTo(32, 31, 12, 31, 12, 19);
            plug.closeSubpath();
            p.drawPath(plug);
            QPainterPath cord(QPointF(22, 28.5));
            cord.cubicTo(22, 36, 30, 31, 33, 36);
            p.setPen(QPen(detail, 2, Qt::SolidLine, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            p.drawPath(cord);
        } else if (is("battery")) {
            p.drawRoundedRect(QRectF(7, 14, 27, 16), 4, 4);
            p.drawLine(QPointF(37.5, 19.5), QPointF(37.5, 24.5));
            QPainterPath bolt;
            bolt.addPolygon(QPolygonF{{22.5, 9}, {14, 23}, {20, 23}, {18.5, 35}, {27.5, 20}, {21.5, 20}});
            bolt.closeSubpath();
            p.fillPath(bolt, detail);
        } else if (is("disk")) {  // a drive stick: chips, notch and contacts
            p.drawRoundedRect(QRectF(7, 14, 30, 16), 3, 3);
            p.setBrush(ink);
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(12, 18, 8, 8), 1.5, 1.5);
            p.drawRoundedRect(QRectF(22.5, 18, 5, 8), 1.5, 1.5);
            p.setBrush(detail);
            for (double y : {18.0, 21.5, 25.0}) p.drawRect(QRectF(33, y, 4, 1.8));
        } else if (is("backup")) {  // a box with an arrow going in
            QPainterPath box(QPointF(9, 21));
            box.lineTo(9, 32);
            box.quadTo(9, 35, 12, 35);
            box.lineTo(32, 35);
            box.quadTo(35, 35, 35, 32);
            box.lineTo(35, 21);
            p.drawPath(box);
            p.setPen(QPen(detail, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(22, 8), QPointF(22, 26));
            p.setBrush(Qt::NoBrush);
            p.drawPolyline(QPolygonF{{15.5, 20}, {22, 26.5}, {28.5, 20}});
        } else if (is("memory")) {
            p.drawRoundedRect(QRectF(6, 13, 32, 15), 2.5, 2.5);
            p.setPen(Qt::NoPen);
            p.setBrush(ink);
            for (double x : {10.0, 19.0, 28.0}) p.drawRoundedRect(QRectF(x, 17, 6, 7), 1.2, 1.2);
            p.setBrush(detail);
            for (double x : {10.0, 14.5, 19.0, 26.0, 30.5}) p.drawRect(QRectF(x, 30.5, 2.4, 3));
        } else {  // "cpu": a chip with its pins
            for (double at : {16.0, 22.0, 28.0}) {
                p.drawLine(QPointF(at, 7.5), QPointF(at, 36.5));
                p.drawLine(QPointF(7.5, at), QPointF(36.5, at));
            }
            p.setBrush(QColor(QLatin1String(theme::BG2)));
            p.drawRoundedRect(QRectF(11.5, 11.5, 21, 21), 4, 4);
            p.setBrush(soft);
            p.drawRoundedRect(QRectF(11.5, 11.5, 21, 21), 4, 4);
            p.setBrush(detail);
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(17.5, 17.5, 9, 9), 2, 2);
        }
    }

private:
    const QString area_;
};
