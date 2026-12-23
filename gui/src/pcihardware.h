#pragma once
// Which hardware is behind a PCI address or an NVMe controller. sysfs and pci.ids only: nothing here wakes a device.
#include <QList>
#include <QString>

namespace pcihardware {
struct Function {
    QString address, name; // "0000:02:00.0", "Samsung SSD 990 PRO 2TB"
    QString type;          // "NVMe drive"
    QString driver, node;  // "nvme", "nvme0"; empty = none
};
/// `id` is a setting of health-reader testing_knobs: "0000:02:00.0", "0000:02:00.0/l1_aspm" or "nvme0". For a port or bridge
/// these are the functions connected to it, or the port itself when nothing is. Empty for anything else.
QList<Function> behind(const QString &id, const QString &root = {});
/// One line for them, without the companion functions (a GPU's HDMI audio). Empty when nothing is known.
QString title(const QList<Function> &functions);
inline QString title(const QString &id, const QString &root = {}) { return title(behind(id, root)); }
}
