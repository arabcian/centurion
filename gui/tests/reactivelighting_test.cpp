#include "../src/reactivelighting.h"

#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QLabel>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>
#include <cstdlib>
#include <iostream>

static QString testDirectory;

namespace privileged {
QString helperPath(const QString &name) { return testDirectory + '/' + name; }
QString pkexecPath() { return helperPath(QStringLiteral("pkexec")); }
}

static void check(bool ok, const char *message) {
    if (ok) return;
    std::cerr << message << '\n';
    std::exit(1);
}

static void script(const QString &name, const QByteArray &body) {
    QFile file(testDirectory + '/' + name);
    check(file.open(QIODevice::WriteOnly) && file.write(body) == body.size(), "write process fixture");
    check(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner), "make fixture executable");
}

static bool waitFor(const auto &predicate) {
    QElapsedTimer timeout;
    timeout.start();
    while (!predicate() && timeout.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return predicate();
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QTemporaryDir temp;
    check(temp.isValid(), "create fixture directory");
    testDirectory = temp.path();
    qputenv("PATH", testDirectory.toUtf8() + ':' + qgetenv("PATH"));
    qputenv("CENTURION_TEST_LIGHTING_DIR", testDirectory.toUtf8());
    script("parec", R"(#!/usr/bin/python3
import sys, time
assert "--device=@DEFAULT_MONITOR@" in sys.argv
assert "--channels=2" in sys.argv
while True:
    sys.stdout.buffer.write(bytes(2048))
    sys.stdout.buffer.flush()
    time.sleep(0.02)
)");
    script("pkexec", R"(#!/usr/bin/python3
import os, pathlib, sys
assert sys.argv[1] == "--disable-internal-agent"
assert sys.argv[3:] == ["stream", "--layout"]
directory = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"])
with (directory / "authorized").open("a") as calls:
    calls.write("1")
if os.environ.get("CENTURION_TEST_CANCEL_AUTH"):
    sys.exit(126)
os.environ["CENTURION_TEST_AUTHORIZED"] = "1"
os.execv(sys.argv[2], sys.argv[2:])
)");
    script("lighting-helper", R"(#!/usr/bin/python3
import os, pathlib, sys
assert sys.argv[1:] == ["stream", "--layout"]
directory = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"])
if os.environ.get("CENTURION_TEST_NEEDS_AUTH") and not os.environ.get("CENTURION_TEST_AUTHORIZED"):
    print('{"ok":false,"denied":true}', flush=True)
    sys.exit(1)
print('{"ok":true,"streaming":true,"lamps":1,"layout":[[0,10,20]],"min_update_us":32000}', flush=True)
for line in sys.stdin:
    if os.environ.get("CENTURION_TEST_PRESET"):
        assert len(line.strip()) == 6 and int(line, 16) > 0
    else:
        assert line == "000000\n"
    (directory / "frame").touch()
(directory / "eof").touch()
print('{"ok":true,"frames":1}', flush=True)
)");

    ReactiveLighting controller;
    QWidget parent;
    auto *select = controller.controls(&parent)->findChild<QComboBox *>();
    check(select && select->currentIndex() == 0, "live lighting is off at startup");
    check(!QFile::exists(testDirectory + "/frame"), "no capture before opt-in");
    select->activated(1);
    check(waitFor([] { return QFile::exists(testDirectory + "/frame"); }), "audio flows to helper in lamp format");
    check(select->currentIndex() == 1, "audio mode selected");
    check(waitFor([&] {
        for (auto *label : parent.findChildren<QLabel *>())
            if (label->text().startsWith("Waiting for sound")) return true;
        return false;
    }), "silent playback is distinguished from startup or a helper error");
    for (const char *name : {"Sound loom", "Stereo wings", "Cross echo", "Vinyl groove", "Pendulum",
                             "Chord garden", "Rhythm weave", "Audio reactive"}) {
        const int index = select->findText(QString::fromLatin1(name));
        check(index >= 0, "audio effect listed");
        select->activated(index);
        check(select->currentIndex() == index && !QFile::exists(testDirectory + "/eof"),
              "switch audio effects without closing the existing stream");
    }
    select->activated(2);
    check(select->currentIndex() == 1, "a second capture cannot replace a live session");
    select->activated(0);
    check(waitFor([&] { return QFile::exists(testDirectory + "/eof") && select->isEnabled(); }),
          "Off closes the stream and waits for a graceful helper exit");
    check(select->currentIndex() == 0, "capture mode resets after stop");
    const auto framePath = testDirectory + "/frame";
    const auto eofPath = testDirectory + "/eof";
    const auto authPath = testDirectory + "/authorized";
    check(!QFile::exists(authPath), "direct access does not invoke pkexec");
    check(QFile::remove(framePath) && QFile::remove(eofPath), "reset frame and EOF markers");
    qputenv("CENTURION_TEST_NEEDS_AUTH", "1");
    select->activated(1);
    check(waitFor([&] { return QFile::exists(framePath); }), "access denial retries with authorization");
    select->activated(0);
    check(waitFor([&] { return QFile::exists(eofPath) && select->isEnabled(); }),
          "authorized stream restores on EOF");
    QFile calls(authPath);
    check(calls.open(QIODevice::ReadOnly) && calls.readAll() == "1", "one authorization attempt per stream");
    check(QFile::remove(framePath), "reset frame marker after authorized stream");
    QString failure;
    QObject::connect(&controller, &ReactiveLighting::failed, &parent, [&](const QString &message) { failure = message; });
    qputenv("CENTURION_TEST_CANCEL_AUTH", "1");
    select->activated(1);
    check(waitFor([&] { return !failure.isEmpty() && select->isEnabled(); }), "cancelled authorization returns to Off");
    check(failure.contains("cancelled or denied") && select->currentIndex() == 0 && !QFile::exists(framePath),
          "cancelled authorization reports its cause without streaming");
    qunsetenv("CENTURION_TEST_NEEDS_AUTH");
    qunsetenv("CENTURION_TEST_CANCEL_AUTH");
    qputenv("CENTURION_TEST_PRESET", "1");
    check(QFile::remove(eofPath), "reset EOF marker before effect");
    const int effect = select->findText("Spiral rainbow");
    check(effect >= 0, "LampArray effect is available in the live lighting menu");
    select->activated(effect);
    check(waitFor([&] { return QFile::exists(framePath); }), "effect sends color without audio or screen capture");
    select->activated(0);
    check(waitFor([&] { return QFile::exists(eofPath) && select->isEnabled(); }), "effect restores on EOF");
}
