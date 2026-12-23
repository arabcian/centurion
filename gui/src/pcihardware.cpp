#include "pcihardware.h"

#include "diagsources.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QRegularExpression>

namespace pcihardware {
namespace {
class Text { Q_DECLARE_TR_FUNCTIONS(PciHardware) };

/// A PCI address in the form sysfs uses.
bool isAddress(const QString &name) {
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{4,8}:[0-9a-f]{2}:[0-9a-f]{2}\\.[0-7]$"));
    return pattern.match(name).hasMatch();
}

Function function(const QString &dir) {
    const auto read = [&](const char *file) { return diagsrc::read(dir + QLatin1String(file), 256); };
    const QString cls = read("/class");
    Function out;
    out.address = QFileInfo(dir).fileName();
    out.type = diagsrc::pciClassName(cls);
    out.driver = QFileInfo(QFileInfo(dir + QStringLiteral("/driver")).canonicalFilePath()).fileName();
    out.node = (diagsrc::dir(dir + QStringLiteral("/nvme")) + diagsrc::dir(dir + QStringLiteral("/net"))).value(0);
    // A drive names itself; pci.ids often knows only its controller chip.
    if (out.node.startsWith(QLatin1String("nvme"))) out.name = diagsrc::read(dir + QStringLiteral("/nvme/") + out.node + QStringLiteral("/model"), 256);
    if (out.name.isEmpty()) out.name = diagsrc::pciName(read("/vendor"), read("/device"), cls);
    return out;
}

/// Everything below a bridge. `depth` bounds nested switches (Thunderbolt docks).
void collect(const QString &dir, QList<Function> &out, int depth) {
    if (depth == 0 || !diagsrc::read(dir + QStringLiteral("/class"), 16).startsWith(QLatin1String("0x0604"))) {
        out << function(dir);
        return;
    }
    for (const auto &child : diagsrc::dir(dir))
        if (isAddress(child)) collect(dir + QLatin1Char('/') + child, out, depth - 1);
}
}

QList<Function> behind(const QString &id, const QString &root) {
    static const QRegularExpression controller(QStringLiteral("^nvme[0-9]+$"));
    const QString name = id.section(QLatin1Char('/'), 0, 0);
    const QString path = isAddress(name) ? root + QStringLiteral("/sys/bus/pci/devices/") + name
        : controller.match(name).hasMatch() ? root + QStringLiteral("/sys/class/nvme/") + name + QStringLiteral("/device") : QString();
    const QString dir = path.isEmpty() ? QString() : QFileInfo(path).canonicalFilePath();
    if (dir.isEmpty()) return {};
    QList<Function> out;
    collect(dir, out, 8);
    if (out.isEmpty()) out << function(dir);
    return out;
}

QString title(const QList<Function> &functions) {
    QStringList names;
    for (const auto &f : functions) {
        // Functions 1–7 are extras of the device that function 0 names. They count only without it.
        if (functions.size() > 1 && !f.address.endsWith(QLatin1String(".0"))
            && std::any_of(functions.cbegin(), functions.cend(), [&](const Function &g) { return g.address == f.address.chopped(1) + QLatin1Char('0'); })) continue;
        names << (f.node.isEmpty() ? f.name : QStringLiteral("%1 (%2)").arg(f.name, f.node));
    }
    if (functions.size() == 1 && functions.first().type == diagsrc::pciClassName(QStringLiteral("0x0604"))) return Text::tr("Port without a connected device");
    return names.join(QStringLiteral(" + "));
}
}
