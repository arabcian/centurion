#include "pageparts.h"
#include "consolepage.h"
#include "glyphs.h"

#include "consolelog.h"
#include "theme.h"

#include <QApplication>
#include <QDateTime>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

static constexpr int MAX_MARKS = 2000;  // matches painted at once; all are counted
static constexpr qsizetype PULL_BATCH = 256;

static QTextCharFormat colored(const char *color, bool bold = false) {
    QTextCharFormat f;
    f.setForeground(QColor(QString::fromLatin1(color)));
    if (bold) f.setFontWeight(QFont::Bold);
    return f;
}

static QTextCharFormat formatOf(const consolelog::Line &line) {
    using consolelog::Kind;
    switch (line.kind) {
    case Kind::Command: return colored(theme::ACCENT, true);
    case Kind::Input: return colored(theme::INFO);
    case Kind::Stdout: return colored(theme::FG);
    case Kind::Stderr: return colored(theme::WARN);
    case Kind::Exit: return colored(theme::OK);
    case Kind::Failure: return colored(theme::DANGER);
    case Kind::Message: return colored(theme::FG_DIM);
    case Kind::Warning:
        return colored(line.tag == QLatin1String("warning") ? theme::WARN : theme::DANGER);
    case Kind::Note: break;
    }
    return colored(theme::MUTED);
}

ConsolePage::ConsolePage(QWidget *parent) : QWidget(parent) {
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(8, 6, 8, 6);
    auto *hint = new QLabel(tr("Every program Centurion starts in this session — the request it is given, what it prints "
                               "and how it ends — and Centurion's own messages, as a terminal would show them. Kept in "
                               "memory only (the last %1 lines); PINs and passphrases are hidden.")
                                .arg(consolelog::MAX_LINES));
    hint->setWordWrap(true);
    hint->setProperty("role", "muted");
    v->addWidget(hint);

    auto *bar = new QHBoxLayout;
    search_ = new QLineEdit;
    search_->setPlaceholderText(tr("Search the output… (Ctrl+F)"));
    search_->setAccessibleName(tr("Search the console output"));
    search_->setToolTip(tr("Marks every match. Enter: next match, Shift+Enter: previous match. Not case-sensitive."));
    search_->setClearButtonEnabled(true);
    auto *previous = new QToolButton;
    previous->setArrowType(Qt::UpArrow);
    previous->setAutoRaise(true);
    previous->setToolTip(tr("Previous match (Shift+Enter)"));
    auto *next = new QToolButton;
    next->setArrowType(Qt::DownArrow);
    next->setAutoRaise(true);
    next->setToolTip(tr("Next match (Enter)"));
    matches_ = new QLabel;
    matches_->setProperty("role", "muted");
    auto *clear = new QPushButton(tr("Clear"));
    glyphs::button(clear, "trash");
    clear->setToolTip(tr("Empties the console. Programs that are still running keep adding their lines."));
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        centred({hint});
        search_->setFixedWidth(420);
        search_->setProperty("pill", true);
        v->insertWidget(0, (new ActionBar(matches_, strip({previous, search_, next}), clear))->bare(HEAD_ROW));
        delete bar;
    } else {
    bar->addWidget(search_, 1);
    bar->addWidget(previous);
    bar->addWidget(next);
    bar->addWidget(matches_);
    bar->addStretch();
    bar->addWidget(clear);
    v->addLayout(bar);
    }

    view_ = new QPlainTextEdit;
    view_->setObjectName(QStringLiteral("terminal"));
    view_->setReadOnly(true);
    view_->setUndoRedoEnabled(false);
    view_->setLineWrapMode(QPlainTextEdit::NoWrap);
    view_->setMaximumBlockCount(consolelog::MAX_LINES);
    view_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    v->addWidget(view_, 1);
    if (theme::experimentalEnabled()) v->addWidget(hint);  // what the page is follows what it shows

    rehighlight_ = new QTimer(this);
    rehighlight_->setSingleShot(true);
    rehighlight_->setInterval(250);
    connect(rehighlight_, &QTimer::timeout, this, &ConsolePage::highlight);

    connect(search_, &QLineEdit::textChanged, this, [this] {
        // The newest match first: the console's latest lines are at the bottom.
        view_->moveCursor(QTextCursor::End);
        find(true);
    });
    connect(search_, &QLineEdit::returnPressed, this, [this] { find(QApplication::keyboardModifiers() & Qt::ShiftModifier); });
    connect(previous, &QToolButton::clicked, this, [this] { find(true); });
    connect(next, &QToolButton::clicked, this, [this] { find(false); });
    auto *focusSearch = new QShortcut(QKeySequence::Find, this);
    focusSearch->setContext(Qt::WidgetWithChildrenShortcut);
    connect(focusSearch, &QShortcut::activated, this, [this] { search_->setFocus(); search_->selectAll(); });
    connect(clear, &QPushButton::clicked, this, [this] {
        consolelog::clear();
        view_->clear();
        highlight();
    });
    connect(consolelog::notifier(), &consolelog::Notifier::changed, this, [this] { if (isVisible()) pull(); });
    // Colours follow the theme: on a change the kept lines are written again.
    theme::bindPresentation(this, [this] {
        view_->clear();
        lastSeq_ = 0;
        if (isVisible()) pull();
    });
}

void ConsolePage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    pull();
    if (lastSeq_ == viewSeq_) {
        const int lastPosition = view_->document()->characterCount() - 1;
        QTextCursor cursor(view_->document());
        cursor.setPosition(std::min(selectionAnchor_, lastPosition));
        cursor.setPosition(std::min(selectionPosition_, lastPosition), QTextCursor::KeepAnchor);
        view_->setTextCursor(cursor);
    }
    auto *scroll = view_->verticalScrollBar();
    scroll->setValue(scrollPosition_ < 0 ? scroll->maximum() : scrollPosition_);
    rehighlight_->start();  // refresh the search count even if the log was cleared while hidden
}

void ConsolePage::hideEvent(QHideEvent *event) {
    const auto *scroll = view_->verticalScrollBar();
    scrollPosition_ = scroll->value() >= scroll->maximum() - 2 ? -1 : scroll->value();
    const QTextCursor cursor = view_->textCursor();
    selectionAnchor_ = cursor.anchor();
    selectionPosition_ = cursor.position();
    viewSeq_ = lastSeq_;
    rehighlight_->stop();
    view_->setExtraSelections({});
    view_->clear();
    lastSeq_ = 0;
    QWidget::hideEvent(event);
}

void ConsolePage::pull() {
    auto lines = consolelog::since(lastSeq_, PULL_BATCH);
    if (lines.isEmpty()) return;
    QScrollBar *scroll = view_->verticalScrollBar();
    const bool atEnd = scroll->value() >= scroll->maximum() - 2;
    const QTextCharFormat time = colored(theme::MUTED), tag = colored(theme::FG_DIM);
    QTextCursor c(view_->document());
    c.movePosition(QTextCursor::End);
    c.beginEditBlock();
    bool first = view_->document()->isEmpty();
    qsizetype remaining = consolelog::MAX_LINES;
    while (!lines.isEmpty()) {
        for (const consolelog::Line &line : std::as_const(lines)) {
            if (!first) c.insertBlock();
            first = false;
            c.insertText(QDateTime::fromMSecsSinceEpoch(line.msecs).toString(QStringLiteral("HH:mm:ss.zzz  ")), time);
            c.insertText(line.tag.leftJustified(20) + QStringLiteral("  "), tag);
            c.insertText(line.text, formatOf(line));
        }
        lastSeq_ = lines.constLast().seq;
        remaining -= lines.size();
        if (remaining <= 0) break;
        lines = consolelog::since(lastSeq_, std::min(remaining, PULL_BATCH));
    }
    c.endEditBlock();
    if (atEnd) scroll->setValue(scroll->maximum());
    if (!search_->text().isEmpty()) rehighlight_->start();
}

void ConsolePage::highlight() {
    const QString query = search_->text();
    QList<QTextEdit::ExtraSelection> marks;
    int total = 0, current = 0;
    if (!query.isEmpty()) {
        // Translucent, so the selected match (the text selection, painted over them) stands out.
        QColor tint(QString::fromLatin1(theme::ACCENT));
        tint.setAlphaF(0.35);
        QTextCharFormat mark;
        mark.setBackground(tint);
        const QTextCursor selected = view_->textCursor();
        QTextCursor c(view_->document());
        while (!(c = view_->document()->find(query, c)).isNull()) {
            ++total;
            if (selected.hasSelection() && c.selectionStart() == selected.selectionStart()) current = total;
            if (total <= MAX_MARKS) marks.append(QTextEdit::ExtraSelection{c, mark});
        }
    }
    view_->setExtraSelections(marks);
    if (query.isEmpty()) matches_->clear();
    else if (!total) matches_->setText(tr("No match"));
    else if (current) matches_->setText(tr("%1 / %2").arg(current).arg(total));
    else matches_->setText(tr("%1 matches").arg(total));
}

void ConsolePage::find(bool backward) {
    const QString query = search_->text();
    if (!query.isEmpty()) {
        const QTextDocument::FindFlags flags = backward ? QTextDocument::FindBackward : QTextDocument::FindFlags();
        QTextCursor match = view_->document()->find(query, view_->textCursor(), flags);
        if (match.isNull()) {  // past the last (or first) match: wrap around
            QTextCursor edge(view_->document());
            edge.movePosition(backward ? QTextCursor::End : QTextCursor::Start);
            match = view_->document()->find(query, edge, flags);
        }
        if (!match.isNull()) {
            view_->setTextCursor(match);
            view_->ensureCursorVisible();
        }
    } else {
        QTextCursor c = view_->textCursor();
        c.clearSelection();
        view_->setTextCursor(c);
    }
    highlight();
}
