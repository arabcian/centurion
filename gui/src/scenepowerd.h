#pragma once
// Scene preview only: classify a requested CPU hotplug and observe visible process names.
// The helper still checks the actual write plan and stops / restores nvidia-powerd at execution.
#include <QDir>
#include <QFile>
#include <QJsonObject>

namespace scenepowerd {
inline bool requestsPark(const QJsonObject &values) {
    const auto park = values.value("cpu.ccd_park").toString();
    if (park == "cache" || park == "frequency" || park == "pcore" || park == "ecore") return true;
    if (!park.startsWith(QStringLiteral("ccd"))) return false;
    // The backend accepts CCD indices as well as legacy roles; availability and cpu0
    // protection are checked only at execution, so this describes intent, not an actual write.
    const auto idx = park.mid(3);
    if (idx.isEmpty()) return false;
    for (const auto c : idx)
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) return false;
    bool valid = false;
    idx.toULongLong(&valid);
    return valid;
}

inline bool requestsOffline(const QJsonObject &values) {
    return values.value("cpu.smt").toString() == QStringLiteral("off") || requestsPark(values);
}

inline bool running(const QString &procRoot = QStringLiteral("/proc")) {
    const QDir proc(procRoot);
    for (const auto &entry : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool pid = false;
        const auto n = entry.toUInt(&pid);
        if (!pid || n == 0) continue;
        QFile comm(proc.filePath(entry + QStringLiteral("/comm")));
        if (comm.open(QIODevice::ReadOnly) && comm.read(32).trimmed() == "nvidia-powerd") return true;
    }
    // No visible match is not proof that the daemon is stopped (hidepid, process exit).
    return false;
}
} // namespace scenepowerd
