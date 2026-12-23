// The approval check runs beside its window: a window that is destroyed first gets no answer, and the process still goes.
#include "../src/presetapprovals.h"

#include <QApplication>
#include <QDialog>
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

    // One unreadable copy, a stale one and the startup copy: each is known, and the list opens.
    const QByteArray sha(64, 'a');
    CHECK(helper.open(QIODevice::WriteOnly | QIODevice::Truncate));
    helper.write("#!/bin/sh\ncat >/dev/null\necho '{\"ok\":true,\"presets\":{\"Bad\":{\"current\":null,\"reason\":\"x\"},"
                 "\"Good\":{\"current\":true,\"sha256\":\"" + sha + "\"},"
                 "\"Old\":{\"current\":false,\"sha256\":\"" + sha + "\",\"reason\":\"this version approves different values for: k\"}},"
                 "\"boot\":{\"preset\":\"Old\",\"current\":false,\"sha256\":\"" + sha + "\",\"reason\":\"too many values\"}}'\n");
    helper.close();
    QWidget host;
    auto result = presetapprovals::CheckResult::Failed;
    bool answered = false;
    presetapprovals::check(&host, [&](presetapprovals::CheckResult r) { result = r; answered = true; });
    CHECK(waitFor([&] { return answered; }));
    CHECK(result == presetapprovals::CheckResult::Partial);
    CHECK(presetapprovals::notCurrent() == QStringList({"Bad", "Old"}));
    CHECK(presetapprovals::reason("Bad") == "The approved copy cannot be read" && presetapprovals::reason("Good").isEmpty());
    CHECK(presetapprovals::reason("Old") == "This version approves different values for: k");
    CHECK(presetapprovals::boot().set && presetapprovals::boot().preset == "Old" && presetapprovals::boot().reason.contains("too many values"));
    presetapprovals::Report report;
    const auto collect = [&](std::function<void(const presetapprovals::Report &)> done) { done(report); };
    const auto lists = [&] { return host.findChildren<QDialog *>("presetApprovalList").size(); };
    presetapprovals::showList(&host, collect, {}, true);
    CHECK(lists() == 0);  // after an update: nothing waits, no window
    report.waiting.append({presetapprovals::Waiting::Preset, "Bad", presetapprovals::reason("Bad"), {}});
    presetapprovals::showList(&host, collect, {}, true);
    presetapprovals::showList(&host, collect, {}, false);
    CHECK(lists() == 1);

    CHECK(helper.remove());
    QWidget missing;
    presetapprovals::check(&missing, answer);  // no helper: still one answer
    CHECK(waitFor([&] { return calls == 2 && processes() == 0; }));
    if (!failures) std::puts("presetapprovals: ok");
    return failures ? 1 : 0;
}
