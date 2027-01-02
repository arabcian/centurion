#pragma once
// What this computer is, for the System Information page: one section per area, one line per fact.
// Only sysfs, procfs and pci.ids are read. No program is started and no sleeping device is woken: a PCI function
// is described by the identifiers the kernel keeps in memory, never by its configuration space or its driver's meters.
#include <QList>
#include <QString>

namespace systeminfo {

struct Row {
    QString label, value;
    bool local = false;   // names this machine or its network (addresses): shown, but left out of the copied text
    bool warn = false;    // worth a look, such as an almost full file system
    QString copyLabel = {};  // used in the copied text instead of `label` (a mount path can name the user and the disk)
    bool operator==(const Row &) const = default;
};
struct Section {
    QString key, title;   // key is stable: "computer", "system", "cpu", "memory" …
    QList<Row> rows;
    bool operator==(const Section &) const = default;
};

/// Every section that has something to say, in display order. Reads files and asks each local file system for its
/// size: call it from a worker thread. `root` replaces "/" in tests; without it the shared readers of sysinfo.h
/// add the processor, the firmware and the battery.
QList<Section> collect(const QString &root = {});

/// The sections as plain text, without the rows marked local.
QString toText(const QList<Section> &sections);

/// Mounted local file systems: one mount point per device, the shortest one. Network, FUSE and image mounts are left out,
/// because asking an unreachable server for its size can block for minutes.
struct Mount { QString device, point, type; bool operator==(const Mount &) const = default; };
QList<Mount> localMounts(const QString &mountinfo);

/// "2.0 TB", in the decimal units printed on a drive.
QString size(quint64 bytes);

}  // namespace systeminfo
