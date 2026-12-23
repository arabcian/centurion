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
#include <QDBusConnectionInterface>
#include <QDBusReply>
#include <QDBusError>
#include <QDBusMetaType>
#include <QJsonDocument>
#include <utility>
#include <cstdio>

static const char *SERVICE = "com.centurion.Centurion";
static const char *PATH = "/com/centurion/Centurion";

DbusApi::DbusApi(MainWindow *win) : QObject(win), win_(win) {
    qDBusRegisterMetaType<QMap<QString, QString>>();
    qDBusRegisterMetaType<QMap<QString, double>>();
    qDBusRegisterMetaType<QList<QVariantMap>>();
    sensorClients_.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(&sensorClients_, &QDBusServiceWatcher::serviceUnregistered, this, [this](const QString &client) {
        sensorClients_.removeWatchedService(client);
        sensorRequests_.removeIf([&](const SensorRequest &request) { return request.client == client; });
        // Detach our demand only when the last caller has gone. The telemetry
        // service still owns any in-flight reads shared with other consumers.
        if (sensorRequests_.isEmpty()) sensorBatch_.reset();
    });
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
    sensorClients_.setConnection(bus);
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
    lighting::runScene(req, this, [this, msg, bus](const privileged::Result &result) {
        if (!result.ok()) {
            const auto error = result.message();
            bus.send(msg.createErrorReply(QDBusError::Failed, error.isEmpty() ? QStringLiteral("keyboard lighting failed") : error));
            return;
        }
        if (auto *tab = win_->lighting()) tab->refreshIfClean();
        bus.send(msg.createReply());
    }, false);  // a D-Bus caller never approves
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
    requestSensors(numeric, [bus, msg](QDBusError::ErrorType error, const QVariant &value) {
        if (error == QDBusError::NoError) bus.send(msg.createReply(QVariantList{value}));
        else bus.send(msg.createErrorReply(error, value.toString()));
    }, msg.service());
}

void DbusApi::requestSensors(bool numeric, SensorReply reply, const QString &client) {
    if (sensorRequests_.size() >= 32) {
        reply(QDBusError::LimitsExceeded, QStringLiteral("sensor acquisition busy"));
        return;
    }
    if (!client.isEmpty() && !sensorClients_.watchedServices().contains(client)) {
        sensorClients_.addWatchedService(client);
        // The watch reports only later changes: a caller that left before it was added is gone already.
        if (auto *bus = sensorClients_.connection().interface()) {
            const QDBusReply<bool> present = bus->isServiceRegistered(client);
            if (present.isValid() && !present.value()) {
                sensorClients_.removeWatchedService(client);
                return;
            }
        }
    }
    sensorRequests_.append({numeric, std::move(reply), client});
    if (sensorRequests_.size() > 1) return;
    // One five-second deadline, owned by the service. It keeps the physical
    // flight occupied after timeout until the device read actually returns.
    using M = sysinfo::PresentationMetric;
    sensorBatch_ = std::make_unique<QObject>();
    TelemetryService::instance().request({M::CpuTemp,M::Fans,M::Storage,M::Power,M::Igpu,M::Battery}, sensorBatch_.get(),
        [this](TelemetryService::Results results) {
            // Release subscriptions before replies can re-enter requestSensors.
            auto completed = std::move(sensorBatch_);
            sensorClients_.setWatchedServices({});
            const auto requests = std::exchange(sensorRequests_, QList<SensorRequest>{});
            sysinfo::PresentationSnapshot snapshot;
            const QStringList names{QStringLiteral("cpu"),QStringLiteral("fans"),QStringLiteral("storage"),QStringLiteral("power"),QStringLiteral("igpu"),QStringLiteral("battery")};
            bool timedOut = false;
            for (int i=0;i<names.size();++i) {
                auto reading = results.value(i);
                timedOut |= reading.quality == telemetry::Quality::TimedOut || reading.quality == telemetry::Quality::Pending;
                snapshot.readings.append({names.at(i),reading});
            }
            // Each conversion revalidates the sensor paths. Do this once per
            // requested representation, regardless of the number of callers.
            QVariant text, values;
            for (const auto &req : requests) {
                if (timedOut) {
                    req.reply(QDBusError::Timeout, QStringLiteral("sensor acquisition incomplete"));
                    continue;
                }
                auto &result = req.numeric ? values : text;
                if (!result.isValid())
                    result = req.numeric ? QVariant::fromValue(snapshot.values()) : QVariant::fromValue(snapshot.text());
                req.reply(QDBusError::NoError, result);
            }
        }, 5000);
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
