#pragma once
// Decoding of Feral GameMode's ListGames reply. GameMode 1.8.1 returns a(io); older/other builds a(is).
// Anything else, a malformed element or an implausible pid is rejected as a whole (nullopt = "unknown",
// never "no games").
#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QList>
#include <optional>

namespace gamemodereply {

inline std::optional<QList<int>> clientPids(const QDBusMessage &reply) {
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().size() != 1) return std::nullopt;
    const auto arg = reply.arguments().first().value<QDBusArgument>();
    const QString signature = arg.currentSignature();
    const bool objectPath = signature == QLatin1String("a(io)");
    if (!objectPath && signature != QLatin1String("a(is)")) return std::nullopt;
    QList<int> pids;
    bool bad = false;
    // Every beginArray()/beginStructure() is closed again: returning from inside leaks the
    // demarshaller's sub-iterator (caught by LeakSanitizer).
    arg.beginArray();
    while (!arg.atEnd() && !bad) {
        int pid = 0;
        arg.beginStructure();
        arg >> pid;
        if (objectPath) { QDBusObjectPath path; arg >> path; } else { QString path; arg >> path; }
        arg.endStructure();
        if (pid <= 1 || pids.size() >= 4096) bad = true;
        else pids.append(pid);
    }
    arg.endArray();
    if (bad) return std::nullopt;
    return pids;
}

} // namespace gamemodereply
