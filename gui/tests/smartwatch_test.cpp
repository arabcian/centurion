#include "../src/smartwatch.h"
#include "../src/privileged.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <utility>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); std::abort(); } } while (false)

static privileged::Callback reply;
static std::function<void()> timeout;
static int probes;
static std::atomic<int> writes{};
static QSemaphore entered, release;
static std::atomic<bool> responsive{};

namespace privileged {
QString helperPath(const QString &name) { return name; }
void runUntilExit(const QString &, const QJsonObject &payload, QObject *, Callback cb, int,
                  std::function<void()> onTimeout, std::uint64_t) {
    CHECK(payload["tool"] == "smart_json" && !reply);
    ++probes;
    reply = std::move(cb);
    timeout = std::move(onTimeout);
}
}

namespace smart {
bool automaticSamplingEnabled() { return false; }
void setAutomaticSamplingEnabled(bool) {}
std::optional<QJsonObject> historySnapshot() { return QJsonObject{}; }
RecordResult record(const QJsonArray &) {
    ++writes;
    entered.release();
    responsive = release.tryAcquire(1, 1500);
    return {RecordStatus::Saved, {}};
}
}

static void until(auto ready) {
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        CHECK(timer.elapsed() < 3000);
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    auto *pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(1);
    const privileged::Result ok{true, {{"ok", true}, {"disks", QJsonArray{QJsonObject{}}}}, {}};
    QObject page, watch;
    int done = 0, cancelled = 0;
    auto receive = [&](const auto &, const smart::RecordResult &result) {
        CHECK(QThread::currentThread() == app.thread());
        CHECK(result.status == smart::RecordStatus::Saved);
        ++done;
    };
    auto *gone = new QObject;
    smart::requestSample(&page, receive);
    smart::requestSample(gone, [&](auto &, auto &) { ++cancelled; });
    QTimer::singleShot(0, &app, [] { release.release(); });
    std::exchange(reply, {})(ok);
    CHECK(entered.tryAcquire(1, 3000));
    delete gone;
    smart::requestSample(&watch, receive);
    until([&] { return responsive || done > 0; });
    CHECK(responsive);
    until([&] { return done == 2; });
    CHECK(probes == 1 && writes == 1 && cancelled == 0);

    int expired = 0, errors = 0;
    auto failed = [&](const auto &r, const auto &) { CHECK(!r.ok()); ++errors; };
    smart::requestSample(&watch, failed, [&] { ++expired; });
    timeout();
    smart::requestSample(&page, failed, [&] { ++expired; });
    CHECK(expired == 2 && probes == 2);
    std::exchange(reply, {})({});
    CHECK(errors == 2 && writes == 1);
    CHECK(pool->waitForDone(3000));

    // A cancelled queued save must not run. A late owner can still reuse
    // the probe if it joins before the GUI receives the skipped completion.
    for (bool late : {false, true}) {
        QSemaphore busy, unblock;
        pool->start([&] { busy.release(); CHECK(unblock.tryAcquire(1, 4000)); });
        CHECK(busy.tryAcquire(1, 3000));
        {
            QObject transient;
            smart::requestSample(&transient, [&](auto &, auto &) { ++cancelled; });
            std::exchange(reply, {})(ok);
        }
        unblock.release();
        CHECK(pool->waitForDone(3000));
        CHECK(writes == 1);
        if (late) {
            smart::requestSample(&page, receive);
            release.release();
            until([&] { return done == 3; });
        } else {
            QCoreApplication::processEvents();
        }
    }
    CHECK(pool->waitForDone(3000));
    CHECK(writes == 2 && probes == 4 && cancelled == 0);
}
