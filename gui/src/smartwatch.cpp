#include "smartwatch.h"
#include "privileged.h"
#include <QDate>
#include <QCoreApplication>
#include <QPointer>
#include <utility>
#include <QTimer>
#include <QThreadPool>
#include <grp.h>
#include <unistd.h>
#include <algorithm>
#include <vector>

namespace {
constexpr int CHECK_EVERY_MS = 60 * 60 * 1000;
constexpr int FIRST_CHECK_MS = 60 * 1000;

class SamplingPreference : public QObject {
    Q_OBJECT
Q_SIGNALS:
    void changed();
};

SamplingPreference &samplingPreference() {
    static SamplingPreference preference;
    return preference;
}
QString todayIso() { return QDate::currentDate().toString(Qt::ISODate); }
// Only a wheel/sudo admin gets the helper without a password, so only they get the unattended sample.
bool adminAtMachine() {
    const int count = getgroups(0, nullptr);
    std::vector<gid_t> gids(static_cast<size_t>(std::max(count, 0)));
    // A size-zero getgroups call returns a count rather than filling storage.
    // Never turn that count or a failed read into zero-initialized group IDs.
    const int filled = count > 0 ? getgroups(count, gids.data()) : 0;
    gids.resize(filled >= 0 && filled <= count ? static_cast<size_t>(filled) : 0);
    gids.push_back(getgid());
    for (const char *name : {"wheel", "sudo"}) {
        const group *g = getgrnam(name);
        if (g && std::find(gids.begin(), gids.end(), g->gr_gid) != gids.end()) return true;
    }
    return false;
}

struct Waiter {
    QPointer<QObject> owner;
    smart::SampleCallback callback;
    std::function<void()> onTimeout;
};

struct Flight {
    bool active = false, timedOut = false;
    std::vector<Waiter> waiters;
};

// GUI only. Release the slot before invoking callbacks that may re-enter.
void finish(Flight &flight, const privileged::Result &r, const smart::RecordResult &result) {
    auto waiters = std::exchange(flight.waiters, {});
    flight.active = false;
    flight.timedOut = false;
    for (const auto &w : waiters) if (w.owner) w.callback(r, result);
}

void saveSample(Flight &flight, const privileged::Result &r) {
    QList<QPointer<QObject>> owners;
    for (const auto &w : flight.waiters) if (w.owner) owners.append(w.owner);
    if (owners.isEmpty()) {
        finish(flight, r, {});
        return;
    }
    // Never access the mutable waiter list or widgets from the worker.
    QThreadPool::globalInstance()->start([&flight, owners, r] {
        std::optional<smart::RecordResult> result;
        if (std::any_of(owners.begin(), owners.end(), [](const auto &owner) { return !owner.isNull(); }))
            result = smart::record(r.json.value("disks").toArray());
        QMetaObject::invokeMethod(QCoreApplication::instance(), [&flight, r, result] {
            if (result) finish(flight, r, *result);
            else saveSample(flight, r); // recheck for subscribers that joined after cancellation
        }, Qt::QueuedConnection);
    });
}

} // namespace

// The page and unattended watch share one acquisition, including its real
// terminal lifetime. Destroyed pages cannot receive a callback. No hardware
// write or retry is initiated by this broker.
void smart::requestSample(QObject *owner, SampleCallback callback, std::function<void()> onTimeout) {
    static Flight flight;
    if (!owner || !callback) return;
    std::erase_if(flight.waiters, [](const Waiter &w) { return w.owner.isNull(); });
    flight.waiters.push_back({owner, std::move(callback), std::move(onTimeout)});
    if (flight.active) {
        if (flight.timedOut && flight.waiters.back().onTimeout) {
            // Copy before invoking: a callback may re-enter this function.
            const auto notify = flight.waiters.back().onTimeout;
            notify();
        }
        return;
    }
    flight.active = true;
    flight.timedOut = false;
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("tune-helper")),
        QJsonObject{{"op", "tool"}, {"tool", "smart_json"}}, QCoreApplication::instance(),
        [](const privileged::Result &r) {
            if (r.ok() && r.json.value("disks").isArray() && r.json.value("missing").toString().isEmpty())
                saveSample(flight, r);
            else
                finish(flight, r, {});
        }, 120000, [] {
            flight.timedOut = true;
            // Copy callbacks to allow owner destruction/reentry during notification.
            const auto waiters = flight.waiters;
            for (const auto &w : waiters) if (w.owner && w.onTimeout) w.onTimeout();
        });
}

SmartWatch::SmartWatch(QObject *parent) : QObject(parent), timer_(new QTimer(this)) {
    connect(&samplingPreference(), &SamplingPreference::changed, this, &SmartWatch::schedule);
    connect(timer_, &QTimer::timeout, this, [this] {
        if (timer_->interval() != CHECK_EVERY_MS) timer_->start(CHECK_EVERY_MS);
        check();
    });
    schedule();
}

void SmartWatch::setAutomaticSampling(bool enabled) {
    smart::setAutomaticSamplingEnabled(enabled);
    Q_EMIT samplingPreference().changed();
}

void SmartWatch::schedule() {
    if (smart::automaticSamplingEnabled()) timer_->start(FIRST_CHECK_MS);
    else timer_->stop();
}

void SmartWatch::check() {
    if (busy_ || !smart::automaticSamplingEnabled() || !adminAtMachine()) return;
    const auto history = smart::historySnapshot();
    if (!history || history->value(QStringLiteral("sampled")).toString() == todayIso()) return;
    busy_ = true;
    smart::requestSample(this, [this](const privileged::Result &r, const smart::RecordResult &result) {
        busy_ = false;
        if (r.ok() && !result.alerts.isEmpty()) Q_EMIT alert(result.alerts);
    });
}

#include "smartwatch.moc"
