#include "charts.h"
#include "dither.h"
#include "chartaxis.h"
#include <QAbstractTableModel>
#include <QVariant>
#include <utility>
#include <QDialog>
#include <QDialogButtonBox>
#include <QProgressBar>
#include <QTableView>
#include <QTimer>
#include <QHeaderView>
#include <QVBoxLayout>
#include "theme.h"

#include <QCoreApplication>
#include <QContextMenuEvent>
#include <QFileDialog>
#include <QMenu>
#include <QMessageBox>
#include <QSaveFile>
#include <QTextStream>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QHelpEvent>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>
#include <QToolTip>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iterator>

namespace {

int barRowHeight(const QFontMetrics &fm) { return std::max(20, fm.height() + 8); }

QColor colorFrom(const char *hex) { return QColor(hex); }
QColor faded(QColor colour, double alpha) { colour.setAlphaF(float(alpha)); return colour; }

/// Adds the samples from `first` to the path as a curve that never overshoots them (monotone cubic).
void addSmooth(QPainterPath &path, const QVector<QPointF> &at, qsizetype first, qsizetype last) {
    path.moveTo(at.at(first));
    const auto slope = [&at](qsizetype i) {
        const double dx = at.at(i + 1).x() - at.at(i).x();
        return dx > 0 ? (at.at(i + 1).y() - at.at(i).y()) / dx : 0.0;
    };
    const auto tangent = [&](qsizetype i) {
        if (i == first) return slope(i);
        if (i == last) return slope(i - 1);
        const double a = slope(i - 1), b = slope(i);
        return a * b <= 0 ? 0.0 : 2 * a * b / (a + b);
    };
    for (qsizetype i = first; i < last; ++i) {
        const double third = (at.at(i + 1).x() - at.at(i).x()) / 3;
        if (third <= 1) { path.lineTo(at.at(i + 1)); continue; }  // too dense to show a bend
        path.cubicTo(at.at(i) + QPointF(third, third * tangent(i)), at.at(i + 1) - QPointF(third, third * tangent(i + 1)), at.at(i + 1));
    }
}

template<typename Items, typename Predicate>
qsizetype uniqueIndex(const Items &items, Predicate matches) {
    qsizetype found = -1;
    for (qsizetype i = 0; i < items.size(); ++i) {
        if (!matches(items.at(i))) continue;
        if (found >= 0) return -1;
        found = i;
    }
    return found;
}

// The model shares the frozen samples and exposes only the selected range.
class SampleModel final : public QAbstractTableModel {
public:
    SampleModel(const QVector<LineChart::Point> &points, qsizetype first, qsizetype last,
                const QString &unit, QObject *parent)
        : QAbstractTableModel(parent), points_(points), unit_(unit), first_(first), count_(last - first) {}
    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : int(count_); }
    int columnCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : 4; }
    QVariant data(const QModelIndex &i, int role) const override {
        if (!i.isValid() || i.row()<0 || i.row()>=count_ || role!=Qt::DisplayRole) return {};
        const auto &p=points_.at(first_ + i.row());
        switch(i.column()) {
        case 0: return p.label;
        case 1: return QString::number(p.x,'g',17);
        case 2: return QString::number(p.y,'g',17);
        case 3: return p.breakBefore ? QCoreApplication::translate("LineChart", "Gap before sample") : QString();
        default: return {};
        }
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation!=Qt::Horizontal || role!=Qt::DisplayRole) return QAbstractTableModel::headerData(section,orientation,role);
        switch(section) {
        case 0: return QCoreApplication::translate("LineChart", "Sample");
        case 1: return QStringLiteral("X");
        case 2: return QStringLiteral("Y (%1)").arg(unit_);
        case 3: return QCoreApplication::translate("LineChart", "Continuity");
        default: return {};
        }
    }
private:
    QVector<LineChart::Point> points_;
    QString unit_;
    qsizetype first_;
    qsizetype count_;
};

class ChartTableModel final : public QAbstractTableModel {
public:
    ChartTableModel(const QStringList &headers, const QList<QStringList> &rows, QObject *parent)
        : QAbstractTableModel(parent), headers_(headers), rows_(rows), columns_(int(headers.size())) {
        for (const auto &row : std::as_const(rows_)) columns_ = std::max(columns_, int(row.size()));
    }
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(rows_.size()); }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : columns_; }
    QVariant data(const QModelIndex &index, int role) const override {
        if (role != Qt::DisplayRole || !checkIndex(index, CheckIndexOption::IndexIsValid)) return {};
        return rows_.at(index.row()).value(index.column());
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < headers_.size())
            return headers_.at(section);
        return QAbstractTableModel::headerData(section, orientation, role);
    }
private:
    QStringList headers_;
    QList<QStringList> rows_;
    int columns_;
};

// Text fields from a log are never emitted as executable spreadsheet formulas.
QString csvText(QString value) {
    value.prepend(QLatin1Char('\''));
    value.replace(QLatin1Char('"'),QStringLiteral("\"\""));
    return QLatin1Char('"')+value+QLatin1Char('"');
}

void writeCsv(QWidget *parent, const QString &title, const QString &header, qsizetype count,
              const std::function<void(QTextStream &, qsizetype)> &writeRow) {
    const QString path = QFileDialog::getSaveFileName(parent, title, {}, QCoreApplication::translate("ChartData", "CSV (*.csv)"));
    if (path.isEmpty()) return;
    QSaveFile file(path);
    const auto reportError = [&] {
        QMessageBox::warning(parent, QCoreApplication::translate("ChartData", "Export failed"), file.errorString());
    };
    if (!file.open(QIODevice::WriteOnly)) { reportError(); return; }
    QTextStream out(&file);
    out.setRealNumberPrecision(17);
    out << header << '\n';
    qsizetype index = 0;
    constexpr qsizetype batchSize = 4096;
    const auto writeBatch = [&] {
        const auto stop = index + std::min(batchSize, count - index);
        for (; index < stop && out.status() == QTextStream::Ok; ++index) writeRow(out, index);
    };
    if (count <= batchSize) {
        writeBatch();
    } else {
        QDialog progress(parent);
        progress.setObjectName(QStringLiteral("chartExportProgress"));
        progress.setWindowTitle(title);
        progress.setMinimumWidth(320);
        auto *layout = new QVBoxLayout(&progress);
        auto *bar = new QProgressBar;
        bar->setRange(0, 1000);
        bar->setValue(0);
        layout->addWidget(bar);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        layout->addWidget(buttons);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &progress, &QDialog::reject);
        QTimer timer;
        QObject::connect(&timer, &QTimer::timeout, &progress, [&] {
            writeBatch();
            bar->setValue(int(1000.0 * double(index) / double(count)));
            if (index == count || out.status() != QTextStream::Ok) {
                timer.stop();
                progress.accept();
            }
        });
        timer.start(0);
        if (progress.exec() != QDialog::Accepted) return;
    }
    out.flush();
    if (out.status() != QTextStream::Ok || !file.commit()) reportError();
}

void writeTextFields(QTextStream &out, const QStringList &row, int numericFrom) {
    for (qsizetype i = 0; i < row.size(); ++i) {
        if (i) out << ',';
        out << (i < numericFrom ? csvText(row.at(i)) : row.at(i));
    }
    out << '\n';
}
} // namespace

namespace chartdata {
void table(QWidget *parent,const QStringList &headers,const QList<QStringList> &rows) {
    QDialog d(parent); d.setObjectName(QStringLiteral("chartData"));d.setWindowTitle(QCoreApplication::translate("ChartData","Chart data"));d.resize(720,480);
    auto *layout=new QVBoxLayout(&d);auto *view=new QTableView;
    view->setModel(new ChartTableModel(headers, rows, view));
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);view->horizontalHeader()->setStretchLastSection(true);layout->addWidget(view);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);QObject::connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);layout->addWidget(buttons);d.exec();
}
void exportRows(QWidget *parent,const QString &header,const QList<QStringList> &rows,int numericFrom) {
    writeCsv(parent, QCoreApplication::translate("ChartData", "Export chart data"), header, rows.size(),
             [&](QTextStream &out, qsizetype i) { writeTextFields(out, rows.at(i), numericFrom); });
}

} // namespace chartdata

// ── LineChart ────────────────────────────────────────────────────────────────

LineChart::LineChart(QWidget *parent) : QWidget(parent), accent_(&theme::ACCENT) { setAccessibleName(QCoreApplication::translate("LineChart", "Line chart")); setMouseTracking(true); setFocusPolicy(Qt::StrongFocus); }

void LineChart::setPoints(const QVector<Point> &points, const QString &yUnit, const QString &csvYColumn) {
    csvYColumn_ = csvYColumn;
    const auto matchingIndex = [](const QVector<Point> &samples, const Point &target) {
        return uniqueIndex(samples, [&](const Point &p) { return p.x == target.x && p.label == target.label; });
    };
    const bool sameUnit = yUnit == unit_;
    const bool narrowed = sameUnit && begin_ < end_ && (begin_ > 0 || end_ < points_.size());
    const Point oldFirst = narrowed ? points_.at(begin_) : Point{};
    const Point oldLast = narrowed ? points_.at(end_ - 1) : Point{};
    const bool stableRange = narrowed && matchingIndex(points_, oldFirst) == begin_
        && matchingIndex(points_, oldLast) == end_ - 1;
    Point oldSelection{};
    bool stableSelection = false;
    if (keyboardSample_ >= 0) {
        oldSelection = points_.at(keyboardSample_);
        stableSelection = sameUnit && matchingIndex(points_, oldSelection) == keyboardSample_;
        QToolTip::hideText();
    }
    const auto finite = [](const Point &p) { return std::isfinite(p.x) && std::isfinite(p.y); };
    const auto invalid = std::find_if_not(points.cbegin(), points.cend(), finite);
    if (invalid == points.cend()) {
        points_ = points;
    } else {
        points_ = points.mid(0, invalid - points.cbegin());
        bool gap = true;
        for (auto it = invalid + 1; it != points.cend(); ++it) {
            if (!finite(*it)) { gap = true; continue; }
            auto copy = *it;
            copy.breakBefore |= gap;
            points_.append(std::move(copy));
            gap = false;
        }
    }
    unit_ = yUnit;
    keyboardSample_ = stableSelection ? matchingIndex(points_, oldSelection) : -1;
    if (stableRange) {
        const auto first = matchingIndex(points_, oldFirst);
        const auto last = matchingIndex(points_, oldLast);
        if (first >= 0 && last >= first) {
            setViewRange(first, last + 1);
            return;
        }
    }
    resetView();
}

void LineChart::updateAccessibleDescription() {
    if (begin_ >= end_) {
        setAccessibleDescription(QCoreApplication::translate("LineChart", "No recorded samples."));
        return;
    }
    QString description = QCoreApplication::translate("LineChart", "%1 points, %2 to %3; last value %4 %5")
        .arg(end_ - begin_).arg(points_.at(begin_).label, points_.at(end_ - 1).label).arg(points_.at(end_ - 1).y).arg(unit_);
    if (keyboardSample_ >= begin_ && keyboardSample_ < end_) {
        const auto &sample = points_.at(keyboardSample_);
        description += QStringLiteral(" · ") + QCoreApplication::translate("LineChart", "Selected sample %1 of %2: %3, %4 %5")
            .arg(keyboardSample_ + 1).arg(points_.size()).arg(sample.label).arg(sample.y).arg(unit_);
    }
    setAccessibleDescription(description);
}

void LineChart::setViewRange(qsizetype begin, qsizetype end) {
    begin_ = std::clamp(begin, qsizetype(0), points_.size());
    end_ = std::clamp(end, begin_, points_.size());
    if (begin_ == end_ && !points_.isEmpty()) { begin_ = std::min(begin_,points_.size()-1); end_ = begin_+1; }
    plotted_.clear();
    plottedIndices_.clear();
    hover_ = -1;
    if (keyboardSample_ >= 0 && (keyboardSample_ < begin_ || keyboardSample_ >= end_)) {
        QToolTip::hideText();
        keyboardSample_ = -1;
    }
    updateAccessibleDescription();
    update();
}

void LineChart::wheelEvent(QWheelEvent *e) {
    if (!(e->modifiers() & Qt::ControlModifier) || end_-begin_<1 || e->angleDelta().y()==0) { e->ignore(); return; }
    const qsizetype count=end_-begin_;
    const qsizetype target=e->angleDelta().y()>0 ? std::max(qsizetype(2),count*3/4) : std::min(points_.size(),count+std::max(qsizetype(1),count/3));
    const auto length=std::min(points_.size(),target);
    if (length == count) { e->accept(); return; }
    double fraction = 0.5;
    if (count > 1 && !plotted_.isEmpty()) {
        const auto nearest = std::min_element(plotted_.cbegin(), plotted_.cend(), [x = e->position().x()](const auto &a, const auto &b) {
            return std::abs(a.x() - x) < std::abs(b.x() - x);
        });
        const auto sample = plottedIndices_.at(nearest - plotted_.cbegin());
        fraction = double(sample - begin_) / double(count - 1);
    }
    const auto first=std::clamp(begin_+qsizetype(std::llround((count-length)*fraction)),qsizetype(0),points_.size()-length);
    setViewRange(first,first+length); e->accept();
}
void LineChart::keyPressEvent(QKeyEvent *e) {
    if (e->key()==Qt::Key_Home) { resetView(); e->accept(); return; }
    if (e->key() == Qt::Key_Escape && keyboardSample_ >= 0) {
        keyboardSample_ = -1;
        QToolTip::hideText();
        updateAccessibleDescription();
        update();
        e->accept();
        return;
    }
    if (begin_ < end_ && (e->key() == Qt::Key_Up || e->key() == Qt::Key_Down)) {
        const auto step = e->key() == Qt::Key_Up ? -1 : 1;
        if (keyboardSample_ < 0) {
            keyboardSample_ = hover_ >= 0 && hover_ < plottedIndices_.size() ? plottedIndices_.at(hover_) : begin_;
        } else {
            keyboardSample_ = std::clamp(keyboardSample_ + step, begin_, end_ - 1);
        }
        hover_ = -1;
        const auto &sample = points_.at(keyboardSample_);
        QToolTip::showText(mapToGlobal(QPoint(width() / 2, 0)),
                           QStringLiteral("%1: %2 %3").arg(sample.label.toHtmlEscaped()).arg(sample.y, 0, 'g', 10)
                               .arg(unit_.toHtmlEscaped()), this);
        updateAccessibleDescription();
        update();
        e->accept();
        return;
    }
    if (e->key()==Qt::Key_Left || e->key()==Qt::Key_Right) {
        const auto count=end_-begin_;
        const auto shift=std::max(qsizetype(1),count/5)*(e->key()==Qt::Key_Left?-1:1);
        const auto first=std::clamp(begin_+shift,qsizetype(0),points_.size()-count);
        setViewRange(first,first+count); e->accept(); return;
    }
    QWidget::keyPressEvent(e);
}

void LineChart::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    plotted_.clear(); plottedIndices_.clear();
    if (begin_ >= end_) {
        p.setPen(colorFrom(theme::MUTED));
        if (!emptyText_.isEmpty()) p.drawText(rect(), int(Qt::AlignCenter) | int(Qt::TextWordWrap), emptyText_);
        else p.drawText(rect(), Qt::AlignCenter, QCoreApplication::translate("LineChart", "No recorded samples."));
        return;
    }
    double x0 = points_.at(begin_).x, x1 = x0, y0 = points_.at(begin_).y, y1 = y0;
    for (qsizetype i=begin_; i<end_; ++i) {
        const auto &pt=points_.at(i);
        x0 = std::min(x0, pt.x); x1 = std::max(x1, pt.x);
        y0 = std::min(y0, pt.y); y1 = std::max(y1, pt.y);
        if (theme::experimentalEnabled() && std::isfinite(pt.spread) && pt.spread > 0) { y0 = std::min(y0, pt.y - pt.spread); y1 = std::max(y1, pt.y + pt.spread); }
    }
    const auto shown = [&](const Point &pt) { return pt.x >= x0 && pt.x <= x1 && std::isfinite(pt.y); };
    for (const auto &reference : std::as_const(references_))
        for (const auto &pt : reference.points) if (shown(pt)) { y0 = std::min(y0, pt.y); y1 = std::max(y1, pt.y); }
    const bool studio = theme::experimentalEnabled();
    if (studio && fromZero_) { y0 = std::min(0.0, y0); y1 = std::max(y1, y0 + 1e-3); }
    const QColor ink = colorFrom(studio ? *accent_ : theme::ACCENT);
    const auto xr = chartaxis::Range::make(x0,x1);
    auto yr = chartaxis::Range::make(y0,y1);
    if (!xr || !yr) return;
    const unsigned divisions = unsigned(std::clamp(height() / 60, 1, 4));
    const auto ticks = studio ? yr->roundTicks(divisions) : yr->ticks(divisions);
    if (studio && ticks.size() > 1) yr = chartaxis::Range::make(ticks.front(), ticks.back());  // marks at round values
    // "355 MHz", not "355MHz"; a unit that starts with its own space or sign stays as it is.
    const QString unit = studio && !unit_.isEmpty() && unit_.at(0).isLetter() ? QLatin1Char(' ') + unit_ : unit_;
    const QFontMetrics fm(font());
    QStringList labels;
    int axis = 0;
    for (const double tick : ticks) {
        const auto label = QString::number(tick, 'g', 17) + unit;
        // Use shorter labels unless distinct ticks would become indistinguishable.
        labels << label;
    }
    QStringList shortLabels;
    // A wide axis reads in whole numbers: "74 MHz", not "74.3333 MHz".
    const bool whole = studio ? std::all_of(ticks.begin(), ticks.end(), [](double t) { return t == std::round(t); }) : y1 - y0 >= 10;
    for (const double tick : ticks) shortLabels << (whole ? QString::number(tick, 'f', 0) : QString::number(tick, 'g', 6)) + unit;
    auto uniqueLabels = shortLabels; uniqueLabels.removeDuplicates();
    if (uniqueLabels.size() == shortLabels.size()) labels = shortLabels;
    for (const auto &label : labels) axis = std::max(axis, fm.horizontalAdvance(label));
    axis = std::min(axis + 8, width() / 2);
    const int rowH = fm.height();
    const int head = studio && height() >= 6 * rowH ? rowH + theme::GAP_S : 0;  // the line with the reading
    const QRectF r = QRectF(rect()).adjusted(axis, rowH / 2 + 2 + head, -10, -rowH - 5);
    if (r.width() <= 0 || r.height() <= 0) return;
    auto X = [&](double x) { return r.left() + xr->fraction(x) * r.width(); };
    auto Y = [&](double y) { return r.bottom() - yr->fraction(y)*r.height(); };
    p.setPen(QPen(colorFrom(theme::BORDER_SOFT)));
    p.drawLine(r.bottomLeft(), r.bottomRight());
    if (!studio) p.drawLine(r.topLeft(), r.bottomLeft());
    for (size_t i=0; i<ticks.size(); ++i) {
        const double y=Y(ticks[i]);
        p.setPen(QPen(colorFrom(theme::BORDER_SOFT), 1, studio ? Qt::SolidLine : Qt::DotLine));
        p.drawLine(QPointF(r.left(),y),QPointF(r.right(),y));
        p.setPen(colorFrom(theme::MUTED));
        p.drawText(QRectF(0,y-rowH/2.0,axis-4,rowH),Qt::AlignRight|Qt::AlignVCenter,
                   fm.elidedText(labels.at(qsizetype(i)),Qt::ElideRight,axis-4));
    }
    const int half = int(r.width() / 2);
    p.drawText(QRectF(r.left(), r.bottom() + 3, half, rowH), Qt::AlignLeft, fm.elidedText(points_.at(begin_).label, Qt::ElideRight, half));
    p.drawText(QRectF(r.right() - half, r.bottom() + 3, half, rowH), Qt::AlignRight, fm.elidedText(points_.at(end_-1).label, Qt::ElideLeft, half));

    p.setBrush(Qt::NoBrush);
    for (const auto &reference : std::as_const(references_)) {
        QPainterPath steps;
        if (!reference.stepped) {
            QVector<QPointF> run;
            const auto flush = [&] { if (!run.isEmpty()) addSmooth(steps, run, 0, run.size() - 1); run.clear(); };
            for (const auto &pt : reference.points) {
                if (!shown(pt)) continue;
                if (pt.breakBefore) flush();
                run << QPointF(X(pt.x), Y(pt.y));
            }
            flush();
        } else for (const auto &pt : reference.points) {
            if (!shown(pt)) continue;
            const QPointF q(X(pt.x), Y(pt.y));
            if (steps.elementCount() == 0 || pt.breakBefore) steps.moveTo(q);
            else { steps.lineTo(q.x(), steps.currentPosition().y()); steps.lineTo(q); }
        }
        p.setPen(QPen(colorFrom(reference.color), reference.stepped ? 1.5 : 2, reference.style));
        p.drawPath(steps);
    }

    QPainterPath path;
    QVector<qsizetype> starts;  // where a new stretch of the line begins
    // Each bucket retains its first/last and extrema. If any gap occurs inside it,
    // break the line instead of inventing continuity through unavailable readings.
    const qsizetype bucket=std::max(qsizetype(1),(end_-begin_+std::max(1,width())-1)/std::max(1,width()));
    for (qsizetype i=begin_; i<end_; i+=bucket) {
        const qsizetype last=std::min(end_,i+bucket)-1;
        qsizetype minAt=i,maxAt=i; bool gap=false;
        for(qsizetype j=i;j<=last;++j) {
            if(points_.at(j).y<points_.at(minAt).y) minAt=j;
            if(points_.at(j).y>points_.at(maxAt).y) maxAt=j;
            gap|=points_.at(j).breakBefore;
        }
        std::array<qsizetype, 4> indices{i, minAt, maxAt, last};
        std::sort(indices.begin(), indices.end());
        const auto stop = std::unique(indices.begin(), indices.end());
        for (auto it = indices.begin(); it != stop; ++it) {
            const auto index = *it;
            const auto &pt=points_.at(index); const QPointF q(X(pt.x),Y(pt.y));
            if(plotted_.isEmpty() || gap || pt.breakBefore) { path.moveTo(q); starts << plotted_.size(); } else path.lineTo(q);
            plotted_.append(q); plottedIndices_.append(index);
        }
    }
    if (studio) {
        path.clear();
        starts << plotted_.size();
        for (qsizetype s = 0; s + 1 < starts.size(); ++s) {
            const qsizetype first = starts.at(s), last = starts.at(s + 1) - 1;
            addSmooth(path, plotted_, first, last);
            QVector<QPointF> above, below;
            bool wide = false;
            for (qsizetype i = first; i <= last; ++i) {
                const auto &pt = points_.at(plottedIndices_.at(i));
                const double spread = std::isfinite(pt.spread) ? std::max(0.0, pt.spread) : 0.0;
                wide |= spread > 0;
                above << QPointF(plotted_.at(i).x(), Y(pt.y + spread));
                below << QPointF(plotted_.at(i).x(), Y(pt.y - spread));
            }
            if (!wide) continue;
            QPainterPath band, under;
            addSmooth(band, above, 0, above.size() - 1);
            addSmooth(under, below, 0, below.size() - 1);
            band.connectPath(under.toReversed());
            band.closeSubpath();
            p.setPen(Qt::NoPen);
            p.setBrush(faded(ink, 0.16));
            p.drawPath(band);
        }
        // The light under the line, segment by segment: a gap stays empty.
        const double floor = ticks.front() < 0 && ticks.back() > 0 ? Y(0) : r.bottom();
        QColor lit = ink, none = lit;
        lit.setAlphaF(0.26F);
        none.setAlphaF(0.02F);
        const bool smooth = studio && floor >= r.bottom();
        QLinearGradient fill(0, r.top(), 0, r.bottom());
        if (floor < r.bottom()) {
            const double middle = (floor - r.top()) / r.height();
            fill.setColorAt(0, lit); fill.setColorAt(middle, none); fill.setColorAt(1, lit);
        } else { fill.setColorAt(0, lit); fill.setColorAt(1, none); }
        for (const QPolygonF &part : path.toSubpathPolygons()) {
            if (part.size() < 2) continue;
            QPolygonF area = part;
            area << QPointF(part.last().x(), floor) << QPointF(part.first().x(), floor);
            if (smooth) {
                QPainterPath under;
                under.addPolygon(area);
                under.closeSubpath();
                dither::fill(p, under, r.top(), r.bottom(), lit, none, theme::ground());
                continue;
            }
            p.setPen(Qt::NoPen);
            p.setBrush(theme::shade(fill));
            p.drawPolygon(area);
        }
    }
    p.setPen(QPen(ink, 2, Qt::SolidLine, studio ? Qt::RoundCap : Qt::SquareCap, studio ? Qt::RoundJoin : Qt::BevelJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    // Marks only where they stand apart: on a dense line they are a string of beads. A lone sample keeps its mark.
    if (!studio || plotted_.size() * 14 < r.width() || plotted_.size() == 1)
        for (const QPointF &pt : plotted_) p.drawEllipse(pt, 2.5, 2.5);
    if (studio && stopped_ && !plotted_.isEmpty()) {
        p.setPen(QPen(colorFrom(theme::DANGER), 1.6, Qt::DashLine));
        p.drawLine(QPointF(plotted_.last().x(), r.top()), QPointF(plotted_.last().x(), r.bottom()));
    }
    if ((keyboardSample_ >= begin_ && keyboardSample_ < end_) || (hover_ >= 0 && hover_ < plotted_.size())) {
        const auto pt = keyboardSample_ >= begin_ && keyboardSample_ < end_
            ? QPointF(X(points_.at(keyboardSample_).x), Y(points_.at(keyboardSample_).y))
            : plotted_.at(hover_);
        p.setPen(QPen(colorFrom(theme::FG_DIM), 1, Qt::DashLine));
        p.drawLine(QPointF(pt.x(), r.top()), QPointF(pt.x(), r.bottom()));
        p.setPen(QPen(colorFrom(theme::FG), 1)); p.setBrush(ink); p.drawEllipse(pt, 4, 4);
    }
    if (head) {
        QRectF line(axis, 0, width() - axis - 10, rowH + 4);
        line.setLeft(line.left() + paintLegend(p, line));
        paintReadout(p, line, unit);
    }
}

/// The names of the lines, where there are several. Returns the width it took.
double LineChart::paintLegend(QPainter &p, const QRectF &line) const {
    if (std::none_of(references_.cbegin(), references_.cend(), [](const Reference &r) { return !r.name.isEmpty(); })) return 0;
    const QFontMetrics fm(font());
    double x = line.left();
    const auto put = [&](const QString &name, const QColor &ink, Qt::PenStyle style) {
        const int wide = fm.horizontalAdvance(name);
        if (name.isEmpty() || x + 20 + wide > line.right()) return;
        p.setPen(QPen(ink, 2, style));
        p.drawLine(QPointF(x, line.center().y()), QPointF(x + 14, line.center().y()));
        p.setPen(colorFrom(theme::FG_DIM));
        p.drawText(QRectF(x + 20, line.top(), wide + 2, line.height()), Qt::AlignLeft | Qt::AlignVCenter, name);
        x += 20 + wide + theme::GAP_M;
    };
    put(name_, colorFrom(*accent_), Qt::SolidLine);
    for (const auto &reference : references_) put(reference.name, colorFrom(reference.color), reference.style);
    return x - line.left();
}

/// The sample under the pointer (or chosen by key), else the last one.
void LineChart::paintReadout(QPainter &p, const QRectF &line, const QString &unit) const {
    const bool chosen = keyboardSample_ >= begin_ && keyboardSample_ < end_, pointed = hover_ >= 0 && hover_ < plottedIndices_.size();
    const Point &pt = points_.at(chosen ? keyboardSample_ : pointed ? plottedIndices_.at(hover_) : end_ - 1);
    QFont strong = font();
    strong.setWeight(QFont::DemiBold);
    const QFontMetrics fm(font()), bold(strong);
    QString value = QString::number(pt.y, 'g', name_.isEmpty() ? 6 : 4) + unit;
    if (!name_.isEmpty() && (chosen || pointed)) {
        value.prepend(name_ + QLatin1Char(' '));
        for (const auto &reference : references_) {
            if (reference.name.isEmpty()) continue;
            const auto same = std::find_if(reference.points.cbegin(), reference.points.cend(), [&pt](const Point &q) { return q.x == pt.x; });
            if (same != reference.points.cend()) value += QStringLiteral("  ·  %1 %2").arg(reference.name).arg(same->y, 0, 'g', 4) + unit;
        }
    }
    const int wide = bold.horizontalAdvance(value) + 2;
    QString words = pt.label;
    if ((chosen || pointed) && !pt.detail.isEmpty()) words += QStringLiteral("  ·  ") + QString(pt.detail).replace(QLatin1Char('\n'), QStringLiteral("  ·  "));
    p.setFont(strong);
    p.setPen(colorFrom(theme::FG));
    p.drawText(line, Qt::AlignRight | Qt::AlignVCenter, value);
    p.setFont(font());
    p.setPen(colorFrom(chosen || pointed ? theme::FG_DIM : theme::MUTED));
    const int room = int(line.width()) - wide - theme::GAP_M;
    if (room > 0) p.drawText(QRectF(line.left(), line.top(), room, line.height()), Qt::AlignRight | Qt::AlignVCenter, fm.elidedText(words, Qt::ElideRight, room));
}

void LineChart::mouseMoveEvent(QMouseEvent *e) {
    const auto pos = e->position();
    const bool studio = theme::experimentalEnabled();
    // Experimental: the nearest moment, wherever the pointer is over the chart.
    int best = -1; double distance = studio ? 40.0 * 40.0 : 144;
    if (studio && plotted_.size() > 1) distance = std::pow(width() / double(plotted_.size() - 1) + 40.0, 2);
    for (int i=0; i<plotted_.size(); ++i) {
        const auto d = plotted_.at(i) - pos; const double d2=d.x()*d.x()+(studio ? 0.0 : d.y()*d.y());
        if (d2 < distance) { best=i; distance=d2; }
    }
    if (keyboardSample_ >= 0) {
        keyboardSample_ = -1;
        updateAccessibleDescription();
        update();
    }
    if (best != hover_) { hover_=best; update(); }
    if (studio && height() >= 6 * fontMetrics().height()) return;  // the chart says it itself
    if (best >= 0) {
        const auto &pt=points_.at(plottedIndices_.at(best));
        QToolTip::showText(e->globalPosition().toPoint(), QStringLiteral("%1\n%2%3").arg(pt.label.toHtmlEscaped()).arg(pt.y,0,'g',10).arg(unit_.toHtmlEscaped())
            + (pt.detail.isEmpty() ? QString() : QLatin1Char('\n') + pt.detail.toHtmlEscaped()), this);
    } else QToolTip::hideText();
}
void LineChart::leaveEvent(QEvent *e) {
    hover_=-1; QToolTip::hideText(); update(); QWidget::leaveEvent(e);
}
void LineChart::contextMenuEvent(QContextMenuEvent *e) {
    // Live updates may replace the data and range while the menu is open.
    const auto frozen = points_;
    QList<QPair<QString, QHash<double, double>>> named;
    for (const auto &reference : std::as_const(references_)) {
        if (reference.name.isEmpty() || reference.stepped) continue;
        QHash<double, double> column;
        for (const auto &pt : reference.points) if (std::isfinite(pt.y)) column.insert(pt.x, pt.y);
        named.append({reference.name, column});
    }
    const auto firstVisible = begin_;
    const auto lastVisible = end_;
    const auto frozenUnit = unit_;
    const auto frozenCsvYColumn = csvYColumn_;
    QMenu menu(this);
    auto *exportAction=menu.addAction(QCoreApplication::translate("LineChart", "Export plotted samples…"));
    auto *exportVisible=menu.addAction(QCoreApplication::translate("LineChart", "Export visible samples…"));
    auto *table=menu.addAction(QCoreApplication::translate("LineChart", "View visible samples as table…"));
    table->setEnabled(begin_<end_);
    auto *reset=menu.addAction(QCoreApplication::translate("LineChart", "Reset zoom"));
    auto *zoom=menu.addAction(QCoreApplication::translate("LineChart", "Zoom in (Ctrl+Wheel)"));
    exportAction->setEnabled(!points_.isEmpty()); exportVisible->setEnabled(begin_<end_);
    reset->setEnabled(begin_!=0 || end_!=points_.size()); zoom->setEnabled(end_-begin_>2);
    const auto action=menu.exec(e->globalPos());
    if (action==table) {
        QDialog dialog(this); dialog.setObjectName(QStringLiteral("chartTable")); dialog.setWindowTitle(table->text()); dialog.resize(650,450);
        auto *layout=new QVBoxLayout(&dialog); auto *view=new QTableView(&dialog);
        view->setModel(new SampleModel(frozen, firstVisible, lastVisible, frozenUnit, view));
        view->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        view->horizontalHeader()->setStretchLastSection(true); layout->addWidget(view);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close,&dialog);
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject); layout->addWidget(buttons);
        dialog.exec(); return;
    }
    if (action==reset) { resetView(); return; }
    if (action==zoom) { const auto trim=std::max(qsizetype(1),(end_-begin_)/4); if(end_-begin_<=2) return; setViewRange(begin_+trim,end_-trim); return; }
    if (action!=exportAction && action!=exportVisible) return;
    const qsizetype first = action == exportVisible ? firstVisible : 0;
    const qsizetype last = action == exportVisible ? lastVisible : frozen.size();
    const QString title = QCoreApplication::translate("LineChart", "Export plotted samples");
    // Export numeric samples only; labels can contain untrusted spreadsheet formula prefixes.
    QString header = QStringLiteral("x,%1,break_before").arg(frozenCsvYColumn);
    for (const auto &column : std::as_const(named)) header += QLatin1Char(',') + csvText(column.first);
    writeCsv(this, title, header, last - first, [&](QTextStream &out, qsizetype i) {
        const auto &pt = frozen.at(first + i);
        out << pt.x << ',' << pt.y << ',' << (pt.breakBefore ? 1 : 0);
        for (const auto &column : std::as_const(named)) {
            out << ',';
            if (const auto at = column.second.constFind(pt.x); at != column.second.cend()) out << *at;
        }
        out << '\n';
    });
}

// ── BarChart ─────────────────────────────────────────────────────────────────

BarChart::BarChart(QWidget *parent) : QWidget(parent) {
    setAccessibleName(QCoreApplication::translate("BarChart", "Bar chart"));
    setFocusPolicy(Qt::StrongFocus);
}

void BarChart::setBars(const QVector<Bar> &bars) {
    const qsizetype count = end_ - begin_;
    QString anchor;
    if (count > 0 && (begin_ > 0 || count < std::min<qsizetype>(128, bars_.size()))) {
        const QString candidate = bars_.at(begin_).label;
        if (uniqueIndex(bars_, [&](const Bar &bar) { return bar.label == candidate; }) >= 0)
            anchor = candidate;
    }
    bars_ = bars;
    minV_ = maxV_ = 0;
    for (const auto &b : bars) if (std::isfinite(b.value)) { minV_ = std::min(minV_,b.value); maxV_ = std::max(maxV_,b.value); }
    if (!anchor.isEmpty()) {
        const auto index = uniqueIndex(bars_, [&](const Bar &bar) { return bar.label == anchor; });
        if (index >= 0) {
            const auto length = std::min(count, bars_.size());
            const auto first = std::min(index, bars_.size() - length);
            setViewRange(first, first + length);
            return;
        }
    }
    setViewRange(0,bars_.size());
}

void BarChart::setViewRange(qsizetype begin, qsizetype end) {
    const auto n = bars_.size();
    if (!n) { begin_ = end_ = 0; }
    else {
        begin_ = std::clamp<qsizetype>(begin,0,n-1);
        end_ = std::clamp<qsizetype>(end,begin_+1,n);
        end_ = begin_ + std::min<qsizetype>(128,end_-begin_);
    }
    refreshView();
}

QString BarChart::rangeLabel() const {
    if (bars_.isEmpty() || (card_ && end_ - begin_ == bars_.size())) return {};
    return QCoreApplication::translate("BarChart", "Rows %1–%2 of %3")
        .arg(begin_ + 1).arg(end_).arg(bars_.size());
}

void BarChart::refreshView() {
    QStringList rows;
    for (qsizetype i=begin_; i<end_; ++i) {
        const auto &b=bars_.at(i);
        rows << b.label + QStringLiteral(": ") + (std::isfinite(b.value)?b.text:QCoreApplication::translate("BarChart","Unavailable"));
    }
    if (const auto range = rangeLabel(); !range.isEmpty()) rows.prepend(range);
    setAccessibleDescription(rows.join(QStringLiteral("; ")));
    const int footer = rangeLabel().isEmpty() ? 0 : fontMetrics().height() + 8;
    setMinimumHeight(int(end_-begin_) * barRowHeight(fontMetrics()) + footer + 4);
    update();
}

int BarChart::rowHeight(const QFontMetrics &fm) { return barRowHeight(fm); }

bool BarChart::event(QEvent *e) {
    if (card_ && e->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(e);
        const qsizetype i = begin_ + help->pos().y() / barRowHeight(fontMetrics());
        if (i >= begin_ && i < end_) QToolTip::showText(help->globalPos(), bars_.at(i).tip.isEmpty() ? bars_.at(i).label + QStringLiteral(": ") + bars_.at(i).text : bars_.at(i).tip, this);
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(e);
}

void BarChart::changeEvent(QEvent *e) {
    QWidget::changeEvent(e);
    if (e->type()==QEvent::FontChange) refreshView();
}

void BarChart::keyPressEvent(QKeyEvent *e) {
    if (bars_.isEmpty()) { QWidget::keyPressEvent(e); return; }
    const auto count=end_-begin_;
    if (e->key()==Qt::Key_Home) setViewRange(0,bars_.size());
    else if (e->key()==Qt::Key_End) setViewRange(bars_.size() - count, bars_.size());
    else if (e->key()==Qt::Key_PageUp) { const auto b=std::max<qsizetype>(0,begin_-count); setViewRange(b,b+count); }
    else if (e->key()==Qt::Key_PageDown) { const auto b=std::min(begin_+count,bars_.size()-count); setViewRange(b,b+count); }
    else { QWidget::keyPressEvent(e); return; }
    e->accept();
}

void BarChart::wheelEvent(QWheelEvent *e) {
    if (!(e->modifiers() & Qt::ControlModifier) || !e->angleDelta().y() || bars_.isEmpty()) { QWidget::wheelEvent(e); return; }
    const auto count=end_-begin_;
    const auto wanted=e->angleDelta().y()>0?std::max<qsizetype>(1,count/2):std::min<qsizetype>(128,count*2);
    const auto length = std::min(wanted, bars_.size());
    const auto first = std::min(begin_, bars_.size() - length);
    if (first != begin_ || length != count) setViewRange(first, first + length);
    e->accept();
}

void BarChart::paintEvent(QPaintEvent *) {
    if (bars_.isEmpty()) return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QFontMetrics fm(font());
    int labelW = 0, textW = 0;
    const double minV = minV_, maxV = maxV_;
    for (qsizetype i=begin_; i<end_; ++i) {
        const auto &b=bars_.at(i);
        labelW = std::max(labelW, fm.horizontalAdvance(b.label));
        textW = std::max(textW, fm.horizontalAdvance(std::isfinite(b.value)?b.text:QCoreApplication::translate("BarChart","Unavailable")));
    }
    const int rowH = barRowHeight(fm);
    if (width() < 30) return;
    labelW = std::min(std::max(labelW + 10, names_), card_ ? width() * 2 / 5 : width() / 2);
    textW = std::min(textW + 4, width() / 3);
    const int barMax = std::max(0, width() - labelW - textW - 8);
    const auto range = chartaxis::Range::make(minV,maxV);
    if (!range) return;
    const double zero = range->fraction(0);
    for (qsizetype i = begin_; i < end_; ++i) {
        const Bar &b = bars_.at(i);
        const int y = int(i-begin_) * rowH;
        p.setPen(colorFrom(theme::FG_DIM));
        p.drawText(QRect(0, y, labelW - 6, rowH), int(card_ ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter, fm.elidedText(b.label, Qt::ElideRight, labelW - 6));
        const bool finite = std::isfinite(b.value);
        const double value = finite ? range->fraction(b.value) : zero;
        const int from = int(std::round(barMax * std::min(zero,value)));
        const int to = int(std::round(barMax * std::max(zero,value)));
        p.setPen(Qt::NoPen);
        p.setBrush(colorFrom(theme::ACCENT_SOFT));
        if (theme::experimentalEnabled()) {
            const double thick = std::min(10.0, rowH - 10.0), top = y + (rowH - thick) / 2;
            p.setBrush(faded(colorFrom(theme::FG), 0.07));
            p.drawRoundedRect(QRectF(labelW, top, barMax, thick), thick / 2, thick / 2);
            p.setBrush(faded(colorFrom(card_ ? *card_ : theme::ACCENT), 0.85));
            if (to > from) p.drawRoundedRect(QRectF(labelW + from, top, std::max(to - from, int(thick)), thick), thick / 2, thick / 2);
        } else if (to > from) p.drawRoundedRect(QRect(labelW+from,y+4,to-from,rowH-8),2,2);
        if (minV < 0 && maxV > 0) {
            p.setPen(colorFrom(theme::FG_DIM));
            const int x=labelW+int(std::round(barMax*zero)); p.drawLine(x,y+2,x,y+rowH-2);
        }
        p.setPen(colorFrom(card_ ? theme::FG : theme::MUTED));
        p.drawText(QRect(width() - textW, y, textW, rowH), Qt::AlignRight | Qt::AlignVCenter, fm.elidedText(finite ? b.text : QCoreApplication::translate("BarChart", "Unavailable"), Qt::ElideRight, textW));
    }
    p.setPen(colorFrom(theme::FG_DIM));
    const QRect footer(0, int(end_ - begin_) * rowH + 4, width(), fm.height() + 4);
    p.drawText(footer, Qt::AlignCenter, fm.elidedText(rangeLabel(), Qt::ElideRight, footer.width()));
}

void BarChart::contextMenuEvent(QContextMenuEvent *e) {
    if(bars_.isEmpty())return;
    const auto frozen = bars_;
    const auto firstVisible = begin_;
    const auto lastVisible = end_;
    QMenu m(this);
    auto *table=m.addAction(QCoreApplication::translate("ChartData","View visible data table"));
    auto *csv=m.addAction(QCoreApplication::translate("ChartData","Export all data"));
    auto *csvVisible=m.addAction(QCoreApplication::translate("ChartData","Export visible data"));
    auto *previous=m.addAction(QCoreApplication::translate("BarChart","Previous rows")); previous->setEnabled(begin_>0);
    auto *next=m.addAction(QCoreApplication::translate("BarChart","Next rows")); next->setEnabled(end_<bars_.size());
    auto *reset=m.addAction(QCoreApplication::translate("BarChart","Reset view"));
    const auto action=m.exec(e->globalPos());if(!action)return;
    const auto count=end_-begin_;
    if(action==previous) { const auto b=std::max<qsizetype>(0,begin_-count); setViewRange(b,b+count); return; }
    if(action==next) { const auto b=std::min(begin_+count,bars_.size()-count); setViewRange(b,b+count); return; }
    if(action==reset) {setViewRange(0,bars_.size());return;}
    const auto fields = [](const Bar &bar) {
        if (!std::isfinite(bar.value))
            return QStringList{bar.label, QCoreApplication::translate("BarChart", "Unavailable"), QString()};
        return QStringList{bar.label, bar.text, QString::number(bar.value, 'g', 17)};
    };
    if (action == table) {
        QList<QStringList> rows;
        rows.reserve(lastVisible - firstVisible);
        for (auto i = firstVisible; i < lastVisible; ++i) rows.append(fields(frozen.at(i)));
        chartdata::table(this, {QCoreApplication::translate("ChartData", "Label"),
            QCoreApplication::translate("ChartData", "Display value"),
            QCoreApplication::translate("ChartData", "Numeric value")}, rows);
    } else if (action == csv || action == csvVisible) {
        const qsizetype first = action == csv ? 0 : firstVisible;
        const qsizetype last = action == csv ? frozen.size() : lastVisible;
        writeCsv(this, QCoreApplication::translate("ChartData", "Export chart data"),
            QStringLiteral("label,display_value,numeric_value"), last - first, [&](QTextStream &out, qsizetype i) {
                writeTextFields(out, fields(frozen.at(first + i)), 2);
            });
    }
}

// ── DayBars ──────────────────────────────────────────────────────────────────

DayBars::DayBars(QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(tr("Kernel events per day"));
}

void DayBars::setDays(const QVector<Day> &days) {
    const bool narrowed = begin_ < end_ && (begin_ > 0 || end_ < days_.size());
    const QString first = narrowed ? days_.at(begin_).date : QString();
    const QString last = narrowed ? days_.at(end_ - 1).date : QString();
    days_ = days;
    maxTotal_ = 1;
    for (const auto &day : days_) {
        qint64 total = 0;
        for (const int value : day.kinds) total += std::max(0, value);
        maxTotal_ = std::max(maxTotal_, total);
    }
    if (narrowed) {
        const auto begin = std::lower_bound(days_.cbegin(), days_.cend(), first,
            [](const Day &day, const QString &date) { return day.date < date; });
        const auto end = std::upper_bound(begin, days_.cend(), last,
            [](const QString &date, const Day &day) { return date < day.date; });
        if (begin != end) {
            setViewRange(begin - days_.cbegin(), end - days_.cbegin());
            return;
        }
    }
    setViewRange(0, days_.size());
}

void DayBars::updateAccessibleRange() {
    QStringList rows;
    for (qsizetype i = begin_; i < end_; ++i) {
        const auto &d = days_.at(i);
        qint64 n = 0;
        for (int c : d.kinds) n += std::max(0,c);
        rows << QStringLiteral("%1: %2").arg(d.date).arg(n);
    }
    const auto selected = std::find_if(days_.cbegin() + begin_, days_.cbegin() + end_,
        [this](const Day &day) { return day.date == selected_; });
    if (selected != days_.cbegin() + end_) rows.prepend(tr("Selected day: %1").arg(selected->date));
    setAccessibleDescription(rows.join(QStringLiteral("; ")));
}

void DayBars::setSelected(const QString &date) {
    if (selected_ == date) return;
    selected_ = date;
    updateAccessibleRange();
    update();
}

QColor DayBars::colorOf(const QString &kind) {
    const char *const PALETTE[] = {theme::INFO, theme::WARN, theme::DANGER, theme::OK, theme::PURPLE,
                                          theme::ACCENT, theme::FG_DIM, theme::ACCENT_SOFT, theme::DANGER_SOFT};
    int sum = 0;  // not qHash: its seed changes between runs
    for (const QChar c : kind) sum += c.unicode();
    return colorFrom(PALETTE[sum % int(std::size(PALETTE))]);
}

QRectF DayBars::plotRect() const { return QRectF(rect()).adjusted(4, 4, -4, -fontMetrics().height()-5); }

int DayBars::columnAt(const QPointF &p) const {
    const QRectF r = plotRect();
    if (days_.isEmpty() || r.width() <= 0 || r.height() <= 0 || !r.contains(p)) return -1;
    if(end_<=begin_)return -1;
    return int(std::min(end_-1,begin_+qsizetype((p.x()-r.left())/(r.width()/(end_-begin_)))));
}

void DayBars::paintEvent(QPaintEvent *) {
    if (days_.isEmpty()) return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = plotRect();
    if (r.width()<=0 || r.height()<=0) return;
    if(end_<=begin_)return;
    const double colW = r.width() / (end_-begin_);
    const double barW = std::max(0.0, colW * 0.7);
    for (qsizetype i=begin_;i<end_;++i) {
        const Day &d = days_[i];
        const double x = r.left() + (i-begin_) * colW + (colW - barW) / 2;
        double yBottom = r.bottom();
        for (auto it = d.kinds.cbegin(); it != d.kinds.cend(); ++it) {
            if (it.value() <= 0) continue;
            const double h = r.height() * it.value() / maxTotal_;
            p.setPen(Qt::NoPen);
            const char *const *own = colours_.value(it.key());
            p.setBrush(own ? colorFrom(*own) : colorOf(it.key()));
            p.drawRect(QRectF(x, yBottom - h, barW, h));
            yBottom -= h;
        }
        if (d.date == selected_) {
            p.setPen(QPen(colorFrom(theme::FG), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(r.left() + (i-begin_) * colW, r.top(), colW, r.height()));
        }
    }
    p.setPen(QPen(colorFrom(theme::BORDER_SOFT)));
    p.drawLine(r.bottomLeft(), r.bottomRight());
    p.setPen(colorFrom(theme::MUTED));
    const auto half=r.width()/2;
    const auto fm=fontMetrics();
    p.drawText(QRectF(r.left(),r.bottom()+2,half,fm.height()),Qt::AlignLeft,fm.elidedText(days_.at(begin_).date.mid(5),Qt::ElideRight,int(half)));
    p.drawText(QRectF(r.right()-half,r.bottom()+2,half,fm.height()),Qt::AlignRight,fm.elidedText(days_.at(end_-1).date.mid(5),Qt::ElideLeft,int(half)));
}

void DayBars::mousePressEvent(QMouseEvent *e) {
    const int i = columnAt(e->position());
    if (e->button() == Qt::LeftButton && i >= 0) {
        const auto date = days_.at(i).date;
        setSelected(date);
        Q_EMIT dayClicked(date);
        e->accept();
        return;
    }
    QWidget::mousePressEvent(e);
}

void DayBars::mouseMoveEvent(QMouseEvent *e) {
    const int i = columnAt(e->position());
    if (i < 0) { setToolTip(QString()); return; }
    QStringList parts;
    for (auto it = days_[i].kinds.cbegin(); it != days_[i].kinds.cend(); ++it) parts << QStringLiteral("%1 ×%2").arg(it.key()).arg(it.value());
    setToolTip(QStringLiteral("%1  %2").arg(days_[i].date, parts.isEmpty() ? tr("no events") : parts.join(QStringLiteral(", "))));
}

void DayBars::keyPressEvent(QKeyEvent *e) {
    const int key = e->key();
    if (begin_ < end_ && (key == Qt::Key_PageUp || key == Qt::Key_PageDown)) {
        const auto count = end_ - begin_;
        const auto first = std::clamp(begin_ + (key == Qt::Key_PageUp ? -count : count),
            qsizetype(0), days_.size() - count);
        setViewRange(first, first + count);
        e->accept();
        return;
    }
    const bool activate = key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space;
    if (begin_ >= end_ || (!activate && key != Qt::Key_Left && key != Qt::Key_Right && key != Qt::Key_Home && key != Qt::Key_End)) {
        QWidget::keyPressEvent(e); return;
    }
    if (activate && e->isAutoRepeat()) { e->accept(); return; }
    qsizetype i = begin_;
    while (i < end_ && days_[i].date != selected_) ++i;
    if (key == Qt::Key_End) i = end_ - 1;
    else if (key == Qt::Key_Home || i == end_) i = begin_;
    else if (!activate) i = std::clamp(i + (key == Qt::Key_Left ? -1 : 1), begin_, end_ - 1);
    const QString date = days_.at(i).date;
    if (date != selected_ || activate) {
        setSelected(date);
        Q_EMIT dayClicked(date);
    }
    e->accept();
}

void DayBars::setViewRange(qsizetype begin,qsizetype end) {
    begin_=std::clamp(begin,qsizetype(0),days_.size());end_=std::clamp(end,begin_,days_.size());
    if(begin_==end_&&!days_.isEmpty()){begin_=std::min(begin_,days_.size()-1);end_=begin_+1;}
    updateAccessibleRange();
    update();
}
void DayBars::wheelEvent(QWheelEvent *e) {
    if (!(e->modifiers() & Qt::ControlModifier) || begin_ >= end_ || !e->angleDelta().y()) { e->ignore(); return; }
    const auto count = end_ - begin_;
    const auto length = std::clamp(e->angleDelta().y() > 0 ? count * 3 / 4 : count + std::max(qsizetype(1), count / 3),
                                   qsizetype(1), days_.size());
    if (length != count) {
        const auto anchor = columnAt(e->position());
        const double fraction = anchor >= 0 && count > 1 ? double(anchor - begin_) / double(count - 1) : 0.5;
        const auto first = std::clamp(begin_ + qsizetype(std::llround((count - length) * fraction)),
                                      qsizetype(0), days_.size() - length);
        setToolTip(QString());
        setViewRange(first, first + length);
    }
    e->accept();
}
void DayBars::contextMenuEvent(QContextMenuEvent *e) {
    if(days_.isEmpty())return;
    const auto snapshot = days_;
    const auto firstVisible = begin_;
    const auto lastVisible = end_;
    QMenu m(this);auto *reset=m.addAction(tr("Show all days"));auto *left=m.addAction(tr("Earlier days"));auto *right=m.addAction(tr("Later days"));m.addSeparator();auto *table=m.addAction(QCoreApplication::translate("ChartData","View data table"));auto *csv=m.addAction(QCoreApplication::translate("ChartData","Export all data"));auto *current=m.addAction(QCoreApplication::translate("ChartData","Export visible data"));
    const auto action=m.exec(e->globalPos());if(!action)return;
    if(action==reset){setViewRange(0,days_.size());return;}
    if(action==left||action==right){const auto count=end_-begin_;const auto start=std::clamp(begin_+(action==left?-1:1)*std::max(qsizetype(1),count/2),qsizetype(0),days_.size()-count);setViewRange(start,start+count);return;}
    const qsizetype first = action == csv ? 0 : firstVisible;
    const qsizetype last = action == csv ? snapshot.size() : lastVisible;
    if (action == table) {
        QList<QStringList> rows;
        for (auto i = first; i < last; ++i) {
            const auto &day = snapshot.at(i);
            if (day.kinds.isEmpty()) rows.append(QStringList{day.date, QString(), QString()});
            else for (auto kind = day.kinds.cbegin(); kind != day.kinds.cend(); ++kind)
                rows.append(QStringList{day.date, kind.key(), QString::number(kind.value())});
        }
        chartdata::table(this, {tr("Date"), tr("Event kind"), tr("Count")}, rows);
        return;
    }
    if (action != csv && action != current) return;

    qsizetype count = 0;
    for (auto i = first; i < last; ++i)
        count += std::max(qsizetype(1), snapshot.at(i).kinds.size());
    if (count == 0) return;

    // The CSV writer calls rows in order, including across progress batches.
    auto dayIndex = first;
    auto kind = snapshot.at(dayIndex).kinds.cbegin();
    writeCsv(this, QCoreApplication::translate("ChartData", "Export chart data"),
        QStringLiteral("date,event_kind,count"), count, [&](QTextStream &out, qsizetype) {
            const auto &day = snapshot.at(dayIndex);
            if (kind == day.kinds.cend()) {
                writeTextFields(out, {day.date, QString(), QString()}, 2);
            } else {
                writeTextFields(out, {day.date, kind.key(), QString::number(kind.value())}, 2);
                ++kind;
            }
            if (kind == day.kinds.cend() && ++dayIndex < last)
                kind = snapshot.at(dayIndex).kinds.cbegin();
        });
}

ForestChart::ForestChart(QWidget *parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Minimum);
    setMouseTracking(theme::experimentalEnabled());
}
int ForestChart::rowHeight() const { return theme::experimentalEnabled()?std::max(30,fontMetrics().height()+13):barRowHeight(fontMetrics()); }
double ForestChart::readableScale(const QVector<Estimate> &rows) {
    double mean=0,widest=0;
    for(const auto &r:rows){mean=std::max({mean,std::abs(r.mean),std::abs(r.measured.value_or(0))});widest=std::max({widest,std::abs(r.lo),std::abs(r.hi)});}
    return mean>0?std::min(widest,2.5*mean):widest;
}
void ForestChart::setEstimates(const QVector<Estimate> &rows,double sharedScale) {
    rows_.clear();
    for(const auto &r:rows) {
        if(std::isfinite(r.mean) && std::isfinite(r.lo) && std::isfinite(r.hi) && r.lo<=r.mean && r.mean<=r.hi)
            rows_.push_back(r);
        if(rows_.size()>=20) break; // bounded painting, page navigation is outside the widget
    }
    scale_=std::isfinite(sharedScale)&&sharedScale>0.0?sharedScale:0.0;
    hover_=-1;
    const bool given=theme::experimentalEnabled()&&scale_>0;
    QStringList description;
    for(const auto &r:rows_){
        if(!given)scale_=std::max({scale_,std::abs(r.lo),std::abs(r.hi)});
        description<<QStringLiteral("%1: %2 [%3, %4]").arg(r.label,QString::number(r.mean,'g',5),QString::number(r.lo,'g',5),QString::number(r.hi,'g',5));
    }
    if(scale_==0.0)scale_=1.0;
    setAccessibleDescription(description.join(QStringLiteral("; ")));
    setMinimumHeight(minimumSizeHint().height());
    updateGeometry(); update();
}
QSize ForestChart::minimumSizeHint() const {
    if(theme::experimentalEnabled())return {280,(std::max(2,int(rows_.size()))+2)*rowHeight()};
    return {280, std::max(72,int(rows_.size())*barRowHeight(fontMetrics())+30)};
}
void ForestChart::paintEvent(QPaintEvent *) {
    QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
    if(theme::experimentalEnabled()){paintStudio(p);return;}
    const auto fm=fontMetrics();
    const int rowH=barRowHeight(fm), textW=std::max(80,width()/2-16);
    const double left=textW+12,right=width()-12,center=(left+right)/2;
    if(rows_.isEmpty() || right<=left) return;
    const double scale=scale_;
    const auto x=[&](double v){return center+(v/scale)*(right-left)/2.0;};
    p.setPen(QPen(palette().color(QPalette::Mid),1,Qt::DashLine));
    p.drawLine(QPointF(center,2),QPointF(center,rows_.size()*rowH));
    int i=0;
    for(const auto &r:rows_) {
        const double y=i*rowH+rowH/2.0;
        p.setPen(palette().color(QPalette::Text));
        p.drawText(QRectF(4,i*rowH,textW-4,rowH),Qt::AlignVCenter,fm.elidedText(r.label,Qt::ElideRight,textW-4));
        p.setPen(QPen(palette().color(QPalette::Text),1.5));
        p.drawLine(QPointF(x(r.lo),y),QPointF(x(r.hi),y));
        for(double v:{r.lo,r.hi})p.drawLine(QPointF(x(v),y-3),QPointF(x(v),y+3));
        p.setBrush(palette().color(QPalette::Highlight)); p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(x(r.mean),y),3.5,3.5); ++i;
    }
    p.setPen(palette().color(QPalette::Text));
    const int top=rows_.size()*rowH+2;
    p.drawText(QRectF(left,top,(right-left)/2,24),Qt::AlignLeft|Qt::AlignVCenter,QString::number(-scale,'g',3));
    p.drawText(QRectF(center-20,top,40,24),Qt::AlignCenter,QStringLiteral("0"));
    p.drawText(QRectF(center,top,(right-left)/2,24),Qt::AlignRight|Qt::AlignVCenter,QString::number(scale,'g',3));
}

void ForestChart::mouseMoveEvent(QMouseEvent *e) {
    if(!theme::experimentalEnabled()){QWidget::mouseMoveEvent(e);return;}
    const int row=int(std::floor(e->position().y()/rowHeight()))-1;
    const int now=row>=0&&row<rows_.size()?row:-1;
    if(now==hover_)return;
    hover_=now;
    update();
}
void ForestChart::leaveEvent(QEvent *e) { hover_=-1; update(); QWidget::leaveEvent(e); }
void ForestChart::changeEvent(QEvent *e) {
    QWidget::changeEvent(e);
    if(e->type()==QEvent::FontChange&&theme::experimentalEnabled()){setMinimumHeight(minimumSizeHint().height());updateGeometry();}
}
/// Which way a value acts and how sure that is: the colour says it before the numbers do. An interval on both sides
/// of zero is grey, because it settles nothing.
void ForestChart::paintStudio(QPainter &p) const {
    if(rows_.isEmpty()){
        p.setPen(colorFrom(theme::MUTED));
        p.drawText(rect(),Qt::AlignCenter|Qt::TextWordWrap,emptyText_.isEmpty()?QCoreApplication::translate("ForestChart","Nothing to show for this choice."):emptyText_);
        return;
    }
    const auto fm=fontMetrics();
    const int rowH=rowHeight();
    const auto written=[this](double v){
        const double shown=logRatio_?100.0*std::expm1(v):v;
        const int digits=logRatio_?(std::abs(shown)>=99.5?0:1):3;
        QString text=logRatio_?QString::number(shown,'f',digits)+QStringLiteral(" %"):QString::number(shown,'g',digits);
        return shown>0?QLatin1Char('+')+text:text;
    };
    const auto range=[&](const Estimate &r){return QStringLiteral("%1 … %2").arg(written(r.lo),written(r.hi));};
    int valueW=0,rangeW=0,labelW=0;
    QFont strong=font();strong.setWeight(QFont::DemiBold);
    for(const auto &r:rows_){
        valueW=std::max(valueW,QFontMetrics(strong).horizontalAdvance(written(r.mean)));
        rangeW=std::max(rangeW,fm.horizontalAdvance(range(r)));
        labelW=std::max(labelW,fm.horizontalAdvance(r.label));
    }
    if(width()<640)rangeW=0;  // the drawing says it too
    labelW=std::min(labelW+theme::GAP_L,int(width()*0.38));
    const int side=valueW+theme::GAP_L+(rangeW?rangeW+theme::GAP_L:0);
    const double left=labelW+theme::GAP_S,right=width()-side-theme::GAP_S,centre=(left+right)/2;
    if(right-left<40)return;
    const auto x=[&](double v){return centre+std::clamp(v/scale_,-1.0,1.0)*(right-left)/2;};
    const double top=rowH,bottom=top+rows_.size()*rowH;

    // Over the rows: the two directions. Under them: the scale.
    p.setPen(colorFrom(theme::DANGER));
    p.drawText(QRectF(left,0,centre-left-theme::GAP_S,rowH),Qt::AlignRight|Qt::AlignVCenter,QStringLiteral("←  ")+QCoreApplication::translate("ForestChart","Worse"));
    p.setPen(colorFrom(theme::OK));
    p.drawText(QRectF(centre+theme::GAP_S,0,right-centre,rowH),Qt::AlignLeft|Qt::AlignVCenter,QCoreApplication::translate("ForestChart","Better")+QStringLiteral("  →"));
    p.setPen(colorFrom(theme::MUTED));
    if(rangeW)p.drawText(QRectF(width()-rangeW,0,rangeW,rowH),Qt::AlignRight|Qt::AlignVCenter,fm.elidedText(QCoreApplication::translate("ForestChart","90% range"),Qt::ElideRight,rangeW));
    for(const double at:{-1.0,-0.5,0.5,1.0}){
        const double gx=centre+at*(right-left)/2;
        p.setPen(QPen(colorFrom(theme::BORDER_SOFT),1));
        p.drawLine(QPointF(gx,top),QPointF(gx,bottom));
        p.setPen(colorFrom(theme::MUTED));
        const double half=(right-left)/8;
        p.drawText(QRectF(gx-half,bottom+2,2*half,rowH-2),Qt::AlignHCenter|Qt::AlignVCenter,written(at*scale_));
    }
    p.drawText(QRectF(centre-30,bottom+2,60,rowH-2),Qt::AlignHCenter|Qt::AlignVCenter,QStringLiteral("0"));

    for(int i=0;i<rows_.size();++i){
        const auto &r=rows_.at(i);
        const QRectF row(0,top+i*rowH,width(),rowH);
        const double y=row.center().y();
        const bool clear=r.lo>0||r.hi<0;
        const QColor ink=colorFrom(r.lo>0?theme::OK:r.hi<0?theme::DANGER:theme::MUTED);
        if(i==hover_){p.setPen(Qt::NoPen);p.setBrush(faded(colorFrom(theme::FG),0.06));p.drawRoundedRect(row.adjusted(0,1,0,-1),8,8);}
        p.setPen(colorFrom(clear||i==hover_?theme::FG:theme::FG_DIM));
        p.drawText(QRectF(theme::GAP_XS,row.top(),labelW-theme::GAP_XS,rowH),Qt::AlignLeft|Qt::AlignVCenter,fm.elidedText(r.label,Qt::ElideMiddle,labelW-theme::GAP_S));
        // The interval: a soft bar; one that runs past the scale fades out at the edge.
        const QRectF bar(x(r.lo),y-5,std::max(3.0,x(r.hi)-x(r.lo)),10);
        QLinearGradient fill(bar.topLeft(),bar.topRight());
        const QColor body=faded(ink,clear?0.42:0.26),gone=faded(ink,0);
        fill.setColorAt(0,r.lo<-scale_?gone:body);fill.setColorAt(0.12,body);
        fill.setColorAt(0.88,body);fill.setColorAt(1,r.hi>scale_?gone:body);
        p.setPen(Qt::NoPen);p.setBrush(theme::richGraphics()?QBrush(fill):QBrush(body));p.drawRoundedRect(bar,5,5);
        p.setBrush(ink);p.drawEllipse(QPointF(x(r.mean),y),5,5);
        p.setFont(strong);p.setPen(clear?ink:colorFrom(theme::FG_DIM));
        p.drawText(QRectF(right+theme::GAP_L,row.top(),valueW+2,rowH),Qt::AlignRight|Qt::AlignVCenter,written(r.mean));
        p.setFont(font());
        if(rangeW){p.setPen(colorFrom(theme::MUTED));p.drawText(QRectF(width()-rangeW-2,row.top(),rangeW+2,rowH),Qt::AlignRight|Qt::AlignVCenter,range(r));}
    }
    p.setPen(QPen(colorFrom(theme::FG_DIM),1));
    p.drawLine(QPointF(centre,top),QPointF(centre,bottom));
    for(int i=0;i<rows_.size();++i){
        const auto &measured=rows_.at(i).measured;
        if(!measured||!std::isfinite(*measured))continue;
        const QPointF at(x(*measured),top+(i+0.5)*rowH);
        p.setPen(QPen(colorFrom(theme::BG1),1.5));p.setBrush(colorFrom(theme::FG));
        p.drawPolygon(QPolygonF{at+QPointF(0,-7),at+QPointF(6,0),at+QPointF(0,7),at+QPointF(-6,0)});
    }
}
