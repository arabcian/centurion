#include "runtimehealth.h"
#include "diagsources.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QLineEdit>
#include <QProcessEnvironment>
#include <QMap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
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

using Counts = QMap<QString, quint64>;
void record(Counts &result, const QString &key, const QString &value) {
    bool ok = false;
    const auto n = value.toULongLong(&ok);
    if (ok) result.insert(key, n);
}

struct Sample {
    Counts counters;
    QStringList details;
};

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
    for (const auto &line : read("/proc/diskstats").split('\n')) {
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
    if (!config.contains("CONFIG_SCHED_ALT=y") && config.contains("CONFIG_FAIR_GROUP_SCHED=y"))
        result << QObject::tr("Fair scheduler configured. EEVDF depends on the kernel source.");
    return result;
}

QString bootConfigPath() {
    return "/boot/config-" + read("/proc/sys/kernel/osrelease", 256);
}

QString scheduler() {
    return QStringList{QObject::tr("Kernel %1").arg(read("/proc/sys/kernel/osrelease", 256)),
                       QObject::tr("sched_ext state   %1").arg(shown(read("/sys/kernel/sched_ext/state", 128))),
                       QObject::tr("sched_ext scheduler   %1").arg(shown(read("/sys/kernel/sched_ext/root/ops", 128))),
                       QObject::tr("sched_schedstats   %1").arg(shown(read("/proc/sys/kernel/sched_schedstats", 128)))}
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
    s.details << QObject::tr("irqbalance   %1").arg(busy ? QObject::tr("running") : QObject::tr("not observed"));
    if (busy) s.details << QObject::tr("irqbalance can overwrite manual IRQ placement.");
    if (!groups.isEmpty()) {
        auto groupList = groups.values();
        groupList.sort();
        s.details << QObject::tr("L3 CPU groups (shared cache)   %1").arg(groupList.join(" | "));
    }
    QMap<QString, QString> owners;
    const QDir pci("/sys/bus/pci/devices");
    for (const auto &device : pci.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto base = pci.filePath(device) + '/';
        const auto driver = QFileInfo(base + "driver").symLinkTarget().section('/', -1);
        for (const auto &irq : QDir(base + "msi_irqs").entryList(QDir::Files))
            owners.insert(irq, device + ' ' + driver);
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
        const auto base = "/proc/irq/" + id + '/';
        const auto requested = read(base + "smp_affinity_list", 256);
        const auto effective = read(base + "effective_affinity_list", 256);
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

QString usbEvents() {
    static const QRegularExpression match(
        "(?:usb (?:[0-9]+-|usb)|xhci_hcd|device descriptor read).*(?:disconnect|reset|error|timeout|suspend|resume|new .*USB device)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression port(QStringLiteral(R"(\busb (\d+-[\d.]+):)"));
    QStringList history, details;
    QMap<QString, int> portEvents;
    for (const auto &line : diagsrc::savedKernel()) {
        if (!match.match(line.text).hasMatch()) continue;
        history << line.time + " [" + line.boot + "] " + line.text;
        const auto m = port.match(line.text);
        if (m.hasMatch()) ++portEvents[m.captured(1)];
    }
    const QDir usb("/sys/bus/usb/devices");
    for (const auto &name : usb.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto device = usb.filePath(name) + '/';
        const auto vendor = read(device + "idVendor", 32), product = read(device + "idProduct", 32);
        if (vendor.isEmpty() || product.isEmpty()) continue;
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
        if (n && *n && (page != 0 || it.key().startsWith("PID "))) deltas.append({*n, it.key()});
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
        std::sort(busiestIrqs.begin(), busiestIrqs.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        for (const auto &[total, irq] : busiestIrqs.mid(0, 5)) {
            const auto [count, group] = busiestGroups.value(irq);
            lines << QObject::tr("%1   %2% handled by L3 CPUs %3. Check whether its workload uses that group.")
                         .arg(irq).arg(100.0 * count / total, 0, 'f', 0).arg(group);
        }
    }
    lines << QObject::tr("Changes over %1 s").arg(seconds, 0, 'f', 1);
    for (const auto &[n, key] : deltas.mid(0, 36)) lines << QStringLiteral("%1   +%2").arg(key).arg(n);
    return lines.join('\n');
}

class RuntimeHealth : public QWidget {
    Q_OBJECT
public:
    explicit RuntimeHealth(QWidget *parent) : QWidget(parent) {
        auto *layout = new QVBoxLayout(this);
        auto *row = new QHBoxLayout;
        picker_ = new QComboBox;
        picker_->addItems({tr("Storage and I/O"), tr("Scheduler and IRQs"), tr("Latency and wakeups"),
                           tr("Kernel changes"), tr("USB reliability"), tr("Wi-Fi link"), tr("PipeWire XRUNs")});
        auto *sample = new QPushButton(tr("Sample"));
        auto *live = new QCheckBox(tr("Live"));
        live->setToolTip(tr("Sample every five seconds while the page is visible."));
        auto *timer = new QTimer(this);
        timer->setInterval(5000);
        connect(live, &QCheckBox::toggled, timer, [timer](bool enabled) {
            if (enabled) timer->start();
            else timer->stop();
        });
        connect(timer, &QTimer::timeout, this, [this] {
            const auto page = picker_->currentIndex();
            if (isVisible() && page != 3 && page != 4) refresh();
        });
        baseline_ = new QPushButton(tr("Save kernel baseline"));
        ratio_ = new QPushButton(tr("SSD write amplification…"));
        row->addWidget(picker_, 1);
        row->addWidget(sample);
        row->addWidget(live);
        row->addWidget(baseline_);
        row->addWidget(ratio_);
        layout->addLayout(row);
        report_ = new QPlainTextEdit;
        report_->setReadOnly(true);
        report_->setMaximumBlockCount(2500);
        layout->addWidget(report_);
        connect(sample, &QPushButton::clicked, this, &RuntimeHealth::refresh);
        connect(picker_, &QComboBox::currentIndexChanged, this, [this](int page) {
            baseline_->setVisible(page == 3);
            ratio_->setVisible(page == 0);
            prior_ = {};
            commandCounters_.clear();
            clock_.invalidate();
            refresh();
        });
        connect(baseline_, &QPushButton::clicked, this, [this] {
            const auto error = diagsrc::saveJson(baselinePath(), {{"kernel", read("/proc/sys/kernel/osrelease", 256)},
                                                                 {"capabilities", capabilities()}});
            refresh();
            if (!error.isEmpty()) report_->appendPlainText(error);
        });
        connect(ratio_, &QPushButton::clicked, this, &RuntimeHealth::writeAmplification);
        baseline_->hide();
        report_->setPlainText(tr("Select a report and press Sample. Capture repeated samples to see counter changes."));
    }

    ~RuntimeHealth() override {
        for (auto *process : findChildren<QProcess *>(Qt::FindDirectChildrenOnly)) {
            process->disconnect(this);
            if (process->state() != QProcess::NotRunning) process->kill();
        }
    }

private:
    QString baselinePath() const {
        return diagsrc::stateDir() + "/runtime-kernel-baseline.json";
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
            report_->appendPlainText(tr("Cannot calculate the ratio. Check the counters and sample after additional host writes."));
            return;
        }
        const auto ratio = double(values[3] - values[2]) / double(values[1] - values[0]);
        report_->appendPlainText(tr("SSD write amplification estimate   %1×").arg(ratio, 0, 'f', 2));
    }

    QString counterChange(const QString &key, const QString &value) {
        bool ok = false;
        const auto current = value.toULongLong(&ok);
        if (!ok) return {};
        const auto prev = commandCounters_.constFind(key);
        const QString change = prev != commandCounters_.cend() && current > *prev
            ? QStringLiteral("%1 +%2").arg(key).arg(current - *prev) : QString();
        commandCounters_.insert(key, current);
        return change;
    }

    QString commandReport(const QString &program, const QStringList &args, const QString &data) {
        if (program == "zcat") return schedulerConfig(data).join('\n');
        QStringList changes;
        if (program == "iw" && args.contains("station")) {
            QString station;
            for (const auto &line : data.split('\n')) {
                const auto content = line.trimmed();
                if (content.startsWith("Station ")) station = fields(content).value(1);
                const auto key = content.section(':', 0, 0);
                if (!station.isEmpty() && (key == "tx retries" || key == "tx failed" || key == "tx packets")) {
                    const auto change = counterChange(args.value(1) + ' ' + station + ' ' + key, fields(content).last());
                    if (!change.isEmpty()) changes << change;
                }
            }
        } else if (program == "pw-top") {
            for (const auto &line : data.split('\n')) {
                const auto f = fields(line);
                if (f.size() < 11 || f[0].size() != 1 || !f[1][0].isDigit()) continue;
                const auto change = counterChange("XRUN " + f[1] + ' ' + f.mid(10).join(' '), f[8]);
                if (!change.isEmpty()) changes << change;
            }
        }
        return changes.isEmpty() ? data : data + QStringLiteral("\n\n") + tr("Increases since last sample") + '\n' + changes.join('\n');
    }

    void run(const QString &program, const QStringList &args) {
        auto path = QStandardPaths::findExecutable(program);
        if (path.isEmpty()) path = QStandardPaths::findExecutable(program, {"/usr/sbin", "/usr/bin", "/sbin", "/bin"});
        if (path.isEmpty()) {
            report_->appendPlainText(tr("%1 is unavailable.").arg(program));
            return;
        }
        const auto id = generation_;
        auto *process = new QProcess(this);
        process->setProcessChannelMode(QProcess::MergedChannels);
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("LC_ALL", "C");
        process->setProcessEnvironment(env);
        connect(process, &QProcess::finished, this, [this, process, id, program, args](int code, QProcess::ExitStatus status) {
            if (generation_ == id) {
                const auto data = QString::fromLocal8Bit(process->readAll().left(program == "zcat" ? 2097152 : 65536)).trimmed();
                if (status == QProcess::NormalExit && code == 0 && !data.isEmpty()) report_->appendPlainText(commandReport(program, args, data));
                else report_->appendPlainText(tr("%1 returned no usable data: %2").arg(QFileInfo(process->program()).fileName(), data));
            }
            process->deleteLater();
        });
        connect(process, &QProcess::errorOccurred, this, [this, process, id](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            if (generation_ == id) report_->appendPlainText(process->errorString());
            process->deleteLater();
        });
        QTimer::singleShot(6000, process, [process] { if (process->state() != QProcess::NotRunning) process->kill(); });
        process->start(path, args);
    }

    void refresh() {
        ++generation_;
        const int page = picker_->currentIndex();
        if (page <= 2) {
            auto current = page == 0 ? storage() : page == 1 ? interrupts() : latency();
            if (page == 1) current.details.prepend(scheduler());
            if (current.details.isEmpty()) current.details << tr("No readable counters.");
            current.details << changes(current, prior_, clock_.isValid() ? clock_.elapsed() / 1000.0 : 0, page);
            prior_ = std::move(current);
            clock_.start();
            report_->setPlainText(prior_.details.join('\n'));
            if (page == 1) {
                const auto path = bootConfigPath();
                const auto config = read(path, 2097152);
                if (!config.isEmpty()) report_->appendPlainText(schedulerConfig(config).join('\n'));
                else if (QFileInfo::exists("/proc/config.gz")) run("zcat", {"/proc/config.gz"});
                else report_->appendPlainText(tr("Running kernel configuration unavailable."));
            }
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
            report_->setPlainText(lines.join('\n'));
        } else if (page == 4) {
            report_->setPlainText(usbEvents());
        } else if (page == 5) {
            report_->setPlainText(tr("Wi-Fi station statistics and kernel link quality. TX failed counts are link-layer counters."));
            const auto wireless = read("/proc/net/wireless", 8192);
            if (!wireless.isEmpty()) report_->appendPlainText(wireless);
            const QDir net("/sys/class/net");
            bool haveWireless = false;
            for (const auto &name : net.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                if (!QFileInfo::exists(net.filePath(name + "/phy80211")) && !QFileInfo::exists(net.filePath(name + "/wireless"))) continue;
                haveWireless = true;
                run("iw", {"dev", name, "link"});
                run("iw", {"dev", name, "station", "dump"});
            }
            if (!haveWireless) report_->appendPlainText(tr("No wireless interfaces were visible."));
        } else {
            report_->setPlainText(tr("PipeWire graph snapshot. ERR is each node’s cumulative error/XRUN counter."));
            run("pw-top", {"-b", "-n", "1"});
        }
    }

    QComboBox *picker_;
    QPushButton *baseline_, *ratio_;
    QPlainTextEdit *report_;
    QElapsedTimer clock_;
    Sample prior_;
    Counts commandCounters_;
    int generation_ = 0;
};
}

QWidget *runtimeHealthPage(QWidget *parent) {
    return new RuntimeHealth(parent);
}

#include "runtimehealth.moc"
