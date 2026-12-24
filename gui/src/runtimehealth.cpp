#include "runtimehealth.h"
#include "onscreen.h"
#include "glyphs.h"
#include "i18n.h"
#include "consolelog.h"
#include "diagsources.h"
#include "measurements.h"
#include "measurementviews.h"
#include "privileged.h"
#include "refreshrate.h"
#include "verdict.h"

#include "experimentalui.h"
#include "pageparts.h"
#include "theme.h"
#include <QCheckBox>
#include <QLabel>
#include <QAction>
#include <QMenu>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QJsonArray>
#include <QInputDialog>
#include <QJsonObject>
#include <QLineEdit>
#include <QProcessEnvironment>
#include <QMap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QSignalBlocker>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <QtEndian>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <array>
#include <optional>

namespace {
using diagsrc::read;

QStringList fields(const QString &line) {
    static const QRegularExpression space(QStringLiteral("\\s+"));
    return line.split(space, Qt::SkipEmptyParts);
}

QString shown(const QString &value) {
    return value.isEmpty() ? QObject::tr("Unavailable") : value;
}

using measurements::Counts;
using measurements::cpuList;
using measurements::IrqPlacement;
void record(Counts &result, const QString &key, const QString &value) {
    bool ok = false;
    const auto n = value.toULongLong(&ok);
    if (ok) result.insert(key, n);
}

struct Sample {
    Counts counters;
    QStringList details;
    QMap<QString, IrqPlacement> irqPlacement;
    QMap<int, QString> cores;
    bool irqBalance = false;
    // For the Experimental cards only; the text above does not have these.
    measurements::StorageReading storage = {};
    measurements::Topology layout = {};
    QMap<QString, QString> devices = {};
    std::optional<double> held = {};
    bool counted = true, eevdf = false;
    QString evidence = {}, extState = {}, extName = {};
};

measurements::Topology topology() {
    measurements::Topology t;
    t.amd = read("/proc/cpuinfo", 4096).contains("AuthenticAMD");
    for (const int cpu : cpuList(read("/sys/devices/system/cpu/online", 8192))) {
        const QString root = "/sys/devices/system/cpu/cpu" + QString::number(cpu) + '/';
        t.threads[cpu] = read(root + "topology/core_cpus_list", 256);
        for (int i = 0; i < 8; ++i) {
            const auto level = read(root + "cache/index" + QString::number(i) + "/level", 32);
            if (level.isEmpty()) break;
            if (level == "3") t.cache[cpu] = read(root + "cache/index" + QString::number(i) + "/shared_cpu_list", 256);
        }
    }
    return t;
}

/// The drives and F2FS volumes with what the text leaves out: models, sizes and where they are mounted.
measurements::StorageReading drives(const QString &diskstats) {
    measurements::StorageReading r;
    r.held = measurements::pressure(read("/proc/pressure/io", 2048));
    for (auto &d : measurements::parseDiskstats(diskstats)) {
        const QString block = "/sys/block/" + d.name;
        if (!QFileInfo::exists(block)) continue;
        d.apart = QFileInfo(block).canonicalFilePath().contains("/devices/virtual/");
        d.spinning = read(block + "/queue/rotational", 16) == "1";
        d.model = read(block + "/device/model", 256).simplified();
        if (!d.apart && d.reads + d.writes == 0) continue;  // an empty card reader
        r.drives << d;
    }
    const auto mounts = measurements::parseMounts(read("/proc/self/mountinfo", 1 << 20));
    const QDir f2fs("/sys/fs/f2fs");
    for (const auto &name : f2fs.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString root = f2fs.filePath(name) + '/', block = "/sys/class/block/" + name + '/';
        measurements::Volume v;
        v.device = name;
        v.size = read(block + "size", 64).toULongLong() * 512;
        if (!v.size) continue;
        v.mount = mounts.value(read(block + "dev", 64));
        const auto count = [&root](const char *key) -> std::optional<quint64> {
            bool ok = false;
            const auto n = read(root + key, 128).toULongLong(&ok);
            return ok ? std::optional(n) : std::nullopt;
        };
        v.free = count("free_segments");
        v.partly = count("dirty_segments");
        v.writtenKb = count("lifetime_write_kbytes");
        r.volumes << v;
    }
    return r;
}


Sample storage() {
    Sample s;
    const QDir f2fs("/sys/fs/f2fs");
    for (const auto &name : f2fs.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString root = f2fs.filePath(name) + '/';
        if (!QFileInfo::exists(root + "features") && !QFileInfo::exists(root + "dirty_segments")) continue;
        s.details << name;
        for (const auto *key : {"free_segments", "dirty_segments", "ovp_segments", "unusable", "lifetime_write_kbytes",
                               "gc_reclaimed_segments", "gc_foreground_calls", "gc_background_calls", "pending_discard", "issued_discard",
                               "discard_granularity", "cp_status", "sb_status", "iostat_enable"}) {
            const auto value = read(root + key, 1024);
            if (!value.isEmpty()) s.details << QStringLiteral("  %1   %2").arg(key, value);
        }
        const auto iostat = read("/proc/fs/f2fs/" + name + "/iostat_info", 4096);
        if (!iostat.isEmpty()) s.details << iostat;
        const auto segmentInfo = read("/proc/fs/f2fs/" + name + "/segment_info", 65536);
        // Linux F2FS validates log_blocks_per_seg == 9 when mounting.
        constexpr unsigned blocksPerSegment = 512;
        if (!segmentInfo.isEmpty()) {
            static const QRegularExpression segment(QStringLiteral(R"(\b[0-5]\|(\d+)\b)"));
            auto samples = segment.globalMatch(segmentInfo);
            int used = 0, partial = 0;
            while (samples.hasNext()) {
                const auto valid = samples.next().captured(1).toUInt();
                if (valid && valid <= blocksPerSegment) {
                    ++used;
                    if (valid != blocksPerSegment) ++partial;
                }
            }
            if (used) s.details << QObject::tr("Partly occupied segments %1 of %2 used in the readable sample").arg(partial).arg(used);
        }
    }
    if (s.details.isEmpty()) s.details << QObject::tr("No readable F2FS volume statistics.");
    s.details << QObject::tr("I/O PSI") << shown(read("/proc/pressure/io", 2048));
    const auto diskstats = read("/proc/diskstats");
    if (theme::experimentalEnabled()) s.storage = drives(diskstats);
    for (const auto &line : diskstats.split('\n')) {
        const auto f = fields(line);
        if (f.size() < 14 || !QFileInfo::exists("/sys/block/" + f[2])) continue;
        const auto id = f[2] + ' ';
        record(s.counters, id + "reads", f[3]);
        record(s.counters, id + "read-ms", f[6]);
        record(s.counters, id + "writes", f[7]);
        record(s.counters, id + "write-ms", f[10]);
        record(s.counters, id + "queue-ms", f[13]);
        s.details << QObject::tr("%1   requests in flight %2").arg(f[2], f[11]);
    }
    const QDir proc("/proc");
    for (const auto &pid : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!pid[0].isDigit()) continue;
        const auto base = proc.filePath(pid) + '/';
        const auto stat = read(base + "stat", 4096);
        const auto end = stat.lastIndexOf(')');
        if (end < 0) continue;
        const auto tail = fields(stat.mid(end + 1));
        if (tail.size() <= 19) continue;
        for (const auto &line : read(base + "io", 4096).split('\n')) {
            if (line.startsWith("write_bytes: "))
                record(s.counters, "PID " + pid + '/' + tail[19] + ' ' + stat.mid(stat.indexOf('(') + 1, end - stat.indexOf('(') - 1), fields(line).value(1));
        }
    }
    return s;
}

QString eevdfEvidence(bool *found = nullptr) {
    if (found) *found = true;
    // Kallsyms addresses may be hidden. The symbol names are sufficient.
    static const QString detected = [] {
        QFile symbols("/proc/kallsyms");
        if (!symbols.open(QIODevice::ReadOnly)) return QString();
        for (;;) {
            const auto line = symbols.readLine(512);
            if (line.isEmpty()) break;
            // Byte split, not a regular expression: the file has a few hundred thousand lines.
            const auto parts = line.simplified().split(' ');
            if (parts.size() != 3) continue;
            const auto name = parts[2].left(parts[2].indexOf('.') < 0 ? parts[2].size() : parts[2].indexOf('.'));
            if (name == "pick_eevdf" || name == "entity_eligible") return QString::fromLatin1(parts[2]);
        }
        return QString();
    }();
    if (!detected.isEmpty()) return QObject::tr("EEVDF fair scheduler detected from the running kernel symbol %1.").arg(detected);
    const auto features = fields(read("/sys/kernel/debug/sched/features", 8192));
    if (features.contains("PLACE_LAG") || features.contains("NO_PLACE_LAG"))
        return QObject::tr("EEVDF fair scheduler detected from the running kernel’s PLACE_LAG feature.");
    if (found) *found = false;
    return QObject::tr("EEVDF could not be confirmed from the running kernel. Symbols or scheduler debug features may be hidden.");
}

QStringList schedulerConfig(const QString &config) {
    QStringList result;
    if (config.contains("CONFIG_SCHED_PDS=y")) result << QObject::tr("PDS selected in the running kernel configuration.");
    if (config.contains("CONFIG_SCHED_BMQ=y")) result << QObject::tr("BMQ selected in the running kernel configuration.");
    if (config.isEmpty()) return {QObject::tr("Running kernel configuration unavailable.")};
    for (const auto &line : config.split('\n')) {
        if (line.startsWith("CONFIG_") && (line.contains("SCHED_ALT") || line.contains("SCHED_PDS") ||
            line.contains("SCHED_BMQ") || line.contains("SCHED_CLASS_EXT") || line.contains("SCHED_FAIR") ||
            line.startsWith("CONFIG_PREEMPT") || line.startsWith("CONFIG_SCHEDSTATS"))) result << line;
    }
    if (config.contains("CONFIG_SCHED_ALT=y") && !config.contains("CONFIG_SCHED_PDS=y") && !config.contains("CONFIG_SCHED_BMQ=y"))
        result << QObject::tr("An alternate scheduler is configured. Its variant could not be identified.");
    return result;
}

QString bootConfigPath() {
    return "/boot/config-" + read("/proc/sys/kernel/osrelease", 256);
}

QString scheduler() {
    return QStringList{QObject::tr("Kernel %1").arg(read("/proc/sys/kernel/osrelease", 256)),
                       QObject::tr("sched_ext state   %1").arg(shown(read("/sys/kernel/sched_ext/state", 128))),
                       QObject::tr("sched_ext scheduler   %1").arg(shown(read("/sys/kernel/sched_ext/root/ops", 128))),
                       QObject::tr("sched_schedstats   %1").arg(shown(read("/proc/sys/kernel/sched_schedstats", 128))),
                       eevdfEvidence()}
        .join('\n');
}

bool irqBalanceRunning() {
    const QDir proc("/proc");
    for (const auto &pid : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (pid[0].isDigit() && read(proc.filePath(pid + "/comm"), 32) == "irqbalance") return true;
    }
    return false;
}

Sample interrupts() {
    Sample s;
    const auto lines = read("/proc/interrupts", 524288).split('\n');
    const auto cpus = fields(lines.value(0));
    if (cpus.isEmpty()) return s;
    QMap<QString, QString> domains;
    for (const auto &cpu : cpus) {
        for (int i = 0; i < 16; ++i) {
            const QString base = "/sys/devices/system/cpu/cpu" + cpu.mid(3) + "/cache/index" + QString::number(i) + '/';
            const auto level = read(base + "level", 32);
            if (level.isEmpty()) break;
            if (level == "3") domains[cpu] = read(base + "shared_cpu_list", 256);
        }
    }
    QSet<QString> groups;
    for (const auto &domain : domains) if (!domain.isEmpty()) groups.insert(domain);
    const auto busy = irqBalanceRunning();
    s.irqBalance = busy;
    const auto online = cpuList(read("/sys/devices/system/cpu/online", 8192));
    const auto reserved = cpuList(read("/sys/devices/system/cpu/isolated", 8192)) |
                          cpuList(read("/sys/devices/system/cpu/nohz_full", 8192));
    const auto allowed = online - reserved;
    for (const auto &line : read("/proc/stat", 262144).split('\n')) {
        const auto f = fields(line);
        if (f.size() < 9 || !f[0].startsWith("cpu") || f[0].size() < 4) continue;
        const auto id = f[0].mid(3);
        const auto cpu = id.toInt();
        s.cores[cpu] = read("/sys/devices/system/cpu/cpu" + id + "/topology/core_cpus_list", 256);
        quint64 ticks = 0;
        for (int i = 1; i <= 8; ++i) ticks += f[i].toULongLong();
        s.counters["CPU" + id + " total ticks"] = ticks;
        s.counters["CPU" + id + " idle ticks"] = f[4].toULongLong() + f[5].toULongLong();
    }
    s.details << QObject::tr("irqbalance   %1").arg(busy ? QObject::tr("running") : QObject::tr("not observed"));
    if (busy) s.details << QObject::tr("irqbalance can overwrite manual IRQ placement.");
    if (!groups.isEmpty()) {
        auto groupList = groups.values();
        groupList.sort();
        s.details << QObject::tr("L3 CPU groups (shared cache)   %1").arg(groupList.join(" | "));
    }
    QMap<QString, QString> owners;
    QMap<QString, QSet<int>> locality;
    QMap<QString, QString> called;  // the device's name, for the cards
    if (theme::experimentalEnabled()) s.layout = topology();
    const QDir pci("/sys/bus/pci/devices");
    for (const auto &device : pci.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto base = pci.filePath(device) + '/';
        const auto driver = QFileInfo(base + "driver").symLinkTarget().section('/', -1);
        const auto local = cpuList(read(base + "local_cpulist", 8192));
        for (const auto &irq : QDir(base + "msi_irqs").entryList(QDir::Files)) {
            owners.insert(irq, device + ' ' + driver);
            if (theme::experimentalEnabled()) {
                if (!called.contains(device)) called.insert(device, diagsrc::pciName(read(base + "vendor", 32), read(base + "device", 32), read(base + "class", 32)));
            }
            locality.insert(irq, local);
        }
    }
    for (const auto &line : lines.mid(1)) {
        const auto colon = line.indexOf(':');
        if (colon < 0) continue;
        const auto id = line.left(colon).trimmed();
        bool numbered = false;
        id.toUInt(&numbered);
        const auto f = fields(line.mid(colon + 1));
        if (!numbered || f.size() <= cpus.size()) continue;
        const auto desc = f.mid(cpus.size()).join(' ');
        const auto owner = owners.value(id);
        const auto label = owner.isEmpty() ? desc : owner + ' ' + desc;
        if (!owner.isEmpty()) s.devices.insert("IRQ " + id + ' ' + label, called.value(owner.section(' ', 0, 0)));
        const auto base = "/proc/irq/" + id + '/';
        const auto requested = read(base + "smp_affinity_list", 256);
        const auto effective = read(base + "effective_affinity_list", 256);
        if (!owner.isEmpty() && !requested.isEmpty())
            s.irqPlacement.insert("IRQ " + id + ' ' + label,
                {locality.value(id), cpuList(effective), allowed, read("/sys/kernel/irq/" + id + "/actions", 1024).contains(',')});
        s.details << QObject::tr("IRQ %1 %2   requested %3   effective %4").arg(id, label, shown(requested), shown(effective));
        for (qsizetype i = 0; i < cpus.size(); ++i) {
            record(s.counters, "IRQ " + id + ' ' + label + " / " + cpus[i], f[i]);
            if (!domains.value(cpus[i]).isEmpty()) {
                const auto key = "IRQ " + id + ' ' + label + " / L3 CPUs " + domains.value(cpus[i]);
                bool ok = false;
                const auto count = f[i].toULongLong(&ok);
                if (ok) s.counters[key] += count;
            }
        }
    }
    if (groups.size() > 1)
        s.details << QObject::tr("For a hot device IRQ, start with the effective mask and the device workload’s CPU group. Keep spare CPUs in that group and check latency again after any change. Managed IRQs may reject manual placement.");
    return s;
}

Sample latency() {
    Sample s;
    if (theme::experimentalEnabled()) {
        s.layout = topology();
        s.held = measurements::pressure(read("/proc/pressure/cpu", 2048));
        s.counted = read("/proc/sys/kernel/sched_schedstats", 32) != "0";
    }
    s.details << QObject::tr("CPU PSI") << shown(read("/proc/pressure/cpu", 2048));
    for (const auto &line : read("/proc/schedstat").split('\n')) {
        const auto f = fields(line);
        if (f.size() < 10 || !f[0].startsWith("cpu")) continue;
        record(s.counters, f[0] + " runnable wait (ns)", f[8]);
        record(s.counters, f[0] + " timeslices", f[9]);
    }
    for (const auto &line : read("/proc/softirqs").split('\n')) {
        const auto f = fields(line);
        if (f.isEmpty() || !f[0].endsWith(':')) continue;
        for (qsizetype i = 1; i < f.size(); ++i)
            record(s.counters, f[0] + " CPU" + QString::number(i - 1), f[i]);
    }
    const QDir proc("/proc");
    for (const auto &pid : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!pid[0].isDigit()) continue;
        const auto base = proc.filePath(pid) + '/';
        const auto stat = read(base + "stat", 4096);
        const auto end = stat.lastIndexOf(')');
        if (end < 0) continue;
        const auto identity = fields(stat.mid(end + 1)).value(19);
        const auto waits = fields(read(base + "schedstat", 256));
        if (identity.isEmpty() || waits.size() < 3) continue;
        const auto name = stat.mid(stat.indexOf('(') + 1, end - stat.indexOf('(') - 1);
        record(s.counters, "Leader " + pid + '/' + identity + ' ' + name + " runnable wait (ns)", waits[1]);
    }
    s.details << QObject::tr("Cumulative runnable wait and softirq activity; this view does not measure worst-case scheduling latency.");
    if (read("/proc/sys/kernel/sched_schedstats", 32) == "0")
        s.details << QObject::tr("Scheduler statistics are disabled. Runnable-wait deltas may be unavailable.");
    const auto wake = read("/sys/kernel/debug/wakeup_sources");
    if (!wake.isEmpty()) {
        for (const auto &line : wake.split('\n').mid(1)) {
            const auto f = fields(line);
            record(s.counters, "Wake source " + f.value(0), f.value(3));
        }
    } else {
        const QDir sources("/sys/class/wakeup");
        for (const auto &item : sources.entryList({"wakeup*"}, QDir::Dirs)) {
            const auto base = sources.filePath(item) + '/';
            const auto name = read(base + "name", 256);
            const auto device = QFileInfo(base + "device").canonicalFilePath();
            if (!name.isEmpty()) record(s.counters, "Wake source " + name + " (" + device + ")", read(base + "wakeup_count", 128));
        }
    }
    s.details << QObject::tr("Wake counters identify kernel sources. Timer counts below are optional and do not attribute timers to processes.");
    for (const auto &line : read("/proc/interrupts").split('\n')) {
        if (!line.contains("Local timer interrupts")) continue;
        const auto f = fields(line);
        for (qsizetype i = 1; i < f.size(); ++i)
            record(s.counters, "Local timer CPU" + QString::number(i - 1), f[i]);
    }
    return s;
}

QJsonObject capabilities() {
    QJsonObject out;
    const QDir modules("/sys/module");
    for (const auto *name : {"amd_pstate", "amd_x3d_vcache", "ryzen_smu", "zenpower", "nvidia", "nvidia_drm",
                             "amdgpu", "lenovo_wmi_other", "lenovo_wmi_gamezone", "yogafan", "spd5118", "mt7925e", "f2fs"})
        out.insert(QStringLiteral("module/") + name, modules.exists(name));
    const QDir hwmon("/sys/class/hwmon");
    for (const auto &item : hwmon.entryList({"hwmon*"}, QDir::Dirs)) {
        const auto root = hwmon.filePath(item) + '/';
        const auto driver = read(root + "name", 64);
        const auto device = QFileInfo(root + "device").canonicalFilePath().remove(QRegularExpression("/hwmon/hwmon[0-9]+$"));
        if (driver.isEmpty() || device.isEmpty()) continue;
        for (const auto &attr : QDir(root).entryList({"temp*_input", "fan*_input", "power*_input"}, QDir::Files))
            out.insert(driver + '/' + device + '/' + attr, true);
    }
    const QDir fw("/sys/class/firmware-attributes");
    for (const auto &provider : fw.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir dir(fw.filePath(provider + "/attributes"));
        for (const auto &field : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            out.insert(provider + '/' + field, true);
    }
    for (const auto *path : {"/sys/kernel/sched_ext/state", "/sys/devices/system/cpu/amd_pstate/status",
                            "/sys/firmware/acpi/platform_profile", "/proc/schedstat", "/proc/pressure/io"})
        out.insert(path, QFileInfo::exists(path));
    return out;
}

QString usbEvents(measurements::UsbReading *reading = nullptr) {
    static const QRegularExpression match(
        "(?:usb (?:[0-9]+-|usb)|xhci_hcd|device descriptor read).*(?:disconnect|reset|error|timeout|suspend|resume|new .*USB device)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression port(QStringLiteral(R"(\busb (\d+-[\d.]+):)"));
    QStringList history, details;
    QMap<QString, int> portEvents;
    for (const auto &line : diagsrc::savedKernel()) {
        if (!match.match(line.text).hasMatch()) continue;
        history << line.time + " [" + line.boot + "] " + line.text;
        if (reading) if (auto e = measurements::usbEvent(line.time, line.boot, line.text)) reading->events << *e;
        const auto m = port.match(line.text);
        if (m.hasMatch()) ++portEvents[m.captured(1)];
    }
    const QDir usb("/sys/bus/usb/devices");
    for (const auto &name : usb.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto device = usb.filePath(name) + '/';
        const auto vendor = read(device + "idVendor", 32), product = read(device + "idProduct", 32);
        if (vendor.isEmpty() || product.isEmpty()) continue;
        if (reading)
            reading->devices << measurements::UsbDevice{name, read(device + "product", 256), vendor + ':' + product, read(device + "power/runtime_status", 64),
                                                        read(device + "power/control", 64), portEvents.value(name), name.startsWith("usb")};
        details << QObject::tr("%1 %2:%3   %4   runtime %5   control %6   logged port events %7")
            .arg(name, vendor, product, read(device + "product", 256), shown(read(device + "power/runtime_status", 64)),
                 shown(read(device + "power/control", 64)), QString::number(portEvents.value(name)));
    }
    details << QObject::tr("Port numbers can be reused after reconnecting or rebooting.");
    details << (history.isEmpty() ? QStringList{QObject::tr("No matching events in the saved kernel log.")}
                                  : history.mid(qMax(0, history.size() - 250)));
    return details.join('\n');
}

QString changes(const Sample &s, const Sample &previous, double seconds, int page) {
    if (seconds <= 0) return QObject::tr("Take two samples to see interval changes.");
    QList<QPair<quint64, QString>> deltas;
    auto delta = [&](const QString &key) -> std::optional<quint64> {
        if (!s.counters.contains(key) || !previous.counters.contains(key) ||
            s.counters[key] < previous.counters[key]) return {};
        return s.counters[key] - previous.counters[key];
    };
    for (auto it = s.counters.begin(); it != s.counters.end(); ++it) {
        const auto n = delta(it.key());
        if (n && *n && (page != 0 || it.key().startsWith("PID ")) && !it.key().endsWith(" ticks")) deltas.append({*n, it.key()});
    }
    std::sort(deltas.begin(), deltas.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    QStringList lines;
    if (page == 2) {
        for (auto it = s.counters.begin(); it != s.counters.end(); ++it) {
            if (!it.key().endsWith(" timeslices")) continue;
            const auto count = delta(it.key());
            const auto cpu = it.key().section(' ', 0, 0);
            const auto wait = delta(cpu + " runnable wait (ns)");
            if (count && *count && wait)
                lines << QObject::tr("%1 mean runnable wait per slice   %2 µs").arg(cpu).arg(double(*wait) / *count / 1000, 0, 'f', 1);
        }
    }
    if (page == 0) {
        for (auto it = s.counters.begin(); it != s.counters.end(); ++it) {
            if (!it.key().endsWith(" queue-ms")) continue;
            const auto id = it.key().chopped(8);
            const auto r = delta(id + "reads"), w = delta(id + "writes");
            const auto rt = delta(id + "read-ms"), wt = delta(id + "write-ms"), q = delta(it.key());
            if (!r || !w || !rt || !wt || !q || !(*r + *w)) continue;
            lines << QObject::tr("%1   mean read %2 ms   mean write %3 ms   mean queue depth %4")
                         .arg(id.trimmed(), *r ? QString::number(double(*rt) / *r, 'f', 2) : QStringLiteral("—"),
                              *w ? QString::number(double(*wt) / *w, 'f', 2) : QStringLiteral("—"),
                              QString::number(double(*q) / (seconds * 1000), 'f', 2));
        }
        lines << QObject::tr("Writer deltas are bytes written by visible processes across all devices.");
    }
    if (page == 1 && !deltas.isEmpty()) {
        QMap<QString, QPair<quint64, QString>> busiestGroups;
        QMap<QString, quint64> totals;
        for (const auto &[count, key] : deltas) {
            const auto marker = key.lastIndexOf(" / L3 CPUs ");
            if (marker < 0) continue;
            const auto irq = key.left(marker);
            totals[irq] += count;
            if (count > busiestGroups.value(irq).first)
                busiestGroups[irq] = {count, key.mid(marker + 11)};
        }
        QList<QPair<quint64, QString>> busiestIrqs;
        for (auto it = totals.cbegin(); it != totals.cend(); ++it)
            busiestIrqs << qMakePair(it.value(), it.key());
        const auto load = measurements::loads(s.counters, previous.counters);
        std::sort(busiestIrqs.begin(), busiestIrqs.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        for (const auto &[total, irq] : busiestIrqs.mid(0, 5)) {
            const auto [count, group] = busiestGroups.value(irq);
            lines << QObject::tr("%1   %2% handled by L3 CPUs %3. Check whether its workload uses that group.")
                         .arg(irq).arg(100.0 * count / total, 0, 'f', 0).arg(group);
            const auto better = measurements::suggestion(s.irqPlacement.value(irq), group, total, load, s.cores);
            if (better.isEmpty()) continue;
            QStringList mask;
            for (const int cpu : better) mask << QString::number(cpu);
            lines << QObject::tr("  Suggested CPU list %1, based on PCI locality and sampled CPU load.%2")
                         .arg(mask.join(','), s.irqBalance ? QObject::tr(" irqbalance is active.") : QString());
        }
    }
    lines << QObject::tr("Changes over %1 s").arg(seconds, 0, 'f', 1);
    for (const auto &[n, key] : deltas.mid(0, 36)) lines << QStringLiteral("%1   +%2").arg(key).arg(n);
    return lines.join('\n');
}

QStringList wirelessInterfaces() {
    QStringList interfaces;
    const QDir net("/sys/class/net");
    for (const auto &name : net.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (QFileInfo::exists(net.filePath(name + "/phy80211")) || QFileInfo::exists(net.filePath(name + "/wireless")))
            interfaces << name;
    }
    return interfaces;
}

QString ipv4Gateway(const QString &iface) {
    QString gateway;
    uint bestMetric = 0;
    for (const auto &line : read("/proc/net/route", 32768).split('\n')) {
        const auto f = fields(line);
        if (f.size() < 8 || f[0] != iface || f[1] != "00000000" || f[7] != "00000000") continue;
        bool addressOk = false, flagsOk = false, metricOk = false;
        const auto address = f[2].toUInt(&addressOk, 16);
        const auto flags = f[3].toUInt(&flagsOk, 16);
        const auto metric = f[6].toUInt(&metricOk);
        if (!addressOk || !flagsOk || !metricOk || !address || (flags & 3u) != 3u ||
            (!gateway.isEmpty() && metric >= bestMetric)) continue;
        bestMetric = metric;
        gateway = QHostAddress(qFromBigEndian(address)).toString();
    }
    return gateway;
}

QString traceReport(const QJsonObject &reply, int page) {
    const auto data = reply.value("report").toObject();
    QStringList lines{QObject::tr("Trace capture · %1 s").arg(reply.value("seconds").toInt())};
    QStringList enabled;
    for (const auto &event : reply.value("events").toArray()) enabled << event.toString().section('/', -1);
    lines << enabled.join(", ");
    if (reply.value("truncated").toBool() || reply.value("overrun").toInteger() > 0)
        lines << QObject::tr("The trace buffer dropped or truncated events. The results cover the available pairs only.");
    const auto counts = [&](const char *key, const QString &title, const QString &unit, bool device) {
        lines << title;
        const auto rows = data.value(key).toArray();
        for (const auto &v : rows) {
            const auto row = v.toObject();
            const auto detail = device ? row.value("device").toString() : row.value("detail").toString();
            lines << QStringLiteral("  %1 · %2 · %3 %4").arg(row.value("task").toString(), detail)
                         .arg(row.value("count").toInteger()).arg(unit);
        }
        if (rows.isEmpty()) lines << QObject::tr("  None observed.");
    };
    const auto timings = [&](const char *key, const QString &title) {
        lines << title;
        const auto rows = data.value(key).toArray();
        for (const auto &v : rows) {
            const auto row = v.toObject();
            lines << QObject::tr("  %1 · worst observed %2 µs · %3 completions").arg(row.value("label").toString())
                         .arg(row.value("max_us").toInteger()).arg(row.value("count").toInteger());
        }
        if (rows.isEmpty()) lines << QObject::tr("  No complete event pairs observed.");
    };
    if (page == 0) {
        counts("writes", QObject::tr("Block writes by submitting thread and block device"), QObject::tr("bytes"), true);
        counts("dirty", QObject::tr("Buffered writes by dirtying thread and backing device"), QObject::tr("dirty events"), true);
        lines << QObject::tr("Writeback threads submit asynchronous I/O. Dirtied folios are reported separately and can be flushed later or to several devices.");
    } else if (page == 2) {
        timings("waits", QObject::tr("Runnable-to-running delay by thread"));
        timings("work", QObject::tr("Kernel workqueue callbacks by elapsed execution time"));
        counts("timers", QObject::tr("Observed timer expirations grouped by the thread that armed the timer"),
               QObject::tr("expirations"), false);
        counts("idle_sources", QObject::tr("IRQs and attributed timers within 1 ms of a CPU leaving idle"),
               QObject::tr("events"), false);
        lines << QObject::tr("Idle-exit proximity shows a correlation. Only timers armed and expired during this capture can be attributed.");
    } else {
        const auto events = data.value("usb").toArray();
        for (const auto &v : events) {
            const auto row = v.toObject();
            const auto kind = row.value("event").toString();
            const auto value = row.value("value").toString();
            QString description;
            if (kind == "status") description = QObject::tr("Runtime status %1").arg(value);
            else if (kind == "suspend_request") description = value == "auto" ? QObject::tr("Autosuspend requested")
                                                                            : QObject::tr("Runtime suspend requested");
            else if (kind == "resume_request") description = QObject::tr("Runtime resume requested");
            else description = QObject::tr("Runtime PM return %1").arg(value);
            lines << QObject::tr("%1 s · %2 · %3").arg(row.value("seconds").toDouble(), 0, 'f', 3)
                         .arg(row.value("device").toString(), description);
        }
        if (events.isEmpty()) lines << QObject::tr("No USB runtime power events observed during the capture.");
        if (data.value("usb_events").toInt() > events.size()) lines << QObject::tr("Showing the first %1 USB events.").arg(events.size());
        lines << QObject::tr("A request can be deferred or rejected. RPM_SUSPENDED confirms a runtime suspension where the kernel exports status events.");
    }
    return lines.join('\n');
}

class RuntimeHealth : public QWidget {
    Q_OBJECT
public:
    explicit RuntimeHealth(QWidget *parent) : QWidget(parent), studio_(theme::experimentalEnabled()) {
        auto *layout = new QVBoxLayout(this);
        auto *row = new QHBoxLayout;
        picker_ = new QComboBox;
        picker_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        picker_->setMinimumContentsLength(12);
        picker_->setAccessibleName(tr("Measurement"));
        picker_->setObjectName(QStringLiteral("healthMeasurement"));
        picker_->addItems({tr("Storage and I/O"), tr("Scheduler and IRQs"), tr("Latency and wakeups"),
                           tr("Kernel changes"), tr("USB reliability"), tr("Wi-Fi link"), tr("PipeWire XRUNs")});
        glyphs::items(picker_, {"disk", "cores", "clock", "terminal", "usb", "wifi", "audio"});
        auto *sample = new QPushButton(tr("Measure now"));
        glyphs::button(sample, "play");
        live_ = new QCheckBox(tr("Every 5 s"));
        live_->setToolTip(tr("Sample every five seconds, also while another page is open. Several measurements can run at the same time."));
        // Each measurement has its own timer: choosing another one does not stop those that run.
        for (int page = 0; page < PAGES; ++page) {
            names_ << picker_->itemText(page);
            auto *timer = pages_[page].timer = new QTimer(this);
            timer->setInterval(5000);
            connect(timer, &QTimer::timeout, this, [this, page] {
                if (studio_) {
                    showInterval();
                    const auto &state = pages_[page];
                    if (state.busy || (state.started.isValid() && state.started.elapsed() < leastInterval(page) - 60)) return;
                }
                refresh(page);
            });
        }
        connect(live_, &QCheckBox::toggled, this, [this](bool enabled) { setLive(picker_->currentIndex(), enabled); });
        more_ = new QPushButton(tr("More actions"));
        glyphs::button(more_, "sliders");
        auto *menu = new QMenu(more_);
        more_->setMenu(menu);
        baseline_ = menu->addAction(tr("Save kernel baseline"));
        ratio_ = menu->addAction(tr("Measure SSD writes"));
        manualRatio_ = menu->addAction(tr("Enter SSD counters…"));
        trace_ = menu->addAction(QString());
        probe_ = menu->addAction(tr("Measure Wi-Fi packet loss…"));
        row->addWidget(picker_, 1);
        row->addWidget(sample);
        row->addWidget(live_);
        row->addWidget(more_);
        layout->addLayout(row);
        hint_ = new QLabel;
        hint_->setWordWrap(true);
        hint_->setProperty("tone", "muted");
        layout->addWidget(hint_);
        report_ = new QPlainTextEdit;
        report_->setReadOnly(true);
        report_->setMaximumBlockCount(2500);
        layout->addWidget(report_);
        if (studio_) {
            buildStudio(layout, pageparts::primary(sample));
            delete row;
        }
        connect(sample, &QPushButton::clicked, this, [this] { refresh(picker_->currentIndex()); });
        connect(picker_, &QComboBox::currentIndexChanged, this, [this](int page) {
            // A measurement that was not left running forgets its samples and pending replies.
            if (!pages_[shownPage_].live) forget(shownPage_);
            updateActions(page);
        });
        connect(baseline_, &QAction::triggered, this, [this] {
            const auto error = diagsrc::saveJson(baselinePath(), {{"kernel", read("/proc/sys/kernel/osrelease", 256)},
                                                                 {"capabilities", capabilities()}});
            refresh(3);
            if (!error.isEmpty()) note(3, error);
        });
        connect(ratio_, &QAction::triggered, this, &RuntimeHealth::measureSsd);
        connect(manualRatio_, &QAction::triggered, this, &RuntimeHealth::writeAmplification);
        connect(trace_, &QAction::triggered, this, &RuntimeHealth::takeTrace);
        connect(probe_, &QAction::triggered, this, &RuntimeHealth::probeWifi);
        updateActions(0);
    }

    ~RuntimeHealth() override {
        const auto processes = findChildren<QProcess *>(Qt::FindDirectChildrenOnly);
        for (auto *process : processes) {
            process->disconnect(this);
            if (process->state() != QProcess::NotRunning) process->kill();
        }
        QElapsedTimer shutdown;
        shutdown.start();
        for (auto *process : processes) {
            if (process->state() != QProcess::NotRunning)
                process->waitForFinished(qMax(0, 1000 - int(shutdown.elapsed())));
        }
    }

    /// The names of the measurements that run again and again.
    QStringList running() const {
        QStringList out;
        for (int page = 0; page < PAGES; ++page)
            if (pages_[page].live) out << names_.at(page);
        return out;
    }

    void stopAll() {
        for (int page = 0; page < PAGES; ++page)
            if (pages_[page].live) { setLive(page, false); forget(page); }
    }

private:
    static constexpr int PAGES = 7;

    /// One measurement: whether it runs, what it last read and what its text says.
    struct Page {
        QTimer *timer = nullptr;
        bool live = false, busy = false;
        int generation = 0;
        QElapsedTimer started, clock, side;  ///< side: since the last Wi-Fi or PipeWire sample
        Sample prior;
        Counts commandCounters;
        QString text;
    };

    void setLive(int page, bool on) {
        auto &state = pages_[page];
        state.live = on;
        picker_->setItemText(page, on ? tr("%1 · running").arg(names_.at(page)) : names_.at(page));
        if (page == picker_->currentIndex()) {
            const QSignalBlocker quiet(live_);
            live_->setChecked(on);
            picker_->setToolTip(picker_->currentText());
        }
        if (on) { state.timer->start(); refresh(page); }
        else state.timer->stop();
    }

    /// Drops the samples a later one would be compared with, and whatever is still on its way.
    void forget(int page) {
        auto &state = pages_[page];
        ++state.generation;
        state.busy = false;
        state.prior = {};
        state.commandCounters.clear();
        state.clock.invalidate();
        state.side.invalidate();
        if (page == 5) links_.clear();
        if (page == 6) nodes_.clear();
    }

    /// The raw text of a measurement; the view shows the chosen one's.
    void setText(int page, const QString &text) {
        pages_[page].text = text;
        if (picker_->currentIndex() == page) report_->setPlainText(text);
    }

    void print(int page, const QString &text) {
        auto &kept = pages_[page].text;
        kept += kept.isEmpty() ? text : '\n' + text;
        if (picker_->currentIndex() == page) report_->appendPlainText(text);
    }

    QString baselinePath() const {
        return diagsrc::stateDir() + "/runtime-kernel-baseline.json";
    }

    void updateActions(int page) {
        const QStringList descriptions{
            tr("Find busy drives and processes. Measure twice to see how much data changed."),
            tr("Compare CPU load and interrupt activity across cores."),
            tr("Check scheduling delays and wakeups while the system feels slow."),
            tr("Compare kernel features with a saved baseline. Save one before changing kernels."),
            tr("Review disconnects and previous USB power captures."),
            tr("Check signal quality and retries. The packet loss test is a separate action."),
            tr("Measure twice during playback to spot new PipeWire audio dropouts.")};
        hint_->setText(descriptions.value(page));
        picker_->setToolTip(picker_->currentText());
        shownPage_ = page;
        report_->setPlaceholderText(tr("Select Measure now to start."));
        report_->setPlainText(pages_[page].text.isEmpty() ? measurements_.value(page) : pages_[page].text);
        {
            const QSignalBlocker quiet(live_);
            live_->setChecked(pages_[page].live);
        }
        if (studio_) enterPage(page, descriptions.value(page));
        live_->setVisible(page != 3 && page != 4);
        more_->setVisible(page != 1 && page != 6);
        baseline_->setVisible(page == 3);
        ratio_->setVisible(page == 0);
        manualRatio_->setVisible(page == 0);
        probe_->setVisible(page == 5);
        trace_->setVisible(page == 0 || page == 2 || page == 4);
        if (page == 0) trace_->setText(tr("Trace writes (4 s)"));
        else if (page == 2) trace_->setText(tr("Trace latency and timers (4 s)"));
        else if (page == 4) trace_->setText(tr("Trace USB runtime power (10 s)"));
    }

    void savedResult(int page, const QString &result) {
        measurements_[page] = result;
        print(page, result);
    }

    void refreshIfShown(int page) {
        if (picker_->currentIndex() == page) refresh(page);
    }

    void takeTrace() {
        const int page = picker_->currentIndex();
        const QString name = page == 0 ? "runtime_io_trace" : page == 2 ? "runtime_latency_trace" :
                             page == 4 ? "runtime_usb_trace" : QString();
        if (name.isEmpty()) return;
        trace_->setEnabled(false);
        setLive(page, false);
        note(page, tr("Starting trace capture. Reproduce the workload or USB transition now."));
        privileged::run(privileged::helperPath("tune-helper"), {{"op", "tool"}, {"tool", name}}, this,
                        [this, page](const privileged::Result &result) {
            trace_->setEnabled(true);
            if (result.ok() && page == 4) {
                const auto path = diagsrc::stateDir() + "/runtime-usb-history.json";
                auto history = diagsrc::loadJson(path).value("captures").toArray();
                history.append(QJsonObject{{"at", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}, {"trace", result.json}});
                while (history.size() > 5) history.removeFirst();
                const auto error = diagsrc::saveJson(path, {{"captures", history}});
                // The page fills in asynchronously: an unsaved capture is kept with the page's measurements.
                if (!error.isEmpty()) measurements_[page] = traceReport(result.json, page) + '\n' + error;
                refreshIfShown(page);
                return;
            }
            savedResult(page, result.ok() ? traceReport(result.json, page)
                                           : tr("Trace unavailable: %1").arg(result.message()));
            if (!studio_) return;
            if (!result.ok()) { remember(page, healthboard::Mark::Unknown, tr("The trace did not work."), result.message()); return; }
            if (page == 0) storageBoard_->showTrace(result.json);
            else if (page == 2) latencyBoard_->showTrace(result.json);
            remember(page, healthboard::Mark::Fine, tr("The trace is ready."), tr("Its results stand below the cards."));
        });
    }

    void measureSsd() {
        setLive(0, false);
        ratio_->setEnabled(false);
        note(0, tr("Reading NVMe SMART and OCP counters…"));
        privileged::run(privileged::helperPath("tune-helper"), {{"op", "tool"}, {"tool", "runtime_ssd_writes"}}, this,
                        [this](const privileged::Result &result) {
            ratio_->setEnabled(true);
            if (!result.ok()) {
                savedResult(0, tr("SSD counters unavailable: %1").arg(result.message()));
                if (studio_) remember(0, healthboard::Mark::Unknown, tr("The SSD counters could not be read."), result.message());
                return;
            }
            const QString path = diagsrc::stateDir() + "/runtime-ssd-writes.json";
            QJsonObject baseline = diagsrc::loadJson(path);
            QStringList output, remarks;
            QList<measurements::SsdWrites> written;
            const auto disks = result.json.value("disks").toArray();
            for (const auto &disk : disks) {
                const auto row = disk.toObject();
                const auto id = row.value("id").toString();
                const auto scope = row.value("scope").toString() == "ocp" ? tr("OCP controller")
                                                                       : tr("NVMe endurance group 1");
                const auto label = row.value("dev").toString() + ' ' + row.value("model").toString();
                bool hostOk = false, nandOk = false;
                const auto host = row.value("host_bytes").toString().toULongLong(&hostOk);
                const auto nand = row.value("nand_bytes").toString().toULongLong(&nandOk);
                if (!hostOk || !nandOk || id.isEmpty() || !nand) {
                    output << tr("%1 · automatic estimate unavailable. A stable controller identity and matching host and physical-media counters are required.").arg(label);
                    remarks << output.constLast();
                    continue;
                }
                const auto old = baseline.value(id).toObject();
                bool prevHostOk = false, prevNandOk = false;
                const auto prevHost = old.value("host_bytes").toString().toULongLong(&prevHostOk);
                const auto prevNand = old.value("nand_bytes").toString().toULongLong(&prevNandOk);
                if (!prevHostOk || !prevNandOk || host < prevHost || nand < prevNand) {
                    output << tr("%1 · %2 baseline saved. Sample again after sustained host writes.").arg(label, scope);
                    remarks << output.constLast();
                } else if (host == prevHost || nand == prevNand) {
                    output << tr("%1 · waiting for both host and media counters to advance.").arg(label);
                    remarks << output.constLast();
                    continue;
                } else {
                    output << tr("%1 · %2 · %3× over %4 host bytes and %5 physical-media bytes")
                                  .arg(label, scope).arg(double(nand - prevNand) / double(host - prevHost), 0, 'f', 2)
                                  .arg(host - prevHost).arg(nand - prevNand);
                    written << measurements::SsdWrites{label, double(host - prevHost), double(nand - prevNand)};
                }
                baseline.insert(id, QJsonObject{{"host_bytes", row.value("host_bytes")}, {"nand_bytes", row.value("nand_bytes")}});
            }
            const auto also = [&output, &remarks](const QString &text) { output << text; remarks << text; };
            if (disks.isEmpty()) also(tr("No NVMe controllers found."));
            if (result.json.value("partial").toBool()) also(tr("The time limit was reached before every controller could be read."));
            const auto error = diagsrc::saveJson(path, baseline);
            if (!error.isEmpty()) also(error);
            savedResult(0, output.join('\n'));
            if (!studio_) return;
            storageBoard_->showSsd(written, remarks);
            if (written.isEmpty()) remember(0, healthboard::Mark::Unknown, tr("There is no ratio yet."), tr("Write some data, then choose Measure SSD writes again. The card below says more."));
            else remember(0, healthboard::Mark::Fine, tr("The SSD counters were read."), measurements::sentence(written.constFirst()));
        });
    }

    void probeWifi() {
        const auto interfaces = wirelessInterfaces();
        if (interfaces.isEmpty()) {
            note(5, tr("No Wi-Fi interface is available to test."));
            return;
        }
        setLive(5, false);
        bool ok = true;
        const auto iface = interfaces.size() == 1 ? interfaces.front() :
            QInputDialog::getItem(this, tr("Wi-Fi packet loss"), tr("Wireless interface"), interfaces, 0, false, &ok);
        if (!ok || iface.isEmpty()) return;
        const auto target = QInputDialog::getText(this, tr("Wi-Fi packet loss"),
            tr("Send five ICMP echo requests on %1. Enter a unicast IP address, such as your gateway. "
               "Use a remote IP to test the path beyond Wi-Fi.").arg(iface), QLineEdit::Normal, ipv4Gateway(iface), &ok);
        if (!ok) return;
        const QHostAddress address(target.trimmed());
        if (address.isNull() || address.isMulticast() || address.isLoopback() || address == QHostAddress::AnyIPv4 ||
            address == QHostAddress::AnyIPv6 || address == QHostAddress::Broadcast ||
            (!address.scopeId().isEmpty() && address.scopeId() != iface)) {
            note(5, tr("Enter a valid unicast IP address for the selected wireless interface."));
            return;
        }
        probe_->setEnabled(false);
        note(5, tr("Measuring ICMP loss to %1 via %2…").arg(address.toString(), iface));
        run(5, "ping", {"-n", "-I", iface, "-c", "5", "-W", "1", "-w", "7", address.toString()});
    }

    void writeAmplification() {
        bool accepted = false;
        const auto input = QInputDialog::getText(this, tr("SSD write amplification"),
            tr("Enter four cumulative byte counts from the same SSD and counter scope, separated by spaces.\n"
               "Host before, host after, NAND before, NAND after. NAND bytes require a documented vendor counter."),
            QLineEdit::Normal, {}, &accepted);
        if (!accepted) return;
        const auto tokens = fields(input);
        QList<quint64> values;
        for (const auto &token : tokens) {
            bool ok = false;
            const auto value = token.toULongLong(&ok);
            if (ok && !token.startsWith('-')) values << value;
        }
        if (tokens.size() != 4 || values.size() != 4 || values[1] <= values[0] || values[3] < values[2]) {
            note(0, tr("Cannot calculate the ratio. Check the counters and sample after additional host writes."));
            return;
        }
        const auto ratio = double(values[3] - values[2]) / double(values[1] - values[0]);
        print(0, tr("SSD write amplification estimate   %1×").arg(ratio, 0, 'f', 2));
        if (studio_) storageBoard_->showSsd({{tr("From the counters you entered"), double(values[1] - values[0]), double(values[3] - values[2])}}, {});
    }

    static QString counterChange(Counts &counters, const QString &key, const QString &value) {
        bool ok = false;
        const auto current = value.toULongLong(&ok);
        if (!ok) return {};
        const auto prev = counters.constFind(key);
        const QString change = prev != counters.cend() && current > *prev
            ? QStringLiteral("%1 +%2").arg(key).arg(current - *prev) : QString();
        counters.insert(key, current);
        return change;
    }

    QString commandReport(const QString &program, const QStringList &args, QString data) {
        if (program == "zcat") return schedulerConfig(data).join('\n');
        if (program == "pw-top") {
            // Two passes were read; only the last one counts.
            static const QRegularExpression header(QStringLiteral("^\\s*S\\s+ID\\s"), QRegularExpression::MultilineOption);
            if (const auto last = data.lastIndexOf(header); last > 0) data = data.mid(last).trimmed();
        }
        QStringList changes;
        if (program == "iw" && args.contains("station")) {
            QString station;
            for (const auto &line : data.split('\n')) {
                const auto content = line.trimmed();
                if (content.startsWith("Station ")) station = fields(content).value(1);
                const auto key = content.section(':', 0, 0);
                if (!station.isEmpty() && (key == "tx retries" || key == "tx failed" || key == "tx packets")) {
                    const auto change = counterChange(pages_[5].commandCounters, args.value(1) + ' ' + station + ' ' + key, fields(content).last());
                    if (!change.isEmpty()) changes << change;
                }
            }
        } else if (program == "pw-top") {
            for (const auto &line : data.split('\n')) {
                const auto f = fields(line);
                // S ID QUANT RATE WAIT BUSY W/Q B/Q ERR FORMAT NAME: FORMAT is empty for an idle node and
                // "S16LE 2 48000" for audio, so only the leading columns and the last one (the node name) are fixed.
                if (f.size() < 10 || f[0].size() != 1 || !f[1][0].isDigit()) continue;
                const auto change = counterChange(pages_[6].commandCounters, "XRUN " + f[1] + ' ' + f.last(), f[8]);
                if (!change.isEmpty()) changes << change;
            }
        }
        return changes.isEmpty() ? data : data + QStringLiteral("\n\n") + tr("Increases since last sample") + '\n' + changes.join('\n');
    }

    void run(int page, const QString &program, const QStringList &args) {
        auto path = QStandardPaths::findExecutable(program);
        if (path.isEmpty()) path = QStandardPaths::findExecutable(program, {"/usr/sbin", "/usr/bin", "/sbin", "/bin"});
        if (path.isEmpty()) {
            if (program == "ping") probe_->setEnabled(true);
            print(page, tr("%1 is unavailable.").arg(program));
            if (studio_) commandEnded(program, args, false, {});
            return;
        }
        const auto id = pages_[page].generation;
        auto *process = new QProcess(this);
        consolelog::watch(process);
        process->setProcessChannelMode(QProcess::MergedChannels);
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("LC_ALL", "C");
        process->setProcessEnvironment(env);
        connect(process, &QProcess::finished, this, [this, process, page, id, program, args](int code, QProcess::ExitStatus status) {
            if (program == "ping") {
                probe_->setEnabled(true);
                const auto data = QString::fromLocal8Bit(process->readAll().left(8192)).trimmed();
                if (status == QProcess::NormalExit && (code == 0 || code == 1) && data.contains("packet loss"))
                    savedResult(5, tr("ICMP via %1 · %2\n%3\nICMP filtering can also cause missing replies.")
                                      .arg(args.value(2), args.last(), data));
                else savedResult(5, tr("Wi-Fi probe failed: %1").arg(data.isEmpty() ? process->errorString() : data));
                if (studio_) commandEnded(program, args, status == QProcess::NormalExit && (code == 0 || code == 1), data);
            } else if (pages_[page].generation == id) {
                const auto data = QString::fromLocal8Bit(process->readAll().left(program == "zcat" ? 2097152 : 65536)).trimmed();
                if (status == QProcess::NormalExit && code == 0 && !data.isEmpty()) print(page, commandReport(program, args, data));
                else print(page, tr("%1 returned no usable data: %2").arg(QFileInfo(process->program()).fileName(), data));
                if (studio_) commandEnded(program, args, status == QProcess::NormalExit && code == 0, data);
            }
            process->deleteLater();
        });
        connect(process, &QProcess::errorOccurred, this, [this, process, page, id, program, args](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            if (program == "ping") { probe_->setEnabled(true); savedResult(5, process->errorString()); }
            else if (pages_[page].generation == id) print(page, process->errorString());
            if (studio_ && (program == "ping" || pages_[page].generation == id)) commandEnded(program, args, false, {});
            process->deleteLater();
        });
        QTimer::singleShot(program == "ping" ? 9000 : 6000, process, [process] { if (process->state() != QProcess::NotRunning) process->kill(); });
        process->start(path, args);
    }

    void showSample(int page, Sample current, const QString &config) {
        if (current.details.isEmpty()) current.details << tr("No readable counters.");
        auto &state = pages_[page];
        const double seconds = state.clock.isValid() ? state.clock.elapsed() / 1000.0 : 0;
        current.details << changes(current, state.prior, seconds, page);
        if (studio_) presentSample(page, current, seconds);
        state.prior = std::move(current);
        state.clock.start();
        setText(page, state.prior.details.join('\n'));
        if (studio_ && seconds <= 0) { again(page); return; }  // rates need two samples: the second follows by itself
        if (page == 1) {
            if (studio_) presentKernel(config);
            if (!config.isEmpty()) print(page, schedulerConfig(config).join('\n'));
            else if (QFileInfo::exists("/proc/config.gz")) run(page, "zcat", {"/proc/config.gz"});
            else print(page, tr("Running kernel configuration unavailable."));
        }
        if (measurements_.contains(page)) print(page, measurements_.value(page));
    }

    void showUsb(const QString &events, const measurements::UsbReading &reading) {
        setText(4, events);
        const auto history = diagsrc::loadJson(diagsrc::stateDir() + "/runtime-usb-history.json").value("captures").toArray();
        if (studio_) {
            const auto usb = measurements::usb(reading, QDateTime::currentDateTime());
            usbBoard_->present(usb, history);
            judged(4, measurements::judge(usb));
        }
        for (qsizetype i = history.size(); i > 0; --i) {
            const auto capture = history.at(i - 1).toObject();
            print(4, tr("USB capture at %1").arg(capture.value("at").toString()) + '\n' +
                                     traceReport(capture.value("trace").toObject(), 4));
        }
        if (measurements_.contains(4)) print(4, measurements_.value(4));
    }

    void refresh(int page) {
        auto &state = pages_[page];
        ++state.generation;
        const bool shown = picker_->currentIndex() == page;
        if (studio_) {
            state.busy = true;
            state.started.start();
            if (state.clock.isValid() && state.clock.elapsed() > 30000) { state.clock.invalidate(); state.prior = {}; }
            if (page <= 2 || page == 4) if (shown && !said_.contains(page)) strip_->say(healthboard::Mark::Unknown, tr("Measuring…"));
        }
        if (page <= 2 || page == 4) {
            // Every /proc/<pid>, /proc/interrupts, the kernel configuration, /proc/kallsyms and the saved
            // kernel log are read on the thread pool: on the GUI thread they froze the window (every 5 s with Live).
            if (shown && report_->toPlainText().isEmpty()) report_->setPlaceholderText(tr("Measuring…"));
            const int id = state.generation;
            QPointer<RuntimeHealth> self(this);
            QThreadPool::globalInstance()->start([self, page, id] {
                Sample current;
                QString config, usb;
                measurements::UsbReading reading;
                if (page == 4) usb = usbEvents(&reading);
                else {
                    current = page == 0 ? storage() : page == 1 ? interrupts() : latency();
                    if (page == 1) {
                        current.details.prepend(scheduler());
                        current.evidence = eevdfEvidence(&current.eevdf);
                        current.extState = read("/sys/kernel/sched_ext/state", 128);
                        current.extName = read("/sys/kernel/sched_ext/root/ops", 128);
                    }
                    if (page == 1) config = read(bootConfigPath(), 2097152);
                }
                QMetaObject::invokeMethod(QCoreApplication::instance(), [self, page, id, current = std::move(current), config, usb, reading]() mutable {
                    if (!self || self->pages_[page].generation != id) return;
                    if (page == 4) self->showUsb(usb, reading);
                    else self->showSample(page, std::move(current), config);
                }, Qt::QueuedConnection);
            });
            return;
        }
        if (page == 3) {
            const auto previous = diagsrc::loadJson(baselinePath());
            const auto now = capabilities();
            const auto before = previous.value("capabilities").toObject();
            QStringList lines{tr("Running kernel %1").arg(read("/proc/sys/kernel/osrelease", 256))};
            if (before.isEmpty()) lines << tr("Save a baseline before changing kernels, then sample again after reboot.");
            else {
                lines << tr("Baseline kernel %1").arg(previous.value("kernel").toString());
                for (auto it = before.begin(); it != before.end(); ++it)
                    if (it.value().toBool() && !now.value(it.key()).toBool()) lines << tr("Missing   %1").arg(it.key());
                for (auto it = now.begin(); it != now.end(); ++it)
                    if (it.value().toBool() && !before.value(it.key()).toBool()) lines << tr("Added   %1").arg(it.key());
                if (lines.size() == 2) lines << tr("No capability changes observed.");
                lines << tr("Module and sensor visibility can also change with power mode, hotplug and driver loading.");
            }
            setText(3, lines.join('\n'));
            if (studio_) {
                const auto c = measurements::changes(read("/proc/sys/kernel/osrelease", 256), now, previous, QFileInfo(baselinePath()).lastModified());
                kernelBoard_->present(c);
                judged(3, measurements::judge(c));
            }
        } else if (page == 5) {
            setText(5, tr("Wi-Fi station statistics and kernel link quality. TX failed counts are link-layer counters."));
            const auto wireless = read("/proc/net/wireless", 8192);
            if (!wireless.isEmpty()) print(5, wireless);
            const auto interfaces = wirelessInterfaces();
            if (studio_) startWifi(wireless, interfaces);
            for (const auto &name : interfaces) {
                run(5, "iw", {"dev", name, "link"});
                run(5, "iw", {"dev", name, "station", "dump"});
            }
            if (interfaces.isEmpty()) print(5, tr("No wireless interfaces were visible."));
        } else {
            setText(6, tr("PipeWire graph snapshot. ERR is each node’s cumulative error/XRUN counter."));
            run(6, "pw-top", {"-b", "-n", "2"});  // the first pass has no numbers yet
        }
        if (measurements_.contains(page)) print(page, measurements_.value(page));
    }

    // ── Experimental ────────────────────────────────────────────────────────

    struct Said { healthboard::Mark mark; QString strong, text, aside; };

    void buildStudio(QVBoxLayout *layout, QPushButton *sample) {
        using namespace pageparts;
        layout->setContentsMargins(8, 7, 8, 7);
        layout->setSpacing(theme::GAP_S);
        while (QLayoutItem *item = layout->takeAt(0)) if (!item->layout()) delete item;
        hint_->hide();
        picker_->setFixedWidth(280);
        layout->addWidget((new ActionBar(nullptr, picker_, nullptr))->bare(HEAD_ROW));
        layout->addWidget(strip_ = new verdict::Strip);
        auto *save = primary(new QPushButton(tr("Save kernel baseline")));
        connect(save, &QPushButton::clicked, baseline_, &QAction::trigger);
        storageBoard_ = new measurementviews::StorageBoard;
        schedulerBoard_ = new measurementviews::SchedulerBoard;
        latencyBoard_ = new measurementviews::LatencyBoard;
        kernelBoard_ = new measurementviews::KernelBoard(save);
        usbBoard_ = new measurementviews::UsbBoard;
        wifiBoard_ = new measurementviews::WifiBoard;
        audioBoard_ = new measurementviews::AudioBoard;
        boards_ = {storageBoard_, schedulerBoard_, latencyBoard_, kernelBoard_, usbBoard_, wifiBoard_, audioBoard_};
        // Not a QStackedWidget: that is as tall as its tallest page, and a low window would scroll on every measurement.
        auto *place = new QWidget;
        auto *only = new QVBoxLayout(place);
        only->setContentsMargins(0, 0, 0, 0);
        for (auto *board : std::as_const(boards_)) { board->hide(); only->addWidget(board); }
        layout->addWidget(place, 1);
        report_->setFixedHeight(280);
        report_->setAccessibleName(tr("Raw readings"));
        layout->addWidget(experimentalui::disclosure(tr("Raw readings"), report_));
        layout->addWidget(report_);
        for (const auto &page : pages_) refreshrate::follow(page.timer, refreshrate::Group::Home, 5000);
        live_->setToolTip(tr("Measure again and again, also while another page is open. Several measurements can run at the same time. The interval is “Home refresh” in Preferences on Home."));
        finish(layout, new ActionBar(live_, sample, more_));
        onscreen::whenShown(this, [this] { showInterval(); });
    }

    /// /proc is read for every process, and pw-top runs for a while: not more often than this.
    static int leastInterval(int page) { return page == 5 ? 1000 : 2000; }

    void showInterval() {
        const int step = std::max(1, pages_[0].timer->interval());
        const auto every = [step](int page) { return (leastInterval(page) + step - 1) / step * step / 1000.0; };
        live_->setText(tr("Every %1 s").arg(QLocale(i18n::effective()).toString(every(picker_->currentIndex()), 'g', 3)));
        for (int page = 0; page < boards_.size(); ++page) boards_.at(page)->setInterval(every(page));
    }

    void enterPage(int page, const QString &description) {
        for (auto *board : std::as_const(boards_)) if (board != boards_.at(page)) board->hide();
        boards_.at(page)->show();
        showInterval();
        if (const auto known = said_.constFind(page); known != said_.cend()) strip_->say(known->mark, known->strong, known->text, known->aside, LIMITS());
        else strip_->say(healthboard::Mark::Unknown, tr("Not measured yet."), description);
    }

    static QString LIMITS() { return tr("The limits are Centurion’s own practical values, not a standard."); }

    void remember(int page, healthboard::Mark mark, const QString &strong, const QString &text) {
        said_[page] = {mark, strong, text, tr("measured %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")))};
        if (picker_->currentIndex() == page) strip_->say(mark, strong, text, said_.value(page).aside, LIMITS());
    }

    void judged(int page, const measurements::Verdict &v) {
        using healthboard::Mark;
        using measurements::Level;
        pages_[page].busy = false;
        remember(page, v.level == Level::Good ? Mark::Fine : v.level == Level::Watch ? Mark::Watch : v.level == Level::Problem ? Mark::Problem : Mark::Unknown, v.strong, v.text);
    }

    /// Something the person has to know now: in the raw text, and in Experimental where it is seen.
    void note(int page, const QString &text) {
        print(page, text);
        if (studio_ && picker_->currentIndex() == page) strip_->say(healthboard::Mark::Look, text);
    }

    /// The second of two samples, one second after the first.
    void again(int page) {
        const int id = pages_[page].generation;
        pages_[page].busy = true;
        QTimer::singleShot(1000, this, [this, page, id] { if (pages_[page].generation == id) refresh(page); });
    }

    void presentSample(int page, const Sample &s, double seconds) {
        if (page == 0) {
            const auto r = measurements::storage(s.storage, pages_[page].prior.storage, s.counters, pages_[page].prior.counters, seconds);
            storageBoard_->present(r);
            if (r.compared) judged(0, measurements::judge(r));
        } else if (page == 1) {
            const auto r = measurements::scheduling({s.irqPlacement, s.devices, s.layout, s.irqBalance}, s.counters, pages_[page].prior.counters, seconds);
            schedulerBoard_->present(r);
            if (r.compared) judged(1, measurements::judge(r));
        } else {
            const auto r = measurements::latency(s.counters, pages_[page].prior.counters, s.layout, s.held, s.counted, seconds);
            latencyBoard_->present(r);
            if (r.compared) judged(2, measurements::judge(r));
        }
    }

    void presentKernel(const QString &config) {
        schedulerBoard_->setKernel(measurements::schedulerName(pages_[1].prior.extState, pages_[1].prior.extName, config, pages_[1].prior.eevdf), pages_[1].prior.evidence, config.isEmpty() ? QStringList() : schedulerConfig(config));
    }

    void startWifi(const QString &wireless, const QStringList &interfaces) {
        QList<measurements::Link> found = measurements::parseWireless(wireless);
        for (const auto &name : interfaces)
            if (std::none_of(found.cbegin(), found.cend(), [&name](const auto &l) { return l.interface == name; })) { measurements::Link l; l.interface = name; found << l; }
        fresh_ = found;
        missing_.clear();
        pending_ = 2 * int(interfaces.size());
        if (!said_.contains(5)) strip_->say(healthboard::Mark::Unknown, tr("Measuring…"));
        if (!pending_) wifiDone();
    }

    void wifiDone() {
        auto &side = pages_[5].side;
        const double seconds = side.isValid() ? side.elapsed() / 1000.0 : 0;
        const bool paired = seconds > 0 && seconds <= 30 && !links_.isEmpty();
        for (auto &now : fresh_)
            for (const auto &before : std::as_const(links_)) if (paired && before.interface == now.interface) measurements::compare(now, before);
        links_ = fresh_;
        side.start();
        const measurements::Wifi w{links_, packets_, missing_};
        const bool counted = std::any_of(links_.cbegin(), links_.cend(), [](const auto &l) { return l.packets.has_value(); });
        if (!paired && counted) { again(5); return; }
        wifiBoard_->present(w);
        judged(5, measurements::judge(w));
    }

    void commandEnded(const QString &program, const QStringList &args, bool ok, const QString &data) {
        if (program == "zcat") {
            if (ok) presentKernel(data);
        } else if (program == "iw") {
            for (auto &link : fresh_) {
                if (link.interface != args.value(1)) continue;
                if (ok && args.contains("link")) measurements::readLink(link, data);
                else if (ok) measurements::readStation(link, data);
            }
            if (!ok && args.contains("link")) missing_ = tr("Speeds and packet counts are missing: the program “iw” is not installed or gave no answer.");
            if (--pending_ == 0) wifiDone();
        } else if (program == "ping") {
            packets_ = ok ? measurements::parsePing(args.value(2), args.last(), data) : std::nullopt;
            wifiBoard_->showProbe(packets_, tr("The test did not work. %1").arg(data.section('\n', -1)));
            refreshIfShown(5);
        } else if (program == "pw-top") {
            const auto now = ok ? measurements::parseTop(data) : QList<measurements::Node>();
            if (now.isEmpty()) {
                pages_[6].busy = false;
                remember(6, healthboard::Mark::Unknown, tr("PipeWire could not be asked."), tr("The program “pw-top” is not installed, or PipeWire does not run."));
                return;
            }
            auto &side = pages_[6].side;
            const auto a = measurements::audio(now, nodes_, side.isValid() ? side.elapsed() / 1000.0 : 0);
            nodes_ = now;
            side.start();
            audioBoard_->present(a);
            judged(6, measurements::judge(a));
        }
    }

    const bool studio_;
    std::array<Page, PAGES> pages_;
    QStringList names_;
    verdict::Strip *strip_ = nullptr;
    QList<measurementviews::Board *> boards_;
    measurementviews::StorageBoard *storageBoard_ = nullptr;
    measurementviews::SchedulerBoard *schedulerBoard_ = nullptr;
    measurementviews::LatencyBoard *latencyBoard_ = nullptr;
    measurementviews::KernelBoard *kernelBoard_ = nullptr;
    measurementviews::UsbBoard *usbBoard_ = nullptr;
    measurementviews::WifiBoard *wifiBoard_ = nullptr;
    measurementviews::AudioBoard *audioBoard_ = nullptr;
    QMap<int, Said> said_;    ///< what each measurement last said
    int shownPage_ = 0, pending_ = 0;
    QList<measurements::Link> links_, fresh_;
    std::optional<measurements::Probe> packets_;
    QString missing_;
    QList<measurements::Node> nodes_;

    QComboBox *picker_;
    QCheckBox *live_;
    QPushButton *more_;
    QLabel *hint_;
    QAction *baseline_, *ratio_, *manualRatio_, *trace_, *probe_;
    QMap<int, QString> measurements_;
    QPlainTextEdit *report_;
};
}

QWidget *runtimeHealthPage(QWidget *parent) {
    return new RuntimeHealth(parent);
}

QStringList runningMeasurements(const QWidget *window) {
    QStringList out;
    for (const auto *page : window->findChildren<RuntimeHealth *>()) out << page->running();
    return out;
}

void stopMeasurements(QWidget *window) {
    for (auto *page : window->findChildren<RuntimeHealth *>()) page->stopAll();
}

#include "runtimehealth.moc"
