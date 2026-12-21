#pragma once
// An update can change what root approves from a preset's values: a setting renamed or retired, a new limit or
// safety rule, a new way to identify a storage device. The approved copy root keeps (/etc/centurion/presets) then
// no longer matches what this version would approve, and applying it can be refused or leave settings out.
// tune-helper's read-only "preset_check" reports whether the exact copy is current, stale or unknown.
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

enum class CheckResult { Complete, Partial, Failed };
enum class CopyStatus { Current, Stale, Unknown };

/// Runs the check as the user and reports the outcome on the GUI thread.
void check(QObject *context, std::function<void(CheckResult)> done);
/// Display status for the exact bytes from the most recent check.
CopyStatus status(const QString &name, const QByteArray &storeBytes);
/// Retains known application blocks when a later scan fails.
bool stale(const QString &name, const QByteArray &storeBytes);
/// Verified stale copies from the most recent check.
QList<Stale> list();
/// Lists them with the steps to approve them again. `openOptimizations` opens the tab.
void showList(QWidget *parent, std::function<void()> openOptimizations);
}  // namespace presetapprovals
