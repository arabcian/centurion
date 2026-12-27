#pragma once
// Small painted charts for Health: the capacity line and the per-scene draw bars (Battery use), and the kernel
// events per day (Monitor). QPainter only, in the theme colours; they hold what they are given and nothing else.
#include <QColor>
#include <QHash>
#include <QMap>
#include <QPair>
#include <QStringList>
#include <QVector>
#include <QWidget>
#include <optional>

// Shared frozen presentation data; export fields from numericFrom onward must
// be numeric or empty, preceding text fields are spreadsheet-safe escaped.
namespace chartdata {
void table(QWidget *parent,const QStringList &headers,const QList<QStringList> &rows);
void exportRows(QWidget *parent,const QString &header,const QList<QStringList> &rows,int numericFrom);
}

/// Line over x (any increasing number, e.g. a day number); `label` is the hover text, and the first and last
/// labels are printed under the axis.
class LineChart : public QWidget {
public:
    struct Point { double x; double y; QString label; bool breakBefore = false; QString detail = {}; // detail: hover only
                   double spread = 0; };  ///< Experimental: a soft band of ± this around the line
    /// A value drawn as steps behind the samples, on the same axes: a limit beside what was measured.
    /// Experimental: `stepped` off draws a line from sample to sample; one with a `name` stands in the legend, in the
    /// reading under the pointer and in the exported table.
    struct Reference { QVector<Point> points; const char *color; Qt::PenStyle style = Qt::SolidLine; bool stepped = true; QString name = {}; };
    explicit LineChart(QWidget *parent = nullptr);
    // Optional CSV column name identifies a chart-specific display unit (default schema unchanged).
    void setPoints(const QVector<Point> &points, const QString &yUnit,
                   const QString &csvYColumn = QStringLiteral("y"));
    /// Call before setPoints(). Without samples nothing is drawn.
    void setReferences(const QVector<Reference> &references) { references_ = references; }
    /// Experimental: the colour of the line, `&theme::INFO` for one that follows the palette.
    void setAccent(const char *const *colour) { accent_ = colour; update(); }
    /// Experimental: the line's own name in the legend, beside named references.
    void setLineName(const QString &name) { name_ = name; update(); }
    /// Experimental: an axis that starts at zero, for amounts; and an end where the record broke off.
    void setFromZero(bool on) { fromZero_ = on; update(); }
    void setStopped(bool on) { stopped_ = on; update(); }
    /// Experimental: said where there is no sample yet.
    void setEmptyText(const QString &text) { emptyText_ = text; update(); }
    /// A view-only half-open sample range; invalid requests are clamped.
    void setViewRange(qsizetype begin, qsizetype end);
    QPair<qsizetype,qsizetype> viewRange() const { return {begin_,end_}; }
    void resetView() { setViewRange(0,points_.size()); }

protected:
    void paintEvent(QPaintEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    QSize minimumSizeHint() const override { return {240, 120}; }

private:
    QVector<Point> points_;
    QVector<Reference> references_;
    QVector<QPointF> plotted_;
    QVector<qsizetype> plottedIndices_;
    qsizetype begin_ = 0, end_ = 0;
    int hover_ = -1;
    qsizetype keyboardSample_ = -1;
    QString unit_;
    QString csvYColumn_ = QStringLiteral("y");
    const char *const *accent_;
    QString name_, emptyText_;
    bool fromZero_ = false, stopped_ = false;
    void updateAccessibleDescription();
    void paintReadout(QPainter &p, const QRectF &line, const QString &unit) const;
    double paintLegend(QPainter &p, const QRectF &line) const;
};

/// One horizontal bar per row, scaled to the largest value; `text` is printed after the bar.
class BarChart : public QWidget {
public:
    struct Bar { QString label; double value; QString text; QString tip = {}; };
    explicit BarChart(QWidget *parent = nullptr);
    void setBars(const QVector<Bar> &bars);
    /// Experimental: a short list inside a card. Names stand at the left edge and nothing counts the rows while all show.
    /// The name column is at least `names` wide, so the bars of two lists start at one place.
    void setInCard(const char *const *colour, int names = 0) { card_ = colour; names_ = names; refreshView(); }
    static int rowHeight(const QFontMetrics &fm);
    void setViewRange(qsizetype begin, qsizetype end);
    QPair<qsizetype, qsizetype> viewRange() const { return {begin_, end_}; }
protected:
    void paintEvent(QPaintEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void changeEvent(QEvent *e) override;
    bool event(QEvent *e) override;
private:
    QVector<Bar> bars_;
    int names_ = 0;
    qsizetype begin_ = 0, end_ = 0;
    double minV_ = 0, maxV_ = 0;
    const char *const *card_ = nullptr;
    QString rangeLabel() const;
    void refreshView();
};

/// One column per day, stacked by event kind. A click reports the day; `setSelected` outlines it.
class DayBars : public QWidget {
    Q_OBJECT
public:
    struct Day { QString date; QMap<QString, int> kinds; };  // date "yyyy-MM-dd", oldest first
    explicit DayBars(QWidget *parent = nullptr);
    void setDays(const QVector<Day> &days);
    void setSelected(const QString &date);
    void setViewRange(qsizetype begin, qsizetype end);
    QPair<qsizetype,qsizetype> viewRange() const {return {begin_,end_};}
    /// The segment colour of an event kind (the same kind has the same colour everywhere).
    static QColor colorOf(const QString &kind);
    /// Experimental: the colours of the kinds this chart has, for a chart with a legend of its own.
    void setColours(const QMap<QString, const char *const *> &colours) { colours_ = colours; update(); }

Q_SIGNALS:
    void dayClicked(const QString &date);

protected:
    void paintEvent(QPaintEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    QSize minimumSizeHint() const override { return {240, 90}; }

private:
    QRectF plotRect() const;
    int columnAt(const QPointF &p) const;
    void updateAccessibleRange();

    QMap<QString, const char *const *> colours_;
    QVector<Day> days_;
    qint64 maxTotal_ = 1;
    qsizetype begin_=0,end_=0;
    QString selected_;
};

/// One posterior interval per value; a zero-centred axis gives a common scale.
/// Callers paginate and supply only finite, ordered estimates.
class ForestChart : public QWidget {
public:
    struct Estimate { QString label; double mean; double lo; double hi;
                      std::optional<double> measured = {}; };  ///< Experimental: what came out, a mark on the row
    explicit ForestChart(QWidget *parent = nullptr);
    void setEstimates(const QVector<Estimate> &rows,double sharedScale=0.0);
    /// Experimental: log ratios are written as percentages.
    void setLogRatio(bool on) { logRatio_=on; update(); }
    /// Experimental: said in place of the rows when there are none.
    void setEmptyText(const QString &text) { emptyText_=text; update(); }
    /// Experimental: the half axis that keeps typical rows readable; one very wide interval runs off the edge instead.
    static double readableScale(const QVector<Estimate> &rows);
protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *e) override;
    void changeEvent(QEvent *e) override;
    QSize minimumSizeHint() const override;
private:
    int rowHeight() const;
    void paintStudio(QPainter &p) const;
    QVector<Estimate> rows_;
    double scale_=1.0;
    bool logRatio_=false;
    QString emptyText_;
    int hover_=-1;
};
