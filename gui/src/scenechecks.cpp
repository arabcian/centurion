#include "scenechecks.h"
#include "hometab.h"
#include "platformprofile.h"
#include "profilediff.h"
#include "sceneicons.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <array>
#include <utility>

namespace scenechecks {

static QString tr(const char *s) { return QCoreApplication::translate("scenechecks", s); }

// In the order of the Scenes page, then of Scene options.
static const QList<std::pair<QString, const char *>> &table() {
    static const QList<std::pair<QString, const char *>> names{
        {"platform_profile", QT_TRANSLATE_NOOP("scenechecks", "Power profile")},
        {"firmware/", nullptr},
        {"fan_table", QT_TRANSLATE_NOOP("scenechecks", "Fan curve")},
        {"fan_fullspeed", QT_TRANSLATE_NOOP("scenechecks", "Fan boost")},
        {"cpu_curve", QT_TRANSLATE_NOOP("scenechecks", "CPU curve")},
        {"gpu_curve", QT_TRANSLATE_NOOP("scenechecks", "GPU curve")},
        {"tuning", QT_TRANSLATE_NOOP("scenechecks", "Optimizations")},
        {"lighting/profile", QT_TRANSLATE_NOOP("scenechecks", "Keyboard lighting")},
        {"lighting/brightness", QT_TRANSLATE_NOOP("scenechecks", "Lighting brightness")},
        {"zone4", QT_TRANSLATE_NOOP("scenechecks", "4-zone lighting")},
        {"kbd_backlight", QT_TRANSLATE_NOOP("scenechecks", "Keyboard backlight")},
        {"studio/effect", QT_TRANSLATE_NOOP("scenechecks", "Live effect")},
        {"display/brightness", QT_TRANSLATE_NOOP("scenechecks", "Screen brightness")},
        {"display/refresh", QT_TRANSLATE_NOOP("scenechecks", "Refresh rate")},
        {"studio/mode", QT_TRANSLATE_NOOP("scenechecks", "Resolution and Hz")},
        {"studio/scale", QT_TRANSLATE_NOOP("scenechecks", "Scale")},
        {"studio/hdr", QT_TRANSLATE_NOOP("scenechecks", "HDR")},
        {"studio/colorProfile", QT_TRANSLATE_NOOP("scenechecks", "Color source")},
        {"panel_od", QT_TRANSLATE_NOOP("scenechecks", "Panel Over Drive")},
        {"studio/amd", QT_TRANSLATE_NOOP("scenechecks", "AMD GPU trial")},
        {"command", QT_TRANSLATE_NOOP("scenechecks", "Command")}};
    return names;
}

QString label(const QString &key) {
    for (const auto &[name, text] : table()) if (text && name == key) return tr(text);
    return profilediff::fieldLabel(key.section(QLatin1Char('/'), -1));
}

QString value(const QString &key, const QJsonValue &v) {
    if (key == "platform_profile") return HomeTab::profileLabel(v.toString());
    if (key == "cpu_curve" || key == "gpu_curve" || key == "tuning") {
        const auto o = v.toObject();
        if (o.value("reset").toBool()) return key == "tuning" ? tr("Restore originals") : tr("Stock");
        return o.value("profile").toString();
    }
    if (key == "fan_fullspeed" || key == "panel_od") return v.toBool() ? tr("On") : key == "panel_od" ? tr("Off") : tr("Auto");
    if (key == "display/brightness") return QStringLiteral("%1 %").arg(v.toInt());
    if (key == "display/refresh") return QStringLiteral("%1 Hz").arg(v.toDouble());
    if (key == "studio/scale") return QStringLiteral("%1 %").arg(qRound(v.toDouble() * 100));
    if (key == "studio/hdr") return v.toString() == "on" ? tr("On") : tr("Off");
    if (key == "studio/colorProfile") return v.toString() == "edid" ? tr("Panel (EDID)") : QStringLiteral("sRGB");
    if (key == "zone4") return v.toObject().value("effect").toString();
    if (key == "fan_table") {
        QStringList levels;
        for (const auto &level : v.toArray()) levels << QString::number(level.toInt());
        return levels.join(QLatin1Char(' '));
    }
    return profilediff::display(v);
}

QStringList ordered(const QStringList &keys) {
    QStringList out;
    for (const auto &[name, text] : table())
        for (const auto &key : keys)
            if (text ? key == name : key.startsWith(name)) out << key;
    return out;
}

int coveredBy(const QList<scenes::Rule> &rules, int index) {
    const auto &later = rules.at(index);
    for (int i = 0; i < index; ++i) {
        const auto &earlier = rules.at(i);
        if (earlier.gameMode == later.gameMode && (earlier.process == later.process || (later.gameMode && earlier.process.isEmpty()))) return i;
    }
    return -1;
}

QStringList staysAfter(const scenes::Scene &rule, const scenes::Scene &base) {
    const auto mine = scenes::settings(rule), theirs = scenes::settings(base);
    const auto sets = [](const QMap<QString, QJsonValue> &all, std::initializer_list<const char *> keys) {
        for (const char *key : keys) if (all.contains(QLatin1String(key))) return true;
        return false;
    };
    QStringList out;
    // Firmware limits and the fan table act in Custom only: gone with the profile when the base sets another one.
    const bool custom = base.platformProfile.isEmpty() || base.platformProfile == QLatin1String("custom");
    if (sets(mine, {"platform_profile"}) && !sets(theirs, {"platform_profile"})) out << label("platform_profile");
    if (custom) for (auto it = mine.cbegin(); it != mine.cend(); ++it)
        if (it.key().startsWith("firmware/") && !theirs.contains(it.key())) out << label(it.key());
    if (custom && sets(mine, {"fan_table"}) && !sets(theirs, {"fan_table"})) out << label("fan_table");
    for (const char *key : {"fan_fullspeed", "cpu_curve", "gpu_curve", "tuning", "kbd_backlight"})
        if (sets(mine, {key}) && !sets(theirs, {key})) out << label(QLatin1String(key));
    // One choice made in several places: the base ends it if it makes any of them.
    if (sets(mine, {"lighting/profile", "zone4", "studio/effect"})) {
        if (!sets(theirs, {"lighting/profile", "zone4", "studio/effect"})) out << tr("Keyboard lighting");
    } else if (sets(mine, {"lighting/brightness"}) && !sets(theirs, {"lighting/brightness"})) out << label("lighting/brightness");
    if (sets(mine, {"display/brightness"}) && !sets(theirs, {"display/brightness"})) out << label("display/brightness");
    if (sets(mine, {"display/refresh", "studio/mode"}) && !sets(theirs, {"display/refresh", "studio/mode"}))
        out << label(sets(mine, {"studio/mode"}) ? "studio/mode" : "display/refresh");
    for (const char *key : {"studio/scale", "studio/hdr", "studio/colorProfile", "panel_od"})
        if (sets(mine, {key}) && !sets(theirs, {key})) out << label(QLatin1String(key));
    return out;
}

static bool runsCommands(const scenes::Scene &s) {
    if (!s.command.isEmpty()) return true;
    for (const char *key : {"before", "after"}) if (!s.studio.value(QLatin1String(key)).toString().isEmpty()) return true;
    return false;
}

QList<QList<Note>> rules(const QList<scenes::Rule> &rules, const Machine &machine) {
    QList<QList<Note>> out;
    for (int i = 0; i < rules.size(); ++i) {
        const auto &rule = rules.at(i);
        QList<Note> notes;
        const auto error = [&](const QString &text) { notes.append({true, text}); };
        const auto warn = [&](const QString &text) { notes.append({false, text}); };
        if (!rule.gameMode && rule.process.isEmpty()) error(tr("Rule %1 needs an app.").arg(i + 1));
        else if (const int j = coveredBy(rules, i); j >= 0) error(tr("Rule %1 never acts: rule %2 already covers it. Move it above that rule or remove it.").arg(i + 1).arg(j + 1));
        if (rule.gameMode && !machine.gameMode) warn(tr("GameMode (gamemoded) is not installed, so this never matches."));

        scenes::Scene scene;
        if (rule.scene.isEmpty()) error(tr("Rule %1 needs a scene.").arg(i + 1));
        else if (rule.scene.startsWith(QLatin1String("profile:"))) scene.platformProfile = rule.scene.mid(8);
        else {
            const auto saved = scenes::load(rule.scene);
            QString problem;
            const auto resolved = saved ? scenes::resolve(*saved, &problem) : std::nullopt;
            if (!saved) error(tr("Rule %1: scene %2 no longer exists.").arg(i + 1).arg(rule.scene));
            else if (!resolved) error(tr("Rule %1: scene %2 cannot be used (%3).").arg(i + 1).arg(rule.scene, problem));
            else scene = *resolved;
        }
        if (!scene.platformProfile.isEmpty() && !machine.profiles.isEmpty() && !machine.profiles.contains(scene.platformProfile))
            warn(tr("The power profile %1 is not available here.").arg(HomeTab::profileLabel(scene.platformProfile)));
        if (machine.waiting.contains(rule.scene))
            warn(tr("Apply %1 once by hand: a rule never approves new limits, curves or commands.").arg(rule.scene));
        if (scene.studio.contains("amd")) warn(tr("The AMD GPU trial is left out: it needs Apply by hand."));
        if (machine.base && !scene.name.isEmpty() && scene.name != machine.base->name)
            if (const auto stays = staysAfter(scene, *machine.base); !stays.isEmpty())
                warn(tr("Stays after the app closes, because %1 does not set it: %2.").arg(machine.base->name, stays.join(QStringLiteral(", "))));
        if (machine.base && runsCommands(scene)) warn(tr("Its commands run each time and are not undone."));
        out.append(notes);
    }
    return out;
}

}  // namespace scenechecks
