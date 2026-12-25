#pragma once
// Theme choosers: the gallery's cards and the accent swatches. Presentation only.
#include "theme.h"

#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QColorDialog>
#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QStyledItemDelegate>
#include <functional>

namespace themepicker {

/// Gallery card: a small Centurion window in the palette's own colours, its name below. Painted straight from
/// the palette when it scrolls into view, so opening the gallery builds no pictures for the themes off screen.
class CardDelegate final : public QStyledItemDelegate {
public:
    enum Role { IdRole = Qt::UserRole, ColorsRole };
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override {
        return {164, 104 + option.fontMetrics.height()};
    }
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const QStringList c = index.data(ColorsRole).toStringList();
        if (c.size() != 19) return;
        const auto color = [&c](int token) { return QColor(c.at(token)); };
        enum { Bg0, Bg1, Bg2, Bg3, Bg4, Well, Border, BorderSoft, Fg, FgDim, Muted, Accent, AccentSoft, Ok, Warn, Danger };
        const auto ui = [](const char *token) { return QColor(QString::fromLatin1(token)); };
        const bool selected = option.state & QStyle::State_Selected, hover = option.state & QStyle::State_MouseOver;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const QRectF card = QRectF(option.rect).adjusted(4.5, 4.5, -4.5, -4.5);
        p->setPen(QPen(ui(selected ? theme::ACCENT : hover ? theme::BORDER : theme::BORDER_SOFT), selected ? 2 : 1));
        p->setBrush(ui(selected ? theme::BG3 : theme::BG1));
        p->drawRoundedRect(card, 10, 10);

        const QRectF w(card.x() + 7, card.y() + 7, card.width() - 14, 70);
        QPainterPath window;
        window.addRoundedRect(w, 6, 6);
        p->setClipPath(window);
        p->fillRect(w, color(Bg0));
        p->fillRect(QRectF(w.x(), w.y(), 30, w.height()), color(Well));
        p->setClipping(false);
        p->setPen(Qt::NoPen);
        const auto bar = [&](double x, double y, double width, double height, const QColor &fill) {
            p->setBrush(fill);
            p->drawRoundedRect(QRectF(w.x() + x, w.y() + y, width, height), height / 2, height / 2);
        };
        // Rail: the current page and two others.
        p->setBrush(color(Bg3));
        p->drawRoundedRect(QRectF(w.x() + 4, w.y() + 8, 22, 9), 3, 3);
        bar(4.5, 10, 1.8, 5, color(Accent));
        bar(9, 11, 13, 3, color(Fg));
        bar(9, 24, 13, 3, color(Muted));
        bar(9, 34, 11, 3, color(Muted));
        // Page: a title, two cards with a reading and a trace, a primary button and the state colours.
        bar(37, 8, 34, 4, color(Fg));
        const double half = (w.width() - 37 - 8 - 6) / 2;
        for (int i = 0; i < 2; ++i) {
            const QRectF panel(w.x() + 37 + i * (half + 6), w.y() + 17, half, 30);
            p->setPen(QPen(color(BorderSoft), 1));
            p->setBrush(color(Bg1));
            p->drawRoundedRect(panel, 4, 4);
            p->setPen(Qt::NoPen);
            p->setBrush(color(FgDim));
            p->drawRoundedRect(QRectF(panel.x() + 5, panel.y() + 5, half * 0.45, 3), 1.5, 1.5);
            p->setBrush(Qt::NoBrush);
            p->setPen(QPen(color(i ? Ok : Accent), 1.4));
            p->drawPolyline(QPolygonF{{panel.x() + 5, panel.bottom() - 6}, {panel.x() + half * 0.35, panel.bottom() - 11},
                                      {panel.x() + half * 0.6, panel.bottom() - 7}, {panel.right() - 5, panel.bottom() - 15}});
            p->setPen(Qt::NoPen);
        }
        p->setBrush(color(Accent));
        p->drawRoundedRect(QRectF(w.right() - 30, w.bottom() - 16, 22, 9), 3, 3);
        int x = 37;
        for (int token : {Ok, Warn, Danger}) { bar(x, w.height() - 14, 5, 5, color(token)); x += 9; }
        p->setPen(QPen(color(Border), 1));
        p->setBrush(Qt::NoBrush);
        p->drawPath(window);

        QFont font = option.font;
        font.setBold(selected);
        p->setFont(font);
        p->setPen(ui(selected ? theme::FG : theme::FG_DIM));
        const QRectF name(card.x() + 8, w.bottom() + 4, card.width() - 16, card.bottom() - w.bottom() - 6);
        p->drawText(name, Qt::AlignCenter, QFontMetrics(font).elidedText(index.data().toString(), Qt::ElideRight, int(name.width())));
        p->restore();
    }
};

/// One accent colour, a ring around it while it is the chosen one. An invalid colour is the "pick one" swatch.
class Swatch final : public QAbstractButton {
public:
    Swatch(std::function<QColor()> color, const QString &name, QWidget *parent) : QAbstractButton(parent), color_(std::move(color)) {
        setCheckable(true);
        setFixedSize(22, 22);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover);
        setToolTip(name);
        setAccessibleName(name);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor fill = color_(), edge(QString::fromLatin1(theme::BORDER)), text(QString::fromLatin1(theme::FG));
        const QPointF c = QRectF(rect()).center();
        if (isChecked() || hasFocus() || underMouse()) {
            p.setPen(QPen(isChecked() || hasFocus() ? text : edge, 1.5));
            p.drawEllipse(c, 10, 10);
        }
        p.setPen(fill.isValid() ? QPen(Qt::NoPen) : QPen(edge, 1));
        p.setBrush(fill.isValid() ? QBrush(fill) : QBrush(Qt::NoBrush));
        p.drawEllipse(c, 7, 7);
        if (!fill.isValid()) {
            p.setPen(QPen(text, 1.4));
            p.drawLine(c - QPointF(3.5, 0), c + QPointF(3.5, 0));
            p.drawLine(c - QPointF(0, 3.5), c + QPointF(0, 3.5));
        }
    }

private:
    std::function<QColor()> color_;
};

/// The theme's own accent, eight presets and a free choice. `failed` runs when the choice could not be saved.
inline QWidget *accentRow(QWidget *parent, std::function<void()> failed) {
    const auto tr = [](const char *s) { return QCoreApplication::translate("theme", s); };
    auto *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("accentRow"));
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);
    auto *group = new QButtonGroup(row);
    const auto choose = [row, failed](const QString &hex) {
        if (!theme::applyLiveAccent(*qApp, hex)) failed();
        // The menu that holds the row keeps its old look until it is painted again.
        row->window()->update();
    };
    const auto add = [&](std::function<QColor()> color, const QString &name, const QString &hex) {
        auto *b = new Swatch(std::move(color), name, row);
        b->setProperty("accent", hex);
        group->addButton(b);
        layout->addWidget(b);
        return b;
    };
    auto *own = add([] { return QColor(theme::paletteColors(theme::currentTheme()).at(11)); }, tr("Theme's own accent"), QString());
    QObject::connect(own, &QAbstractButton::clicked, row, [choose] { choose({}); });
    struct Preset { const char *classic, *studio, *name; };  // Experimental has clearer colours, as its palettes do
    static constexpr Preset presets[] = {
        {"#6cc7f2", "#2ec4ff", QT_TRANSLATE_NOOP("theme", "Ice")},    {"#5fcfc0", "#1ff0d0", QT_TRANSLATE_NOOP("theme", "Teal")},
        {"#8fcf7c", "#52f26a", QT_TRANSLATE_NOOP("theme", "Green")},  {"#e0b968", "#ffc83d", QT_TRANSLATE_NOOP("theme", "Gold")},
        {"#f29b62", "#ff8a1f", QT_TRANSLATE_NOOP("theme", "Orange")}, {"#f28585", "#ff5a5a", QT_TRANSLATE_NOOP("theme", "Red")},
        {"#ec8ac2", "#ff5cb8", QT_TRANSLATE_NOOP("theme", "Pink")},   {"#b99cf5", "#a77bff", QT_TRANSLATE_NOOP("theme", "Violet")}};
    for (const auto &[classic, studio, name] : presets) {
        const QString hex = QString::fromLatin1(theme::experimentalEnabled() ? studio : classic);
        auto *b = add([hex] { return QColor(hex); }, tr(name), hex);
        QObject::connect(b, &QAbstractButton::clicked, row, [choose, hex] { choose(hex); });
    }
    const auto isPreset = [group](const QString &hex) {
        for (auto *b : group->buttons()) if (b->property("accent").toString() == hex) return true;
        return false;
    };
    auto *custom = add([isPreset] { const QString now = theme::accentPreference(); return isPreset(now) ? QColor() : QColor(now); },
                       tr("Choose an accent color…"), QStringLiteral("custom"));
    layout->addStretch(1);
    const auto sync = [group, custom, isPreset] {
        const QString now = theme::accentPreference();
        for (auto *b : group->buttons())
            if (b == custom ? !isPreset(now) : b->property("accent").toString() == now) b->setChecked(true);
    };
    QObject::connect(custom, &QAbstractButton::clicked, row, [row, choose, sync] {
        const QColor picked = QColorDialog::getColor(QColor(QString::fromLatin1(theme::ACCENT)), row->window()->parentWidget());
        if (picked.isValid()) choose(picked.name());
        sync();
    });
    theme::bindPresentation(row, sync);
    return row;
}

} // namespace themepicker
