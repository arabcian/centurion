// The lines of the scenes' Execution Log: which source a transaction is taken from, and what came of it later.
#include "../src/diagsources.h"
#include "../src/sceneevents.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
using namespace sceneevents;

static Event at(int second, const char *id, const char *step, const char *state) {
    return {QStringLiteral("2026-01-01T00:%1:%2").arg(second / 60, 2, 10, QLatin1Char('0')).arg(second % 60, 2, 10, QLatin1Char('0')), id, "S", step, state, {}};
}
static QString text(const QList<Event> &events) {
    QStringList out;
    for (const auto &e : events) out << e.id + ':' + e.step + ':' + e.state;
    return out.join(' ');
}

static int merge() {
    const QList<Event> saved{at(5, "a", "", "partial"), at(5, "a", "CPU", "failed")};
    // Live from its start: the saved copy is left out.
    CHECK(text(merged({at(4, "a", "", "started"), at(5, "a", "CPU", "running")}, {saved}, {})) == "a::started a:CPU:running");
    // Its start fell off the live list: the saved record is shown whole.
    CHECK(text(merged({at(5, "a", "CPU", "running")}, {saved}, {})) == "a::partial a:CPU:failed");
    // Not saved: what is live stays, even without its start.
    CHECK(text(merged({at(5, "b", "CPU", "running")}, {}, {})) == "b:CPU:running");
    // By time; within one second the order of the steps stays.
    CHECK(text(merged({at(6, "b", "", "started")}, {saved}, {at(3, "g", "", "partial"), at(6, "g", "x", "failed")}))
          == "g::partial a::partial a:CPU:failed b::started g:x:failed");
    // The newest 100 saved transactions; one that is live as well does not count.
    QList<QList<Event>> many;
    for (int i = 0; i < 120; ++i) many.append(QList<Event>{at(i, qPrintable(QString::number(i)), "", "partial")});
    auto events = merged({}, many, {});
    CHECK(events.size() == 100 && events.first().id == "20");
    events = merged({at(200, "119", "", "started")}, many, {});
    CHECK(events.size() == 101 && events.first().id == "19" && events.last().id == "119");
    return 0;
}

static int later() {
    CHECK(laterOutcomes({at(1, "a", "", "deferred_pending"), at(1, "a", "GPU", "deferred_pending")}).isEmpty());  // still waiting
    CHECK(laterOutcomes({at(1, "a", "", "deferred_pending"), at(1, "a", "GPU", "deferred_pending"),
                         at(2, "a", "GPU", "deferred_returned_unverified")}).value("a") == Later::Returned);
    CHECK(laterOutcomes({at(1, "a", "", "returned_unverified"), at(1, "a", "GPU", "deferred_running"),
                         at(2, "a", "RGB", "deferred_superseded")}).value("a") == Later::Partial);  // one failure is enough
    CHECK(laterOutcomes({at(1, "a", "", "partial"), at(2, "a", "GPU", "deferred_failed")}).isEmpty());   // the receipt says so already
    CHECK(laterOutcomes({at(2, "a", "GPU", "deferred_failed")}).isEmpty());                              // no receipt
    return 0;
}

/// Each source is read again only when its file changed, and a broken file does not empty the list.
static int read(const QString &games) {
    const auto running = [] { return false; };
    const auto put = [](const QString &path, const QByteArray &data) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) && f.write(data) == data.size();
    };
    CHECK(diagsrc::appendSavedLog(diagsrc::SavedLog::SceneTransactions, R"({"t":10,"transaction_id":"a","scene":"S","outcome":"partial","trigger":"manual","components":[{"step":"CPU","state":"failed","detail":"why"}]}
{"t":11,"transaction_id":"a","scene":"S","event":"deferred_gpu","outcome":"deferred_failed","components":[{"step":"GPU curve","state":"deferred_failed","detail":"off"}]}
)", 512LL << 10));
    CHECK(put(games, R"([{"t":12,"ok":true,"phase":"return","reason":"post/on_ac","scene":"S","from":"G","owner_pid":7,"detail":"d","steps":[{"step":"CPU","ok":false},{"step":"GPU","ok":true,"pending":true},{"step":"","ok":true}]},{"t":13,"ok":true,"phase":"other"}])"));
    const auto first = load(games, {}, running);
    CHECK(first.logsChanged && first.gameChanged && !first.retry);
    CHECK(first.archived.size() == 2 && text(first.archived.first()) == "a::partial a:CPU:failed" && first.archived.first().first().detail == "manual");
    CHECK(text(first.archived.last()) == "a:GPU curve:deferred_failed");  // a late step is no second apply
    CHECK(first.games.size() == 3 && first.games.at(0).state == "returned_unverified" && first.games.at(1).state == "failed" && first.games.at(2).state == "deferred_pending");
    CHECK(first.games.at(0).detail == QStringLiteral("Game Launch · last game closed · AC power · G → S · PID 7 · d"));
    const auto second = load(games, first, running);
    CHECK(!second.logsChanged && !second.gameChanged && !second.retry && second.logs == first.logs && second.game == first.game);
    CHECK(put(games, "{"));
    const auto broken = load(games, first, running);
    CHECK(!broken.gameChanged && broken.retry);
    CHECK(QFile::remove(games));
    const auto gone = load(games, first, running);
    CHECK(gone.gameChanged && gone.games.isEmpty() && !gone.retry);
    const auto stopped = load(games, {}, [] { return true; });
    CHECK(!stopped.logsChanged && !stopped.gameChanged && stopped.logs.isEmpty());
    return 0;
}

int main(int argc, char **argv) {
    QTemporaryDir home;
    qputenv("XDG_DATA_HOME", QFile::encodeName(home.path()));
    qputenv("XDG_STATE_HOME", QFile::encodeName(home.path()));
    QCoreApplication app(argc, argv);
    CHECK(home.isValid() && QDir().mkpath(diagsrc::stateDir()));
    return merge() || later() || read(home.filePath("game-scenes.json"));
}
