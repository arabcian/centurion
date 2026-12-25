#pragma once
// Health → Console: what the programs Centurion starts print, as a terminal would show it. Every QProcess the
// GUI creates is watched (consolelog::watch, called right after it is created, before the caller connects its own
// slots): its command line, the request it gets on stdin, its stdout / stderr lines and how it ended. The GUI's own
// Qt messages (qDebug … qFatal) are added too and still reach the terminal. Kept in memory for this session only
// (the last MAX_LINES lines), never written to disk. Secrets are masked: the unlock PIN, a backup passphrase and
// any other "pin" / "passphrase" / "password" / "secret" / "token" value in a JSON request or reply, and age
// secret keys.
//
// Output is logged without taking it from the caller: at each read notification the channel's buffer is peeked
// and only the bytes not logged before are added. Callers read from the front, so the logged bytes still in the
// buffer are the end of what was logged; the last bytes logged are kept to tell them from new output.
#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

class QProcess;

namespace consolelog {

enum class Kind { Command, Input, Stdout, Stderr, Exit, Failure, Message, Warning, Note };

struct Line {
    quint64 seq = 0;
    qint64 msecs = 0;  // wall clock, ms since the epoch
    Kind kind = Kind::Note;
    QString tag;       // "#12 tune-helper" for a program, the message type for a Qt message
    QString text;
};

inline constexpr int MAX_LINES = 20000;
inline constexpr qsizetype MAX_BYTES_PER_STREAM = 128 * 1024;  // per program and channel; then one note
// Output that looks binary (raw audio or video frames: a NUL byte or many control characters) is not shown: one
// note instead.
inline constexpr int MAX_LINE_CHARS = 4000;

/// Logs `p` from now on: call right after creating it, before the caller connects its own slots (they must not
/// read output before the console has seen it). Also gives the program a session of its own (childsession.h). `input`: what the caller writes to its stdin (JSON, masked).
/// `routine`: a line of its stdout that is only a signal to the caller and is repeated all the time; it is not logged.
void watch(QProcess *p, const QByteArray &input = {}, const QByteArray &routine = {});
/// A program started with QProcess::startDetached: only its command line can be shown.
void detached(const QString &program, const QStringList &arguments);
/// Adds the GUI's Qt messages; the handler that was installed before still prints them. Call once, in main().
void installMessageHandler();
void append(Kind kind, const QString &tag, const QString &text);
/// Up to `limit` kept lines with a seq above `after`, oldest first.
QList<Line> since(quint64 after, qsizetype limit = MAX_LINES);
void clear();
/// `text` with secret values replaced by "***": a JSON "pin" / "*_pin" / "*passphrase*" / "*password*" /
/// "*secret*" / "*token*" member (also in a cut-off line) and age secret keys. append() masks every line.
QString masked(const QString &text);

class Notifier : public QObject {
    Q_OBJECT
Q_SIGNALS:
    /// Lines were added or cleared; queued to the GUI thread, at most one pending at a time.
    void changed();
};
Notifier *notifier();

}  // namespace consolelog
