#pragma once
// Rows of the Experimental Optimize page: a setting with its live editor, a proposed change, an entry of the history.
// Everything but the editor is painted, so a list of two hundred settings opens at once.
#include "effectwords.h"

#include <QAbstractButton>
#include <QCoreApplication>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QScrollArea>
#include <QWidget>
#include <functional>
#include <optional>

class QLabel;
class QPushButton;
class QVBoxLayout;

namespace knobs {

inline constexpr int PAD = 16;

/// What the calibration knows about a value: nothing at all, only together with other settings, or its effects.
struct Known {
    enum Kind { NoCalibration, NotMeasured, Grouped, Measured } kind = NoCalibration;
    effectwords::Effects effects;
    bool operator==(const Known &o) const;
};

/// Up to three arrows on a chip: green up is better, amber down is worse, a dot is no difference, "?" is unclear.
void paintVerdict(QPainter &p, const QRectF &cell, const std::optional<effectwords::Verdict> &v, bool chip = true);
/// Four cells side by side, or one word where nothing was measured.
void paintKnown(QPainter &p, const QRectF &area, const Known &known, bool chip = true);
/// "latency very good, power slightly bad": the same for a screen reader and a tooltip.
QString spoken(const Known &known);

/// Where the columns stand at a width. Narrow lists give up the stock value first, then the reason.
struct Columns {
    int stock = 0, value = 0, editor = 0, effects = 0, undo = 0;             // a setting
    int take = 0, title = 0, change = 0, why = 0, tag = 0, cells = 0;        // a change
    static Columns setting(int width);
    static Columns change_(int width, bool switches, bool tags);
};

/// Two lines of text and an editor fit, with any interface font.
int rowHeight(const QWidget *w);

struct Face {
    QString title, brief, stock, live;
    bool caution = false, staged = false, chosen = false, undo = false, dim = false;
    Known known;
    bool operator==(const Face &o) const;
};

/// One setting. The editor is the real one; the rest is painted.
class Row final : public QWidget {
    Q_OBJECT
public:
    Row(QWidget *editor, QWidget *parent);
    void setFace(const Face &face);
    const Face &face() const { return face_; }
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
    Face face_;
};

/// One difference between now and a plan. `take`: with a switch in front of it.
struct ChangeFace {
    QString key, title, from, to, why, tag;
    bool measured = false, caution = false, chosen = false;
    std::optional<bool> take;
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
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
private:
    void toggle();
    ChangeFace face_;
    bool tags_;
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

/// The names over the columns, for one of the two kinds of rows.
class Heads final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(knobs::Heads)
public:
    enum Kind { Settings, Changes, Reasons };  ///< Changes: why, a tag and switches; Reasons: what it does
    explicit Heads(Kind kind, QWidget *parent = nullptr);
    /// Over the effect columns when there is no calibration: a sentence with a link instead of four names.
    void setMissing(bool on, std::function<void()> calibrate = {});
    void setInset(int right) { if (inset_ != right) { inset_ = right; place(); update(); } }  ///< what the scroll bar of the list takes
protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
private:
    void place();
    int span() const { return width() - inset_; }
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
    void arrange(const QList<QWidget *> &order);
    void forget(QWidget *w);
    void clear();  ///< deletes every widget
    /// A caption, a remark or a remark with a link, kept by id so that it is not made again for every arrangement.
    QWidget *caption(const QString &text);
    QWidget *empty(const QString &glyph, const QString &text);  ///< a picture and a sentence where a list would be
    QWidget *remark(const QString &id, const QString &html, std::function<void()> link = {});
protected:
    void resizeEvent(QResizeEvent *e) override;
private:
    QWidget *host_;
    QVBoxLayout *column_;
    QPointer<Heads> heads_;
    QList<QWidget *> shown_;
    QHash<QString, QWidget *> texts_;
};

}  // namespace knobs
