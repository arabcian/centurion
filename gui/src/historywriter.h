#pragma once

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPromise>
#include <QSaveFile>
#include <QThreadPool>
#include <functional>
#include <memory>
#include <utility>

#if defined(CENTURION_HOME_TEST) || defined(CENTURION_DGPU_TEST)
#include "../tests/historybarrier.h"
#endif

// Each history has one owner. Only the owner thread schedules writes and
// handles results. A second request asks the owner for its latest state
// when the current write finishes, including any intervening samples.
class HistoryWriter {
public:
    static constexpr qint64 limit = 1 << 20;

    HistoryWriter() {
        pool_.setMaxThreadCount(1);
        QObject::connect(&watcher_, &QFutureWatcher<bool>::finished, &watcher_, [this] {
            const bool ok = watcher_.result();
            active_ = false;
            auto done = std::move(done_);
            done(ok, std::exchange(requested_, false));
        });
    }

    bool busy() const { return active_; }

    void save(const QString &path, const QJsonObject &data, std::function<void(bool, bool)> done) {
        if (active_) {
            requested_ = true;
            return;
        }
        active_ = true;
        done_ = std::move(done);
        auto result = std::make_shared<QPromise<bool>>();
        result->start();
        watcher_.setFuture(result->future());
        pool_.start([path, data, result] {
            result->addResult(write(path, data));
            result->finish();
        });
    }

    // Destruction cannot rely on another event-loop turn. Join only our
    // own writer, then flush newer data or retry an unreported failure.
    void close(const QString &path, const QJsonObject &data, bool dirty) {
        pool_.waitForDone();
        if (dirty || requested_ || (active_ && !watcher_.result())) {
            pool_.start([path, data] { write(path, data); });
            pool_.waitForDone();
        }
    }

private:
    static bool write(const QString &path, const QJsonObject &data) {
        const auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
#if defined(CENTURION_HOME_TEST) || defined(CENTURION_DGPU_TEST)
        if (auto hook = historytest::beforeWrite) hook();
#endif
        QSaveFile file(path);
        if (bytes.size() >= limit || !QDir().mkpath(QFileInfo(path).absolutePath()) || !file.open(QIODevice::WriteOnly)) return false;
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);  // process names and times: for this user only
        return file.write(bytes) == bytes.size() && file.commit();
    }

    bool active_ = false;
    bool requested_ = false;
    std::function<void(bool, bool)> done_;
    QFutureWatcher<bool> watcher_;
    QThreadPool pool_;
};
