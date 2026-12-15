// centurion-health-collector: started by the desktop session's XDG autostart
// (/etc/xdg/autostart/centurion-health-collector.desktop). It keeps the Memory leak suspects check (HC23) supplied
// with process samples while the user is logged in, whether or not the Centurion window or tray runs. User rights
// only: it reads /proc/<pid>/stat (entries it cannot read are skipped) and writes the user's own Centurion data
// folder. The window writes the same record; healthcenter::sampleProcesses() serialises the two.
//
//   centurion-health-collector          sample now, then every five minutes (a sample needs 9 minutes' spacing)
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
    const auto sample = [] { healthcenter::sampleProcesses(diagsrc::bootId(), QDateTime::currentSecsSinceEpoch()); };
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
    QObject::connect(&timer, &QTimer::timeout, sample);
    timer.start(5 * 60 * 1000);
    QTimer::singleShot(0, sample);
    return app.exec();
}
