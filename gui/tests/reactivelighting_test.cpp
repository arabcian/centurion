#include "../src/reactivelighting.h"
#include "../src/lightingaccess.h"
#include "../src/privileged.h"

#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>
#include <cstdlib>
#include <iostream>

static QString testDirectory;

namespace privileged {
QString helperPath(const QString &name) { return testDirectory + '/' + name; }
QString pkexecPath() { return helperPath(QStringLiteral("pkexec")); }
QString Result::message() const { return error; }
void runUntilExit(const QString &helper, const QJsonObject &payload, QObject *context, Callback callback,
                  int, std::function<void()>, std::uint64_t) {
    auto *process = new QProcess(context);
    QObject::connect(process, &QProcess::finished, context, [process, callback](int code) {
        const auto reply = QJsonDocument::fromJson(process->readAllStandardOutput()).object();
        process->deleteLater();
        callback({code == 0, reply, {}});
    });
    process->start(pkexecPath(), {QStringLiteral("--disable-internal-agent"), helper});
    process->write(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    process->closeWriteChannel();
}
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

static bool waitFor(const auto &predicate, qint64 limit = 5000) {
    QElapsedTimer timeout;
    timeout.start();
    while (!predicate() && timeout.elapsed() < limit) {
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
    // The saved live effect goes to this directory's gui.ini, never the user's.
    qputenv("XDG_CONFIG_HOME", testDirectory.toUtf8());
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    check(settings.fileName().startsWith(testDirectory), "settings stay in the fixture directory");
    const auto saved = [&settings] {
        settings.sync();
        return settings.value(QStringLiteral("lighting/live_mode")).toString();
    };
    qputenv("PATH", testDirectory.toUtf8() + ':' + qgetenv("PATH"));
    qputenv("CENTURION_TEST_LIGHTING_DIR", testDirectory.toUtf8());
    script("parec", R"(#!/usr/bin/python3
import os, pathlib, sys, time
assert "--device=@DEFAULT_MONITOR@" in sys.argv
assert "--channels=2" in sys.argv
failures = int(os.environ.get("CENTURION_TEST_PAREC_FAILURES", "0"))
if failures:
    counter = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"]) / "parec-runs"
    runs = len(counter.read_text()) if counter.exists() else 0
    counter.write_text("1" * (runs + 1))
    if runs < failures:
        sys.exit(1)  # no sound server yet
while True:
    sys.stdout.buffer.write(bytes(2048))
    sys.stdout.buffer.flush()
    time.sleep(0.02)
)");
    script("pkexec", R"(#!/usr/bin/python3
import json, os, pathlib, sys, time
assert sys.argv[1] == "--disable-internal-agent"
directory = pathlib.Path(os.environ["CENTURION_TEST_LIGHTING_DIR"])
if len(sys.argv) == 3:
    assert json.load(sys.stdin) == {"op": "authorize"}
    with (directory / "grant").open("a") as calls:
        calls.write("1")
    if os.environ.get("CENTURION_TEST_CANCEL_AUTH"):
        sys.exit(126)
    time.sleep(0.1)
    print('{"ok":true}', flush=True)
    sys.exit(0)
assert sys.argv[3:] == ["stream", "--layout"]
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
    # One lamp in "rrggbb". Silent playback still lights it with the dim backdrop.
    assert len(line) == 7 and line.endswith("\n") and int(line, 16) > 0
    (directory / "frame").touch()
(directory / "eof").touch()
print('{"ok":true,"frames":1}', flush=True)
)");

    const auto framePath = testDirectory + "/frame";
    const auto eofPath = testDirectory + "/eof";
    const auto authPath = testDirectory + "/authorized";
    const auto grantPath = testDirectory + "/grant";
    LightingAccess access;
    const auto grant = [&] {
        access.grant();
        check(waitFor([&] { return access.granted(); }), "administrator authorization unlocks the controls");
    };
    ReactiveLighting controller(access);
    QWidget parent;
    auto *select = controller.controls(&parent)->findChild<QComboBox *>();
    auto *rotation = parent.findChild<QCheckBox *>();
    QMenu live;
    controller.addMenuActions(&live);
    auto *audioMenu = live.actions().at(2)->menu();
    auto *screenMenu = live.actions().at(3)->menu();
    check(audioMenu && audioMenu->title() == "Audio effects" && screenMenu && screenMenu->title() == "Screen effects",
          "tray groups effects by capture source");
    auto *audioAction = audioMenu->actions().first();
    check(!select->isEnabled() && !rotation->isEnabled() && !audioAction->isEnabled(), "lighting starts locked");
    select->activated(1);
    audioAction->trigger();
    rotation->setChecked(false);
    check(select->currentIndex() == 0 && rotation->isChecked() && !QFile::exists(framePath) && !QFile::exists(grantPath),
          "locked controls cannot change an effect, change its colors, or open an authorization dialog");
    qputenv("CENTURION_TEST_CANCEL_AUTH", "1");
    access.grant();
    check(waitFor([&] { return !access.pending(); }) && !access.granted() && !select->isEnabled(),
          "cancelling authorization leaves both controls locked");
    qunsetenv("CENTURION_TEST_CANCEL_AUTH");
    access.grant();
    access.release();
    check(waitFor([&] { return !access.pending(); }) && !access.granted() && !audioAction->isEnabled(),
          "a late authorization response cannot unlock a released session");
    grant();
    check(rotation && rotation->isChecked(), "full-wheel rotation defaults on");
    rotation->click();
    {
        ReactiveLighting restored(access);
        QWidget page;
        auto *choice = restored.controls(&page)->findChild<QCheckBox *>();
        check(choice && !choice->isChecked(), "original colours preference survives a relaunch");
    }
    rotation->click();
    check(select && select->currentIndex() == 0, "live lighting is off at startup");
    check(!QFile::exists(testDirectory + "/frame"), "no capture before opt-in");
    audioAction->trigger();
    check(waitFor([] { return QFile::exists(testDirectory + "/frame"); }), "audio flows to helper in lamp format");
    check(select->currentIndex() == 1, "audio mode selected");
    check(saved() == "audio", "the running effect is remembered");
    check(audioAction->isChecked(), "tray marks the running effect");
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
        if (index == select->findText("Sound loom")) check(saved() == "sound-loom", "a switched effect is remembered");
    }
    select->activated(2);
    check(select->currentIndex() == 1, "a second capture cannot replace a live session");
    check(saved() == "audio", "a refused choice is not remembered");
    access.release();
    check(!select->isEnabled() && !rotation->isEnabled() && !live.actions().first()->isEnabled(),
          "releasing rights also locks an active stream's controls");
    select->activated(select->findText("Sound loom"));
    select->activated(0);
    check(select->currentIndex() == 1 && !QFile::exists(eofPath) && saved() == "audio",
          "the running effect stays selected while locked");
    grant();
    select->activated(0);
    check(waitFor([&] { return QFile::exists(testDirectory + "/eof") && select->isEnabled(); }),
          "Off closes the stream and waits for a graceful helper exit");
    check(select->currentIndex() == 0, "capture mode resets after stop");
    check(saved() == "off", "Off is remembered");
    check(!QFile::exists(authPath), "streaming with direct hardware access needs no further authorization");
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
    check(failure.contains("cancelled or denied") && select->currentIndex() == 0 && !QFile::exists(framePath) && saved() == "off",
          "cancelled authorization reports its cause without streaming");
    qunsetenv("CENTURION_TEST_NEEDS_AUTH");
    qunsetenv("CENTURION_TEST_CANCEL_AUTH");

    check(QFile::remove(eofPath), "reset EOF marker before effect");
    const int effect = select->findText("Spiral rainbow");
    check(effect >= 0, "LampArray effect is available in the live lighting menu");
    select->activated(effect);
    check(waitFor([&] { return QFile::exists(framePath); }), "audio spiral streams silence through the playback monitor");
    select->activated(0);
    check(waitFor([&] { return QFile::exists(eofPath) && select->isEnabled(); }), "effect restores on EOF");

    // The next launch resumes the saved effect after administrator authorization.
    settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("spiral-rainbow"));
    settings.sync();
    check(QFile::remove(framePath) && QFile::remove(eofPath), "reset markers before restore");
    {
        LightingAccess launchAccess;
        ReactiveLighting relaunched(launchAccess);
        QWidget page;
        auto *choice = relaunched.controls(&page)->findChild<QComboBox *>();
        relaunched.restoreSaved();
        waitFor([] { return false; }, 1200);
        check(!QFile::exists(framePath) && !choice->isEnabled(), "a saved effect never starts while locked");
        launchAccess.grant();
        check(waitFor([&] { return QFile::exists(framePath); }), "the saved effect resumes after unlocking");
        check(choice->currentText() == "Spiral rainbow", "the restored effect is shown as selected");
        choice->activated(0);
        check(waitFor([&] { return QFile::exists(eofPath) && choice->isEnabled(); }), "a restored effect stops on Off");
        check(saved() == "off", "Off after a restore is remembered");
    }

    // Off before the pending restore starts cancels it.
    settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("audio"));
    settings.sync();
    check(QFile::remove(framePath) && QFile::remove(eofPath), "reset markers before a cancelled restore");
    {
        ReactiveLighting relaunched(access);
        QWidget page;
        auto *choice = relaunched.controls(&page)->findChild<QComboBox *>();
        relaunched.restoreSaved();
        choice->activated(0);
        waitFor([] { return false; }, 1800);
        check(!QFile::exists(framePath) && saved() == "off" && choice->currentIndex() == 0, "Off cancels a pending restore");
    }

    // At login the sound server may come up after Centurion: the restore tries again, quietly.
    settings.setValue(QStringLiteral("lighting/live_mode"), QStringLiteral("audio"));
    settings.sync();
    qputenv("CENTURION_TEST_PAREC_FAILURES", "1");
    {
        ReactiveLighting relaunched(access);
        QWidget page;
        auto *choice = relaunched.controls(&page)->findChild<QComboBox *>();
        QString notice;
        QObject::connect(&relaunched, &ReactiveLighting::failed, &page, [&](const QString &message) { notice = message; });
        relaunched.restoreSaved();
        check(waitFor([&] { return QFile::exists(framePath); }, 10000), "a failed restore tries again");
        QFile runs(testDirectory + "/parec-runs");
        check(runs.open(QIODevice::ReadOnly) && runs.readAll() == "11", "one retry after the first failure");
        check(notice.isEmpty(), "a retried restore does not raise a notification");
        check(choice->currentIndex() == 1 && saved() == "audio", "the retried restore runs the saved effect");
        choice->activated(0);
        check(waitFor([&] { return QFile::exists(eofPath) && choice->isEnabled(); }), "the retried stream stops on Off");
    }
    qunsetenv("CENTURION_TEST_PAREC_FAILURES");
}
