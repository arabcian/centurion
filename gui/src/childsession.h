#pragma once
// The PIN grant belongs to this process (crates/centurion-helpers/src/unlock.rs): root accepts a helper whose pkexec
// was started by the unlocked window. A tool found on the user's PATH could replace itself with pkexec and would
// have the same parent. So every program other than pkexec starts in a session of its own, which it can never leave
// for this one, and root compares the sessions. consolelog::watch() installs it for every QProcess.
#include <QProcess>

#include <unistd.h>

namespace childsession {

inline bool isPkexec(const QString &program) {
    return program == QLatin1String("/usr/bin/pkexec") || program == QLatin1String("/bin/pkexec");
}

/// Runs in the child between fork and exec: async-signal-safe calls only. A caller that sets a modifier of its own
/// replaces the installed one and must call setsid() there.
inline void install(QProcess *p) {
    const auto modifier = [p] { if (!isPkexec(p->program())) ::setsid(); };
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // A modifier alone would make Qt copy the page tables (fork) for each program.
    p->setUnixProcessParameters(QProcess::UnixProcessFlag::UseVFork);
#endif
    p->setChildProcessModifier(modifier);
}

}  // namespace childsession
