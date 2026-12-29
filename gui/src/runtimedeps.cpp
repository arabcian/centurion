#include "runtimedeps.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringList>

namespace {
struct RuntimeDeps { Q_DECLARE_TR_FUNCTIONS(RuntimeDeps) };

QByteArray bytes(const QString &path, qint64 max = 8 << 20) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.read(max) : QByteArray();
}
QString line(const QString &path) { return QString::fromUtf8(bytes(path, 4096)).trimmed(); }
QString existing(const QString &path) { return QFileInfo::exists(path) ? path : QString(); }

// The first of these programs. A desktop session's PATH often lacks the sbin directories.
QString program(const QStringList &names) {
    for (const QString &name : names) {
        QString path = QStandardPaths::findExecutable(name);
        if (path.isEmpty())
            path = QStandardPaths::findExecutable(name, {QStringLiteral("/usr/local/sbin"), QStringLiteral("/usr/sbin"), QStringLiteral("/sbin")});
        if (!path.isEmpty()) return path;
    }
    return {};
}

bool sameWordSize(const QString &path) {
    const QByteArray head = bytes(path, 5);
    return head.size() == 5 && head.startsWith("\x7f" "ELF") && head[4] == (sizeof(void *) == 8 ? 2 : 1);
}

// A display adapter (PCI class 03) of this vendor; sysfs answers from its cache, a sleeping GPU stays asleep.
bool gpuOf(const char *vendor) {
    const QDir pci(QStringLiteral("/sys/bus/pci/devices"));
    for (const QString &dev : pci.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (line(pci.filePath(dev) + QStringLiteral("/vendor")) == QLatin1String(vendor) &&
            line(pci.filePath(dev) + QStringLiteral("/class")).startsWith(QLatin1String("0x03"))) return true;
    return false;
}

class Kernel {
public:
    Kernel() {
        const QString dir = QStringLiteral("/lib/modules/") + line(QStringLiteral("/proc/sys/kernel/osrelease"));
        available_ = bytes(dir + QStringLiteral("/modules.dep"));
        builtin_ = bytes(dir + QStringLiteral("/modules.builtin"));
    }
    // Every one of `names`: loaded, part of the kernel, or installed for it. Empty when one is absent.
    QString all(const QStringList &names) const {
        QString state;
        for (const QString &name : names) {
            const QString one = module(name);
            if (one.isEmpty()) return {};
            if (state.isEmpty() || !QFileInfo::exists(QStringLiteral("/sys/module/") + name)) state = one;
        }
        return state;
    }
    QString any(const QStringList &names) const {
        for (const QString &name : names)
            if (const QString one = module(name); !one.isEmpty()) return QStringLiteral("%1 · %2").arg(name, one);
        return {};
    }
private:
    QString module(const QString &name) const {
        const QString live = QStringLiteral("/sys/module/") + name;
        if (runtimedeps::listsModule(builtin_, name)) return RuntimeDeps::tr("built into the kernel");
        if (QFileInfo::exists(live)) {
            const QString version = line(live + QStringLiteral("/version"));
            return version.isEmpty() ? RuntimeDeps::tr("loaded") : RuntimeDeps::tr("loaded, version %1").arg(version);
        }
        return runtimedeps::listsModule(available_, name) ? RuntimeDeps::tr("installed, not loaded") : QString();
    }
    QByteArray available_, builtin_;
};
}  // namespace

namespace runtimedeps {

QString libraryInCache(const QByteArray &cache, const QString &soname) {
    // The cache ends in NUL-terminated strings: the names and the full paths of every library.
    const QByteArray needle = '/' + soname.toUtf8() + '\0';
    for (qsizetype at = cache.indexOf(needle); at >= 0; at = cache.indexOf(needle, at + 1)) {
        const qsizetype start = at == 0 ? 0 : cache.lastIndexOf('\0', at - 1) + 1;
        const QString path = QString::fromUtf8(cache.mid(start, at + needle.size() - 1 - start));
        if (path.startsWith(QLatin1Char('/')) && sameWordSize(path)) return path;
    }
    return {};
}

bool listsModule(const QByteArray &modules, const QString &module) {
    const QString dashed = QString(module).replace(QLatin1Char('_'), QLatin1Char('-'));
    for (const QString &name : {module, dashed})
        if (modules.contains('/' + name.toUtf8() + ".ko")) return true;
    return false;
}

QList<Dependency> scan() {
    using enum Need;
    const Kernel kernel;
    const QByteArray cache = bytes(QStringLiteral("/etc/ld.so.cache"), 32 << 20);
    const auto library = [&cache](const char *soname) {
        QString path = libraryInCache(cache, QString::fromLatin1(soname));
        for (const char *dir : {"/usr/lib64/", "/usr/lib/", "/lib64/", "/lib/"}) {
            if (!path.isEmpty()) break;
            const QString there = QLatin1String(dir) + QLatin1String(soname);
            if (sameWordSize(there)) path = there;
        }
        return path;
    };
    const QByteArray cpu = bytes(QStringLiteral("/proc/cpuinfo"), 4096);
    const bool amdCpu = cpu.contains("AuthenticAMD"), intelCpu = cpu.contains("GenuineIntel");
    const bool nvidia = gpuOf("0x10de"), amdGpu = gpuOf("0x1002");
    const auto say = [](const char *text) { return RuntimeDeps::tr(text); };
    const auto g = [](const char *name) { return QString::fromLatin1(name); };

    QList<Dependency> out;
    const auto add = [&out](Need need, const QString &glyph, const QString &name, const QString &found, const QString &purpose, bool relevant = true) {
        out.append({name, need, glyph, purpose, found, relevant});
    };

    add(Required, g("display"), QStringLiteral("Qt 6"), QStringLiteral("%1 · %2").arg(QString::fromLatin1(qVersion()), library("libQt6Widgets.so.6")),
        say(QT_TRANSLATE_NOOP("RuntimeDeps", "The whole interface")));
    add(Required, g("lock"), QStringLiteral("polkit (pkexec)"), program({g("pkexec")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Every action that needs root")));
    add(Required, g("power"), QStringLiteral("platform_profile"), existing(QStringLiteral("/sys/firmware/acpi/platform_profile")),
        say(QT_TRANSLATE_NOOP("RuntimeDeps", "Power profiles")));

    add(Recommended, g("limit"), QStringLiteral("lenovo-wmi-gamezone"), kernel.all({g("lenovo_wmi_gamezone")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Firmware limits, fans")));
    add(Recommended, g("chip"), QStringLiteral("lenovo-wmi-other"), kernel.all({g("lenovo_wmi_other")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Firmware attributes")));
    add(Recommended, g("battery"), QStringLiteral("ideapad_laptop"), kernel.all({g("ideapad_laptop")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Battery, device switches")));
    add(Recommended, g("fan"), QStringLiteral("acpi_call"), kernel.all({g("acpi_call")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "GPU limits, fan curve, GPU mode, EC temperatures")));
    add(Recommended, g("cores"), QStringLiteral("ryzen_smu"), kernel.all({g("ryzen_smu")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Ryzen Curve, live memory timings")), amdCpu);
    add(Recommended, g("temp"), QStringLiteral("zenpower / zenergy"), kernel.any({g("zenpower"), g("zenergy")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Extra CPU sensors")), amdCpu);
    add(Recommended, g("cores"), QStringLiteral("msr"), kernel.all({g("msr")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Intel Undervolt")), intelCpu);
    add(Recommended, g("card"), QStringLiteral("NVIDIA NVML"), library("libnvidia-ml.so.1"), say(QT_TRANSLATE_NOOP("RuntimeDeps", "NVIDIA Curve, GPU readings")), nvidia);
    add(Recommended, g("card"), QStringLiteral("amdgpu"), kernel.all({g("amdgpu")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "AMD GPU page")), amdGpu);
    add(Recommended, g("memory"), QStringLiteral("efivarfs"), existing(QStringLiteral("/sys/firmware/efi/efivars")), say(QT_TRANSLATE_NOOP("RuntimeDeps", "BIOS memory timings")));
    add(Recommended, g("lock"), QStringLiteral("logind / elogind"), program({g("loginctl")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Lighting without a password, screen brightness")));
    add(Recommended, g("keyboard"), QStringLiteral("libxkbcommon"), library("libxkbcommon.so.0"), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Keyboard layout in Lighting")));
    add(Recommended, g("shield"), QStringLiteral("nftables (nft)"), program({g("nft")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Network Protection")));
    add(Recommended, g("shield"), QStringLiteral("nf_tables, nfnetlink_queue, nf_conntrack"), kernel.all({g("nf_tables"), g("nfnetlink_queue"), g("nf_conntrack")}),
        say(QT_TRANSLATE_NOOP("RuntimeDeps", "Network Protection: kernel support")));
    add(Recommended, g("temp"), QStringLiteral("lm-sensors (sensors)"), program({g("sensors")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: Sensors")));
    add(Recommended, g("chip"), QStringLiteral("dmidecode"), program({g("dmidecode")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: DMI")));
    add(Recommended, g("link"), QStringLiteral("pciutils (lspci)"), program({g("lspci")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: PCI, PCIe detail")));
    add(Recommended, g("usb"), QStringLiteral("usbutils (lsusb)"), program({g("lsusb")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: USB")));
    add(Recommended, g("disk"), QStringLiteral("smartmontools (smartctl)"), program({g("smartctl")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Drive Health")));
    add(Recommended, g("disk"), QStringLiteral("nvme-cli (nvme)"), program({g("nvme")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "NVMe health and thermal limits")));
    add(Recommended, g("archive"), QStringLiteral("GNU tar"), program({g("tar")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Backups")));

    add(Optional, g("archive"), QStringLiteral("pigz / gzip"), program({g("pigz"), g("gzip")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Backup compression")));
    add(Optional, g("archive"), QStringLiteral("zstd / xz"), program({g("zstd"), g("xz")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Backup compression")));
    add(Optional, g("lock"), QStringLiteral("age"), program({g("age")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Encrypted backups")));
    add(Optional, g("clock"), QStringLiteral("cpupower"), program({g("cpupower")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: CPU")));
    add(Optional, g("memory"), QStringLiteral("numactl"), program({g("numactl")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: Memory")));
    add(Optional, g("memory"), QStringLiteral("memtester"), program({g("memtester")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Memory test")));
    add(Optional, g("chip"), QStringLiteral("fwupd (fwupdmgr)"), program({g("fwupdmgr")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Firmware updates")));
    add(Optional, g("lock"), QStringLiteral("mokutil"), program({g("mokutil")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Secure Boot state")));
    add(Optional, g("card"), QStringLiteral("Vulkan loader"), library("libvulkan.so.1"), say(QT_TRANSLATE_NOOP("RuntimeDeps", "GPU test")));
    add(Optional, g("card"), QStringLiteral("vulkan-tools (vulkaninfo)"), program({g("vulkaninfo")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: Graphics")));
    add(Optional, g("card"), QStringLiteral("mesa-utils (glxinfo)"), program({g("glxinfo")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "System Tools: Graphics")));
    add(Optional, g("wifi"), QStringLiteral("iw"), program({g("iw")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Wi-Fi details")));
    add(Optional, g("globe"), QStringLiteral("ethtool"), program({g("ethtool")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Network adapter details")));
    add(Optional, g("globe"), QStringLiteral("whois"), program({g("whois")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Network Protection: Lookup")));
    add(Optional, g("globe"), QStringLiteral("traceroute / tracepath"), program({g("traceroute"), g("tracepath")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Network Protection: Lookup")));
    add(Optional, g("load"), QStringLiteral("MangoHud"), program({g("mangohud")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Overlay in games")));
    add(Optional, g("display"), QStringLiteral("kscreen-doctor / wlr-randr / xrandr"), program({g("kscreen-doctor"), g("wlr-randr"), g("xrandr")}),
        say(QT_TRANSLATE_NOOP("RuntimeDeps", "Refresh rate in Scenes")));
    add(Optional, g("display"), QStringLiteral("brightnessctl"), program({g("brightnessctl")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Screen brightness without logind")));
    add(Optional, g("audio"), QStringLiteral("parec"), program({g("parec")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Lighting that follows sound, where PipeWire cannot be read directly")));
    add(Optional, g("display"), QStringLiteral("GStreamer (gst-launch-1.0)"), program({g("gst-launch-1.0")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "Lighting that follows the screen on Wayland")));
    add(Optional, g("globe"), QStringLiteral("mosquitto_pub"), program({g("mosquitto_pub")}), say(QT_TRANSLATE_NOOP("RuntimeDeps", "MQTT export")));
    add(Optional, g("sliders"), QStringLiteral("sched_ext"), existing(QStringLiteral("/sys/kernel/sched_ext")), say(QT_TRANSLATE_NOOP("RuntimeDeps", "CPU schedulers loaded at run time")));
    return out;
}

}  // namespace runtimedeps
