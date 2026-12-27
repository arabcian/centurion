#include "measurementviews.h"
#include "cardgrid.h"
#include "charts.h"
#include "coregrid.h"
#include "experimentalui.h"
#include "glyphs.h"
#include "i18n.h"
#include "pageparts.h"

#include <QCoreApplication>
#include <QHelpEvent>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTime>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace measurementviews {
using namespace measurements;
namespace {
struct Words { Q_DECLARE_TR_FUNCTIONS(measurementviews) };

/// Numbers and dates follow the language of the app, as the words around them do.
QLocale locale() { return QLocale(i18n::effective()); }
const QString NONE = QStringLiteral("—");
QString number(double value, int decimals = 0) { return measurementviews::locale().toString(value, 'f', decimals); }
/// Three figures at most: 0.18, 4.2, 38, 1,900.
QString figures(double value) { return number(value, value < 0.995 && value > 0.0005 ? 2 : value < 9.95 && value > 0 ? 1 : 0); }
QString now() { return QTime::currentTime().toString(QStringLiteral("HH:mm:ss")); }
QFont strongFont(QFont f) {
    if (!theme::displayFamily().isEmpty()) f.setFamily(theme::displayFamily());
    f.setWeight(QFont::DemiBold);
    return f;
}
QFont smallFont(QFont f) { f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1)); return f; }
QString pressNow() { return Words::tr("Press Measure now."); }

/// Coloured squares with their names, for a card's title line.
class Legend final : public QWidget {
public:
    using Part = QPair<QString, const char *const *>;
    explicit Legend(const QList<Part> &parts) : parts_(parts) { setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed); }
    QSize sizeHint() const override {
        const QFontMetrics fm(smallFont(font()));
        int wide = 0;
        for (const Part &p : parts_) wide += 16 + fm.horizontalAdvance(p.first) + theme::GAP_M;
        return {wide, fm.height() + 4};
    }
    QSize minimumSizeHint() const override { return {10, sizeHint().height()}; }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setFont(smallFont(font()));
        const QFontMetrics fm(p.font());
        double x = theme::GAP_M;
        for (const Part &part : parts_) {
            p.setPen(Qt::NoPen);
            p.setBrush(dials::token(*part.second));
            p.drawRoundedRect(QRectF(x, height() / 2.0 - 5, 10, 10), 3, 3);
            p.setPen(dials::token(theme::FG_DIM));
            p.drawText(QRectF(x + 16, 0, fm.horizontalAdvance(part.first) + 2, height()), Qt::AlignLeft | Qt::AlignVCenter, part.first);
            x += 16 + fm.horizontalAdvance(part.first) + theme::GAP_M;
        }
    }
private:
    QList<Part> parts_;
};

/// "182 MB/s": the number strong, its unit quiet, both ending at the right edge of `box`.
void paintAmount(QPainter &p, const QRectF &box, const QString &strong, const QString &quiet, const QFont &font, const char *ink = theme::FG) {
    const QFont bold = strongFont(font), small = smallFont(font);
    const QFontMetrics bm(bold), sm(small);
    const double tail = quiet.isEmpty() ? 0 : sm.horizontalAdvance(quiet) + 4;
    p.setFont(small);
    p.setPen(dials::token(theme::FG_DIM));
    p.drawText(box, Qt::AlignRight | Qt::AlignVCenter, sm.elidedText(quiet, Qt::ElideRight, int(box.width())));
    p.setFont(bold);
    p.setPen(dials::token(strong == NONE ? theme::MUTED : ink));
    if (tail < box.width()) p.drawText(box.adjusted(0, 0, -tail, 0), Qt::AlignRight | Qt::AlignVCenter, bm.elidedText(strong, Qt::ElideRight, int(box.width() - tail)));
}
}  // namespace

// ── Table ───────────────────────────────────────────────────────────────────

class Table final : public QWidget {
public:
    struct Cell { QString strong, quiet = {}; };
    struct Line { QList<Cell> cells; QString tip = {}; std::optional<double> bar = {}; const char *const *ink = nullptr; };
    /// `share`: how much of the width the first column takes. `bar`: a column (from 1) drawn as a bar behind its text.
    explicit Table(const QStringList &headers = {}, double share = 0.34, const QString &empty = pressNow()) : headers_(headers), empty_(empty), share_(share) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFocusPolicy(Qt::NoFocus);
        place();
    }
    void setLines(const QList<Line> &lines, const QString &empty = {}) {
        lines_ = lines;
        if (!empty.isNull()) empty_ = empty;
        QStringList all;
        for (const Line &l : lines_) {
            QStringList one;
            for (int i = 0; i < l.cells.size(); ++i) {
                const QString text = QString(l.cells.at(i).strong + QLatin1Char(' ') + l.cells.at(i).quiet).trimmed();
                one << (i && !headers_.value(i).isEmpty() ? headers_.at(i) + QStringLiteral(": ") + text : text);
            }
            all << one.join(QStringLiteral(", "));
        }
        setAccessibleDescription(all.isEmpty() ? empty_ : all.join(QStringLiteral("; ")));
        place();
        update();
    }
    void setCompact(bool on) { compact_ = on; place(); }
    /// Text instead of numbers: the second column starts at its left edge.
    void setText() { text_ = true; }
    QSize sizeHint() const override { return {300, minimumHeight()}; }
    QSize minimumSizeHint() const override { return {120, minimumHeight()}; }
protected:
    void changeEvent(QEvent *e) override { QWidget::changeEvent(e); if (e->type() == QEvent::FontChange) place(); }
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip) {
            const auto *help = static_cast<QHelpEvent *>(e);
            const int i = (help->pos().y() - head()) / tall();
            if (help->pos().y() < head() || i >= lines_.size()) { QToolTip::hideText(); return true; }
            const Line &l = lines_.at(i);
            QStringList text{QString(l.cells.value(0).strong + QLatin1Char(' ') + l.cells.value(0).quiet).trimmed()};
            if (!l.tip.isEmpty()) text << l.tip;
            QToolTip::showText(help->globalPos(), text.join(QLatin1Char('\n')), this);
            return true;
        }
        return QWidget::event(e);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QFont plain = font(), small = smallFont(plain), bold = strongFont(plain);
        const QFontMetrics sm(small), bm(bold);
        if (lines_.isEmpty()) {
            p.setPen(dials::token(theme::MUTED));
            p.drawText(rect(), int(Qt::AlignLeft | Qt::AlignVCenter) | Qt::TextWordWrap, empty_);
            return;
        }
        int columns = int(headers_.size());
        for (const Line &l : std::as_const(lines_)) columns = std::max(columns, int(l.cells.size()));
        const double first = columns > 1 ? width() * share_ : width(), other = columns > 1 ? (width() - first) / (columns - 1) : 0;
        const auto column = [&](int c, double y, double h) { return c ? QRectF(first + (c - 1) * other + 6, y, other - 6, h) : QRectF(0, y, first - 6, h); };
        if (head()) {
            p.setFont(small);
            p.setPen(dials::token(theme::FG_DIM));
            for (int c = 0; c < headers_.size(); ++c)
                p.drawText(column(c, 0, head() - 4), int(c ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, sm.elidedText(headers_.at(c), Qt::ElideRight, int(column(c, 0, 0).width())));
        }
        for (int i = 0; i < lines_.size(); ++i) {
            const Line &l = lines_.at(i);
            const double y = head() + i * tall();
            if (i || head()) {
                p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.08), 1));
                p.drawLine(QPointF(0, y + 0.5), QPointF(width(), y + 0.5));
            }
            const QRectF name = column(0, y, tall());
            double left = name.left();
            if (l.ink) {
                p.setPen(Qt::NoPen);
                p.setBrush(dials::token(*l.ink));
                p.drawRoundedRect(QRectF(left, name.center().y() - 4, 8, 8), 3, 3);
                left += 16;
            }
            const Cell &main = l.cells.constFirst();
            const int room = int(name.right() - left), wide = std::min(room, bm.horizontalAdvance(main.strong) + 2);
            p.setFont(bold);
            p.setPen(dials::token(theme::FG));
            p.drawText(QRectF(left, y, wide, tall()), Qt::AlignLeft | Qt::AlignVCenter, bm.elidedText(main.strong, Qt::ElideRight, wide));
            if (room - wide > 40 && !main.quiet.isEmpty()) {
                p.setFont(small);
                p.setPen(dials::token(theme::FG_DIM));
                p.drawText(QRectF(left + wide + 6, y, room - wide - 6, tall()), Qt::AlignLeft | Qt::AlignVCenter, sm.elidedText(main.quiet, Qt::ElideRight, room - wide - 6));
            }
            for (int c = 1; c < l.cells.size(); ++c) {
                QRectF box = column(c, y, tall());
                if (c == 1 && l.bar) {
                    const double text = bm.horizontalAdvance(QStringLiteral("100")) + sm.horizontalAdvance(QStringLiteral("%")) + 14;
                    const QRectF rail(box.left() + 10, box.center().y() - 4, std::max(8.0, box.width() - 10 - text), 8);
                    p.setPen(Qt::NoPen);
                    p.setBrush(dials::pit());
                    p.drawRoundedRect(rail, 4, 4);
                    QRectF lit = rail;
                    lit.setWidth(std::max(8.0, rail.width() * std::clamp(*l.bar, 0.0, 1.0)));
                    p.setBrush(dials::alpha(dials::token(theme::PURPLE), 0.85));
                    if (*l.bar > 0) p.drawRoundedRect(lit, 4, 4);
                    box.setLeft(rail.right() + 6);
                }
                if (text_) {
                    p.setFont(small);
                    p.setPen(dials::token(theme::FG_DIM));
                    p.drawText(box, Qt::AlignLeft | Qt::AlignVCenter, sm.elidedText(l.cells.at(c).quiet, Qt::ElideRight, int(box.width())));
                } else paintAmount(p, box, l.cells.at(c).strong, l.cells.at(c).quiet, plain);
            }
        }
    }
private:
    int tall() const { return fontMetrics().height() + (compact_ ? 8 : 16); }
    int head() const { return lines_.isEmpty() || headers_.join(QString()).isEmpty() ? 0 : fontMetrics().height() + 8; }
    void place() {
        const int need = lines_.isEmpty() ? 2 * fontMetrics().height() + 8 : head() + int(lines_.size()) * tall();
        if (minimumHeight() == need && maximumHeight() == need) return;
        setFixedHeight(need);
        updateGeometry();
    }
    QStringList headers_;
    QString empty_;
    double share_;
    QList<Line> lines_;
    bool compact_ = false, text_ = false;
};

// ── List ────────────────────────────────────────────────────────────────────

class List final : public QWidget {
public:
    using Say = std::function<QString(double)>;
    List(const char *const &ink, Say say, int least = 5, int most = 12) : chart_(new BarChart), empty_(cards::remark(pressNow())), say_(std::move(say)), least_(least), most_(most) {
        auto *column = new QVBoxLayout(this);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(0);
        chart_->setInCard(&ink, 160);
        chart_->hide();
        column->addWidget(empty_);
        column->addWidget(chart_);
        column->addStretch(1);
        setSizePolicy(QSizePolicy::Expanding, least == most ? QSizePolicy::Fixed : QSizePolicy::Expanding);
    }
    void setRows(const QList<Row> &rows, const QString &empty) {
        rows_ = rows;
        empty_->setText(empty);
        empty_->setVisible(rows.isEmpty());
        chart_->setVisible(!rows.isEmpty());
        shown_ = 0;
        place();
    }
    void setAccessible(const QString &name) { chart_->setAccessibleName(name); }
    QSize minimumSizeHint() const override { return {160, (rows_.isEmpty() ? 2 : least_ == most_ ? std::min(int(rows_.size()), least_) : least_) * BarChart::rowHeight(fontMetrics()) + 4}; }
    QSize sizeHint() const override { return minimumSizeHint(); }
protected:
    void resizeEvent(QResizeEvent *) override { place(); }
private:
    void place() {
        if (rows_.isEmpty()) { updateGeometry(); return; }
        const int fit = std::clamp((height() - 4) / BarChart::rowHeight(fontMetrics()), least_, most_);
        if (fit == shown_) return;
        shown_ = fit;
        QVector<BarChart::Bar> bars;
        for (const Row &r : shorten(rows_, fit, say_)) bars << BarChart::Bar{r.name, r.value, r.text.isEmpty() ? say_(r.value) : r.text, r.tip};
        chart_->setBars(bars);
        updateGeometry();
    }
    BarChart *chart_;
    QLabel *empty_;
    Say say_;
    QList<Row> rows_;
    const int least_, most_;
    int shown_ = 0;
};

// ── Trend ───────────────────────────────────────────────────────────────────

class Trend final : public QWidget {
public:
    Trend(const QString &unit, const QString &first, const QString &second = {}, const char *const &ink = theme::INFO, const char *const &other = theme::PURPLE)
        : chart_(new LineChart), unit_(unit), second_(second), other_(&other) {
        auto *column = new QVBoxLayout(this);
        column->setContentsMargins(0, 0, 0, 0);
        chart_->setMinimumHeight(170);
        chart_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        chart_->setAccent(&ink);
        chart_->setLineName(first);
        chart_->setAccessibleName(first);
        chart_->setEmptyText(pressNow());
        column->addWidget(chart_);
        clock_.start();
    }
    void setFromZero() { chart_->setFromZero(true); }
    /// Said while there is no sample at all.
    void setMissing(const QString &why) { if (points_.isEmpty()) chart_->setEmptyText(why); }
    void setMarks(const QList<QPair<QString, double>> &marks) { marks_ = marks; }
    void push(double a, std::optional<double> b, double interval) {
        const double at = double(clock_.elapsed()) / 1000;
        const bool gap = !points_.isEmpty() && at - points_.last().x > limits::HISTORY_BREAK * std::max(1.0, interval);
        points_.append({at, a, now(), gap});
        others_.append({at, b.value_or(0), now(), gap || !b});
        if (points_.size() > 120) { points_.removeFirst(); others_.removeFirst(); }
        if (points_.size() < 2) { chart_->setEmptyText(Words::tr("Turn on “Every %1 s” to see it over time.").arg(measurementviews::locale().toString(interval, 'g', 3))); return; }
        QVector<LineChart::Reference> lines;
        if (!second_.isEmpty()) lines.append({others_, *other_, Qt::SolidLine, false, second_});
        static const char *const *const inks[] = {&theme::OK, &theme::WARN};
        for (int i = 0; i < marks_.size(); ++i)
            lines.append({{{points_.first().x, marks_.at(i).second, {}}, {points_.last().x, marks_.at(i).second, {}}}, *inks[i % 2], Qt::DashLine, false, marks_.at(i).first});
        chart_->setReferences(lines);
        chart_->setPoints(points_, unit_);
    }
private:
    LineChart *chart_;
    const QString unit_, second_;
    const char *const *other_;
    QVector<LineChart::Point> points_, others_;
    QList<QPair<QString, double>> marks_;
    QElapsedTimer clock_;
};

// ── F2FS volumes ────────────────────────────────────────────────────────────

class Volumes final : public QWidget {
public:
    Volumes() { setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
    void set(const QList<Volume> &volumes) {
        volumes_ = volumes;
        QStringList all;
        for (const Volume &v : volumes_) all << name(v) + QStringLiteral(": ") + state(v) + QStringLiteral(", ") + words(v);
        setAccessibleDescription(all.join(QStringLiteral("; ")));
        setFixedHeight(std::max(1, int(volumes_.size()) * tall()));
        updateGeometry();
        update();
    }
protected:
    void changeEvent(QEvent *e) override { QWidget::changeEvent(e); if (e->type() == QEvent::FontChange) set(volumes_); }
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip) {
            const auto *help = static_cast<QHelpEvent *>(e);
            const int i = help->pos().y() / tall();
            if (i < 0 || i >= volumes_.size()) return true;
            const Volume &v = volumes_.at(i);
            QToolTip::showText(help->globalPos(), Words::tr("Free blocks %1%, partly filled %2%, full %3%.\nF2FS writes fastest into whole free blocks (2 MiB each).")
                .arg(number(v.percent(double(v.free.value_or(0)))), number(v.percent(double(v.partly.value_or(0)))), number(v.percent(full(v)))), this);
            return true;
        }
        return QWidget::event(e);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QFont small = smallFont(font()), bold = strongFont(font());
        const QFontMetrics sm(small), bm(bold), fm(font());
        for (int i = 0; i < volumes_.size(); ++i) {
            const Volume &v = volumes_.at(i);
            const double y = i * tall();
            p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.08), 1));
            p.drawLine(QPointF(0, y + 0.5), QPointF(width(), y + 0.5));
            const QRectF line(0, y + 6, width(), fm.height() + 6);
            const bool bad = fragmented(v);
            const QString said = state(v);
            const double pill = sm.horizontalAdvance(said) + 20;
            const QRectF box(width() - pill, line.top(), pill, line.height());
            const QColor ink = dials::token(bad ? theme::WARN : theme::OK);
            p.setPen(QPen(dials::alpha(ink, 0.55), 1));
            p.setBrush(dials::alpha(ink, 0.14));
            p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
            p.setFont(small);
            p.setPen(dials::token(theme::FG));
            p.drawText(box, Qt::AlignCenter, said);
            const int room = int(box.left()) - 8, wide = std::min(room, bm.horizontalAdvance(name(v)) + 2);
            p.setFont(bold);
            p.drawText(QRectF(0, line.top(), wide, line.height()), Qt::AlignLeft | Qt::AlignVCenter, bm.elidedText(name(v), Qt::ElideMiddle, wide));
            p.setFont(small);
            p.setPen(dials::token(theme::FG_DIM));
            if (room - wide > 40)
                p.drawText(QRectF(wide + 6, line.top(), room - wide - 6, line.height()), Qt::AlignLeft | Qt::AlignVCenter,
                           sm.elidedText((v.mount.isEmpty() ? QString() : v.device + QStringLiteral(" · ")) + Words::tr("%1 GiB").arg(number(double(v.size) / (1 << 30))), Qt::ElideRight, room - wide - 6));
            const QRectF rail(0, line.bottom() + 6, width(), 14);
            QPainterPath round;
            round.addRoundedRect(rail, 7, 7);
            p.save();
            p.setClipPath(round);
            p.fillRect(rail, dials::alpha(dials::token(theme::MUTED), 0.55));
            const double open = rail.width() * v.percent(double(v.free.value_or(0))) / 100, part = rail.width() * v.percent(double(v.partly.value_or(0))) / 100;
            p.fillRect(QRectF(0, rail.top(), open, rail.height()), dials::alpha(dials::token(theme::OK), 0.9));
            p.fillRect(QRectF(open, rail.top(), part, rail.height()), dials::alpha(dials::token(theme::WARN), 0.6));
            p.fillRect(QRectF(open - 1, rail.top(), 2, rail.height()), dials::token(theme::BG1));
            p.fillRect(QRectF(open + part - 1, rail.top(), 2, rail.height()), dials::token(theme::BG1));
            p.restore();
            p.drawText(QRectF(0, rail.bottom() + 3, width(), sm.height() + 2), Qt::AlignLeft | Qt::AlignVCenter, sm.elidedText(words(v), Qt::ElideRight, width()));
        }
    }
private:
    static double full(const Volume &v) { return std::max(0.0, v.segments() - double(v.free.value_or(0)) - double(v.partly.value_or(0))); }
    static bool fragmented(const Volume &v) { return v.free && v.percent(double(*v.free)) < limits::FREE_SEGMENTS; }
    static QString name(const Volume &v) { return v.mount.isEmpty() ? v.device : v.mount; }
    static QString state(const Volume &v) { return !v.free ? Words::tr("not readable") : fragmented(v) ? Words::tr("fragmented") : Words::tr("in order"); }
    static QString words(const Volume &v) {
        QStringList out;
        if (v.free) out << Words::tr("%1 GiB in whole free blocks").arg(figures(double(*v.free) / 512));
        if (v.writtenKb) out << Words::tr("%1 GiB written since it was made").arg(number(double(*v.writtenKb) / (1 << 20)));
        return out.join(QStringLiteral(" · "));
    }
    int tall() const { return fontMetrics().height() + 6 + 6 + 6 + 14 + 3 + fontMetrics().height() + 8; }
    QList<Volume> volumes_;
};

// ── USB power ───────────────────────────────────────────────────────────────

/// When each device slept and when it was awake during a capture.
class Lanes final : public QWidget {
public:
    Lanes(const QList<Lane> &lanes, double seconds) : lanes_(lanes), seconds_(std::max(1.0, seconds)) {
        QStringList all;
        for (const Lane &l : lanes_) {
            int sleeps = 0;
            for (const auto &s : l.steps) sleeps += !s.second;
            all << Words::tr("%1 went to sleep %2 times").arg(l.device).arg(sleeps);
        }
        setAccessibleDescription(all.join(QStringLiteral("; ")));
        setFixedHeight(int(lanes_.size()) * 24);
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double from = std::min(140.0, width() * 0.25), wide = width() - from;
        for (int i = 0; i < lanes_.size(); ++i) {
            const Lane &l = lanes_.at(i);
            const double y = i * 24;
            p.setPen(dials::token(theme::FG_DIM));
            p.drawText(QRectF(0, y, from - 8, 24), Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(l.device, Qt::ElideMiddle, int(from) - 8));
            p.setPen(Qt::NoPen);
            p.setBrush(dials::pit());
            p.drawRoundedRect(QRectF(from, y + 7, wide, 10), 4, 4);
            const auto piece = [&](double a, double b, bool awake) {
                p.setBrush(dials::alpha(dials::token(awake ? theme::OK : theme::PURPLE), awake ? 0.75 : 0.45));
                p.drawRoundedRect(QRectF(from + wide * std::clamp(a / seconds_, 0.0, 1.0), y + 7, std::max(2.0, wide * (std::min(b, seconds_) - a) / seconds_), 10), 4, 4);
            };
            double at = 0;
            std::optional<bool> awake;
            for (const auto &step : l.steps) {
                if (awake.value_or(!step.second) != step.second || !awake) piece(at, step.first, awake.value_or(!step.second));
                at = step.first;
                awake = step.second;
            }
            if (awake) piece(at, seconds_, *awake);
        }
    }
private:
    const QList<Lane> lanes_;
    const double seconds_;
};

// ── Test packets ────────────────────────────────────────────────────────────

class Packets final : public QWidget {
public:
    Packets() { setFixedHeight(76); hide(); }
    void set(const Probe &probe) {
        probe_ = probe;
        QStringList all;
        for (qsizetype i = 0; i < probe.replies.size(); ++i) all << (probe.replies.at(i) ? Words::tr("%1 ms").arg(figures(*probe.replies.at(i))) : Words::tr("lost"));
        setAccessibleDescription(all.join(QStringLiteral(", ")));
        show();
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qsizetype n = probe_.replies.size();
        if (!n) return;
        const double step = std::min(120.0, double(width()) / double(n)), size = 30;
        for (qsizetype i = 0; i < n; ++i) {
            const auto &r = probe_.replies.at(i);
            const QPointF c(step * (double(i) + 0.5), 20);
            if (i) {
                p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.12), 2));
                p.drawLine(QPointF(c.x() - step + size / 2 + 3, c.y()), QPointF(c.x() - size / 2 - 3, c.y()));
            }
            const QColor ink = dials::token(r ? theme::OK : theme::DANGER);
            p.setPen(QPen(ink, 1.6));
            p.setBrush(dials::alpha(ink, 0.16));
            p.drawEllipse(c, size / 2, size / 2);
            p.setPen(QPen(ink, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (r) p.drawPolyline(QPolygonF{c + QPointF(-5, 0.5), c + QPointF(-1.5, 4), c + QPointF(6, -4.5)});
            else { p.drawLine(c + QPointF(-4.5, -4.5), c + QPointF(4.5, 4.5)); p.drawLine(c + QPointF(4.5, -4.5), c + QPointF(-4.5, 4.5)); }
            p.setPen(dials::token(r ? theme::FG : theme::DANGER));
            p.drawText(QRectF(c.x() - step / 2, 42, step, 24), Qt::AlignCenter, r ? Words::tr("%1 ms").arg(figures(*r)) : Words::tr("lost"));
        }
    }
private:
    Probe probe_;
};

// ── Board ───────────────────────────────────────────────────────────────────

namespace {
constexpr int CARD_LEAST = 500;

/// A list that is seldom needed, folded away under its name.
QWidget *folded(QVBoxLayout *into, const QString &name, QWidget *panel) {
    auto *box = new QWidget;
    auto *column = new QVBoxLayout(box);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(theme::GAP_XS);
    column->addWidget(experimentalui::disclosure(name, panel));
    column->addWidget(panel);
    into->addWidget(box);
    return box;
}
void rename(QWidget *box, const QString &name) { box->findChild<QToolButton *>(QString(), Qt::FindDirectChildrenOnly)->setText(name); }

QScrollArea *scrolling(QWidget *inner, int least, int most = QWIDGETSIZE_MAX) {
    auto *area = new QScrollArea;
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 6, 0);
    column->addWidget(inner);
    column->addStretch(1);
    area->setWidget(page);
    area->setMinimumHeight(least);
    if (most != QWIDGETSIZE_MAX) area->setMaximumHeight(most);
    return area;
}

QList<CoreGrid::Cell> cells(const QList<CoreValue> &values, const QString &unit, double alarm, int decimals = 0) {
    QList<CoreGrid::Cell> out;
    for (const CoreValue &v : values) {
        QStringList cpus;
        for (const int c : v.core.cpus) cpus << QString::number(c);
        out << CoreGrid::Cell{Words::tr("Core %1").arg(v.core.number), v.core.group, v.value, v.value ? number(*v.value, decimals) + QLatin1Char(' ') + unit : QString(),
                              Words::tr("Processor threads %1").arg(cpus.join(QStringLiteral(", "))), v.value && *v.value >= alarm, QStringLiteral("C%1").arg(v.core.number)};
    }
    return out;
}
}  // namespace

Board::Board(QWidget *parent) : QWidget(parent), tiles_(new pageparts::ReadingTiles), column_(new QVBoxLayout(this)), grid_(new cards::Grid(CARD_LEAST, 2)) {
    setNumbers(measurementviews::locale());
    column_->setContentsMargins(0, 0, 0, 0);
    column_->setSpacing(theme::GAP_S);
    column_->addWidget(tiles_);
    column_->addWidget(grid_, 1);
}

int Board::tile(const QString &name, Picture picture, const QString &hint, bool second) {
    Tile t{nullptr, nullptr, nullptr, hint};
    QWidget *shown = nullptr;
    if (picture == Picture::Ring) shown = t.ring = new dials::Ring(theme::INFO, 50);
    if (picture == Picture::Trace) shown = t.trace = pageparts::ReadingTiles::trace(livetiles::Sparkline::Series::Cpu);
    if (second) t.trace->setInk(theme::PURPLE);
    t.value = static_cast<pageparts::ReadingTiles *>(tiles_)->add(name, shown, hint);
    t.value->setTextFormat(Qt::RichText);
    t.value->setMinimumWidth(1);
    values_ << t;
    return int(values_.size()) - 1;
}

void Board::put(int i, const QString &big, const QString &aside, const QString &tip) {
    const Tile &t = values_.at(i);
    t.value->setText(big.toHtmlEscaped() + (aside.isEmpty() ? QString() : QStringLiteral("<span style='font-size:8pt; font-weight:400;'> %1</span>").arg(aside.toHtmlEscaped())));
    t.value->parentWidget()->setToolTip(tip.isEmpty() ? t.hint : t.hint.isEmpty() ? tip : tip + QLatin1Char('\n') + t.hint);
}

void Board::ring(int i, std::optional<double> share) {
    if (auto *r = values_.at(i).ring) r->setValue(share, share ? QStringLiteral("%1%").arg(int(std::round(*share * 100))) : QString());
}
void Board::trace(int i, double value) { if (auto *t = values_.at(i).trace) t->push(value); }

cards::Card *Board::card(const QString &name, const QString &aside, bool growing) {
    auto *c = new cards::Card(name, aside);
    if (growing) c->setMinimumHeight(220);
    grid_->add(c, growing);
    return c;
}

// ── 0 Storage ───────────────────────────────────────────────────────────────

StorageBoard::StorageBoard() {
    tile(Words::tr("Reading"), Picture::Trace);
    tile(Words::tr("Writing"), Picture::Trace, {}, true);
    tile(Words::tr("Busiest drive"), Picture::Ring, Words::tr("The ring shows how much of the time the drive had something to do."));
    tile(Words::tr("Mean wait"), Picture::None, Words::tr("From the request to the answer of the drive, on average."));
    tile(Words::tr("Waiting requests"));
    tile(Words::tr("Programs held up"), Picture::None, Words::tr("How much of the last ten seconds at least one program stood still because of a drive."));
    auto *first = card(Words::tr("Read and write over time"), {}, true);
    first->body()->addWidget(trend_ = new Trend(QStringLiteral("MB/s"), Words::tr("reading"), Words::tr("writing")), 1);
    trend_->setFromZero();
    auto *second = card(Words::tr("Who is writing"), Words::tr("since the last reading"), true);
    const auto rate = [](double v) { return v >= 1e5 ? Words::tr("%1 MB/s").arg(number(v / 1e6, 1)) : Words::tr("%1 kB/s").arg(number(std::ceil(v / 1e3))); };
    second->body()->addWidget(writers_ = new List(theme::PURPLE, rate), 1);
    writers_->setAccessible(Words::tr("Who is writing"));
    second->body()->addWidget(cards::remark(Words::tr("Bytes that programs sent to the drives, for all drives together. “Trace writes” in More actions names the exact thread.")));
    auto *third = card(Words::tr("Drives"), {}, false);
    const QStringList heads{QString(), Words::tr("Reading"), Words::tr("Writing"), Words::tr("Read wait"), Words::tr("Write wait"), Words::tr("Queue")};
    third->body()->addWidget(drives_ = new Table(heads));
    apartKey_ = folded(third->body(), Words::tr("Virtual devices"), apart_ = new Table(heads));
    apart_->setCompact(true);
    apartKey_->hide();
    third->body()->addStretch(1);
    auto *fourth = card(Words::tr("Space on F2FS volumes"), {}, false);
    fourth->addKey(new Legend({{Words::tr("free blocks"), &theme::OK}, {Words::tr("partly filled"), &theme::WARN}, {Words::tr("full"), &theme::MUTED}}));
    fourth->body()->addWidget(volumes_ = new Volumes);
    fourth->body()->addStretch(1);
    volumesCard_ = fourth;
    fourth->hide();

    results_ = new cards::Grid(CARD_LEAST, 2);
    auto *ssd = new cards::Card(Words::tr("What the SSD really wrote"));
    ssd_ = new QVBoxLayout;
    ssd_->setSpacing(theme::GAP_XS);
    ssd->body()->addLayout(ssd_);
    ssd->body()->addStretch(1);
    results_->add(ssdCard_ = ssd);
    const auto data = [](double v) { return bytes(v); };
    auto *submitted = new cards::Card(Words::tr("Threads that wrote"), Words::tr("in the trace"));
    submitted->body()->addWidget(submitted_ = new List(theme::PURPLE, data, 6, 6));
    submitted->body()->addStretch(1);
    results_->add(submittedCard_ = submitted);
    auto *dirtied = new cards::Card(Words::tr("Threads that left data to write later"), Words::tr("in the trace"));
    dirtied->body()->addWidget(dirtied_ = new List(theme::INFO, [](double v) { return Words::tr("%1 times").arg(number(v)); }, 6, 6));
    dirtied->body()->addStretch(1);
    results_->add(dirtiedCard_ = dirtied);
    for (QWidget *w : {ssdCard_, submittedCard_, dirtiedCard_}) w->hide();
    results_->hide();
    column_->addWidget(results_);
}

void StorageBoard::present(const Storage &s) {
    put(0, s.compared ? figures(s.read) : NONE, s.compared ? QStringLiteral("MB/s") : QString());
    put(1, s.compared ? figures(s.write) : NONE, s.compared ? QStringLiteral("MB/s") : QString());
    const bool busy = s.compared && s.busiest >= 0;
    put(2, busy ? s.drives.at(s.busiest).drive.name : NONE, {}, busy ? s.drives.at(s.busiest).drive.model : QString());
    ring(2, busy ? std::optional(s.drives.at(s.busiest).busy / 100) : std::nullopt);
    put(3, s.wait ? figures(*s.wait) : NONE, s.wait ? Words::tr("ms per request") : QString(), s.wait || !s.compared ? QString() : Words::tr("Nothing was read or written."));
    put(4, QString::number(s.waiting), Words::tr("in flight"));
    put(5, s.held ? number(*s.held, 1) : NONE, s.held ? Words::tr("% of the time") : QString(), s.held ? QString() : Words::tr("I/O pressure is not available in this kernel (CONFIG_PSI)."));
    if (s.compared) {
        trace(0, s.read);
        trace(1, s.write);
        trend_->push(s.read, s.write, interval_);
        writers_->setRows(s.writers, Words::tr("Nobody wrote to the drives."));
    }
    const auto lines = [&s](const QList<DriveRate> &drives) {
        QList<Table::Line> out;
        const auto wait = [](std::optional<double> v) { return v ? Table::Cell{figures(*v), QStringLiteral("ms")} : Table::Cell{NONE}; };
        for (const DriveRate &d : drives) {
            const auto speed = [&s](double v) { return s.compared ? Table::Cell{figures(v), QStringLiteral("MB/s")} : Table::Cell{NONE}; };
            out << Table::Line{{{d.drive.name, d.drive.model}, speed(d.read), speed(d.write), wait(d.readWait), wait(d.writeWait), {s.compared ? number(d.queue, 1) : NONE}},
                               Words::tr("Busy %1% of the time").arg(number(d.busy))};
        }
        return out;
    };
    drives_->setLines(lines(s.drives), Words::tr("No drives found."));
    apart_->setLines(lines(s.apart));
    rename(apartKey_, Words::tr("Virtual devices (%1)").arg(s.apart.size()));
    apartKey_->setVisible(!s.apart.isEmpty());
    volumes_->set(s.volumes);
    volumesCard_->setVisible(!s.volumes.isEmpty());
}

void StorageBoard::showSsd(const QList<SsdWrites> &drives, const QStringList &remarks) {
    while (auto *item = ssd_->takeAt(0)) { delete item->widget(); delete item; }
    for (const SsdWrites &w : drives) {
        auto *name = cards::remark(w.drive);
        auto *said = new QLabel(sentence(w));
        said->setWordWrap(true);
        auto *bars = new List(theme::PURPLE, [](double v) { return bytes(v); }, 2, 2);
        bars->setRows({{Words::tr("From the computer"), w.host, bytes(w.host)}, {Words::tr("Into the flash"), w.nand, bytes(w.nand)}}, {});
        for (QWidget *part : std::initializer_list<QWidget *>{said, name, bars}) ssd_->addWidget(part);
    }
    for (const QString &r : remarks) ssd_->addWidget(cards::remark(r));
    ssdCard_->show();
    results_->show();
}

void StorageBoard::showTrace(const QJsonObject &reply) {
    submitted_->setRows(traced(reply, QStringLiteral("writes")), Words::tr("None seen in the trace."));
    dirtied_->setRows(traced(reply, QStringLiteral("dirty")), Words::tr("None seen in the trace."));
    submittedCard_->show();
    dirtiedCard_->show();
    results_->show();
}

// ── 1 Scheduler and interrupts ──────────────────────────────────────────────

SchedulerBoard::SchedulerBoard() {
    tile(Words::tr("CPU load"), Picture::Ring);
    tile(Words::tr("Busiest core"));
    tile(Words::tr("Interrupts"), Picture::Trace);
    tile(Words::tr("Busiest interrupt"));
    tile(QStringLiteral("irqbalance"), Picture::None, Words::tr("A service that spreads interrupts over the cores. It can overwrite a manual choice."));
    tile(Words::tr("Scheduler"));
    auto *first = card(Words::tr("Load of each core"), {}, true);
    first->body()->addWidget(cores_ = new CoreGrid, 1000);
    cores_->setRoomy();
    first->body()->addWidget(cards::remark(Words::tr("Stronger colour = more to do. The busier thread of a core counts.")));
    first->body()->addStretch(1);
    auto *second = card(Words::tr("Busiest interrupts"), Words::tr("since the last reading"), true);
    second->body()->addWidget(interrupts_ = new List(theme::INFO, [](double v) { return Words::tr("%1 per second").arg(figures(v)); }), 1);
    interrupts_->setAccessible(Words::tr("Busiest interrupts"));
    auto *third = card(Words::tr("Where interrupts run"), {}, false);
    third->body()->addWidget(places_ = new Table({QString(), Words::tr("Handled by"), Words::tr("Would fit better")}, 0.46));
    third->body()->addWidget(advice_ = cards::remark());
    advice_->hide();
    third->body()->addStretch(1);
    auto *fourth = card(Words::tr("Scheduler of this kernel"), {}, false);
    fourth->body()->addWidget(evidence_ = cards::remark(pressNow()));
    optionsKey_ = folded(fourth->body(), Words::tr("Kernel options"), options_ = new Table({}, 0.7));
    options_->setCompact(true);
    optionsKey_->hide();
    fourth->body()->addStretch(1);
}

void SchedulerBoard::present(const Scheduling &s) {
    put(0, s.compared ? number(s.load) : NONE, s.compared ? QStringLiteral("%") : QString());
    ring(0, s.compared ? std::optional(s.load / 100) : std::nullopt);
    const bool any = s.compared && s.busiest >= 0;
    put(1, any ? number(*s.cores.at(s.busiest).value) : NONE, any ? Words::tr("% on core %1").arg(s.cores.at(s.busiest).core.number) : QString());
    put(2, s.compared ? number(s.perSecond) : NONE, s.compared ? Words::tr("per second") : QString());
    if (s.compared) trace(2, s.perSecond);
    const bool one = !s.interrupts.isEmpty();
    put(3, one ? s.interrupts.constFirst().tip.section(' ', -1) : NONE, one ? Words::tr("%1 per second").arg(figures(s.interrupts.constFirst().value)) : QString(), one ? s.interrupts.constFirst().name : QString());
    put(4, s.balanced ? Words::tr("running") : Words::tr("not running"));
    cores_->setCells(cells(s.cores, QStringLiteral("%"), limits::CORE_FULL), 100);
    if (!s.compared) return;
    interrupts_->setRows(s.interrupts, Words::tr("No interrupts were counted."));
    QList<Table::Line> lines;
    bool better = false;
    for (const Placement &p : s.placements) {
        QStringList cpus;
        for (const int c : p.better) cpus << QString::number(c);
        better |= !cpus.isEmpty();
        lines << Table::Line{{{p.name}, {p.group.isEmpty() ? Words::tr("all cores") : p.group, p.group.isEmpty() ? QString() : QStringLiteral("%1%").arg(number(p.share))},
                              {cpus.isEmpty() ? Words::tr("fine") : Words::tr("CPU %1").arg(cpus.join(QStringLiteral(", ")))}}, p.raw};
    }
    places_->setLines(lines, Words::tr("No device interrupts were counted."));
    advice_->setText((better ? Words::tr("The suggestion follows from where the device is connected and which cores had the least to do.") : QString()) +
                     (better && s.balanced ? QLatin1Char(' ') + Words::tr("irqbalance is running and can overwrite a manual choice.") : QString()));
    advice_->setVisible(better);
}

void SchedulerBoard::setKernel(const QString &name, const QString &evidence, const QStringList &options) {
    put(5, name.isEmpty() ? Words::tr("Not confirmed") : name, {}, evidence);
    evidence_->setText(evidence);
    QList<Table::Line> lines;
    for (const QString &o : options) {
        if (!o.startsWith(QLatin1String("CONFIG_"))) continue;
        const QString value = o.section('=', 1);
        lines << Table::Line{{{o.section('=', 0, 0)}, {value == QLatin1String("y") ? Words::tr("on") : value == QLatin1String("m") ? Words::tr("module") : value}}};
    }
    options_->setLines(lines);
    rename(optionsKey_, Words::tr("Kernel options (%1)").arg(lines.size()));
    optionsKey_->setVisible(!lines.isEmpty());
}

// ── 2 Latency ───────────────────────────────────────────────────────────────

LatencyBoard::LatencyBoard() {
    tile(Words::tr("Mean wait"), Picture::Trace, Words::tr("How long a program that is ready to run waits for a core, on average."));
    tile(Words::tr("Slowest core"));
    tile(Words::tr("Programs held up"), Picture::Ring, Words::tr("How much of the last ten seconds at least one program waited for a free core."));
    tile(Words::tr("Timer ticks"));
    tile(Words::tr("Wake-ups"), Picture::None, Words::tr("Signals of devices that can wake the computer."));
    tile(Words::tr("Busiest softirq"), Picture::None, Words::tr("Background work of the kernel: network, timers, drives."));
    auto *first = card(Words::tr("Wait before running, over time"), {}, true);
    first->body()->addWidget(trend_ = new Trend(QStringLiteral("µs"), Words::tr("all cores"), Words::tr("slowest core"), theme::INFO, theme::WARN), 1);
    trend_->setFromZero();
    auto *second = card(Words::tr("Wait on each core"), {}, true);
    second->body()->addWidget(cores_ = new CoreGrid, 1000);
    cores_->setRoomy();
    second->body()->addWidget(cards::remark(Words::tr("Stronger colour = longer wait. Good: below %1 µs. You notice it from about %2 µs: stutter, crackling sound.")
                                                .arg(number(limits::WAIT_GOOD_US), number(limits::WAIT_FELT_US))));
    second->body()->addWidget(remark_ = cards::remark(Words::tr("These are averages, not the worst case. “Trace latency” in More actions shows the worst waits.")));
    second->body()->addStretch(1);
    auto *third = card(Words::tr("Programs that waited the most"), Words::tr("since the last reading"), false);
    const auto ms = [](double v) { return Words::tr("%1 ms").arg(figures(v)); };
    third->body()->addWidget(programs_ = new List(theme::INFO, ms, 6, 6));
    programs_->setAccessible(Words::tr("Programs that waited the most"));
    third->body()->addStretch(1);
    // One card, two readings, one at a time: it stays as tall as its neighbour whichever is shown, row for row.
    auto *fourth = card(Words::tr("What woke the computer’s devices"), Words::tr("since the last reading"), false);
    const auto keys = [] {
        auto *woke = new QPushButton(Words::tr("Wake-ups")), *kernel = new QPushButton(Words::tr("Kernel work"));
        for (QPushButton *key : {woke, kernel}) { key->setCheckable(true); key->setAutoExclusive(true); }
        woke->setChecked(true);
        return std::pair{woke, kernel};
    };
    const auto [woke, kernel] = keys();
    fourth->addKey(pageparts::rail({woke, kernel}));
    // The neighbour's title line gets the same height from an unseen twin, so the rows of both cards line up.
    const auto [ghostWoke, ghostWork] = keys();
    auto *twin = pageparts::rail({ghostWoke, ghostWork});
    QSizePolicy held = twin->sizePolicy();
    held.setRetainSizeWhenHidden(true);
    twin->setSizePolicy(held);
    twin->setFixedWidth(0);
    third->addKey(twin);
    twin->hide();
    const auto times = [](double v) { return v == 1 ? Words::tr("once") : Words::tr("%1 times").arg(number(v)); };
    fourth->body()->addWidget(wakers_ = new List(theme::PURPLE, times, 6, 6));
    fourth->body()->addWidget(softirqs_ = new List(theme::INFO, [](double v) { return Words::tr("%1 per second").arg(figures(v)); }, 6, 6));
    softirqs_->setAccessible(Words::tr("Background work of the kernel"));
    softirqs_->hide();
    QObject::connect(kernel, &QPushButton::toggled, fourth, [this, fourth](bool on) {
        fourth->setTitle(on ? Words::tr("Background work of the kernel") : Words::tr("What woke the computer’s devices"));
        wakers_->setVisible(!on);
        softirqs_->setVisible(on);
    });
    fourth->body()->addStretch(1);

    results_ = new cards::Grid(CARD_LEAST, 2);
    const auto worst = [](double v) { return v >= 1000 ? Words::tr("%1 ms").arg(figures(v / 1000)) : Words::tr("%1 µs").arg(number(v)); };
    auto *waits = new cards::Card(Words::tr("Longest waits"), Words::tr("worst observed in the trace"));
    waits->body()->addWidget(waits_ = new List(theme::WARN, worst, 8, 8));
    waits->body()->addStretch(1);
    results_->add(waitsCard_ = waits);
    auto *work = new cards::Card(Words::tr("Longest work of the kernel"), Words::tr("worst observed in the trace"));
    work->body()->addWidget(work_ = new List(theme::PURPLE, worst, 8, 8));
    work->body()->addStretch(1);
    results_->add(workCard_ = work);
    results_->hide();
    column_->addWidget(results_);
}

void LatencyBoard::present(const Latency &l) {
    const auto wait = [this](int i, double us, const QString &where) {
        if (us >= 1000) put(i, figures(us / 1000), QStringLiteral("ms") + where);
        else put(i, number(us), QStringLiteral("µs") + where);
    };
    if (l.mean) wait(0, *l.mean, {});
    else put(0, NONE);
    if (l.slowest >= 0) wait(1, *l.cores.at(l.slowest).value, QLatin1Char(' ') + Words::tr("on core %1").arg(l.cores.at(l.slowest).core.number));
    else put(1, NONE);
    put(2, l.held ? number(*l.held, 1) : NONE, l.held ? Words::tr("% of the time") : QString(), l.held ? QString() : Words::tr("CPU pressure is not available in this kernel (CONFIG_PSI)."));
    ring(2, l.held ? std::optional(*l.held / 100) : std::nullopt);
    put(3, l.ticks ? number(*l.ticks) : NONE, l.ticks ? Words::tr("per second") : QString());
    put(4, l.compared ? QString::number(l.wakes) : NONE, l.compared ? Words::tr("since the last reading") : QString());
    const bool soft = !l.softirqs.isEmpty();
    put(5, soft ? l.softirqs.constFirst().name : NONE, soft ? Words::tr("%1 per second").arg(figures(l.softirqs.constFirst().value)) : QString());
    double most = limits::WAIT_GOOD_US;
    for (const CoreValue &v : l.cores) most = std::max(most, std::min(v.value.value_or(0), limits::WAIT_WATCH_US));
    auto grid = cells(l.cores, QStringLiteral("µs"), limits::WAIT_WATCH_US);
    if (l.slowest >= 0) grid[l.slowest].alarm = true;  // the slowest is the one to look at
    cores_->setCells(grid, most);
    if (!l.compared) return;
    if (l.mean) {
        trace(0, *l.mean);
        trend_->push(*l.mean, l.slowest >= 0 ? l.cores.at(l.slowest).value : std::nullopt, interval_);
    }
    else trend_->setMissing(l.counted ? Words::tr("This kernel does not count how long programs wait.") : Words::tr("Scheduler statistics are switched off (kernel.sched_schedstats)."));
    programs_->setRows(l.programs, l.counted ? Words::tr("No program had to wait.") : Words::tr("Scheduler statistics are switched off (kernel.sched_schedstats)."));
    wakers_->setRows(l.wakers, Words::tr("No device gave a wake signal."));
    softirqs_->setRows(l.softirqs, Words::tr("None counted."));
}

void LatencyBoard::showTrace(const QJsonObject &reply) {
    waits_->setRows(traced(reply, QStringLiteral("waits")), Words::tr("None seen in the trace."));
    work_->setRows(traced(reply, QStringLiteral("work")), Words::tr("None seen in the trace."));
    results_->show();
}

// ── 3 Kernel changes ────────────────────────────────────────────────────────

KernelBoard::KernelBoard(QPushButton *save) {
    tile(Words::tr("Running kernel"));
    tile(Words::tr("Baseline kernel"));
    tile(Words::tr("Baseline saved"));
    tile(Words::tr("Missing"));
    tile(Words::tr("New"));
    tile(Words::tr("Unchanged"));
    auto *first = card(Words::tr("No longer there"), {}, true);
    first->body()->addWidget(scrolling(missing_ = new Table({}, 1), 150), 1);
    auto *second = card(Words::tr("New since the baseline"), {}, true);
    second->body()->addWidget(scrolling(added_ = new Table({}, 1), 150), 1);
    for (Table *t : {missing_, added_}) t->setCompact(true);
    auto *foot = cards::remark(Words::tr("Modules and sensors can also come and go with the power mode, with devices you plug in and with drivers that load later."));
    foot->setAlignment(Qt::AlignCenter);
    column_->addWidget(foot);
    auto *start = new QFrame;
    start->setObjectName(QStringLiteral("healthCard"));
    start->setMinimumHeight(220);
    auto *column = new QVBoxLayout(start);
    column->addStretch(1);
    auto *words = new QLabel(Words::tr("Save the present kernel as the baseline, change kernels, then measure again."));
    words->setAlignment(Qt::AlignCenter);
    words->setWordWrap(true);
    column->addWidget(words);
    column->addSpacing(theme::GAP_M);
    column->addWidget(save, 0, Qt::AlignHCenter);
    column->addStretch(1);
    column_->insertWidget(1, start, 1);
    start_ = start;
    start->hide();
}

void KernelBoard::present(const Changes &c) {
    start_->setVisible(!c.saved);
    grid_->setVisible(c.saved);
    put(0, c.running.section('-', 0, 0), c.running.section('-', 1), c.running);
    put(1, c.saved ? c.baseline.section('-', 0, 0) : NONE, c.saved ? c.baseline.section('-', 1) : QString(), c.baseline);
    put(2, c.saved && c.at.isValid() ? measurementviews::locale().toString(c.at.date(), QStringLiteral("d MMM")) : NONE, c.saved && c.at.isValid() ? c.at.toString(QStringLiteral("yyyy, HH:mm")) : QString());
    put(3, c.saved ? QString::number(c.missing.size()) : NONE);
    put(4, c.saved ? QString::number(c.added.size()) : NONE);
    put(5, c.saved ? QString::number(c.same) : NONE);
    const auto lines = [](const QList<Feature> &features, const char *const *ink) {
        QList<Table::Line> out;
        for (const Feature &f : features) out << Table::Line{{{f.name}}, f.raw, {}, ink};
        return out;
    };
    missing_->setLines(lines(c.missing, &theme::WARN), Words::tr("Nothing is missing."));
    added_->setLines(lines(c.added, &theme::OK), Words::tr("Nothing new."));
}

// ── 4 USB ───────────────────────────────────────────────────────────────────

namespace {
const char *const *usbInk(UsbKind kind) {
    switch (kind) {
    case UsbKind::Disconnect: return &theme::WARN;
    case UsbKind::Reset: return &theme::PURPLE;
    case UsbKind::Error: return &theme::DANGER;
    case UsbKind::Power: return &theme::INFO;
    case UsbKind::New: break;
    }
    return &theme::OK;
}
constexpr UsbKind USB_KINDS[] = {UsbKind::Disconnect, UsbKind::Reset, UsbKind::Error, UsbKind::Power, UsbKind::New};
QString dayOf(const UsbEvent &e) { return e.time.left(10); }
QString powerState(const QString &state) {
    return state == QLatin1String("active") ? Words::tr("awake") : state == QLatin1String("suspended") ? Words::tr("asleep") : state.isEmpty() ? NONE : state;
}
}  // namespace

UsbBoard::UsbBoard() {
    tile(Words::tr("Connected devices"));
    tile(Words::tr("Problems logged"));
    tile(Words::tr("Disconnects"));
    tile(Words::tr("Resets"));
    tile(Words::tr("Errors"));
    tile(Words::tr("Last event"));
    auto *first = card(Words::tr("Events day by day"), {}, true);
    QList<Legend::Part> parts;
    QMap<QString, const char *const *> colours;
    for (const UsbKind k : USB_KINDS) { parts << Legend::Part{usbKind(k), usbInk(k)}; colours.insert(usbKind(k), usbInk(k)); }
    first->body()->addWidget(new Legend(parts));
    first->body()->addWidget(days_ = new DayBars, 1);
    days_->setColours(colours);
    days_->setMinimumHeight(130);
    days_->setAccessibleName(Words::tr("Events day by day"));
    first->body()->addWidget(noDays_ = cards::remark(pressNow()), 1);
    noDays_->setAlignment(Qt::AlignCenter);
    days_->hide();
    connect(days_, &DayBars::dayClicked, this, [this](const QString &day) { day_ = day == day_ ? QString() : day; list(); });
    auto *second = card(Words::tr("Devices"), {}, true);
    auto *inner = new QWidget;
    auto *column = new QVBoxLayout(inner);
    column->setContentsMargins(0, 0, 0, 0);
    const QStringList heads{QString(), Words::tr("Port"), Words::tr("State"), Words::tr("May sleep"), Words::tr("Events")};
    column->addWidget(devices_ = new Table(heads, 0.44));
    hubsKey_ = folded(column, Words::tr("USB controllers"), hubs_ = new Table(heads, 0.44));
    hubsKey_->hide();
    for (Table *t : {devices_, hubs_}) t->setCompact(true);
    second->body()->addWidget(scrolling(inner, 150), 1);
    second->body()->addWidget(cards::remark(Words::tr("Port numbers can be reused after reconnecting or rebooting.")));
    eventsCard_ = card(Words::tr("Events"), {}, false);
    all_ = new QPushButton(Words::tr("Show all days"));
    all_->hide();
    connect(all_, &QPushButton::clicked, this, [this] { day_.clear(); list(); });
    eventsCard_->addKey(all_);
    eventsCard_->body()->addWidget(scrolling(events_ = new Table({}, 0.3), 190, 190));
    events_->setCompact(true);
    events_->setText();
    auto *fourth = card(Words::tr("USB power captures"), {}, false);
    fourth->addKey(new Legend({{Words::tr("awake"), &theme::OK}, {Words::tr("asleep"), &theme::PURPLE}}));
    auto *held = new QWidget;
    captures_ = new QVBoxLayout(held);
    captures_->setContentsMargins(0, 0, 0, 0);
    captures_->setSpacing(theme::GAP_XS);
    fourth->body()->addWidget(scrolling(held, 190, 190));
    capturesCard_ = fourth;
    fourth->hide();
}

void UsbBoard::list() {
    days_->setSelected(day_);
    all_->setVisible(!day_.isEmpty());
    QList<Table::Line> lines;
    for (qsizetype i = data_.events.size(); i > 0 && lines.size() < 250; --i) {
        const UsbEvent &e = data_.events.at(i - 1);
        if (!day_.isEmpty() && dayOf(e) != day_) continue;
        const auto at = QDateTime::fromString(e.time.left(19).replace(' ', 'T'), Qt::ISODate);
        lines << Table::Line{{{at.isValid() ? measurementviews::locale().toString(at.date(), QStringLiteral("d MMM")) + at.toString(QStringLiteral(" HH:mm")) : e.time, usbKind(e.kind)}, {QString(), e.text}},
                             e.text + QLatin1Char('\n') + Words::tr("Boot %1").arg(e.boot), {}, usbInk(e.kind)};
    }
    eventsCard_->setAside(day_.isEmpty() ? Words::tr("newest first") : measurementviews::locale().toString(QDate::fromString(day_, Qt::ISODate), QStringLiteral("d MMMM")));
    events_->setLines(lines, Words::tr("The saved kernel log has no USB events."));
}

void UsbBoard::present(const Usb &u, const QJsonArray &captures) {
    data_ = u;
    put(0, QString::number(u.devices.size()));
    put(1, QString::number(u.problems), u.problems ? Words::tr("in the saved log") : QString());
    put(2, QString::number(u.disconnects));
    put(3, QString::number(u.resets));
    put(4, QString::number(u.errors));
    if (u.events.isEmpty()) put(5, NONE);
    else {
        const auto at = QDateTime::fromString(u.events.constLast().time.left(19).replace(' ', 'T'), Qt::ISODate);
        put(5, at.toString(QStringLiteral("HH:mm")), measurementviews::locale().toString(at.date(), QStringLiteral("d MMM")), u.events.constLast().text);
    }
    QMap<QString, QMap<QString, int>> byDay;
    for (const UsbEvent &e : u.events) ++byDay[dayOf(e)][usbKind(e.kind)];
    QVector<DayBars::Day> days;
    if (!byDay.isEmpty()) {
        const QDate last = std::max(QDate::currentDate(), QDate::fromString(byDay.lastKey(), Qt::ISODate));
        const QDate first = std::clamp(QDate::fromString(byDay.firstKey(), Qt::ISODate), last.addDays(-29), last.addDays(-6));
        for (QDate d = first; d.isValid() && d <= last; d = d.addDays(1)) { const QString key = d.toString(Qt::ISODate); days.append({key, byDay.value(key)}); }
    }
    days_->setDays(days);
    days_->setVisible(!days.isEmpty());
    noDays_->setText(Words::tr("The saved kernel log has no USB events."));
    noDays_->setVisible(days.isEmpty());
    if (!byDay.contains(day_)) day_.clear();
    const auto lines = [](const QList<UsbDevice> &devices) {
        QList<Table::Line> out;
        for (const UsbDevice &d : devices)
            out << Table::Line{{{d.name.isEmpty() ? Words::tr("Unnamed device") : d.name}, {d.port}, {powerState(d.state)},
                                {d.control == QLatin1String("auto") ? Words::tr("yes") : d.control == QLatin1String("on") ? Words::tr("no") : NONE}, {QString::number(d.events)}}, d.ids};
        return out;
    };
    devices_->setLines(lines(u.devices), Words::tr("No USB devices are connected."));
    hubs_->setLines(lines(u.hubs));
    rename(hubsKey_, Words::tr("USB controllers (%1)").arg(u.hubs.size()));
    hubsKey_->setVisible(!u.hubs.isEmpty());
    while (auto *item = captures_->takeAt(0)) { delete item->widget(); delete item; }
    for (qsizetype i = captures.size(); i > 0; --i) {
        const auto capture = captures.at(i - 1).toObject();
        const auto trace = capture.value(QStringLiteral("trace")).toObject();
        const auto at = QDateTime::fromString(capture.value(QStringLiteral("at")).toString(), Qt::ISODate).toLocalTime();
        const auto found = lanes(trace);
        const int seconds = trace.value(QStringLiteral("seconds")).toInt(10);
        captures_->addWidget(cards::remark(measurementviews::locale().toString(at.date(), QStringLiteral("d MMM")) + at.toString(QStringLiteral(" HH:mm · ")) +
                                           (found.isEmpty() ? Words::tr("No USB runtime power events observed during the capture.") : Words::tr("%1 s").arg(seconds))));
        if (!found.isEmpty()) captures_->addWidget(new Lanes(found, seconds));
    }
    captures_->addStretch(1);
    capturesCard_->setVisible(!captures.isEmpty());
    list();
}

// ── 5 Wi-Fi ─────────────────────────────────────────────────────────────────

WifiBoard::WifiBoard() {
    tile(Words::tr("Signal"), Picture::Ring, Words::tr("−50 dBm or better is full, −90 dBm is none."));
    tile(Words::tr("Receive rate"));
    tile(Words::tr("Send rate"));
    tile(Words::tr("Repeated packets"), Picture::None, Words::tr("Packets that had to be sent again since the last reading."));
    tile(Words::tr("Failed"), Picture::None, Words::tr("Packets that never got through, since the connection began."));
    tile(Words::tr("Network"));
    auto *first = card(Words::tr("Signal over time"), {}, true);
    first->body()->addWidget(signal_ = new Trend(QStringLiteral("dBm"), Words::tr("signal")), 1);
    signal_->setMarks({{Words::tr("good from here"), -60}, {Words::tr("weak from here"), limits::SIGNAL_WATCH}});
    auto *second = card(Words::tr("Speed of the link over time"), {}, true);
    second->body()->addWidget(speed_ = new Trend(QStringLiteral("Mbit/s"), Words::tr("receiving"), Words::tr("sending")), 1);
    speed_->setFromZero();
    auto *third = card(Words::tr("Connection"), {}, false);
    third->body()->addWidget(details_ = new Table({}, 0.4));
    details_->setCompact(true);
    third->body()->addStretch(1);
    auto *fourth = card(Words::tr("Test packets"), {}, false);
    fourth->body()->addWidget(packets_ = new Packets);
    fourth->body()->addWidget(probe_ = cards::remark(Words::tr("“Measure Wi-Fi packet loss” in More actions sends five test packets and shows which come back.")));
    fourth->body()->addStretch(1);
}

void WifiBoard::present(const Wifi &w) {
    const auto best = std::find_if(w.links.cbegin(), w.links.cend(), [](const Link &l) { return l.connected; });
    const Link none;
    const Link &l = best == w.links.cend() ? none : *best;
    const auto speed = [this](int i, std::optional<double> v) { put(i, v ? number(*v) : NONE, v ? QStringLiteral("Mbit/s") : QString()); };
    put(0, l.signal ? QString::number(*l.signal) : NONE, l.signal ? QStringLiteral("dBm") : QString());
    ring(0, l.signal ? std::optional(signalShare(*l.signal)) : std::nullopt);
    speed(1, l.receive);
    speed(2, l.send);
    put(3, l.retried ? number(*l.retried, 1) : NONE, l.retried ? Words::tr("% of what was sent") : QString());
    put(4, l.failed ? measurementviews::locale().toString(*l.failed) : NONE, l.lost && *l.lost ? Words::tr("+%1 since the last reading").arg(*l.lost) : QString());
    put(5, l.network.isEmpty() ? l.connected ? Words::tr("connected") : Words::tr("none") : l.network, band(l.frequency));
    if (l.signal) signal_->push(*l.signal, {}, interval_);
    if (l.receive) speed_->push(*l.receive, l.send, interval_);
    QList<Table::Line> lines;
    for (const Link &one : w.links) {
        const auto add = [&lines](const QString &name, const QString &value, const QString &unit = {}) { if (!value.isEmpty()) lines << Table::Line{{{name}, {value, unit}}}; };
        add(Words::tr("Device"), one.interface, one.connected ? Words::tr("connected") : Words::tr("not connected"));
        if (!one.connected) continue;
        add(Words::tr("Network name"), one.network);
        if (one.frequency) {
            add(Words::tr("Band"), band(one.frequency));
            add(Words::tr("Channel"), QString::number(channel(one.frequency)), Words::tr("%1 MHz").arg(one.frequency));
        }
        if (one.width) add(Words::tr("Channel width"), QString::number(one.width), QStringLiteral("MHz"));
        if (w.links.size() > 1 && one.signal) add(Words::tr("Signal"), QString::number(*one.signal), QStringLiteral("dBm"));
        if (one.packets) add(Words::tr("Packets sent"), measurementviews::locale().toString(*one.packets));
    }
    details_->setLines(lines, Words::tr("No Wi-Fi device was found."));
}

void WifiBoard::showProbe(const std::optional<Probe> &probe, const QString &text) {
    packets_->setVisible(probe.has_value());
    if (!probe) { probe_->setText(text); return; }
    packets_->set(*probe);
    QString said = Words::tr("To %1 through %2.").arg(probe->address, probe->interface);
    if (probe->mean) said += QLatin1Char(' ') + Words::tr("Fastest %1 ms, average %2 ms, slowest %3 ms.").arg(figures(*probe->least), figures(*probe->mean), figures(*probe->most));
    probe_->setText(said + QLatin1Char(' ') + Words::tr("ICMP filtering can also cause missing replies."));
}

// ── 6 PipeWire ──────────────────────────────────────────────────────────────

AudioBoard::AudioBoard() {
    tile(Words::tr("New dropouts"), Picture::Trace, Words::tr("Gaps in the sound since the last reading (XRUNs)."));
    tile(Words::tr("Since PipeWire started"));
    tile(Words::tr("Running streams"));
    tile(Words::tr("Delay"), Picture::None, Words::tr("The time one round of sound lasts: the quantum divided by the rate."));
    tile(Words::tr("Busiest node"));
    tile(Words::tr("Load"), Picture::Ring, Words::tr("How much of each round is used for work. Close to 100% the sound breaks up."));
    auto *first = card(Words::tr("New dropouts over time"), {}, true);
    first->body()->addWidget(trend_ = new Trend({}, Words::tr("new dropouts"), {}, theme::DANGER), 1);
    trend_->setFromZero();
    auto *second = card(Words::tr("Streams"), Words::tr("what is playing or recording"), true);
    auto *inner = new QWidget;
    auto *column = new QVBoxLayout(inner);
    column->setContentsMargins(0, 0, 0, 0);
    column->addWidget(streams_ = new Table({QString(), Words::tr("Load"), Words::tr("Delay"), Words::tr("Dropouts")}, 0.4));
    restingKey_ = folded(column, Words::tr("Not running"), resting_ = new Table({}, 0.7));
    resting_->setCompact(true);
    restingKey_->hide();
    second->body()->addWidget(scrolling(inner, 150), 1);
}

void AudioBoard::present(const Audio &a) {
    put(0, a.compared ? QString::number(a.fresh) : NONE, a.compared ? Words::tr("in %1 s").arg(number(a.seconds)) : QString());
    put(1, measurementviews::locale().toString(a.total), a.total == 1 ? Words::tr("dropout") : Words::tr("dropouts"));
    put(2, QString::number(a.running.size()), a.resting.isEmpty() ? QString() : Words::tr("%1 at rest").arg(a.resting.size()));
    put(3, a.period ? figures(*a.period) : NONE, a.period ? QStringLiteral("ms") : QString());
    put(4, a.busiest >= 0 ? a.running.at(a.busiest).name : NONE, {}, a.busiest >= 0 ? a.running.at(a.busiest).name : QString());
    put(5, a.load ? number(*a.load) : NONE, a.load ? QStringLiteral("%") : QString());
    ring(5, a.load ? std::optional(*a.load / 100) : std::nullopt);
    if (a.compared) { trace(0, double(a.fresh)); trend_->push(double(a.fresh), {}, interval_); }
    QList<Table::Line> lines, rest;
    for (const Node &n : a.running)
        lines << Table::Line{{{n.name, n.format}, n.busy ? Table::Cell{number(*n.busy, *n.busy < 9.95 ? 1 : 0), QStringLiteral("%")} : Table::Cell{NONE},
                              n.period() ? Table::Cell{figures(*n.period()), QStringLiteral("ms")} : Table::Cell{NONE},
                              {QString::number(n.errors), n.fresh.value_or(0) ? QStringLiteral("+%1").arg(*n.fresh) : QString()}}, Words::tr("Node %1").arg(n.id), n.busy ? std::optional(*n.busy / 100) : std::nullopt};
    for (const Node &n : a.resting) rest << Table::Line{{{n.name}, {n.state == QLatin1Char('S') ? Words::tr("asleep") : n.state == QLatin1Char('E') ? Words::tr("error") : Words::tr("waiting")}}, Words::tr("Node %1").arg(n.id)};
    streams_->setLines(lines, Words::tr("Nothing is playing."));
    resting_->setLines(rest);
    rename(restingKey_, Words::tr("Not running (%1)").arg(rest.size()));
    restingKey_->setVisible(!rest.isEmpty());
}

}  // namespace measurementviews
