#include "healthsampler.h"
#include "perfprobe.h"

#include "diagsources.h"
#include "flightrec.h"
#include "healthcenter_p.h"
#include "sysinfo.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDateTime>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <QUuid>

#include <utility>

namespace {
constexpr int TICK_MS = 10 * 1000;
constexpr int SYSTEM_STEP = 6;        // ticks per run while centurion-boot-guard records the pressure itself
constexpr int RING = 360;             // one hour of 10-second samples
constexpr qint64 EVERY_5_MIN = 30;    // ticks
constexpr qint64 EVERY_10_MIN = 60;   // ticks
constexpr qint64 EVERY_HOUR = 360;

struct Job { bool audio = false, processes = false, hourly = false, persist = false; QJsonArray ring; };

/// The hourly and ten-minute work; runs on a worker. rss-history, power-limits and audio-errors are also written by
/// centurion-health-collector (under a lock); the other stores are written only here.
void work(const Job &job) {
    perfprobe::HealthSpan workerPerf("health_sampler_worker");
    namespace hc = healthcenter;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString boot = diagsrc::bootId();
    if (job.persist) {
        QJsonObject store{{"schema", 1}, {"samples", job.ring}};
        hc::saveStore(QStringLiteral("pressure-ring"), store);
    }
    if (job.processes) {
        hc::sampleProcesses(boot, now);
        hc::samplePowerLimits(boot, now);  // a change is recorded with what changed
    }
    if (job.audio) hc::sampleAudioErrors(boot, now);
    if (!job.hourly) return;
    // File systems every 6 hours (a forecast needs days, not minutes).
    if (!hc::systemFilesystemsFresh(now)) hc::sampleFilesystems(now);
    // AER totals of this boot (one entry per boot, the newest 30 boots).
    hc::sampleAer(boot, now);
    // Driver bindings: one entry per boot (the newest 20), refreshed while the boot runs.
    hc::sampleDriverBindings(boot, now);
    // Thermal trend from the flight recorder (each sample is folded once).
    {
        const QJsonObject ring = flightrec::parseRing(diagsrc::readRecord(QStringLiteral("/var/lib/centurion/flight.ring"), flightrec::RING_BYTES).value_or(QByteArray{}));
        const QJsonArray samples = ring.value(QStringLiteral("samples")).toArray();
        if (!samples.isEmpty()) {
            QJsonObject trend = hc::loadStore(QStringLiteral("thermal-trend"));
            const qint64 before = trend.value(QStringLiteral("last")).toInteger();
            hc::foldThermal(trend, samples);
            if (trend.value(QStringLiteral("last")).toInteger() != before) {
                trend.insert(QStringLiteral("schema"), 1);
                hc::saveStore(QStringLiteral("thermal-trend"), trend);
            }
        }
    }
    // Stable reference: this boot ran 8 hours without an error or critical event.
    const double up = diagsrc::read(QStringLiteral("/proc/uptime"), 100).section(QLatin1Char(' '), 0, 0).toDouble() / 3600;
    if (up >= 8) hc::maybeSaveStableReference(diagsrc::savedEvents(), up);
}
}  // namespace

HealthSampler::HealthSampler(QObject *parent) : QObject(parent), timer_(new QTimer(this)) {
    timer_->setInterval(TICK_MS);
    connect(timer_, &QTimer::timeout, this, [this] { tick(step_); });
    timer_->start();
    // The saved ring of this boot continues; an older boot's ring is not mixed in.
    const QJsonArray saved = healthcenter::loadStore(QStringLiteral("pressure-ring")).value(QStringLiteral("samples")).toArray();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString boot = diagsrc::bootId();
    // Retain at most one ring even when a restored file contains many valid rows.
    for (qsizetype i = saved.size(); i > 0 && ring_.size() < RING; --i) {
        const auto v = saved.at(i - 1);
        const QJsonObject sample = v.toObject();
        const qint64 t = sample.value(QStringLiteral("t")).toInteger();
        if (t <= now && t > now - 3600 && healthcenter::sameBoot(boot, sample.value(QStringLiteral("boot")).toString()))
            ring_.prepend(v);
    }
    QDBusConnection::systemBus().connect(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
                                         QStringLiteral("org.freedesktop.login1.Manager"), QStringLiteral("PrepareForSleep"), this,
                                         SLOT(prepareForSleep(bool)));
}

void HealthSampler::persistNow() {
    persistPending_ = true;
    if (!busy_) tick(1);
}

void HealthSampler::tick(int step) {
    perfprobe::HealthSpan tickPerf("health_sampler_tick");
    if (busy_) return;
    // ticks_ counts ten-second units; one run can stand for several of them. The first run does everything.
    const qint64 before = std::exchange(ticks_, ticks_ < 0 ? 0 : ticks_ + step);
    const auto due = [&](qint64 every) { return before < 0 || ticks_ / every != before / every; };
    Job job;
    job.audio = due(EVERY_5_MIN);
    job.processes = due(EVERY_10_MIN);
    job.hourly = due(EVERY_HOUR);
    job.persist = std::exchange(persistPending_, false) || due(EVERY_10_MIN);
    busy_ = true;
    QPointer<HealthSampler> self(this);
    job.ring = ring_;
    QThreadPool::globalInstance()->start([self, job = std::move(job)]() mutable {
        const bool system = healthcenter::systemPressureFresh(QDateTime::currentSecsSinceEpoch());
        const QJsonObject sample = system ? QJsonObject{} : healthcenter::pressureSample();
        if (!sample.isEmpty()) job.ring.append(sample);
        while (job.ring.size() > RING) job.ring.removeFirst();
        work(job);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, system, ring = std::move(job.ring)]() mutable {
            if (!self) return;
            self->busy_ = false;
            self->ring_ = std::move(ring);
            // The root service records the same samples: only look once a minute whether it still does.
            if (const int step = system ? SYSTEM_STEP : 1; step != self->step_) {
                self->step_ = step;
                self->timer_->setTimerType(step > 1 ? Qt::VeryCoarseTimer : Qt::CoarseTimer);
                self->timer_->setInterval(step * TICK_MS);
            }
            if (self->persistPending_) self->tick(1);
        }, Qt::QueuedConnection);
    });
}

void HealthSampler::prepareForSleep(bool sleeping) {
    QPointer<HealthSampler> self(this);
    if (sleeping) {
        // Read on a worker: PCI, hwmon and power limit reads can be slow on some firmware, and the GUI thread must
        // not wait on them. A read the suspend interrupted (the suspended time grew during it) is not a "before".
        const quint64 session = ++sleepSession_;
        sleepBefore_ = {};
        QThreadPool::globalInstance()->start([self, session] {
            const qint64 offset = sysinfo::suspendOffsetNs();
            QJsonObject before = healthcenter::sleepSide();
            const qint64 after = sysinfo::suspendOffsetNs();
            if (offset < 0 || after < 0 || after - offset > 1000LL * 1000 * 1000) before = {};
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, session, before] {
                if (self && self->sleepSession_ == session) self->sleepBefore_ = before;
            }, Qt::QueuedConnection);
        });
        return;
    }
    // After the wake, devices settle first (runtime resume, link training). The pair is kept only when the
    // "before" belongs to this same sleep (its session) and was read in full before the suspend.
    const quint64 session = sleepSession_;
    QTimer::singleShot(20 * 1000, this, [self, session] {
        if (!self || self->sleepSession_ != session || self->sleepBefore_.isEmpty()) return;
        const QJsonObject before = std::exchange(self->sleepBefore_, QJsonObject{});
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QThreadPool::globalInstance()->start([before, id] {
            QJsonObject store = healthcenter::loadStore(QStringLiteral("sleep-diffs"));
            healthcenter::appendBounded(store, QStringLiteral("items"),
                                        QJsonObject{{"session", id}, {"before", before}, {"after", healthcenter::sleepSide()}}, 30);
            store.insert(QStringLiteral("schema"), 1);
            healthcenter::saveStore(QStringLiteral("sleep-diffs"), store);
        });
    });
}
