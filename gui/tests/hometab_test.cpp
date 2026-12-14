#include "../src/hometab.h"
#include "../src/dbusapi.h"
#include "../src/experimentalui.h"
#include "../src/livetiles.h"
#include "../src/telemetryservice.h"
#include <QApplication>
#include <QComboBox>
#include <QGroupBox>
#include <QLabel>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QFile>
#include <QThread>
#include <QThreadPool>
#include <atomic>
#include <cstdio>

namespace sysinfo {
QString testHwmon;
qint64 testSuspend = 0;
telemetry::Tick testClock{10000};
std::function<PresentationReading(PresentationMetric)> testReader;
}
std::function<QString()> testCharge;
std::function<QHash<QString, int>()> testFirmware;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); std::abort(); } } while (false)

static void until(auto ready) {
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        CHECK(timer.elapsed() < 4000);
        QApplication::processEvents();
        QThread::msleep(1);
    }
}

struct HomeTabTest {
    using M = sysinfo::PresentationMetric;
    using Phase = HomeTab::LivePhase;
    static void run() {
        auto *pool = QThreadPool::globalInstance();
        pool->setMaxThreadCount(4);
        HomeTab home(HomeTab::Isolated{});
        home.live_ = new QTimer(&home);
        home.live_->setInterval(60000);
        home.livePanel_ = new QGroupBox(&home);
        auto *spark = new livetiles::Sparkline(&home);
        auto *plot = home.temperaturePlot_ = new experimentalui::TemperaturePlot(&home);
        auto *value = new QLabel(&home);
        home.liveRows_.append({new QLabel(&home), value, {}, M::CpuTemp, spark, "°C", false});
        std::atomic<int> firmwareReads{};
        testFirmware = [&] {
            ++firmwareReads;
            return QHash<QString, int>{{"cpu_temp", 90}};
        };
        auto *combo = home.charge_ = new QComboBox(&home);
        combo->addItem("Standard", "Standard");
        combo->addItem("Fast", "Fast");
        combo->setCurrentIndex(1);
        QSemaphore telemetryGate, deviceGate;
        std::atomic<int> calls{}, scans{}, active{}, peak{};
        sysinfo::PresentationReading sample;
        sample.quality = telemetry::Quality::Fresh;
        sample.captured = sysinfo::testClock;
        sample.ttl = telemetry::Tick(1500);
        sample.text = "94 °C";
        sample.values["cpu_temp_c"] = 94;
        sysinfo::testReader = [&](M metric) {
            CHECK(metric == M::CpuTemp);
            ++calls;
            CHECK(telemetryGate.tryAcquire(1, 5000));
            return sample;
        };
        testCharge = [&] {
            int n = ++active;
            peak = std::max(n, peak.load());
            ++scans;
            CHECK(deviceGate.tryAcquire(1, 5000));
            --active;
            return QStringLiteral("[Standard] Fast");
        };
        auto idle = [&] { return home.livePhase_ == Phase::Idle; };
        home.show();
        until([&] { return calls == 1; });
        QObject other;
        int deliveries = 0;
        TelemetryService::instance().request({M::CpuTemp}, &other, [&](auto r) {
            CHECK(r.value(int(M::CpuTemp)).freshCpuTempC() == 94);
            ++deliveries;
        });
        home.hide();
        home.show();
        telemetryGate.release();
        until([&] { return scans == 1 && deliveries == 1; });
        CHECK(calls == 1);
        for (int i = 0; i < 4; ++i) {
            home.hide();
            home.show();
            CHECK(home.livePhase_ == Phase::ReadingDevices);
        }
        deviceGate.release();
        until([&] { return calls == 2; });
        CHECK(combo->currentIndex() == 1 && plot->samples_.isEmpty() && value->text().isEmpty());
        telemetryGate.release(20);
        until([&] { return scans == 2; });
        ++home.deviceGen_;
        ++home.devicePending_;
        --home.devicePending_;
        ++home.deviceGen_;
        deviceGate.release();
        until(idle);
        CHECK(peak == 1 && scans == 2 && combo->currentIndex() == 1);
        CHECK(firmwareReads == 1); // hidden during the first device call
        CHECK(plot->samples_.size() == 1 && plot->samples_.last().cpu == 94);
        CHECK(spark->values_ == QList<double>{94} && home.limiterTone_ == "warn");
        home.refreshLive();
        until([&] { return scans == 3; });
        ++home.devicePending_;
        sysinfo::testClock += sample.ttl;
        deviceGate.release(4);
        until(idle);
        CHECK(combo->currentIndex() == 1);
        --home.devicePending_;
        auto missing = [&] {
            CHECK(!plot->samples_.last().cpu && spark->values_.size() == 1);
            CHECK(home.limiterText_.isEmpty());
        };
        missing();
        sample.captured = sysinfo::testClock;
        sample.values.clear();
        home.refreshLive();
        until(idle);
        missing();
        CHECK(combo->currentIndex() == 0);
        sample.values["cpu_temp_c"] = std::numeric_limits<double>::quiet_NaN();
        home.refreshLive();
        until(idle);
        missing();
        sample.values["cpu_temp_c"] = 0.;
        sample.text = "0 °C";
        home.refreshLive();
        until(idle);
        CHECK(plot->samples_.last().cpu == 0. && spark->values_.size() == 2 && spark->values_.last() == 0.);
        CHECK(!home.limiterText_.isEmpty() && home.limiterTone_ == "muted");

        // A slow second stage must also retire the previous limiter verdict.
        home.refreshLive();
        until([&] { return scans == 7; });
        sysinfo::testClock += telemetry::Tick(6000);
        deviceGate.release(20);
        until(idle);
        CHECK(!plot->samples_.last().cpu && spark->values_.size() == 2);
        CHECK(home.limiterText_.isEmpty());

        // A new session with no CPU row must not receive the old callback,
        // even though the other subscriber still gets the shared reading.
        CHECK(telemetryGate.tryAcquire(telemetryGate.available()));
        sample.captured = sysinfo::testClock;
        sample.text = "70 °C";
        sample.values["cpu_temp_c"] = 70;
        const auto oldText = value->text();
        home.refreshLive();
        until([&] { return calls == 8; });
        TelemetryService::instance().request({M::CpuTemp}, &other, [&](auto r) {
            CHECK(r.value(int(M::CpuTemp)).freshCpuTempC() == 70);
            ++deliveries;
        });
        home.hide();
        home.liveRows_.clear();
        ++home.devicePending_;
        home.show();
        telemetryGate.release();
        until([&] { return deliveries == 2 && idle(); });
        CHECK(value->text() == oldText && calls == 8 && scans == 7);
        --home.devicePending_;

        // Hold the only pool thread until after hide. Exercise each source
        // without requesting telemetry, so only the second stage is queued.
        home.hide();
        plot->hide();
        std::atomic<int> getters{};
        home.liveRows_.append({new QLabel(&home), value, [&] {
            ++getters;
            return QStringLiteral("local");
        }, {}, nullptr, {}, false});
        sysinfo::testClock += telemetry::Tick(15000);
        pool->setMaxThreadCount(1);
        QSemaphore busy, unblock;
        pool->start([&] { busy.release(); CHECK(unblock.tryAcquire(1, 5000)); });
        CHECK(busy.tryAcquire(1, 3000));
        int before = scans;
        home.show();
        until([&] { return home.livePhase_ == Phase::ReadingDevices; });
        home.hide();
        unblock.release();
        until(idle);
        CHECK(scans == before && getters == 0 && firmwareReads == 1);
        home.show();
        until(idle);
        CHECK(scans == before + 1 && getters == 1 && firmwareReads == 2);
        CHECK(value->text() == "local");
        home.hide();
        pool->waitForDone();
        testCharge = {};
        testFirmware = {};
        sysinfo::testReader = {};
    }
};

static void testSensorLifetime() {
    DbusApi api(nullptr);
    QTemporaryDir root;
    CHECK(root.isValid());
    sysinfo::testHwmon = root.filePath("hwmon");
    CHECK(QDir().mkdir(sysinfo::testHwmon));
    const QString chip = root.filePath("hwmon/hwmon0");
    auto write = [](const QString &path, const QByteArray &bytes) {
        QFile file(path);
        CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    };
    auto install = [&](const QByteArray &temperature) {
        CHECK(QDir().mkdir(chip));
        write(chip + "/name", "k10temp");
        write(chip + "/temp1_input", temperature);
    };
    auto snapshot = [] {
        auto cpu = sysinfo::presentationReading(sysinfo::PresentationMetric::CpuTemp);
        return sysinfo::PresentationSnapshot{{{"cpu", cpu}}};
    };
    install("94000");
    auto initial = snapshot();
    CHECK(initial.values().value("cpu_temp_c", -1) == 94);
    CHECK(initial.text().value("cpu") == "94 °C");
    CHECK(api.SensorValues().value("cpu_temp_c", -1) == 94 && api.Sensors().value("cpu") == "94 °C");
    CHECK(QDir().rename(chip, root.filePath("removed")));
    CHECK(initial.text().isEmpty() && initial.values().isEmpty());
    CHECK(snapshot().values().isEmpty());
    CHECK(api.SensorValues().isEmpty() && api.Sensors().isEmpty());
    install("32000");
    CHECK(initial.values().isEmpty() && snapshot().text().isEmpty());
    sysinfo::testClock += telemetry::Tick(1500);
    auto second = snapshot();
    CHECK(second.values().value("cpu_temp_c", -1) == 32);
    write(chip + "/temp1_input", "51000");
    sysinfo::testClock += telemetry::Tick(500);
    sysinfo::testSuspend += 500000000;
    CHECK(second.values().isEmpty() && snapshot().text().isEmpty());
    CHECK(api.SensorValues().isEmpty() && api.Sensors().isEmpty());
    sysinfo::testClock += telemetry::Tick(1500);
    auto resumed = snapshot();
    CHECK(resumed.values().value("cpu_temp_c", -1) == 51);
    CHECK(QFile::rename(chip + "/temp1_input", chip + "/old"));
    write(chip + "/temp1_input", "0");
    CHECK(resumed.text().isEmpty() && snapshot().values().isEmpty());
    sysinfo::testClock += telemetry::Tick(1500);
    CHECK(snapshot().values().value("cpu_temp_c", -1) == 0);
    CHECK(api.SensorValues().value("cpu_temp_c", -1) == 0 && api.Sensors().value("cpu") == "0 °C");
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains("--sensor-lifetime")) testSensorLifetime();
    else HomeTabTest::run();
}
