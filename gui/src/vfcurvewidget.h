#pragma once
// V/F curve plot + editor, drawn with QPainter (no QtCharts dependency).
// Replaces VFCurveWidget(QChartView) from nvcurve_gui.py.
//
// The widget only *displays* points and reports user intent; the owning
// tab keeps the offset model and pushes recomputed points back. That keeps
// every edit path (drag, group drag, arrow keys, spin box) going through
// one place, unlike the Python widget where arrow-key edits changed only
// the plotted points and were lost on the next recompute.
#include <QEvent>
#include <QPointF>
#include <QPixmap>
#include <QFont>
#include <QSet>
#include <QVector>
#include <QWidget>

class VfCurveWidget : public QWidget {
    Q_OBJECT
    friend struct VfCurveWidgetTestAccess;  // gui/tests/gpucurve_test.cpp
public:
    explicit VfCurveWidget(QWidget *parent = nullptr);

    /// x = mV, y = MHz. Keeps the selection if the point count is unchanged.
    void setPoints(const QVector<QPointF> &pts);
    const QVector<QPointF> &points() const { return pts_; }
    const QSet<int> &selection() const { return sel_; }
    int current() const { return cur_; }
    /// Read-only validator markers; independent of editor selection and undo.
    void setInvalidPoints(const QSet<int> &indices);

    void setAnalysis(bool enabled) { analysis_ = enabled; update(); }
    /// Measured or inferred live points independent of draft edits and selection.
    void setLivePoints(const QVector<QPointF> &points);
    /// Brings the live marks into view once if the zoomed graph does not show them. Zoom and pan stay alone after that.
    void revealLive();
    /// Offsets the owner accepts: a dragged point stops there instead of jumping back on release.
    void setOffsetRange(int lowestMhz, int highestMhz) { lowest_ = lowestMhz; highest_ = highestMhz; }
    void select(const QSet<int> &points, int current);
    /// Off: the graph can still be looked at (zoom, pan, selection, point notes), but no point moves.
    void setEditable(bool on) { if (on == editable_) return; editable_ = on; if (!on) cancelDrag(); }
    /// Ends a drag that cannot finish. A single point goes back to where it stood: its move was only a preview.
    void cancelDrag();
    /// Full view of the curve; also resets zoom and pan.
    void fitAxes();
    void setReferenceCurves(const QVector<QPointF> &base, const QVector<QPointF> &readback);
    void setReferenceVisibility(bool base, bool readback);

    // ── zoom / pan (voltage axis; frequency auto-fits to what is visible) ──
    static constexpr double MAX_ZOOM = 12.0;
    double zoom() const { return zoom_; }
    /// 0 = left edge of the curve, 1 = right edge (meaningless at zoom 1).
    double pan() const { return pan_; }
    void setZoom(double z);
    void setPan(double p);
    /// Zooms keeping voltage `anchorMv` under the same pixel.
    void zoomAt(double factor, double anchorMv);

    /// Core cap compensation overlay. Reference = the selected point's frequency
    /// (the current point), else `capMhz` (0 = off). The overlay shows the band
    /// ref … ref+comp and the curve stretch the compensation lets the GPU climb:
    /// up to the lowest-voltage point that reaches ref+comp.
    void setCapComp(int capMhz, int compMhz);

public Q_SLOTS:
    void selectAll();
    void clearSelection();

Q_SIGNALS:
    void selectionChanged();
    /// Zoom or pan changed (wheel, keys, or setZoom/setPan).
    void viewChanged();
    /// Single point dragged to `freqMhz` (emitted on release).
    void pointEdited(int index, int freqMhz);
    /// Whole selection shifted by `deltaMhz` (arrow keys).
    void selectionShifted(int deltaMhz);
    /// The selected points stand `totalMhz` from where they were at the press; `first` is the first step of a drag.
    void curveDragged(int totalMhz, bool first);

protected:
    void changeEvent(QEvent *e) override { if (e->type() == QEvent::EnabledChange && !isEnabled()) cancelDrag(); QWidget::changeEvent(e); }
    void hideEvent(QHideEvent *e) override { cancelDrag(); background_ = QPixmap(); QWidget::hideEvent(e); }
    bool event(QEvent *) override;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;

private:
    QPixmap background_;
    quint64 revision_ = 0;
    QFont cachedFont_;
    void paintBubble(QPainter &p, const QRectF &r);
    void paintBackground(QPainter &p);
    struct Scale { QList<std::pair<QRectF, QString>> numbers, tags; };
    Scale scale() const;
    QString anomaly(int i) const;
    QStringList pointNotes(int i) const;
    QRectF plotRect() const;
    QPointF toPixel(QPointF v, const QRectF &area) const;
    QPointF toValue(QPointF px) const;
    int hitTest(QPointF px) const;
    void applyView();
    bool dragging() const { return dragIndex_ >= 0 || groupDrag_ || band_; }
    bool liveInView(const QVector<QPointF> &points) const;

    QVector<QPointF> pts_, baseRef_, readRef_;
    bool analysis_ = false;
    bool editable_ = true;
    bool showBase_ = true, showRead_ = true;
    QSet<int> sel_, invalidPoints_;
    QVector<QPointF> live_;
    int cur_ = 0;
    double xMin_ = 600, xMax_ = 1200, yMin_ = 0, yMax_ = 3000;
    double fullX0_ = 600, fullX1_ = 1200, fullY1_ = 3000;
    double zoom_ = 1.0, pan_ = 0.5;
    int dragIndex_ = -1;
    int hover_ = -1;  // point under the cursor (no button held)
    bool groupDrag_ = false;
    int groupApplied_ = 0;
    QPointF pressAt_;
    bool moved_ = false;      // the press has become a drag
    bool revealLive_ = false;
    int lowest_ = -100000, highest_ = 100000;
    double dragFreq_ = 0, dragStart_ = 0;
    int anchor_ = 0;          // Shift+click range start (last plain / Ctrl click)
    bool band_ = false;       // Ctrl/Shift + drag on empty space: rubber-band selection
    QPointF bandStart_, bandEnd_;
    QSet<int> bandBase_;      // selection before the band (the band adds to it)
    int capMhz_ = 0, compMhz_ = 0;
    /// ref frequency, first point at ref, point reached at ref+comp; false = no overlay.
    bool compSpan(double *ref, int *from, int *to) const;
};
