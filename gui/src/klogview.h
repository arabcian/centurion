#pragma once
// Health → Kernel log: the pure part of the view. Parses the saved lines (klogpage.cpp persist),
// collapses repeats, and tells whether a message was seen in an earlier boot. No widgets here;
// tests/klogview_test.cpp covers it.
//
// Saved line: "<local time>  boot=<UUID or legacy 8 chars> seq=<n>  <LEVEL>  [<s>.<us>] <message>".
#include <QHash>
#include <QString>
#include <QStringView>
#include <QRegularExpression>
#include <optional>
#include <deque>
#include <vector>

namespace klogview {

struct Line {
    QString text;       // the saved line, trimmed
    QString time;       // "yyyy-MM-dd HH:mm:ss"
    QString boot;       // full boot UUID or legacy eight-character tag (not equivalent)
    quint64 seq = 0;
    int level = 4;      // 0 EMERG … 4 WARN (see levelIndex)
    qsizetype messageStart = 0;
    QString key;        // normalize(msg): the message with every digit run as '#'
    QStringView message() const { return QStringView(text).mid(messageStart); }
};

/// Index of a kernel level name (EMERG 0 … WARN 4), -1 when unknown.
int levelIndex(const QString &name);

std::optional<Line> parse(const QString &saved);
bool fullBootId(const QString &id);
/// Exact typed fields; empty values mean no restriction. Date bounds refer to
/// recorded local wall-clock dates, not monotonic time.
struct Filter {
    QString boot, kind, device, fromDate, toDate;
    int code = -1;
    bool valid() const;
    /// Precompile the literal device token once before scanning the log.
    QRegularExpression devicePattern() const;
    bool matches(const Line &line, const QString &eventKind, int eventCode, const QRegularExpression &token) const;
};

/// A message with its numbers (counters, addresses, process ids) replaced by '#'. Repeats of one
/// message differ only in those, so they share a key.
QString normalize(const QString &msg);
/// "Show only lines like this": the longest run of whole words without digits or '|' (device numbers,
/// addresses and counters differ between repeats; '|' would split the filter), at least 6 characters;
/// empty when the message has none. "nvme nvme0: I/O 12 QID 3 timeout, aborting" → "timeout, aborting".
QString stem(const QString &msg);

struct Row {
    Line first;         // the first occurrence: what is shown
    int count = 1;      // occurrences in the input
    QString last;       // time of the last occurrence
};

// Collect one exact record and its neighbours from an ordered stream. Unlike the
// normal tail view, this does not discard old records or apply display filters.
class ContextWindow {
public:
    ContextWindow(QString boot, quint64 seq, int before, int after);
    void append(const Line &line);
    std::vector<Row> rows() const;
    int mark() const { return mark_; }
private:
    QString boot_;
    quint64 seq_;
    int before_, after_, mark_ = -1;
    std::deque<Line> lines_;
};

/// One row per key when `groupRepeats`, otherwise one per line. Rows keep the order of first occurrence.
std::vector<Row> group(const std::deque<Line> &lines, bool groupRepeats);

/// Key → boot tag of its first occurrence. `all` must be in file (time) order and unfiltered, so
/// "first seen in this boot" is judged on the whole saved log.
QHash<QString, QString> firstBoots(const std::vector<Line> &all);

}  // namespace klogview
