#pragma once
// Command output ("$ command" sections of text) as tables: aligned columns for lsblk, df, free and the like,
// a Field | Value tree for everything that names its values, and the line itself for the rest. No line is
// dropped, and the raw text stays available on the page that shows this.
#include <QList>
#include <QStringList>
#include <QWidget>

class QPlainTextEdit;
class QTabWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace outputtables {

struct Row {
    QStringList cells;
    int parent = -1;       // index of the row this one belongs to
    bool heading = false;  // names a group; its values are the rows below it
    QStringList glyphs{};  // Experimental: the picture (glyphs.h) in front of each cell; a state's also colours its text
};
struct Table {
    QString title;         // the command, or the files read
    QStringList headers;   // empty: free text, one cell per row
    QList<Row> rows;
    bool fill = false;     // the columns from the third on share the width: no scrolling sideways
};

/// One table per command; consecutive "$ cat <file>" sections share one.
QList<Table> parse(const QString &text);

/// Replies of ping and hops of traceroute / tracepath; a line of another kind keeps its text in the first column.
Table pingTable(const QString &text);
Table routeTable(const QString &text);

/// A value that may be hidden: `shown` is the value itself or what stands for it, clickable in the table.
QString hiddenMark(int index, const QString &shown);

class View final : public QWidget {
    Q_OBJECT
public:
    explicit View(QWidget *parent = nullptr);
    void setText(const QString &text) { setTables(parse(text), text); }
    /// `raw` is the text the tables came from: kept as the last tab, and all there is in the Classic UI.
    void setTables(const QList<Table> &tables, const QString &raw = {});
    /// The table on screen, tab-separated, with its headers, or the raw text when that is shown.
    QString copyText() const;
    struct Hit { int at = 0, count = 0; };
    /// Selects the next row containing `needle` in any of the tables, from the first one when `restart`.
    Hit find(const QString &needle, bool restart);

Q_SIGNALS:
    void hiddenClicked(int index);

private:
    QTreeWidget *build(const Table &table);
    QTreeWidget *current() const;
    void contextMenu(QTreeWidget *tree, const QPoint &at);
    static QString rowsText(const QTreeWidget *tree, bool selectedOnly);
    QTabWidget *tabs_;
    QPlainTextEdit *raw_ = nullptr;
};

}  // namespace outputtables
