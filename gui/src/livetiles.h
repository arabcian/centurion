#pragma once
struct HomeTabTest;

#include <QFrame>
#include <QList>
#include <QWidget>

#include <optional>

class QBoxLayout;
class QGridLayout;
class QLabel;
class QVBoxLayout;

// Home → Live as equal-width reading tiles. Every row spans the full width and
// holds equally wide tiles. Use the fewest rows that fit, balanced to within one tile.
namespace livetiles {

// Tile counts per row for `count` tiles when at most `fit` fit on one row.
QList<int> rowSizes(int count, int fit);

// The first number in `text` that is followed by `unit` ("°C", "W", "RPM"); the
// largest such number when `largest` is set.
std::optional<double> number(const QString &text, const QString &unit, bool largest);

// "Fan 1 2600 RPM  ·  Fan 2 2500 RPM" → the one number to read from a distance ("2600 RPM") and the rest.
struct Headline { QString big, rest; };
Headline headline(const QString &text, const QString &unit, bool largest);

// A short trace of the last readings. The line turns WARN at `warn` and DANGER at
// `danger` (same unit as the readings; unset = never).
class Sparkline : public QWidget {
public:
    enum class Series { Other, Cpu, Gpu };
    void setSeries(Series series) { series_ = series; update(); }
    explicit Sparkline(QWidget *parent = nullptr);
    void push(std::optional<double> value);
    void setLimits(double warn, double danger) { warn_ = warn; danger_ = danger; }
    // The smallest range drawn at full height, with the range written at the right edge: a change of one
    // degree must not look like a peak. 0 = no scale.
    void setScale(double minSpan) { minSpan_ = minSpan; }
    void setHistory(int samples) { history_ = samples; }  // counted at the standard 2 s: a shorter step keeps more, a longer one fewer
    void setStep(int ms) { step_ = ms > 0 ? ms : 1; }     // the time the next readings stand for
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    friend struct ::HomeTabTest;
    Series series_ = Series::Other;
    QList<double> values_;
    double warn_, danger_, minSpan_ = 0;
    int history_ = 60;  // 2 min at the standard step
    QList<int> steps_;  // the step of each value
    qint64 covered_ = 0;
    int step_ = 2000;
};

// A temperature as the crest of a helmet: a fan of ticks filled up to the reading, tinted from the
// firmware's limit on, with a mark at the highest reading of this session. The number stands under the crest.
class CrestDial : public QWidget {
public:
    CrestDial(Sparkline::Series series, QLabel *value, QWidget *parent = nullptr);
    void setReading(const QString &text);  // the number under the crest
    void setValue(std::optional<double> celsius);
    void setLimit(std::optional<double> celsius);
    QSize sizeHint() const override { return {250, 150}; }
    QSize minimumSizeHint() const override;
protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    void arrange();
    void updateNote();
    int litTicks() const;
    int zone() const;
    Sparkline::Series series_;
    QLabel *value_, *note_;
    std::optional<double> now_, limit_, peak_;
};

// One processor on Home: the crest, a few readings beside it (below it in a narrow card) and the trace.
class SensorCard : public QFrame {
public:
    SensorCard(const QString &title, const char *glyph, Sparkline::Series series, QLabel *value, QWidget *parent = nullptr);
    CrestDial *dial() const { return dial_; }
    Sparkline *trace() const { return trace_; }
    // A row is shown while its labels are; `detail` is the small line under it.
    void addRow(QLabel *name, QLabel *value, QLabel *detail);
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    CrestDial *dial_;
    Sparkline *trace_;
    QBoxLayout *body_;
    QGridLayout *rows_;
};

class TileGrid : public QWidget {
public:
    explicit TileGrid(QWidget *parent = nullptr);
    // Moves `caption` and `value` into a new tile. The tile is shown while `value`
    // is not explicitly hidden, so callers keep showing and hiding the value label. With `detail`, the
    // reading is one big number: its trace stands beside it and the detail line runs under both.
    Sparkline *add(QLabel *caption, QLabel *value, QLabel *detail = nullptr);
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    void scheduleReflow();
    void reflow();
    struct Tile { QFrame *frame; QLabel *value; };
    QList<Tile> tiles_;
    QVBoxLayout *rows_;
    QList<QFrame *> placed_;
    QList<int> placedSizes_;
    bool pending_ = false;
};

}  // namespace livetiles
