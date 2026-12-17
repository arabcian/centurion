#include "healthsampler.h"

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

#include <climits>
#include <utility>

namespace {
constexpr int TICK_MS = 10 * 1000;
constexpr int RING = 360;             // one hour of 10-second samples
constexpr qint64 EVERY_5_MIN = 30;    // ticks
constexpr qint64 EVERY_10_MIN = 60;   // ticks
constexpr qint64 EVERY_HOUR = 360;

struct Job { bool audio = false, processes = false, hourly = false, persist = false; QJsonArray ring; };

/// The hourly and ten-minute work; runs on a worker. Each store is written only here (single writer).
void work(const Job &job) {
    namespace hc = healthcenter;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString boot = diagsrc::bootId();
    if (job.persist) {
        QJsonObject store{{"schema", 1}, {"samples", job.ring}};
        hc::saveStore(QStringLiteral("pressure-ring"), store);
    }
    if (job.processes) {
        hc::sampleProcesses(boot, now);
        // Power limits: a change is recorded with what changed.
        QJsonObject limits = hc::loadStore(QStringLiteral("power-limits"));
        QJsonObject sample = hc::powerLimitsSample();
        sample.remove(QStringLiteral("t"));
        const QJsonObject last = limits.value(QStringLiteral("last")).toObject();
        if (!last.isEmpty() && last != sample) {
            const QStringList diff = hc::limitsDiff(last, sample);
            if (!diff.isEmpty())
                hc::appendBounded(limits, QStringLiteral("changes"), QJsonObject{{"t", now}, {"boot", boot}, {"what", diff.join(QStringLiteral("; ")).left(400)}}, 200);
        }
        if (last != sample || limits.value(QStringLiteral("schema")).toInt() != 1) {
            limits.insert(QStringLiteral("last"), sample);
            limits.insert(QStringLiteral("schema"), 1);
            hc::saveStore(QStringLiteral("power-limits"), limits);
        }
    }
    if (job.audio) hc::sampleAudioErrors(boot);
    if (!job.hourly) return;
    // File systems every 6 hours (a forecast needs days, not minutes).
    QJsonObject fs = hc::loadStore(QStringLiteral("fs-usage"));
    const QJsonArray fsSamples = fs.value(QStringLiteral("samples")).toArray();
    if (!hc::systemFilesystemsFresh(now)
        && (fsSamples.isEmpty() || now - fsSamples.last().toObject().value(QStringLiteral("t")).toInteger() >= 6 * 3600 - 60)) {
        hc::appendBounded(fs, QStringLiteral("samples"), QJsonObject{{"t", now}, {"fs", hc::fsSample()}}, 240);
        fs.insert(QStringLiteral("schema"), 1);
        hc::saveStore(QStringLiteral("fs-usage"), fs);
    }
    // AER totals of this boot (one entry per boot, the newest 30 boots).
    const QJsonObject aer = hc::aerCounts();
    if (!aer.isEmpty()) {
        QJsonObject store = hc::loadStore(QStringLiteral("aer-history"));
        QJsonObject boots = store.value(QStringLiteral("boots")).toObject();
        const double up = diagsrc::read(QStringLiteral("/proc/uptime"), 100).section(QLatin1Char(' '), 0, 0).toDouble() / 3600;
        boots.insert(boot, QJsonObject{{"t", now}, {"up", up}, {"devices", aer}});
        while (boots.size() > 30) {
            QString oldest;
            qint64 t = LLONG_MAX;
            for (auto it = boots.begin(); it != boots.end(); ++it)
                if (it.value().toObject().value(QStringLiteral("t")).toInteger() < t) { t = it.value().toObject().value(QStringLiteral("t")).toInteger(); oldest = it.key(); }
            boots.remove(oldest);
        }
        store.insert(QStringLiteral("boots"), boots);
        store.insert(QStringLiteral("schema"), 1);
        hc::saveStore(QStringLiteral("aer-history"), store);
    }
    // Driver bindings: one entry per boot (the newest 20), refreshed while the boot runs.
    {
        QJsonObject store = hc::loadStore(QStringLiteral("driver-bindings"));
        QJsonArray boots = store.value(QStringLiteral("boots")).toArray();
        if (!boots.isEmpty() && boots.last().toObject().value(QStringLiteral("boot")).toString() == boot) boots.removeLast();
        boots.append(QJsonObject{{"boot", boot}, {"t", now}, {"devices", hc::driverBindings()}});
        while (boots.size() > 20) boots.removeFirst();
        store.insert(QStringLiteral("boots"), boots);
        store.insert(QStringLiteral("schema"), 1);
        hc::saveStore(QStringLiteral("driver-bindings"), store);
    }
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
    connect(timer_, &QTimer::timeout, this, &HealthSampler::tick);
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
    if (!busy_) tick();
}

void HealthSampler::tick() {
    if (busy_) return;
    const qint64 n = ticks_++;
    Job job;
    job.audio = n % EVERY_5_MIN == 0;
    job.processes = n % EVERY_10_MIN == 0;
    job.hourly = n % EVERY_HOUR == 0;
    job.persist = std::exchange(persistPending_, false) || n % EVERY_10_MIN == 0;
    busy_ = true;
    QPointer<HealthSampler> self(this);
    job.ring = ring_;
    QThreadPool::globalInstance()->start([self, job = std::move(job)]() mutable {
        const QJsonObject sample = healthcenter::systemPressureFresh(QDateTime::currentSecsSinceEpoch()) ? QJsonObject{} : healthcenter::pressureSample();
        if (!sample.isEmpty()) job.ring.append(sample);
        while (job.ring.size() > RING) job.ring.removeFirst();
        work(job);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, ring = std::move(job.ring)]() mutable {
            if (!self) return;
            self->busy_ = false;
            self->ring_ = std::move(ring);
            if (self->persistPending_) self->tick();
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
