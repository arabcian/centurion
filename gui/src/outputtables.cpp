#include "outputtables.h"
#include "glyphs.h"
#include "theme.h"
#include <QApplication>
#include <QClipboard>
#include <QCollator>
#include <QFontDatabase>
#include <QHeaderView>
#include <QCoreApplication>
#include <QMenu>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QShortcut>
#include <QTabBar>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>
#include <utility>

namespace outputtables {
namespace {

const QChar MARK_OPEN(0xE000), MARK_CLOSE(0xE001);  // private use: never part of a command's output

struct Section { QString command; QStringList lines; };

QList<Section> sections(const QString &text) {
    QList<Section> out;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("$ "))) { out.append({line.mid(2).trimmed(), {}}); continue; }
        if (out.isEmpty()) {
            if (line.trimmed().isEmpty()) continue;
            out.append(Section());
        }
        out.last().lines.append(line);
    }
    for (Section &s : out)
        while (!s.lines.isEmpty() && s.lines.last().trimmed().isEmpty()) s.lines.removeLast();
    return out;
}

/// "Name: value", "name = value", "NAME=value" or "name  value"; nullopt for a line that names nothing.
std::optional<std::pair<QString, QString>> field(const QString &line) {
    static const QRegularExpression separators[] = {
        QRegularExpression(QStringLiteral("^(\\S[^:]{0,70}?)\\s*:(?:\\s+(.*))?$")),
        QRegularExpression(QStringLiteral("^(\\S[^=]{0,70}?)\\s+=(?:\\s+(.*))?$")),
        QRegularExpression(QStringLiteral("^([A-Za-z0-9_.]+)=(.*)$")),
        QRegularExpression(QStringLiteral("^(\\S+(?: \\S+){0,5}) {2,}(\\S.*)$"))};
    for (const QRegularExpression &re : separators)
        if (const auto m = re.match(line); m.hasMatch()) return std::pair{m.captured(1), m.captured(2).trimmed()};
    return std::nullopt;
}

/// Field | Value rows; the indentation (or the tree lines) of the output becomes the tree.
void appendFields(QList<Row> &rows, const QStringList &lines, int root = -1) {
    static const QRegularExpression pciDevice(QStringLiteral("^((?:[0-9a-f]{4}:)?[0-9a-f]{2}:[0-9a-f]{2}\\.[0-7])\\s+(.+)$"));
    static const QRegularExpression ruler(QStringLiteral("^=+\\s*(.*?)\\s*=+$|^[-=]{3,}$"));
    struct Open { int indent, row; };
    QList<Open> open;
    int sectionRow = root, blockRow = -1;
    bool blockStart = true;
    const auto add = [&rows](const QString &name, const QString &value, int parent, bool heading = false) {
        rows.append({{name, value}, parent, heading});
        return int(rows.size()) - 1;
    };
    const auto split = [](QString line) {
        line.replace(QLatin1Char('\t'), QStringLiteral("        "));
        int indent = 0;
        while (indent < line.size() && (line[indent].isSpace() || QStringLiteral("│├└─").contains(line[indent]))) ++indent;
        return std::pair{indent, line.mid(indent).trimmed()};
    };
    for (qsizetype i = 0; i < lines.size(); ++i) {
        auto [indent, line] = split(lines[i]);
        if (line.isEmpty()) { blockStart = true; blockRow = -1; continue; }
        const QString next = i + 1 < lines.size() ? split(lines[i + 1]).second : QString();
        if (const auto m = ruler.match(line); m.hasMatch() && line.size() > 2) {
            open.clear();
            blockRow = -1;
            blockStart = false;
            if (!m.captured(1).isEmpty()) sectionRow = add(m.captured(1), QString(), root, true);
            continue;
        }
        while (!open.isEmpty() && open.last().indent >= indent) open.removeLast();
        const int parent = !open.isEmpty() ? open.last().row : blockRow >= 0 ? blockRow : sectionRow;
        // dmidecode: the handle belongs to the structure named on the next line.
        if (line.startsWith(QLatin1String("Handle 0x")) && !next.isEmpty()) {
            open.append({indent, add(next, line, sectionRow, true)});
            blockStart = false;
            ++i;
            continue;
        }
        const auto device = pciDevice.match(line);
        const auto named = device.hasMatch() ? std::pair{device.captured(1), device.captured(2)}
                                             : field(line).value_or(std::pair{line, QString()});
        const bool plain = !device.hasMatch() && !field(line);
        const bool comment = line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char('%'));
        const int row = add(named.first, named.second, parent);
        // A bare name above named values (a sensor chip) heads them.
        if (blockStart && plain && !comment && !next.isEmpty() && field(next)) {
            blockRow = row;
            open.clear();
        } else {
            open.append({indent, row});
        }
        blockStart = false;
    }
    for (const Row &r : std::as_const(rows))
        if (r.parent >= 0) rows[r.parent].heading = true;
}

/// Columns are where every line, the header included, leaves a blank; a part without a header belongs to its neighbour.
Table alignedColumns(const Section &s) {
    Table t{s.command, {}, {}};
    QStringList lines;
    qsizetype width = 0;
    for (QString line : s.lines) {
        if (line.trimmed().isEmpty()) continue;
        lines.append(line.replace(QLatin1String("Mounted on"), QStringLiteral("Mounted-on")));
        width = std::max(width, line.size());
    }
    if (lines.size() < 2) return t;
    QList<std::pair<qsizetype, qsizetype>> spans;
    bool inside = false;
    for (qsizetype c = 0; c < width; ++c) {
        const bool blank = std::all_of(lines.cbegin(), lines.cend(), [c](const QString &l) { return c >= l.size() || l[c].isSpace(); });
        if (!blank && !inside) {
            const qsizetype start = c;
            if (!spans.isEmpty() && lines.first().mid(start, 1).trimmed().isEmpty()) {
                // Right-aligned columns start left of their header: look for it up to the next common blank.
                qsizetype end = c;
                while (end < width && !std::all_of(lines.cbegin(), lines.cend(), [end](const QString &l) { return end >= l.size() || l[end].isSpace(); })) ++end;
                if (lines.first().mid(start, end - start).trimmed().isEmpty()) { spans.last().second = end; c = end; continue; }
            }
            spans.append({start, width});
        } else if (blank && inside) {
            spans.last().second = c;
        }
        inside = !blank;
    }
    for (qsizetype i = 0; i < lines.size(); ++i) {
        QStringList cells;
        for (const auto &[from, to] : std::as_const(spans)) cells.append(lines[i].mid(from, to - from).trimmed());
        if (i) t.rows.append({cells, -1, false});
        else t.headers = cells.replaceInStrings(QStringLiteral("Mounted-on"), QStringLiteral("Mounted on"));
    }
    return t;
}

std::optional<Table> known(const Section &s) {
    static const QRegularExpression space(QStringLiteral("\\s+"));
    const QString tool = s.command.section(QLatin1Char(' '), 0, 0);
    if (tool == QLatin1String("lsblk") || tool == QLatin1String("df") || tool == QLatin1String("free") ||
        tool == QLatin1String("swapon") || s.command == QLatin1String("lscpu -e")) {
        Table t = alignedColumns(s);
        if (!t.rows.isEmpty()) return t;
        return std::nullopt;
    }
    if (tool == QLatin1String("lsmod")) {
        Table t{s.command, {QStringLiteral("Module"), QStringLiteral("Size"), QStringLiteral("Use count"), QStringLiteral("Used by")}, {}};
        for (qsizetype i = 1; i < s.lines.size(); ++i) {
            const QStringList c = s.lines[i].split(space, Qt::SkipEmptyParts);
            if (c.size() < 3) return std::nullopt;
            t.rows.append({{c[0], c[1], c[2], c.mid(3).join(QLatin1Char(' ')).replace(QLatin1Char(','), QStringLiteral(", "))}, -1, false});
        }
        return t;
    }
    if (s.command == QLatin1String("lsusb")) {
        static const QRegularExpression device(QStringLiteral("^Bus (\\d+) Device (\\d+): ID (\\S+)\\s*(.*)$"));
        Table t{s.command, {QStringLiteral("Bus"), QStringLiteral("Device"), QStringLiteral("ID"), QStringLiteral("Name")}, {}};
        for (const QString &line : s.lines) {
            const auto m = device.match(line);
            if (!m.hasMatch()) return std::nullopt;
            t.rows.append({{m.captured(1), m.captured(2), m.captured(3), m.captured(4)}, -1, false});
        }
        return t;
    }
    return std::nullopt;
}

const QStringList &fieldHeaders() {
    static const QStringList headers{QStringLiteral("Field"), QStringLiteral("Value")};
    return headers;
}

Table fromSection(const Section &s) {
    if (const auto t = known(s)) return *t;
    Table t{s.command, fieldHeaders(), {}};
    appendFields(t.rows, s.lines);
    // Nothing named anywhere (a device tree, one status line): the lines as they are, drawing included.
    if (std::none_of(t.rows.cbegin(), t.rows.cend(), [](const Row &r) { return !r.cells.value(1).isEmpty(); }) ||
        s.command == QLatin1String("lspci -tv") || s.command == QLatin1String("lsusb -t")) {
        t.headers.clear();
        t.rows.clear();
        for (const QString &line : s.lines) if (!line.trimmed().isEmpty()) t.rows.append({{line}, -1, false});
    }
    return t;
}

Table fromFiles(const QList<Section> &files) {
    Table t{files.first().command.mid(4), fieldHeaders(), {}};
    if (files.size() == 1 && t.title == QLatin1String("/proc/cmdline")) {
        t.headers = {QStringLiteral("Parameter"), QStringLiteral("Value")};
        for (const QString &word : files.first().lines.join(QLatin1Char(' ')).split(QLatin1Char(' '), Qt::SkipEmptyParts))
            t.rows.append({{word.section(QLatin1Char('='), 0, 0), word.section(QLatin1Char('='), 1)}, -1, false});
        return t;
    }
    QStringList dirs;
    for (const Section &f : files) dirs.append(f.command.mid(4).section(QLatin1Char('/'), 0, -2));
    dirs.removeDuplicates();
    if (files.size() > 1) t.title = dirs.size() == 1 ? dirs.first() : dirs.first().section(QLatin1Char('/'), 0, -2);
    for (const Section &f : files) {
        const QString path = f.command.mid(4);
        const QString name = dirs.size() == 1 ? path.section(QLatin1Char('/'), -1) : path.section(QLatin1Char('/'), -2);
        t.rows.append({{name, f.lines.size() == 1 ? f.lines.first().trimmed() : QString()}, -1, false});
        if (f.lines.size() > 1) appendFields(t.rows, f.lines, int(t.rows.size()) - 1);
    }
    return t;
}

// Names, sizes and addresses in the order a person expects: 2 before 10.
class Item final : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &other) const override {
        static const QCollator order = [] { QCollator c; c.setNumericMode(true); return c; }();
        const int column = treeWidget() ? std::max(0, treeWidget()->sortColumn()) : 0;
        return order.compare(text(column), other.text(column)) < 0;
    }
};

// QTreeView measures a row as one line of text: a long value (CPU flags, a command line) gets the lines it needs here.
class WrappingDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        const auto *tree = qobject_cast<const QTreeWidget *>(option.widget);
        if (!tree || index.column() == 0) return size;
        const int room = std::max(60, tree->columnWidth(index.column()) - 2 * theme::GAP_S);
        const QString text = index.data().toString();
        const QFontMetrics metrics(tree->font());
        if (metrics.horizontalAdvance(text) > room)
            size.setHeight(size.height() - metrics.height()
                           + metrics.boundingRect(QRect(0, 0, room, 1 << 20), Qt::TextWordWrap | Qt::TextWrapAnywhere, text).height());
        return size;
    }
};

}  // namespace

const QRegularExpression &mark() {
    static const QRegularExpression re(QStringLiteral("%1(\\d+)%2").arg(MARK_OPEN).arg(MARK_CLOSE));
    return re;
}

QString hiddenMark(int index, const QString &shown) { return MARK_OPEN + QString::number(index) + MARK_CLOSE + shown; }

Table pingTable(const QString &text) {
    static const QRegularExpression reply(QStringLiteral("^\\d+ bytes from (.+?): icmp_seq=(\\d+)(?: ttl=(\\d+))?(?: time[=<]([0-9.]+ ?ms))?"));
    Table t{QStringLiteral("ping"), {QStringLiteral("Reply"), QStringLiteral("From"), QStringLiteral("Time"), QStringLiteral("TTL")}, {}};
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (const auto m = reply.match(line); m.hasMatch()) t.rows.append({{m.captured(2), m.captured(1), m.captured(4), m.captured(3)}, -1, false});
        else if (!line.trimmed().isEmpty()) t.rows.append({{line.trimmed()}, -1, false});
    }
    return t;
}

Table routeTable(const QString &text) {
    static const QRegularExpression hop(QStringLiteral("^\\s*(\\d+)[?:]*\\s+(\\S+(?: \\([^)]*\\))?)\\s+(.*)$"));
    Table t{QStringLiteral("traceroute"), {QStringLiteral("Hop"), QStringLiteral("Host"), QStringLiteral("Time")}, {}};
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (const auto m = hop.match(line); m.hasMatch()) t.rows.append({{m.captured(1), m.captured(2), m.captured(3).simplified()}, -1, false});
        else if (!line.trimmed().isEmpty()) t.rows.append({{line.trimmed()}, -1, false});
    }
    return t;
}

QList<Table> parse(const QString &text) {
    QList<Table> out;
    const QList<Section> all = sections(text);
    for (qsizetype i = 0; i < all.size(); ++i) {
        if (!all[i].command.startsWith(QLatin1String("cat /"))) { out.append(fromSection(all[i])); continue; }
        QList<Section> files{all[i]};
        while (i + 1 < all.size() && all[i + 1].command.startsWith(QLatin1String("cat /"))) files.append(all[++i]);
        out.append(fromFiles(files));
    }
    return out;
}

View::View(QWidget *parent) : QWidget(parent), tabs_(new QTabWidget) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    tabs_->setDocumentMode(!theme::experimentalEnabled());
    tabs_->setTabBarAutoHide(true);
    layout->addWidget(tabs_);
}

QTreeWidget *View::current() const { return qobject_cast<QTreeWidget *>(tabs_->currentWidget()); }

void View::setTables(const QList<Table> &tables, const QString &raw) {
    const int page = tabs_->currentIndex();
    raw_ = nullptr;
    while (tabs_->count()) { QWidget *old = tabs_->widget(0); tabs_->removeTab(0); old->deleteLater(); }
    for (const Table &t : theme::experimentalEnabled() || raw.isEmpty() ? tables : QList<Table>()) {
        QString name = t.title.isEmpty() ? tr("Table") : t.title;
        if (name.size() > 34) name = name.left(33) + QStringLiteral("…");
        const int index = tabs_->addTab(build(t), name.replace(QLatin1Char('&'), QStringLiteral("&&")));
        tabs_->setTabToolTip(index, t.title);
        if (theme::experimentalEnabled()) tabs_->setTabIcon(index, glyphs::icon(QStringLiteral("table")));
    }
    if (!raw.isEmpty()) {
        raw_ = new QPlainTextEdit(QString(raw).remove(mark()));
        raw_->setReadOnly(true);
        raw_->setLineWrapMode(QPlainTextEdit::NoWrap);
        raw_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        tabs_->addTab(raw_, tr("Raw Output"));
        if (theme::experimentalEnabled()) tabs_->setTabIcon(tabs_->count() - 1, glyphs::icon(QStringLiteral("terminal")));
    }
    if (page > 0 && page < tabs_->count()) tabs_->setCurrentIndex(page);
}

QTreeWidget *View::build(const Table &table) {
    [[maybe_unused]] static constexpr const char *headerKeys[] = {
        QT_TRANSLATE_NOOP("outputtables", "Field"), QT_TRANSLATE_NOOP("outputtables", "Value"),
        QT_TRANSLATE_NOOP("outputtables", "Parameter"), QT_TRANSLATE_NOOP("outputtables", "Module"),
        QT_TRANSLATE_NOOP("outputtables", "Size"), QT_TRANSLATE_NOOP("outputtables", "Use count"),
        QT_TRANSLATE_NOOP("outputtables", "Used by"), QT_TRANSLATE_NOOP("outputtables", "Bus"),
        QT_TRANSLATE_NOOP("outputtables", "Device"), QT_TRANSLATE_NOOP("outputtables", "Name"),
        QT_TRANSLATE_NOOP("outputtables", "Reply"), QT_TRANSLATE_NOOP("outputtables", "From"),
        QT_TRANSLATE_NOOP("outputtables", "Time"), QT_TRANSLATE_NOOP("outputtables", "Hop"),
        QT_TRANSLATE_NOOP("outputtables", "Host"), QT_TRANSLATE_NOOP("outputtables", "Type"),
        QT_TRANSLATE_NOOP("outputtables", "Port"), QT_TRANSLATE_NOOP("outputtables", "Result"),
        QT_TRANSLATE_NOOP("outputtables", "Feature"), QT_TRANSLATE_NOOP("outputtables", "State"),
        QT_TRANSLATE_NOOP("outputtables", "Source"), QT_TRANSLATE_NOOP("outputtables", "What to check"),
        QT_TRANSLATE_NOOP("outputtables", "Used for / what to check")};
    auto *tree = new QTreeWidget;
    tree->setObjectName(QStringLiteral("outputTable"));
    const bool text = table.headers.isEmpty();
    const int columns = text ? 1 : int(table.headers.size());
    tree->setColumnCount(columns);
    tree->setAlternatingRowColors(true);
    tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    if (text) {
        tree->setHeaderHidden(true);
        tree->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        tree->setTextElideMode(Qt::ElideNone);
    } else {
        QStringList headers;
        for (const QString &h : table.headers) headers << QCoreApplication::translate("outputtables", h.toUtf8().constData());
        tree->setHeaderLabels(headers);
        tree->setWordWrap(true);
        tree->setItemDelegate(new WrappingDelegate(tree));
    }
    QList<QTreeWidgetItem *> items, top;
    items.reserve(table.rows.size());
    bool nested = false;
    for (const Row &r : table.rows) {
        auto *item = new Item;
        for (int c = 0; c < std::min(columns, int(r.cells.size())); ++c) {
            QString cell = r.cells[c];
            if (const auto m = mark().match(cell); m.hasMatch()) {
                item->setData(c, Qt::UserRole, m.captured(1).toInt());
                item->setForeground(c, QColor(QLatin1String(theme::ACCENT)));
                cell.remove(mark());
            }
            item->setText(c, cell);
            if (const QString glyph = r.glyphs.value(c); !glyph.isEmpty()) {
                glyphs::cell(item, c, glyph);
                if (c > 0) item->setForeground(c, glyphs::ink(glyph));
            }
        }
        if (r.heading) {
            QFont bold = tree->font();
            bold.setBold(true);
            item->setFont(0, bold);
        }
        if (r.parent >= 0) { items[r.parent]->addChild(item); nested = true; }
        else top.append(item);
        items.append(item);
    }
    tree->addTopLevelItems(top);
    tree->setRootIsDecorated(nested);
    tree->expandAll();
    // Sorting would take children out of the order the tool printed them in: flat tables only.
    if (!nested && columns > 2) {
        tree->header()->setSortIndicator(-1, Qt::AscendingOrder);
        tree->setSortingEnabled(true);
    }
    // A line without values runs across the columns; it does not decide how wide the first one is.
    for (int i = 0; !text && i < items.size(); ++i)
        if (table.rows[i].cells.size() == 1) items[i]->setFirstColumnSpanned(true);
    for (int c = 0; c + 1 < columns; ++c) {
        int width = QFontMetrics(tree->header()->font()).horizontalAdvance(tree->headerItem()->text(c));
        for (const QTreeWidgetItem *item : std::as_const(items)) {
            if (item->isFirstColumnSpanned()) continue;
            int depth = c == 0 && nested ? 1 : 0;
            for (const QTreeWidgetItem *p = item->parent(); p && c == 0; p = p->parent()) ++depth;
            width = std::max(width, QFontMetrics(item->font(c)).horizontalAdvance(item->text(c)) + depth * tree->indentation()
                                        + (item->icon(c).isNull() ? 0 : tree->iconSize().isValid() ? tree->iconSize().width() + 6 : 22));
        }
        tree->setColumnWidth(c, std::clamp(width + 2 * theme::GAP_L, 60, 420));
    }
    tree->header()->setStretchLastSection(!text);
    for (int c = 2; table.fill && c < columns; ++c) tree->header()->setSectionResizeMode(c, QHeaderView::Stretch);
    if (text) tree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    // Wrapped rows are measured at the column's width: measure again when it changes.
    auto *relayout = new QTimer(tree);
    relayout->setSingleShot(true);
    connect(relayout, &QTimer::timeout, tree, &QTreeView::doItemsLayout);
    connect(tree->header(), &QHeaderView::sectionResized, relayout, [relayout] { relayout->start(); });
    connect(tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int column) {
        const QVariant index = item->data(column, Qt::UserRole);
        // Later: the answer to this signal replaces the tables, and with them the clicked item.
        if (index.isValid()) QTimer::singleShot(0, this, [this, i = index.toInt()] { Q_EMIT hiddenClicked(i); });
    });
    auto *copy = new QShortcut(QKeySequence::Copy, tree);
    copy->setContext(Qt::WidgetWithChildrenShortcut);
    connect(copy, &QShortcut::activated, tree, [tree] { QApplication::clipboard()->setText(rowsText(tree, true)); });
    tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tree, &QWidget::customContextMenuRequested, this, [this, tree](const QPoint &at) { contextMenu(tree, at); });
    return tree;
}

void View::contextMenu(QTreeWidget *tree, const QPoint &at) {
    QMenu menu(this);
    const auto put = [](const QString &text) { QApplication::clipboard()->setText(text); };
    if (const auto *item = tree->itemAt(at)) {
        const QString cell = item->text(std::max(0, tree->columnAt(at.x())));
        menu.addAction(tr("Copy cell"), this, [put, cell] { put(cell); })->setEnabled(!cell.isEmpty());
        menu.addAction(tr("Copy selected rows"), this, [put, tree] { put(rowsText(tree, true)); });
    }
    menu.addAction(tr("Copy table"), this, [put, tree] { put(rowsText(tree, false)); });
    menu.exec(tree->viewport()->mapToGlobal(at));
}

QString View::rowsText(const QTreeWidget *tree, bool selectedOnly) {
    QStringList lines;
    if (!tree->isHeaderHidden()) {
        QStringList head;
        for (int c = 0; c < tree->columnCount(); ++c) head << tree->headerItem()->text(c);
        if (!selectedOnly) lines << head.join(QLatin1Char('\t'));
    }
    for (QTreeWidgetItemIterator it(const_cast<QTreeWidget *>(tree)); *it; ++it) {
        if (selectedOnly && !(*it)->isSelected()) continue;
        QStringList cells;
        for (int c = 0; c < tree->columnCount(); ++c) cells << (*it)->text(c);
        int depth = 0;
        for (const QTreeWidgetItem *p = (*it)->parent(); p; p = p->parent()) ++depth;
        lines << QString(2 * depth, QLatin1Char(' ')) + cells.join(QLatin1Char('\t'));
    }
    return lines.join(QLatin1Char('\n'));
}

QString View::copyText() const {
    if (raw_ && tabs_->currentWidget() == raw_) return raw_->toPlainText();
    return current() ? rowsText(current(), false) : QString();
}

View::Hit View::find(const QString &needle, bool restart) {
    if (raw_ && tabs_->currentWidget() == raw_) {
        if (restart) raw_->moveCursor(QTextCursor::Start);
        if (needle.isEmpty()) return {};
        if (!raw_->find(needle)) { raw_->moveCursor(QTextCursor::Start); raw_->find(needle); }  // wrap
        const QString all = raw_->toPlainText();
        const qsizetype end = raw_->textCursor().selectionStart();
        return {raw_->textCursor().hasSelection() ? int(all.left(end).count(needle, Qt::CaseInsensitive)) + 1 : 0, int(all.count(needle, Qt::CaseInsensitive))};
    }
    QList<std::pair<int, QTreeWidgetItem *>> hits;
    int selected = -1;
    for (int t = 0; t < tabs_->count() && !needle.isEmpty(); ++t) {
        auto *tree = qobject_cast<QTreeWidget *>(tabs_->widget(t));
        if (!tree) continue;
        for (QTreeWidgetItemIterator it(tree); *it; ++it)
            for (int c = 0; c < tree->columnCount(); ++c)
                if ((*it)->text(c).contains(needle, Qt::CaseInsensitive)) {
                    if (t == tabs_->currentIndex() && *it == tree->currentItem()) selected = int(hits.size());
                    hits.append({t, *it});
                    break;
                }
    }
    if (hits.isEmpty()) {
        if (current()) current()->clearSelection();
        return {};
    }
    const int at = restart ? 0 : (selected + 1) % int(hits.size());
    tabs_->setCurrentIndex(hits[at].first);
    current()->setCurrentItem(hits[at].second);
    current()->scrollToItem(hits[at].second, QAbstractItemView::PositionAtCenter);
    return {at + 1, int(hits.size())};
}

}  // namespace outputtables
