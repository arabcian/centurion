#include "../src/telemetryservice.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <limits>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); return 1; } } while(false)
// The test supplies these symbols instead of linking the real sysfs backend.
static std::atomic<long long> clockOffset{0};
namespace sysinfo {
telemetry::Tick presentationClock() { return std::chrono::duration_cast<telemetry::Tick>(std::chrono::steady_clock::now().time_since_epoch()) + telemetry::Tick(clockOffset.load()); }
bool PresentationReading::fresh() const { return telemetry::freshAt(quality,captured,ttl,presentationClock()); }
PresentationReading presentationReading(PresentationMetric) { std::abort(); }
}
static bool until(const std::function<bool()> &ready,int timeout=3000) {
    QElapsedTimer timer; timer.start();
    while (!ready() && timer.elapsed() < timeout) { QCoreApplication::processEvents(); QThread::msleep(1); }
    return ready();
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QThreadPool::globalInstance()->setMaxThreadCount(4);
    using M=sysinfo::PresentationMetric;
    // Display text is not evidence of a numeric CPU sample.
    sysinfo::PresentationReading sample;
    sample.text = QStringLiteral("94 °C");
    sample.captured = sysinfo::presentationClock();
    sample.ttl = telemetry::Tick(30000);
    sample.quality = telemetry::Quality::Fresh;
    CHECK(!sample.freshCpuTempC());
    auto &temperature = sample.values[QStringLiteral("cpu_temp_c")];
    temperature = 0.;
    CHECK(sample.freshCpuTempC() == 0.);
    temperature = std::numeric_limits<double>::quiet_NaN();
    CHECK(!sample.freshCpuTempC());
    temperature = 94.;
    CHECK(sample.freshCpuTempC() == 94.);
    sample.quality = telemetry::Quality::TimedOut;
    CHECK(!sample.freshCpuTempC());
    sample.quality = telemetry::Quality::Fresh;
    sample.captured -= sample.ttl;
    CHECK(!sample.freshCpuTempC());

    std::atomic<int> calls{0}; QSemaphore gate;
    TelemetryService svc(nullptr,[&](M){
        ++calls; sysinfo::PresentationReading r;
        if (!gate.tryAcquire(1,3000)) { r.quality=telemetry::Quality::Failed; return r; }
        r.quality=telemetry::Quality::Fresh; r.captured=sysinfo::presentationClock(); r.ttl=telemetry::Tick(1000);
        r.values.insert(QStringLiteral("cpu_temp_c"),0.); return r;
    });
    QObject a,b; int finished=0; bool good=true;
    auto cb=[&](TelemetryService::Results r){ ++finished; auto reading=r.value(int(M::CpuTemp)); good &= reading.fresh() && reading.values.value(QStringLiteral("cpu_temp_c"),-1.)==0.; };
    svc.request({M::CpuTemp},&a,cb); svc.request({M::CpuTemp},&b,cb);
    CHECK(until([&]{return calls==1;})); gate.release(); CHECK(until([&]{return finished==2;})); CHECK(good && calls==1);
    bool timed=false; svc.request({M::CpuTemp},&a,[&](auto r){timed=r.value(int(M::CpuTemp)).quality==telemetry::Quality::TimedOut;},30);
    CHECK(until([&]{return calls==2;})); CHECK(until([&]{return timed;}));
    int cancelled=0; auto *gone=new QObject;
    svc.request({M::CpuTemp},gone,[&](auto){++cancelled;}); delete gone;
    bool joined=false; svc.request({M::CpuTemp},&b,[&](auto r){joined=r.value(int(M::CpuTemp)).fresh();});
    CHECK(calls==2); gate.release(); CHECK(until([&]{return joined;})); CHECK(cancelled==0 && calls==2);
    QThreadPool::globalInstance()->waitForDone();

    // Simulate a boottime jump (suspend or queued completion behind a stall)
    // without sleeping for the real deadline. The same completion can be
    // late for one waiter and valid for another. Earlier fields stay valid.
    QSemaphore cpuGate, fanGate;
    std::atomic<int> partialCalls{0};
    TelemetryService partial(nullptr,[&](M metric) {
        ++partialCalls;
        sysinfo::PresentationReading r;
        if (!(metric==M::CpuTemp ? cpuGate : fanGate).tryAcquire(1,3000)) return r;
        r.quality=telemetry::Quality::Fresh; r.captured=sysinfo::presentationClock();
        r.ttl=telemetry::Tick(30000); r.values.insert(QStringLiteral("fixture"),0.);
        return r;
    });
    QObject shortOwner, earlyOwner, lateOwner;
    bool early=false, combinedDone=false, lateDone=false;
    TelemetryService::Results combined, late;
    partial.request({M::CpuTemp,M::Fans},&shortOwner,[&](auto r){combined=std::move(r);combinedDone=true;},10000);
    partial.request({M::CpuTemp},&earlyOwner,[&](auto r){early=r.value(int(M::CpuTemp)).fresh();},10000);
    CHECK(until([&]{return partialCalls==2;})); cpuGate.release();
    CHECK(until([&]{return early;})); CHECK(!combinedDone);
    clockOffset.store(11000);
    partial.request({M::Fans},&lateOwner,[&](auto r){late=std::move(r);lateDone=true;},10000);
    fanGate.release();
    CHECK(until([&]{return combinedDone && lateDone;}));
    CHECK(combined.value(int(M::CpuTemp)).fresh());
    CHECK(combined.value(int(M::Fans)).quality==telemetry::Quality::TimedOut);
    CHECK(late.value(int(M::Fans)).fresh() && partialCalls==2);
    auto *pool = QThreadPool::globalInstance();
    CHECK(pool->waitForDone(3000));

    // Hold the only worker until all cancellations have run on the GUI thread.
    pool->setMaxThreadCount(1);
    QSemaphore started, release;
    pool->start([&] { started.release(); release.tryAcquire(1, 5000); });
    CHECK(started.tryAcquire(1, 3000));
    std::atomic<int> reads{0};
    auto read = [&](M metric) {
        ++reads;
        sysinfo::PresentationReading r;
        r.quality = telemetry::Quality::Fresh;
        r.captured = sysinfo::presentationClock();
        r.ttl = telemetry::Tick(30000);
        r.values.insert(QStringLiteral("metric"), int(metric));
        return r;
    };
    TelemetryService queued(nullptr, read);
    bool timeoutDelivered = false, sharedDelivered = false;
    queued.request({M::Fans}, &a, [&](auto r) {
        timeoutDelivered = r.value(int(M::Fans)).quality == telemetry::Quality::TimedOut;
    }, 10);
    {
        QObject page;
        queued.request({M::CpuTemp, M::Battery}, &page, [&](auto) { ++cancelled; });
        queued.request({M::Battery}, &b, [&](auto r) {
            sharedDelivered = r.value(int(M::Battery)).fresh();
        });
        TelemetryService temporary(nullptr, read);
        temporary.request({M::Storage}, &a, [&](auto) { ++cancelled; });
    }
    CHECK(until([&] { return timeoutDelivered; }));
    release.release();
    CHECK(pool->waitForDone(3000));
    CHECK(reads == 1 && cancelled == 0); // Only the shared battery read survived.

    // Workers have posted completions, but the GUI has not processed them yet.
    // Two new subscribers must share a single replacement acquisition.
    int resumed = 0;
    auto resume = [&](TelemetryService::Results results) {
        auto cpu = results.value(int(M::CpuTemp));
        if (cpu.fresh() && cpu.values.value(QStringLiteral("metric"), -1) == int(M::CpuTemp))
            ++resumed;
    };
    queued.request({M::CpuTemp}, &a, resume);
    queued.request({M::CpuTemp}, &b, resume);
    CHECK(until([&] { return sharedDelivered && resumed == 2; }));
    CHECK(pool->waitForDone(3000));
    CHECK(reads == 2 && cancelled == 0);
    // Advance boottime while the GUI cannot dispatch timeout events.
    // A cancelled long subscriber must not extend another owner's deadline.
    QSemaphore stalled, resumeWorker;
    pool->start([&] { stalled.release(); resumeWorker.tryAcquire(1, 4000); });
    CHECK(stalled.tryAcquire(1, 3000));
    std::atomic<int> staleReads{}, sharedReads{};
    TelemetryService delayed(nullptr, [&](M metric) {
        if (metric == M::Fans) ++sharedReads;
        else ++staleReads;
        return read(metric);
    });
    int expired = 0, delivered = 0;
    delayed.request({M::CpuTemp, M::Fans, M::Battery}, &a, [&](auto r) {
        for (auto metric : {M::CpuTemp, M::Fans, M::Battery})
            if (r.value(int(metric)).quality == telemetry::Quality::TimedOut) ++expired;
    }, 5000);
    {
        QObject gone;
        delayed.request({M::Battery}, &gone, [&](auto) { ++cancelled; }, 30000);
    }
    for (int i = 0; i < 32; ++i)
        delayed.request({M::Fans, M::Fans}, &b, [&](auto r) {
            if (r.value(int(M::Fans)).fresh()) ++delivered;
        }, 20000);
    clockOffset += 6000;
    resumeWorker.release();
    CHECK(pool->waitForDone(3000));
    CHECK(until([&] { return expired == 3 && delivered == 32; }));
    CHECK(sharedReads == 1 && cancelled == 0);
    std::fprintf(stderr, "expired reads=%d shared reads=%d deliveries=%d\n", staleReads.load(), sharedReads.load(), delivered);
    CHECK(staleReads == 0);
    return 0;
}
