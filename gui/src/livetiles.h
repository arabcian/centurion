#pragma once
struct HomeTabTest;

#include <QList>
#include <QWidget>

#include <optional>

class QFrame;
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

// A short trace of the last readings. The line turns WARN at `warn` and DANGER at
// `danger` (same unit as the readings; unset = never).
class Sparkline : public QWidget {
public:
    enum class Series { Other, Cpu, Gpu };
    void setSeries(Series series) { series_ = series; update(); }
    explicit Sparkline(QWidget *parent = nullptr);
    void push(std::optional<double> value);
    void setLimits(double warn, double danger) { warn_ = warn; danger_ = danger; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    friend struct ::HomeTabTest;
    Series series_ = Series::Other;
    QList<double> values_;
    double warn_, danger_;
};

class TileGrid : public QWidget {
public:
    explicit TileGrid(QWidget *parent = nullptr);
    // Moves `caption` and `value` into a new tile. The tile is shown while `value`
    // is not explicitly hidden, so callers keep showing and hiding the value label.
    Sparkline *add(QLabel *caption, QLabel *value);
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
