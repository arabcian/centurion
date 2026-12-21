#include "testingexperiment.h"

#include "privileged.h"

#include <QPointer>
#include <utility>

using namespace healthtesting;

TestingExperiment::TestingExperiment(const QJsonObject &write, const QString &valueA, const QString &valueB,
                                     Readers readers, Timing timing, QObject *parent)
    : QObject(parent), write_(write), readers_(std::move(readers)), timing_(timing) {
    run_.valueA = valueA;
    run_.valueB = valueB;
    // B's two blocks and its latency (at most 30 s) plus time for the link readings around them.
    write_.insert(QStringLiteral("trial_s"), (timing_.settleMs + 2 * timing_.blockMs) / 1000 + 75);
    timer_.setInterval(timing_.intervalMs);
    connect(&timer_, &QTimer::timeout, this, &TestingExperiment::tick);
}

void TestingExperiment::start() {
    readers_.power([this, self = QPointer(this)](PowerSample sample) {
        if (!self || !run_.error.isEmpty()) return;
        if (!sample.watts) { stop(tr("Run this experiment on battery. No discharge reading is available.")); return; }
        context_ = std::move(sample);
        readLink([this](LinkRun link) {
            run_.a.start = link.snapshot;
            measure(1, [this] {
                readLink([this](LinkRun link) {
                    run_.a.snapshot = link.snapshot;
                    run_.a.targetsError = link.targetsError;
                    run_.a.windowMs = clock_.elapsed();
                    readLatency(run_.latencyA, [this] { write(); });
                });
            });
        });
    });
}

void TestingExperiment::stop(const QString &reason) {
    if (done_ || !run_.error.isEmpty()) return;
    run_.error = reason;
    ++epoch_;
    timer_.stop();
    // A write in progress has to finish before it can be taken back.
    if (helperBusy_) Q_EMIT progress(tr("Stopping after the current step…"));
    else conclude();
}

void TestingExperiment::readLink(std::function<void(LinkRun)> next) {
    Q_EMIT progress(tr("Reading PCIe settings and state…"));
    readers_.link([this, self = QPointer(this), epoch = epoch_, next = std::move(next)](LinkRun link) {
        if (self && epoch == epoch_) next(std::move(link));
    });
}

// Outside the power blocks: these reads wake the drive.
void TestingExperiment::readLatency(QJsonArray &into, std::function<void()> next) {
    Q_EMIT progress(tr("Measuring drive latency · %1…").arg(trial_.isEmpty() ? QStringLiteral("A · ") + run_.valueA : QStringLiteral("B · ") + run_.valueB));
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")),
                    QJsonObject{{"op", "disk_latency"}, {"target", write_.value("id")}}, this,
                    [this, &into, epoch = epoch_, next = std::move(next)](const privileged::Result &result) {
        if (epoch != epoch_) return;
        if (result.ok()) into = result.json.value("disks").toArray();
        else run_.latencyError = result.message();
        next();
    }, 40000);
}

void TestingExperiment::measure(int blocks, std::function<void()> next) {
    first_ = run_.blocks.size();
    count_ = blocks;
    next_ = std::move(next);
    run_.blocks.append(QList<PowerSample>{});
    clock_.start();
    timer_.start();
    tick();
}

QString TestingExperiment::step() const {
    const bool b = !trial_.isEmpty();
    return tr("Step %1 of 4 · %2").arg(run_.blocks.size()).arg(b ? QStringLiteral("B · ") + run_.valueB : QStringLiteral("A · ") + run_.valueA);
}

void TestingExperiment::tick() {
    const qint64 measured = clock_.elapsed() - timing_.settleMs;
    if (measured >= count_ * qint64(timing_.blockMs)) {
        timer_.stop();
        ++epoch_; // a late sample belongs to no block
        sampling_ = false;
        std::exchange(next_, nullptr)();
        return;
    }
    const qsizetype block = first_ + (measured < 0 ? 0 : measured / timing_.blockMs);
    if (block == run_.blocks.size()) run_.blocks.append(QList<PowerSample>{});
    const qint64 until = measured < 0 ? -measured : timing_.blockMs - measured % timing_.blockMs;
    Q_EMIT progress((measured < 0 ? tr("%1 · settling, %2 s") : tr("%1 · measuring, %2 s")).arg(step()).arg((until + 999) / 1000));
    if (sampling_) return;
    sampling_ = true;
    readers_.power([this, self = QPointer(this), epoch = epoch_, settled = measured >= 0, block](PowerSample sample) {
        if (!self || epoch != epoch_) return;
        sampling_ = false;
        if (!sample.watts || !samePower(sample, context_)) {
            stop(tr("The power source, profile or battery reading changed during the experiment."));
            return;
        }
        if (settled) run_.blocks[block].append(std::move(sample));
    });
}

void TestingExperiment::write() {
    Q_EMIT progress(tr("Applying B · %1. Enter your password to continue.").arg(run_.valueB));
    helperBusy_ = true;
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("sysadmin-config-helper")), write_, this,
                             [this](const privileged::Result &result) {
        helperBusy_ = false;
        trial_ = result.json.value("trial").toObject().value("id").toString();
        if (!run_.error.isEmpty()) { conclude(); return; }
        if (!result.ok()) { stop(result.message()); return; }
        if (trial_.isEmpty()) { stop(tr("The setting did not change.")); return; }
        readLink([this](LinkRun link) {
            run_.b.start = link.snapshot;
            measure(2, [this] {
                readLink([this](LinkRun link) {
                    run_.b.snapshot = link.snapshot;
                    run_.b.targetsError = link.targetsError;
                    run_.b.windowMs = clock_.elapsed();
                    readLatency(run_.latencyB, [this] { revert(); });
                });
            });
        });
    }, 300000);
}

void TestingExperiment::revert() {
    Q_EMIT progress(tr("Restoring A · %1…").arg(run_.valueA));
    helperBusy_ = true;
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("tune-helper")),
                             QJsonObject{{"op", "testing_revert"}, {"trial", std::exchange(trial_, {})}}, this,
                             [this](const privileged::Result &result) {
        helperBusy_ = false;
        const bool measuring = run_.error.isEmpty();
        if (!result.ok()) {
            const auto problem = tr("A was not restored on request (%1). It returns when the trial time ends.").arg(result.message());
            run_.error = measuring ? problem : run_.error + QLatin1Char('\n') + problem;
        } else if (measuring && result.json.value("already_ended").toBool()) {
            run_.error = tr("The trial time ended before B was fully measured.");
        }
        if (!run_.error.isEmpty()) { conclude(); return; }
        measure(1, [this] { conclude(); });
    });
}

void TestingExperiment::conclude() {
    if (done_) return;
    if (!trial_.isEmpty()) { revert(); return; }
    done_ = true;
    Q_EMIT finished(run_);
}
