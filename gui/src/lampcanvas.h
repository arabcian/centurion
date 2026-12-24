#pragma once
// The LampArray keyboard as keycaps: one cap per key, with legends from the HID key usage under each lamp. A
// keyboard kblayout knows is drawn with its real key positions, as in the profile editor; any other is placed and
// sized from the lamp positions the live stream reports. It fills the space it is given
// (Ctrl+wheel zooms in, middle drag pans, double click fits it again), paints each key in the colour its
// lamps get, and draws marks over keys (outlines, numbers) for the page that owns it. Clicks and drags
// over keys are reported; what they do is up to the owner.
#include "canvasviewport.h"
#include "keylight.h"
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
/// The ids of the two light strips as a whole. No key has them: their usage part is 0.
inline constexpr int RearStrip = 0x100, FrontStrip = 0x200;
/// The lights one can tell apart in each strip (the Spectrum controller has a code for each): the lamp array reports
/// several lamps per light. Lights are numbered from the left and picked one by one.
inline constexpr int RearLights = 18, FrontLights = 6;
constexpr int lightsOf(int strip) { return strip == RearStrip ? RearLights : strip == FrontStrip ? FrontLights : 0; }
constexpr int lightId(int strip, int index) { return strip | (index + 1) << 16; }
/// The strip a light's id belongs to, 0 for any other id.
constexpr int stripOf(int id) {
    const int strip = id & 0xffff, index = (id >> 16) - 1;
    return id > 0 && index >= 0 && index < lightsOf(strip) ? strip : 0;
}
/// The ids of a strip's lights, left to right.
QList<int> lightIds(int strip);
/// The colour that tells indicator `index` apart from its neighbours (outlines, badges, swatches).
QColor identity(int index);
/// A short legend for a HID keyboard usage on a US keyboard ("Esc", "F5", "Q", "Num").
QString legend(int usage);
/// The same for the user's keyboard layout, where a legend depends on it (letters, digits, punctuation).
QHash<int, QString> localLegends();

struct Key {
    int id = 0, usage = 0;
    QVector<int> lamps;
    QRectF rect;  // any unit, the same across and down
    QRectF foot{};  // the lower part of an ISO Enter
    QRectF bounds() const { return rect | foot; }
};
/// One cap per key id. A cap reaches half way to its neighbours in the row (and to the edge of the
/// keyboard at the ends of a row), and half way to the keys above and below it, so wide keys (space,
/// shifts) and tall keys (numpad Enter, +) come out about the size they are.
QList<Key> keys(const lighting::LampLayout &layout);
/// The lamps off the keys as thin bars; empty when no lamp is on a key. With known strips there is one bar per light,
/// as wide as the keyboard together, and one for lamps in neither strip (the lid logo, id 0); without, one per lamp.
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
    void resizeEvent(QResizeEvent *e) override;
    void changeEvent(QEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    QRectF deck() const;  // the keyboard's area in widget pixels before zooming
    QRectF place(const QRectF &units) const;
    int keyAt(const QPointF &p) const;
    QString label(int usage) const;
    /// Experimental: the drawing shared with the profile editor. Its caps are the keys, then the known strip lights.
    void layBoard();
    void paintStudio(QPainter &p, const QRegion &dirty);
    qsizetype boardCaps() const { return keys_.size() + (layout_.roles.isEmpty() ? 0 : strips_.size()); }
    const lampcanvas::Key &boardKey(qsizetype i) const { return i < keys_.size() ? keys_[i] : strips_[i - keys_.size()]; }
    /// The colour of a cap or bar: the average of its lamps, none while they have no colour.
    std::optional<QColor> color(const lampcanvas::Key &k) const;

    lighting::LampLayout layout_;
    QList<lampcanvas::Key> keys_, strips_;
    QList<lampcanvas::Key> targets_;  // what can be picked: the keys, then the lights of the strips
    QHash<int, QString> legends_;
    QRectF bounds_;
    QRectF frame_;  // the case of a known keyboard, in the units of the keys
    keylight::Board board_;
    QVector<QRgb> colors_;
    QHash<int, Mark> marks_;
    QString placeholder_;
    canvasviewport::View view_;
    QPointF panFrom_, dragFrom_;
    int hover_ = 0, dragLast_ = 0;
    bool interactive_ = false, dragging_ = false, panning_ = false;
};
