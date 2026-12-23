#pragma once
// An update can change what root approves from a preset's values: a setting renamed or retired, a new limit or
// safety rule, a new way to identify a storage device. The approved copy root keeps (/etc/centurion/presets) then
// no longer matches what this version would approve, and applying it can be refused or leave settings out.
// tune-helper's read-only "preset_check" reports whether the exact copy is current, stale or unknown.
#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

class QObject;
class QWidget;

namespace presetapprovals {
enum class CheckResult { Complete, Partial, Failed };
enum class CopyStatus { Current, Stale, Unknown };

/// Runs the check as the user and reports the outcome on the GUI thread.
void check(QObject *context, std::function<void(CheckResult)> done);
/// Display status for the exact bytes from the most recent check.
CopyStatus status(const QString &name, const QByteArray &storeBytes);
/// Retains known application blocks when a later scan fails.
bool stale(const QString &name, const QByteArray &storeBytes);
/// Why the copy from the most recent check is not current, for the user. Empty: it is, or it was not checked.
QString reason(const QString &name);
/// Copies from the most recent check that are not current (stale or unreadable).
QStringList notCurrent();
/// The startup preset's own copy (tune-boot.json), which approving the preset again does not renew.
struct BootCopy {
    bool set = false;
    QString preset;
    QString reason;  // not empty: not current
};
BootCopy boot();

/// Something that waits for the user's approval.
struct Waiting {
    enum Kind { Preset, Startup, Scene, CpuTrial } kind = Preset;
    QString name, reason, usedBy;
};
struct Report {
    QList<Waiting> waiting;
    QStringList notes;  // what could not be checked
};
using Collect = std::function<void(std::function<void(const Report &)>)>;

/// The list of everything waiting for approval, with the steps to approve it. `openPage` gets the page id: "Optimizations", "Scenes"
/// or "Ryzen Curve". With `onlyIfWaiting` the window opens only when `collect` finds something, otherwise at once.
void showList(QWidget *parent, Collect collect, std::function<void(const QString &page)> openPage, bool onlyIfWaiting = false);
}  // namespace presetapprovals
