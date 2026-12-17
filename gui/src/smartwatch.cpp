#include "smartwatch.h"
#include "privileged.h"
#include <QDate>
#include <QCoreApplication>
#include <QPointer>
#include <utility>
#include <QTimer>
#include <QThreadPool>
#include <grp.h>
#include <cerrno>
#include <unistd.h>
#include <algorithm>
#include <vector>

// Exercise the same membership logic with deterministic NSS results in tests.
namespace smartgroups {
#ifdef CENTURION_SMART_TEST
int getgroups(int, gid_t *);
gid_t getgid();
int getgrnam_r(const char *, group *, char *, size_t, group **);
#else
using ::getgid;
using ::getgroups;
using ::getgrnam_r;
#endif
}

namespace {
constexpr int CHECK_EVERY_MS = 60 * 60 * 1000;
constexpr int FIRST_CHECK_MS = 60 * 1000;

class SamplingPreference : public QObject {
    Q_OBJECT
public:
    quint64 savedGeneration = 0;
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
    const int count = smartgroups::getgroups(0, nullptr);
    if (count < 0) return false;
    std::vector<gid_t> gids(static_cast<size_t>(count));
    // Do not authorize unattended work from a partial or changed group list.
    if (count && smartgroups::getgroups(count, gids.data()) != count) return false;
    gids.push_back(smartgroups::getgid());
    for (const char *name : {"wheel", "sudo"}) {
        group entry{}, *g = nullptr;
        std::vector<char> buf(1024);
        for (;;) {
            const int error = smartgroups::getgrnam_r(name, &entry, buf.data(), buf.size(), &g);
            if (!error) break;
            // A failed lookup proves nothing for this group; only a match grants.
            if (error != ERANGE || buf.size() >= 1024 * 1024) { g = nullptr; break; }
            buf.resize(buf.size() * 2);
        }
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
    if (result.status == smart::RecordStatus::Saved) ++samplingPreference().savedGeneration;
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

bool smart::silentHelperAccess() { return adminAtMachine(); }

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
    session_.reset();
    if (smart::automaticSamplingEnabled()) {
        session_ = std::make_shared<Session>();
        timer_->start(FIRST_CHECK_MS);
    } else timer_->stop();
}

void SmartWatch::check() {
    if (!session_ || session_->busy || !smart::automaticSamplingEnabled()) return;
    session_->busy = true;
    const std::weak_ptr<Session> session = session_;
    const auto generation = samplingPreference().savedGeneration;
    QThreadPool::globalInstance()->start([self = QPointer<SmartWatch>(this), session, generation] {
        bool due = false;
        if (!session.expired() && adminAtMachine() && !session.expired()) {
            const auto history = smart::historySnapshot();
            due = history && history->value(QStringLiteral("sampled")).toString() != todayIso();
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, session, generation, due] {
            if (!self || session.expired()) return;
            // A manual sample may have completed while we read the old file.
            if (!due || generation != samplingPreference().savedGeneration ||
                !smart::automaticSamplingEnabled()) {
                self->session_->busy = false;
                return;
            }
            self->startSample();
        }, Qt::QueuedConnection);
    });
}

void SmartWatch::startSample() {
    // Retiring this session drops only the automatic subscriber. A manual
    // page sharing the same helper still gets its result and history.
    smart::requestSample(session_.get(), [this](const privileged::Result &r, const smart::RecordResult &result) {
        session_->busy = false;
        if (r.ok() && !result.alerts.isEmpty()) Q_EMIT alert(result.alerts);
    });
}

#include "smartwatch.moc"
