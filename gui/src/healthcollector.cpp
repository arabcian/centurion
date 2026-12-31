// centurion-health-collector: started by the desktop session's XDG autostart
// (/etc/xdg/autostart/centurion-health-collector.desktop). While the user is logged in, whether or not the Centurion
// window or tray runs, it keeps three records supplied: process samples for Memory leak suspects (HC23), power limit
// changes for Effective power limits (HC10) and PipeWire error counters for Audio dropouts (HC34). User rights only:
// it reads /proc/<pid>/stat (entries it cannot read are skipped), the same power limit files as the window (no dGPU
// wake-up) and the user's own PipeWire graph (pw-top), and writes the user's own Centurion data folder. The window
// writes the same records; healthcenter::sampleProcesses(), samplePowerLimits() and sampleAudioErrors() serialise the
// two.
//
//   centurion-health-collector          sample now, then every five minutes (a process sample needs 9 minutes'
//                                       spacing, a PipeWire sample 4.5 minutes); nothing while
//                                       gui.ini has health/collect_in_background=false
//   centurion-health-collector --once   one sample, then exit
#include "diagsources.h"
#include "healthcenter.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QLockFile>
#include <QTimer>

#include <cstdio>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const auto sample = [] {
        const QString boot = diagsrc::bootId();
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        healthcenter::sampleProcesses(boot, now);
        healthcenter::samplePowerLimits(boot, now);
        healthcenter::sampleAudioErrors(boot, now);
    };
    if (app.arguments().contains(QStringLiteral("--once"))) {
        sample();
        return 0;
    }
    // One collector per user: a second login session finds the lock held and leaves. On a first login the data
    // folder does not exist yet, and without it no lock file can be made.
    QDir().mkpath(diagsrc::dataDir());
    QLockFile instance(diagsrc::dataDir() + QStringLiteral("/health-collector.lock"));
    instance.setStaleLockTime(0);  // held for the whole session; stale only when its process is gone
    if (!instance.tryLock()) {
        const bool held = instance.error() == QLockFile::LockFailedError;
        std::fprintf(stderr, "centurion-health-collector: %s\n",
                     held ? "already running in this user's session" : "cannot create the lock file in the data folder");
        return held ? 0 : 1;
    }
    QTimer timer;
    timer.setTimerType(Qt::VeryCoarseTimer);
    // The setting is read each time: Health Center → Background Record… takes effect without a new login.
    const auto sampleIfOn = [&sample] { if (healthcenter::collectInBackground()) sample(); };
    QObject::connect(&timer, &QTimer::timeout, sampleIfOn);
    timer.start(5 * 60 * 1000);
    QTimer::singleShot(0, sampleIfOn);
    return app.exec();
}
