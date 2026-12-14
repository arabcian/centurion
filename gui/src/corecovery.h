#pragma once

#include "diagsources.h"
#include <QFile>
#include <QJsonArray>
#include <QLockFile>
#include <QSaveFile>
#include <QUuid>
#include <cerrno>
#include <sys/stat.h>
#include <tuple>

namespace corecovery {

inline std::optional<QJsonArray> decodeGuards(const QJsonObject &j) {
    if (j.value("version").toInt() != 1 || !j.value("guards").isArray()) return std::nullopt;
    const QJsonArray guards = j.value("guards").toArray();
    if (guards.size() > 512) return std::nullopt;
    for (const QJsonValue &v : guards) {
        if (!v.isObject()) return std::nullopt;
        const QJsonObject g = v.toObject();
        if (g.value("ccd").toInt(-1) < 0 || g.value("ccd").toInt() > 511 ||
            g.value("slot").toInt(-1) < 0 || g.value("slot").toInt() > 511 ||
            g.value("failed").toInt(1) >= 0 || g.value("failed").toInt(-99) < -50 ||
            !g.value("cpus").isArray() || g.value("cpus").toArray().isEmpty()) return std::nullopt;
        for (const auto &cpu : g.value("cpus").toArray())
            if (cpu.toInt(-1) < 0) return std::nullopt;
    }
    return guards;
}

inline std::optional<QJsonArray> readCrashGuards(const QString &path) {
    bool missing = false;
    const auto j = diagsrc::loadJson(path, 1LL << 20, &missing);
    if (missing) return QJsonArray{};
    return decodeGuards(j);
}

inline bool saveGuards(const QString &path, const QJsonArray &guards) {
    const QJsonObject data{{"version", 1}, {"guards", guards}};
    return decodeGuards(data) && diagsrc::saveJson(path, data).isEmpty();
}

/// The all-core offset that crashed this machine: {"version", "failed", "bios"}, an empty object when none is
/// recorded; nullopt when the file cannot be read (like the per-core guards: never read as "no crash").
inline std::optional<QJsonObject> readAllCoreGuard(const QString &path) {
    bool missing = false;
    const auto j = diagsrc::loadJson(path, 64LL << 10, &missing);
    if (missing) return QJsonObject{};
    const int failed = j.value("failed").toInt(1);
    if (j.value("version").toInt() != 1 || !j.value("failed").isDouble() || failed >= 0 || failed < -50) return std::nullopt;
    return j;
}

inline constexpr qint64 journalLimit = 1LL << 20;

// A dangling link or a failed lookup must also block a new search.
inline bool journalAbsent(const QString &path) {
    const auto name = QFile::encodeName(path);
    struct stat st{};
    return ::lstat(name.constData(), &st) < 0 && errno == ENOENT;
}

inline std::optional<QByteArray> readJournal(const QString &path) {
    return diagsrc::readRecord(path, journalLimit);
}

// An oversized or inaccessible regular file can still be explicitly
// discarded after a confirmed reset. Never unlink a replacement or a link.
using FileStamp = std::tuple<dev_t, ino_t, off_t, time_t, long, time_t, long>;
inline std::optional<FileStamp> stamp(const QString &path) {
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISREG(st.st_mode))
        return std::nullopt;
    return FileStamp{st.st_dev, st.st_ino, st.st_size, st.st_mtim.tv_sec, st.st_mtim.tv_nsec,
                     st.st_ctim.tv_sec, st.st_ctim.tv_nsec};
}

// Only two known, different boot IDs prove that a reboot cleared the trial.
inline bool sameBoot(const QString &current, const QJsonObject &journal) {
    const QUuid now(current), saved(journal.value("boot").toString());
    return now.isNull() || saved.isNull() || now == saved;
}

// A fresh search expects no file. A resumed or active search owns only
// the exact bytes it reviewed or last committed, even after a helper delay.
inline bool matches(const QString &path, const std::optional<QByteArray> &expected) {
    return expected ? readJournal(path) == expected : journalAbsent(path);
}

inline bool commit(const QString &path, std::optional<QByteArray> &expected, const QByteArray &data) {
    if (data.size() > journalLimit) return false;
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(0) || !matches(path, expected)) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) return false;
    expected = data;
    return true;
}

inline bool remove(const QString &path, const std::optional<QByteArray> &expected,
                   const std::optional<FileStamp> &reviewed = std::nullopt) {
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(0)) return false;
    if (journalAbsent(path)) return true;
    if (reviewed && stamp(path) != reviewed) return false;
    if (!expected && !reviewed) return false;
    return readJournal(path) == expected && QFile::remove(path);
}

} // namespace corecovery
