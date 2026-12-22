#include "limitwatch.h"

#include "acpievents.h"
#include "operationevents.h"
#include "privileged.h"

#include <QPointer>

using namespace healthtesting;

LimitWatch::LimitWatch(Sampler sampler, int lengthMs, int intervalMs, QObject *parent)
    : QObject(parent), sampler_(std::move(sampler)), lengthMs_(lengthMs) {
    timer_.setInterval(intervalMs);
    connect(&timer_, &QTimer::timeout, this, &LimitWatch::tick);
    connect(&stream_, &HelperStream::line, this, &LimitWatch::readEffective);
    connect(&stream_, &HelperStream::ended, this, [this](const QString &error) {
        if (log_.effectiveError.isEmpty()) log_.effectiveError = error;
    });
}

void LimitWatch::start(const QString &launcher) {
    clock_.start();
    auto *acpi = new AcpiEvents(this);
    connect(acpi, &AcpiEvents::notification, this, [this](const QString &cls, const QString &id, uint type) {
        if (cls.startsWith(QLatin1String("battery"))) return; // capacity updates, every few seconds
        const auto meaning = wmiNotification(cls, id) ? wmiMeaning(type, wmi_.value(type)) : QString();
        log_.event(QDateTime::currentDateTime(), QStringLiteral("ACPI %1 %2 0x%3").arg(cls, id).arg(type, 2, 16, QLatin1Char('0'))
                                                     + (meaning.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(meaning)));
    });
    // A write by Centurion itself, such as a scene or another page, explains a change too.
    connect(&operations::events(), &operations::Events::helperChanged, this, [this] {
        for (const auto *helper : {"fwattr-helper", "legion-profile-helper", "legion-gpu-helper", "ryzen-co-helper", "intel-uv-helper",
                                   "tune-helper", "tune-profile-helper", "sysadmin-config-helper"})
            if (privileged::resourceActive(QLatin1String(helper))) log_.event(QDateTime::currentDateTime(), QStringLiteral("Centurion %1").arg(QLatin1String(helper)));
    });
    if (launcher.isEmpty()) log_.effectiveError = tr("ryzen_smu is not loaded.");
    else stream_.start(launcher, QStringLiteral("ryzen-co-helper"), {{"op", "monitor_stream"},
                       {"params", QJsonObject{{"interval_ms", timer_.interval()}, {"limits", true}}}});
    timer_.start();
    tick();
}

void LimitWatch::stop(bool complete) {
    if (!timer_.isActive()) return;
    log_.ended = complete ? tr("Planned length reached") : tr("Stopped before the planned length");
    timer_.stop();
    stream_.stop();
    Q_EMIT finished();
}

void LimitWatch::readEffective(const QJsonObject &line) {
    const auto pm = line.value("pm").toObject();
    const auto error = line.value("error").toString() + pm.value("error").toString();
    if (!error.isEmpty()) log_.effectiveError = error;
    const auto limits = pm.value("limits").toArray();
    if (limits.isEmpty()) return;
    log_.effectiveError.clear();
    effective_.clear();
    for (const auto &item : limits) {
        const auto limit = item.toObject();
        effective_.insert(QStringLiteral("SMU %1 (%2)").arg(limit.value("name").toString(), limit.value("unit").toString()), limit.value("limit").toDouble());
    }
    effectiveMs_ = clock_.elapsed();
}

void LimitWatch::tick() {
    if (clock_.elapsed() >= lengthMs_) { stop(true); return; }
    if (sampling_) return;
    sampling_ = true;
    sampler_([this, self = QPointer(this)](LimitSample sample) {
        if (!self) return;
        sampling_ = false;
        if (!timer_.isActive()) return;
        const auto now = QDateTime::currentDateTime();
        const qint64 ms = clock_.elapsed();
        // The monotonic clock stands still during a suspend.
        if (lastTime_.isValid() && lastTime_.msecsTo(now) - (ms - lastMs_) > 5000) log_.event(now, tr("Suspend and resume"));
        lastTime_ = now;
        lastMs_ = ms;
        if (ms - effectiveMs_ <= 3 * qint64(timer_.interval())) sample.limits.insert(effective_);
        log_.add(sample, now);
        Q_EMIT sampled();
    });
}
