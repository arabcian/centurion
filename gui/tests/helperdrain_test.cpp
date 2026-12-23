// Quitting with a helper stream open: it gets EOF and time to end, and one that ignores EOF does not hold up the exit.
#include "../src/helperdrain.h"

#include <QElapsedTimer>
#include <cstdio>

static int failures = 0, warnings = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QProcess *start(QCoreApplication &app, const QString &script) {
    auto *p = new QProcess(&app);
    p->start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), script});
    CHECK(p->waitForStarted());
    return p;
}

int main(int argc, char **argv) {
    qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &text) {
        if (text.contains(QLatin1String("Destroyed while process"))) ++warnings;
    });
    {
        QCoreApplication app(argc, argv);
        HelperDrain drain(app, 10000);
        // Ends a moment after EOF, like a root helper.
        const QString stream = QStringLiteral("while read -r l; do :; done; sleep 0.2");
        start(app, stream);
        start(app, stream);
    }
    CHECK(warnings == 0);
    {
        QCoreApplication app(argc, argv);
        QProcess *stuck = start(app, QStringLiteral("exec sleep 30"));
        QElapsedTimer t;
        t.start();
        { HelperDrain drain(app, 300); }
        CHECK(t.elapsed() < 5000);
        CHECK(stuck->state() == QProcess::Running);  // left to the application, as before
        stuck->kill();
        stuck->waitForFinished();
    }
    if (!failures) std::puts("helperdrain: ok");
    return failures ? 1 : 0;
}
