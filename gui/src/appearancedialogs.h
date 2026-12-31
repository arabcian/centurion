#pragma once
// Home → Preferences (Classic: Appearance): the windows that choose a theme, check its contrast, edit the palette and set the fonts.
#include <QString>

class QWidget;

namespace appearance {

/// The id of the theme chosen in the gallery; empty when it was cancelled. `current` is selected first.
QString pickTheme(QWidget *parent, const QString &current);
/// Contrast of every token pair, first of `palette` alone. Read-only.
void auditContrast(QWidget *parent, const QString &palette);
/// Edits a copy of the colors of `from`. True: the custom palette was saved and is in use.
bool editPalette(QWidget *parent, const QString &from);
/// Saves the fonts and offers a restart, which they need.
void typography(QWidget *parent);

}  // namespace appearance
