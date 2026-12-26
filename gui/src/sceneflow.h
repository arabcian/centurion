#pragma once
// The scenes as a row of cards around the selected one (Experimental). It is the same list as in Classic: the
// order, the selection, the search and the tooltips are the list's own; only place, picture and pointer are here.
#include "dials.h"
#include "sceneicons.h"
#include "theme.h"

#include <QApplication>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QVariantAnimation>
#include <QWheelEvent>

namespace sceneflow {

// Data of a scene in the list. Its name is the item's text.
enum SceneRole { ColorRole = Qt::UserRole + 1, IconRole, AccentRole, BadgeRole, SummaryRole };

/// The selected scene stands in the exact middle; the others follow on both sides, the last next to the first.
class SceneFlow final : public QListWidget {
public:
    explicit SceneFlow(QWidget *parent = nullptr) : QListWidget(parent) {
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setFlow(QListView::LeftToRight);
        setMouseTracking(true);
        viewport()->setAutoFillBackground(false);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        glide_.setDuration(theme::richGraphics() ? 190 : 0);
        glide_.setEasingCurve(QEasingCurve::OutCubic);
        QObject::connect(&glide_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) { shift_ = v.toDouble(); viewport()->update(); });
    }
    /// A word under the selected scene's name in place of its summary ("Unsaved changes").
    void setNote(const QString &note) { if (note_ != note) { note_ = note; viewport()->update(); } }
    /// To the next or the previous scene that the search leaves.
    void step(int by) {
        const QList<int> rows = shown();
        if (rows.size() < 2) return;
        const int at = int(rows.indexOf(centre(rows)));
        setCurrentRow(rows[(at + by + int(rows.size())) % int(rows.size())]);
    }
    QSize sizeHint() const override { return {600, 200}; }
    QSize minimumSizeHint() const override { return {240, 150}; }

    QRect visualRect(const QModelIndex &index) const override {
        for (const Card &c : cards()) if (c.row == index.row()) return c.box.toRect();
        return {};
    }
    QModelIndex indexAt(const QPoint &at) const override {
        const QList<Card> all = cards();
        for (auto c = all.crbegin(); c != all.crend(); ++c) if (c->box.contains(at)) return model()->index(c->row, 0);
        return {};
    }
    void scrollTo(const QModelIndex &, ScrollHint = EnsureVisible) override {}

protected:
    int horizontalOffset() const override { return 0; }
    int verticalOffset() const override { return 0; }
    void scrollContentsBy(int, int) override {}
    void currentChanged(const QModelIndex &now, const QModelIndex &before) override {
        double from = 0;
        if (isVisible() && now.isValid() && before.isValid() && now.row() != before.row()) {
            const QList<int> rows = shown();
            const int n = int(rows.size()), a = int(rows.indexOf(before.row())), b = int(rows.indexOf(now.row()));
            if (a >= 0 && b >= 0) {
                int gap = b - a;  // the short way round
                if (gap > n / 2) gap -= n;
                if (gap < -((n - 1) / 2)) gap += n;
                from = std::clamp(gap, -3, 3);
            }
        }
        QListWidget::currentChanged(now, before);
        glide_.stop();
        shift_ = 0;
        if (from) {
            glide_.setStartValue(from);
            glide_.setEndValue(0.0);
            glide_.start();
        }
        viewport()->update();
    }
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton) return;
        setFocus(Qt::MouseFocusReason);
        pressed_ = indexAt(e->pos()).row();
        from_ = at_ = e->pos();
        dragging_ = false;
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        at_ = e->pos();
        if (pressed_ >= 0 && e->buttons() & Qt::LeftButton && (at_ - from_).manhattanLength() >= QApplication::startDragDistance()) dragging_ = true;
        const int over = indexAt(at_).row();
        viewport()->setCursor(dragging_ ? Qt::ClosedHandCursor : over >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        if (over != over_ || dragging_) { over_ = over; viewport()->update(); }
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        const int from = std::exchange(pressed_, -1), to = indexAt(e->pos()).row();
        const bool moved = std::exchange(dragging_, false);
        if (from >= 0 && to >= 0) {
            if (!moved) setCurrentRow(to);
            else if (from != to) model()->moveRow({}, from, {}, to > from ? to + 1 : to);  // a drag changes the order
        }
        viewport()->setCursor(Qt::ArrowCursor);
        viewport()->update();
    }
    void mouseDoubleClickEvent(QMouseEvent *) override {}
    void leaveEvent(QEvent *e) override { over_ = -1; viewport()->update(); QListWidget::leaveEvent(e); }
    void wheelEvent(QWheelEvent *e) override {
        const int turn = std::abs(e->angleDelta().x()) > std::abs(e->angleDelta().y()) ? e->angleDelta().x() : e->angleDelta().y();
        wheel_ += turn;
        if (std::abs(wheel_) >= 120) step(std::exchange(wheel_, 0) > 0 ? -1 : 1);
        e->accept();
    }
    void keyPressEvent(QKeyEvent *e) override {
        if (e->key() == Qt::Key_Left || e->key() == Qt::Key_Up) step(-1);
        else if (e->key() == Qt::Key_Right || e->key() == Qt::Key_Down) step(1);
        else QListWidget::keyPressEvent(e);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(viewport());
        p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        QList<Card> all = cards();
        // From the ends to the middle, so a passing card goes under the larger one.
        std::stable_sort(all.begin(), all.end(), [](const Card &a, const Card &b) { return std::abs(a.slot) > std::abs(b.slot); });
        for (const Card &c : std::as_const(all)) if (!(dragging_ && c.row == pressed_)) draw(p, c);
        if (dragging_)
            for (Card c : std::as_const(all)) if (c.row == pressed_) { c.box.translate(at_ - from_); draw(p, c); }
    }

private:
    struct Card { int row; double slot; QRectF box; };
    QList<int> shown() const {
        QList<int> rows;
        for (int i = 0; i < count(); ++i) if (!isRowHidden(i)) rows << i;
        return rows;
    }
    int centre(const QList<int> &rows) const { return rows.contains(currentRow()) ? currentRow() : rows.first(); }
    static double scale(double slot) { return slot < 1 ? 1 - 0.20 * slot : std::max(0.52, 0.80 - 0.08 * (slot - 1)); }
    double tall() const { return std::max(100, viewport()->height() - 14); }
    double wide(double slot) const { return std::min(tall() * 1.72, 340.0) * (slot < 1 ? 1 - 0.32 * slot : std::max(0.36, 0.68 - 0.095 * (slot - 1))); }
    /// The distance of a card's middle from the row's middle.
    double reach(double slot) const {
        double x = 0;
        for (double s = 0; s < slot; s += 1) {
            const double part = std::min(1.0, slot - s);
            x += (wide(s) / 2 + 14 + wide(s + 1) / 2) * part;
        }
        return x;
    }
    QList<Card> cards() const {
        const QList<int> rows = shown();
        QList<Card> out;
        if (rows.isEmpty()) return out;
        const int n = int(rows.size()), at = int(rows.indexOf(centre(rows)));
        const QRectF area = viewport()->rect();
        int side = 0;
        while (side < 6 && reach(side + 1) + wide(side + 1) / 2 <= area.width() / 2 - 2) ++side;
        for (int k = -((n - 1) / 2); k <= n / 2; ++k) {
            const double slot = k + shift_, far = std::abs(slot);
            if (far > side + 0.6) continue;
            const double w = wide(far), h = tall() * scale(far), x = area.center().x() + (slot < 0 ? -1 : 1) * reach(far);
            out.append({rows[((at + k) % n + n) % n], slot, QRectF(x - w / 2, area.center().y() - h / 2, w, h)});
        }
        return out;
    }
    void draw(QPainter &p, const Card &c) const {
        const QListWidgetItem *it = item(c.row);
        const double near = 1 - std::min(1.0, std::abs(c.slot)), radius = std::min(c.box.height() * 0.15, 26.0);
        const QColor tone(it->data(AccentRole).toString()), night(0x1a, 0x12, 0x10), cream(0xfd, 0xf6, 0xe8);
        const QRectF box = c.box;
        QPainterPath shape;
        shape.addRoundedRect(box, radius, radius);
        p.save();
        p.setOpacity(c.row == over_ ? 1 : 1 - 0.09 * std::min(4.0, std::abs(c.slot)));
        // The halo of the middle card, in its own colour.
        if (near > 0.02 && theme::richGraphics()) {
            p.setPen(Qt::NoPen);
            for (int i = 5; i > 0; --i) {
                QPainterPath around;
                around.addRoundedRect(box.adjusted(-i * 1.4, -i * 1.4, i * 1.4, i * 1.4), radius + i * 1.4, radius + i * 1.4);
                p.fillPath(around, dials::alpha(tone, 0.055 * near));
            }
        }
        QLinearGradient face(box.topLeft(), box.bottomLeft());
        face.setColorAt(0, dials::blend(tone, Qt::white, 0.12));
        face.setColorAt(0.55, tone);
        face.setColorAt(1, dials::blend(tone, night, 0.45));
        p.fillPath(shape, theme::richGraphics() ? QBrush(face) : QBrush(tone));
        QRadialGradient sheen(QPointF(box.center().x(), box.top() - box.height() * 0.25), box.height());
        sheen.setColorAt(0, QColor(255, 255, 255, 70));
        sheen.setColorAt(1, QColor(255, 255, 255, 0));
        if (theme::richGraphics()) p.fillPath(shape, sheen);
        QLinearGradient foot(box.topLeft(), box.bottomLeft());
        foot.setColorAt(0.42, dials::alpha(night, 0));
        foot.setColorAt(0.72, dials::alpha(night, 0.72));
        foot.setColorAt(1, dials::alpha(night, 0.92));
        p.fillPath(shape, theme::richGraphics() ? QBrush(foot) : QBrush(dials::alpha(night, 0.60)));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(dials::alpha(near > 0.5 ? cream : QColor(Qt::white), near > 0.5 ? 0.92 : c.row == over_ ? 0.55 : 0.22), near > 0.5 ? 2.5 : 1));
        p.drawRoundedRect(box.adjusted(0.7, 0.7, -0.7, -0.7), radius, radius);
        if (hasFocus() && near > 0.5) {
            p.setPen(QPen(dials::token(theme::ACCENT), 1.5));
            p.drawRoundedRect(box.adjusted(4, 4, -4, -4), radius - 4, radius - 4);
        }

        const int px = std::max(26, int(box.height() * 0.38));
        const double dpr = p.device()->devicePixelRatioF();
        const QColor ink = qGray(tone.rgb()) < 90 ? cream : QColor(0x22, 0x1a, 0x18), detail = qGray(tone.rgb()) < 90 ? night : cream;
        p.drawImage(QRectF(box.center().x() - px / 2.0, box.top() + box.height() * 0.15, px, px),
                    sceneicons::sceneGlyph(it->data(IconRole).toString(), int(px * dpr), ink, detail));

        const int badges = it->data(BadgeRole).toInt();
        if (badges & sceneicons::Locked) {
            const QRectF spot(box.right() - radius - 14, box.top() + 11, 15, 15);
            glyphs::paint(p, spot, QStringLiteral("lock"), ink);
        }
        const auto t = [](const char *s) { return QCoreApplication::translate("ScenesTab", s); };
        QString under;
        if (near > 0.5 && !note_.isEmpty()) under = note_;
        else if (it->data(ColorRole).toInt() == 1) under = t("Active now");
        else if (badges & sceneicons::Ac) under = t("On AC");
        else if (badges & sceneicons::Battery) under = t("On battery");
        else if (near > 0.5) under = it->data(SummaryRole).toString();
        QFont name = font(), small = font();
        if (!theme::displayFamily().isEmpty()) name.setFamily(theme::displayFamily());
        name.setPixelSize(std::max(12, int(box.height() * (near > 0.5 ? 0.108 : 0.098))));
        name.setWeight(QFont::DemiBold);
        small.setPixelSize(std::max(11, int(box.height() * 0.066)));
        const QRectF words = box.adjusted(10, 0, -10, 0);
        const double line = QFontMetricsF(name).height(), sub = QFontMetricsF(small).height();
        // Name and remark keep their places from card to card, whether there is a remark or not.
        const double base = box.top() + box.height() * 0.93 - sub;
        p.setPen(cream);
        p.setFont(name);
        p.drawText(QRectF(words.left(), base - line, words.width(), line), Qt::AlignCenter, QFontMetrics(name).elidedText(it->text(), Qt::ElideRight, int(words.width())));
        if (!under.isEmpty()) {
            p.setPen(dials::alpha(cream, 0.86));
            p.setFont(small);
            p.drawText(QRectF(words.left(), base, words.width(), sub), Qt::AlignCenter, QFontMetrics(small).elidedText(under, Qt::ElideRight, int(words.width())));
        }
        p.restore();
    }

    QVariantAnimation glide_;
    double shift_ = 0;
    QString note_;
    QPoint from_, at_;
    int pressed_ = -1, over_ = -1, wheel_ = 0;
    bool dragging_ = false;
};

}  // namespace sceneflow
