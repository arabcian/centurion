#pragma once
// What healthtab.cpp and healthtab_tools.cpp share.
#include "guisettings.h"

#include <QSettings>
#include <QString>

class QWidget;

inline QSettings guiSettings() {
    return QSettings(guisettings::file(), QSettings::IniFormat);
}

/// The pictures of the pages and of the tools (glyphs.h).
QString pageGlyph(const QString &key);
QString toolGlyph(const QString &key);
/// A System tool's tooltip: what it shows, then its badges.
QString toolDescription(QWidget *page, const QString &key);
