#pragma once
// An update can change what root approves from a preset's values: a setting renamed or retired, a new limit or
// safety rule, a new way to identify a storage device. The approved copy root keeps (/etc/centurion/presets) then
// no longer matches what this version would approve, and applying it can be refused or leave settings out.
// tune-helper's read-only "preset_check" (any user, no password) reports those copies. Until the user approves
// them again, OptimizeTab::storeFresh treats them as not approved, so no list shows them as [Approved].
#include <QByteArray>
#include <QList>
#include <QString>
#include <functional>

class QObject;
class QWidget;

namespace presetapprovals {
struct Stale {
    QString name;
    QString reason;  // tune-helper's words
};

/// Runs the check as the user and calls `done` on the GUI thread (also when the check could not run).
void check(QObject *context, std::function<void()> done = {});
/// True when `storeBytes` is exactly the approved copy of `name` the last check found stale: a copy approved
/// since then is a different file and counts as approved again.
bool stale(const QString &name, const QByteArray &storeBytes);
/// The stale copies the last check found.
QList<Stale> list();
/// Lists them with the steps to approve them again. `openOptimizations` opens the tab.
void showList(QWidget *parent, std::function<void()> openOptimizations);
}  // namespace presetapprovals
