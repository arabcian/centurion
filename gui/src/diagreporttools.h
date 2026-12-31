#pragma once
// The windows a table of a diagnostic report opens: the device tree, the ACPI events and the USB PD profiles.
// All of them show the captured report; only the ACPI window also listens, while it is open.
#include "diagnostictools.h"

#include <QJsonObject>

#include <memory>

class QLabel;
class QWidget;

namespace diagtools {

/// A paragraph of a report: plain, wrapped, selectable. `tone` as in the style sheet ("muted", "dim").
QLabel *text(const QString &s, const char *tone = nullptr);
/// `state`: what was open and selected last time; `requestedKey`: the row to show.
void exploreHardware(QWidget *owner, diag::Table table, std::shared_ptr<QJsonObject> state, QString requestedKey);
void inspectAcpiNotifications(QWidget *owner, const diag::Table &inventory, std::shared_ptr<QJsonObject> state);
void inspectPd(QWidget *parent, const diag::Table &ports, const diag::Table &profiles, const diag::Table &supplies);

}  // namespace diagtools
