#include "unlock.h"
#include "bundle.h"
#include "inteltab.h"
#include "optimizetab.h"
#include "privileged.h"
#include "reactivelighting.h"
#include "ryzentab.h"
#include "scenes.h"
#include "sysinfo.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <memory>

namespace bundle {

/// Shown on the Scenes page: same translation context.
struct Text { Q_DECLARE_TR_FUNCTIONS(ScenesTab) };

static constexpr const char *FORMAT = "centurion-bundle";
static constexpr qint64 MAX_ITEM = 256 * 1024, MAX_BUNDLE = 16 * 1024 * 1024;

struct Cat { const char *key; QString dir; const char *label; bool root; };

static QList<Cat> cats() {
    return {
        {"scenes", scenes::dir(), QT_TRANSLATE_NOOP("ScenesTab", "scene(s)"), false},
        {"tune_presets", OptimizeTab::presetsDir(), QT_TRANSLATE_NOOP("ScenesTab", "Optimizations preset(s)"), false},
        {"ryzen_profiles", ryzen::profilesDir(), QT_TRANSLATE_NOOP("ScenesTab", "Ryzen CO profile(s)"), false},
        {"intel_profiles", inteluv::profilesDir(), QT_TRANSLATE_NOOP("ScenesTab", "Intel undervolt profile(s)"), false},
        {"nvidia_profiles", QStringLiteral("/etc/nvcurve/profiles"), QT_TRANSLATE_NOOP("ScenesTab", "NVIDIA curve profile(s)"), true},
    };
}

static QString configDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion");
}
/// Single settings files: bundle key → path.
static QList<std::pair<const char *, QString>> singles() {
    return {{"scenes_auto", configDir() + "/scenes.json"}, {"game_launch", OptimizeTab::configFile()}};
}

static bool safeName(const QString &n) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9 _.()+-]{0,63}\\z"));
    return re.match(n).hasMatch() && !n.contains(QLatin1String(".."));
}

/// The name rule of the page that owns the item: a file it would not list is not written.
static bool validItem(const Cat &c, const QString &n) {
    if (c.root) return safeName(n);
    return QLatin1String(c.key) == QLatin1String("tune_presets") ? OptimizeTab::validPresetName(n) : scenes::validName(n);
}

static QJsonObject readObj(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > MAX_ITEM) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

static bool writeObj(const QString &path, const QJsonObject &o) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(QJsonDocument(o).toJson()) >= 0 && f.commit();
}

static QJsonObject machine() {
    return {{"product", sysinfo::dmiClean("product_version").value_or(sysinfo::dmiClean("product_name").value_or(QString()))},
            {"bios", sysinfo::dmiClean("bios_version").value_or(QString())}};
}

QString exportTo(const QString &path, QString *err) {
    QJsonObject b{{"format", FORMAT}, {"version", 1},
                  {"created", QDateTime::currentDateTime().toString(Qt::ISODate)}, {"machine", machine()}};
    QStringList parts;
    for (const Cat &c : cats()) {
        QJsonObject items;
        for (QString f : QDir(c.dir).entryList({"*.json"}, QDir::Files | QDir::Readable, QDir::Name)) {
            const QJsonObject o = readObj(c.dir + '/' + f);
            f.chop(5);
            if (!o.isEmpty() && validItem(c, f)) items[f] = o;
        }
        if (!items.isEmpty()) { b[QLatin1String(c.key)] = items; parts << QStringLiteral("%1 %2").arg(items.size()).arg(Text::tr(c.label)); }
    }
    for (const auto &[key, file] : singles()) {
        const QJsonObject o = readObj(file);
        if (!o.isEmpty()) b[QLatin1String(key)] = o;
    }
    if (parts.isEmpty() && !b.contains("game_launch")) { if (err) *err = Text::tr("nothing to export yet"); return {}; }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(b).toJson()) < 0 || !f.commit()) {
        if (err) *err = f.errorString();
        return {};
    }
    return Text::tr("Exported %1.").arg(parts.isEmpty() ? Text::tr("settings") : parts.join(", "));
}

void importFrom(const QString &path, QWidget *parent, std::function<void(const QString &, bool)> done) {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) { done(Text::tr("Import failed: unlock Centurion first."), false); return; }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > MAX_BUNDLE) { done(Text::tr("Import failed: cannot read %1").arg(path), false); return; }
    const QJsonObject b = QJsonDocument::fromJson(f.readAll()).object();
    if (b.value("format").toString() != QLatin1String(FORMAT) || b.value("version").toInt() != 1) {
        done(Text::tr("Import failed: not a Centurion bundle (or a newer version)."), false);
        return;
    }

    // Plan: what is in it, what already exists here.
    struct Entry { Cat cat; QString name; QJsonObject obj; bool exists; };
    QList<Entry> entries;
    QStringList summary;
    int conflicts = 0, rejected = 0;
    for (const Cat &c : cats()) {
        const QJsonObject items = b.value(QLatin1String(c.key)).toObject();
        int n = 0;
        for (auto it = items.begin(); it != items.end(); ++it) {
            const QJsonDocument doc(it.value().toObject());
            if (!validItem(c, it.key()) || !it.value().isObject() || doc.toJson(QJsonDocument::Compact).size() > MAX_ITEM) { ++rejected; continue; }
            const bool ex = QFile::exists(c.dir + '/' + it.key() + ".json");
            conflicts += ex;
            entries.append({c, it.key(), it.value().toObject(), ex});
            ++n;
        }
        if (n) summary << QStringLiteral("%1 %2").arg(n).arg(Text::tr(c.label));
    }
    QList<std::pair<QString, QJsonObject>> singleWrites;
    for (const auto &[key, file] : singles()) {
        const QJsonObject o = b.value(QLatin1String(key)).toObject();
        if (o.isEmpty()) continue;
        const bool ex = QFile::exists(file);
        conflicts += ex;
        singleWrites.append({file, o});
        summary << (QLatin1String(key) == QLatin1String("scenes_auto") ? Text::tr("automatic switching") : Text::tr("game launch settings"));
        if (ex) singleWrites.back().second["__exists"] = true;
    }
    if (entries.isEmpty() && singleWrites.isEmpty()) { done(Text::tr("Import: the bundle is empty."), true); return; }

    const QJsonObject from = b.value("machine").toObject(), here = machine();
    auto fromStr = [&](const char *k, const QString &def) { return from.value(QLatin1String(k)).toString(def).left(64); };
    QString text = Text::tr("Bundle from %1 (%2):\n\n• %3")
        .arg(fromStr("product", Text::tr("unknown machine")), b.value("created").toString().left(10), summary.join("\n• "));
    if (rejected) text += QStringLiteral("\n\n") + Text::tr("%1 item(s) with invalid names were left out.").arg(rejected);
    if (from.value("product") != here.value("product") || from.value("bios") != here.value("bios"))
        text += QStringLiteral("\n\n") + Text::tr("⚠ Made on %1 / BIOS %2 — this machine is %3 / BIOS %4. Curve Optimizer offsets, undervolts and "
                               "GPU curves are specific to one chip: check them before applying.")
                    .arg(fromStr("product", QStringLiteral("?")), fromStr("bios", QStringLiteral("?")),
                         here.value("product").toString("?"), here.value("bios").toString("?"));

    QMessageBox box(QMessageBox::Question, Text::tr("Import settings"), text, QMessageBox::NoButton, parent);
    box.setTextFormat(Qt::PlainText);
    QPushButton *overwrite = nullptr, *keep = nullptr, *go = nullptr;
    if (conflicts) {
        box.setInformativeText(Text::tr("%1 item(s) already exist here.").arg(conflicts));
        overwrite = box.addButton(Text::tr("Overwrite existing"), QMessageBox::AcceptRole);
        keep = box.addButton(Text::tr("Keep existing"), QMessageBox::AcceptRole);
    } else {
        go = box.addButton(Text::tr("Import"), QMessageBox::AcceptRole);
    }
    box.addButton(QMessageBox::Cancel);
    box.exec();
    const auto *selected = box.clickedButton();
    if (!selected || (selected != overwrite && selected != keep && selected != go)) { done({}, true); return; }
    const bool replace = selected == overwrite;

    // Scene "command" fields are programs this app starts on its own (at
    // login, on every AC/battery switch, from game hooks). One arriving in a
    // file from somewhere else must be seen and accepted explicitly.
    QStringList commands;
    for (const Entry &e : entries)
        if (QLatin1String(e.cat.key) == QLatin1String("scenes") && !(e.exists && !replace)) {
            const auto studio = e.obj.value("studio").toObject();
            for (const auto key : {"before", "after", "failure", "exit", "restore"}) {
                const auto cmd = studio.value(key).toString().trimmed();
                if (!cmd.isEmpty()) commands << e.name + " / " + key + ": " + cmd;
            }
            const QString c = e.obj.value("command").toString().trimmed();
            if (!c.isEmpty()) commands << QStringLiteral("%1:  %2").arg(e.name, c);
        }
    bool keepCommands = true;
    if (!commands.isEmpty()) {
        QMessageBox cb(QMessageBox::Warning, Text::tr("Import settings"),
                       Text::tr("%1 scene(s) in this bundle run a command when the scene is applied — "
                                      "automatically at login, on AC/battery changes or at game start:").arg(commands.size()),
                       QMessageBox::NoButton, parent);
        cb.setInformativeText(Text::tr("Only keep them if you know exactly what they do."));
        cb.setDetailedText(commands.join('\n'));
        QPushButton *strip = cb.addButton(Text::tr("Import without commands"), QMessageBox::AcceptRole);
        QPushButton *withCmd = cb.addButton(Text::tr("Import with commands"), QMessageBox::DestructiveRole);
        cb.addButton(QMessageBox::Cancel);
        cb.setDefaultButton(strip);
        cb.exec();
        if (cb.clickedButton() != strip && cb.clickedButton() != withCmd) { done({}, true); return; }
        keepCommands = cb.clickedButton() == withCmd;
    }

    // A live lighting effect that captures the screen or system audio starts screen sharing or a playback monitor
    // whenever the scene is applied. Imported ones are named and kept only when the user says so; the portal
    // permission already granted on this machine is not touched either way.
    QStringList captures;
    for (const Entry &e : entries)
        if (QLatin1String(e.cat.key) == QLatin1String("scenes") && !(e.exists && !replace)) {
            const QString id = e.obj.value("studio").toObject().value("effect").toString();
            const QString input = ReactiveLighting::captureInput(id);
            if (!input.isEmpty())
                captures << QStringLiteral("%1:  %2 (%3)").arg(e.name, id,
                                input == QLatin1String("screen") ? Text::tr("captures the screen") : Text::tr("listens to system audio"));
        }
    bool keepCaptures = true;
    if (!captures.isEmpty()) {
        QMessageBox cb(QMessageBox::Warning, Text::tr("Import settings"),
                       Text::tr("%1 scene(s) in this bundle start a live lighting effect that captures the screen "
                                      "or listens to system audio when the scene is applied:").arg(captures.size()),
                       QMessageBox::NoButton, parent);
        cb.setInformativeText(Text::tr("Without them, these scenes leave live lighting as it is."));
        cb.setDetailedText(captures.join('\n'));
        QPushButton *strip = cb.addButton(Text::tr("Import without capture effects"), QMessageBox::AcceptRole);
        QPushButton *withCapture = cb.addButton(Text::tr("Import with capture effects"), QMessageBox::DestructiveRole);
        cb.addButton(QMessageBox::Cancel);
        cb.setDefaultButton(strip);
        cb.exec();
        if (cb.clickedButton() != strip && cb.clickedButton() != withCapture) { done({}, true); return; }
        keepCaptures = cb.clickedButton() == withCapture;
    }

    // Switching with the charger or a process starts acting as soon as it is loaded: another machine's choice
    // is imported switched off unless the user turns it on here.
    for (auto &[file, o] : singleWrites) {
        if (file != configDir() + "/scenes.json" || !(o.value("auto").toBool() || o.value("rules_on").toBool()) || (!replace && QFile::exists(file))) continue;
        QMessageBox cb(QMessageBox::Question, Text::tr("Import settings"),
                       Text::tr("This bundle switches scenes automatically (AC: %1, battery: %2, app rules: %3). Turn automatic switching on here?")
                           .arg(o.value("on_ac").toString(QStringLiteral("—")).left(64), o.value("on_battery").toString(QStringLiteral("—")).left(64))
                           .arg(o.value("rules").toArray().size()),
                       QMessageBox::NoButton, parent);
        cb.setTextFormat(Qt::PlainText);
        QPushButton *off = cb.addButton(Text::tr("Import switched off"), QMessageBox::AcceptRole);
        QPushButton *on = cb.addButton(Text::tr("Import and turn on"), QMessageBox::DestructiveRole);
        cb.addButton(QMessageBox::Cancel);
        cb.setDefaultButton(off);
        cb.exec();
        if (cb.clickedButton() != off && cb.clickedButton() != on) { done({}, true); return; }
        if (cb.clickedButton() == off) { o["auto"] = false; o["rules_on"] = false; }
    }

    // The same for what a game start does by itself: a GPU curve made for another chip needs no further approval there.
    for (auto &[file, o] : singleWrites) {
        const QString scene = o.value("game_scene").toString();
        const bool cpu = o.value("undervolt_cpu").toBool(), gpu = o.value("undervolt_gpu").toBool();
        if (file != OptimizeTab::configFile() || !(cpu || gpu || !scene.isEmpty()) || (!replace && QFile::exists(file))) continue;
        const auto onOff = [](bool on) { return on ? Text::tr("on") : Text::tr("off"); };
        QMessageBox cb(QMessageBox::Question, Text::tr("Import settings"),
                       Text::tr("This bundle changes settings when a game starts (scene: %1, CPU curve: %2, GPU curve: %3). Turn that on here?")
                           .arg(scene.isEmpty() ? QStringLiteral("—") : scene.left(64), onOff(cpu), onOff(gpu)),
                       QMessageBox::NoButton, parent);
        cb.setTextFormat(Qt::PlainText);
        QPushButton *off = cb.addButton(Text::tr("Import switched off"), QMessageBox::AcceptRole);
        QPushButton *on = cb.addButton(Text::tr("Import and turn on"), QMessageBox::DestructiveRole);
        cb.addButton(QMessageBox::Cancel);
        cb.setDefaultButton(off);
        cb.exec();
        if (cb.clickedButton() != off && cb.clickedButton() != on) { done({}, true); return; }
        if (cb.clickedButton() == off) { o["undervolt_cpu"] = false; o["undervolt_gpu"] = false; o.remove("game_scene"); }
    }

    if (!unlock::Manager::instance().canWrite(session)) { done(Text::tr("Import failed: the window was locked."), false); return; }

    int written = 0, skipped = 0, failed = 0;
    QList<Entry> nvidia;
    for (const Entry &e : entries) {
        if (!replace && QFile::exists(e.cat.dir + '/' + e.name + ".json")) { ++skipped; continue; }
        if (e.cat.root) { nvidia.append(e); continue; }
        QJsonObject obj = e.obj;
        if (QLatin1String(e.cat.key) == QLatin1String("scenes")) {
            scenes::dropStaleLock(e.name);
            if (scenes::locked(e.name)) { ++skipped; continue; }
            auto studio = obj.value("studio").toObject();
            // Imported automatic actions require local opt-in.
            studio.remove("workload");
            studio.remove("adaptive");
            if (!keepCaptures && !ReactiveLighting::captureInput(studio.value("effect").toString()).isEmpty())
                studio.remove("effect");
            if (!keepCommands) {
                obj.remove("command");
                for (const auto key : {"before", "after", "failure", "exit", "restore"}) studio.remove(key);
            }
            obj.remove("studio");
            if (!studio.isEmpty()) obj["studio"] = studio;
            obj = scenes::withShortcutRevision(e.name, obj);
        }
        writeObj(e.cat.dir + '/' + e.name + ".json", obj) ? ++written : ++failed;
    }
    for (auto [file, o] : singleWrites) {
        o.remove("__exists");
        if (!replace && QFile::exists(file)) { ++skipped; continue; }
        writeObj(file, o) ? ++written : ++failed;
    }

    auto result = [=](int nvOk, const QStringList &nvErr) {
        QString r = Text::tr("Imported %1 item(s)").arg(written + nvOk);
        if (skipped) r += Text::tr(", kept %1 existing").arg(skipped);
        if (failed) r += Text::tr(", %1 could not be written").arg(failed);
        if (!nvErr.isEmpty()) r += QStringLiteral(". NVIDIA: ") + nvErr.join("; ");
        return r.endsWith('.') ? r : r + '.';
    };
    if (nvidia.isEmpty()) { done(result(0, {}), true); return; }

    // NVIDIA profiles live in /etc/nvcurve/profiles: one pkexec each, in
    // sequence; the helper validates every profile before writing it.
    auto state = std::make_shared<std::pair<int, QStringList>>(0, QStringList{});
    // The step holds itself only weakly; the pending helper callback holds the
    // strong reference, so the chain frees itself after the last profile.
    auto step = std::make_shared<std::function<void(int)>>();
    std::weak_ptr<std::function<void(int)>> weak = step;
    // Context for the helper callbacks: the dialog's parent, or the app when
    // none was given (a null QPointer would read as "parent destroyed").
    QPointer<QObject> ctx(parent ? static_cast<QObject *>(parent) : QCoreApplication::instance());
    *step = [=](int i) {
        if (!ctx) return;
        if (i >= nvidia.size()) { done(result(state->first, state->second), true); return; }
        if (!unlock::Manager::instance().canWrite(session)) {
            state->second << Text::tr("import stopped because the window was locked");
            done(result(state->first, state->second), true);
            return;
        }
        const Entry &e = nvidia[i];
        const QJsonObject req{{"op", "write_nvcurve_profile"}, {"name", e.name}, {"replace_existing", replace},
                              {"content", QString::fromUtf8(QJsonDocument(e.obj).toJson(QJsonDocument::Compact))}};
        auto self = weak.lock();
        privileged::run(privileged::helperPath("nvcurve-root-helper"), req, ctx, [=, name = e.name](const privileged::Result &r) {
            if (r.ok()) ++state->first; else state->second << name + ": " + r.message();
            (*self)(i + 1);
        });
    };
    (*step)(0);
}

} // namespace bundle
