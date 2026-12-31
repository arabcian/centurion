#include "unlock.h"
#include "amdgputab.h"
#include "reactivelighting.h"
#include "scenepolicy.h"
#include "scenepowerd.h"
#include <QSettings>
#include <QLabel>
#include <QScreen>
#include <QApplication>
#include <cmath>
#include "operationevents.h"
#include "scenes.h"
#include "sceneicons.h"
#include "consolelog.h"
#include "cpustressbox.h"
#include "gamemodereply.h"
#include "profileverify.h"
#include "scenerules.h"
#include "sceneoutcome.h"
#include "sceneexternal.h"
#include "tuneoutcome.h"
#include "sceneplanfields.h"
#include "fwattrtab.h"
#include "hometab.h"
#include "inteltab.h"
#include "lighting.h"
#include "lightingtab.h"
#include "mainwindow.h"
#include "nvidiatab.h"
#include "optimizetab.h"
#include "platformprofile.h"
#include "driftwatch.h"
#include "diagsources.h"
#include "privileged.h"
#include "ryzentab.h"
#include "ryzenadvanced.h"
#include "sysinfo.h"
#include "trialbar.h"
#include "userhelper.h"
#include <algorithm>
#include <utility>
#include <memory>
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QFileSystemWatcher>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLockFile>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QPointer>
#include <QThreadPool>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusArgument>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QStandardPaths>
#include <QCoreApplication>
#include <QTimer>
#include <QUuid>
#include <QGuiApplication>
#include <QSessionManager>
#include <QSocketNotifier>
#include <cstring>
#include <cerrno>
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <cstdint>
#include <limits>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>
#ifdef CENTURION_LAYER_SHELL
#include <LayerShellQt/Window>
#endif

#ifdef CENTURION_HOME_TEST
namespace sysinfo { extern QString testPower; }
extern std::optional<QString> testNvidiaPci;  // hometab_test.cpp; empty = a machine without the card
#endif

namespace scenes {

QString outcomeLabel(const QString &state) {
    if (state == "started") return QCoreApplication::translate("SceneEngine", "Started");
    if (state == "running") return QCoreApplication::translate("SceneEngine", "Running");
    if (state == "recovery_held") return QCoreApplication::translate("SceneEngine","Recovery withheld");
    if (state == "not_needed") return QCoreApplication::translate("SceneEngine","Not needed");
    if (state == "verified") return QCoreApplication::translate("SceneEngine","Confirmed by readback");
    if (state == "partly_verified") return QCoreApplication::translate("SceneEngine","Partly confirmed by readback");
    if (state == "returned_ok" || state == "returned_unverified") return QCoreApplication::translate("SceneEngine", "Helper returned success; independent verification unavailable");
    if (state == "partial") return QCoreApplication::translate("SceneEngine", "Partial or skipped changes");
    if (state == "interrupted") return QCoreApplication::translate("SceneEngine", "Interrupted by game ownership");
    if (state == "compensated_unverified") return QCoreApplication::translate("SceneEngine", "Compensating actions returned success; restoration unverified");
    if (state == "partial_rollback") return QCoreApplication::translate("SceneEngine", "Partial rollback");
    if (state == "deferred_pending") return QCoreApplication::translate("SceneEngine", "Deferred step pending");
    if (state == "deferred_running") return QCoreApplication::translate("SceneEngine", "Deferred step running");
    if (state == "deferred_superseded") return QCoreApplication::translate("SceneEngine", "Deferred step superseded");
    if (state == "deferred_skipped" || state == "skipped") return QCoreApplication::translate("SceneEngine", "Skipped");
    if (state == "approval_required") return QCoreApplication::translate("SceneEngine", "Approval required");
    if (state == "deferred_failed" || state == "failed") return QCoreApplication::translate("SceneEngine", "Failed");
    if (state == "deferred_returned_unverified") return QCoreApplication::translate("SceneEngine", "Deferred step returned success; verification unavailable");
    if (state == "restoring") return QCoreApplication::translate("SceneEngine", "Restoring");
    if (state == "restore_returned_ok") return QCoreApplication::translate("SceneEngine", "Restore returned success; verification unavailable");
    if (state == "restore_failed") return QCoreApplication::translate("SceneEngine", "Restore failed");
    if (state == "soft_failure") return QCoreApplication::translate("SceneEngine", "Soft failure");
    if (state == "rejected") return QCoreApplication::translate("SceneEngine", "Rejected");
    return QCoreApplication::translate("SceneEngine", "Unknown");
}

/// The commands around a scene: "before", "after", "failure", "exit" or "restore".
static QString hookLabel(const QString &phase) {
    if (phase == "before") return QCoreApplication::translate("SceneEngine", "before");
    if (phase == "after") return QCoreApplication::translate("SceneEngine", "after success");
    if (phase == "failure") return QCoreApplication::translate("SceneEngine", "on failure");
    if (phase == "exit") return QCoreApplication::translate("SceneEngine", "on exit");
    if (phase == "restore") return QCoreApplication::translate("SceneEngine", "on restore");
    return phase;
}

QString stepLabel(const QString &step) {
    // Names without a translation elsewhere in this context: the engine's own, then centurion-gamemode's.
    [[maybe_unused]] static const char *const names[] = {
        QT_TRANSLATE_NOOP("SceneEngine", "Reactive"), QT_TRANSLATE_NOOP("SceneEngine", "Display mode"),
        QT_TRANSLATE_NOOP("SceneEngine", "Capture brightness"), QT_TRANSLATE_NOOP("SceneEngine", "Live verification"),
        QT_TRANSLATE_NOOP("SceneEngine", "Fan readback"), QT_TRANSLATE_NOOP("SceneEngine", "Display readback"),
        QT_TRANSLATE_NOOP("SceneEngine", "Brightness readback"),
        QT_TRANSLATE_NOOP("SceneEngine", "power profile"), QT_TRANSLATE_NOOP("SceneEngine", "firmware limits"),
        QT_TRANSLATE_NOOP("SceneEngine", "lighting"), QT_TRANSLATE_NOOP("SceneEngine", "keyboard light"),
        QT_TRANSLATE_NOOP("SceneEngine", "panel Over Drive"), QT_TRANSLATE_NOOP("SceneEngine", "display mode"),
        QT_TRANSLATE_NOOP("SceneEngine", "display"), QT_TRANSLATE_NOOP("SceneEngine", "display scale"),
        QT_TRANSLATE_NOOP("SceneEngine", "color profile"), QT_TRANSLATE_NOOP("SceneEngine", "command"),
        QT_TRANSLATE_NOOP("SceneEngine", "brightness"), QT_TRANSLATE_NOOP("SceneEngine", "Scene"),
        QT_TRANSLATE_NOOP("SceneEngine", "Scene options"), QT_TRANSLATE_NOOP("SceneEngine", "Scene options (window)"),
    };
    const auto split = step.indexOf(QStringLiteral(" · "));
    if (split < 0) return QCoreApplication::translate("SceneEngine", step.toUtf8().constData());
    const auto kind = step.left(split), rest = step.mid(split + 3);
    if (kind == "Hook") return QCoreApplication::translate("SceneEngine", "Command %1").arg(hookLabel(rest));
    if (kind == "Approve") return QCoreApplication::translate("SceneEngine", "Approve command %1").arg(hookLabel(rest));
    return stepLabel(kind) + QStringLiteral(" · ") + rest;
}

static constexpr qint64 MAX_FILE = 64 * 1024;

static QString configDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion");
}
QString dir() { return configDir() + QStringLiteral("/scenes"); }
static QString autoFile() { return configDir() + QStringLiteral("/scenes.json"); }
static QString sceneFile(const QString &n) { return dir() + '/' + n + QStringLiteral(".json"); }

bool validName(const QString &n) {
    // Same rule as the Ryzen/Intel profile names: it becomes a file name.
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9 _-]{0,63}\\z"));
    return re.match(n).hasMatch();
}

static QJsonObject readObject(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > MAX_FILE) return {};
    const auto bytes = f.read(MAX_FILE + 1);
    if (bytes.size() > MAX_FILE || f.error() != QFileDevice::NoError || !f.atEnd()) return {};
    return QJsonDocument::fromJson(bytes).object();
}

static bool writeObject(const QString &path, const QJsonObject &o, QString *err) {
    const auto bytes = QJsonDocument(o).toJson();
    if (bytes.size() > MAX_FILE) {
        if (err) *err = QCoreApplication::translate("SceneEngine", "Scene data exceeds the file size limit.");
        return false;
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) { if (err) *err = QCoreApplication::translate("SceneEngine", "cannot create %1").arg(QFileInfo(path).absolutePath()); return false; }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
        if (err) *err = f.errorString();
        return false;
    }
    return true;
}

static Choice choiceFrom(const QJsonValue &v) {
    const QJsonObject o = v.toObject();
    if (o.value("reset").toBool()) return {Choice::Reset, {}};
    if (const QString n = o.value("profile").toString(); !n.isEmpty()) return {Choice::Profile, n};
    return {};
}

static QJsonValue choiceTo(const Choice &c) {
    switch (c.kind) {
    case Choice::Reset: return QJsonObject{{"reset", true}};
    case Choice::Profile: return QJsonObject{{"profile", c.name}};
    case Choice::Unchanged: break;
    }
    return QJsonValue::Undefined;
}

QStringList names() {
    QStringList out;
    for (QString f : QDir(dir()).entryList({"*.json"}, QDir::Files | QDir::Readable, QDir::Name)) {
        f.chop(5);
        if (validName(f)) out << f;
    }
    return out;
}

QString coVerificationName() { return QStringLiteral("CO Verification"); }

// A file of that name from an older version stays the user's own scene.
bool builtin(const QString &name) { return name == coVerificationName() && !QFile::exists(sceneFile(name)); }

static Scene coVerification() {
    Scene s;
    s.name = coVerificationName();
    // Offsets fail at the highest boost first, with every idle state on: the preset sees to the second.
    if (const auto handler = pp::primaryHandler(); handler && handler->choices.contains(QStringLiteral("performance")))
        s.platformProfile = QStringLiteral("performance");
    if (sysinfo::isAmd()) s.tuning = {Choice::Profile, QStringLiteral("CO validation")};
    return s;
}

Before captureBefore() {
    Before out;
    out.known = true;
    out.platformProfile = pp::currentProfile(pp::primaryHandler()).value_or(QString());
    out.tuning = {Choice::Reset, {}};
    // Root-owned, world-readable; missing or without originals = nothing tuned. The helper keeps it under 8 MiB.
    QFile f(QStringLiteral("/run/centurion/tune/state.json"));
    const QJsonObject state = f.open(QIODevice::ReadOnly) && f.size() <= (8LL << 20) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    if (state.value("baseline").toArray().isEmpty()) return out;
    const QString preset = state.value("preset").toString();
    if (!preset.isEmpty() && OptimizeTab::storeFresh(preset, OptimizeTab::presetObject(preset))) out.tuning = {Choice::Profile, preset};
    else out.unnamedTuning = true;
    return out;
}

static Scene decodeScene(const QString &name, const QJsonObject &o);
std::optional<Scene> load(const QString &name) {
    if (builtin(name)) return coVerification();
    if (!validName(name) || !QFile::exists(sceneFile(name))) return std::nullopt;
    const QJsonObject o = readObject(sceneFile(name));
    if (o.isEmpty()) return std::nullopt;
    return decodeScene(name, o);
}

static Scene decodeScene(const QString &name, const QJsonObject &o) {
    Scene s;
    s.name = name;
    s.studio = o.value("studio").toObject();
    if (const QString p = o.value("platform_profile").toString(); pp::VALID_PROFILES.contains(p)) s.platformProfile = p;
    const QJsonObject fw = o.value("firmware").toObject();
    for (auto it = fw.begin(); it != fw.end(); ++it)
        if (it->isDouble()) s.firmware.insert(it.key(), it->toInt());
    s.cpu = choiceFrom(o.value("cpu_curve"));
    s.gpu = choiceFrom(o.value("gpu_curve"));
    s.tuning = choiceFrom(o.value("tuning"));
    const QJsonObject light = o.value("lighting").toObject();
    if (const int p = light.value("profile").toInt(-1); p >= 0 && p <= 6) s.lightProfile = p;
    if (const int b = light.value("brightness").toInt(-1); b >= 0 && b <= 9) s.lightBrightness = b;
    if (const QJsonValue f = o.value("fan_fullspeed"); f.isBool()) s.fanFullSpeed = f.toBool() ? 1 : 0;
    const QJsonArray ft = o.value("fan_table").toArray();
    if (ft.size() == 10) {
        QVector<int> lv;
        for (const QJsonValue &v : ft) lv << v.toInt(0);
        if (std::all_of(lv.begin(), lv.end(), [](int x) { return x >= 1 && x <= 10; })) s.fanTable = lv;
    }
    if (const QJsonValue od = o.value("panel_od"); od.isBool()) s.panelOd = od.toBool() ? 1 : 0;
    if (const int k = o.value("kbd_backlight").toInt(-1); k >= 0 && k <= 10) s.kbdLevel = k;
    if (const QJsonObject z = o.value("zone4").toObject(); !z.value("effect").toString().isEmpty()) s.zone4 = z;
    if (const double hz = o.value("display").toObject().value("refresh").toDouble(0); hz >= 20 && hz <= 1000) s.refresh = hz;
    if (const int b = o.value("display").toObject().value("brightness").toInt(-1); b >= 1 && b <= 100) s.screenBrightness = b;
    s.command = o.value("command").toString().trimmed();
    if (const QKeySequence k = QKeySequence::fromString(o.value("shortcut").toString(), QKeySequence::PortableText); !k.isEmpty())
        s.shortcut = QKeySequence(k[0]).toString(QKeySequence::PortableText);
    return s;
}

QJsonObject sceneObject(const Scene &s) {
    QJsonObject o{{"version", 1}};
    if (!s.studio.isEmpty()) o["studio"] = s.studio;
    if (!s.platformProfile.isEmpty()) o["platform_profile"] = s.platformProfile;
    if (!s.firmware.isEmpty()) {
        QJsonObject fw;
        for (auto it = s.firmware.cbegin(); it != s.firmware.cend(); ++it) fw[it.key()] = it.value();
        o["firmware"] = fw;
    }
    for (const auto &[key, c] : {std::pair{"cpu_curve", s.cpu}, {"gpu_curve", s.gpu}, {"tuning", s.tuning}})
        if (c.kind != Choice::Unchanged) o[QLatin1String(key)] = choiceTo(c);
    if (s.lightProfile >= 0 || s.lightBrightness >= 0) {
        QJsonObject light;
        if (s.lightProfile >= 0) light["profile"] = s.lightProfile;
        if (s.lightBrightness >= 0) light["brightness"] = s.lightBrightness;
        o["lighting"] = light;
    }
    if (s.fanFullSpeed >= 0) o["fan_fullspeed"] = s.fanFullSpeed == 1;
    if (s.fanTable.size() == 10) { QJsonArray a; for (int x : s.fanTable) a << x; o["fan_table"] = a; }
    if (s.panelOd >= 0) o["panel_od"] = s.panelOd == 1;
    if (s.kbdLevel >= 0) o["kbd_backlight"] = s.kbdLevel;
    if (!s.zone4.isEmpty()) o["zone4"] = s.zone4;
    if (s.refresh > 0 || s.screenBrightness > 0) {
        QJsonObject d;
        if (s.refresh > 0) d["refresh"] = s.refresh;
        if (s.screenBrightness > 0) d["brightness"] = s.screenBrightness;
        o["display"] = d;
    }
    if (!s.command.isEmpty()) o["command"] = s.command;
    if (!s.shortcut.isEmpty()) o["shortcut"] = s.shortcut;
    return o;
}
bool locked(const QString &name) {
    return validName(name) && QSettings(dir() + "/.cards.ini", QSettings::IniFormat)
        .value("locks/" + name).toBool();
}

QStringList cardOrder() {
    auto remaining = names();
    QStringList result;
    for (const auto &n : QSettings(dir() + "/.cards.ini", QSettings::IniFormat).value("order").toStringList())
        if (remaining.removeOne(n)) result << n;
    return result + remaining;
}

// Resolve locally. Never inherit code, shortcuts, presentation or automatic triggers.
QMap<QString, QJsonValue> settings(const Scene &s) {
    QMap<QString, QJsonValue> out;
    const auto all = sceneObject(s);
    for (auto it = all.constBegin(); it != all.constEnd(); ++it) {
        if (it.key() == "version") continue;
        if (it.key() == "display" || it.key() == "lighting" || it.key() == "firmware" || it.key() == "studio") {
            const auto values = it.value().toObject();
            for (auto v = values.constBegin(); v != values.constEnd(); ++v) out.insert(it.key() + QLatin1Char('/') + v.key(), v.value());
        } else out.insert(it.key(), it.value());
    }
    return out;
}

std::optional<Scene> resolve(const Scene &draft, QString *error, QMap<QString, QString> *origin) {
    struct Layered { QJsonObject values; QMap<QString, QString> from; };
    QSet<QString> path;
    QMap<QString, Layered> cache;
    QString problem;
    std::function<Layered(const Scene &)> visit = [&](const Scene &s) -> Layered {
        if (path.contains(s.name) || path.size() >= 16 || cache.size() >= 128) {
            problem = QCoreApplication::translate("SceneEngine", "Circular or oversized scene graph at %1").arg(s.name);
            return {};
        }
        if (cache.contains(s.name)) return cache.value(s.name);
        path.insert(s.name);
        Layered layered;
        QJsonObject &result = layered.values;
        auto overlay = [&](const Layered &nearer) {
            const QJsonObject &obj = nearer.values;
            // One panel choice: the nearer scene's rate replaces an inherited mode, and the other way round.
            auto drop = [&](const QString &group, const QString &key) {
                if (!result.contains(group)) return;
                auto sub = result.value(group).toObject();
                sub.remove(key);
                result.insert(group, sub);
                layered.from.remove(group + QLatin1Char('/') + key);
            };
            if (obj.value("studio").toObject().contains("mode")) drop("display", "refresh");
            else if (obj.value("display").toObject().contains("refresh")) drop("studio", "mode");
            // Firmware limits exist only in Custom: another profile chosen here ends their inheritance.
            if (const auto p = obj.value("platform_profile").toString(); !p.isEmpty() && p != "custom") {
                result.remove("firmware");
                result.remove("fan_table");
                layered.from.removeIf([](const auto &entry) { return entry.key() == "fan_table" || entry.key().startsWith("firmware/"); });
            }
            for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
                if (it.key() == "command" || it.key() == "shortcut") continue;
                if (it.key() == "display" || it.key() == "lighting" || it.key() == "firmware" || it.key() == "studio") {
                    auto sub = result.value(it.key()).toObject();
                    const auto values = it.value().toObject();
                    for (const auto &k : values.keys())
                        if (it.key() != "studio" || QStringList{"amd","effect","mode","scale","hdr","colorProfile"}.contains(k)) {
                            sub.insert(k, values.value(k));
                            const QString key = it.key() + QLatin1Char('/') + k;
                            layered.from.insert(key, nearer.from.value(key, s.name));
                        }
                    result.insert(it.key(), sub);
                } else {
                    result.insert(it.key(), it.value());
                    layered.from.insert(it.key(), nearer.from.value(it.key(), s.name));
                }
            }
        };
        const auto parent = s.studio.value("parent").toString();
        QStringList refs;
        if (!parent.isEmpty()) refs << parent;
        for (const auto &v : s.studio.value("layers").toArray()) refs << v.toString();
        for (const auto &ref : refs) {
            const auto child = load(ref);
            if (!child) { problem = QCoreApplication::translate("SceneEngine", "Missing scene: %1").arg(ref); return {}; }
            overlay(visit(*child));
            if (!problem.isEmpty()) return {};
        }
        overlay({sceneObject(s), {}});
        path.remove(s.name);
        cache.insert(s.name, layered);
        return layered;
    };
    const auto all = visit(draft);
    if (!problem.isEmpty()) { if (error) *error = problem; return std::nullopt; }
    auto result = decodeScene(draft.name, all.values);
    result.command = draft.command;
    result.shortcut = draft.shortcut;
    if (draft.studio.contains("color")) result.studio.remove("exactColor");  // it belongs to the parent's colour
    for (const auto &key : draft.studio.keys()) result.studio.insert(key, draft.studio.value(key));
    if (origin) {
        origin->clear();
        const auto set = settings(result);
        for (auto it = set.cbegin(); it != set.cend(); ++it) origin->insert(it.key(), all.from.value(it.key(), draft.name));
    }
    return result;
}

Scene trackedSubset(const Scene &resolved) {
    Scene out = resolved;
    out.studio = {};
    for (const auto key : {"icon", "color", "exactColor", "osd", "seconds"})
        if (resolved.studio.contains(QLatin1String(key))) out.studio.insert(QLatin1String(key), resolved.studio.value(QLatin1String(key)));
    return out;
}

bool trackable(const Scene &resolved) { return trackedSubset(resolved).studio == resolved.studio; }

void dropStaleLock(const QString &name) {
    if (!validName(name) || QFileInfo::exists(sceneFile(name))) return;
    QSettings(dir() + "/.cards.ini", QSettings::IniFormat).remove("locks/" + name);
}

bool save(const Scene &s, QString *err) {
    if (!validName(s.name)) { if (err) *err = QCoreApplication::translate("SceneEngine", "invalid scene name"); return false; }
    if (builtin(s.name)) { if (err) *err = QCoreApplication::translate("SceneEngine", "'%1' is a read-only scene of Centurion. Choose another name.").arg(s.name); return false; }
    dropStaleLock(s.name);
    if (locked(s.name)) { if (err) *err = QCoreApplication::translate("SceneEngine", "Unlock this scene before saving."); return false; }
    if (!resolve(s, err)) return false;
    const QString path = sceneFile(s.name);
    if (QFileInfo::exists(path) && !unlock::Manager::instance().unlocked()) {
        if (err) *err = QCoreApplication::translate("SceneEngine", "Unlock Centurion to change a saved scene.");
        return false;
    }
    return writeObject(path, withShortcutRevision(s.name, sceneObject(s)), err);
}

static QString readShortcutRevision(const QJsonObject &scene) {
    const QUuid id(scene.value("shortcut_revision").toString());
    return id.isNull() ? QString() : id.toString(QUuid::WithoutBraces);
}

QString shortcutRevision(const QString &name) {
    return validName(name) ? readShortcutRevision(readObject(sceneFile(name))) : QString();
}

QJsonObject withShortcutRevision(const QString &name, QJsonObject scene) {
    const auto old = validName(name) ? readObject(sceneFile(name)) : QJsonObject{};
    scene.remove("shortcut_revision");
    const auto key = [](const QJsonObject &o) {
        const auto sequence = QKeySequence::fromString(o.value("shortcut").toString(), QKeySequence::PortableText);
        return sequence.isEmpty() ? QKeySequence() : QKeySequence(sequence[0]);
    };
    const auto desired = key(scene);
    if (!desired.isEmpty()) {
        // The portal remembers bindings by ID. A new app-side preference needs
        // a fresh ID, while unrelated edits keep the desktop's existing binding.
        const auto revision = desired == key(old) ? readShortcutRevision(old)
                                                  : QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!revision.isEmpty()) scene.insert("shortcut_revision", revision);
    }
    return scene;
}
bool remove(const QString &name) { return validName(name) && !locked(name) && QFile::remove(sceneFile(name)); }

QString displayTool() {
    const QString p = QStandardPaths::findExecutable(QStringLiteral("centurion-display"));
    return p.isEmpty() ? QStringLiteral("/usr/bin/centurion-display") : p;
}

Auto loadAuto() {
    const QJsonObject o = readObject(autoFile());
    Auto a;
    a.enabled = o.value("auto").toBool();
    a.onAc = o.value("on_ac").toString();
    a.onBattery = o.value("on_battery").toString();
    a.paused = o.value("paused").toBool();
    a.onResume = o.value("on_resume").toBool();
    a.rulesEnabled = o.value("rules_on").toBool(a.enabled);  // files without it: the rules followed the power-source switch
    for (const auto &v : o.value("rules").toArray()) {
        if (a.rules.size() >= 32) break;
        const auto r = v.toObject();
        const auto process = r.value("process").toString().trimmed();
        const auto scene = r.value("scene").toString();
        const bool gameMode = r.value("gamemode").toBool();
        if ((gameMode || !process.isEmpty()) && process.toUtf8().size() <= 15 && !process.contains(QLatin1Char('\n')) && validName(scene))
            a.rules.append(Rule{process, scene, gameMode});
    }
    if (!validName(a.onAc)) a.onAc.clear();
    if (!validName(a.onBattery)) a.onBattery.clear();
    return a;
}

bool saveAuto(const Auto &a, QString *err) {
    QJsonArray rules;
    for (const auto &r : a.rules) rules.append(QJsonObject{{"process", r.process}, {"scene", r.scene}, {"gamemode", r.gameMode}});
    return writeObject(autoFile(), {{"auto", a.enabled}, {"on_ac", a.onAc}, {"on_battery", a.onBattery}, {"paused", a.paused}, {"on_resume", a.onResume}, {"rules_on", a.rulesEnabled}, {"rules", rules}}, err);
}

std::optional<bool> onAc(bool lenient, bool *confirmedOnline) {
#ifdef CENTURION_HOME_TEST
    const QDir dir(sysinfo::testPower);
#else
    const QDir dir(QStringLiteral("/sys/class/power_supply"));
#endif
    const auto entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name);
    return scenerules::onAc(entries, [&dir](const QString &name) {
        return pp::readText(dir.filePath(name));
    }, lenient, confirmedOnline);
}

static QString stateFile() {
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + QStringLiteral("/centurion/scene.json");
}

/// scene.json is shared with centurion-gamemode: every read-modify-write holds scene.json.lock (flock), so
/// neither side can drop the other's fields. Held for the file update only, never across a helper call.
namespace {
struct StateLock {
    int fd = -1;
    bool contended = false;
    explicit StateLock(const QString &name = QStringLiteral("scene.json.lock"), bool nonblocking = false) {
        const QString dir = QFileInfo(stateFile()).absolutePath();
        QDir().mkpath(dir);
        fd = ::open(QFile::encodeName(dir + QLatin1Char('/') + name).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return;
        int result;
        do { result = ::flock(fd, LOCK_EX | (nonblocking ? LOCK_NB : 0)); } while (result != 0 && errno == EINTR);
        if (result != 0) {
            contended = nonblocking && errno == EWOULDBLOCK;
            ::close(fd);
            fd = -1;
        }
    }
    ~StateLock() { if (fd >= 0) ::close(fd); }
    StateLock(const StateLock &) = delete;
    StateLock &operator=(const StateLock &) = delete;
};
}

QString activeScene() {
    const QString n = readObject(stateFile()).value("active").toString();
    return validName(n) ? n : QString();
}

bool activeScenePartial() { return readObject(stateFile()).value("partial").toBool(); }

QStringList windowOnly(const Scene &s) {
    QStringList out;
    for (const auto key : {"amd", "effect", "before", "after"})
        if (!s.studio.value(QLatin1String(key)).toString().isEmpty()) out << QString::fromLatin1(key);
    return out;
}

/// The recorded apply is partial only because centurion-gamemode left out windowOnly() options or the GPU slept
/// through its curve. The mark holds the generation it belongs to, so a later apply never inherits it.
static bool partialWindowOnly(const QJsonObject &state) {
    const auto mark = state.value("partial_window_only").toString();
    return !mark.isEmpty() && mark == state.value("scene_generation").toString();
}

/// Something of the scene failed or was skipped: its thermal control and workload rule must not run.
static bool partialBlocksPolicy(const QJsonObject &state) {
    return state.value("partial").toBool() && !partialWindowOnly(state);
}

static bool beginScene(const QString &id, QString &previous, const QString &expectedGeneration, QString &oldGeneration) {
    const StateLock lock;
    if (lock.fd < 0) return false;
    QJsonObject o = readObject(stateFile());
    if (!expectedGeneration.isNull()
        && (o.value("scene_generation").toString(QStringLiteral("")) != expectedGeneration
            || !o.value("game_scene").toString().isEmpty())) return false;
    oldGeneration = o.value("scene_generation").toString();
    const auto active = o.value("active").toString();
    previous = validName(active) ? active : QString();
    o["scene_generation"] = id;
    o.remove("external_pending");
    o.remove("external_result");
    o["gpu_pending"] = QJsonValue::Null;
    o["gpu_running"] = QJsonValue::Null;
    return writeObject(stateFile(), o, nullptr);
}

/// The way back of the app rule in effect, valid while `generation` is the scene in effect.
static QJsonValue ruleOwnerValue(const scenerules::Owner &owner, const QString &generation) {
    return owner.held() ? QJsonValue(QJsonObject{{"scene", owner.scene}, {"base", owner.base}, {"generation", generation}})
                        : QJsonValue(QJsonValue::Undefined);
}

static bool publishScene(const QString &id, const QString &name, bool partial, bool windowOnly, bool deferGpu,
                         const scenerules::Owner &rule) {
    const StateLock lock;
    if (lock.fd < 0) return false;
    QJsonObject o = readObject(stateFile());
    if (o.value("scene_generation").toString() != id) return false;
    o["active"] = name;
    o["partial"] = partial;
    o["partial_window_only"] = windowOnly ? QJsonValue(id) : QJsonValue(QJsonValue::Null);
    o["published"] = id;  // the generation can also belong to an apply that never finished
    o["gpu_pending"] = deferGpu ? QJsonValue(id) : QJsonValue(QJsonValue::Null);
    o.insert("rule_owner", ruleOwnerValue(rule, id));  // undefined removes it
    return writeObject(stateFile(), o, nullptr);
}

/// Both scene runners use the same transaction ID for pending and in-flight GPU work.
static bool claimGpuPending(const QString &id) {
    const StateLock lock;
    if (lock.fd < 0 || id.isEmpty()) return false;
    QJsonObject o = readObject(stateFile());
    if (o.value("scene_generation").toString() != id || o.value("gpu_pending").toString() != id) return false;
    o["gpu_pending"] = QJsonValue::Null;
    o["gpu_running"] = id;
    return writeObject(stateFile(), o, nullptr);
}

static bool finishGpuPending(const QString &id, bool partial, bool slept) {
    const StateLock lock;
    if (lock.fd < 0) return false;
    QJsonObject o = readObject(stateFile());
    if (o.value("scene_generation").toString() != id || o.value("gpu_running").toString() != id) return false;
    o["gpu_running"] = QJsonValue::Null;
    if (partial) {
        // A GPU left asleep is no fault: thermal control and rules go on, unless something else already held them back.
        o["partial_window_only"] = slept && !partialBlocksPolicy(o) ? QJsonValue(id) : QJsonValue(QJsonValue::Null);
        o["partial"] = true;
    }
    return writeObject(stateFile(), o, nullptr);
}

// A delayed lighting failure must not mark a newer (possibly game-owned)
// scene partial. Keep this update independent of the deferred GPU fields.
static bool markPublishedScenePartial(const QString &id) {
    const StateLock lock;
    if (lock.fd < 0 || id.isEmpty()) return false;
    QJsonObject o = readObject(stateFile());
    if (o.value("scene_generation").toString() != id || o.value("published").toString() != id) return false;
    o["partial"] = true;
    o["partial_window_only"] = QJsonValue::Null;
    return writeObject(stateFile(), o, nullptr);
}

/// The scene's Optimizations preset could not be applied under a running game (the helper keeps the game's
/// tuning). Remember it (null preset = restore originals) so centurion-gamemode POST applies it when the last
/// game closes. Tied to this scene's generation: a later scene switch makes the record stale.
static bool deferSceneTuning(const QString &id, const QString &preset) {
    const StateLock lock;
    if (lock.fd < 0 || id.isEmpty()) return false;
    QJsonObject o = readObject(stateFile());
    if (o.value("scene_generation").toString() != id) return false;
    o["tuning_deferred"] = QJsonObject{{"generation", id}, {"preset", preset.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(preset)}};
    return writeObject(stateFile(), o, nullptr);
}

/// /proc/<pid>/stat field 22 (start time): pid + start identify one process.
static std::optional<quint64> procStart(qint64 pid) {
    if (pid <= 1) return std::nullopt;
    QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    const QByteArray s = f.readAll();
    const int r = s.lastIndexOf(')');
    if (r < 0) return std::nullopt;
    const QList<QByteArray> fields = s.mid(r + 1).simplified().split(' ');
    if (fields.size() < 20) return std::nullopt;
    bool ok = false;
    const quint64 v = fields.at(19).toULongLong(&ok);
    return ok ? std::optional<quint64>(v) : std::nullopt;
}

/// An A/B "A" launch (boot defaults) opens no game session: centurion-gamemode records its launcher in
/// scene.json instead. Without this the game scene of an A launch looked orphaned and was left ~15 s in.
static bool abLaunchLive() {
    const QJsonObject st = readObject(stateFile());
    if (!st.value("ab_a").toBool()) return false;
    const QJsonObject o = st.value("ab_owner").toObject();
    if (!o.value("pid").isDouble() || !o.value("start").isDouble()) return true;  // untracked: only its POST ends it
    const auto start = procStart(o.value("pid").toInteger());
    return start && *start == quint64(o.value("start").toInteger());
}

int gameSessions() {
    // /run/centurion/tune/state.json is root-owned but world-readable.
    // Sessions whose launcher has exited are not counted: tune-helper ends
    // them itself at its next call (same rule as centurion_helpers::live_game_sessions).
    const QJsonObject st = readObject(QStringLiteral("/run/centurion/tune/state.json"));
    const QJsonValue ss = st.value("sessions");
    if (!ss.isArray()) return st.value("refcount").toInt() + (abLaunchLive() ? 1 : 0);
    int n = abLaunchLive() ? 1 : 0;
    for (const QJsonValue &v : ss.toArray()) {
        const QJsonObject o = v.toObject();
        if (!o.value("pid").isDouble() || !o.value("start").isDouble()) { ++n; continue; }  // untracked
        const auto start = procStart(o.value("pid").toInteger());
        if (start && *start == quint64(o.value("start").toInteger())) ++n;
    }
    return n;
}

/// centurion-gamemode has switched to a game scene and not switched back yet.
static bool gameSceneActive() {
    const QJsonValue v = readObject(stateFile()).value("game_scene");
    return v.isString() && !v.toString().isEmpty();
}

/// centurion-gamemode holds this lock while a game is starting (scene + preset).
static bool gameStarting() {
    const QString path = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
                         + QStringLiteral("/centurion/gamemode-start.lock");
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool busy = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
    if (!busy) ::flock(fd, LOCK_UN);
    ::close(fd);
    return busy;
}

static QString bootId() {
    QFile f(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
}

QString bootGuardReason() {
    const QJsonObject o = readObject(QStringLiteral("/var/lib/centurion/boot-guard.json"));
    if (o.value("tripped").toBool()) return o.value("reason").toString(QCoreApplication::translate("SceneEngine", "boot presets are paused"));
    if (o.value("advanced_trial").isObject())
        return QCoreApplication::translate("SceneEngine", "Advanced Ryzen trial pending verified rollback");
    // Same rule as centurion-boot-guard check: the previous boot died armed.
    if (o.value("state").toString() == QLatin1String("armed") && o.value("boot_id").toString() != bootId())
        return QCoreApplication::translate("SceneEngine", "the previous boot did not stay up after the presets were applied");
    return {};
}

static QString loginGuardFile() {
    return diagsrc::stateDir() + QStringLiteral("/login-guard.json");
}

QString loginGuardReason() {
    const QJsonObject o = readObject(loginGuardFile());
    if (!o.value("tripped").toBool()) return {};
    const auto reason = o.value("reason").toString();
    return reason.isEmpty() ? QCoreApplication::translate("SceneEngine", "login scenes are paused") : reason;
}

void resumeLoginGuard() {
    const auto file = loginGuardFile();
    if (!QDir().mkpath(QFileInfo(file).absolutePath())) return;
    QLockFile lock(file + QStringLiteral(".lock"));
    if (lock.tryLock()) writeObject(file, {{"state", "ok"}, {"boot_id", bootId()}}, nullptr);
}

} // namespace scenes

// ── engine ──────────────────────────────────────────────────────────────────

using namespace scenes;

// Fast cadence only while something is pending (a debounce, a deferred switch,
// a game scene); otherwise charger changes arrive as kernel uevents and the
// slow tick is just a safety net (and notices a game scene appearing).
static constexpr int POWER_POLL_MS = 3000, IDLE_POLL_MS = 20000, STABLE_READS = 2, STARTUP_DELAY_MS = 4000;
// After a wake the firmware / EC may have reset limits and the drivers need a moment: first pass after
// RESUME_DELAY_MS, then RESUME_PASSES-1 more RESUME_REPASS_MS apart (catches a late firmware override).
static constexpr int RESUME_TICK_MS = 2000, RESUME_DELAY_MS = 5000, RESUME_REPASS_MS = 30000, RESUME_PASSES = 2;
static constexpr long long RESUME_GAP_NS = 1000000000LL;  // sleeping longer than 1 s counts as a suspend
static constexpr int GAME_ORPHAN_READS = 5;  // ~15 s without a game while the game scene is still set
// Power-source debounce (by time). Going to battery waits longer: a USB-C PD hard reset or a brick that
// browns out under load drops "online" for up to a couple of seconds, and the battery scene (lower limits)
// is the one that would then be applied for nothing.
static constexpr int DEBOUNCE_TO_BATTERY_MS = 4000, DEBOUNCE_TO_AC_MS = 2000;
static constexpr int UEVENT_COALESCE_MS = 300;   // one sysfs sweep per burst of power_supply uevents
static constexpr int UNKNOWN_LENIENT_MS = 15000; // source unreadable this long: stop being strict about read errors
// Flap breaker: this many committed source changes inside the window = something is oscillating (a brick that
// collapses under the AC scene's higher limits, a loose cable). Automatic switching holds the current scene
// until the source has been quiet for FLAP_QUIET_MS, then applies the scene for wherever it settled.
static constexpr int FLAP_WINDOW_MS = 120000, FLAP_MAX_SWITCHES = 4, FLAP_QUIET_MS = 30000;
// The EC can override the platform profile a few seconds after a plug/unplug: look once more after this.
static constexpr int VERIFY_DELAY_MS = 8000;
// A scene's GPU curve profile is applied this long after the scene, in the background (equal to
// centurion-gamemode's GPU_DEFER).
static constexpr int GPU_DEFER_MS = 20000;
/// Seconds it then waits for a trial apply (30 s, and once more after a revert that failed) to end.
static constexpr int GPU_TRIAL_WAITS = 75;

/// centurion-calibrate holds the power context while it measures (/run/centurion/calibrating.json,
/// world-readable): a scene switched under it would be measured as if it were the knob under test, and
/// the root helpers refuse the writes anyway. A hold whose process is gone is no hold.
static bool calibrationHold() {
    const QJsonObject o = readObject(QStringLiteral("/run/centurion/calibrating.json"));
    const qint64 pid = o.value(QStringLiteral("pid")).toInteger(0);
    if (pid <= 0 || !QFile::exists(QStringLiteral("/proc/%1").arg(pid))) return false;
    // Same rule as centurion_helpers::calibration_hold(): with a recorded start time the pid must still
    // be that process. A hold left by a calibration that died (panic = abort skips its teardown) whose pid
    // was reused deferred every scene switch here while the root helpers no longer refused anything.
    if (!o.value(QStringLiteral("start")).isDouble()) return true;
    const auto start = procStart(pid);
    return start && *start == quint64(o.value(QStringLiteral("start")).toInteger());
}

bool scenes::profileInUse() {
    return StateLock(QStringLiteral("scene-write.lock"), true).contended || gameStarting() || calibrationHold()
           || privileged::coSearchActive();
}

SceneEngine::SceneEngine(MainWindow *win) : QObject(win), win_(win), auto_(loadAuto()) {
    // Locked while a scene runs or its GPU curve waits: what is left goes on with approved values only.
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this](bool unlocked) {
        if (!unlocked) approveSteps_ = gpuDeferApprove_ = false;
    });
    powerTimer_ = new QTimer(this);
    powerTimer_->setInterval(POWER_POLL_MS);
    connect(powerTimer_, &QTimer::timeout, this, [this] { pollPower(true); });
    clock_.start();
    policyTimer_ = new QTimer(this);
    policyTimer_->setInterval(3000);
    connect(policyTimer_, &QTimer::timeout, this, &SceneEngine::policyTick);
    for (QTimer **t : {&debounce_, &uevTimer_, &flapRelease_, &verify_, &gpuDefer_}) {
        *t = new QTimer(this);
        (*t)->setSingleShot(true);
    }
    connect(gpuDefer_, &QTimer::timeout, this, [this] {
        gpuDeferredFire();
        operations::notifyChanged();
    });
    connect(debounce_, &QTimer::timeout, this, [this] { pollPower(false); });
    connect(uevTimer_, &QTimer::timeout, this, [this] { pollPower(false); Q_EMIT powerSupplyEvent(); });
    connect(verify_, &QTimer::timeout, this, &SceneEngine::verifyPass);
    connect(flapRelease_, &QTimer::timeout, this, [this] {
        flapHold_ = false;
        flips_.clear();
        if (!auto_.enabled || auto_.paused) return;
        Q_EMIT finished(QString(), true, {tr("power source is stable again — applying the scene for it")});
        if (const auto now = onAc()) ac_ = now;
        if (ac_) applyForSource(*ac_, QStringLiteral("power source stable again"));
    });
    ac_ = onAc();
    // No automatic scenes in install.sh's PGO training run (it uses the real
    // GUI, and privileged::run is disabled there anyway).
    if (qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) return;
    // A rule's scene of an earlier run of this window (update, theme change) keeps its way back.
    {
        const auto state = readObject(stateFile());
        const auto owner = state.value("rule_owner").toObject();
        const auto scene = owner.value("scene").toString(), base = owner.value("base").toString();
        ruleSampleGeneration_ = state.value("scene_generation").toString();
        if (!ruleSampleGeneration_.isEmpty() && owner.value("generation").toString() == ruleSampleGeneration_
            && validName(scene) && validName(base) && state.value("active").toString() == scene
            && state.value("game_scene").toString().isEmpty()) {
            ruleOwner_ = {scene, base};
            ruleOwnerGeneration_ = ruleSampleGeneration_;
        }
    }
    ruleTimer_ = new QTimer(this);
    ruleTimer_->setInterval(5000);
    ruleTimer_->setTimerType(Qt::CoarseTimer);
    connect(ruleTimer_, &QTimer::timeout, this, &SceneEngine::ruleTick);
    retuneRules();
    watchUevents();
    watchSceneState();
    retunePoll();
    retuneResume();
    // Session start: bring the machine to the scene for the current source,
    // after the tabs have finished their own startup reads.
    // A theme change re-execs the app: the hardware is already in the scene's state.
    // (`ac_` may still be unknown here after a failed read: startupApply() reads it again.)
    if (auto_.enabled && !QCoreApplication::arguments().contains(QStringLiteral("--theme-restart")))
        QTimer::singleShot(STARTUP_DELAY_MS, this, &SceneEngine::startupApply);
}

// The login scene can carry a CPU/GPU curve: if one is unstable, applying it
// at every login would crash every login. A small user-level guard (like
// centurion-boot-guard for the boot presets) marks the apply as in progress and
// clears it once the session has survived LOGIN_WINDOW_MS; a login that died
// in between pauses the automatic apply until the user resumes it (Home).
// An app rule can start with the session just the same, so it arms the guard too
// when its scene writes a curve or firmware limits.
static constexpr int LOGIN_WINDOW_MS = 120000;

void SceneEngine::startupApply() {
    if (const auto source = onAc(); source && source != ac_) {
        ac_ = source;
        Q_EMIT powerSourceChanged(*ac_);
    }
    if (!auto_.enabled || auto_.paused) return;
    // A calibration scheduled for this boot holds the machine at its boot state: the login scene waits.
    if (calibrationHold()) {
        calDeferred_ = true;
        loginAfterCalibration_ = true;
        Q_EMIT finished(QString(), true, {tr("a calibration holds the machine at its boot state — the login scene is applied when it ends")});
        retunePoll();
        return;
    }
    // Source still unreadable (EC busy at login): the login scene used to be dropped for good here.
    // pollPower() runs this again at the first successful read (and polls fast until then).
    if (!ac_) { startupPending_ = true; retunePoll(); return; }
    if (!validName(*ac_ ? auto_.onAc : auto_.onBattery)) return;
    QString why;
    if (armLoginGuard(&why).isEmpty()) {
        Q_EMIT finished(QString(), false, {why.isEmpty() ? tr("automatic scene at login skipped — could not arm the login guard")
                                                         : tr("automatic scene at login skipped — %1").arg(why)});
        return;
    }
    guardIsRule_ = false;
    applyForSource(*ac_, QStringLiteral("login"));
}

/// Marks a scene apply as in progress. Returns the id of the record; empty = not armed, `why` says what paused the
/// automatic scenes (empty: the record could not be written).
QString SceneEngine::armLoginGuard(QString *why) {
    const QString file = loginGuardFile();
    const QString cur = bootId();
    const QString attempt = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (cur.isEmpty() || !QDir().mkpath(QFileInfo(file).absolutePath())) return {};
    QLockFile lock(file + QStringLiteral(".lock"));
    if (!lock.tryLock()) return {};
    QJsonObject g = readObject(file);
    // A login that was still inside its window when the machine went down
    // trips the guard -- unless that boot is known to have shut down cleanly
    // (centurion-boot-guard records it at service stop): a normal reboot or poweroff
    // soon after login is not a crash.
    const QString prevBoot = g.value("boot_id").toString();
    const bool cleanEnd = !prevBoot.isEmpty() && readObject(QStringLiteral("/var/lib/centurion/boot-guard.json"))
                                                     .value("clean_shutdown").toString() == prevBoot;
    if (!g.value("tripped").toBool() && g.value("state").toString() == QLatin1String("applying")
        && prevBoot != cur && !cleanEnd) {
        g["tripped"] = true;
        g["reason"] = QStringLiteral("the last login ended without a clean shutdown within 2 minutes of applying its scene");
        writeObject(file, g, nullptr);
    }
    if (g.value("tripped").toBool()) {
        *why = g.value("reason").toString();
        if (why->isEmpty()) *why = tr("login scenes are paused");
    }
    if (why->isEmpty()) *why = bootGuardReason();
    if (!why->isEmpty()) return {};
    if (!writeObject(file, {{"state", "applying"}, {"boot_id", cur}, {"attempt", attempt}}, nullptr)) return {};
    lock.unlock();
    guardAttempt_ = attempt;
    QTimer::singleShot(LOGIN_WINDOW_MS, this, [this, attempt] { clearLoginGuard(attempt); });
    if (!std::exchange(guardWired_, true)) {
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { clearLoginGuard(guardAttempt_); });
        // X11 session managers announce logout/shutdown here before the app is
        // killed; SIGTERM/SIGHUP end in aboutToQuit (main.cpp).
        connect(qGuiApp, &QGuiApplication::commitDataRequest, this, [this](QSessionManager &) { clearLoginGuard(guardAttempt_); });
    }
    return attempt;
}

/// The timer, a clean exit and the end of a rule may clear only the record this engine armed.
void SceneEngine::clearLoginGuard(const QString &attempt) {
    const QString file = loginGuardFile(), cur = bootId();
    QLockFile guard(file + QStringLiteral(".lock"));
    if (attempt.isEmpty() || !guard.tryLock()) return;
    const QJsonObject o = readObject(file);
    if (!o.value("tripped").toBool() && o.value("state").toString() == QLatin1String("applying")
        && o.value("boot_id").toString() == cur && o.value("attempt").toString() == attempt)
        writeObject(file, {{"state", "ok"}, {"boot_id", cur}}, nullptr);
}

bool SceneEngine::setAuto(const Auto &a, QString *err, bool applyAcBaseline) {
    if (privileged::coSearchActive()) { if (err) *err = privileged::coSearchUnavailable(); return false; }
    const bool wasOn = auto_.enabled, wasPaused = auto_.paused;
    if (!saveAuto(a, err)) return false;
    if (a.rules != auto_.rules || (a.rulesEnabled && !auto_.rulesEnabled)) ruleDeclined_.clear();  // changed rules start afresh
    auto_ = a;
    if (a.paused != wasPaused) Q_EMIT pausedChanged(a.paused);
    dropRuleSamples();
    setRuleHold(scenerules::Hold::None);
    retuneRules();
    retuneResume();
    if (a.enabled && !wasOn && ac_) applyForSource(*ac_, QStringLiteral("auto-switch enabled"));
    else if (a.enabled && applyAcBaseline && ac_.value_or(false)) applyForSource(true, QStringLiteral("automatic rule baseline"));
    return true;
}

bool SceneEngine::setPaused(bool on, QString *err) {
    if (privileged::coSearchActive()) { if (err) *err = privileged::coSearchUnavailable(); return false; }
    if (auto_.paused == on) return true;
    Auto a = auto_;
    a.paused = on;
    if (!saveAuto(a, err)) return false;
    auto_ = a;
    if (on) sourcePending_ = false;
    dropRuleSamples();
    setRuleHold(scenerules::Hold::None);
    retuneRules();
    Q_EMIT pausedChanged(on);
    Q_EMIT finished(QString(), true, {on ? tr("scenes paused — no automatic scene changes until resumed")
                                         : tr("scenes resumed")});
    // Resuming catches up with the current power source.
    if (!on && auto_.enabled && ac_ && (!ruleHolds() || !*ac_))
        applyForSource(*ac_, QStringLiteral("scenes resumed"));
    return true;
}

void SceneEngine::retuneRules() {
    if (!ruleTimer_) return;
    if (!auto_.paused && ((auto_.rulesEnabled && !auto_.rules.isEmpty()) || ruleOwner_.held())) {
        if (!ruleTimer_->isActive()) ruleTimer_->start();
    } else ruleTimer_->stop();
}

// Resolve only this user's registered client PIDs. A vanished or reused PID
// makes the sample unknown, not an empty GameMode session.
static std::optional<QSet<QString>> scanRuleGameClients(const QList<int> &pids) {
    QSet<QString> names;
    for (const int pid : pids) {
        const auto start = procStart(pid);
        const QString proc = QStringLiteral("/proc/%1").arg(pid);
        if (!start || QFileInfo(proc).ownerId() != ::getuid()) return std::nullopt;
        QFile f(proc + QStringLiteral("/comm"));
        if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
        const auto bytes = f.read(64);
        if (!bytes.endsWith('\n') || f.error() != QFileDevice::NoError || procStart(pid) != start)
            return std::nullopt;
        names.insert(QString::fromUtf8(bytes.chopped(1)));
    }
    return names;
}

void scenes::queryGameModeClients(QObject *context, std::function<void(std::optional<QSet<QString>>)> done) {
    auto msg = QDBusMessage::createMethodCall(QStringLiteral("com.feralinteractive.GameMode"),
        QStringLiteral("/com/feralinteractive/GameMode"), QStringLiteral("com.feralinteractive.GameMode"), QStringLiteral("ListGames"));
    msg.setAutoStartService(false);
    auto *watch = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(msg, 2000), context);
    QObject::connect(watch, &QDBusPendingCallWatcher::finished, context, [context = QPointer<QObject>(context), done = std::move(done)](QDBusPendingCallWatcher *finished) {
        const auto reply = finished->reply();
        finished->deleteLater();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            if (reply.errorName() == QStringLiteral("org.freedesktop.DBus.Error.ServiceUnknown") ||
                reply.errorName() == QStringLiteral("org.freedesktop.DBus.Error.NameHasNoOwner")) done(QSet<QString>{});
            else done(std::nullopt);
            return;
        }
        if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().size() != 1) { done(std::nullopt); return; }
        const auto decoded = gamemodereply::clientPids(reply);
        if (!decoded) { done(std::nullopt); return; }
        const QList<int> pids = *decoded;
        if (pids.isEmpty()) { done(QSet<QString>{}); return; }
        QThreadPool::globalInstance()->start([pids, context, done] {
            auto sample = scanRuleGameClients(pids);
            QMetaObject::invokeMethod(QCoreApplication::instance(), [context, done, sample = std::move(sample)]() mutable {
                if (context) done(std::move(sample));
            }, Qt::QueuedConnection);
        });
    });
}

void SceneEngine::requestRuleGameMode() {
    if (ruleGamePending_) return;
    ruleGamePending_ = true;
    const auto epoch = ruleObservationEpoch_;
    QElapsedTimer started; started.start();
    scenes::queryGameModeClients(this, [this, epoch, started](std::optional<QSet<QString>> sample) {
        ruleGamePending_ = false;
        if (epoch != ruleObservationEpoch_) return;
        if (started.elapsed() > 7000) sample.reset();
        ruleGameFailed_ = !sample;
        ruleGameProcesses_ = std::move(sample);
        ruleGameSample_ = started;
    });
}

static std::optional<QSet<QString>> scanRuleProcesses(bool bestEffort = false) {
    QSet<QString> processes;
    const std::unique_ptr<DIR, int (*)(DIR *)> proc(::opendir("/proc"), ::closedir);
    if (!proc) return bestEffort ? std::optional(processes) : std::nullopt;
    const int root = ::dirfd(proc.get());
    while (const dirent *entry = ::readdir(proc.get())) {
        if (entry->d_name[0] < '1' || entry->d_name[0] > '9') continue;  // only processes start with a digit
        struct stat info {};
        if (::fstatat(root, entry->d_name, &info, 0) != 0 || info.st_uid != ::getuid()) continue;
        const QByteArray name(entry->d_name);
        const int fd = ::openat(root, (name + "/comm").constData(), O_RDONLY | O_CLOEXEC);
        char bytes[64];
        ssize_t size = -1;
        if (fd >= 0) {
            do size = ::read(fd, bytes, sizeof bytes); while (size < 0 && errno == EINTR);
            ::close(fd);
        }
        if (size <= 0 || bytes[size - 1] != '\n') {
            // Gone meanwhile, or unreadable: the second makes the whole sample unknown.
            if (!bestEffort && (fd >= 0 || ::faccessat(root, name.constData(), F_OK, 0) == 0)) return std::nullopt;
            continue;
        }
        processes.insert(QString::fromUtf8(bytes, size - 1));
    }
    return processes;
}

QStringList scenes::runningRuleProcesses() {
    auto names = scanRuleProcesses(true).value_or(QSet<QString>{}).values();
    names.removeIf([](const QString &name) { return name.isEmpty() || name.toUtf8().size() > 15 || name.contains(QLatin1Char('\n')); });
    names.sort(Qt::CaseInsensitive);
    return names;
}
void SceneEngine::requestRuleProcesses() {
    if (ruleProcessPending_) return;
    ruleProcessPending_ = true;
    const auto epoch = ruleObservationEpoch_;
    QElapsedTimer started; started.start();
    QPointer<SceneEngine> self(this);
    QThreadPool::globalInstance()->start([self, epoch, started] {
        auto sample = scanRuleProcesses();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, epoch, started, sample = std::move(sample)]() mutable {
            if (!self) return;
            self->ruleProcessPending_ = false;
            if (epoch != self->ruleObservationEpoch_) return;
            if (started.elapsed() > 7000) sample.reset();
            self->ruleProcessFailed_ = !sample;
            self->ruleProcesses_ = std::move(sample);
            self->ruleProcessSample_ = started;
        }, Qt::QueuedConnection);
    });
}

void SceneEngine::dropRuleSamples() {
    ++ruleObservationEpoch_;
    ruleProcesses_.reset();
    ruleGameProcesses_.reset();
    ruleProcessFailed_ = ruleGameFailed_ = false;
    ruleReads_ = 0;
}

void SceneEngine::releaseRule() {
    ruleOwner_ = {};
    ruleOwnerGeneration_.clear();
    ruleReturnTries_ = 0;
    ruleReads_ = 0;
}

/// A rule's scene is the active one. (An owner whose scene was replaced is dropped at the next tick.)
bool SceneEngine::ruleHolds() const { return ruleOwner_.held() && active() == ruleOwner_.scene; }

/// Keeps the way back in scene.json up to date when it changed without an apply of ours.
void SceneEngine::storeRuleOwner() {
    const StateLock lock;
    if (lock.fd < 0) return;
    QJsonObject o = readObject(stateFile());
    if (ruleOwner_.held() ? o.value("active").toString() != ruleOwner_.scene : !o.contains("rule_owner")) return;
    ruleOwnerGeneration_ = o.value("scene_generation").toString();
    o.insert("rule_owner", ruleOwnerValue(ruleOwner_, ruleOwnerGeneration_));
    writeObject(stateFile(), o, nullptr);
}

SceneEngine::RuleStatus SceneEngine::ruleStatus() const {
    using scenerules::Hold;
    RuleStatus s{ruleHold_, ruleHoldScene_, {}, ruleHoldDetail_};
    s.active = ruleOwner_.held() && seenActive_ == ruleOwner_.scene;
    if (s.active) { s.scene = ruleOwner_.scene; s.base = ruleOwner_.base; }
    // Known without waiting for the next tick, or while the timer is stopped.
    if (auto_.paused) s.hold = Hold::Paused;
    else if (!s.active && !auto_.rulesEnabled) s.hold = Hold::Off;
    else if (!s.active && ac_ && !*ac_) s.hold = Hold::Battery;
    return s;
}

QString SceneEngine::ruleStatusText() const {
    using scenerules::Hold;
    const auto s = ruleStatus();
    switch (s.hold) {
    case Hold::None: break;
    case Hold::Off: return tr("Rules are off");
    case Hold::Paused: return tr("Scenes are paused");
    case Hold::Battery: return tr("Waiting for AC power");
    case Hold::PowerUnknown: return tr("Waiting for a stable power source");
    case Hold::Busy: break;  // shorter than a look at the page
    case Hold::Startup: return tr("Waiting for the login scene to prove stable");
    case Hold::Calibration: return tr("Waiting for the calibration to end");
    case Hold::GameLaunch: return tr("Game Launch manages the scene of this game");
    case Hold::CrashGuard: return tr("Held after a crash · resume on Overview");
    case Hold::Cooling: return tr("Waiting for the machine to cool down");
    case Hold::Workload: return tr("Waiting for the high load scene to end");
    case Hold::NoScene: return tr("Apply a scene first, so there is one to return to");
    case Hold::ByHand: return tr("You chose another scene · the rule waits until the app closes");
    case Hold::Unusable: return tr("%1 cannot be applied: %2").arg(s.scene, s.detail);
    case Hold::Failed: return tr("%1 could not be applied · see Execution Log").arg(s.scene);
    }
    return s.active ? tr("Rule active: %1 · returns to %2").arg(s.scene, s.base) : tr("Watching · no rule matches");
}

void SceneEngine::setRuleHold(scenerules::Hold why, const QString &scene, const QString &detail) {
    ruleHold_ = why;
    ruleHoldScene_ = scene;
    ruleHoldDetail_ = detail;
    if (const auto now = ruleStatus(); now != ruleShown_) {
        ruleShown_ = now;
        Q_EMIT ruleStatusChanged();
    }
}

/// What keeps the rules from acting. Memory first: on battery with no rule in effect a tick reads no file.
scenerules::Hold SceneEngine::ruleBlocked() const {
    using scenerules::Hold;
    const bool held = ruleOwner_.held();
    if (auto_.paused) return Hold::Paused;
    if (!held && !auto_.rulesEnabled) return Hold::Off;
    if (!ac_ || flapHold_ || candidate_) return Hold::PowerUnknown;
    if (!held && !*ac_) return Hold::Battery;
    if (startupPending_) return Hold::Startup;
    if (loginAfterCalibration_) return Hold::Calibration;
    if (!workloadBase_.isEmpty()) return Hold::Workload;
    if (operationActive() || !pending_.isEmpty() || privileged::coSearchActive()) return Hold::Busy;
    if (calibrationHold()) return Hold::Calibration;
    if (gameSessions() > 0 || gameStarting() || gameSceneActive()) return Hold::GameLaunch;
    if (!bootGuardReason().isEmpty() || !loginGuardReason().isEmpty()) return Hold::CrashGuard;
    // The login scene is still inside its window. A rule's own record does not hold back its return, and one left
    // by a crashed boot is judged when the next record is armed. A window that was killed cannot clear its record.
    const auto guard = readObject(loginGuardFile());
    if (guard.value("state").toString() == QLatin1String("applying") && guard.value("boot_id").toString() == bootId()
        && !(guardIsRule_ && guard.value("attempt").toString() == guardAttempt_) && clock_.elapsed() < LOGIN_WINDOW_MS)
        return Hold::Startup;
    const auto source = onAc();
    if (!source || *source != *ac_) return Hold::PowerUnknown;
    return Hold::None;
}

void SceneEngine::ruleTick() {
    using scenerules::Do, scenerules::Hold;
    if (const auto why = ruleBlocked(); why != Hold::None) {
        if (why == Hold::GameLaunch) ruleAfterGame_ = true;
        // What matched before a long pause says nothing about now; a running apply is no pause.
        if (why == Hold::Off || why == Hold::Paused || why == Hold::Battery) ruleCandidate_.clear();
        dropRuleSamples();
        setRuleHold(why);
        return;
    }
    const auto state = readObject(stateFile());
    const QString generation = state.value("scene_generation").toString();
    const QString recorded = state.value("active").toString(), active = validName(recorded) ? recorded : QString();
    const bool afterGame = std::exchange(ruleAfterGame_, false);
    if (generation != ruleSampleGeneration_) {
        // Another apply since the last tick: ours, the game launcher's, or somebody's choice.
        ruleSampleGeneration_ = generation;
        dropRuleSamples();
        const bool own = transactionId_ == generation && (autoApply_ || trigger_.startsWith(QLatin1String("co-search")));
        if (ruleOwner_.held() && active == ruleOwner_.scene) {
            if (ruleOwnerGeneration_ != generation) storeRuleOwner();
        } else {
            if (!own && !afterGame) {
                ruleDeclined_ = ruleOwner_.held() ? ruleOwner_.scene : ruleCandidate_;
                ruleDeclinedWhy_ = Hold::ByHand;
            }
            releaseRule();
        }
    }
    QString target;
    const bool on = auto_.rulesEnabled && !auto_.rules.isEmpty();
    const bool needProcess = on && std::any_of(auto_.rules.cbegin(), auto_.rules.cend(), [](const Rule &r) { return !r.gameMode; });
    const bool needGame = on && std::any_of(auto_.rules.cbegin(), auto_.rules.cend(), [](const Rule &r) { return r.gameMode; });
    const auto observe = [&] {
        if (needProcess && !ruleProcesses_) requestRuleProcesses();
        if (needGame && !ruleGameProcesses_) requestRuleGameMode();
    };
    if (on) {
        if (ruleProcessSample_.isValid() && ruleProcessSample_.elapsed() > 7000) ruleProcesses_.reset();
        if (ruleGameSample_.isValid() && ruleGameSample_.elapsed() > 7000) ruleGameProcesses_.reset();
        // Start independent observations together; a missing GameMode sample
        // cannot veto an already established higher-priority process match.
        observe();
        const auto decision = scenerules::decide(auto_.rules, ruleProcesses_, ruleGameProcesses_);
        if (!decision.known) {
            // An unknown higher-priority rule might match. Do not fall
            // through to a lower-priority rule or return.
            if (decision.blockedByGame ? ruleGameFailed_ : ruleProcessFailed_) ruleReads_ = 0;
            return;
        }
        target = decision.scene;
        // Consume observations at most once per decision; late completions
        // from this round must not become a second sample in the next round.
        ++ruleObservationEpoch_;
        ruleProcesses_.reset(); ruleGameProcesses_.reset();
        ruleProcessFailed_ = ruleGameFailed_ = false;
    }
    if (!ruleDecisionSample_.isValid() || ruleDecisionSample_.elapsed() > 20000) ruleReads_ = 0;
    ruleDecisionSample_.start();
    if (target != ruleCandidate_) { ruleCandidate_ = target; ruleReads_ = 1; }
    else if (ruleReads_ < 3) ++ruleReads_;
    if (!on) ruleReads_ = 3;  // switched off by hand: nothing to confirm
    if (ruleReads_ >= 2 && target != ruleDeclined_) ruleDeclined_.clear();

    const auto move = scenerules::next(ruleOwner_, {active, target, auto_.onAc, ruleDeclined_, *ac_});
    if (move.what == Do::Forget) {
        releaseRule();
        storeRuleOwner();
        setRuleHold(Hold::None);
        retuneRules();
        return;
    }
    if (move.what == Do::Nothing) {
        setRuleHold(move.why == Hold::ByHand ? ruleDeclinedWhy_ : move.why, move.scene);
        retuneRules();
        return;
    }
    // Two equal decisions in a row start a rule, three end it. The next look starts now instead of at the next tick.
    if (ruleReads_ < (move.what == Do::Return ? 3 : 2)) { observe(); return; }

    const auto usable = [](const QString &name, QString *problem) {
        const auto draft = load(name);
        if (!draft) { *problem = tr("the scene no longer exists"); return std::optional<Scene>(); }
        return resolve(*draft, problem);
    };
    const bool restore = move.what == Do::Return;
    QString scene = move.scene, base = move.base, problem;
    auto next = usable(scene, &problem);
    if (restore && !next) {  // the scene before the rule is gone: the AC scene is the nearest thing to it
        scene = auto_.onAc;
        next = scene.isEmpty() || scene == ruleOwner_.scene ? std::nullopt : usable(scene, &problem);
        if (!next) {
            const QString lost = ruleOwner_.base;
            releaseRule();
            storeRuleOwner();
            setRuleHold(Hold::None);
            retuneRules();
            Q_EMIT finished(QString(), false, {tr("The app rule ended, but scene '%1' is missing or unusable and there is no AC scene. '%2' stays active.").arg(lost, active)});
            return;
        }
    }
    if (!next) { setRuleHold(Hold::Unusable, scene, problem); return; }
    if (!restore) {
        QString ignored;
        if (!usable(base, &ignored)) base = auto_.onAc;
        if (base.isEmpty() || !usable(base, &ignored)) { setRuleHold(Hold::NoScene, scene); return; }
    }
    if (win_ && win_->ryzen() && win_->ryzen()->trialActive()) {
        setRuleHold(Hold::Unusable, scene, tr("a CPU trial is running"));
        return;
    }
    // Temperature control lowered the power profile: do not raise it again before it has let go (as a workload return).
    // It acts on AC power only, and gives up when somebody else changed the profile.
    if (*ac_ && !adaptiveProfile_.isEmpty() && pp::currentProfile(pp::primaryHandler()) == adaptiveProfile_
        && scenepolicy::profileRank(next->platformProfile) > scenepolicy::profileRank(adaptiveProfile_)) {
        setRuleHold(Hold::Cooling, scene);
        return;
    }
    if (restore && ruleReturnTries_ > 0) {
        if (ruleReturnTries_ >= 3) {
            const QString kept = ruleOwner_.scene;
            releaseRule();
            storeRuleOwner();
            setRuleHold(Hold::None);
            retuneRules();
            Q_EMIT finished(QString(), false, {tr("The app rule ended, but scene '%1' could not be applied. Apply it by hand; '%2' stays recorded as active.").arg(scene, kept)});
            return;
        }
        if (!ruleReturnDelay_.hasExpired(60000)) { setRuleHold(Hold::Failed, scene); return; }
    }
    startRule(scene, base, restore, generation);
    retuneRules();
}

/// One transaction of the rules, bound to the generation it was decided on. It never approves new privileged values.
bool SceneEngine::startRule(const QString &name, const QString &base, bool restore, const QString &generation) {
    const auto draft = load(name);
    const auto scene = draft ? resolve(*draft) : std::nullopt;
    if (!scene) return false;
    // An unstable curve in the scene of an app that starts with the session must not crash every login.
    QString armed;
    if (!restore && (scene->cpu.kind == Choice::Profile || scene->gpu.kind == Choice::Profile || !scene->firmware.isEmpty())) {
        QString why;
        armed = armLoginGuard(&why);
        if (armed.isEmpty()) {
            if (why.isEmpty()) setRuleHold(scenerules::Hold::Unusable, name, tr("the crash guard could not be armed"));
            else setRuleHold(scenerules::Hold::CrashGuard, name);
            return false;
        }
        guardIsRule_ = true;
    }
    rulePending_ = true;
    rulePendingRestore_ = restore;
    rulePendingBase_ = base;
    nextAuto_ = true;
    applyExpect_ = pp::currentProfile(pp::primaryHandler()).value_or(QString());  // re-checked under the helper's lock
    // No generation yet (new session): an empty, not a null, expectation.
    applyScene(name, restore ? scenepolicy::ruleReturnTrigger() : QStringLiteral("automatic process rule"),
               generation.isNull() ? QStringLiteral("") : generation);
    applyExpect_.clear();
    if (busy_) return true;
    // Refused before it started (another writer, a newer scene): the next tick looks again.
    rulePending_ = false;
    clearLoginGuard(armed);
    return false;
}

/// Runs the suspend detector only while "reapply after resume" is on (and automatic scenes are enabled),
/// so nothing wakes up for it otherwise.
void SceneEngine::retuneResume() {
    const bool want = auto_.enabled && auto_.onResume && !qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN");
    if (!want) {
        if (resumeTick_) resumeTick_->stop();
        if (resumeNotifier_) resumeNotifier_->setEnabled(false);
        if (resumePass_) resumePass_->stop();
        resumePassesLeft_ = 0;
        return;
    }
    if (!resumeTick_) {
        resumeTick_ = new QTimer(this);
        resumeTick_->setTimerType(Qt::CoarseTimer);
        resumeTick_->setInterval(RESUME_TICK_MS);
        connect(resumeTick_, &QTimer::timeout, this, &SceneEngine::resumeTick);
        resumePass_ = new QTimer(this);
        resumePass_->setSingleShot(true);
        connect(resumePass_, &QTimer::timeout, this, &SceneEngine::resumePass);
        // A resume sets the wall clock (the sleep time is added to it), and a CLOCK_REALTIME timerfd armed
        // with TFD_TIMER_CANCEL_ON_SET becomes readable when that happens: the detector then costs nothing
        // while the machine is awake, where the tick woke the tray app every 2 s for its whole life. An NTP
        // step or `date -s` raises it too; resumeTick() tells them apart by the BOOTTIME offset as before.
        resumeFd_ = ::timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
        if (resumeFd_ >= 0 && !armResumeFd()) { ::close(resumeFd_); resumeFd_ = -1; }
        if (resumeFd_ >= 0) {
            resumeNotifier_ = new QSocketNotifier(resumeFd_, QSocketNotifier::Read, this);
            resumeNotifier_->setEnabled(false);
            connect(resumeNotifier_, &QSocketNotifier::activated, this, [this] {
                std::uint64_t ticks = 0;
                [[maybe_unused]] const auto n = ::read(resumeFd_, &ticks, sizeof ticks);  // ECANCELED: the clock was set
                armResumeFd();  // one notification per arming
                resumeTick();
            });
            connect(this, &QObject::destroyed, [fd = resumeFd_] { ::close(fd); });
        }
    }
    if (resumeNotifier_) {
        if (!resumeNotifier_->isEnabled()) {
            bootOffsetNs_ = sysinfo::suspendOffsetNs();
            armResumeFd();
            resumeNotifier_->setEnabled(true);
        }
        return;  // pollPower()'s slow tick doubles as the safety net
    }
    if (!resumeTick_->isActive()) {
        bootOffsetNs_ = sysinfo::suspendOffsetNs();
        resumeTick_->start();
    }
}

/// (Re)arms the wall-clock-set notification: an absolute timer at the end of time, only its cancellation matters.
bool SceneEngine::armResumeFd() {
    if (resumeFd_ < 0) return false;
    itimerspec its{};
    its.it_value.tv_sec = std::numeric_limits<time_t>::max();
    if (::timerfd_settime(resumeFd_, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its, nullptr) == 0) return true;
    its.it_value.tv_sec = std::numeric_limits<std::int32_t>::max();  // kernels that reject the 64-bit maximum
    return ::timerfd_settime(resumeFd_, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its, nullptr) == 0;
}

// CLOCK_BOOTTIME keeps counting in suspend, CLOCK_MONOTONIC does not: their difference jumps by the sleep time.
void SceneEngine::resumeTick() {
    const long long off = sysinfo::suspendOffsetNs();
    if (off < 0) return;  // keep the last reliable baseline
    const bool woke = bootOffsetNs_ >= 0 && off - bootOffsetNs_ > RESUME_GAP_NS;
    bootOffsetNs_ = off;
    if (!woke) return;
    resumePassesLeft_ = RESUME_PASSES;  // a new suspend restarts the sequence
    resumePass_->start(RESUME_DELAY_MS);
}

void SceneEngine::resumePass() {
    if (!auto_.enabled || !auto_.onResume || resumePassesLeft_ <= 0) { resumePassesLeft_ = 0; return; }
    --resumePassesLeft_;
    // The charger may have been (un)plugged while asleep; take the fresh state, applyForSource honours
    // pause, a running game (deferred) and a scene already being applied (queued).
    if (const auto now = onAc()) {
        if (!ac_ || *now != *ac_) { ac_ = now; candidate_.reset(); debounce_->stop(); Q_EMIT powerSourceChanged(*ac_); }
    }
    // A rule's scene is what sleep may have reset: apply that one again, and keep its way back.
    if (ac_.value_or(false) && ruleHolds()) {
        if (ruleBlocked() == scenerules::Hold::None)
            startRule(ruleOwner_.scene, ruleOwner_.base, false, readObject(stateFile()).value("scene_generation").toString());
    } else if (ac_) applyForSource(*ac_, QStringLiteral("resume from sleep"));
    if (resumePassesLeft_ > 0) resumePass_->start(RESUME_REPASS_MS);
}

void SceneEngine::retunePoll() {
    const bool busy = startupPending_ || candidate_ || deferred_ || calDeferred_ || sawGameScene_ || gameGoneReads_ > 0 || uevFd_ < 0 || sourcePending_;
    const int want = busy ? POWER_POLL_MS : IDLE_POLL_MS;
    powerTimer_->setTimerType(busy ? Qt::CoarseTimer : Qt::VeryCoarseTimer);
    if (powerTimer_->interval() != want || !powerTimer_->isActive()) powerTimer_->start(want);
}

/// Kernel uevents (NETLINK_KOBJECT_UEVENT, group 1 — readable without
/// privileges): a charger plug/unplug wakes us at once instead of a 3 s poll.
void SceneEngine::watchUevents() {
    const int fd = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    if (fd < 0) return;
    sockaddr_nl sa{};
    sa.nl_family = AF_NETLINK;
    sa.nl_groups = 1;
    if (::bind(fd, reinterpret_cast<sockaddr *>(&sa), sizeof sa) != 0) { ::close(fd); return; }
    uevFd_ = fd;
    auto *n = new QSocketNotifier(fd, QSocketNotifier::Read, this);
    connect(n, &QSocketNotifier::activated, this, [this, fd] {
        static constexpr char KEY[] = "SUBSYSTEM=power_supply";
        char buf[8192];
        bool power = false;
        for (;;) {
            const ssize_t len = ::recv(fd, buf, sizeof buf, 0);
            if (len > 0) { power |= ::memmem(buf, size_t(len), KEY, sizeof KEY - 1) != nullptr; continue; }
            if (len < 0 && errno == EINTR) continue;
            // ENOBUFS: the socket overflowed (a uevent storm at resume / dock) and events were dropped --
            // possibly the power_supply one. Re-read the source instead of missing a plug/unplug.
            if (len < 0 && errno == ENOBUFS) { power = true; continue; }
            break;  // EAGAIN: drained
        }
        if (!power) return;
        // Coalesced: a plug/unplug (and every battery % change) sends several events within a few ms;
        // each used to be a full sysfs sweep on the GUI thread, i.e. more ACPI/EC calls while the EC is busy.
        if (!uevTimer_->isActive()) uevTimer_->start(UEVENT_COALESCE_MS);
    });
    connect(this, &QObject::destroyed, [fd] { ::close(fd); });
}

// centurion-gamemode (PRE / POST / SCENE) switches scenes without the GUI: it only rewrites scene.json. Nothing
// told the GUI, so the Scenes tab, the tray tooltip and the notifications stayed on the old scene until
// something else refreshed them (e.g. toggling "Switch scenes with the power source"). Watch the state
// directory (the file is replaced by rename, so the file itself would lose the watch) and report changes.
void SceneEngine::watchSceneState() {
    const QString dir = QFileInfo(stateFile()).absolutePath();
    QDir().mkpath(dir);
    seenActive_ = activeScene();
    seenPartial_ = activeScenePartial();
    seenExternalResult_ = readObject(stateFile()).value("external_result").toObject().value("receipt").toString();
    adoptScene();  // the scene of an earlier run of this window (restart, theme change)
    stateTimer_ = new QTimer(this);
    stateTimer_->setSingleShot(true);
    connect(stateTimer_, &QTimer::timeout, this, &SceneEngine::externalStateChanged);
    stateWatch_ = new QFileSystemWatcher(this);
    stateWatch_->addPath(dir);
    connect(stateWatch_, &QFileSystemWatcher::directoryChanged, this, [this] { stateTimer_->start(150); });
}

// The recorded scene was applied without a failed step, but not by this engine (centurion-gamemode, or an earlier run
// of the window): its thermal control, workload rule and exit hook continue here. Nothing is written and no hook runs.
void SceneEngine::adoptScene() {
    const auto state = readObject(stateFile());
    const auto generation = state.value("scene_generation").toString();
    const bool completed = state.value("published").toString() == generation
        || state.value("external_result").toObject().value("generation").toString() == generation;
    if (generation.isEmpty() || !completed || partialBlocksPolicy(state) || !state.value("external_pending").toString().isEmpty()
        || !state.value("game_scene").toString().isEmpty()) return;
    const auto draft = load(state.value("active").toString());
    const auto scene = draft ? resolve(*draft) : std::nullopt;
    if (!scene) return;
    current_ = scene->name;
    policy_ = activeStudio_ = scene->studio;
    baseProfile_ = scene->platformProfile;
    workloadTarget_ = policy_.value("workload").toString();
    activeGeneration_ = stackGeneration_ = generation;
    if (policy_.value("adaptive").toBool() || !workloadTarget_.isEmpty()) policyTimer_->start();
}

static void sceneToast(const QString &, const QJsonObject &, bool);
void SceneEngine::externalStateChanged() {
    if (busy_) return;  // finish() schedules a fresh read even when our own apply published successfully
    const auto state = readObject(stateFile());
    const QString active = state.value("active").toString();
    const QString now = validName(active) ? active : QString();
    const bool partial = state.value("partial").toBool();
    const bool sameScene = now == seenActive_;
    const bool changedPartial = partial != seenPartial_;
    seenActive_ = now;
    seenPartial_ = partial;
    if (state.contains("scene_generation") && state.value("scene_generation").toString() != activeGeneration_) {
        policyTimer_->stop();
        activeStudio_ = {};
        activeGeneration_.clear();
        workloadBase_.clear();
        adaptiveProfile_.clear();
        stack_.clear();
        adoptScene();
        // External OSD is emitted on the terminal receipt below, never on the
        // intermediate game ownership publication.
    }
    const bool game = !now.isEmpty() && !state.value("game_scene").toString().isEmpty();
    if (!sameScene) Q_EMIT activeSceneChanged(now, game);
    else if (changedPartial) Q_EMIT activeScenePartialChanged();
    const auto result = state.value("external_result").toObject();
    const auto receipt = result.value("receipt").toString();
    const auto notice = sceneexternal::notice(state, seenExternalResult_, !now.isEmpty(), sameScene, changedPartial);
    if (notice == sceneexternal::Notice::TerminalReceipt) {
        seenExternalResult_ = receipt;
        if (auto scene = load(now)) sceneToast(now, scene->studio, result.value("ok").toBool());
        Q_EMIT externalSceneFinished(now, game, result.value("ok").toBool(), result.value("detail").toString());
    } else if (notice == sceneexternal::Notice::LegacyChange) {
        // Compatibility with older external scene writers.
        if (auto scene = load(now)) sceneToast(now, scene->studio, !partial);
        Q_EMIT externalSceneFinished(now, game, !partial, {});
    }
}

void SceneEngine::pollPower(bool timerTick) {
    struct Retune { SceneEngine *e; ~Retune() { e->retunePoll(); } } retune{this};
    // The game-end bookkeeping counts reads as "seconds" (STABLE_READS, GAME_ORPHAN_READS): only the
    // poll timer may advance it, not a burst of uevents.
    if (timerTick) checkGameEnd();
    if (timerTick && calDeferred_ && !calibrationHold()) {
        calDeferred_ = false;
        if (std::exchange(loginAfterCalibration_, false)) {
            startupApply();
        } else if (auto_.enabled && !auto_.paused && ac_) {
            Q_EMIT finished(QString(), true, {tr("calibration finished — applying the scene for the power source")});
            applyForSource(*ac_, QStringLiteral("calibration finished"));
        }
    }
    // Safety net for the event-driven suspend detector, on a tick that runs anyway.
    if (timerTick && resumeNotifier_ && resumeNotifier_->isEnabled()) resumeTick();
    auto now = onAc();
    if (!now) {
        // Unreadable (EC busy) or no supplies: keep the last known source. If it stays unreadable for a long
        // time the attribute is probably broken for good -- then read errors count as "offline" again.
        if (sourcePending_) { candidate_.reset(); debounce_->stop(); return; }
        if (!unknownClock_.isValid()) unknownClock_.start();
        else if (unknownClock_.elapsed() > UNKNOWN_LENIENT_MS) now = onAc(true);
        if (!now) return;
    } else {
        unknownClock_.invalidate();
    }
    if (!ac_) {
        ac_ = now;
        Q_EMIT powerSourceChanged(*ac_);
        if (std::exchange(startupPending_, false)) startupApply();
        return;
    }
    if (*now == *ac_ && !sourcePending_) { candidate_.reset(); debounce_->stop(); return; }
    // Debounce by time: the new state must hold continuously for `need` ms.
    const int need = *now ? DEBOUNCE_TO_AC_MS : DEBOUNCE_TO_BATTERY_MS;
    if (candidate_ != now) { candidate_ = now; candidateClock_.start(); debounce_->start(need); return; }
    if (const qint64 el = candidateClock_.elapsed(); el < need) {
        if (!debounce_->isActive()) debounce_->start(int(need - el));
        return;
    }
    candidate_.reset();
    debounce_->stop();
    if (*now == *ac_) { catchUpSource(); return; }
    if (!privileged::coSearchActive() && !orphanPruneActive_ && !busy_) sourcePending_ = false;
    commitPowerChange(*now);
}

bool SceneEngine::cpuTrialActive() const { return win_ && win_->ryzen() && win_->ryzen()->trialActive(); }

// A source change blocked by a CO search, a CPU trial or a game-scene recovery: once the block is gone, read the source
// again and apply its scene once (applyForSource keeps pause, a running game and a queued manual pick).
void SceneEngine::catchUpSource() {
    if (!sourcePending_ || privileged::coSearchActive() || orphanPruneActive_ || busy_ || cpuTrialActive()) return;
    if (!auto_.enabled || auto_.paused) { sourcePending_ = false; return; }
    // Only the normal poll/debounce path may complete the catch-up.
    const auto now = onAc();
    if (!now || now != ac_ || !candidateClock_.isValid()
        || candidateClock_.elapsed() < (*now ? DEBOUNCE_TO_AC_MS : DEBOUNCE_TO_BATTERY_MS)) return;
    sourcePending_ = false;
    applyForSource(*now, QStringLiteral("power source changed while blocked"));
}

void SceneEngine::runQueued() {
    if (pending_.isEmpty()) return;
    const QString n = std::exchange(pending_, QString());
    const auto trigger = std::exchange(pendingTrigger_, QString());
    if (!std::exchange(pendingAuto_, false)) apply(n, trigger);
    else if (auto_.enabled && !auto_.paused && ac_) applyForSource(*ac_, QStringLiteral("queued power source change"));
}

void SceneEngine::commitPowerChange(bool onAc) {
    ac_ = onAc;
    Q_EMIT powerSourceChanged(onAc);
    if (!auto_.enabled) return;
    // Paused: nothing is switched, so there is nothing to hold or to report either
    // (the flap breaker used to announce "staying on the battery scene" while paused).
    if (auto_.paused) { deferred_ = false; return; }
    // Flap breaker. A scene switch changes the machine's power draw (limits, profile, dGPU), and on a marginal
    // brick/PD contract that can itself drop the source again -> battery scene -> source back -> AC scene -> ...
    const qint64 t = clock_.elapsed();
    flips_.append(t);
    while (!flips_.isEmpty() && t - flips_.first() > FLAP_WINDOW_MS) flips_.removeFirst();
    if (flapHold_ || flips_.size() >= FLAP_MAX_SWITCHES) {
        const bool first = !flapHold_;
        flapHold_ = true;
        flapRelease_->start(FLAP_QUIET_MS);  // restarts at every change: needs a quiet half minute
        if (first) {
            Q_EMIT finished(QString(), false, {tr("power source switched %1 times in 2 minutes — staying on the battery scene until it is stable "
                                                               "(check the charger and cable; a charger weaker than the AC scene's power limits can do this)").arg(flips_.size())});
            // Hold on the conservative side: the battery scene's limits are the ones a marginal charger can sustain,
            // and the machine must not sit in the AC scene while the source is actually the battery.
            if (activeScene() != auto_.onBattery) applyForSource(false, QStringLiteral("power source flapping"));
        }
        return;
    }
    applyForSource(onAc);
}

// After a game: centurion-gamemode's last POST returns to the right scene itself.
// Two cases were left hanging before and are handled here:
//  * no game scene configured: a power-source change during the game was
//    deferred and then never applied;
//  * the launcher died without POST: the game scene (and, until tune-helper's
//    next call, the game tuning) stayed active indefinitely.
void SceneEngine::checkGameEnd() {
    if (privileged::coSearchActive()) return;
    const auto state = readObject(stateFile());
    const bool sceneOn = !state.value("game_scene").toString().isEmpty();
    const auto generation = state.value("scene_generation").toString();
    const auto queued = state.value("tuning_deferred").toObject().value("generation").toString();
    if (!sceneOn && !generation.isEmpty() && queued == generation && !busy_ && !orphanPruneActive_
        && !gameStarting() && gameSessions() == 0) {
        recoverGameScene(generation, false);
    }
    if (sceneOn) sawGameScene_ = true;
    if (!deferred_ && !sceneOn) { gameGoneReads_ = 0; sawGameScene_ = false; return; }
    if (busy_ || orphanPruneActive_ || gameSessions() > 0 || gameStarting()) { gameGoneReads_ = 0; return; }
    ++gameGoneReads_;
    if (!sceneOn) {
        if (sawGameScene_) {  // POST left the game scene and applied the right one itself
            deferred_ = sawGameScene_ = false;
            gameGoneReads_ = 0;
            return;
        }
        // No game scene: nobody else will apply the deferred switch.
        if (gameGoneReads_ < STABLE_READS) return;
        gameGoneReads_ = 0;
        deferred_ = false;
        if (auto_.enabled && ac_) applyForSource(*ac_, QStringLiteral("game ended"), deferredGeneration_);
        return;
    }
    // Give the normal POST hook time to finish before recovering an orphaned session.
    if (gameGoneReads_ < GAME_ORPHAN_READS) return;
    gameGoneReads_ = 0;
    if (!generation.isEmpty()) recoverGameScene(generation, true);
}

void SceneEngine::recoverGameScene(const QString &generation, bool orphan) {
    const auto operation = orphan ? QStringLiteral("RECOVER-GAME-SCENE") : QStringLiteral("RETRY-SCENE-TUNING");
    const auto key = operation + generation;
    if (recoveryKey_ != key) {
        recoveryKey_ = key;
        recoveryAttempts_ = 0;
    }
    if (recoveryAttempts_ >= 3 || (recoveryDelay_.isValid() && !recoveryDelay_.hasExpired(5000))) return;
    ++recoveryAttempts_;
    orphanPruneActive_ = true;
    operations::notifyChanged();
    auto *process = new QProcess(this);
    consolelog::watch(process);
    const auto complete = [this, process](bool ok) {
        const auto detail = QString::fromUtf8(process->readAllStandardError()).trimmed();
        process->deleteLater();
        orphanPruneActive_ = false;
        recoveryDelay_.start();
        operations::notifyChanged();
        QTimer::singleShot(0, this, [this] { pollPower(false); });
        if (!ok || !detail.isEmpty())
            Q_EMIT finished(QString(), ok, {detail.isEmpty() ? tr("Deferred scene recovery could not run") : detail});
        if (!pending_.isEmpty() && !pendingAuto_)
            apply(std::exchange(pending_, QString()), std::exchange(pendingTrigger_, QString()));
    };
    connect(process, &QProcess::finished, this, [complete](int code, QProcess::ExitStatus status) {
        complete(status == QProcess::NormalExit && code == 0);
    });
    connect(process, &QProcess::errorOccurred, this, [complete](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) complete(false);
    });
    process->start(QStringLiteral("/usr/bin/centurion-gamemode"), {operation, generation});
}

void SceneEngine::applyForSource(bool onAc, const QString &why, const QString &expectedGeneration) {
    // A CO search, a CPU trial or a game-scene recovery blocks the switch, but the source change must not be lost:
    // `ac_` already holds the new source, so a later read would see no change. Catch up once the block ends.
    if (privileged::coSearchActive() || orphanPruneActive_ || cpuTrialActive()) {
        if (expectedGeneration.isNull() && auto_.enabled && !auto_.paused) { sourcePending_ = true; retunePoll(); }
        return;
    }
    if (loginAfterCalibration_) return;
    // One target for every automatic trigger (source change, resume, calibration end, resume of scenes...):
    // while the flap breaker holds, the AC scene is not applied.
    if (onAc && flapHold_) onAc = false;
    if (sceneplan::sourceAction(auto_.paused,false,false,true,false,false)==sceneplan::SourceAction::Paused) { deferred_ = false; return; }
    if (sceneplan::sourceAction(false,calibrationHold(),false,true,false,false)==sceneplan::SourceAction::CalibrationDeferred) {
        if (!expectedGeneration.isNull()) return;
        if (!calDeferred_) Q_EMIT finished(QString(), true, {tr("a calibration is measuring — scene switch deferred until it ends")});
        calDeferred_ = true;
        retunePoll();
        return;
    }
    // Never switch scenes under a running game: centurion-gamemode POST returns to
    // the scene for the then-current power source when the last game exits.
    // (A game that is still starting holds gamemode-start.lock: same rule.)
    // A game scene that is still set counts too: while the session is momentarily untracked (owner exited,
    // PRE only half done) a charger flap used to drop straight to the daily scene under the running game.
    // checkGameEnd() clears an orphaned game scene after ~15 s and applies the right scene itself.
    if (sceneplan::sourceAction(false,false,gameSessions() > 0 || gameStarting() || gameSceneActive(),true,false,false)==sceneplan::SourceAction::GameDeferred) {
        if (expectedGeneration.isNull() && !deferred_)
            deferredGeneration_ = readObject(stateFile()).value("scene_generation").toString(QStringLiteral(""));
        if (!expectedGeneration.isNull()) return;
        if (!deferred_) Q_EMIT finished(QString(), true, {tr("power source changed — scene switch deferred until the game exits")});
        deferred_ = true;
        return;
    }
    deferred_ = false;
    const QString n = onAc ? auto_.onAc : auto_.onBattery;
    const auto action=sceneplan::sourceAction(false,false,false,!n.isEmpty(),busy_,n==current_);
    if (action==sceneplan::SourceAction::NoTarget) return;
    if (action==sceneplan::SourceAction::Coalesce) {
        // The scene being applied right now is already the right one: drop a stale request for the other source
        // instead of applying it and then switching straight back.
        if (pendingAuto_) {
            pending_.clear();
            pendingTrigger_.clear();
            pendingAuto_ = false;
        }
        return;
    }
    // A rule's scene stays while its app runs; what the power source asks for is where it returns to.
    if (onAc && ruleHolds()) {
        if (ruleOwner_.base != n) { ruleOwner_.base = n; storeRuleOwner(); }
        return;
    }
    nextAuto_ = true;
    applyScene(n, QString::fromStdString(sceneapplysummary::trigger(why.toStdString(), onAc ? "on AC" : "on battery")), expectedGeneration);
}

void SceneEngine::apply(const QString &name, const QString &trigger) {
    applyScene(name, trigger);
}

static int ryzenProfileOffset(const QString &name);

void SceneEngine::applyScene(const QString &name, const QString &trigger, const QString &expectedGeneration) {
    if (privileged::coSearchActive()) {
        nextAuto_ = false;
        if (expectedGeneration.isNull())
            Q_EMIT finished(QString(), false, {privileged::coSearchUnavailable()});
        return;
    }
    if (busy_ || orphanPruneActive_) {
        const bool automatic = std::exchange(nextAuto_, false);
        if (!expectedGeneration.isNull()) return;
        if (automatic && !pending_.isEmpty() && !pendingAuto_) return;
        pending_ = name;
        pendingTrigger_ = trigger;
        pendingAuto_ = automatic;
        return;
    }
    nextTrigger_ = trigger;
    QString problem;
    const auto draft = load(name);
    const auto s = draft ? resolve(*draft, &problem) : std::nullopt;
    if (!s) {
        nextAuto_ = false;
        lastOutcome_ = QStringLiteral("rejected");
        Q_EMIT transactionState(QUuid::createUuid().toString(QUuid::WithoutBraces), name, {}, lastOutcome_, {});
        Q_EMIT finished(name, false, {problem.isEmpty() ? tr("✗ scene '%1' not found").arg(name) : problem});
        return;
    }
    const bool profileWrite = s->cpu.kind==scenes::Choice::Profile || s->gpu.kind==scenes::Choice::Profile;
    QString hold;
    if (profileWrite) hold=scenes::bootGuardReason();
    if (hold.isEmpty() && win_ && win_->ryzen() && win_->ryzen()->trialActive())
        hold=tr("Finish the current CPU trial before applying a scene.");
    if (!hold.isEmpty()) {
        nextAuto_=false;
        nextTrigger_.clear();
        lastOutcome_=QStringLiteral("rejected");
        Q_EMIT transactionState(QUuid::createUuid().toString(QUuid::WithoutBraces),name,{},lastOutcome_,hold);
        Q_EMIT finished(name,false,{hold});
        return;
    }
    // Ask before the scene lock is taken: an open question must not hold back other scene writers.
    confirmedOffset_ = 0;
    if (!nextAuto_ && (trigger == QLatin1String("manual") || trigger == QLatin1String("tray"))
        && win_->ryzen() && s->cpu.kind == Choice::Profile) {
        const int offset = ryzenProfileOffset(s->cpu.name);
        if (offset < ryzen::ExtremeThreshold) {
            const bool accepted = ryzen::confirmExtreme(win_, offset);
            if (!accepted || busy_ || orphanPruneActive_ || privileged::coSearchActive()) {
                nextTrigger_.clear();
                lastOutcome_ = QStringLiteral("rejected");
                const auto reason = accepted ? tr("Another scene operation started meanwhile. Apply the scene again.")
                                             : tr("Aggressive Curve Optimizer offsets were declined.");
                Q_EMIT transactionState(QUuid::createUuid().toString(QUuid::WithoutBraces), name, {}, lastOutcome_, reason);
                Q_EMIT finished(name, false, {reason});
                return;
            }
            nextTrigger_ = trigger;
            confirmedOffset_ = offset;
        }
    }
    start(*s, expectedGeneration);
}

bool SceneEngine::applyTracked(const QString &name, std::uint64_t cpuLease,
                               std::function<void(const QString &, bool)> done, bool restoring, const scenes::Before &before) {
    if (!done || !cpuLease || operationActive() || !pending_.isEmpty() || gameSessions() > 0 || gameStarting() || gameSceneActive()) return false;
    const auto draft = name.isEmpty() && restoring && before.known ? std::optional<Scene>(Scene{}) : load(name);
    auto s = draft ? resolve(*draft) : std::nullopt;
    if (!s) return false;
    if (restoring && before.known) {
        if (s->platformProfile.isEmpty()) s->platformProfile = before.platformProfile;
        if (s->tuning.kind == Choice::Unchanged) s->tuning = before.tuning;
    }
    // The search scene must run whole. The scene active before it is restored as far as a tracked apply can:
    // a search scene is trackable, so it changed nothing the subset leaves out.
    const bool whole = trackable(*s);
    if (!whole && !restoring) return false;
    nextAuto_ = false;
    nextTrigger_ = restoring ? QStringLiteral("co-search: restore prior scene") : QStringLiteral("co-search");
    trackedCpuLease_ = cpuLease;
    trackedDone_ = std::move(done);
    start(whole ? *s : trackedSubset(*s));
    return true;
}

/// The NVIDIA dGPU is on the bus, has a driver bound AND the driver actually
/// initialised it (/proc/driver/nvidia/gpus lists it; "nvidia-smi: No devices were
/// found" = empty). After iGPU-only / a firmware power cut the PCI function can stay
/// listed with the module loaded while the GPU is dead: every NVIDIA / WMI-GPU call
/// against it can then hang in the kernel (the helper sits in D state), so a scene
/// skips those steps instead of trying them. Directory listing only: no GPU wake-up.
static QString nvidiaUnavailableReason() {
#ifdef CENTURION_HOME_TEST
    if (testNvidiaPci && testNvidiaPci->isEmpty()) return QCoreApplication::translate("SceneEngine", "No NVIDIA GPU detected on the PCI bus");
#endif
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    bool onBus = false, bound = false, usable = false;
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        auto rd = [&](const char *f) { QFile x(d.filePath(e) + '/' + QLatin1String(f)); return x.open(QIODevice::ReadOnly) ? x.readAll().trimmed() : QByteArray(); };
        if (rd("vendor") != "0x10de" || !rd("class").startsWith("0x03")) continue;
        onBus = true;
        if (!QFileInfo::exists(d.filePath(e) + QStringLiteral("/driver"))) continue;
        bound = true;
        if (rd("power/runtime_status") != "error") { usable = true; break; }
    }
    const auto tr = [](const char *msg) { return QCoreApplication::translate("SceneEngine", msg); };
    if (!onBus) return tr("No NVIDIA GPU detected on the PCI bus");
    if (!bound) return tr("NVIDIA GPU has no bound driver");
    if (!usable) return tr("NVIDIA GPU reports a runtime power-management error");
    if (QDir(QStringLiteral("/proc/driver/nvidia/gpus")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty())
        return tr("The NVIDIA driver has not initialized a GPU (no entries in /proc/driver/nvidia/gpus)");
    return {};
}

// Passive-only check for a bound NVIDIA GPU in runtime suspend. Do not use nvidia-smi here.
static bool nvidiaRuntimeSleeping() {
#ifdef CENTURION_HOME_TEST
    if (testNvidiaPci) return !testNvidiaPci->isEmpty()
        && pp::readText(*testNvidiaPci + QStringLiteral("/power/runtime_status")).value_or(QString()) == QLatin1String("suspended");
#endif
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    for (const auto &e:d.entryList(QDir::Dirs|QDir::NoDotAndDotDot|QDir::System)) {
        auto rd=[&](const char *f){QFile x(d.filePath(e)+QLatin1Char('/')+QLatin1String(f));return x.open(QIODevice::ReadOnly)?x.readAll().trimmed():QByteArray();};
        if (rd("vendor")!="0x10de" || !rd("class").startsWith("0x03")) continue;
        const auto status=rd("power/runtime_status");
        if (status=="suspended" || status=="suspending" || status=="resuming") return true;
    }
    return false;
}

static bool nvidiaUsable() { return nvidiaUnavailableReason().isEmpty(); }

void SceneEngine::addStep(const QString &what, Step step) {
    steps_.append({what, std::move(step)});
}

void SceneEngine::addSoftStep(const QString &what, Step step) {
    // Lighting, screen brightness and the commands around a scene: errors stay visible without undoing power, display or deferred GPU work.
    steps_.append({what, std::move(step), false});
}

void SceneEngine::helper(const QString &name, const QJsonObject &req, Done done,
                         std::function<QString(const QJsonObject &)> describe, std::uint64_t cpuLease) {
    auto callback = [this, done, describe, name](const privileged::Result &r) {
        if (r.json.value("scene_approval_required").toBool()) stepDisposition_ = QStringLiteral("approval_required");
        if (!r.ok()) {
            const auto msg = name == QLatin1String("legion-gpu-helper") ? r.firmwareMessage() : r.message();
            done(false, msg.isEmpty() ? tr("failed") : msg); return;
        }
        // The helper read its own write back (ryzen-co-helper's live CO check).
        if (stepDisposition_.isEmpty() && r.json.value("verification").toString() == QLatin1String("verified"))
            stepDisposition_ = QStringLiteral("verified");
        done(true, describe ? describe(r.json) : QString());
    };
    // A transaction cannot roll back or advance before the previous root process exits.
    // A CPU lease is supplied only by the scene step that actually owns it (never tray calls).
    // "scene": root accepts the step's values if they were approved before; "approve" (an apply the user started)
    // approves them while the window is unlocked (unlock.rs).
    QJsonObject marked = req;
    marked.insert(QStringLiteral("scene"), true);
    if (approveSteps_ && !marked.contains(QStringLiteral("approve"))) marked.insert(QStringLiteral("approve"), true);
    privileged::runUntilExit(privileged::helperPath(name), marked, this, callback, 120000, {},
                             cpuLease ? cpuLease : trackedCpuLease_);
}

/// Offsets of a saved Ryzen profile that this machine can take.
static QJsonArray ryzenProfileEntries(const QJsonObject &profile) {
    const int ccds = std::max(1, ryzen::detect().ccdCount);
    QJsonArray entries;
    for (const auto &v : profile.value("cores").toArray()) {
        const QJsonObject o = v.toObject();
        const int ccd = o.value("ccd").toInt(), ccx = o.value("ccx").toInt();
        const int slot = o.contains("slot") ? o.value("slot").toInt(-1) : o.value("core").toInt(-1);
        if (ccx != 0 || ccd >= ccds || slot < 0 || o.value("disabled").toBool() || !o.value("coper").isDouble()) continue;
        entries.append(QJsonObject{{"ccd", ccd}, {"ccx", 0}, {"core", slot}, {"coper", o.value("coper").toInt()}});
    }
    return entries;
}

static int lowestOffset(const QJsonObject &profile, const QJsonArray &entries) {
    int lowest = entries.isEmpty() ? profile.value("coall").toInt() : 0;
    for (const auto &entry : entries) lowest = std::min(lowest, entry.toObject().value("coper").toInt());
    return lowest;
}

static int ryzenProfileOffset(const QString &name) {
    QFile f(ryzen::profilesDir() + '/' + name + ".json");
    if (!f.open(QIODevice::ReadOnly) || f.size() > 256 * 1024) return 0;
    const auto profile = QJsonDocument::fromJson(f.readAll()).object();
    return lowestOffset(profile, ryzenProfileEntries(profile));
}

// The requests of the steps root approves by exact payload, built in one place: the apply sends them and
// approvalRequests() asks whether they were approved. A field that differs between the two would list a step as
// waiting for ever, or hide one that is.
static QJsonObject ryzenCurveRequest(const QString &name, const QJsonObject &profile) {
    const auto entries = ryzenProfileEntries(profile);
    const bool allCore = entries.isEmpty();
    QJsonObject params{{"profile", name}};
    if (allCore) params["value"] = profile.value("coall").toInt();
    else params["entries"] = entries;
    // The flag participates in the helper's existing per-user scene digest.
    // An automatic call can replay only these exact, explicitly approved values.
    if (lowestOffset(profile, entries) < ryzen::ExtremeThreshold) params["allow_extreme"] = true;
    return {{"op", allCore ? "set_coall" : "set_coper_batch"}, {"params", params}};
}
static QJsonObject ryzenAdvancedRequest(const QString &mode, const QJsonObject &targets) {
    return {{"op", "advanced_preset"}, {"params", QJsonObject{{"mode", mode}, {"target", targets}}}};
}
static QJsonObject intelCurveRequest(const QJsonObject &profile) { return {{"op", "apply"}, {"profile", profile}}; }
QJsonObject scenes::gpuCurveRequest(const QString &name) { return {{"op", "apply_named_profile"}, {"name", name}}; }
static QJsonObject commandRequest(const QString &command) { return {{"op", "scene_command"}, {"command", command}}; }
static QJsonObject wmiLimitsRequest(const QJsonObject &values) { return {{"op", "apply"}, {"values", values}}; }
static QJsonObject fanTableRequest(const QVector<int> &levels) {
    QJsonArray a;
    for (int x : levels) a << x;
    return {{"fan_table", "set"}, {"levels", a}};
}
static QJsonObject spectrumRequest(int profile, int brightness) {
    QJsonObject req{{"op", "set"}};
    if (profile >= 0) req["profile"] = profile;
    if (brightness >= 0) req["brightness"] = brightness;
    return req;
}
static QJsonObject zone4Request(QJsonObject zones) {
    zones["op"] = "z4_set";
    return zones;
}
struct FirmwareLimits {
    QJsonArray sysfs;     // fwattr-helper "batch"
    QJsonObject cpu, gpu; // legion-gpu-helper values; two requests, so that the CPU part is the same with the GPU on and off
    int unknown = 0;      // not present on this machine
};
static FirmwareLimits firmwareLimits(const QMap<QString, int> &fw, const QVector<FwAttr> &attributes) {
    FirmwareLimits out;
    QJsonObject wmi;
    QMap<QString, FwAttr> byName;
    for (const FwAttr &a : attributes) byName.insert(a.name, a);
    for (auto it = fw.cbegin(); it != fw.cend(); ++it) {
        if (readOnlyAttr(it.key())) continue;  // never written: a scene that captured one is still complete
        const auto a = byName.constFind(it.key());
        if (a == byName.cend()) { ++out.unknown; continue; }
        if (a->viaWmi()) wmi[a->wmiKey] = it.value();
        else if (a->ranged) out.sysfs.append(QJsonObject{{"path", a->path}, {"value", it.value()}});
        else ++out.unknown;
    }
    out.cpu = scenepolicy::withoutGpuLimits(wmi);
    out.gpu = wmi;
    for (const auto &key : out.cpu.keys()) out.gpu.remove(key);
    return out;
}

/// Applies a saved CPU profile (Ryzen Curve Optimizer or Intel undervolt, by vendor) straight from its
/// file through the helper. Used by the scene step and by the tray: nothing is loaded into the tab's
/// editor (unsaved values there stay as they are). Aggressive Ryzen offsets
/// require confirmation before a manual scene approval.
/// `fromScene`: Intel only -- the profile is recorded for centurion-intel-uv-daemon (see intel_uv_daemon).
void SceneEngine::applyCpuProfile(const QString &name, bool fromScene, Done done, std::uint64_t cpuLease, const QString &requestedMode) {
    if (!cpuLease && privileged::coSearchActive()) { done(false, privileged::coSearchUnavailable()); return; }
    // From the tray the user picked the profile: approve its values. From a scene: as the scene's apply does.
    const bool approve = fromScene ? approveSteps_ : true;
    if (win_->ryzen()) {
        QFile f(ryzen::profilesDir() + '/' + name + ".json");
        if (!f.open(QIODevice::ReadOnly) || f.size() > 256 * 1024) { done(false, tr("profile '%1' not found").arg(name)); return; }
        const QJsonObject d = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonArray entries = ryzenProfileEntries(d);
        const QJsonValue coall = d.value("coall");
        const bool hasOffsets = coall.isDouble() || !entries.isEmpty();
        const auto advanced = d.value("advanced").toObject();
        if (d.contains("advanced") && (advanced.isEmpty() || !RyzenAdvanced::knownTargets(advanced))) { done(false,tr("Invalid advanced settings.")); return; }
        if (!hasOffsets && advanced.isEmpty()) { done(false, tr("profile '%1' has no offsets").arg(name)); return; }
        // Keep ordinary CO independent of advanced settings, including in Custom.
        const auto afterOffsets = [this,done,name,advanced,requestedMode,cpuLease,hasOffsets,fromScene](bool ok,const QString &error) {
            if (!ok) { done(false,error); return; }
            const auto title = "'" + name + "'";
            if (advanced.isEmpty()) { done(true,title); return; }
            const auto mode = pp::currentProfile(pp::primaryHandler()).value_or(QString());
            if (!RyzenAdvanced::allowed(requestedMode,mode)) {
                if (fromScene) stepDisposition_ = QStringLiteral("skipped");
                done(true,title + tr(" — advanced settings skipped because the power mode is unknown or did not switch"));
                return;
            }
            const auto targets = RyzenAdvanced::forMode(mode, advanced);
            const QString note = targets.size() == advanced.size() ? QString()
                : tr(" — Custom leaves power and temperature limits to FW Attributes");
            if (targets.isEmpty()) {
                // Intentional omission must not mark the scene partial or block the GPU step.
                if (fromScene && !hasOffsets) stepDisposition_ = QStringLiteral("not_needed");
                done(true,title + note);
                return;
            }
            // Only the user-confirmed trial can authorize this exact subset for this mode.
            auto request = ryzenAdvancedRequest(mode, targets);
            request["approve"] = false;
            helper("ryzen-co-helper", request,
                   [done,title,hasOffsets,note](bool applied,const QString &reason) {
                       done(applied,applied ? title + tr(" — advanced settings verified") + note
                           : (hasOffsets ? tr("CPU offsets applied. ") : QString()) + reason + note);
                   },{},cpuLease);
        };
        if (!hasOffsets) { afterOffsets(true,{}); return; }
        const int mostNegative = lowestOffset(d, entries);
        const bool extreme = mostNegative < ryzen::ExtremeThreshold;
        const bool asked = fromScene && mostNegative >= confirmedOffset_;  // answered before the scene started
        if (extreme && approve && !asked && !ryzen::confirmExtreme(win_, mostNegative)) {
            done(false, tr("Aggressive Curve Optimizer offsets were declined."));
            return;
        }
        auto request = ryzenCurveRequest(name, d);
        request["approve"] = approve;
        helper("ryzen-co-helper", request, afterOffsets, {}, cpuLease);
        return;
    }
    if (win_->intel()) {
        // The trial's countdown would reset this profile when it ends.
        if (win_->intel()->trialActive()) { done(false, tr("a trial apply is still running: keep or revert it first")); return; }
        QFile f(inteluv::profilesDir() + '/' + name + ".json");
        if (!f.open(QIODevice::ReadOnly) || f.size() > 64 * 1024) { done(false, tr("profile '%1' not found").arg(name)); return; }
        auto request = intelCurveRequest(QJsonDocument::fromJson(f.readAll()).object());
        request["hold"] = fromScene;
        request["approve"] = approve;
        helper("intel-uv-helper", request,
               [done, name](bool ok, const QString &m) { done(ok, ok ? "'" + name + "'" : m); }, {}, cpuLease);
        return;
    }
    done(false, tr("no CPU curve backend for this CPU"));
}

static bool usesLiveLighting(const Scene &s) {
    const auto id = s.studio.value("effect").toString();
    return !id.isEmpty() && id != "off";
}

// The executor applies the approved root copy by name. Use its exact values when fresh,
// otherwise the locally requested preset (approval may still be needed).
static QJsonObject requestedTuning(const Scene &s, const OptimizeTab *optimize) {
    const auto preset = optimize->presetObject(s.tuning.name);
    QByteArray approved;
    if (OptimizeTab::storeFresh(s.tuning.name, preset, &approved))
        return QJsonDocument::fromJson(approved).object().value("values").toObject();
    return preset.value("values").toObject();
}

// A per-core Ryzen curve is refused while a CCD is parked. A scene that brings it back (the preset replaces
// the old one, park included) does so before the curve; one that parks a CCD keeps the curve first.
static bool unparksBeforeCurve(const Scene &s, const OptimizeTab *optimize) {
    if (s.cpu.kind != Choice::Profile || s.tuning.kind == Choice::Unchanged || ryzen::parkedCpus().isEmpty()) return false;
    if (s.tuning.kind == Choice::Reset) return true;
    if (!optimize || optimize->presetObject(s.tuning.name).isEmpty()) return false;
    return !scenepowerd::requestsPark(requestedTuning(s, optimize));
}

static std::vector<sceneplan::Step> requestedSteps(const Scene &s, sceneplan::Cpu cpu, const OptimizeTab *optimize) {
    return sceneplan::steps({s.fanFullSpeed >= 0, !s.platformProfile.isEmpty(), !s.firmware.isEmpty(),
        s.cpu.kind != Choice::Unchanged, s.gpu.kind != Choice::Unchanged, s.tuning.kind != Choice::Unchanged,
        s.fanTable.size() == 10, s.lightProfile >= 0 || (!usesLiveLighting(s) && s.lightBrightness >= 0), !s.zone4.isEmpty(),
        s.kbdLevel >= 0, s.panelOd >= 0, s.refresh > 0, !s.command.isEmpty(), s.screenBrightness > 0, cpu,
        cpu == sceneplan::Cpu::Ryzen && unparksBeforeCurve(s, optimize)});
}

#include "scenestudio.inc"

QList<scenes::ApprovalRequest> SceneEngine::approvalRequests(const Scene &s, const QVector<FwAttr> &attributes) const {
    using PlanStep = sceneplan::Step;
    QList<scenes::ApprovalRequest> out;
    const auto plan = requestedSteps(s, win_->ryzen() ? sceneplan::Cpu::Ryzen : win_->intel() ? sceneplan::Cpu::Intel : sceneplan::Cpu::None, win_->optimize());
    const auto readProfile = [](const QString &path, qint64 limit) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) && f.size() <= limit ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    };
    for (const auto step : plan) switch (step) {
    case PlanStep::Firmware: {
        const auto limits = firmwareLimits(s.firmware, attributes);
        if (!limits.sysfs.isEmpty()) out.append({"Firmware limits", QJsonObject{{"batch", limits.sysfs}}});
        if (!limits.cpu.isEmpty()) out.append({"Firmware limits", wmiLimitsRequest(limits.cpu)});
        if (!limits.gpu.isEmpty()) out.append({"Firmware limits", wmiLimitsRequest(limits.gpu)});
        break;
    }
    case PlanStep::CpuRyzen: {
        if (s.cpu.kind != Choice::Profile) break;  // a reset needs no approval
        const auto profile = readProfile(ryzen::profilesDir() + '/' + s.cpu.name + ".json", 256 * 1024);
        if (profile.value("coall").isDouble() || !ryzenProfileEntries(profile).isEmpty())
            out.append({"CPU curve", ryzenCurveRequest(s.cpu.name, profile)});
        const auto mode = s.platformProfile.isEmpty() ? pp::currentProfile(pp::primaryHandler()).value_or(QString()) : s.platformProfile;
        const auto targets = RyzenAdvanced::allowed(s.platformProfile, mode) ? RyzenAdvanced::forMode(mode, profile.value("advanced").toObject()) : QJsonObject();
        if (!targets.isEmpty()) out.append({"CPU curve", ryzenAdvancedRequest(mode, targets), true});
        break;
    }
    case PlanStep::CpuIntel: {
        if (s.cpu.kind != Choice::Profile) break;
        const auto profile = readProfile(inteluv::profilesDir() + '/' + s.cpu.name + ".json", 64 * 1024);
        if (!profile.isEmpty()) out.append({"CPU undervolt", intelCurveRequest(profile)});
        break;
    }
    case PlanStep::Gpu:
        if (s.gpu.kind == Choice::Profile) out.append({"GPU curve", scenes::gpuCurveRequest(s.gpu.name)});
        break;
    case PlanStep::FanCurve: out.append({"Fan curve", fanTableRequest(s.fanTable)}); break;
    case PlanStep::Spectrum:
        if (lighting::present()) out.append({"Lighting", spectrumRequest(s.lightProfile, usesLiveLighting(s) ? -1 : s.lightBrightness)});
        break;
    case PlanStep::Zone4:
        if (lighting::zone4Present()) out.append({"4-zone lighting", zone4Request(s.zone4)});
        break;
    case PlanStep::Command: out.append({"Command", commandRequest(s.command)}); break;
    // Written without an approval: fan boost, power profile, keyboard backlight, Over Drive, display. The
    // Optimizations preset has a root copy of its own (OptimizeTab::storeFresh).
    default: break;
    }
    for (const auto phase : {"before", "after", "exit", "restore", "failure"}) {
        const auto command = s.studio.value(QLatin1String(phase)).toString();
        if (!command.trimmed().isEmpty()) out.append({QStringLiteral("Hook · ") + QLatin1String(phase), commandRequest(command)});
    }
    return out;
}

static QString powerdPreviewNote(const Scene &s, const OptimizeTab *optimize) {
    if (s.tuning.kind != Choice::Profile || !optimize) return {};
    if (!scenepowerd::requestsOffline(requestedTuning(s, optimize))) return {};
    if (scenepowerd::running())
        return QCoreApplication::translate("SceneEngine", "nvidia-powerd detected. Before taking CPUs offline, the helper stops it (Dynamic Boost unavailable while paused). If stopping fails, offlining is skipped.");
    return QCoreApplication::translate("SceneEngine", "nvidia-powerd not detected in visible processes. If running at execution, the helper stops it before offlining CPUs; Dynamic Boost is unavailable while paused.");
}

QList<QStringList> SceneEngine::orderedPreview(const Scene &s) const {
    using PlanStep = sceneplan::Step;
    auto tr=[](const char *text){return QCoreApplication::translate("SceneEngine",text);};
    const auto plan=requestedSteps(s, win_->ryzen()?sceneplan::Cpu::Ryzen:win_->intel()?sceneplan::Cpu::Intel:sceneplan::Cpu::None, win_->optimize());
    const auto current=pp::currentProfile(pp::primaryHandler()).value_or(QString());
    const auto after=s.platformProfile.isEmpty()?current:s.platformProfile;
    auto choice=[&](const Choice& c){return c.kind==Choice::Reset?tr("Reset to defaults"):tr("Profile: %1").arg(c.name);};
    const auto unknown=tr("Read at execution / unknown");
    const auto custom=after==QStringLiteral("custom")?tr("Requires Custom at execution"):tr("Custom prerequisite not currently satisfied");
    QList<QStringList> rows;
    if (s.studio.contains("before")) rows.append(QStringList{tr("Before"),unknown,tr("Approved user action"),tr("Launch only")});
    for(auto step:plan) {
        QStringList row;
        switch(step) {
        case PlanStep::FanBoost: row={tr("Fan boost"),unknown,s.fanFullSpeed?tr("Full speed"):tr("Automatic"),tr("Applied at execution")};break;
        case PlanStep::Power: row={tr("Power profile"),current.isEmpty()?unknown:current,s.platformProfile,tr("Readback at execution")};break;
        case PlanStep::FanBoostCheck: row={tr("Fan boost check"),unknown,s.fanFullSpeed?tr("Full speed"):tr("Automatic"),tr("Recheck after power-profile change")};break;
        case PlanStep::Firmware: {
            QStringList values; for(auto it=s.firmware.constBegin();it!=s.firmware.constEnd();++it) values<<QStringLiteral("%1 = %2").arg(it.key()).arg(it.value());
            row={tr("Firmware limits"),unknown,values.join(QStringLiteral("; ")),custom};break;
        }
        case PlanStep::CpuRyzen: row={tr("CPU curve"),unknown,choice(s.cpu),
            s.cpu.kind==Choice::Reset ? QString() : after=="custom" ? RyzenAdvanced::customHint() : RyzenAdvanced::allowed({},after)
                ? tr("Advanced targets require approval in this mode") : tr("Advanced targets skipped")};break;
        case PlanStep::CpuIntel: row={tr("CPU undervolt"),unknown,choice(s.cpu),QString()};break;
        case PlanStep::CpuUnsupported: row={tr("CPU tuning"),unknown,choice(s.cpu),tr("Unsupported backend; skipped")};break;
        case PlanStep::Gpu: row={tr("GPU curve"),unknown,choice(s.gpu),s.gpu.kind==Choice::Profile?tr("Deferred profile after scene completion; GPU must be usable"):tr("GPU must be usable; reset is immediate after any CPU gap")};break;
        case PlanStep::Optimization: {
            auto note = tr("Replace preset; game ownership checked at execution");
            const auto powerd = powerdPreviewNote(s, win_->optimize());
            if (!powerd.isEmpty()) note += QLatin1Char('\n') + powerd;
            row={tr("Optimizations"),unknown,s.tuning.kind==Choice::Reset?tr("Restore originals"):choice(s.tuning),note};
            break;
        }
        case PlanStep::FanCurve: {QStringList levels;for(int n:s.fanTable)levels<<QString::number(n);row={tr("Fan curve"),unknown,levels.join(QLatin1Char(' ')),custom};break;}
        case PlanStep::Spectrum: row={tr("Lighting"),unknown,tr("Profile %1 / brightness %2").arg(s.lightProfile<0?tr("Unchanged"):QString::number(s.lightProfile),usesLiveLighting(s)||s.lightBrightness<0?tr("Unchanged"):QString::number(s.lightBrightness)),tr("Approved values only; no lighting unlock needed")};break;
        case PlanStep::Zone4: row={tr("4-zone lighting"),unknown,QString::fromUtf8(QJsonDocument(s.zone4).toJson(QJsonDocument::Compact)),tr("Keyboard capability checked at execution")};break;
        case PlanStep::Keyboard: row={tr("Keyboard light"),unknown,QString::number(s.kbdLevel),QString()};break;
        case PlanStep::PanelOd: row={tr("Panel Over Drive"),unknown,s.panelOd?tr("On"):tr("Off"),QString()};break;
        case PlanStep::Display: row={tr("Display"),unknown,QStringLiteral("%1 Hz").arg(s.refresh),tr("Desktop helper at execution only")};break;
        case PlanStep::Command: row={tr("Command"),tr("Not applicable"),s.command,tr("User command runs at execution")};break;
        case PlanStep::Brightness: row={tr("Screen brightness"),unknown,QStringLiteral("%1 %").arg(s.screenBrightness),tr("After command; desktop helper at execution only")};break;
        }
        if (step != PlanStep::Display) rows.append(row);
    }
    auto pos = rows.size() - (s.screenBrightness > 0) - (!s.command.isEmpty());
    if (s.studio.contains("amd")) rows.insert(pos++, QStringList{"AMD GPU",unknown,s.studio.value("amd").toString(),tr("Manual Apply · Keep or Revert")});
    if (s.studio.contains("effect")) {
        auto effect = s.studio.value("effect").toString();
        if (usesLiveLighting(s) && s.lightBrightness >= 0)
            effect += tr(" · live brightness %1/9").arg(s.lightBrightness);
        rows.insert(pos++, QStringList{tr("Reactive"),unknown,effect,usesLiveLighting(s)
            ? tr("Stream authorization only. Stored brightness stays unchanged.") : tr("Stop the live stream")});
    }
    for (const auto &args : panelActions(s)) rows.insert(pos++, QStringList{tr("Display"),unknown,args.join(' '),tr("Desktop helper")});
    for (const auto key : {"after","restore","failure","exit"})
        if (s.studio.contains(key)) rows.append(QStringList{hookLabel(QLatin1String(key)),unknown,tr("Approved user action"),tr("Conditional")});
    if (s.studio.value("recover").toBool()) {
        if (!s.platformProfile.isEmpty() && current != s.platformProfile)
            rows.append(QStringList{tr("Power recovery"),s.platformProfile,current.isEmpty()?unknown:current,tr("Only if a step fails")});
        if (s.screenBrightness > 0)
            rows.append(QStringList{tr("Brightness recovery"),QStringLiteral("%1 %").arg(s.screenBrightness),unknown,tr("Only if a step fails")});
    }
    return rows;
}

QString SceneEngine::sourceDryRun(bool onAc, bool calibrating, bool game, bool busy, bool sameTarget) const {
    auto tr=[](const char *text){return QCoreApplication::translate("SceneEngine",text);};
    if(!auto_.enabled)return tr("Automatic switching is disabled.");
    const QString target=onAc?auto_.onAc:auto_.onBattery;
    switch(sceneplan::sourceAction(auto_.paused,calibrating,game,!target.isEmpty(),busy,sameTarget)) {
    case sceneplan::SourceAction::Paused:return tr("Automatic switching is paused.");
    case sceneplan::SourceAction::CalibrationDeferred:return tr("Deferred until calibration ends.");
    case sceneplan::SourceAction::GameDeferred:return tr("Deferred until game ownership ends.");
    case sceneplan::SourceAction::NoTarget:return tr("No scene selected for this power source.");
    case sceneplan::SourceAction::Coalesce:return tr("Matching scene already running; clear obsolete queued request.");
    case sceneplan::SourceAction::Queue:return tr("Queue latest scene: %1").arg(target);
    case sceneplan::SourceAction::Apply:return load(target)?tr("Would request scene: %1").arg(target):tr("Referenced scene is missing: %1").arg(target);
    }
    return {};
}

QStringList SceneEngine::preview(const Scene &s) const {
    QStringList out;
    auto choice = [](const Choice &c) { return c.kind == Choice::Reset ? tr("reset to stock") : tr("profile '%1'").arg(c.name); };
    const auto cur = pp::currentProfile(pp::primaryHandler()).value_or(QString());
    const QString profileAfter = s.platformProfile.isEmpty() ? cur : s.platformProfile;
    if (s.fanFullSpeed >= 0) out << (s.fanFullSpeed ? tr("Fan boost: turbo (EC full speed)") : tr("Fan boost: auto"));
    if (!s.platformProfile.isEmpty())
        out << (cur == s.platformProfile ? tr("Power profile: already %1").arg(HomeTab::profileLabel(cur))
                                         : tr("Power profile: %1 → %2").arg(HomeTab::profileLabel(cur), HomeTab::profileLabel(s.platformProfile)));
    if (!s.firmware.isEmpty()) {
        if (profileAfter != QStringLiteral("custom")) out << tr("✗ Firmware limits: need the Custom power profile");
        else {
            QMap<QString, FwAttr> byName;
            for (const FwAttr &a : FwattrTab::discover()) byName.insert(a.name, a);
            QStringList changes;
            int missing = 0, gpu = 0, readOnly = 0;
            for (auto it = s.firmware.cbegin(); it != s.firmware.cend(); ++it) {
                const auto a = byName.constFind(it.key());
                if (a != byName.cend() && a->readOnly) { ++readOnly; continue; }
                if (a == byName.cend() || (!a->viaWmi() && !a->ranged)) { ++missing; continue; }
                if (a->viaWmi()) { ++gpu; continue; }
                if (a->current != it.value()) changes << QStringLiteral("%1 %2 → %3").arg(a->displayName).arg(a->current).arg(it.value());
            }
            out << tr("Firmware limits: %1").arg(changes.isEmpty() ? tr("no sysfs value changes") : changes.join(QStringLiteral(", ")));
            if (gpu) out << (nvidiaUsable() ? tr("Firmware limits: %1 GPU value(s) via WMI").arg(gpu)
                                            : tr("✗ Firmware limits: %1 GPU value(s) skipped (NVIDIA dGPU is off)").arg(gpu));
            if (missing) out << tr("✗ Firmware limits: %1 value(s) not present on this machine").arg(missing);
            if (readOnly) out << tr("✗ Firmware limits: %1 read-only value(s) will be skipped").arg(readOnly);
        }
    }
    if (s.cpu.kind != Choice::Unchanged)
        out << (win_->ryzen() ? tr("CPU curve: %1").arg(choice(s.cpu)) : win_->intel() ? tr("CPU undervolt: %1").arg(choice(s.cpu))
                                                                               : tr("✗ CPU curve: no supported CPU tuning interface"));
    if (s.gpu.kind != Choice::Unchanged) {
        const auto reason = nvidiaUnavailableReason();
        if (s.gpu.kind == Choice::Profile)
            out << tr("GPU curve: %1 (%2 s after the scene; GPU availability checked before applying)").arg(choice(s.gpu)).arg(GPU_DEFER_MS / 1000)
                + (reason.isEmpty() ? QString() : tr(" — currently unavailable: %1").arg(reason));
        else
            out << (reason.isEmpty() ? tr("GPU curve: %1").arg(choice(s.gpu)) : tr("✗ GPU curve: skipped (%1)").arg(reason));
    }
    const auto missing = [&](const Choice &c, const QStringList &names, const QString &component) {
        if (c.kind == Choice::Profile && !names.contains(c.name))
            out << QCoreApplication::translate("SceneEngine", "✗ %1: referenced profile '%2' is not available").arg(component, c.name);
    };
    missing(s.cpu, win_->ryzen() ? win_->ryzen()->savedProfileNames() : win_->intel() ? win_->intel()->savedProfileNames() : QStringList(),
            QCoreApplication::translate("SceneEngine", "CPU"));
    missing(s.gpu, win_->nvidia() ? win_->nvidia()->profileNames() : QStringList(), QCoreApplication::translate("SceneEngine", "GPU"));
    missing(s.tuning, win_->optimize() ? win_->optimize()->presetNames() : QStringList(), QCoreApplication::translate("SceneEngine", "Optimizations"));
    if (s.tuning.kind != Choice::Unchanged)
        out << (s.tuning.kind == Choice::Reset ? tr("Optimizations: restore originals") : tr("Optimizations: preset '%1'").arg(s.tuning.name));
    const auto powerd = powerdPreviewNote(s, win_->optimize());
    if (!powerd.isEmpty()) out << powerd;
    if (s.fanTable.size() == 10)
        out << (profileAfter == QStringLiteral("custom") ? tr("Fan curve: custom EC table") : tr("✗ Fan curve: needs the Custom power profile"));
    if (usesLiveLighting(s) && s.lightBrightness >= 0)
        out << tr("Live effect brightness: %1/9 (stream only)").arg(s.lightBrightness);
    if (s.lightProfile >= 0 || (!usesLiveLighting(s) && s.lightBrightness >= 0))
        out << (lighting::present() ? tr("Lighting: keyboard profile / brightness") : tr("✗ Lighting: no Spectrum keyboard here"));
    if (!s.zone4.isEmpty()) out << (lighting::zone4Present() ? tr("4-zone lighting") : tr("✗ 4-zone lighting: no 4-zone keyboard here"));
    if (s.kbdLevel >= 0) out << tr("Keyboard light: level %1").arg(s.kbdLevel);
    if (s.panelOd >= 0) out << (s.panelOd ? tr("Panel Over Drive: on") : tr("Panel Over Drive: off"));
    for (const auto &args : panelActions(s)) out << tr("Display: %1").arg(args.join(' '));
    if (s.studio.contains("mode") && studioMode(s).isEmpty()) out << tr("✗ Invalid display mode");
    if (s.studio.contains("amd")) {
        const auto n = s.studio.value("amd").toString();
        out << (win_->amdgpu() && win_->amdgpu()->savedProfileNames().contains(n)
            ? tr("AMD GPU trial: %1").arg(n) : tr("✗ Missing AMD GPU profile: %1").arg(n));
    }
    if (s.studio.contains("effect")) {
        bool known = false;
        const auto id = s.studio.value("effect").toString();
        if (win_->reactiveLighting())
            for (const auto &pair : win_->reactiveLighting()->sceneModes()) known |= pair.first == id;
        out << (known ? tr("Reactive: %1").arg(id) : tr("✗ Missing reactive effect: %1").arg(id));
    }
    for (const auto key : {"before","after","failure","exit","restore"})
        if (s.studio.contains(key)) out << "⚠ " + hookLabel(QLatin1String(key)) + " · " + s.studio.value(key).toString();
    if (!s.command.isEmpty()) out << tr("⚠ Command: %1 (runs as you; cannot be undone or checked)").arg(s.command);
    if (s.screenBrightness > 0) out << tr("Screen brightness: %1 %").arg(s.screenBrightness);
    if (s.studio.value("recover").toBool()) {
        if (!s.platformProfile.isEmpty() && cur != s.platformProfile)
            out << tr("If a step fails: restore the power profile (%1)").arg(HomeTab::profileLabel(cur));
        if (s.screenBrightness > 0) out << tr("If a step fails: restore the previous screen brightness");
    }
    if (out.isEmpty()) out << tr("Nothing to change (every component is 'unchanged')");
    const bool touchesPower = !s.platformProfile.isEmpty() || !s.firmware.isEmpty() || s.tuning.kind != Choice::Unchanged;
    if (touchesPower) {
        const QString tools = DriftWatch::culprits();
        if (!tools.isEmpty()) out << tr("⚠ Other tools that may change the same settings afterwards: %1").arg(tools);
    }
    return out;
}

bool SceneEngine::operationActive() const {
    // Waiting for a sleeping GPU is no operation: it can last minutes, and any other scene may replace the curve.
    return busy_ || orphanPruneActive_ || (gpuDefer_ && gpuDefer_->isActive() && gpuDeferSleepWaits_ == 0) || deferredInFlight_ > 0;
}

void SceneEngine::emitStep(const QString &step, const QString &state, const QString &detail) {
    summary_.record(step.toStdString(), state.toStdString(), detail.toStdString());
    Q_EMIT transactionState(transactionId_, current_, step, state, detail);
    Q_EMIT stepState(step, state, detail);
}

// A readback step confirmed what earlier steps of this apply reported: they are shown as confirmed,
// with their own detail. Only plain successes are upgraded, never a failure, skip or partial result.
void SceneEngine::confirmSteps(const QStringList &steps) {
    QList<std::pair<QString, QString>> confirmed;
    for (const auto &c : summary_.items())
        if (c.state == "returned_ok" && steps.contains(QString::fromStdString(c.step)))
            confirmed.append({QString::fromStdString(c.step), QString::fromStdString(c.detail)});
    for (const auto &[step, detail] : confirmed) emitStep(step, QStringLiteral("verified"), detail);
}

void SceneEngine::start(const Scene &s, const QString &expectedGeneration) {
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString previous, oldGeneration;
    bool ownsScene = false;
    // A thermal step changes only the power profile: what the game launcher left out of the scene is still left out.
    bool windowPartial = false;
    QString waitingGpu;  // nor does it replace the scene's GPU curve that is still waiting
    {
        auto writeLock = std::make_shared<StateLock>(QStringLiteral("scene-write.lock"), true);
        if (writeLock->contended) {
            // Process rules are sampled again by their timer. An old observation
            // must never be replayed after its expected power profile is gone.
            if (nextTrigger_ == "thermal adjustment" || nextTrigger_.startsWith("workload ")) {
                nextAuto_ = false;
                nextTrigger_.clear();
                return;
            }
            if (rulePending_ && scenepolicy::ruleTrigger(nextTrigger_)) {
                nextAuto_ = false;
                nextTrigger_.clear();
                return;
            }
            const bool automatic = std::exchange(nextAuto_, false);
            const QString trigger = std::exchange(nextTrigger_, QString());
            busy_ = true;
            if (!lockWait_.isValid()) {
                lockWait_.start();
                Q_EMIT finished(QString(), true, {tr("Scene '%1' is waiting for another scene operation to finish…").arg(s.name)});
            }
            QTimer::singleShot(250, this, [this, s, expectedGeneration, automatic, trigger] {
                busy_ = false;
                if (stateTimer_) stateTimer_->start(0);
                if (lockWait_.hasExpired(LOCK_WAIT_MAX_MS)) {
                    // Another writer keeps the lock: give up instead of keeping the page busy forever.
                    lockWait_.invalidate();
                    const auto tracked = std::exchange(trackedDone_, {});
                    trackedCpuLease_ = 0;
                    const QString reason = tr("Scene '%1' not applied: another scene writer kept the lock for %2 s").arg(s.name).arg(LOCK_WAIT_MAX_MS / 1000);
                    if (tracked || !automatic || expectedGeneration.isNull()) {
                        lastOutcome_ = QStringLiteral("rejected");
                        summary_ = {};  // nothing ran: the components on record belong to the previous apply
                        Q_EMIT transactionState(QUuid::createUuid().toString(QUuid::WithoutBraces), s.name, {}, lastOutcome_, reason);
                        Q_EMIT finished(s.name, false, {reason});
                    }
                    operations::notifyChanged();
                    if (tracked) tracked(QStringLiteral("failed"), false);
                    runQueued();
                    return;
                }
                if (automatic) {
                    // Never replay the stale copy: a manual pick made meanwhile wins, and the current policy
                    // (pause, target for the source, flap hold, a game) is evaluated again.
                    if (!pending_.isEmpty() && !pendingAuto_) { lockWait_.invalidate(); runQueued(); return; }
                    if (!auto_.enabled || auto_.paused || !ac_) { lockWait_.invalidate(); operations::notifyChanged(); runQueued(); return; }
                    applyForSource(*ac_, QStringLiteral("retry after the scene lock"), expectedGeneration);
                    if (!busy_) lockWait_.invalidate();
                    operations::notifyChanged();
                    return;
                }
                nextAuto_ = automatic;
                nextTrigger_ = trigger;
                start(s, expectedGeneration);
            });
            return;
        }
        lockWait_.invalidate();
        if (nextTrigger_ == QLatin1String("thermal adjustment")) {
            const auto state = readObject(stateFile());
            windowPartial = partialWindowOnly(state);
            const auto waiting = state.value("gpu_pending").toString();
            if (!waiting.isEmpty() && waiting == state.value("scene_generation").toString()) {
                const auto draft = load(s.name);
                const auto scene = draft ? resolve(*draft) : std::nullopt;
                if (scene && scene->gpu.kind == Choice::Profile) waitingGpu = scene->gpu.name;
            }
        }
        if (writeLock->fd >= 0) ownsScene = beginScene(id, previous, expectedGeneration, oldGeneration);
        if (ownsScene) transactionLock_ = std::move(writeLock);
    }
    if (!ownsScene) {
        auto tracked=std::exchange(trackedDone_, {});
        trackedCpuLease_=0;
        nextAuto_ = false;
        nextTrigger_.clear();
        if (tracked) tracked(QStringLiteral("failed"),false);
        else if (expectedGeneration.isNull()) {
            lastOutcome_ = QStringLiteral("rejected");
            Q_EMIT finished(s.name,false,QStringList{tr("Cannot acquire scene ownership")});
        }
        return;
    }
    busy_ = true;
    ok_ = true;
    lightingFailed_ = lightingIncomplete_ = false;
    log_.clear();
    steps_.clear();
    const bool sameOwner = !activeGeneration_.isEmpty() && activeGeneration_ == oldGeneration && current_ == previous;
    priorScene_ = previous;
    current_ = s.name;
    autoApply_ = std::exchange(nextAuto_, false);
    if (!autoApply_) sourcePending_ = false;  // a manual pick is not overwritten by an older automatic request
    trigger_ = std::exchange(nextTrigger_, QString());
    if (trigger_.isEmpty()) trigger_ = QStringLiteral("manual");
    // The built-in scene brings only a preset that ships with Centurion, and runs because the user just chose it in CO Search.
    // Locked: the scene still runs, with approved values only (unlock.rs refuses "approve" without the PIN).
    approveSteps_ = !autoApply_ && unlock::Manager::instance().unlocked() && (trigger_ == QLatin1String("manual") || trigger_ == QLatin1String("tray")
                                    || (trackedDone_ && trigger_ == QLatin1String("co-search") && scenes::builtin(s.name)));
    summary_ = {};
    expectedProfile_ = s.platformProfile;
    scenePowerExpect_ = autoApply_ ? applyExpect_ : QString();
    verify_->stop();
    // A new scene cancels the GPU curve an earlier one still has pending (here or in centurion-gamemode).
    if (gpuDefer_->isActive() && !gpuDeferTransactionId_.isEmpty())
        recordDeferredGpu(gpuDeferTransactionId_, gpuDeferScene_, QStringLiteral("deferred_superseded"),
                          tr("A newer scene replaced the pending GPU curve"));
    gpuDefer_->stop();
    if (waitingGpu.isEmpty()) gpuDeferSleepWaits_ = 0;
    operations::notifyChanged();
    gpuDeferTransactionId_.clear();
    transactionId_ = id;
    lastOutcome_.clear();
    incomplete_ = false;
    windowPartial_ = windowPartial;
    recoveryNeeded_ = false;
    deferGpu_ = waitingGpu;
    gpuDeferBlocker_.clear();
    if (!ownsScene) {
        gpuDeferBlocker_ = tr("Could not record scene ownership");
        incomplete_ = true;
        log_ << tr("Could not record scene ownership");
    }
    if (!s.name.isEmpty()) Q_EMIT started(s.name);  // empty: only what a search changed is put back, no scene
    Q_EMIT transactionState(transactionId_, current_, {}, QStringLiteral("started"), {});
    if (!deferGpu_.isEmpty()) emitStep(QStringLiteral("GPU curve"), QStringLiteral("deferred_pending"),
                                       tr("'%1' in %2 s, in the background").arg(deferGpu_).arg(GPU_DEFER_MS / 1000));

    using PlanStep = sceneplan::Step;
    const auto planned=requestedSteps(s, win_->ryzen()?sceneplan::Cpu::Ryzen:win_->intel()?sceneplan::Cpu::Intel:sceneplan::Cpu::None, win_->optimize());
    const auto has=[&](PlanStep step){return sceneplan::contains(planned,step);};
    const auto before = s.studio.value("recover").toBool() ? pp::currentProfile(pp::primaryHandler()).value_or(QString()) : QString();
    if (sameOwner && previous != current_ && !trackedDone_)
        enqueueHook("exit", activeStudio_.value("exit").toString());
    previousBrightness_ = -1;
    brightnessDevice_.clear();
    if (s.studio.value("recover").toBool() && s.screenBrightness > 0) {
        addStep("Capture brightness", [this](Done done) {
            userhelper::runProgram(displayTool(), {"brightness"}, {}, this, [this,done](const QJsonObject &r) {
                if (r.value("ok").toBool()) {
                    previousBrightness_ = r.value("percent").toInt(-1);
                    brightnessDevice_ = r.value("device").toString();
                }
                done(true, previousBrightness_ > 0 ? tr("captured") : tr("no restore point"));
            }, 30000);
        });
    }
    if (approveSteps_ && !trackedDone_) {
        for (const auto key : {"exit","restore","failure"}) {
            const auto cmd = s.studio.value(key).toString().trimmed();
            if (cmd.isEmpty()) continue;
            addSoftStep("Approve · " + QString::fromLatin1(key), [this,cmd](Done done) {
                helper("tune-helper", commandRequest(cmd), [done](bool ok,const QString &) {
                    done(ok, ok ? tr("approved without launching") : tr("not approved"));
                });
            });
        }
    }
    if (trigger_ != "thermal adjustment") {
        policy_ = s.studio;
        baseProfile_ = s.platformProfile;
    }
    if (!trackedDone_) enqueueHook("before", s.studio.value("before").toString());
    // 0. EC fan boost FIRST: turning it off before the profile change means the fans never
    //    spin up for the new profile and then drop again.
    if (has(PlanStep::FanBoost)) {
        addStep("Fan boost", [this, on = s.fanFullSpeed == 1](Done done) {
            helper("legion-profile-helper", QJsonObject{{"device", "fan_fullspeed"}, {"value", on ? "1" : "0"}},
                   [done, on](bool ok, const QString &msg) { done(ok, ok ? (on ? tr("turbo") : tr("auto")) : msg); });
        });
    }

    // 1. Platform profile — first: firmware limits depend on it being Custom.
    //    The firmware may settle on another profile than the one asked for (some modes are refused on battery,
    //    or the EC overrides it a moment later). That used to be reported as a success under the requested
    //    name, with the Firmware tab told "profile = requested": now it is a problem line with the real profile.
    if (has(PlanStep::Power)) {
        addStep("Power profile", [this, p = s.platformProfile, expect = scenePowerExpect_](Done done) {
            const auto h = pp::primaryHandler();
            QJsonObject req{{"profile", p}};
            if (h) req["handler"] = h->node;
            if (!expect.isEmpty()) req["expect"] = expect;  // automatic rule: refuse if another manager moved it
            privileged::runUntilExit(privileged::helperPath("legion-profile-helper"), req, this, [this, p, h, done](const privileged::Result &r) {
                if (!r.ok()) { done(false, r.message().isEmpty() ? tr("failed") : r.message()); return; }
                const QString eff = r.json.value("effective").toString();
                auto settle = [this, p, done](const QString &now) {
                    Q_EMIT win_->home()->profileChanged(now);  // Firmware tab relocks now, not at its next poll
                    if (now == p) { stepDisposition_ = QStringLiteral("verified"); done(true, HomeTab::profileLabel(p)); return; }
                    if (now.isEmpty()) { done(false, tr("effective power profile could not be read")); return; }
                    done(false, tr("asked for %1 but the firmware is on %2 (that mode may not be available in this power state)")
                                    .arg(HomeTab::profileLabel(p), HomeTab::profileLabel(now)));
                };
                if (eff == p) { settle(eff); return; }
                // The EC can still be settling: look once more before calling it a mismatch.
                QTimer::singleShot(1000, this, [h, eff, settle] {
                    const auto cur = pp::currentProfile(h);
                    settle(cur && !cur->isEmpty() ? *cur : eff);
                });
            }, 120000, {}, trackedCpuLease_);
        });
    }

    // The EC may reset the flag on a profile change: re-assert only if it no longer matches.
    if (has(PlanStep::FanBoostCheck)) {
        addStep("Fan boost check", [this, on = s.fanFullSpeed == 1](Done done) {
            const QString h = privileged::helperPath("legion-profile-helper");
            privileged::runUntilExit(h, QJsonObject{{"fan_fullspeed", "get"}}, this, [this, h, on, done](const privileged::Result &r) {
                if (!r.ok() || !r.json.value("on").isBool()) { done(false, tr("could not verify fan boost after power profile: %1").arg(r.message())); return; }
                if (r.json.value("on").toBool() == on) { stepDisposition_ = QStringLiteral("verified"); done(true, tr("unchanged")); return; }
                privileged::runUntilExit(h, QJsonObject{{"device", "fan_fullspeed"}, {"value", on ? "1" : "0"}}, this,
                                [done](const privileged::Result &r2) { done(r2.ok(), r2.ok() ? tr("re-applied after the profile change") : r2.message()); });
            });
        });
    }

    // 2. Firmware limits (sysfs attributes + the WMI-only GPU knobs).
    if (has(PlanStep::Firmware)) {
        addStep("Firmware limits", [this, fw = s.firmware](Done done) {
            if (pp::currentProfile(pp::primaryHandler()) != QStringLiteral("custom")) {
                done(false, tr("needs the Custom power profile (set it in this scene)"));
                return;
            }
            const auto limits = firmwareLimits(fw, FwattrTab::discover());
            const auto &batch = limits.sysfs;
            const int unknown = limits.unknown;
            if (unknown) {
                incomplete_ = true;
                stepDisposition_ = QStringLiteral("partial");
            }
            const QString note = unknown ? tr(" (%1 not present here)").arg(unknown) : QString();
            auto afterSysfs = [this, limits, note, done, n = batch.size()](bool sysfsOk, const QString &error) {
                const QString msg = sysfsOk ? tr("%1 sysfs value(s)").arg(n)
                                            : tr("sysfs: %1").arg(error);
                if (limits.cpu.isEmpty() && limits.gpu.isEmpty()) { done(sysfsOk, msg + note); return; }
                if (!sysfsOk) { done(false, msg + tr("; WMI phase not sent because sysfs did not verify") + note); return; }
                // CPU limits can take the WMI route too, and only the GPU's own values need the GPU. Always two requests:
                // root approves exact payloads, so the CPU part must look the same with the GPU on and off.
                const auto &cpu = limits.cpu, &gpu = limits.gpu;
                const auto sendGpu = [this, gpu, note, done](const QString &msg) {
                    if (gpu.isEmpty()) { done(true, msg + note); return; }
                    if (const auto unavailable = nvidiaUnavailableReason(); !unavailable.isEmpty()) {
                        incomplete_ = true;
                        stepDisposition_ = QStringLiteral("partial");
                        done(true, msg + tr("; %1 GPU value(s) skipped (%2)").arg(gpu.size()).arg(unavailable) + note);
                        return;
                    }
                    helper("legion-gpu-helper", wmiLimitsRequest(gpu), [done, msg, note, n = gpu.size()](bool ok, const QString &m) {
                        done(ok, msg + (ok ? tr(" + %1 GPU (WMI)").arg(n) : tr("; GPU (WMI): %1").arg(m)) + note);
                    });
                };
                if (cpu.isEmpty()) { sendGpu(msg); return; }
                helper("legion-gpu-helper", wmiLimitsRequest(cpu), [sendGpu, done, msg, note, n = cpu.size()](bool ok, const QString &m) {
                    if (!ok) { done(false, msg + tr("; CPU (WMI): %1").arg(m) + note); return; }
                    sendGpu(msg + tr(" + %1 CPU (WMI)").arg(n));
                });
            };
            if (batch.isEmpty()) { afterSysfs(true, {}); return; }
            privileged::runUntilExit(privileged::helperPath("fwattr-helper"), QJsonObject{{"scene", true}, {"approve", approveSteps_}, {"batch", batch}}, this,
                                [afterSysfs](const privileged::Result &r) {
                                    if (r.ok()) { afterSysfs(true, {}); return; }
                                    afterSysfs(false, r.firmwareMessage());
                                }, 120000);
        });
    }

    // 3. CPU curve: Ryzen Curve Optimizer or Intel undervolt, by vendor.
    const auto cpuPosition = steps_.size();
    if (has(PlanStep::CpuRyzen) || has(PlanStep::CpuIntel) || has(PlanStep::CpuUnsupported)) {
        if (has(PlanStep::CpuRyzen)) {
            addStep("CPU curve", [this, c = s.cpu, mode = s.platformProfile](Done done) {
                if (c.kind == Choice::Reset) { helper("ryzen-co-helper", {{"op", "reset"}}, [done](bool ok, const QString &m) { done(ok, ok ? tr("reset (0)") : m); }, {}, trackedCpuLease_); return; }
                applyCpuProfile(c.name, true, done, trackedCpuLease_, mode);
            });
        } else if (has(PlanStep::CpuIntel)) {
            addStep("CPU undervolt", [this, c = s.cpu](Done done) {
                if (win_->intel() && win_->intel()->trialActive()) {
                    stepDisposition_ = QStringLiteral("skipped");
                    done(true, tr("skipped (an Intel trial apply is still running)"));
                    return;
                }
                if (c.kind == Choice::Reset) { helper("intel-uv-helper", {{"op", "reset"}, {"hold", true}}, [done](bool ok, const QString &m) { done(ok, ok ? tr("reset (0 mV)") : m); }, {}, trackedCpuLease_); return; }
                applyCpuProfile(c.name, true, done, trackedCpuLease_);
            });
        } else {
            incomplete_ = true;
            const auto reason = tr("No supported CPU tuning interface");
            gpuDeferBlocker_ = tr("CPU tuning: %1").arg(reason);
            emitStep(QStringLiteral("CPU tuning"), QStringLiteral("skipped"), reason);
        }
    }

    // 4. NVIDIA V/F curve.
    const bool cpuStep = has(PlanStep::CpuRyzen) || has(PlanStep::CpuIntel);
    if (has(PlanStep::Gpu)) {
        addStep("GPU curve", [this, c = s.gpu, cpuStep](Done done) {
            // Always a log line: the step used to vanish without a word when the dGPU was
            // off at start-up (no NVIDIA tab), even after the card had been brought back.
            // A deferred profile should not be rejected using an early availability snapshot:
            // a power/display transition may initialize the dGPU before the timer fires.
            // A curve profile (undervolt / overclock) is applied GPU_DEFER_MS after the scene, in the background
            // (armed by finish()): never in the middle of the power-profile / firmware-limit / CPU-curve switch.
            if (c.kind == Choice::Profile && !trackedCpuLease_) {
                deferGpu_ = c.name;
                stepDisposition_ = QStringLiteral("deferred_pending");
                done(true, tr("'%1' in %2 s, in the background").arg(c.name).arg(GPU_DEFER_MS / 1000));
                return;
            }
            // Reset to stock stays immediate. Same 2 s gap after a CPU curve as centurion-gamemode (UNDERVOLT_GAP).
            QTimer::singleShot(cpuStep ? 2000 : 0, this, [this, done, c, generation = transactionId_] {
                if (readObject(stateFile()).value("scene_generation").toString() != generation
                    || ((autoApply_ || trackedDone_) && (gameStarting() || gameSessions() > 0 || gameSceneActive()))) {
                    stepDisposition_ = QStringLiteral("skipped");
                    done(true, tr("skipped (scene ownership changed before GPU reset)"));
                    return;
                }
                const auto reason = nvidiaRuntimeSleeping() ? tr("GPU is runtime suspended; no wake requested") : nvidiaUnavailableReason();
                if (!reason.isEmpty()) {
                    stepDisposition_ = QStringLiteral("skipped");
                    done(true, tr("skipped (%1)").arg(reason));
                    return;
                }
                win_->ensureNvidiaTab();  // the card may have come back after start-up
                // Two NvAPI sessions writing the ClockBoostTable at once is asking for trouble.
                if (win_->nvidia() && win_->nvidia()->busy()) {
                    stepDisposition_ = QStringLiteral("skipped");
                    done(true, tr("skipped (the NVIDIA tab is busy)"));
                    return;
                }
                // A running trial keeps its revert; writing over it would leave either the trial's
                // curve or a reset of this scene's curve behind. Keep or revert the trial first.
                if (win_->nvidia() && win_->nvidia()->trialActive()) {
                    stepDisposition_ = QStringLiteral("skipped");
                    done(true, tr("skipped (a GPU trial apply is still running)"));
                    return;
                }
                if (c.kind == Choice::Profile) {
                    helper("nvcurve-root-helper", scenes::gpuCurveRequest(c.name), done);
                    return;
                }
                helper("nvcurve-root-helper", QJsonObject{{"op", "reset_gpu_curve"}, {"origin", "scene"}}, [done](bool ok, const QString &m) {
                    done(ok, ok ? tr("reset") : m);
                });
            });
        });
    }

    // 5. Optimizations preset — "replace": knobs the new preset does not set
    //    go back to their originals, and a running game's tuning is left alone.
    if (has(PlanStep::Optimization)) {
        addStep("Optimizations", [this, c = s.tuning](Done done) {
            // By name: tune-profile-helper takes the values from the root-owned approved store, never from this request.
            QJsonObject req{{"op", "apply_scene_preset"}, {"preset", QJsonValue::Null}};
            auto apply = [this, done, c](const QJsonObject &rq) {
                privileged::runUntilExit(privileged::helperPath("tune-profile-helper"), rq, this, [this, done, c](const privileged::Result &r) {
                    if (!r.reached || r.json.value("state_error").isString()) {
                        done(false, r.message());
                        return;
                    }
                    if (r.json.value("game_active").toBool()) {
                        if (!deferSceneTuning(transactionId_, c.kind == Choice::Profile ? c.name : QString())) {
                            done(false, tr("could not save deferred optimizations for this scene"));
                            return;
                        }
                        stepDisposition_ = QStringLiteral("skipped");
                        done(true, tr("skipped: a game is running and its game preset owns the optimizations; "
                                      "this scene's preset is applied when the last game closes"));
                        return;
                    }
                    const auto result = tuneoutcome::scene(r.json, tr("omitted from the approved preset"));
                    QString msg = c.kind == Choice::Reset ? tr("restore originals") : "'" + c.name + "'";
                    if (!result.exceptions.isEmpty())
                        msg += QStringLiteral("\n") + result.exceptions.join(QLatin1Char('\n'));
                    if (!result.irqNotes.isEmpty())
                        msg += QLatin1Char('\n') + tr("IRQ steering not applied (not counted as a failure):") + QLatin1Char('\n') + result.irqNotes.join(QLatin1Char('\n'));
                    if (!result.accepted) {
                        done(false, r.message() + QStringLiteral("\n") + msg);
                        return;
                    }
                    if (!result.exceptions.isEmpty()) {
                        incomplete_ = true;
                        stepDisposition_ = QStringLiteral("partial");
                    }
                    done(true, msg);
                }, 120000, {}, trackedCpuLease_);
            };
            // Centurion's own CPU stress test holds its "CO validation" preset as a game session. A scene picked by hand
            // takes its place: the helper would otherwise refuse the scene's preset as if a game were running.
            auto run = [this, apply](const QJsonObject &rq) {
                if (!autoApply_ && !trackedDone_ && gameSessions() <= 1)
                    for (auto *box : win_->findChildren<CpuStressBox *>())
                        if (box->holdsPreset()) { box->yieldPreset([apply, rq] { apply(rq); }); return; }
                apply(rq);
            };
            if (c.kind != Choice::Profile) { run(req); return; }
            const QJsonObject p = win_->optimize()->presetObject(c.name);
            if (p.isEmpty()) { done(false, tr("preset '%1' not found").arg(c.name)); return; }
            req["preset"] = c.name;
            const QJsonObject values = p.value("values").toObject();
            if (OptimizeTab::storeFresh(c.name, p)) { run(req); return; }
            if (!approveSteps_) {
                stepDisposition_ = QStringLiteral("approval_required");
                done(false, tr("Preset '%1' needs approval. Apply the scene once from the unlocked window.").arg(c.name));
                return;
            }
            privileged::runUntilExit(privileged::helperPath("tune-helper"),
                            QJsonObject{{"op", "preset_save"}, {"name", c.name}, {"values", values}, {"storage_targets", p.value("storage_targets")}}, this,
                            [run, req, done](const privileged::Result &r) {
                                if (!r.ok()) { done(false, r.message()); return; }
                                run(req);
                            }, 120000, {}, trackedCpuLease_);
        });
    }

    // The plan puts the preset before the CPU curve when it brings a parked CCD back.
    if (has(PlanStep::Optimization) && has(PlanStep::CpuRyzen)
        && std::find(planned.begin(), planned.end(), PlanStep::Optimization) < std::find(planned.begin(), planned.end(), PlanStep::CpuRyzen))
        steps_.move(steps_.size() - 1, cpuPosition);

    // 5a. Custom-mode fan curve — only while the Custom power profile is active (the EC follows
    //     the table there and nowhere else); skipped with a note otherwise, not an error.
    if (has(PlanStep::FanCurve)) {
        addStep("Fan curve", [this, lv = s.fanTable](Done done) {
            const auto profile = pp::currentProfile(pp::primaryHandler());
            if (!profile || profile->isEmpty()) {
                done(false, tr("Could not read the current power profile; fan curve not applied"));
                return;
            }
            if (*profile != QStringLiteral("custom")) {
                stepDisposition_ = QStringLiteral("skipped");
                done(true, tr("skipped (the EC uses its own curve outside the Custom power profile)"));
                return;
            }
            // fan_table.rs reads every write back and restores the old table on a mismatch.
            helper("legion-profile-helper", fanTableRequest(lv), done,
                   [this](const QJsonObject &) { stepDisposition_ = QStringLiteral("verified"); return tr("table written and verified"); });
        });
    }

    // 6. Spectrum keyboard lighting.
    if (has(PlanStep::Spectrum)) {
        addSoftStep("Lighting", [this, p = s.lightProfile, b = usesLiveLighting(s) ? -1 : s.lightBrightness](Done done) {
            if (!lighting::present()) { stepDisposition_ = QStringLiteral("skipped"); done(true, tr("no Spectrum keyboard here; skipped")); return; }
            lighting::runScene(spectrumRequest(p, b), this, [this, done](const privileged::Result &r) {
                if (r.json.value("scene_approval_required").toBool()) stepDisposition_ = QStringLiteral("approval_required");
                if (!r.ok()) { done(false, r.message().isEmpty() ? tr("failed") : r.message()); return; }
                if (LightingTab *lt = win_->lighting()) lt->refreshIfClean();
                done(true, tr("profile %1 · brightness %2").arg(r.json.value("profile").toInt())
                               .arg(r.json.value("brightness").toInt()));
            }, approveSteps_);
        });
    }

    // 6a. 4-zone RGB keyboard — the same request as the Lighting tab's Apply.
    if (has(PlanStep::Zone4)) {
        addSoftStep("4-zone lighting", [this, z = s.zone4](Done done) {
            if (!lighting::zone4Present()) { stepDisposition_ = QStringLiteral("skipped"); done(true, tr("no 4-zone keyboard here; skipped")); return; }
            lighting::runScene(zone4Request(z), this, [this, done, eff = z.value("effect").toString()](const privileged::Result &r) {
                if (r.json.value("scene_approval_required").toBool()) stepDisposition_ = QStringLiteral("approval_required");
                done(r.ok(), r.ok() ? eff : (r.message().isEmpty() ? tr("failed") : r.message()));
            }, approveSteps_);
        });
    }

    // 6b. White keyboard backlight level, 6c. panel Over Drive.
    if (has(PlanStep::Keyboard)) {
        addSoftStep("Keyboard light", [this, n = s.kbdLevel](Done done) {
            helper("legion-profile-helper", {{"device", "kbd_backlight"}, {"value", QString::number(n)}}, done,
                   [n](const QJsonObject &) { return tr("level %1").arg(n); });
        });
    }
    if (has(PlanStep::PanelOd)) {
        addStep("Panel Over Drive", [this, on = s.panelOd == 1](Done done) {
            helper("legion-gpu-helper", {{"op", "set_panel_od"}, {"on", on}}, done,
                   [on](const QJsonObject &) { return on ? tr("on") : tr("off"); });
        });
    }

    // 6d. Internal panel refresh rate — as the user, through the desktop's own tool (centurion-display).
    const auto runDisplay = [this](const QStringList &args, Done done) {
        userhelper::runProgram(displayTool(), args, {}, this, [done](const QJsonObject &reply) {
            const bool ok = reply.value("ok").toBool();
            done(ok, ok ? reply.value("message").toString()
                        : reply.value("error").toString(tr("centurion-display failed")));
        }, 30000);
    };
    if (s.studio.contains("amd")) addStep("AMD GPU", [this, name=s.studio.value("amd").toString()](Done done) {
        if (!win_->amdgpu() || trigger_ != "manual" || !win_->isVisible() || !unlock::Manager::instance().unlocked()) {
            stepDisposition_ = QStringLiteral("skipped");
            done(true,tr("skipped · AMD trial requires manual Apply in unlocked window")); return;
        }
        win_->showTab("AMD GPU");
        win_->amdgpu()->applySceneProfile(name, std::move(done));
    });
    if (s.studio.contains("effect")) addSoftStep("Reactive", [this,id=s.studio.value("effect").toString(), brightness=s.lightBrightness](Done done) {
        auto *live = win_->reactiveLighting();
        if (!live) { done(false, tr("This keyboard has no live lighting backend.")); return; }
        QString error;
        if (!live->selectSceneMode(id, &error, brightness)) { done(false, error); return; }
        if (id == "off") { done(true, tr("Live lighting stop requested")); return; }
        if (live->streamingMode() == id) { done(true, tr("Effect streaming")); return; }
        // Authorization and startup are asynchronous: pending now, streaming or failed later (watchLiveEffect).
        watchLiveEffect(id);
        stepDisposition_ = QStringLiteral("deferred_pending");
        done(true, tr("Effect requested; waiting for the stream to start"));
    });
    if (s.studio.contains("mode") && studioMode(s).isEmpty())
        addStep("Display mode", [](Done done){ done(false,tr("invalid display mode")); });
    for (const auto &args : panelActions(s)) {
        addStep(args.first() == "set-refresh" ? QStringLiteral("Display") : "Display · " + args.first(),
            [runDisplay,args](Done done){ runDisplay(args, std::move(done)); });
    }

    // 7. User command (display mode, audio profile…) — as the user, no shell.
    if (has(PlanStep::Command)) {
        // Same approval as the values root writes: the command line is approved when the user applies the scene
        // from the unlocked window; automatic applies run it only if that exact line was approved before.
        // Like the remaining steps, a game blocks it only during an automatic or tracked apply.
        addStep("Command", [this, cmd = s.command](Done done) {
            launchCommand(cmd, {}, autoApply_ || trackedDone_, std::move(done));
        });
    }

    // 8. Screen brightness — last, after the command (which may switch display mode or GPU and reset the
    // backlight). As the user, through centurion-display (sysfs / logind SetBrightness / brightnessctl).
    if (has(PlanStep::Brightness)) {
        // Soft: a brightness that does not hold is reported, but it must not cancel the GPU curve or undo the power profile.
        // After an HDR / mode change the compositor sets the backlight once more by itself: --hold waits for that.
        addSoftStep("Screen brightness", [runDisplay, args = brightnessRequest(s)](Done done) {
            runDisplay(args, std::move(done));
        });
    }

    if (!trackedDone_) enqueueChecks(s,before);
    if (steps_.isEmpty()) log_ << tr("nothing to change (every component is 'unchanged')");
    next();
}

void SceneEngine::next() {
    if (!steps_.isEmpty()
        && readObject(stateFile()).value("scene_generation").toString() != transactionId_) {
        const auto reason = tr("Scene ownership changed or is unavailable");
        gpuDeferBlocker_ = reason;
        log_ << reason + tr("; remaining steps skipped");
        ok_ = false;
        for (const auto &pending : steps_) emitStep(pending.name, QStringLiteral("skipped"), reason);
        steps_.clear();
        incomplete_ = true;
    }

    // A game owns the machine if it starts during an automatic scene switch.
    // Never undo power/firmware settings under the game's new tuning ownership.
    if ((autoApply_ || trackedDone_) && !steps_.isEmpty() && (gameSessions() > 0 || gameStarting() || gameSceneActive())) {
        const auto reason = tr("A game started; the game owns further changes");
        log_ << reason + tr("; remaining steps skipped");
        for (const auto &pending : steps_) emitStep(pending.name, QStringLiteral("skipped"), reason);
        steps_.clear();
        gameTookOver_ = true;
    }
    if (steps_.isEmpty()) { finish(); return; }
    const TransactionStep step = steps_.takeFirst();
    stepDisposition_.clear();
    emitStep(step.name, QStringLiteral("running"));
    auto completed=std::make_shared<bool>(false);
    step.apply([this, step, completed, generation=transactionId_](bool ok, const QString &msg) {
        if (!busy_ || generation!=transactionId_ || std::exchange(*completed,true)) return;
        if (step.canTriggerRecovery) ok_ &= ok;
        else lightingFailed_ |= !ok;
        if (!ok && step.canTriggerRecovery) recoveryNeeded_ = true;
        QString state = ok ? QStringLiteral("returned_ok") : QStringLiteral("failed");
        if (stepDisposition_ == QStringLiteral("approval_required") || (ok && !stepDisposition_.isEmpty())) state = stepDisposition_;
        else if (ok && (msg.startsWith("skipped") || msg.startsWith("left alone"))) state = QStringLiteral("skipped");
        if (state == QStringLiteral("skipped")) (step.canTriggerRecovery ? incomplete_ : lightingIncomplete_) = true;
        if (state == "returned_ok" && (step.name == "Live verification" || step.name.endsWith(" readback"))
            && !msg.contains("unverified")) state = QStringLiteral("verified");
        if (step.canTriggerRecovery && gpuDeferBlocker_.isEmpty()
            && scenepolicy::blocksDeferredGpu(step.name, state, ok)) {
            gpuDeferBlocker_ = tr("%1: %2").arg(scenes::stepLabel(step.name), scenes::outcomeLabel(state));
            // Keep the cause concise and do not duplicate command/hook details.
            if (!msg.isEmpty() && step.name != QLatin1String("Command")
                && !step.name.startsWith(QLatin1String("Hook · ")))
                gpuDeferBlocker_ += QStringLiteral(" — ") + msg.simplified().left(280);
        }
        emitStep(step.name, state, msg);
        log_ << (ok ? QString() : QStringLiteral("✗ ")) + scenes::stepLabel(step.name) + (msg.isEmpty() ? QString() : QStringLiteral(": ") + msg);
        QTimer::singleShot(0, this, &SceneEngine::next);
    });
}

void SceneEngine::finish() {
    const bool approve = std::exchange(approveSteps_, false);
    // Keep busy through terminal signals: a synchronous listener must not overwrite
    // the current transaction or steal its tracked completion.
    const bool gameOwns = gameTookOver_ || ((autoApply_ || trackedDone_) && (gameSessions() > 0 || gameStarting() || gameSceneActive()));
    gameTookOver_ = false;
    QString n = std::exchange(deferGpu_, QString());
    const auto cancelGpu = [this, &n](const QString &reason) {
        if (n.isEmpty()) return;
        emitStep(QStringLiteral("GPU curve"), QStringLiteral("deferred_skipped"), reason);
        log_ << tr("GPU curve '%1' skipped: %2").arg(n, reason);
        n.clear();
        incomplete_ = true;
    };
    if (gameOwns) cancelGpu(tr("A game took ownership before the deferred GPU curve could be scheduled"));
    else if (!gpuDeferBlocker_.isEmpty() || !ok_)
        cancelGpu(tr("A prerequisite did not complete: %1").arg(gpuDeferBlocker_.isEmpty() ? tr("scene failed") : gpuDeferBlocker_));
    // From here on a lighting failure or skip counts like any other (partial apply, outcome, record).
    bool hardwareOk = ok_;
    ok_ = ok_ && !lightingFailed_;
    incomplete_ = incomplete_ || lightingIncomplete_;
    const bool ruleCompletion = rulePending_ && scenepolicy::ruleTrigger(trigger_);
    if (ruleCompletion && !gameOwns && !expectedProfile_.isEmpty()) {
        const auto live = pp::currentProfile(pp::primaryHandler());
        if (!live || *live != expectedProfile_) {
            ok_ = hardwareOk = false;
            incomplete_ = true;
            cancelGpu(tr("Automatic process rule: requested power profile was not verified"));
        }
    }
    const bool complete = ok_ && !incomplete_;
    // A rule's scene keeps its way back even when a step failed: it is in effect all the same. So does another apply
    // of that scene (temperature control, the same scene by hand); any other scene ends the rule.
    scenerules::Owner rule;
    if (ruleCompletion && !rulePendingRestore_) rule = {current_, rulePendingBase_};
    else if (!ruleCompletion && ruleOwner_.held() && ruleOwner_.scene == current_) rule = ruleOwner_;
    const bool published = !gameOwns && publishScene(transactionId_, current_, !complete || windowPartial_,
                                                     complete && windowPartial_, !n.isEmpty(), rule);
    if (published) {
        commitStudio(priorScene_, complete);
        seenActive_ = current_;
        seenPartial_ = !complete || windowPartial_;
    } else if (!gameOwns) {
        incomplete_ = true;
        log_ << tr("Could not publish this scene as active");
    }
    if (!published) cancelGpu(tr("Could not publish this scene and its pending GPU curve as active"));
    if (!n.isEmpty() && published) {
        gpuDeferProfile_ = n;
        gpuDeferScene_ = current_;
        gpuDeferTransactionId_ = transactionId_;
        gpuDeferAuto_ = autoApply_;
        gpuDeferApprove_ = approve;
        gpuDeferTrigger_ = trigger_;
        gpuDeferBusyRetries_ = gpuDeferTrialWaits_ = 0;
        gpuDeferSince_ = TrialBar::nowMs();
        gpuDefer_->start(GPU_DEFER_MS);
    }
    if (published && rule.held()) { ruleOwner_ = rule; ruleOwnerGeneration_ = transactionId_; }
    if (ruleCompletion) {
        rulePending_ = false;
        if (published) {
            ruleReturnTries_ = 0;
            if (rulePendingRestore_) {
                releaseRule();
                if (guardIsRule_) clearLoginGuard(guardAttempt_);
            }
        } else if (!gameOwns) {
            // The helper may have written even when it failed. Do not infer the
            // previous live state or attempt a compensating write under lost ownership.
            ok_ = hardwareOk = false;
            incomplete_ = true;
            if (rulePendingRestore_) {
                ++ruleReturnTries_;
                ruleReturnDelay_.start();
            } else {
                ruleDeclined_ = current_;
                ruleDeclinedWhy_ = scenerules::Hold::Failed;
            }
        }
        ruleReads_ = 0;
        setRuleHold(scenerules::Hold::None);
        retuneRules();
    }
    const auto outcome = sceneoutcome::terminal(ok_, gameOwns, incomplete_,
        (gpuDefer_->isActive() && gpuDeferTransactionId_ == transactionId_) ||
        liveTransaction_ == transactionId_);
    lastOutcome_ = QString::fromLatin1(outcome.data(), static_cast<qsizetype>(outcome.size()));
    Q_EMIT transactionState(transactionId_, current_, {}, lastOutcome_, {});
    // Local append-only transaction history for Incident Timeline; never log request secrets or command arguments.
    QJsonArray componentsJson;
    QList<std::pair<QString, QString>> finalStates;
    for (const auto &part : summary_.items()) {
        componentsJson.append(QJsonObject{{"step", QString::fromStdString(part.step)}, {"state", QString::fromStdString(part.state)},
                                          {"detail", QString::fromStdString(part.detail).left(512)}});
        finalStates.append({QString::fromStdString(part.step), QString::fromStdString(part.state)});
    }
    // What the recovery steps really did, per component in "components"; rolled_back only when all of them restored.
    const QString recovery = scenepolicy::recoveryOutcome(finalStates);
    QJsonObject record{{"boot", diagsrc::bootId()}, {"t", QDateTime::currentSecsSinceEpoch()}, {"scene", current_},
                       {"previous", priorScene_}, {"ok", ok_}, {"rolled_back", recovery == QLatin1String("full")},
                       {"recovery", recovery},
                       {"transaction_id", transactionId_}, {"outcome", lastOutcome_},
                       {"partial", !ok_ || incomplete_}, {"game_took_over", gameOwns},
                       {"steps", QJsonArray::fromStringList(log_)},
                       {"trigger", trigger_}, {"components", componentsJson}};
    auto recordBytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    if (recordBytes.size() > diagsrc::SceneTransactionRecordLimit) {
        record["steps"] = QJsonArray{};
        record["steps_truncated"] = true;
        recordBytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    }
    diagsrc::appendSavedLog(diagsrc::SavedLog::SceneTransactions, recordBytes + '\n', 512LL << 10);
    transactionLock_.reset();
    const QString outcomeReceipt = lastOutcome_;
    auto tracked = std::exchange(trackedDone_, {});
    trackedCpuLease_ = 0;
    Q_EMIT finished(current_, ok_, log_);
    if (tracked) tracked(outcomeReceipt, ok_);
    busy_ = false;
    operations::notifyChanged();
    if (stateTimer_) stateTimer_->start(0);
    if (gameOwns) {
        // No scene name: `current_` stays the scene this result line is about.
        if (!pending_.isEmpty() && !pendingAuto_)
            Q_EMIT finished(QString(), false, {tr("Scene '%1' not applied: a game started. Apply it again if you still want it.").arg(pending_)});
        pending_.clear();
        pendingTrigger_.clear();
        pendingAuto_ = false;
        if (!deferred_) deferredGeneration_ = transactionId_;
        deferred_ = true;
        return;
    }
    if (!pending_.isEmpty()) {
        const QString n = std::exchange(pending_, QString());
        const auto trigger = std::exchange(pendingTrigger_, QString());
        if (!std::exchange(pendingAuto_, false)) {
            apply(n, trigger);
        } else if (auto_.enabled && ac_) {
            const bool onAc = *ac_ && !flapHold_;
            const auto target = onAc ? auto_.onAc : auto_.onBattery;
            if (target != current_) applyForSource(onAc);
        }
        return;
    }
    if (hardwareOk && published && trigger_ != "thermal adjustment") armVerify();
}

// The initial scene receipt is already on disk when the delayed write runs.
// Append a component event under the same transaction ID rather than losing its final result on restart.
static void saveDeferred(const QString &id, const QString &scene, const QString &step, const QString &state, const QString &detail) {
    const QJsonObject record{{"boot", diagsrc::bootId()}, {"t", QDateTime::currentSecsSinceEpoch()}, {"scene", scene},
                             {"transaction_id", id}, {"event", step == QLatin1String("GPU curve") ? "deferred_gpu" : "deferred_step"}, {"outcome", state},
                             {"components", QJsonArray{QJsonObject{{"step", step}, {"state", state}, {"detail", detail.left(512)}}}}};
    diagsrc::appendSavedLog(diagsrc::SavedLog::SceneTransactions, QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n', 512LL << 10);
}

// The Reactive step of transaction `transactionId_` is pending until the stream starts or fails. Its final state
// goes to the Execution Log under that transaction; a failure after the transaction finished is reported like a
// deferred GPU failure. Lighting never triggers power recovery (addSoftStep).
void SceneEngine::watchLiveEffect(const QString &id) {
    auto *live = win_->reactiveLighting();
    endLiveWatch(QStringLiteral("deferred_superseded"), tr("A newer scene requested live lighting"));
    liveTransaction_ = transactionId_;
    liveScene_ = current_;
    liveEffect_ = id;
    liveStarted_ = connect(live, &ReactiveLighting::streaming, this, [this](const QString &mode) {
        if (mode == liveEffect_) endLiveWatch(QStringLiteral("deferred_returned_unverified"), tr("Streaming"));
        else endLiveWatch(QStringLiteral("deferred_superseded"), tr("Another live effect replaced it"));
    });
    liveChanged_ = connect(live, &ReactiveLighting::changed, this, [this, live] {
        // Turning a pending effect off or selecting a different effect can
        // cancel it without ever emitting streaming or failed.
        if (live->requestedMode() != liveEffect_)
            endLiveWatch(QStringLiteral("deferred_superseded"), tr("Another live lighting selection replaced it"));
    });
    liveFailed_ = connect(live, &ReactiveLighting::failed, this, [this, live](const QString &error) {
        // The stream being replaced can report its own end; the requested effect is then still on its way.
        if (live->requestedMode() == liveEffect_) return;
        endLiveWatch(QStringLiteral("deferred_failed"), error);
    });
}

void SceneEngine::endLiveWatch(const QString &state, const QString &detail) {
    if (liveTransaction_.isEmpty()) return;
    disconnect(liveStarted_);
    disconnect(liveFailed_);
    disconnect(liveChanged_);
    const QString id = std::exchange(liveTransaction_, QString());
    const bool running = busy_ && transactionId_ == id;
    if (transactionId_ == id) summary_.record("Reactive", state.toStdString(), detail.toStdString());
    const bool failed = state == QLatin1String("deferred_failed");
    const bool superseded = state == QLatin1String("deferred_superseded");
    // The running transaction saves its own components; persist every late terminal result.
    if (!running) {
        saveDeferred(id, liveScene_, QStringLiteral("Reactive"), state, detail);
        if ((failed || superseded) && markPublishedScenePartial(id)) {
            if (transactionId_ == id) lastOutcome_ = QStringLiteral("partial");
            if (stateTimer_) stateTimer_->start(0);
        } else if (!failed && !superseded && transactionId_ == id && lastOutcome_ == QLatin1String("deferred_pending")
                   && summary_.count(sceneapplysummary::Bucket::Deferred) == 0) {
            lastOutcome_ = QStringLiteral("returned_unverified");
        }
    } else if (superseded) {
        lightingIncomplete_ = true;
    }
    Q_EMIT transactionState(id, liveScene_, QStringLiteral("Reactive"), state, detail);
    if (!failed) return;
    const QString line = QStringLiteral("✗ ") + tr("Live lighting of scene '%1': %2").arg(liveScene_, detail);
    // Still running: the failure joins this transaction's result, as a synchronous lighting failure would.
    if (running) { lightingFailed_ = true; log_ << line; }
    else Q_EMIT finished(QString(), false, {line});
}

void SceneEngine::recordDeferredGpu(const QString &id, const QString &scene, const QString &state, const QString &detail) {
    if (id.isEmpty()) return;
    saveDeferred(id, scene, QStringLiteral("GPU curve"), state, detail);
    Q_EMIT transactionState(id, scene, QStringLiteral("GPU curve"), state, detail);
}

void SceneEngine::gpuDeferredFire() {
    // A search can start while the GPU sleeps: its measurements come first.
    if (privileged::coSearchActive()) { gpuDefer_->start(5000); return; }
    // Claimed under the state lock: a scene applied since (here or by centurion-gamemode) replaced or cancelled it.
    auto writeLock = std::make_shared<StateLock>(QStringLiteral("scene-write.lock"), true);
    if (writeLock->contended) {
        gpuDefer_->start(250);
        return;
    }
    // A short NVIDIA tab read/apply can overlap the scheduled time, and a trial apply runs longer than the
    // delay. Retry while this exact request is still pending, without claiming it or holding the lock.
    const bool onTrial = win_->nvidia() && win_->nvidia()->trialActive();
    int &waits = onTrial ? gpuDeferTrialWaits_ : gpuDeferBusyRetries_;
    if (writeLock->fd >= 0 && waits < (onTrial ? GPU_TRIAL_WAITS : 5) && win_->nvidia() && (onTrial || win_->nvidia()->busy())) {
        const auto st = readObject(stateFile());
        if (st.value("scene_generation").toString() == gpuDeferTransactionId_
            && st.value("gpu_pending").toString() == gpuDeferTransactionId_
            && (!gpuDeferAuto_ || (scenepolicy::deferredGpuAllowed(gpuDeferTrigger_, auto_.enabled, auto_.rulesEnabled, auto_.paused)
                                 && !gameStarting() && gameSessions() == 0 && !gameSceneActive()))) {
            ++waits;
            gpuDefer_->start(1000);
            return;
        }
    }
    // Keep the same scene generation pending for up to five minutes while
    // the GPU sleeps naturally; a new scene/game cancels this ownership.
    if (writeLock->fd>=0 && nvidiaRuntimeSleeping() && gpuDeferSleepWaits_<60) {
        const auto st=readObject(stateFile());
        if (st.value("scene_generation").toString()==gpuDeferTransactionId_ &&
            st.value("gpu_pending").toString()==gpuDeferTransactionId_ &&
            !gameStarting() && gameSessions()==0 && !gameSceneActive() &&
            (!gpuDeferAuto_ || scenepolicy::deferredGpuAllowed(gpuDeferTrigger_,auto_.enabled,auto_.rulesEnabled,auto_.paused))) {
            ++gpuDeferSleepWaits_;
            gpuDefer_->start(5000);
            operations::notifyChanged();
            return;
        }
    }
    const QString id = std::exchange(gpuDeferTransactionId_, QString());
    gpuDeferSleepWaits_ = 0;
    const QString name = gpuDeferProfile_, scene = gpuDeferScene_;
    if (writeLock->fd < 0 || !claimGpuPending(id)) {
        const auto state = writeLock->fd < 0 ? QStringLiteral("deferred_failed") : QStringLiteral("deferred_superseded");
        const auto detail = writeLock->fd < 0 ? tr("Could not acquire scene write lock")
                                              : tr("Pending GPU curve ownership changed or could not be verified");
        if (transactionId_ == id) summary_.record("GPU curve", state.toStdString(), detail.toStdString());
        recordDeferredGpu(id, scene, state, detail);
        return;
    }
    auto report = [this, name, scene, id](bool ok, const QString &m, bool slept = false) {
        const QString state = !ok ? QStringLiteral("deferred_failed") : m == QStringLiteral("applied") ? QStringLiteral("deferred_returned_unverified") : QStringLiteral("deferred_skipped");
        const bool published = finishGpuPending(id, !ok || state == QStringLiteral("deferred_skipped"), slept);
        if (transactionId_ == id) summary_.record("GPU curve", state.toStdString(), m.toStdString());
        recordDeferredGpu(id, scene, state, m);
        if (transactionId_ != id || !published) return;
        Q_EMIT finished(QString(), ok, {(ok ? QString() : QStringLiteral("✗ "))
                                        + tr("Deferred GPU curve '%1' of scene '%2': %3").arg(name, scene, m == QLatin1String("applied") ? tr("applied") : m)});
    };
    // Same rule as the remaining steps of an automatic switch: a game that started meanwhile wins.
    // Judged by what triggered the apply: a Studio policy (workload, thermal) is not part of automatic switching.
    if (gpuDeferAuto_ && !scenepolicy::deferredGpuAllowed(gpuDeferTrigger_, auto_.enabled, auto_.rulesEnabled, auto_.paused)) {
        report(true, auto_.paused ? tr("skipped (automatic scenes paused)") : tr("skipped (automatic switching disabled)"));
        return;
    }
    if (gpuDeferAuto_ && (gameSessions() > 0 || gameStarting() || gameSceneActive())) { report(true, tr("dropped, a game started")); return; }
    // Kept while this curve waited, whether the trial ended before the delay was over or held the curve back.
    if (win_->nvidia() && (win_->nvidia()->trialKeptSince(gpuDeferSince_) || (gpuDeferTrialWaits_ && win_->nvidia()->trialKept()))) {
        report(true, tr("skipped (you kept the GPU settings under trial)"));
        return;
    }
    if (nvidiaRuntimeSleeping()) { report(true,tr("skipped (GPU remained asleep or deferred ownership ended; no wake requested)"),true); return; }
    const auto reason = nvidiaUnavailableReason();
    if (!reason.isEmpty()) { report(true, tr("skipped (%1)").arg(reason)); return; }
    win_->ensureNvidiaTab();
    if (win_->nvidia() && win_->nvidia()->busy()) { report(true, tr("skipped (the NVIDIA tab is still busy after waiting)")); return; }
    if (win_->nvidia() && win_->nvidia()->trialActive()) { report(true, tr("skipped (a GPU trial apply is still running)")); return; }
    ++deferredInFlight_;
    Q_EMIT transactionState(id, scene, QStringLiteral("GPU curve"), QStringLiteral("deferred_running"), {});
    auto request = scenes::gpuCurveRequest(name);
    request["approve"] = gpuDeferApprove_;
    helper("nvcurve-root-helper", request,
           [this, report, writeLock = std::move(writeLock)](bool ok, const QString &m) mutable {
               writeLock.reset();
               --deferredInFlight_;
               operations::notifyChanged();
               report(ok, ok ? QStringLiteral("applied") : m);
           });
}

/// After an automatic switch the EC may still change the platform profile on its own (it re-evaluates the
/// power budget when the charger comes or goes). One look a few seconds later, one re-apply if it did.
void SceneEngine::armVerify() {
    if (!autoApply_ || expectedProfile_.isEmpty()) return;
    verifyTriesLeft_ = 1;
    verify_->start(VERIFY_DELAY_MS);
}

void SceneEngine::verifyPass() {
    if (privileged::coSearchActive()) return;
    const bool ruled = ruleHolds() && ruleOwner_.scene == current_;
    if (verifyTriesLeft_ <= 0 || busy_ || orphanPruneActive_ || (!auto_.enabled && !ruled) || auto_.paused || expectedProfile_.isEmpty()) return;
    const auto source = onAc();
    if (!source || calibrationHold() || (*source && flapHold_)
        || (!ruled && (*source ? auto_.onAc : auto_.onBattery) != current_)) return;
    const auto state = readObject(stateFile());
    if (gameSessions() > 0 || gameStarting() || !state.value("game_scene").toString().isEmpty()
        || state.value("active").toString() != current_
        || state.value("scene_generation").toString() != transactionId_) return;
    const auto h = pp::primaryHandler();
    const auto cur = pp::currentProfile(h);
    const auto action = profileverify::decide(cur, expectedProfile_, cur && *cur != expectedProfile_ && pp::tlpManagesProfile());
    if (action == profileverify::Action::Nothing) return;
    --verifyTriesLeft_;
    // A profile that is not ours to undo: CUSTOM chosen outside the scene, or a profile manager
    // (TLP with PLATFORM_PROFILE_* configured) acting on the same charger event. Leave it alone.
    if (action == profileverify::Action::KeepCustom) {
        Q_EMIT finished(QString(), true, {tr("power profile is Custom, not '%1': treated as a manual choice, not overridden").arg(HomeTab::profileLabel(expectedProfile_))});
        return;
    }
    if (action == profileverify::Action::KeepTlp) {
        Q_EMIT finished(QString(), true, {tr("TLP manages the platform profile and set %1 after the switch: not overridden").arg(HomeTab::profileLabel(*cur))});
        return;
    }
    // Only the platform profile is written again (not the whole scene), and only if it still reads as
    // what was just observed. sysfs has no atomic compare-and-swap: the helper's re-check narrows the window.
    const QString want = expectedProfile_, generation = transactionId_;
    QJsonObject req{{"profile", want}, {"expect", *cur}};
    if (h) {
        req["handler"] = h->node;
    }
    Q_EMIT finished(QString(), true, {tr("the firmware changed the power profile to %1 after the switch — setting '%2' again")
                                          .arg(HomeTab::profileLabel(*cur), HomeTab::profileLabel(want))});
    privileged::runUntilExit(privileged::helperPath("legion-profile-helper"), req, this, [this, want, generation](const privileged::Result &r) {
        if (transactionId_ != generation) return;
        const bool verified = r.ok() && r.json.value("verified").toBool(false) && r.json.value("effective").toString() == want;
        if (verified) Q_EMIT win_->home()->profileChanged(want);
        else Q_EMIT finished(QString(), false, {tr("power profile re-apply not confirmed: %1").arg(r.ok() ? tr("readback differs or unavailable") : r.message())});
    }, 120000);
}
