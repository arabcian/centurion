#pragma once
// The PIN prompt of the Experimental interface: boxes that take the digits, in one window for a new PIN and its
// repetition. unlock::Manager stays free of it (Manager::setPrompt); the classic interface keeps its input dialog.
#include <QString>

class QWidget;

namespace pindialog {

/// Asks for the PIN, or with `create` for a new one twice. `note` stands over the boxes: a wrong PIN, or why a PIN
/// is needed. Empty when cancelled, otherwise a valid PIN or passphrase.
QString ask(QWidget *parent, const QString &note, bool create);

/// Makes unlock::Manager use it.
void install();

}  // namespace pindialog
