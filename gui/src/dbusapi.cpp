#include "dbusapi.h"
#include "healthtab.h"
#include "hometab.h"
#include "lighting.h"
#include "lightingtab.h"
#include "mainwindow.h"
#include "platformprofile.h"
#include "privileged.h"
#include "scenes.h"
#include "sysinfo.h"
#include "telemetryservice.h"
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMetaType>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <utility>
#include <cstdio>

static const char *SERVICE = "com.centurion.Centurion";
static const char *PATH = "/com/centurion/Centurion";

DbusApi::DbusApi(MainWindow *win) : QObject(win), win_(win) {
    qDBusRegisterMetaType<QMap<QString, QString>>();
    qDBusRegisterMetaType<QMap<QString, double>>();
    qDBusRegisterMetaType<QList<QVariantMap>>();
#ifdef CENTURION_HOME_TEST
    if (!win_) return;  // isolated sensor API without the full window
#endif
    connect(win_->scenes(), &SceneEngine::finished, this, [this](const QString &n, bool ok, const QStringList &) {
        if (!n.isEmpty()) Q_EMIT SceneApplied(n, ok);  // empty name: an informational note, not an apply
    });
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, &DbusApi::PowerProfileChanged);
    connect(win_, &MainWindow::safeModeFinished, this, &DbusApi::SafeModeFinished);
    connect(win_->health(), &HealthTab::fault, this, [this](const QJsonObject &e) {
        Q_EMIT HealthEvent(e.value(QStringLiteral("kind")).toString(), e.value(QStringLiteral("level")).toString(), e.value(QStringLiteral("title")).toString());
    });
}

bool DbusApi::registerOnBus() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || !bus.registerService(QLatin1String(SERVICE))
        || !bus.registerObject(QLatin1String(PATH), this, QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals)) {
        std::fprintf(stderr, "centurion: D-Bus API not available (%s)\n", qPrintable(bus.lastError().message()));
        return false;
    }
    return true;
}

void DbusApi::SafeMode() { win_->runSafeMode(); }

QStringList DbusApi::ListScenes() { return scenes::names(); }

QString DbusApi::ActiveScene() { return win_->scenes()->active(); }

void DbusApi::ApplyScene(const QString &name) {
    if (privileged::coSearchActive()) { sendErrorReply(QDBusError::Failed, privileged::coSearchUnavailable()); return; }
    if (!scenes::names().contains(name)) {
        sendErrorReply(QDBusError::InvalidArgs, QStringLiteral("no scene named '%1'").arg(name));
        return;
    }
    // A D-Bus apply never approves values: root writes only scene values the user approved from the window
    // (crates/centurion-helpers/src/unlock.rs), so an edited scene file is refused, locked or not.
    win_->scenes()->apply(name, QStringLiteral("dbus"));
}

void DbusApi::ApplyKeyboardLighting(const QString &request) {
    if (!calledFromDBus()) return;
    if (privileged::coSearchActive()) { sendErrorReply(QDBusError::Failed, privileged::coSearchUnavailable()); return; }
    const auto req = request.size() <= 4096 ? QJsonDocument::fromJson(request.toUtf8()).object() : QJsonObject{};
    const auto op = req.value("op").toString();
    if (op != QLatin1String("set") && op != QLatin1String("z4_set")) {
        sendErrorReply(QDBusError::InvalidArgs, QStringLiteral("expected a Spectrum or 4-zone RGB setting"));
        return;
    }
    const auto msg = message();
    const auto bus = connection();
    setDelayedReply(true);
    lighting::run(req, this, [this, msg, bus](const privileged::Result &result) {
        if (!result.ok()) {
            const auto error = result.message();
            bus.send(msg.createErrorReply(QDBusError::Failed, error.isEmpty() ? QStringLiteral("keyboard lighting failed") : error));
            return;
        }
        if (auto *tab = win_->lighting()) tab->refreshIfClean();
        bus.send(msg.createReply());
    }, win_->lightingAccess());
}

QStringList DbusApi::PowerProfiles() { return win_->home()->offeredProfiles(); }

QString DbusApi::PowerProfile() { return pp::Watcher::instance().current().value_or(QString()); }

void DbusApi::SetPowerProfile(const QString &profile) {
    if (privileged::coSearchActive()) { sendErrorReply(QDBusError::Failed, privileged::coSearchUnavailable()); return; }
    if (!win_->home()->offeredProfiles().contains(profile)) {
        sendErrorReply(QDBusError::InvalidArgs, QStringLiteral("profile '%1' is not offered (see PowerProfiles)").arg(profile));
        return;
    }
    win_->home()->applyProfile(profile);
}

void DbusApi::enqueueSensors(bool numeric) {
    const auto msg = message();
    const auto bus = connection();
    setDelayedReply(true);
    if (sensorExpired_ || sensorRequests_.size() >= 32) {
        bus.send(msg.createErrorReply(QDBusError::LimitsExceeded, QStringLiteral("sensor acquisition busy")));
        return;
    }
    sensorRequests_.append(SensorRequest{bus, msg, numeric});
    if (sensorPending_) return;
    sensorPending_ = true;
    const auto generation = ++sensorGeneration_;
    QTimer::singleShot(5000, this, [this, generation] {
        if (!sensorPending_ || generation != sensorGeneration_) return;
        sensorExpired_ = true;
        const auto requests = std::exchange(sensorRequests_, QList<SensorRequest>{});
        for (const auto &req : requests)
            req.connection.send(req.message.createErrorReply(QDBusError::Timeout, QStringLiteral("sensor acquisition timed out")));
        // Do not start another worker while the slow sysfs read still runs.
    });
    using M = sysinfo::PresentationMetric;
    TelemetryService::instance().request({M::CpuTemp,M::Fans,M::Storage,M::Power,M::Igpu,M::Battery}, this,
        [this,generation](TelemetryService::Results results) {
            if (generation != sensorGeneration_) return;
            sensorPending_ = false; sensorExpired_ = false;
            const auto requests = std::exchange(sensorRequests_, QList<SensorRequest>{});
            sysinfo::PresentationSnapshot snapshot;
            const QStringList names{QStringLiteral("cpu"),QStringLiteral("fans"),QStringLiteral("storage"),QStringLiteral("power"),QStringLiteral("igpu"),QStringLiteral("battery")};
            bool timedOut = false;
            for (int i=0;i<names.size();++i) {
                auto reading = results.value(i);
                timedOut |= reading.quality == telemetry::Quality::TimedOut || reading.quality == telemetry::Quality::Pending;
                snapshot.readings.append({names.at(i),reading});
            }
            for (const auto &req : requests) {
                if (timedOut) { req.connection.send(req.message.createErrorReply(QDBusError::Timeout,QStringLiteral("sensor acquisition incomplete"))); continue; }
                const QVariant result = req.numeric ? QVariant::fromValue(snapshot.values()) : QVariant::fromValue(snapshot.text());
                req.connection.send(req.message.createReply(QVariantList{result}));
            }
        });
}
QMap<QString, QString> DbusApi::Sensors() {
    if (calledFromDBus()) { enqueueSensors(false); return {}; }
    return sysinfo::presentationSnapshot().text();
}
QMap<QString, double> DbusApi::SensorValues() {
    if (calledFromDBus()) { enqueueSensors(true); return {}; }
    return sysinfo::sensorValues();
}

QVariantMap DbusApi::HealthSummary() {
    QVariantMap m;
    m.insert(QStringLiteral("worst"), win_->health()->worstLevel());
    m.insert(QStringLiteral("cards"), QVariant::fromValue(win_->health()->overviewCards()));
    return m;
}

QList<QVariantMap> DbusApi::HealthEvents(uint sinceSeq) { return win_->health()->eventsSince(sinceSeq); }
