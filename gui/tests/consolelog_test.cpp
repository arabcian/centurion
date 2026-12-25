// Health → Console capture: every way the GUI reads a program's output still gets all of it, and the console gets
// the same lines once each; secrets are masked; the Qt message handler adds messages.
#include "../src/childsession.h"
#include "../src/consolelog.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QProcess>
#include <QTimer>

#include <cstdio>
#include <functional>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using consolelog::Kind;

static quint64 lastSeq() {
    const auto all = consolelog::since(0);
    return all.isEmpty() ? 0 : all.last().seq;
}

static QStringList texts(const QList<consolelog::Line> &lines, Kind kind) {
    QStringList out;
    for (const auto &l : lines) if (l.kind == kind) out << l.text;
    return out;
}

static void runLoop(QProcess *p) {
    QEventLoop loop;
    QObject::connect(p, &QProcess::finished, &loop, [&loop] { QTimer::singleShot(50, &loop, &QEventLoop::quit); });
    QTimer::singleShot(10000, &loop, &QEventLoop::quit);
    loop.exec();
}

static const QString STREAM = QStringLiteral("printf 'a\\n'; sleep 0.2; printf 'b\\nc'; sleep 0.2; printf 'd\\n'; printf 'err\\n' >&2; exit 3");

// One reading style: `attach` connects the caller's slots (after watch), the caller's bytes must be the program's.
static void style(const char *name, const std::function<void(QProcess *, QByteArray *)> &attach) {
    const quint64 before = lastSeq();
    QProcess p;
    consolelog::watch(&p);
    QByteArray got;
    attach(&p, &got);
    p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), STREAM});
    runLoop(&p);
    const auto lines = consolelog::since(before);
    const QStringList out = texts(lines, Kind::Stdout);
    if (got != "a\nb\ncd\n" || out != QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("cd")})
        std::fprintf(stderr, "%s: caller got '%s', console %s\n", name, got.constData(), qPrintable(out.join(QLatin1Char('|'))));
    CHECK(got == "a\nb\ncd\n");
    CHECK((out == QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("cd")}));
    CHECK(texts(lines, Kind::Stderr) == QStringList{QStringLiteral("err")});
    CHECK(texts(lines, Kind::Command).size() == 1 && texts(lines, Kind::Command).first().startsWith(QStringLiteral("$ /bin/sh -c ")));
    CHECK(texts(lines, Kind::Failure).size() == 1 && texts(lines, Kind::Failure).first().contains(QStringLiteral("code 3")));
    CHECK(!lines.isEmpty() && lines.first().kind == Kind::Command);
}

// A signal line a helper repeats for the caller stays out of the console and does not use up its room; the caller gets it.
static void routineLines() {
    const quint64 before = lastSeq();
    QProcess p;
    consolelog::watch(&p, {}, "tick");
    QByteArray got;
    QObject::connect(&p, &QProcess::readyReadStandardOutput, &p, [&] { got += p.readAllStandardOutput(); });
    p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("echo a; yes tick | head -n 40000; echo tick-b; echo c")});
    runLoop(&p);
    CHECK(got.size() == 40000 * 5 + 11);
    CHECK((texts(consolelog::since(before), Kind::Stdout) == QStringList{QStringLiteral("a"), QStringLiteral("tick-b"), QStringLiteral("c")}));
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    routineLines();

    style("readAll per notification", [](QProcess *p, QByteArray *got) {
        QObject::connect(p, &QProcess::readyReadStandardOutput, p, [p, got] { *got += p->readAllStandardOutput(); });
    });
    style("readAll on readyRead", [](QProcess *p, QByteArray *got) {
        QObject::connect(p, &QIODevice::readyRead, p, [p, got] { *got += p->readAll(); });
    });
    style("at the end", [](QProcess *p, QByteArray *got) {
        QObject::connect(p, &QProcess::finished, p, [p, got] { *got = p->readAllStandardOutput(); });
    });
    style("whole lines only", [](QProcess *p, QByteArray *got) {
        QObject::connect(p, &QProcess::readyReadStandardOutput, p, [p, got] { while (p->canReadLine()) *got += p->readLine(); });
        QObject::connect(p, &QProcess::finished, p, [p, got] { *got += p->readAllStandardOutput(); });
    });
    style("polling timer", [](QProcess *p, QByteArray *got) {
        auto *t = new QTimer(p);
        QObject::connect(t, &QTimer::timeout, p, [p, got] { *got += p->readAllStandardOutput(); });
        QObject::connect(p, &QProcess::finished, p, [p, got] { *got += p->readAllStandardOutput(); });
        t->start(30);
    });

    {   // Synchronous, read after the end.
        const quint64 before = lastSeq();
        QProcess p;
        consolelog::watch(&p);
        p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("echo one; echo two")});
        CHECK(p.waitForFinished(5000));
        CHECK(p.readAllStandardOutput() == "one\ntwo\n");
        CHECK((texts(consolelog::since(before), Kind::Stdout) == QStringList{QStringLiteral("one"), QStringLiteral("two")}));
        CHECK(texts(consolelog::since(before), Kind::Exit).size() == 1);
    }
    {   // Synchronous loop that drains while it waits, the same line again and again (no event loop in between).
        const quint64 before = lastSeq();
        QProcess p;
        consolelog::watch(&p);
        p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("for i in 1 2 3 4; do echo x; sleep 0.1; done")});
        CHECK(p.waitForStarted(3000));
        QByteArray got;
        while (p.state() != QProcess::NotRunning) { p.waitForReadyRead(100); got += p.readAllStandardOutput(); }
        got += p.readAllStandardOutput();
        CHECK(got == "x\nx\nx\nx\n");
        CHECK(texts(consolelog::since(before), Kind::Stdout).size() == 4);
    }
    {   // Merged channels, a request on stdin with a PIN, and a program that cannot start.
        const quint64 before = lastSeq();
        QProcess p;
        consolelog::watch(&p, R"({"op":"unlock","pin":"1234"})" "\n");
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("cat >/dev/null; echo out; echo err >&2")});
        p.write(R"({"op":"unlock","pin":"1234"})" "\n");
        p.closeWriteChannel();
        CHECK(p.waitForFinished(5000));
        CHECK(p.readAll() == "out\nerr\n");
        const auto lines = consolelog::since(before);
        CHECK((texts(lines, Kind::Stdout) == QStringList{QStringLiteral("out"), QStringLiteral("err")}));
        CHECK(texts(lines, Kind::Input) == QStringList{QStringLiteral(R"(< {"op":"unlock","pin":"***"})")});
        const quint64 mid = lastSeq();
        QProcess missing;
        consolelog::watch(&missing);
        missing.start(QStringLiteral("/nonexistent/centurion-console-test"), {});
        CHECK(!missing.waitForStarted(3000));
        const auto failed = consolelog::since(mid);
        CHECK(texts(failed, Kind::Command) == QStringList{QStringLiteral("$ /nonexistent/centurion-console-test")});
        CHECK(texts(failed, Kind::Failure).size() == 1);
    }
    {   // One program cannot fill the console: 128 KiB per channel, then one note.
        const quint64 before = lastSeq();
        QProcess p;
        consolelog::watch(&p);
        QObject::connect(&p, &QProcess::readyReadStandardOutput, &p, [&p] { p.readAllStandardOutput(); });
        p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("i=0; while [ $i -lt 40000 ]; do echo line$i; i=$((i+1)); done")});
        runLoop(&p);
        const auto lines = consolelog::since(before);
        qsizetype bytes = 0;
        for (const QString &t : texts(lines, Kind::Stdout)) bytes += t.size() + 1;
        CHECK(bytes <= consolelog::MAX_BYTES_PER_STREAM + 1 && bytes > consolelog::MAX_BYTES_PER_STREAM - 64);  // +1: the cut line has no newline
        CHECK(texts(lines, Kind::Stdout).first() == QStringLiteral("line0"));
        CHECK(texts(lines, Kind::Note).size() == 1);
        CHECK(texts(lines, Kind::Exit).size() == 1);
    }

    {   // Raw audio / video on stdout: one note instead of garbage; the caller still gets every byte.
        const quint64 before = lastSeq();
        QProcess p;
        consolelog::watch(&p);
        p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("echo text; printf 'a\\000b\\000c'")});
        CHECK(p.waitForFinished(5000));
        CHECK(p.readAllStandardOutput() == QByteArray("text\na\0b\0c", 10));
        const auto lines = consolelog::since(before);
        CHECK(texts(lines, Kind::Stdout).size() <= 1);
        CHECK(texts(lines, Kind::Note).size() == 1);
        for (const QString &t : texts(lines, Kind::Stdout)) CHECK(!t.contains(QChar(0)));
        const quint64 mid = lastSeq();
        QProcess noise;  // control bytes without a NUL (loud raw audio)
        consolelog::watch(&noise);
        noise.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("printf '\\001\\002\\003x\\004\\005\\006y\\n'")});
        CHECK(noise.waitForFinished(5000));
        CHECK(texts(consolelog::since(mid), Kind::Stdout).isEmpty() && texts(consolelog::since(mid), Kind::Note).size() == 1);
    }

    // Masking: secret members (also cut off), not booleans or words that merely contain "pin"; age keys.
    CHECK(consolelog::masked(QStringLiteral(R"({"pin":"1234","wrong_pin":false,"backup_passphrase":"a \"b\"","note":"spinning"})"))
          == QStringLiteral(R"({"pin":"***","wrong_pin":false,"backup_passphrase":"***","note":"spinning"})"));
    CHECK(consolelog::masked(QStringLiteral(R"({"op":"pin_set","pin":12345})")) == QStringLiteral(R"({"op":"pin_set","pin":"***"})"));
    CHECK(consolelog::masked(QStringLiteral(R"({"passphrase":"cut off here)")) == QStringLiteral(R"({"passphrase":"***")"));
    CHECK(consolelog::masked(QStringLiteral("AGE-SECRET-KEY-1QQQXYZ end")) == QStringLiteral("AGE-SECRET-KEY-*** end"));

    const quint64 beforeCompact = lastSeq();
    const QString latin = QStringLiteral("Résumé ").repeated(20);
    const QString unicode = QStringLiteral("Fan ölçümü 🌡 ").repeated(20);
    consolelog::append(Kind::Message, QStringLiteral("latin"), latin);
    consolelog::append(Kind::Message, QStringLiteral("unicode"), unicode);
    const auto page = consolelog::since(beforeCompact, 1);
    CHECK(page.size() == 1 && page.first().text == latin);
    const auto nextPage = consolelog::since(beforeCompact + 1, 1);
    CHECK(nextPage.size() == 1 && nextPage.first().text == unicode);
    CHECK(consolelog::since(beforeCompact, 0).isEmpty());
    // Long lines are cut; detached programs show their command; Qt messages are added.
    const quint64 before = lastSeq();
    consolelog::append(Kind::Note, QStringLiteral("t"), QString(consolelog::MAX_LINE_CHARS + 10, QLatin1Char('z')));
    consolelog::detached(QStringLiteral("/usr/bin/centurion-gamemode"), {QStringLiteral("PRE"), QStringLiteral("my game")});
    consolelog::installMessageHandler();
    qWarning("hello console");
    const auto lines = consolelog::since(before);
    CHECK(lines.size() == 4);
    if (lines.size() == 4) {
        CHECK(lines[0].text.startsWith(QString(consolelog::MAX_LINE_CHARS, QLatin1Char('z'))) && lines[0].text.size() < consolelog::MAX_LINE_CHARS + 40);
        CHECK(lines[1].text == QStringLiteral("$ /usr/bin/centurion-gamemode PRE 'my game'"));
        CHECK(lines[1].tag.endsWith(QStringLiteral(" centurion-gamemode")));
        CHECK(lines[3].kind == Kind::Warning && lines[3].tag == QStringLiteral("warning") && lines[3].text.contains(QStringLiteral("hello console")));
    }
    // Every program but pkexec gets a session of its own: root tells the unlocked window's pkexec by it (unlock.rs).
    {
        QProcess p;
        consolelog::watch(&p);
        p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QStringLiteral("cut -d' ' -f6 /proc/$$/stat; echo $$")});
        CHECK(p.waitForFinished(10000));
        const auto ids = p.readAllStandardOutput().split('\n');
        CHECK(ids.size() >= 2 && !ids[0].isEmpty() && ids[0] == ids[1] && ids[0].toInt() != ::getsid(0));
    }
    CHECK(childsession::isPkexec(QStringLiteral("/usr/bin/pkexec")) && childsession::isPkexec(QStringLiteral("/bin/pkexec")));
    CHECK(!childsession::isPkexec(QStringLiteral("pkexec")) && !childsession::isPkexec(QStringLiteral("/home/u/bin/pkexec")));
    int changed = 0;
    QObject::connect(consolelog::notifier(), &consolelog::Notifier::changed, [&changed] { ++changed; });
    consolelog::clear();
    QCoreApplication::processEvents();
    CHECK(consolelog::since(0).isEmpty());
    CHECK(changed == 1);

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
