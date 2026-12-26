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
    bool approvable = false;  // its values are at hand: they can be approved from the list, without applying them
};
struct Report {
    QList<Waiting> waiting;
    QStringList notes;  // what could not be checked
};
/// What the list can do; every one is needed.
struct Actions {
    std::function<void(std::function<void(const Report &)>)> collect;
    /// Gets the page id: "Optimizations", "Scenes" or "Ryzen Curve".
    std::function<void(const QString &page)> openPage;
    /// Shows the values of these presets over `window` and approves the ones the user confirms, then calls `done`
    /// with what went wrong (empty: nothing). A user who cancels gets no call.
    std::function<void(QWidget *window, const QStringList &names, std::function<void(const QString &error)> done)> approve;
};

/// The list of everything waiting for approval, with the steps to approve it (non-modal; an open one is raised).
/// With `onlyIfWaiting` the window opens only when `collect` finds something, otherwise at once.
void showList(QWidget *parent, const Actions &actions, bool onlyIfWaiting = false);
}  // namespace presetapprovals
