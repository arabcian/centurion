#pragma once
// Rows of the Experimental Optimize page: a setting with its live editor, a proposed change, an entry of the history.
// Everything but the editor is painted, so a list of two hundred settings opens at once.
#include "effectwords.h"

#include <QAbstractButton>
#include <QCoreApplication>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QRectF>
#include <QScrollArea>
#include <QWidget>
#include <array>
#include <functional>
#include <optional>

class QLabel;
class QPushButton;
class QVBoxLayout;

namespace knobs {

inline constexpr int PAD = 16;
inline constexpr int EFFECTS = 272;  ///< the four effects: at the right end of every list that has them, so that they stand at one place in all views

/// The one small size of these pages: second lines, column names, pills.
QFont smallFont(const QWidget *w);
/// The scroll bar keeps its place even when there is nothing to scroll: a list that grows must not move its content.
void steadyBar(QScrollArea *area);

/// What the calibration knows about a value: nothing at all, only together with other settings, or its effects.
struct Known {
    enum Kind { NoCalibration, NotMeasured, Grouped, Measured, Estimated } kind = NoCalibration;
    effectwords::Effects effects;
    std::array<std::optional<effectwords::Verdict>, 4> guess{};  ///< of an estimate: nobody measured these
    bool operator==(const Known &o) const;
};

/// Up to three arrows on a chip: green up is better, amber down is worse, a dot is no difference, "?" is unclear.
/// `guess`: an estimate, on a chip without a ground and with a broken edge.
void paintVerdict(QPainter &p, const QRectF &cell, const std::optional<effectwords::Verdict> &v, bool chip = true, bool guess = false);
/// Four cells side by side, or one word where nothing was measured.
void paintKnown(QPainter &p, const QRectF &area, const Known &known, bool chip = true);
/// "latency very good, power slightly bad": the same for a screen reader and a tooltip.
QString spoken(const Known &known);

/// Where the columns stand at a width. Narrow lists give up the stock value first, then the reason.
struct Columns {
    /// Tuning: stock, value and effects. Launch: a value alone. Option: a state and a switch.
    enum Kind { Tuning, Launch, Option };
    int stock = 0, value = 0, editor = 0, effects = 0, undo = 0;             // a setting; the running value and the editor share `value`
    int now() const { return value - editor >= 90 ? value - editor : 0; }    ///< the running value has a column of its own
    int take = 0, title = 0, change = 0, why = 0, tag = 0, cells = 0;        // a change
    static Columns setting(int width, Kind kind = Tuning);
    static Columns change_(int width, bool switches, bool tags);
};

/// Two lines of text and an editor fit, with any interface font.
int rowHeight(const QWidget *w);

struct Face {
    QString title, brief, stock, live;
    QString advice;                  ///< what a change is expected to do, for the tooltip; empty where the panel beside the list says it
    const char *stockInk = nullptr;  ///< the colour of the stock column, where it holds a state
    bool caution = false, staged = false, chosen = false, undo = false, dim = false;
    Known known;
    bool operator==(const Face &o) const;
};

/// One setting. The editor is the real one; the rest is painted.
class Row final : public QWidget {
    Q_OBJECT
public:
    Row(QWidget *editor, QWidget *parent, Columns::Kind kind = Columns::Tuning);
    void setFace(const Face &face);
    const Face &face() const { return face_; }
    Columns::Kind kind() const { return kind_; }
    void setChosen(bool on);
Q_SIGNALS:
    void picked(bool pressed);  ///< pressed, or its editor got the focus
    void undoPressed();
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void paintEvent(QPaintEvent *) override;
    bool event(QEvent *e) override;
private:
    void place();
    QWidget *editor_;
    QPushButton *undo_;
    const Columns::Kind kind_;
    Face face_;
};

/// One difference between now and a plan. `take`: the user decides. A press on the old or the new value chooses that one,
/// and a switch in front of the row does the same.
struct ChangeFace {
    QString key, title, from, to, why, tag;
    QString use;  ///< what it was chosen for, in a word; stands under the title
    bool measured = false, estimated = false, caution = false, chosen = false;  ///< what the change rests on; neither: a rule
    std::optional<bool> take;
    bool aside = false;  ///< not proposed: without the switch, but in line with the rows that have one
    Known known;
};
class ChangeRow final : public QAbstractButton {
    Q_OBJECT
public:
    ChangeRow(const ChangeFace &face, bool tags, QWidget *parent = nullptr);
    const ChangeFace &face() const { return face_; }
    void setChosen(bool on);
    void setTaken(bool on);
    QSize sizeHint() const override;
Q_SIGNALS:
    void taken(bool on);
protected:
    bool event(QEvent *e) override;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
private:
    struct Values { QString from, to; QRectF fromBox, toBox; };
    Values values(const Columns &c) const;             ///< both values as they fit, and the ground each stands on
    std::optional<bool> valueAt(const QPointF &at) const;  ///< false: the old value, true: the new one
    void choose(bool on);
    ChangeFace face_;
    bool tags_;
    std::optional<bool> hot_;                          ///< the value under the pointer
};

/// One entry of the history.
struct EventFace {
    QString time, glyph, title, detail, tag;
    enum Tone { Plain, Good, Warn } tone = Plain;
};
class EventRow final : public QAbstractButton {
public:
    explicit EventRow(const EventFace &face, QWidget *parent = nullptr);
    void setChosen(bool on);
    QSize sizeHint() const override;
protected:
    void paintEvent(QPaintEvent *) override;
private:
    EventFace face_;
    bool chosen_ = false;
};

/// What was measured for one game: its name and three numbers.
struct ScoreFace { QString title, detail; std::array<QString, 3> scores; };
class ScoreRow final : public QWidget {
public:
    explicit ScoreRow(const ScoreFace &face, QWidget *parent = nullptr);
    static int column(int width);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    ScoreFace face_;
};

/// The names over the columns, for one kind of rows.
class Heads final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(knobs::Heads)
public:
    /// Changes: why, a tag and switches; Reasons: what it does; Events: the history; Scores: the games.
    enum Kind { Settings, Changes, Reasons, Events, Launch, Options, Scores };
    explicit Heads(Kind kind, QWidget *parent = nullptr);
    /// Over the effect columns when there is no calibration: a sentence with a link instead of four names.
    void setMissing(bool on, std::function<void()> calibrate = {});
    void setInset(int side) { if (inset_ != side) { inset_ = side; place(); update(); } }  ///< what the list leaves free at both sides
protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
private:
    void place();
    int span() const { return width() - 2 * inset_; }
    int inset_ = 0;
    Kind kind_;
    QLabel *missing_ = nullptr;
    std::function<void()> calibrate_;
};

/// Rows and captions under each other in a scrolling list. The widgets belong to it; what an arrangement leaves out
/// is hidden, not deleted.
class List final : public QScrollArea {
public:
    explicit List(QWidget *parent = nullptr);
    QWidget *host() const { return host_; }
    void setHeads(Heads *heads) { heads_ = heads; }  ///< keeps their columns over the columns of the rows
    /// The new order comes as one picture. The topmost row that stays keeps its place on the screen, so nothing moves
    /// under the eye; a list that was cleared and filled again stays where it was scrolled to.
    void arrange(const QList<QWidget *> &order);
    /// What the list is about (a group, a goal, a preset). Another subject starts at the top.
    void setSubject(const QString &subject) { if (subject != subject_) { subject_ = subject; toTop_ = true; } }
    void forget(QWidget *w);
    void clear();  ///< deletes every widget
    /// A caption, a remark or a remark with a link, kept by id so that it is not made again for every arrangement.
    QWidget *caption(const QString &text);
    /// A picture and a sentence in the middle of the list, where rows would be; `note`: smaller, under it.
    QWidget *empty(const QString &glyph, const QString &text, const QString &note = {});
    QWidget *remark(const QString &id, const QString &html, std::function<void()> link = {});
protected:
    void resizeEvent(QResizeEvent *e) override;
private:
    QWidget *host_;
    QVBoxLayout *column_;
    QPointer<Heads> heads_;
    QList<QWidget *> shown_;
    QHash<QString, QWidget *> texts_;
    QString subject_;
    bool toTop_ = false;
};
/// Hiding or deleting the widget with the keyboard focus hands the focus to the next one, and a list scrolls to it.
/// Before widgets of `area` go, the focus therefore moves to the area itself.
void holdFocus(QScrollArea *area);
/// Places what was just put into `area` now instead of one event later, and scrolls to `at`.
void placeNow(QScrollArea *area, const std::function<int()> &at);

}  // namespace knobs
