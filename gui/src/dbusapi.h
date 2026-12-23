#pragma once
// Session-bus API of the running Centurion (tray) instance, for scripts, KDE
// Connect, Home Assistant, Stream Deck and the like:
//
//   service   com.centurion.Centurion
//   object    /com/centurion/Centurion
//   interface com.centurion.Centurion
//
//   ListScenes()            → as      saved scene names
//   ActiveScene()           → s       "" when none
//   ApplyScene(s name)                queued like a tray click; result in SceneApplied
//   ApplyKeyboardLighting(s json)     game mode RGB step; a scene write, no lighting session
//   PowerProfiles()         → as      profiles the firmware offers
//   PowerProfile()          → s
//   SetPowerProfile(s)                same path as the Home cards / tray menu
//   Sensors()               → a{ss}   the Home tab's Live rows (cpu, fans, storage, power, igpu, battery);
//                                     sysfs only; skips non-active PCI GPU hwmon (best effort)
//   SensorValues()          → a{sd}   the same as numbers, unit in the key (Home Assistant & co.):
//                                     cpu_temp_c, fanN_rpm, nvmeN_temp_c, power_<hwmon>_w, igpu_temp_c,
//                                     battery_percent, battery_power_w, battery_health_percent
//   HealthSummary()         → a{sv}   worst: the Overview's worst level (-1 no data yet, 0 ok, 1 watch,
//                                     2 attention); cards: aa{sv} of its cards (id, level and numbers, no text)
//   HealthEvents(u since)   → aa{sv}  this session's kernel events above that seq, oldest first: seq, kind, level,
//                                     title, boot_id (a repeated event is one row, under its first seq)
//   signal SceneApplied(s name, b ok)
//   signal PowerProfileChanged(s profile)
//   signal HealthEvent(s kind, s level, s title)   each new kernel fault, as the Monitor sees it
//
// Same trust as `centurion-gamemode SCENE`: any process of this user may call
// it; root work still goes through the helpers and their polkit rules.
#include <QDBusContext>
#include <QDBusError>
#include <QDBusServiceWatcher>
#include <memory>
#include <functional>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QObject>
#include <QStringList>
#include <QMap>
#include <QVariantMap>

class MainWindow;

class DbusApi : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.centurion.Centurion")
public:
    explicit DbusApi(MainWindow *win);
    /// Takes the bus name and exports the object; false (and a line on stderr) when the bus is unavailable.
    bool registerOnBus();

public Q_SLOTS:
    QStringList ListScenes();
    QString ActiveScene();
    void ApplyScene(const QString &name);
    void ApplyKeyboardLighting(const QString &request);
    QStringList PowerProfiles();
    QString PowerProfile();
    void SetPowerProfile(const QString &profile);
    QMap<QString, QString> Sensors();
    QMap<QString, double> SensorValues();
    QVariantMap HealthSummary();
    QList<QVariantMap> HealthEvents(uint sinceSeq);
    /// Emergency safe mode (centurion-safe-mode); the result arrives as SafeModeFinished.
    void SafeMode();

Q_SIGNALS:
    void SceneApplied(const QString &name, bool ok);
    void PowerProfileChanged(const QString &profile);
    void HealthEvent(const QString &kind, const QString &level, const QString &title);
    void SafeModeFinished(bool ok, const QString &log);

private:
#ifdef CENTURION_HOME_TEST
    friend struct SensorBatchTest;
#endif
    using SensorReply = std::function<void(QDBusError::ErrorType, const QVariant &)>;
    struct SensorRequest { bool numeric; SensorReply reply; QString client; };
    QList<SensorRequest> sensorRequests_;
    QDBusServiceWatcher sensorClients_;
    std::unique_ptr<QObject> sensorBatch_;
    void requestSensors(bool numeric, SensorReply reply, const QString &client = {});
    void enqueueSensors(bool numeric);
    MainWindow *win_;
};
