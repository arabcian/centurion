#include "systeminfo.h"

#include "diagsources.h"
#include "sysinfo.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QLocale>
#include <QNetworkInterface>
#include <QRegularExpression>
#include <algorithm>
#include <sys/statvfs.h>

namespace systeminfo {
namespace {

QString tr(const char *text) { return QCoreApplication::translate("systeminfo", text); }

QString read(const QString &path, qint64 max = 4096) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(max)).trimmed() : QString();
}

QString linkName(const QString &path) {
    const QString target = QFile::symLinkTarget(path);
    return target.isEmpty() ? QString() : QFileInfo(target).fileName();
}

struct Builder {
    Section section;
    void add(const QString &label, const QString &value, bool local = false, bool warn = false) {
        if (!value.isEmpty()) section.rows.append({label, value, local, warn});
    }
    void add(const QString &label, const sysinfo::Opt &value) { add(label, value.value_or(QString())); }
};

/// KEY=value of an os-release file; the value may be quoted.
QString osRelease(const QString &text, const QString &key) {
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (!line.startsWith(key + QLatin1Char('='))) continue;
        QString value = line.mid(key.size() + 1).trimmed();
        if (value.size() >= 2 && (value.front() == QLatin1Char('"') || value.front() == QLatin1Char('\'')) && value.back() == value.front())
            value = value.mid(1, value.size() - 2);
        return value;
    }
    return {};
}

/// Bytes of a "Name:   123 kB" line of /proc/meminfo; -1 when it is missing.
qint64 memoryValue(const QString &meminfo, const QString &name) {
    const QRegularExpression line(QStringLiteral("^%1:\\s+(\\d+) kB").arg(name), QRegularExpression::MultilineOption);
    const auto match = line.match(meminfo);
    return match.hasMatch() ? match.captured(1).toLongLong() * 1024 : -1;
}

/// Memory is counted in binary units, as the kernel and the module labels do.
QString memorySize(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat); }

Section computer(const QString &root) {
    Builder b{{QStringLiteral("computer"), tr("Computer"), {}}};
    if (root.isEmpty()) {
        b.add(tr("Model"), sysinfo::systemInfo());
        b.add(QStringLiteral("BIOS"), sysinfo::biosInfo());
        b.add(tr("EC firmware"), sysinfo::dmiClean(QStringLiteral("ec_firmware_release")));
        b.add(tr("Board"), sysinfo::dmiClean(QStringLiteral("board_name")));
    }
    const bool uefi = QFileInfo::exists(root + QStringLiteral("/sys/firmware/efi"));
    b.add(tr("Start mode"), uefi ? QStringLiteral("UEFI") : tr("Legacy BIOS"));
    if (uefi) {
        // Four bytes of attributes, then the value.
        QFile f(root + QStringLiteral("/sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c"));
        const QByteArray state = f.open(QIODevice::ReadOnly) ? f.read(8) : QByteArray();
        b.add(tr("Secure Boot"), state.size() < 5 ? tr("Unknown") : state.at(4) ? tr("On") : tr("Off"));
    }
    return b.section;
}

Section operatingSystem(const QString &root) {
    Builder b{{QStringLiteral("system"), tr("Operating System"), {}}};
    QString release = read(root + QStringLiteral("/etc/os-release"));
    if (release.isEmpty()) release = read(root + QStringLiteral("/usr/lib/os-release"));
    QString name = osRelease(release, QStringLiteral("PRETTY_NAME"));
    if (name.isEmpty()) name = osRelease(release, QStringLiteral("NAME"));
    b.add(tr("Distribution"), name);
    b.add(tr("Kernel"), read(root + QStringLiteral("/proc/sys/kernel/osrelease")));
    if (root.isEmpty()) {
        b.add(tr("Scheduler"), sysinfo::schedulerSummary());
        b.add(tr("Desktop"), qEnvironmentVariable("XDG_CURRENT_DESKTOP").replace(QLatin1Char(':'), QStringLiteral(" · ")));
        const QString session = qEnvironmentVariable("XDG_SESSION_TYPE");
        b.add(tr("Session"), session == QLatin1String("wayland") ? QStringLiteral("Wayland") : session == QLatin1String("x11") ? QStringLiteral("X11") : session);
    }
    const double up = read(root + QStringLiteral("/proc/uptime")).section(QLatin1Char(' '), 0, 0).toDouble();
    if (up > 0) b.add(tr("Running for"), diagsrc::duration(qint64(up)));
    return b.section;
}

Section processor() {
    Builder b{{QStringLiteral("cpu"), tr("Processor"), {}}};
    b.add(tr("Model"), sysinfo::cpuModel());
    b.add(tr("Layout"), sysinfo::cpuLayout());
    b.add(tr("Power policy"), sysinfo::cpuPowerSummary());
    b.add(tr("Microcode"), [] {
        static const QRegularExpression line(QStringLiteral("^microcode\\s*:\\s*(\\S+)"), QRegularExpression::MultilineOption);
        return line.match(read(QStringLiteral("/proc/cpuinfo"))).captured(1);
    }());
    return b.section;
}

Section memory(const QString &root) {
    Builder b{{QStringLiteral("memory"), tr("Memory"), {}}};
    const QString info = read(root + QStringLiteral("/proc/meminfo"), 16384);
    const qint64 total = memoryValue(info, QStringLiteral("MemTotal")), available = memoryValue(info, QStringLiteral("MemAvailable"));
    const qint64 swap = memoryValue(info, QStringLiteral("SwapTotal")), swapFree = memoryValue(info, QStringLiteral("SwapFree"));
    if (total > 0) b.add(tr("Total"), memorySize(total));
    if (total > 0 && available >= 0)
        b.add(tr("In use"), tr("%1 (%2%)").arg(memorySize(total - available)).arg(qRound(100.0 * double(total - available) / double(total))), false, available * 20 < total);
    if (swap == 0) b.add(tr("Swap"), tr("None"));
    else if (swap > 0 && swapFree >= 0) b.add(tr("Swap"), tr("%1 of %2 used").arg(memorySize(swap - swapFree), memorySize(swap)));
    if (root.isEmpty()) b.add(tr("Policy"), sysinfo::memoryPolicy());
    return b.section;
}

Section graphics(const QString &root) {
    Builder b{{QStringLiteral("graphics"), tr("Graphics"), {}}};
    if (root.isEmpty()) b.add(tr("Mode"), sysinfo::gpuMode());
    const QDir devices(root + QStringLiteral("/sys/bus/pci/devices"));
    QStringList discrete, other;
    for (const QString &name : devices.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString path = devices.filePath(name) + QLatin1Char('/');
        const QString pciClass = read(path + QStringLiteral("class"));
        if (!pciClass.startsWith(QLatin1String("0x03"))) continue;
        const QString vendor = read(path + QStringLiteral("vendor"));
        QStringList facts{diagsrc::pciName(vendor, read(path + QStringLiteral("device")), pciClass)};
        const QString driver = linkName(path + QStringLiteral("driver"));
        facts << (driver.isEmpty() ? tr("no driver") : driver);
        const QString state = read(path + QStringLiteral("power/runtime_status"));
        if (state == QLatin1String("suspended")) facts << tr("asleep");
        else if (state == QLatin1String("active")) facts << tr("awake");
        (vendor == QLatin1String("0x10de") ? discrete : other) << facts.join(QStringLiteral(" · "));
    }
    const bool nvidia = !discrete.isEmpty();
    // Next to an NVIDIA GPU the one other GPU is the processor's own; without one the class does not tell.
    for (const QString &gpu : std::as_const(other)) b.add(nvidia && other.size() == 1 ? tr("Integrated") : tr("GPU"), gpu);
    for (const QString &gpu : std::as_const(discrete)) b.add(tr("Discrete"), gpu);
    if (nvidia) {
        const QString version = read(root + QStringLiteral("/sys/module/nvidia/version"));
        b.add(tr("NVIDIA driver"), version.isEmpty() ? tr("Not loaded") : version);
    }
    return b.section;
}

// The usual system mount points are named as they are; any other path keeps only where it hangs.
QString copiedMountPoint(const QString &point) {
    static const QStringList usual{"/", "/boot", "/boot/efi", "/efi", "/home", "/nix", "/nix/store", "/opt", "/srv", "/tmp", "/usr", "/var", "/var/cache", "/var/log"};
    if (usual.contains(point)) return point;
    for (const auto *base : {"/run/media/", "/media/", "/mnt/", "/home/"})
        if (point.startsWith(QLatin1String(base))) return QLatin1String(base) + QStringLiteral("…");
    return QStringLiteral("/…");
}

Section drives(const QString &root) {
    Builder b{{QStringLiteral("drives"), tr("Drives"), {}}};
    const QDir blocks(root + QStringLiteral("/sys/block"));
    static const QRegularExpression virtualDisk(QStringLiteral("^(loop|ram|zram|dm-|md|sr|fd|nbd|zd)"));
    for (const QString &name : blocks.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (virtualDisk.match(name).hasMatch()) continue;
        const QString path = blocks.filePath(name) + QLatin1Char('/');
        const quint64 sectors = read(path + QStringLiteral("size")).toULongLong();
        if (!sectors) continue;  // an empty card reader
        QStringList facts{size(sectors * 512)};
        const QString model = read(path + QStringLiteral("device/model")).simplified();
        if (!model.isEmpty()) facts.prepend(model);
        facts << (name.startsWith(QLatin1String("nvme")) ? QStringLiteral("NVMe")
                  : read(path + QStringLiteral("removable")) == QLatin1String("1") ? tr("removable")
                  : read(path + QStringLiteral("queue/rotational")) == QLatin1String("1") ? tr("hard disk") : tr("SSD"));
        const QString firmware = read(path + QStringLiteral("device/firmware_rev"));
        if (!firmware.isEmpty()) facts << tr("firmware %1").arg(firmware);
        b.add(name, facts.join(QStringLiteral(" · ")));
    }
    for (const Mount &m : localMounts(read(root + QStringLiteral("/proc/self/mountinfo"), 1 << 20))) {
        struct statvfs fs{};
        if (::statvfs(QFile::encodeName(m.point).constData(), &fs) != 0 || !fs.f_blocks) continue;
        const quint64 unit = fs.f_frsize, used = (fs.f_blocks - fs.f_bfree) * unit, room = used + fs.f_bavail * unit;
        if (!room) continue;
        const int percent = qRound(100.0 * double(used) / double(room));
        b.add(m.point, tr("%1 of %2 used (%3%) · %4").arg(size(used), size(room)).arg(percent).arg(m.type), false, percent >= 90);
        b.section.rows.last().copyLabel = copiedMountPoint(m.point);
    }
    return b.section;
}

Section network(const QString &root) {
    Builder b{{QStringLiteral("network"), tr("Network"), {}}};
    const QDir net(root + QStringLiteral("/sys/class/net"));
    for (const QString &name : net.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString path = net.filePath(name) + QLatin1Char('/');
        if (!QFileInfo::exists(path + QStringLiteral("device"))) continue;  // bridges, tunnels, containers
        const bool wifi = QFileInfo::exists(path + QStringLiteral("wireless")) || QFileInfo::exists(path + QStringLiteral("phy80211"));
        QStringList facts;
        const QString vendor = read(path + QStringLiteral("device/vendor")), device = read(path + QStringLiteral("device/device"));
        if (vendor.startsWith(QLatin1String("0x")) && !device.isEmpty())
            facts << diagsrc::pciName(vendor, device, wifi ? QStringLiteral("0x028000") : QStringLiteral("0x020000"));
        const QString driver = linkName(path + QStringLiteral("device/driver"));
        if (!driver.isEmpty()) facts << driver;
        const bool up = read(path + QStringLiteral("operstate")) == QLatin1String("up");
        const int speed = up ? read(path + QStringLiteral("speed")).toInt() : 0;
        facts << (!up ? tr("not connected") : speed > 0 ? tr("connected at %1 Mbit/s").arg(speed) : tr("connected"));
        b.add(wifi ? tr("Wi-Fi (%1)").arg(name) : tr("Ethernet (%1)").arg(name), facts.join(QStringLiteral(" · ")));
        if (!up || !root.isEmpty()) continue;
        QStringList addresses;
        for (const auto &entry : QNetworkInterface::interfaceFromName(name).addressEntries())
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol) addresses << entry.ip().toString();
        b.add(tr("Address"), addresses.join(QStringLiteral(" · ")), true);
    }
    return b.section;
}

Section battery() {
    Builder b{{QStringLiteral("battery"), tr("Battery"), {}}};
    if (!sysinfo::batteryPresent()) return b.section;
    const auto state = sysinfo::batteryState();
    if (!state.present) return b.section;
    const QString status = state.status == QLatin1String("Charging") ? tr("Charging") : state.status == QLatin1String("Discharging") ? tr("Discharging")
                         : state.status == QLatin1String("Full") ? tr("Full") : state.status == QLatin1String("Not charging") ? tr("Not charging") : state.status;
    QStringList charge;
    if (state.capacity >= 0) charge << QStringLiteral("%1%").arg(state.capacity);
    if (!status.isEmpty()) charge << status;
    b.add(tr("Charge"), charge.join(QStringLiteral(" · ")));
    const QLocale locale;
    if (state.fullWh > 0 && state.designWh > 0) {
        const double health = 100.0 * state.fullWh / state.designWh;
        b.add(tr("Health"), QStringLiteral("%1%").arg(qRound(health)), false, health < 80);
        b.add(tr("Capacity"), tr("%1 Wh of %2 Wh when new").arg(locale.toString(state.fullWh, 'f', 1), locale.toString(state.designWh, 'f', 1)));
    } else if (state.fullWh > 0) b.add(tr("Capacity"), tr("%1 Wh").arg(locale.toString(state.fullWh, 'f', 1)));
    if (state.cycles > 0) b.add(tr("Charge cycles"), QString::number(state.cycles));
    return b.section;
}

}  // namespace

QString size(quint64 bytes) { return QLocale().formattedDataSize(qint64(bytes), bytes >= 1000000000000ULL ? 1 : 0, QLocale::DataSizeSIFormat); }

QList<Mount> localMounts(const QString &mountinfo) {
    const auto unescape = [](QString text) {
        static const QRegularExpression octal(QStringLiteral("\\\\([0-7]{3})"));
        for (auto match = octal.match(text); match.hasMatch(); match = octal.match(text, match.capturedStart() + 1))
            text.replace(match.capturedStart(), 4, QChar(ushort(match.captured(1).toUShort(nullptr, 8))));
        return text;
    };
    static const QStringList images{QStringLiteral("squashfs"), QStringLiteral("iso9660"), QStringLiteral("udf"), QStringLiteral("erofs")};
    QList<Mount> out;
    for (const QString &line : mountinfo.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        // "36 35 98:0 /root /mount/point options optional… - type source superoptions"
        const auto fields = line.section(QStringLiteral(" - "), 0, 0).split(QLatin1Char(' '));
        const auto source = line.section(QStringLiteral(" - "), 1).split(QLatin1Char(' '));
        if (fields.size() < 5 || source.size() < 2) continue;
        const QString type = source.at(0), device = unescape(source.at(1));
        if (!device.startsWith(QLatin1String("/dev/")) || device.startsWith(QLatin1String("/dev/loop")) || images.contains(type) || type.startsWith(QLatin1String("fuse"))) continue;
        const Mount mount{device, unescape(fields.at(4)), type};
        const auto same = std::find_if(out.begin(), out.end(), [&](const Mount &m) { return m.device == device; });
        if (same == out.end()) out << mount;
        else if (mount.point.size() < same->point.size()) *same = mount;
    }
    std::sort(out.begin(), out.end(), [](const Mount &a, const Mount &b) { return a.point < b.point; });
    return out;
}

QList<Section> collect(const QString &root) {
    QList<Section> all{computer(root), operatingSystem(root)};
    if (root.isEmpty()) all << processor();
    all << memory(root) << graphics(root) << drives(root) << network(root);
    if (root.isEmpty()) all << battery();
    all.removeIf([](const Section &s) { return s.rows.isEmpty(); });
    return all;
}

QString toText(const QList<Section> &sections) {
    QStringList out;
    for (const Section &s : sections) {
        QStringList lines{s.title};
        for (const Row &row : s.rows) if (!row.local) lines << QStringLiteral("  %1: %2").arg(row.copyLabel.isEmpty() ? row.label : row.copyLabel, row.value);
        if (lines.size() > 1) out << lines.join(QLatin1Char('\n'));
    }
    return out.join(QStringLiteral("\n\n")) + QLatin1Char('\n');
}

}  // namespace systeminfo
