#pragma once
struct HomeTabTest;

#include <QFrame>
#include <QLabel>
#include <QList>
#include <QPointer>
#include <QWidget>

#include <algorithm>
#include <optional>

class QLabel;
class QVBoxLayout;
namespace dials { class Ring; }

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
    void setInk(const char *const &ink) { ink_ = &ink; update(); }  // a theme colour of its own, that of a chart beside it
    explicit Sparkline(QWidget *parent = nullptr);
    void push(std::optional<double> value, std::optional<qint64> capturedMs = {});
    void setLimits(double warn, double danger) { warn_ = warn; danger_ = danger; }
    // The smallest range drawn at full height, with the range written at the right edge: a change of one
    // degree must not look like a peak. 0 = no scale.
    void setScale(double minSpan) { minSpan_ = minSpan; }
    void setHistory(int samples) { history_ = samples; }  // counted at the standard 2 s: a shorter step keeps more, a longer one fewer
    void setStep(int ms) { step_ = std::max(1, ms); }     // the time the next readings stand for
    // Along the foot of a card: the whole width, clipped to the card's corners, with the time covered and the
    // range written above it. Shorter histories fill the width too, so a new trace is not a spike at the edge.
    void setFlood(bool on) { flood_ = on; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    friend struct ::HomeTabTest;
    Series series_ = Series::Other;
    const char *const *ink_ = nullptr;
    QList<double> values_;
    QList<qint64> times_;
    QList<bool> breaks_;
    bool gap_ = true;
    qint64 latestAt_ = -1;
    int step_ = 2000;
    double warn_, danger_, minSpan_ = 0;
    bool flood_ = false;
    int history_ = 60;  // 2 min at the standard step
};

// A temperature as the crest of a helmet: a fan of ticks filled up to the reading, tinted from the firmware's
// limit on, with a mark at the highest reading of this session. The number stands in the disc under the crest.
class CrestDial : public QWidget {
public:
    CrestDial(Sparkline::Series series, QLabel *value, QWidget *parent = nullptr);
    void setReading(const QString &text);  // the number in the disc
    void setValue(std::optional<double> celsius);
    void setLimit(std::optional<double> celsius);
    // A colour of its own that is close to DANGER: the zone past the limit is then drawn in WARN, and at the limit the
    // disc lights up as well, so that neither the zone nor the alarm can be taken for the plain reading.
    void setRedInk(const char *const &ink) { ink_ = &ink; update(); }
    bool calm() const { return zone() == 0; }  // well below the limit
    // The colour the dial glows in and where, for the card behind it. Invalid without a reading.
    QColor glow() const;
    QPointF centre() const;
    double size() const;
    QSize sizeHint() const override { return {276, 226}; }
    QSize minimumSizeHint() const override { return {190, 156}; }
protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    QColor ink() const;
    void arrange();
    void updateNote();
    int litTicks() const;
    int zone() const;
    Sparkline::Series series_;
    const char *const *ink_ = nullptr;
    QLabel *value_, *note_;
    std::optional<double> now_, limit_, peak_;
};

// One processor on Home: the crest in the middle, one group of facts on each side of it, the trace along the foot.
// The first two groups are the wings; further ones stand centred under the crest. A narrow card puts the wings there too.
class SensorCard : public QFrame {
public:
    SensorCard(const QString &title, const char *glyph, Sparkline::Series series, QLabel *value, QWidget *parent = nullptr);
    CrestDial *dial() const { return dial_; }
    Sparkline *trace() const { return trace_; }
    void setSubtitle(const QString &text);
    // Ryzen red for the dial, the trace and the wings, in place of the blue. Before the first addRow().
    void setRyzen();
    // Shown while `value` is not hidden; `detail` ("a · b · c") is one fact a line under a wing, one line otherwise.
    void addRow(QLabel *name, QLabel *value, QLabel *detail);
    void setDetail(QLabel *detail, const QString &text);
    // The card that stands beside this one: both give their parts the height the larger one needs, so that the dials and the
    // facts stand on common lines.
    void setPeer(SensorCard *peer);
    QSize minimumSizeHint() const override;
    QSize sizeHint() const override;
protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    struct Parts {
        int head = 0, wing = 0, foot = 0;
        bool operator==(const Parts &) const = default;
    };
    Parts own() const;
    Parts common() const;
    struct Group { QLabel *name, *value, *detail; };
    QList<Group> shown() const;
    bool wide(int width) const;
    int headHeight() const;
    int feet(const QList<Group> &groups, bool wings) const;
    void arrange();
    QPointer<SensorCard> peer_;
    Parts told_;  // what the peer was last arranged for
    QLabel *title_, *subtitle_;
    CrestDial *dial_;
    Sparkline *trace_;
    QList<Group> groups_;
    QSize need_;
};

// One line of facts, cut with dots where the room ends.
class FactLine final : public QLabel {
public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return {0, sizeHint().height()}; }
protected:
    void paintEvent(QPaintEvent *event) override;
};

class TileGrid : public QWidget {
public:
    explicit TileGrid(QWidget *parent = nullptr);
    // Moves `caption` and `value` into a new tile. The tile is shown while `value`
    // is not explicitly hidden, so callers keep showing and hiding the value label. With `detail`, the
    // reading is one big number: its trace stands beside it and the detail line runs under both.
    // With `glyph` as well, a picture on a lit tile stands before them.
    Sparkline *add(QLabel *caption, QLabel *value, QLabel *detail = nullptr, const QString &glyph = QString());
    // A ring in place of the trace of a tile added before, for a share of a whole.
    dials::Ring *addRing(QLabel *value, const char *const &ink);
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
