#include "telemetryservice.h"
#include <QCoreApplication>
#include <QThreadPool>
#include <QTimer>
#include <QThread>
#include <algorithm>
#include <utility>

TelemetryService::TelemetryService(QObject *parent, Reader reader) : QObject(parent), reader_(std::move(reader)) {}
TelemetryService &TelemetryService::instance() {
    // Called exclusively from the GUI thread, after QApplication construction.
    static auto *service = new TelemetryService(QCoreApplication::instance());
    return *service;
}
void TelemetryService::request(const QList<Metric> &metrics, QObject *owner, Callback callback, int timeoutMs) {
    Q_ASSERT(thread() == QThread::currentThread());
    if (!owner || !callback) return;
    QSet<int> wanted;
    for (auto metric : metrics) { const int i = int(metric); if (i >= 0 && i < int(metricCount)) wanted.insert(i); }
    if (waiters_.size() >= 64 || wanted.isEmpty()) {
        Results results;
        for (int i : wanted) { sysinfo::PresentationReading r; r.quality = telemetry::Quality::Pending; results.insert(i,r); }
        QTimer::singleShot(0, owner, [callback = std::move(callback), results = std::move(results)]() mutable { callback(std::move(results)); });
        return;
    }
    const auto id = ++next_;
    auto *timer = new QTimer(this);
    timer->setSingleShot(true); timer->setTimerType(Qt::PreciseTimer);
    const int limit = std::clamp(timeoutMs,1,30000);
    const auto deadline = sysinfo::presentationClock() + telemetry::Tick(limit);
    waiters_.insert(id, Waiter{owner,wanted,{},std::move(callback),{},timer,deadline});
    // QPointer is cleared before QObject::destroyed, so finish skips delivery.
    waiters_[id].ownerConnection = connect(owner, &QObject::destroyed, this, [this,id] {
        finish(id, false);
    });
    connect(timer,&QTimer::timeout,this,[this,id]{ finish(id,true); }); timer->start(limit);
    for (int i : wanted) launch(i, deadline);
}
void TelemetryService::finish(quint64 id, bool timedOut) {
    auto it = waiters_.find(id);
    if (it == waiters_.end()) return;
    Waiter w = std::move(it.value()); waiters_.erase(it);
    disconnect(w.ownerConnection); w.timer->stop(); w.timer->deleteLater();
    for (int i : w.pending) {
        auto &demand = demand_[i];
        if (!demand || demand->deadline.load() != w.deadline.count()) continue;
        auto latest = telemetry::Tick::min();
        for (const auto &other : std::as_const(waiters_))
            if (other.pending.contains(i)) latest = std::max(latest, other.deadline);
        if (latest == telemetry::Tick::min()) demand.reset();
        else demand->deadline.store(latest.count());
    }
    if (!w.owner) return;
    // Previously collected readings retain their own quality. Only pending
    // acquisitions time out; actual freshness is still checked below.
    timedOut = timedOut || sysinfo::presentationClock() >= w.deadline;
    for (int i : w.pending) { sysinfo::PresentationReading r; r.quality = timedOut ? telemetry::Quality::TimedOut : telemetry::Quality::Unavailable; w.results.insert(i,r); }
    // Check freshness again at actual delivery, including time in the GUI queue.
    for (auto i = w.results.begin(); i != w.results.end(); ++i) {
        if (i->quality == telemetry::Quality::Fresh && !i->fresh()) {
            i->quality = telemetry::Quality::Expired; i->text.reset(); i->values.clear(); i->metrics.clear(); i->batteryDetails.reset();
        }
    }
    w.callback(std::move(w.results));
}
void TelemetryService::launch(int index, telemetry::Tick deadline) {
    const auto token = flights_.begin(std::size_t(index));
    if (!token) {
        // A skipped flight is retried by complete() for any new waiters.
        if (auto &d = demand_[index]; d && deadline.count() > d->deadline.load())
            d->deadline.store(deadline.count());
        return;
    }
    demand_[index] = std::make_shared<Demand>(deadline);
    std::weak_ptr<Demand> demand = demand_[index];
    QPointer<TelemetryService> self(this);
    QThreadPool::globalInstance()->start([self,index,token=*token,reader=reader_,demand] {
        std::optional<sysinfo::PresentationReading> reading;
        if (auto d = demand.lock(); d && sysinfo::presentationClock().count() < d->deadline.load()) {
            try {
                reading = reader(static_cast<Metric>(index));
            } catch (...) {
                reading.emplace().quality = telemetry::Quality::Failed;
            }
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self,index,token,reading=std::move(reading)] {
            if (self) self->complete(index, token, reading);
        }, Qt::QueuedConnection);
    });
}

void TelemetryService::complete(int index, Flights::Token token,
                                const std::optional<sysinfo::PresentationReading> &reading) {
    if (!flights_.finish(std::size_t(index), token)) return;
    demand_[index].reset();
    QList<quint64> ready, expired;
    const auto delivered = sysinfo::presentationClock();
    std::optional<telemetry::Tick> retry;
    for (auto it = waiters_.begin(); it != waiters_.end(); ++it) {
        if (!it->pending.contains(index)) continue;
        // A stalled GUI may deliver the completion before an overdue timer.
        if (delivered >= it->deadline) {
            expired.append(it.key());
        } else if (!reading) {
            // A new subscriber joined after the original demand disappeared.
            if (!retry || it->deadline > *retry) retry = it->deadline;
        } else {
            it->pending.remove(index);
            it->results.insert(index, *reading);
            if (it->pending.isEmpty()) ready.append(it.key());
        }
    }
    if (retry) launch(index, *retry);
    // Callbacks may submit requests or destroy the service.
    QPointer<TelemetryService> self(this);
    for (auto id : expired) { if (!self) return; self->finish(id,true); }
    for (auto id : ready) { if (!self) return; self->finish(id,false); }
}
