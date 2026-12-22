#pragma once
// The LampArray keyboard as keycaps: one cap per key, placed and sized from the lamp positions the live
// stream reports, with legends from the HID key usage under each lamp. It fills the space it is given
// (Ctrl+wheel zooms in, middle drag pans, double click fits it again), paints each key in the colour its
// lamps get, and draws marks over keys (outlines, numbers) for the page that owns it. Clicks and drags
// over keys are reported; what they do is up to the owner.
#include "canvasviewport.h"
#include "lightingframes.h"
#include <QColor>
#include <QHash>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QWidget>
#include <optional>

namespace lampcanvas {

/// Key ids: the HID usage, plus (rank << 8) when the same usage is reported at more than one place
/// (rank counts those places top to bottom, left to right). Lamps with the same usage at the same
/// place are one key. Lamps off the keys (usage 0) get id 0. Saved key choices use these ids.
QVector<int> keyIds(const lighting::LampLayout &layout);
/// The ids of the two light strips, each chosen as a whole. No key has them: their usage part is 0.
inline constexpr int RearStrip = 0x100, FrontStrip = 0x200;
/// The colour that tells indicator `index` apart from its neighbours (outlines, badges, swatches).
QColor identity(int index);
/// A short legend for a HID keyboard usage on a US keyboard ("Esc", "F5", "Q", "Num").
QString legend(int usage);
/// The same for the user's keyboard layout, where a legend depends on it (letters, digits, punctuation).
QHash<int, QString> localLegends();

struct Key {
    int id = 0, usage = 0;
    QVector<int> lamps;
    QRectF rect;  // in key layout units: x scaled by the aspect, the keyboard is 1 high
};
/// One cap per key id. A cap reaches half way to its neighbours in the row (and to the edge of the
/// keyboard at the ends of a row), and half way to the keys above and below it, so wide keys (space,
/// shifts) and tall keys (numpad Enter, +) come out about the size they are.
QList<Key> keys(const lighting::LampLayout &layout);
/// The lamps off the keys (the light strips) as thin bars at their places; empty when no lamp is on a key.
/// Lamps of the rear and the front strip carry its id, others id 0.
QList<Key> strips(const lighting::LampLayout &layout, const QList<Key> &keys);

} // namespace lampcanvas

class LampCanvas : public QWidget {
    Q_OBJECT
public:
    struct Mark {
        QColor color;
        QString badge;  // drawn in the cap's top left corner
        bool strong = false;
    };

    explicit LampCanvas(QWidget *parent = nullptr);
    void setLampLayout(const lighting::LampLayout &layout);
    bool hasLayout() const { return !keys_.isEmpty(); }
    const QList<lampcanvas::Key> &keyCaps() const { return keys_; }
    /// The colour of each lamp (index = lamp); keys without a colour are drawn as unlit caps.
    void setColors(const QVector<QRgb> &colors);
    /// Outlines and badges by key id.
    void setMarks(const QHash<int, Mark> &marks);
    /// Shown in the middle while no layout is known.
    void setPlaceholder(const QString &text);
    void setInteractive(bool on);
    void zoomBy(double factor);
    void fit();

    QSize sizeHint() const override { return {720, 280}; }
    QSize minimumSizeHint() const override { return {360, 150}; }

Q_SIGNALS:
    /// The mouse went down on a key (left button), or Space was pressed on the key the arrow keys chose.
    void keyPressed(int id);
    /// A drag that began on a key moved onto another one.
    void keyDragged(int id);

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void leaveEvent(QEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    QRectF deck() const;  // the keyboard's area in widget pixels before zooming
    QRectF place(const QRectF &units) const;
    int keyAt(const QPointF &p) const;
    QString label(int usage) const;
    /// The colour of a cap or bar: the average of its lamps, none while they have no colour.
    std::optional<QColor> color(const lampcanvas::Key &k) const;

    lighting::LampLayout layout_;
    QList<lampcanvas::Key> keys_, strips_;
    QList<lampcanvas::Key> targets_;  // what can be picked: the keys, then each light strip as one
    QHash<int, QString> legends_;
    QRectF bounds_;
    QVector<QRgb> colors_;
    QHash<int, Mark> marks_;
    QString placeholder_;
    canvasviewport::View view_;
    QPointF panFrom_, dragFrom_;
    int hover_ = 0, dragLast_ = 0;
    bool interactive_ = false, dragging_ = false, panning_ = false;
};
