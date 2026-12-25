#include "consolelog.h"

#include "childsession.h"
#include "perfprobe.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <memory>
#include <variant>

namespace consolelog {

namespace {

struct StoredLine {
    quint64 seq;
    qint64 msecs;
    Kind kind;
    QString tag;
    std::variant<QString, QByteArray> text;

    Line toLine() const {
        const auto *compact = std::get_if<QByteArray>(&text);
        return {seq, msecs, kind, tag, compact ? QString::fromLatin1(*compact) : std::get<QString>(text)};
    }
};

struct Store {
    QMutex mutex;
    std::deque<StoredLine> lines;
    quint64 seq = 0;
    std::atomic_bool pending{false};
};

Store &store() {
    static Store s;
    return s;
}

std::atomic<quint64> programs{0};
QtMessageHandler previousHandler = nullptr;

// One changed() at a time is queued; it reports every line added before it is delivered.
void notify() {
    if (!QCoreApplication::instance() || store().pending.exchange(true)) return;
    Notifier *n = notifier();
    QMetaObject::invokeMethod(n, [n] {
        store().pending = false;
        Q_EMIT n->changed();
    }, Qt::QueuedConnection);
}

QString tx(const char *s) { return QCoreApplication::translate("consolelog", s); }

// One channel of a watched program.
struct Stream {
    qsizetype logged = 0;   // bytes at the front of the buffer that were logged (exact after a reconcile)
    QByteArray tail;        // the last bytes logged: the end of the logged bytes still in the buffer
    QByteArray partial;     // logged bytes after the last newline
    qsizetype shown = 0;    // bytes passed to the console so far
    bool capped = false;    // MAX_BYTES_PER_STREAM reached: nothing more is read
    bool reconcile = false; // a zero timer will take `logged` from the buffer after the caller's slots ran
};

struct Watch {
    QString tag;
    int readyReadChannel = -1;  // the channel readyRead() reported; its channelReadyRead() follows for the same bytes
    bool headed = false;
    QElapsedTimer clock;
    QByteArray input, routine;
    Stream out, err;
};

constexpr qsizetype TAIL = 512;

QString quoted(const QString &arg) {
    static const QString special = QStringLiteral(" \t\n'\"\\$`&|;<>()*?[]{}~#!");
    bool plain = !arg.isEmpty();
    for (const QChar c : arg) if (special.contains(c)) { plain = false; break; }
    if (plain) return arg;
    QString q = arg;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

QString commandLine(const QString &program, const QStringList &arguments) {
    QStringList parts{quoted(program)};
    for (const QString &a : arguments) parts << quoted(a);
    return QStringLiteral("$ ") + parts.join(QLatin1Char(' '));
}

// "tune-helper" for pkexec /usr/libexec/centurion/tune-helper, the program's file name otherwise.
QString shortName(const QString &program, const QStringList &arguments) {
    QString name = QFileInfo(program).fileName();
    // pkexec's own options come before the program.
    const auto run = std::find_if(arguments.cbegin(), arguments.cend(), [](const QString &a) { return !a.startsWith(QLatin1String("--")); });
    if (name == QLatin1String("pkexec") && run != arguments.cend()) name = QFileInfo(*run).fileName();
    return name.isEmpty() ? QStringLiteral("?") : name;
}

QString duration(qint64 ms) {
    return ms < 1000 ? QStringLiteral("%1 ms").arg(ms) : QStringLiteral("%1 s").arg(double(ms) / 1000.0, 0, 'f', 1);
}

void head(QProcess *p, Watch &w) {
    if (w.headed) return;
    w.headed = true;
    w.tag = QStringLiteral("#%1 %2").arg(++programs).arg(shortName(p->program(), p->arguments()));
    perfprobe::exec(shortName(p->program(), p->arguments()));
    w.clock.start();
    append(Kind::Command, w.tag, commandLine(p->program(), p->arguments()));
    for (const QByteArray &line : w.input.trimmed().split('\n'))
        if (!line.trimmed().isEmpty()) append(Kind::Input, w.tag, QStringLiteral("< ") + QString::fromUtf8(line.trimmed()));
    w.input.clear();
}

void emitLine(const Watch &w, Kind kind, QByteArray line) {
    if (line.endsWith('\r')) line.chop(1);
    line = line.mid(line.lastIndexOf('\r') + 1);  // a carriage return overwrites the line, as in a terminal
    append(kind, w.tag, QString::fromUtf8(line));
}

void flush(const Watch &w, Stream &s, Kind kind) {
    if (s.partial.isEmpty()) return;
    emitLine(w, kind, s.partial);
    s.partial.clear();
}

// Raw audio / video or other data a terminal would only garble: a NUL byte, or over 5 % control characters
// (tab, newline, carriage return and ESC do not count).
bool binary(const QByteArray &bytes) {
    qsizetype control = 0;
    for (const char c : bytes) {
        const auto u = static_cast<unsigned char>(c);
        if (u == 0) return true;
        if (u < 0x20 && u != '\t' && u != '\n' && u != '\r' && u != 0x1b) ++control;
    }
    return control * 20 > bytes.size();
}

void feed(const Watch &w, Stream &s, Kind kind, QByteArray bytes) {
    if (bytes.isEmpty() || s.capped) return;
    if (binary(bytes)) {
        s.capped = true;
        flush(w, s, kind);
        append(Kind::Note, w.tag, tx(QT_TRANSLATE_NOOP("consolelog", "… binary data (audio, video or similar) is not shown here.")));
        return;
    }
    const qsizetype room = MAX_BYTES_PER_STREAM - s.shown;
    const bool cap = bytes.size() > room;
    if (cap) bytes.truncate(room);
    s.shown += bytes.size();
    s.partial += bytes;
    qsizetype start = 0, nl;
    while ((nl = s.partial.indexOf('\n', start)) >= 0) {
        const QByteArray line = s.partial.mid(start, nl - start);
        if (kind == Kind::Stdout && !w.routine.isEmpty() && line == w.routine) s.shown -= line.size() + 1;
        else emitLine(w, kind, line);
        start = nl + 1;
    }
    s.partial.remove(0, start);
    if (s.partial.size() > 4 * MAX_LINE_CHARS) flush(w, s, kind);  // a line that does not end
    if (cap) {
        s.capped = true;
        flush(w, s, kind);
        append(Kind::Note, w.tag, tx(QT_TRANSLATE_NOOP("consolelog", "… more output is not shown here (over %1 KiB from this program).")).arg(MAX_BYTES_PER_STREAM / 1024));
    }
}

bool readable(const QProcess *p) { return p->openMode() & QIODevice::ReadOnly; }

// The buffer of one channel, as the caller would read it; nothing is taken from it.
QByteArray peekChannel(QProcess *p, QProcess::ProcessChannel ch, bool sizeOnly, qint64 *size) {
    const auto previous = p->readChannel();
    if (previous != ch) p->setReadChannel(ch);
    const qint64 n = p->bytesAvailable();
    const QByteArray bytes = sizeOnly || n <= 0 ? QByteArray() : p->peek(n);
    if (previous != ch) p->setReadChannel(previous);
    if (size) *size = n;
    return bytes;
}

// How many leading bytes of `buffer` were logged before. The caller reads from the front, so they are the end of
// what was logged, at most `logged` of them; the kept tail tells them apart from new output. `arrived`: the call
// is for a notification of new output, so at least the last byte is new.
qsizetype alreadyLogged(const QByteArray &buffer, qsizetype logged, const QByteArray &tail, bool arrived) {
    for (qsizetype n = std::min(logged, buffer.size() - (arrived ? 1 : 0)); n > 0; --n) {
        const qsizetype k = std::min(n, tail.size());
        if (k > 0 && buffer.at(n - 1) == tail.back() &&
            std::memcmp(buffer.constData() + n - k, tail.constData() + tail.size() - k, size_t(k)) == 0)
            return n;
    }
    return 0;
}

void readNew(QProcess *p, QProcess::ProcessChannel ch, const std::shared_ptr<Watch> &w, bool arrived) {
    Stream &s = ch == QProcess::StandardOutput ? w->out : w->err;
    if (s.capped || !readable(p)) return;
    const QByteArray buffer = peekChannel(p, ch, false, nullptr);
    const qsizetype seen = alreadyLogged(buffer, s.logged, s.tail, arrived);
    s.logged = buffer.size();
    if (buffer.size() > seen) {
        s.tail = buffer.right(TAIL);
        head(p, *w);
        feed(*w, s, ch == QProcess::StandardOutput ? Kind::Stdout : Kind::Stderr, buffer.mid(seen));
    }
    if (s.reconcile) return;
    // After the caller's slots for this notification: what is left in the buffer was all logged.
    s.reconcile = true;
    QTimer::singleShot(0, p, [p, ch, w] {
        Stream &st = ch == QProcess::StandardOutput ? w->out : w->err;
        st.reconcile = false;
        qint64 n = 0;
        if (readable(p)) peekChannel(p, ch, true, &n);
        st.logged = std::max<qint64>(0, n);
    });
}

}  // namespace

void watch(QProcess *p, const QByteArray &input, const QByteArray &routine) {
    if (!p) return;
    childsession::install(p);
    notifier();
    auto w = std::make_shared<Watch>();
    w->input = masked(QString::fromUtf8(input)).toUtf8();
    w->routine = routine;
    // Connected before the caller's slots, so these run first for every signal.
    QObject::connect(p, &QProcess::started, p, [p, w] { head(p, *w); });
    // Each arrival of output emits readyRead() (for the current read channel) and then channelReadyRead().
    QObject::connect(p, &QIODevice::readyRead, p, [p, w] {
        w->readyReadChannel = p->readChannel();
        readNew(p, p->readChannel(), w, true);
    });
    QObject::connect(p, &QIODevice::channelReadyRead, p, [p, w](int ch) {
        const bool reported = w->readyReadChannel == ch;
        w->readyReadChannel = -1;
        readNew(p, ch == 1 ? QProcess::StandardError : QProcess::StandardOutput, w, !reported);
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [p, w](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;  // timeouts of waitFor…() are not events of the program
        head(p, *w);
        append(Kind::Failure, w->tag, tx(QT_TRANSLATE_NOOP("consolelog", "could not start: %1")).arg(p->errorString()));
    });
    QObject::connect(p, &QProcess::finished, p, [p, w](int code, QProcess::ExitStatus status) {
        head(p, *w);
        readNew(p, QProcess::StandardOutput, w, false);
        readNew(p, QProcess::StandardError, w, false);
        flush(*w, w->out, Kind::Stdout);
        flush(*w, w->err, Kind::Stderr);
        const QString took = duration(w->clock.elapsed());
        if (status != QProcess::NormalExit) append(Kind::Failure, w->tag, tx(QT_TRANSLATE_NOOP("consolelog", "crashed or was stopped after %1")).arg(took));
        else append(code == 0 ? Kind::Exit : Kind::Failure, w->tag, tx(QT_TRANSLATE_NOOP("consolelog", "exited with code %1 after %2")).arg(code).arg(took));
    });
}

void detached(const QString &program, const QStringList &arguments) {
    notifier();
    const QString tag = QStringLiteral("#%1 %2").arg(++programs).arg(shortName(program, arguments));
    append(Kind::Command, tag, commandLine(program, arguments));
    append(Kind::Note, tag, tx(QT_TRANSLATE_NOOP("consolelog", "started on its own; its output does not come back to Centurion")));
}

static void messageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    static thread_local bool inside = false;  // a message raised while one is being added is only printed
    if (!inside) {
        inside = true;
        const char *name = type == QtDebugMsg ? "debug" : type == QtInfoMsg ? "info" : type == QtWarningMsg ? "warning"
                         : type == QtCriticalMsg ? "critical" : "fatal";
        append(type == QtDebugMsg || type == QtInfoMsg ? Kind::Message : Kind::Warning, QString::fromLatin1(name),
               qFormatLogMessage(type, context, message));
        inside = false;
    }
    if (previousHandler) previousHandler(type, context, message);
}

void installMessageHandler() {
    notifier();
    const QtMessageHandler previous = qInstallMessageHandler(messageHandler);
    if (previous != messageHandler) previousHandler = previous;
}

QString masked(const QString &text) {
    // "pin": "1234", "backup_passphrase":"…", also when the line was cut inside the value.
    static const QRegularExpression member(
        QStringLiteral(R"re(("(?:pin|[^"\\]*_pin|[^"\\]*(?:passphrase|password|secret|token)[^"\\]*)"\s*:\s*))re"
                       R"re(("(?:[^"\\]|\\.)*(?:"|$)|-?[0-9][0-9.eE+-]*))re"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression ageKey(QStringLiteral("AGE-SECRET-KEY-[0-9A-Za-z]+"));
    QString out = text;
    if (out.contains(QLatin1Char('"'))) out.replace(member, QStringLiteral("\\1\"***\""));
    if (out.contains(QLatin1String("AGE-SECRET-KEY-"))) out.replace(ageKey, QStringLiteral("AGE-SECRET-KEY-***"));
    return out;
}

void append(Kind kind, const QString &tag, const QString &text) {
    QString t = masked(text);
    if (t.size() > MAX_LINE_CHARS) {
        const qsizetype more = t.size() - MAX_LINE_CHARS;
        t = QStringView(t).left(MAX_LINE_CHARS).toString()
            + tx(QT_TRANSLATE_NOOP("consolelog", " … (%1 more characters)")).arg(more);
    }
    // Keep long Latin-1 helper output at one byte per character. Small lines
    // can share the original QString allocation.
    StoredLine line{0, QDateTime::currentMSecsSinceEpoch(), kind, tag, {}};
    if (t.size() >= 32 && std::all_of(t.cbegin(), t.cend(), [](QChar c) { return c.unicode() <= 0xff; })) {
        line.text = t.toLatin1();
    } else {
        if (t.capacity() > 2 * t.size()) t.squeeze();
        line.text = std::move(t);
    }
    Store &s = store();
    {
        QMutexLocker lock(&s.mutex);
        line.seq = ++s.seq;
        s.lines.push_back(std::move(line));
        while (s.lines.size() > size_t(MAX_LINES)) s.lines.pop_front();
    }
    notify();
}

QList<Line> since(quint64 after, qsizetype limit) {
    Store &s = store();
    QMutexLocker lock(&s.mutex);
    QList<Line> out;
    const auto first = std::upper_bound(s.lines.cbegin(), s.lines.cend(), after,
        [](quint64 seq, const StoredLine &line) { return seq < line.seq; });
    const auto count = std::clamp<qsizetype>(limit, 0, s.lines.cend() - first);
    out.reserve(count);
    for (auto it = first; it != first + count; ++it) out.append(it->toLine());
    return out;
}

void clear() {
    Store &s = store();
    {
        QMutexLocker lock(&s.mutex);
        s.lines.clear();
    }
    notify();
}

Notifier *notifier() {
    // Lives as long as the process (never deleted: a message can arrive during shutdown). Its signal is
    // delivered on the GUI thread whichever thread created it.
    static Notifier *const n = [] {
        auto *created = new Notifier;
        if (auto *app = QCoreApplication::instance()) created->moveToThread(app->thread());
        return created;
    }();
    return n;
}

}  // namespace consolelog
