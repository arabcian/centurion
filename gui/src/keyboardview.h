#pragma once
// The drawing of the per-key keyboard on the Lighting tab: the keys in their colors, and which of them are selected.
#include "canvasviewport.h"
#include "kblayout.h"
#include "keylight.h"
#include "lighting.h"

#include <QHash>
#include <QPainterPath>
#include <QSet>
#include <QWidget>

class KeyboardView : public QWidget {
    Q_OBJECT
public:
    explicit KeyboardView(QWidget *parent = nullptr);
    void setKeyMap(const lighting::KeyMap &m);
    /// Colour per keycode (missing = dark); `animated` keys get a marker.
    void setPreview(const QHash<int, QColor> &colors, const QSet<int> &animated);
    const QSet<int> &selection() const { return sel_; }
    void setSelection(const QSet<int> &s);
    /// Where each key is drawn (its centre), 0..1 across and down the keyboard.
    QHash<int, QPointF> positions() const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    bool hasHeightForWidth() const override;
    int heightForWidth(int w) const override;
    void zoomView(double factor);
    void resetView();

Q_SIGNALS:
    void selectionChanged();

protected:
    void changeEvent(QEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    struct Cell { int code; QRectF rect; bool bar; QString label; QPainterPath shape; QRectF foot; };
    void layoutCells();
    void updateToolTip();
    void layoutMatrix();
    void layoutPhysical();
    double inset() const;        // the case around the keys (Experimental)
    void layBoard();
    void paintStudio(QPainter &p, const QRegion &dirty);
    QRectF physBounds() const;  // key units, perimeter included
    int codeAt(const QPointF &p) const;
    void touch(int code);

    lighting::KeyMap map_;
    QList<kblayout::Key> phys_;      // empty → draw the controller matrix
    QHash<int, QString> legends_;
    QList<Cell> cells_;
    keylight::Board board_;          // the drawing of the cells (Experimental)
    QHash<int, QColor> colors_;
    QSet<int> animated_, sel_;
    canvasviewport::View viewport_;
    QPointF panStart_, dragFrom_;
    bool panning_=false;
    bool dragging_ = false, dragAdd_ = true;
    int lastCode_ = 0;
    int cursor_ = 0;  // the key the arrow keys chose, 0 = none
};
