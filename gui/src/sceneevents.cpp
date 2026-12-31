#include "sceneevents.h"
#include "diagsources.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cerrno>
#include <sys/stat.h>
#include <utility>

namespace sceneevents {

static QString tr(const char *text) { return QCoreApplication::translate("ScenesTab", text); }

static std::optional<Stamp> stamp(const QString &path) {
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
        if (errno == ENOENT) return Stamp{};
        return std::nullopt;
    }
    if (!S_ISREG(st.st_mode)) return std::nullopt;
    return Stamp{quint64(st.st_dev), quint64(st.st_ino), qint64(st.st_size),
                 qint64(st.st_mtim.tv_sec), qint64(st.st_mtim.tv_nsec)};
}

static void loadLogs(const History &previous, const std::function<bool()> &stopped, History &result) {
    const auto log = diagsrc::savedLogPath(diagsrc::SavedLog::SceneTransactions);
    const auto current = stamp(log), rotated = stamp(log + QStringLiteral(".1"));
    if (current && rotated) result.logs = {*current, *rotated};
    else result.retry = true;
    if (!result.logs.isEmpty() && result.logs != previous.logs) {
        QList<QJsonObject> recent;
        const auto coverage = diagsrc::scanSavedLog(diagsrc::SavedLog::SceneTransactions, 512LL << 10,
            [&](const QString &line, bool) {
                const auto record = QJsonDocument::fromJson(line.toUtf8()).object();
                const auto id = record["transaction_id"].toString();
                if (id.isEmpty() || !record["t"].isDouble()) return false;
                recent.append(record);
                // Up to 200 live events can shadow saved transactions.
                if (recent.size() > 300) recent.removeFirst();
                return true;
            }, {}, stopped);
        result.logsChanged = std::none_of(coverage.begin(), coverage.end(), [](const auto &file) {
            return file.state == diagsrc::LogFileState::Unreadable;
        });
        if (!result.logsChanged) {
            result.retry = true;
            // On first open show whichever file was readable. Do not
            // replace a complete cached archive with a partial scan.
            if (previous.logs.isEmpty() && previous.archived.isEmpty() && !recent.isEmpty()) {
                result.logsChanged = true;
                result.logs.clear();
            } else recent.clear();
        }
        for (const auto &record : std::as_const(recent)) {
            if (stopped()) return;
            const auto id = record["transaction_id"].toString();
            const auto scene = record["scene"].toString();
            const auto time = QDateTime::fromSecsSinceEpoch(record["t"].toInteger()).toString(Qt::ISODate);
            auto &transaction = result.archived.emplaceBack();
            // A deferred GPU completion is a component event, not a second scene apply.
            if (!record["event"].toString().startsWith(QLatin1String("deferred_")))
                transaction.append(Event{time, id, scene, {}, record["outcome"].toString(), record["trigger"].toString()});
            for (const auto &value : record["components"].toArray()) {
                const auto component = value.toObject();
                transaction.append(Event{time, id, scene, component["step"].toString(),
                                        component["state"].toString(), component["detail"].toString()});
            }
            if (transaction.isEmpty()) result.archived.removeLast();
        }
    }
}

static void loadGames(const QString &gameHistory, const History &previous, const std::function<bool()> &stopped, History &result) {
    result.game = stamp(gameHistory);
    if (!result.game) { result.retry = true; return; }
    if (result.game != previous.game) {
        if (*result.game == Stamp{}) {
            result.gameChanged = true;
            return;
        }
        const auto data = diagsrc::readRecord(gameHistory, 256 * 1024);
        const auto document = data ? QJsonDocument::fromJson(*data) : QJsonDocument{};
        if (!document.isArray()) { result.retry = true; return; }
        result.gameChanged = true;
        const auto records = document.array();
        QHash<QByteArray, int> duplicates;
        for (qsizetype i = std::max<qsizetype>(0, records.size() - 100); i < records.size(); ++i) {
            if (stopped()) return;
            const auto record = records.at(i).toObject();
            const auto phase = record["phase"].toString();
            if (!record["ok"].isBool() || !record["t"].isDouble()) continue;
            const auto time = QDateTime::fromSecsSinceEpoch(record["t"].toInteger()).toString(Qt::ISODate);
            const auto reason = record["reason"].toString().section('/', 0, 0);
            const auto rule = record["reason"].toString().section('/', 1, 1);
            QString source;
            if (phase == "enter") source = tr("Game Launch · game start");
            else if (phase == "PRE" || phase == "POST") source = QStringLiteral("Game Launch · ") + phase;
            else if (phase != "return") continue;
            else if (reason == "pre_failed") source = tr("Game Launch · start failed, reverting scene");
            else if (reason == "orphan") source = tr("Game Launch · launcher gone, no POST");
            else if (reason == "post") source = tr("Game Launch · last game closed");
            else source = tr("Game Launch · scene restored (reason unknown)");
            if (rule == "on_ac") source += tr(" · AC power");
            if (rule == "on_battery") source += tr(" · battery power");
            if (rule == "before_game") source += tr(" · previous scene");
            const auto scene = record["scene"].toString();
            const auto from = record["from"].toString();
            if (!from.isEmpty()) source += QStringLiteral(" · %1 → %2").arg(from, scene);
            const auto pid = record["owner_pid"].toInteger();
            if (pid > 0) source += QStringLiteral(" · PID %1").arg(pid);
            const auto detail = record["detail"].toString();
            if (!detail.isEmpty()) source += QStringLiteral(" · ") + detail;
            // Array indices shift as old events roll off the history.
            const auto hash = QCryptographicHash::hash(QJsonDocument(record).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256).toHex();
            const auto id = QStringLiteral("game-launch-%1-%2").arg(QString::fromLatin1(hash)).arg(duplicates[hash]++);
            result.games.append(Event{time, id, scene, {}, record["ok"].toBool() ? QStringLiteral("returned_unverified") : QStringLiteral("partial"), source});
            for (const auto &v : record["steps"].toArray()) {
                const auto part = v.toObject();
                if (!part["ok"].isBool() || part["step"].toString().isEmpty()) continue;
                const auto stepResult = !part["ok"].toBool() ? QStringLiteral("failed")
                    : part["skipped"].toBool() ? QStringLiteral("skipped")
                    : part["pending"].toBool() ? QStringLiteral("deferred_pending") : QStringLiteral("returned_unverified");
                result.games.append(Event{time, id, scene, part["step"].toString(), stepResult, part["detail"].toString()});
            }
        }
    }
}

History load(const QString &gameHistory, const History &previous, const std::function<bool()> &stopped) {
    History result;
    if (stopped()) return result;
    loadLogs(previous, stopped, result);
    if (stopped()) return result;
    loadGames(gameHistory, previous, stopped, result);
    return result;
}

}  // namespace sceneevents
