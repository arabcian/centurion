#include "notifyprefs.h"

#include <QSettings>
#include <QStandardPaths>
#include <QVariantMap>

namespace notifyprefs {

static QSettings guiIni() {
    return QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"),
                     QSettings::IniFormat);
}

Prefs load() {
    const QSettings st = guiIni();
    Prefs p;
    p.off = st.value(QStringLiteral("notify/off")).toStringList();
    p.criticalOnly = st.value(QStringLiteral("notify/critical_only"), false).toBool();
    p.deferGame = st.value(QStringLiteral("notify/defer_game"), false).toBool();
    return p;
}

bool save(const Prefs &p) {
    QSettings st = guiIni();
    st.sync();
    if (st.status() != QSettings::NoError) return false;

    const QVariantMap next{{QStringLiteral("notify/off"), p.off},
                           {QStringLiteral("notify/critical_only"), p.criticalOnly},
                           {QStringLiteral("notify/defer_game"), p.deferGame}};
    QVariantMap previous;
    for (auto it = next.cbegin(); it != next.cend(); ++it) {
        previous.insert(it.key(), st.value(it.key()));
        st.setValue(it.key(), it.value());
    }
    st.sync();
    if (st.status() == QSettings::NoError) return true;

    // QSettings shares pending writes with other instances. Undo them as well
    // as relying on its default atomic INI writes to preserve the disk state.
    for (auto it = previous.cbegin(); it != previous.cend(); ++it) {
        if (it.value().isValid()) st.setValue(it.key(), it.value());
        else st.remove(it.key());
    }
    st.sync();
    return false;
}

Verdict decide(const Prefs &p, const QString &category, const QString &severity, bool gameRunning) {
    if (p.off.contains(category)) return Verdict::Hide;
    if (category == KERNEL && p.criticalOnly && severity != CRITICAL_LEVEL) return Verdict::Hide;
    if (p.deferGame && gameRunning) return Verdict::Defer;
    return Verdict::Show;
}

}  // namespace notifyprefs
