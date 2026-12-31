// The scenes as files: what a scene holds, its lock and its shortcut, and which scene follows which event.
#include "optimizetab.h"
#include "platformprofile.h"
#include "scenes.h"
#include "scenes_files.h"
#include "sysinfo.h"
#include "tuneoutcome.h"
#include "unlock.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>
#include <utility>

namespace scenes {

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

QJsonObject readObject(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > MAX_FILE) return {};
    const auto bytes = f.read(MAX_FILE + 1);
    if (bytes.size() > MAX_FILE || f.error() != QFileDevice::NoError || !f.atEnd()) return {};
    return QJsonDocument::fromJson(bytes).object();
}

bool writeObject(const QString &path, const QJsonObject &o, QString *err) {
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
/// The order and the locks of the scene cards.
static QString cardsFile() { return dir() + "/.cards.ini"; }

bool locked(const QString &name) {
    return validName(name) && QSettings(cardsFile(), QSettings::IniFormat).value("locks/" + name).toBool();
}

void setLocked(const QString &name, bool on) { QSettings(cardsFile(), QSettings::IniFormat).setValue("locks/" + name, on); }

QStringList cardOrder() {
    auto remaining = names();
    QStringList result;
    for (const auto &n : QSettings(cardsFile(), QSettings::IniFormat).value("order").toStringList())
        if (remaining.removeOne(n)) result << n;
    return result + remaining;
}

void setCardOrder(const QStringList &order) { QSettings(cardsFile(), QSettings::IniFormat).setValue("order", order); }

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
    QSettings(cardsFile(), QSettings::IniFormat).remove("locks/" + name);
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

}  // namespace scenes
