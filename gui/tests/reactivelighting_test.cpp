#include "../src/reactivelighting.h"

#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>
#include <cstdlib>
#include <iostream>

static QString testDirectory;

namespace privileged {
QString helperPath(const QString &name) { return testDirectory + '/' + name; }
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
while True:
    sys.stdout.buffer.write(bytes(2048))
    sys.stdout.buffer.flush()
    time.sleep(0.02)
)");
    script("lighting-helper", R"(#!/usr/bin/python3
import os, pathlib, sys
assert sys.argv[1:] == ["stream", "--layout"]
directory = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"])
print('{"ok":true,"streaming":true,"lamps":1,"layout":[[0,10,20]],"min_update_us":32000}', flush=True)
for line in sys.stdin:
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
    select->activated(2);
    check(select->currentIndex() == 1, "a second capture cannot replace a live session");
    select->activated(0);
    check(waitFor([&] { return QFile::exists(testDirectory + "/eof") && select->isEnabled(); }),
          "Off closes the stream and waits for a graceful helper exit");
    check(select->currentIndex() == 0, "capture mode resets after stop");
}
