#pragma once
// The settings of the window itself: ~/.config/centurion/gui.ini.
#include <QSettings>
#include <QStandardPaths>

namespace guisettings {

/// gui.ini by its name: QSettings::setPath() moves it, and Qt looks for a key that is missing here in the
/// organisation-wide and system-wide files too.
inline QSettings open() { return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")); }

/// gui.ini by its path, for code that reads this one file or passes the path on.
inline QString file() { return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"); }

} // namespace guisettings
