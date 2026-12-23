// Offline, hardware-independent regression tests for the six-feature analysis views.
#include "../src/insights.h"
#include "../src/diagsources.h"
#include "../src/runtimedeps.h"
#include <QApplication>
#include <QJsonDocument>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QByteArray>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
static QString joined(const QStringList &lines) { return lines.join(QLatin1Char('\n')); }
static QJsonArray array(const char *literal) { return QJsonDocument::fromJson(literal).array(); }

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    const auto report = QJsonDocument::fromJson(R"({"decisions":[
      {"key":"measured.item","source":"measured","seen":true,"n":12,"in_context":[0.3,0.02]},
      {"key":"unseen.item","source":"estimate","seen":false,"n":0,"in_context":[0.1,0.4]}
    ]})").object();
    const QString confidence = joined(insights::confidence(report));
    CHECK(confidence.contains("CALIBRATION CONFIDENCE EXPLORER"));
    CHECK(confidence.contains("unseen.item"));
    CHECK(confidence.indexOf("unseen.item") < confidence.indexOf("measured.item"));
    CHECK(joined(insights::confidence({})).contains("No structured"));

    const auto runs = array(R"([
      {"t":100,"key":"same","secs":120,"noisy":false,"start_temp":45,"fan_rpm":1900,"steady_temp":80,"mhz":4500},
      {"t":200,"key":"same","secs":120,"noisy":false,"start_temp":46,"fan_rpm":2000,"steady_temp":82,"mhz":4400},
      {"t":300,"key":"other","secs":120,"noisy":false,"start_temp":45,"fan_rpm":1200,"steady_temp":65,"mhz":5100}
    ])");
    const QString pareto = joined(insights::pareto(runs));
    CHECK(pareto.contains("PARETO FRONTIER"));
    CHECK(pareto.contains("dominated"));
    CHECK(pareto.contains("2 matching 120-second runs"));
    CHECK(!pareto.contains("3 matching 120-second runs"));
    const auto incompatible = array(R"([
      {"t":100,"key":"same","secs":120,"noisy":false,"start_temp":40,"fan_rpm":1900,"steady_temp":80,"mhz":4500},
      {"t":200,"key":"same","secs":120,"noisy":false,"start_temp":50,"fan_rpm":2000,"steady_temp":82,"mhz":4400}
    ])");
    CHECK(joined(insights::pareto(incompatible)).contains("start temperatures differ"));
    CHECK(joined(insights::pareto({})).contains("Need at least two"));
    const QString cap = joined(insights::capabilities());
    CHECK(cap.contains("CAPABILITY DOCTOR"));
    CHECK(cap.contains("READ ONLY"));
    // The runtime dependencies are part of the same report: this program runs on Qt, so Qt is there.
    CHECK(cap.contains("RUNTIME DEPENDENCIES"));
    CHECK(cap.contains("[Installed] Qt 6"));
    CHECK(insights::capabilities().last().startsWith("A missing interface"));
    int required = 0;
    bool ordered = true;
    auto need = runtimedeps::Need::Required;
    for (const auto &d : runtimedeps::scan()) {
        CHECK(!d.name.isEmpty() && !d.purpose.isEmpty() && !d.glyph.isEmpty());
        ordered = ordered && d.need >= need;
        need = d.need;
        required += d.need == runtimedeps::Need::Required;
    }
    CHECK(ordered && required >= 3);
    CHECK(runtimedeps::listsModule("kernel/drivers/platform/x86/lenovo/lenovo-wmi-other.ko.zst: x", "lenovo_wmi_other"));
    CHECK(runtimedeps::listsModule("extra/ryzen_smu.ko:", "ryzen_smu"));
    CHECK(!runtimedeps::listsModule("extra/ryzen_smu_extra.ko:", "ryzen_smu"));
    // A library counts when its file is there and of this program's word size.
    QTemporaryDir libraries;
    const auto library = [&libraries](const char *name, char wordSize) {
        const QString path = libraries.filePath(QString::fromLatin1(name));
        QFile file(path);
        CHECK(file.open(QIODevice::WriteOnly) && file.write(QByteArray("\x7f" "ELF") + wordSize) == 5);
        return path;
    };
    const char own = sizeof(void *) == 8 ? 2 : 1;
    const QString good = library("libgood.so.1", own), foreign = library("libforeign.so.1", char(3 - own));
    const QByteArray cache = QByteArray("header") + '\0' + "libgood.so.1" + '\0' + good.toUtf8() + '\0' + foreign.toUtf8() + '\0' + "/nowhere/libgone.so.1" + '\0';
    CHECK(runtimedeps::libraryInCache(cache, "libgood.so.1") == good);
    CHECK(runtimedeps::libraryInCache(cache, "libforeign.so.1").isEmpty());
    CHECK(runtimedeps::libraryInCache(cache, "libgone.so.1").isEmpty());
    CHECK(runtimedeps::libraryInCache(cache, "good.so.1").isEmpty());
    const QString inc = joined(insights::incident(QJsonObject{{"kind", "xid"}, {"title", "GPU fault"}}, QString()));
    CHECK(inc.contains("Boot ID absent"));
    CHECK(inc.contains("Time proximity"));
    QTemporaryDir state;
    CHECK(state.isValid());
    if (!state.isValid()) return 1;
    qputenv("XDG_STATE_HOME", state.path().toUtf8());
    CHECK(QDir().mkpath(diagsrc::stateDir()));
    const auto writeLog = [](diagsrc::SavedLog source, bool rotated, const QByteArray &data) {
        QFile file(diagsrc::savedLogPath(source) + (rotated ? QStringLiteral(".1") : QString()));
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    };
    const QString boot = QStringLiteral("00000000-0000-0000-0000-000000000001");
    const QString otherBoot = QStringLiteral("00000000-0000-0000-0000-000000000002");
    const qint64 capturedWallMs = 1700000000000;
    const qint64 eventTime = capturedWallMs / 1000;
    const auto scene = [&](int offset, const QString &name, const QString &id) {
        return QJsonDocument(QJsonObject{{"t", eventTime + offset}, {"boot", id},
            {"scene", name}, {"outcome", "verified"}}).toJson(QJsonDocument::Compact) + '\n';
    };
    const auto health = [&](int offset, int sequence, const QString &message, const QString &id) {
        const auto time = QDateTime::fromSecsSinceEpoch(eventTime + offset)
            .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        return QStringLiteral("%1 boot=%2 seq=%3 warning disk Disk | %4\n")
            .arg(time, id).arg(sequence).arg(message).toUtf8();
    };
    QByteArray scenes;
    for (int i = 0; i < 50; ++i)
        scenes += scene(60, QStringLiteral("scene-%1-marker").arg(i), boot);
    CHECK(writeLog(diagsrc::SavedLog::SceneTransactions, true, scenes));
    CHECK(writeLog(diagsrc::SavedLog::SceneTransactions, false,
        scene(-10, QStringLiteral("nearest-scene"), boot)
        + scene(60, QStringLiteral("late-scene-tie"), boot)
        + scene(0, QStringLiteral("other-boot-scene"), otherBoot)));
    QByteArray events = health(290, 1, QStringLiteral("first-duplicate"), boot);
    for (int i = 0; i < 12; ++i)
        events += health(20, i + 2, QStringLiteral("health-%1-marker").arg(i), boot);
    CHECK(writeLog(diagsrc::SavedLog::Health, true, events));
    CHECK(writeLog(diagsrc::SavedLog::Health, false,
        health(1, 1, QStringLiteral("second-duplicate"), boot)
        + health(0, 999, QStringLiteral("selected-event"), boot)
        + health(0, 50, QStringLiteral("other-boot-health"), otherBoot)
        + health(-5, 90, QStringLiteral("nearest-health"), boot)
        + health(20, 100, QStringLiteral("late-health-tie"), boot)));
    const auto captured = joined(insights::incident(
        QJsonObject{{"ts_us", 10}, {"wall_ms", capturedWallMs}, {"seq", 999}}, boot));
    CHECK(captured.contains(QDateTime::fromMSecsSinceEpoch(capturedWallMs).toString(Qt::ISODate)));
    CHECK(captured.count("SCENE:") == 50 && captured.count("HEALTH:") == 12);
    CHECK(captured.indexOf("nearest-scene") >= 0);
    CHECK(captured.indexOf("nearest-scene") < captured.indexOf("nearest-health"));
    CHECK(captured.indexOf("nearest-health") < captured.indexOf("health-0-marker"));
    CHECK(captured.indexOf("health-0-marker") < captured.indexOf("health-10-marker"));
    CHECK(captured.indexOf("health-10-marker") < captured.indexOf("scene-0-marker"));
    CHECK(captured.indexOf("scene-0-marker") < captured.indexOf("scene-48-marker"));
    for (const auto *excluded : {"first-duplicate", "second-duplicate", "selected-event",
                                 "other-boot-health", "other-boot-scene", "health-11-marker",
                                 "scene-49-marker", "late-health-tie", "late-scene-tie"})
        CHECK(!captured.contains(QLatin1String(excluded)));
    if (failures) std::fprintf(stderr, "%d regression failure(s)\n", failures);
    else std::puts("insights: ok");
    return failures ? 1 : 0;
}
