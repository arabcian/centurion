#pragma once
// The pictures of Diagnostics → Boot history (Experimental): the sessions as blocks over the days, a row of the list,
// and the story of one boot. They show what bootmodel.h worked out and read nothing themselves.
#include "bootmodel.h"

#include <QStyledItemDelegate>
#include <QWidget>
#include <functional>

namespace bootwidgets {

const char *const &inkOf(bootmodel::End end);

/// A column per day, midnight at the top; every session a block from its start to its end.
class Calendar : public QWidget {
    Q_OBJECT
public:
    explicit Calendar(QWidget *parent = nullptr);
    void setBoots(const QList<bootmodel::Boot> &boots);
    /// Boots the filter leaves out are drawn faint.
    void setShown(const QSet<QString> &ids);
    /// Outlines it and brings its day into view.
    void select(const QString &id);
    QSize sizeHint() const override { return {900, minimumHeight()}; }
    QSize minimumSizeHint() const override { return {260, minimumHeight()}; }

Q_SIGNALS:
    void picked(const QString &id);

protected:
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    bool event(QEvent *e) override;

private:
    struct Block { QRectF box; int boot; };
    QRectF plot() const;
    int columns() const;
    int mostBack() const;
    void moveTo(int back);
    int at(const QPointF &p) const;
    QString reading(int boot) const;
    QList<bootmodel::Boot> boots_;
    QList<bootmodel::Piece> pieces_;
    QSet<QString> shown_;
    QList<Block> blocks_;
    QRectF legend_;       ///< where "ended without a shutdown" is explained
    QString selected_;
    QDate today_, first_;
    int back_ = 0;        ///< days between the last column and today
    int wished_ = 0;      ///< columns chosen with Ctrl+wheel; 0: as many as fit well
    int hover_ = -1;
    std::optional<double> dragX_;
    int dragBack_ = 0;
    bool dragged_ = false;
    double wheel_ = 0;
};

/// Rows of the list: sign, start and length, the length as a bar, the last curves.
class Rows : public QStyledItemDelegate {
public:
    static constexpr int ROLE_INDEX = Qt::UserRole + 20;   ///< the boot's place in setBoots(); none: a plain line
    static constexpr int ROLE_MARKED = Qt::UserRole + 21;  ///< a finding is about this boot
    using QStyledItemDelegate::QStyledItemDelegate;
    void setBoots(const QList<bootmodel::Boot> &boots);
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
private:
    QList<bootmodel::Boot> boots_;
    QSet<QString> ambiguous_;
    qint64 scale_ = 1;
};

struct Story {
    QJsonObject boot;           ///< empty: records without a boot
    QJsonObject before;         ///< the boot recorded before it
    QList<QJsonObject> records;  ///< its crash records
    QSet<QString> ambiguous;
    /// Read only when they are opened.
    std::function<QString()> kernelMessages, details;
};
QWidget *story(const Story &s);
/// Nothing to show there: a sentence in the middle.
QWidget *emptyState(const QString &text);

}  // namespace bootwidgets
