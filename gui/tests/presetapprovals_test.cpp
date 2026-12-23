// The approval check runs beside its window: a window that is destroyed first gets no answer, and the process still goes.
#include "../src/presetapprovals.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QThread>
#include <QWidget>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static bool waitFor(const std::function<bool()> &done) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < 10000) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(5);
    }
    return done();
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    const QString dir = QStringLiteral(CENTURION_HELPER_DIR);
    CHECK(QDir().mkpath(dir));
    QFile helper(dir + QStringLiteral("/tune-helper"));
    CHECK(helper.open(QIODevice::WriteOnly | QIODevice::Truncate));
    helper.write("#!/bin/sh\ncat >/dev/null\nsleep 0.5\necho '{}'\n");
    helper.close();
    CHECK(helper.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    int calls = 0;
    const auto answer = [&calls](presetapprovals::CheckResult) { ++calls; };
    const auto processes = [&app] { return app.findChildren<QProcess *>().size(); };
    {
        QWidget window;
        presetapprovals::check(&window, answer);
        CHECK(waitFor([&] { return calls == 1; }));
        CHECK(waitFor([&] { return processes() == 0 && window.findChildren<QProcess *>().isEmpty(); }));
    }
    auto *window = new QWidget;
    presetapprovals::check(window, answer);
    QCoreApplication::processEvents();
    delete window;
    CHECK(calls == 1);
    CHECK(waitFor([&] { return processes() == 0; }));
    CHECK(calls == 1);

    CHECK(helper.remove());
    QWidget missing;
    presetapprovals::check(&missing, answer);  // no helper: still one answer
    CHECK(waitFor([&] { return calls == 2 && processes() == 0; }));
    if (!failures) std::puts("presetapprovals: ok");
    return failures ? 1 : 0;
}
