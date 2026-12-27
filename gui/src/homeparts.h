#pragma once
// The Overview's own parts (Experimental): the medallion of the active power profile, the round keys under it,
// and a choice list that shows all its choices side by side.
#include "dials.h"
#include "pageparts.h"
#include "sceneicons.h"

#include <QComboBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QStylePainter>

namespace homeparts {

/// The colour of a profile, readable as a line on this palette's panels.
inline QColor profileInk(const QString &profile) {
    const QColor face = sceneicons::powerColor(profile);
    return dials::light() ? dials::blend(face, Qt::black, 0.42) : face;
}

/// The dashboard's cards ask for a comfortable height. In a window a little lower than that they give some of it up, down
/// to their minimum, before the page scrolls.
class Workspace final : public QWidget {
public:
    using QWidget::QWidget;
    int heightForWidth(int width) const override {
        if (!layout() || !layout()->hasHeightForWidth()) return QWidget::heightForWidth(width);
        const int ease = layout()->totalHeightForWidth(width), room = parentWidget() ? parentWidget()->height() : 0;
        // The cards' own minimum counts a wrapped text as one line; what it takes at the present width comes on top.
        int lines = 0;
        for (const QObject *child : children())
            if (const auto *card = qobject_cast<const QWidget *>(child); card && !card->isHidden() && card->layout() && card->layout()->hasHeightForWidth())
                lines = std::max(lines, card->layout()->totalMinimumHeightForWidth(card->width()) - card->minimumSizeHint().height());
        const int least = layout()->totalMinimumSize().height() + lines;
        return least <= room ? std::min(ease, room) : ease;
    }
};

/// A coin with the active profile's picture inside a ring of ticks.
class PowerMedal final : public QWidget {
public:
    explicit PowerMedal(QWidget *parent = nullptr) : QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    void setProfile(const QString &profile) {
        if (profile == profile_) return;
        profile_ = profile;
        update();
    }
    QSize sizeHint() const override { return {240, 200}; }
    QSize minimumSizeHint() const override { return {120, 104}; }
protected:
    void paintEvent(QPaintEvent *) override {
        const double s = std::min({width(), height(), 270});
        const QPointF c(width() / 2.0, height() / 2.0);
        const bool light = dials::light();
        const QColor ink = profile_.isEmpty() ? dials::token(theme::MUTED) : profileInk(profile_);
        const QColor ground = light ? QColor(Qt::white) : dials::token(theme::BG0);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QRadialGradient halo(c, s * 0.5);
        halo.setColorAt(0.72, dials::alpha(ink, light ? 0.16 : 0.34));
        halo.setColorAt(1, dials::alpha(ink, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(halo);
        if (theme::richGraphics()) p.drawEllipse(c, s * 0.5, s * 0.5);
        p.setPen(QPen(dials::alpha(ink, 0.75), std::max(1.4, s * 0.008), Qt::SolidLine, Qt::RoundCap));
        for (int i = 0; i < 60; ++i) {
            const double a = i * M_PI / 30, r = s * 0.452, tip = s * (i % 5 ? 0.470 : 0.490);
            const QPointF d(std::cos(a), std::sin(a));
            p.drawLine(c + d * r, c + d * tip);
        }
        const double r = s * 0.392, rim = s * 0.036;
        QRadialGradient face(c - QPointF(0, r * 0.8), r * 2);
        face.setColorAt(0, dials::blend(ink, ground, light ? 0.72 : 0.42));
        face.setColorAt(0.65, dials::blend(ink, ground, light ? 0.88 : 0.80));
        face.setColorAt(1, dials::blend(ink, ground, light ? 0.94 : 0.90));
        QLinearGradient edge(c - QPointF(0, r), c + QPointF(0, r));
        edge.setColorAt(0, dials::blend(ink, Qt::white, 0.60));
        edge.setColorAt(0.5, ink);
        edge.setColorAt(1, dials::blend(ink, Qt::black, 0.50));
        p.setBrush(theme::shade(face));
        p.setPen(QPen(theme::shade(edge), rim));
        p.drawEllipse(c, r, r);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(255, 255, 255, light ? 150 : 46), 1));
        if (theme::richGraphics()) p.drawEllipse(c, r - rim, r - rim);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, light ? 90 : 18));
        if (theme::richGraphics()) p.drawEllipse(c - QPointF(0, r * 0.52), r * 0.62, r * 0.30);
        if (profile_.isEmpty()) return;
        const int side = int(s * 0.40);
        const double ratio = devicePixelRatioF();
        QImage picture = sceneicons::powerGlyph(profile_, int(side * ratio), light ? ink : dials::blend(ink, Qt::white, 0.60),
                                                dials::blend(ink, ground, light ? 0.86 : 0.72));
        picture.setDevicePixelRatio(ratio);
        p.drawImage(QPointF(c.x() - side / 2.0, c.y() - side / 2.0), picture);
    }
private:
    QString profile_;
};

/// A power profile as a round key with its name underneath. The active one stands in a lit ring.
class GemButton final : public QPushButton {
    static constexpr int FACE = 46;
public:
    static constexpr int LEAST = FACE + 8;  ///< the least width of one key
    GemButton(const QString &label, const QString &profile, QWidget *parent = nullptr) : QPushButton(label, parent), profile_(profile) {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setObjectName(QStringLiteral("gem"));
    }
    QSize sizeHint() const override {
        QFont bold = font();
        bold.setWeight(QFont::DemiBold);
        return {std::max(FACE + 14, QFontMetrics(bold).horizontalAdvance(text()) + 8), FACE + 20 + QFontMetrics(bold).height() + (two_ ? QFontMetrics(nameFont(shrink_)).height() : 0)};
    }
    QSize minimumSizeHint() const override { return {LEAST, sizeHint().height()}; }
    /// The name as it is written: in one line, or in two.
    QStringList lines() const {
        const QFontMetrics m(nameFont(shrink_));
        if (m.horizontalAdvance(text()) <= width()) return {text()};
        const QString first = text().section(QLatin1Char(' '), 0, 0), rest = text().section(QLatin1Char(' '), 1);
        QStringList out{m.elidedText(first, Qt::ElideRight, width())};
        if (!rest.isEmpty()) out << m.elidedText(rest, Qt::ElideRight, width());
        return out;
    }
protected:
    void resizeEvent(QResizeEvent *e) override {
        QPushButton::resizeEvent(e);
        fitNames();
    }
    void changeEvent(QEvent *e) override {
        QPushButton::changeEvent(e);
        if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) fitNames();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled()) p.setOpacity(0.45);
        const double lift = isDown() ? 1 : 0, r = FACE / 2.0 - 3;
        const QPointF c(width() / 2.0, FACE / 2.0 + 8 + lift);
        const QColor face = sceneicons::powerColor(profile_);
        if (isChecked()) {
            QRadialGradient halo(c, FACE * 0.66);
            halo.setColorAt(0.62, dials::alpha(face, 0.55));
            halo.setColorAt(1, dials::alpha(face, 0));
            p.setPen(Qt::NoPen);
            p.setBrush(halo);
            if (theme::richGraphics()) p.drawEllipse(c, FACE * 0.66, FACE * 0.66);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(profileInk(profile_), 2.4));
            p.drawEllipse(c, r + 2.4, r + 2.4);
        }
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, dials::light() ? 38 : 90));
        if (theme::richGraphics()) p.drawEllipse(c + QPointF(0, 2), r - 1.5, r - 1.5);
        // Dark glass lit in the profile's colour; the active one is lit more.
        const QColor ground = dials::token(theme::BG1), ink = profileInk(profile_);
        const double lamp = isChecked() ? 0.62 : underMouse() && isEnabled() ? 0.42 : 0.28;
        QLinearGradient glass(c - QPointF(0, r), c + QPointF(0, r));
        glass.setColorAt(0, dials::blend(ground, face, lamp));
        glass.setColorAt(1, dials::blend(ground, face, lamp * 0.35));
        p.setBrush(theme::shade(glass));
        p.setPen(QPen(dials::blend(ground, face, isChecked() ? 0.85 : 0.55), 1.2));
        p.drawEllipse(c, r - 1.5, r - 1.5);
        const int side = int(r * 1.12);
        const double ratio = devicePixelRatioF();
        QImage picture = sceneicons::powerGlyph(profile_, int(side * ratio), isChecked() && !dials::light() ? dials::blend(ink, Qt::white, 0.45) : ink, ink);
        picture.setDevicePixelRatio(ratio);
        p.drawImage(QPointF(c.x() - side / 2.0, c.y() - side / 2.0), picture);
        QFont f = nameFont(shrink_);
        if (!isChecked()) f.setWeight(QFont::Normal);
        p.setFont(f);
        p.setPen(dials::token(isChecked() || underMouse() ? theme::FG : theme::FG_DIM));
        const QRect words(0, FACE + 16, width(), height() - FACE - 16);
        p.drawText(words, Qt::AlignHCenter | Qt::AlignTop, lines().join(QLatin1Char('\n')));
        if (hasFocus()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(dials::token(theme::ACCENT), 1.4, Qt::DotLine));
            p.drawEllipse(c, r + 5.5, r + 5.5);
        }
    }
private:
    /// The widest a name gets: as the active one.
    QFont nameFont(int shrink) const {
        QFont f = font();
        f.setWeight(QFont::DemiBold);
        if (shrink && f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() - shrink);
        else if (shrink) f.setPixelSize(f.pixelSize() - shrink);
        return f;
    }
    /// All keys of the row write their names in one size and keep one height. Smaller before two lines, two lines before "…".
    void fitNames() {
        if (!parentWidget()) return;
        QList<GemButton *> row;
        for (QObject *child : parentWidget()->children())
            if (auto *key = dynamic_cast<GemButton *>(child); key && !key->isHidden()) row << key;
        const auto fits = [&row](int shrink, bool whole) {
            return std::all_of(row.cbegin(), row.cend(), [&](const GemButton *key) {
                const QFontMetrics m(key->nameFont(shrink));
                const QStringList parts = whole ? QStringList{key->text()} : QStringList{key->text().section(QLatin1Char(' '), 0, 0), key->text().section(QLatin1Char(' '), 1)};
                return std::all_of(parts.cbegin(), parts.cend(), [&](const QString &part) { return m.horizontalAdvance(part) <= key->width(); });
            });
        };
        int shrink = 3;
        bool two = true;
        for (const auto &[s, whole] : {std::pair(0, true), std::pair(1, true), std::pair(1, false), std::pair(2, false), std::pair(3, false)})
            if (fits(s, whole)) { shrink = s; two = !whole; break; }
        for (GemButton *key : std::as_const(row)) {
            if (key->shrink_ == shrink && key->two_ == two) continue;
            key->shrink_ = shrink;
            key->two_ = two;
            key->updateGeometry();
            key->update();
        }
    }
    int shrink_ = 0;
    bool two_ = false;
    const QString profile_;
};

/// A combo box whose few choices stand side by side in one rail. Same signals and keys as any combo box; where the
/// words do not fit it is drawn, and opens, as an ordinary one.
class SegmentCombo : public pageparts::Choice {
public:
    explicit SegmentCombo(QWidget *parent = nullptr) : Choice(parent) { setMouseTracking(true); }
protected:
    void paintEvent(QPaintEvent *event) override {
        if (!spread()) { Choice::paintEvent(event); return; }
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF rail = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.14), 1));
        p.setBrush(dials::pit());
        p.drawRoundedRect(rail, rail.height() / 2, rail.height() / 2);
        for (int i = 0; i < count(); ++i) {
            const QRectF cell = this->cell(i).adjusted(2.5, 3, -2.5, -3);
            const bool on = i == currentIndex();
            QFont f = font();
            f.setWeight(on ? QFont::DemiBold : QFont::Normal);
            if (on) {
                QLinearGradient lit(cell.topLeft(), cell.bottomLeft());
                if (dials::light()) { lit.setColorAt(0, Qt::white); lit.setColorAt(1, dials::token(theme::BG0)); }
                else { lit.setColorAt(0, dials::alpha(dials::token(theme::FG), 0.30)); lit.setColorAt(1, dials::alpha(dials::token(theme::FG), 0.12)); }
                p.setPen(QPen(dials::alpha(dials::token(isEnabled() && hasFocus() ? theme::ACCENT : theme::FG), hasFocus() ? 0.9 : 0.25), 1));
                p.setBrush(theme::shade(lit));
                p.drawRoundedRect(cell, cell.height() / 2, cell.height() / 2);
            } else if (i == hover_ && isEnabled()) {
                p.setPen(Qt::NoPen);
                p.setBrush(dials::alpha(dials::token(theme::FG), 0.08));
                p.drawRoundedRect(cell, cell.height() / 2, cell.height() / 2);
            }
            p.setFont(f);
            p.setPen(dials::token(!isEnabled() ? theme::MUTED : on ? theme::FG : theme::FG_DIM));
            p.drawText(cell, Qt::AlignCenter, itemText(i));
        }
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (!spread() || e->button() != Qt::LeftButton) { QComboBox::mousePressEvent(e); return; }
        setFocus(Qt::MouseFocusReason);
        const int i = at(e->position().x());
        if (i < 0 || i == currentIndex()) return;
        setCurrentIndex(i);
        Q_EMIT activated(i);
        Q_EMIT textActivated(itemText(i));
    }
    void mouseReleaseEvent(QMouseEvent *e) override { if (!spread()) QComboBox::mouseReleaseEvent(e); }
    void mouseMoveEvent(QMouseEvent *e) override {
        const int i = at(e->position().x());
        if (i != hover_) { hover_ = i; update(); }
        QComboBox::mouseMoveEvent(e);
    }
    void leaveEvent(QEvent *e) override { hover_ = -1; QComboBox::leaveEvent(e); update(); }
private:
    bool spread() const {
        if (count() < 2 || count() > 5) return false;
        QFont bold = font();
        bold.setWeight(QFont::DemiBold);
        const QFontMetrics m(bold);
        for (int i = 0; i < count(); ++i) if (m.horizontalAdvance(itemText(i)) + 18 > width() / count()) return false;
        return true;
    }
    QRectF cell(int i) const { return {double(width()) * i / count(), 0, double(width()) / count(), double(height())}; }
    int at(double x) const { return count() ? std::clamp(int(x * count() / std::max(1, width())), 0, count() - 1) : -1; }
    int hover_ = -1;
};

}  // namespace homeparts
