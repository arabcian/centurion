#pragma once
#include "sysinfo.h"
#include "telemetrybroker.h"
#include <QObject>
#include <QPointer>
#include <QHash>
#include <QSet>
#include <QList>
#include <QTimer>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

// Presentation only. Never use this service for safety gates or write readback.
// One physical acquisition per metric, shared by all requesting views.
class TelemetryService : public QObject {
public:
    using Metric = sysinfo::PresentationMetric;
    using Results = QHash<int, sysinfo::PresentationReading>;
    using Callback = std::function<void(Results)>;
    using Reader = std::function<sysinfo::PresentationReading(Metric)>;
    static TelemetryService &instance();
    explicit TelemetryService(QObject *parent, Reader reader = sysinfo::presentationReading);
    // Owner destruction cancels delivery. Reads already running remain shared.
    void request(const QList<Metric> &metrics, QObject *owner, Callback callback, int timeoutMs = 5000);
private:
    static constexpr std::size_t metricCount = std::size_t(Metric::PackagePower) + 1;
    using Flights = telemetry::Flights<metricCount>;
    struct Waiter {
        QPointer<QObject> owner;
        QSet<int> pending;
        Results results;
        Callback callback;
        QMetaObject::Connection ownerConnection;
        QTimer *timer = nullptr;
        telemetry::Tick deadline{};
    };
    void finish(quint64 id, bool timedOut);
    void launch(int index, telemetry::Tick deadline);
    void complete(int index, Flights::Token token, const std::optional<sysinfo::PresentationReading> &reading);
    Reader reader_;
    Flights flights_;
    // The GUI updates the last interested waiter's deadline. A queued worker
    // can check it even when timer delivery is delayed by a stall or suspend.
    struct Demand {
        explicit Demand(telemetry::Tick end) : deadline(end.count()) {}
        std::atomic<telemetry::Tick::rep> deadline;
    };
    std::array<std::shared_ptr<Demand>, metricCount> demand_;
    QHash<quint64, Waiter> waiters_;
    quint64 next_ = 0;
};
