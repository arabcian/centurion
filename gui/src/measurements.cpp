#include "measurements.h"

#include <QCoreApplication>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace measurements {
namespace {
struct Words { Q_DECLARE_TR_FUNCTIONS(measurements) };

QStringList fields(const QString &line) {
    static const QRegularExpression space(QStringLiteral("\\s+"));
    return line.split(space, Qt::SkipEmptyParts);
}
/// The number a text starts with: "-47 dBm", "2401.9 MBit/s 160MHz", "1.2k".
std::optional<double> leading(const QString &text) {
    static const QRegularExpression number(QStringLiteral(R"(^\s*(?:[A-Za-z]=)?\s*(-?\d+(?:\.\d+)?)([kKM]?))"));
    const auto m = number.match(text);
    if (!m.hasMatch()) return {};
    const double scale = m.captured(2).isEmpty() ? 1 : m.captured(2) == QLatin1String("M") ? 1e6 : 1e3;
    return m.captured(1).toDouble() * scale;
}
void sortDown(QList<Row> &rows) { std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.value > b.value; }); }
QLocale &numbers() { static QLocale locale; return locale; }
QString number(double value, int decimals = 0) { return numbers().toString(value, 'f', decimals); }
QString amount(double value) { return number(value, value < 10 ? 1 : 0); }
QList<Row> rowsOf(const QMap<QString, double> &values, const QMap<QString, QString> &tips = {}) {
    QList<Row> rows;
    for (auto it = values.cbegin(); it != values.cend(); ++it) if (it.value() > 0) rows << Row{it.key(), it.value(), {}, tips.value(it.key())};
    sortDown(rows);
    return rows;
}
}  // namespace

void setNumbers(const QLocale &locale) { numbers() = locale; }
QString others(int count) { return Words::tr("%1 others").arg(count); }

QSet<int> cpuList(const QString &list) {
    QSet<int> result;
    for (const auto &range : list.split(',', Qt::SkipEmptyParts)) {
        bool startOk = false, endOk = false;
        const int start = range.section('-', 0, 0).toInt(&startOk);
        const int end = range.section('-', -1).toInt(&endOk);
        if (!startOk || !endOk || start < 0 || end < start || end >= 8192) continue;
        for (int cpu = start; cpu <= end; ++cpu) result.insert(cpu);
    }
    return result;
}

std::optional<quint64> increase(const Counts &now, const Counts &before, const QString &key) {
    const auto n = now.constFind(key), b = before.constFind(key);
    if (n == now.cend() || b == before.cend() || *n < *b) return {};
    return *n - *b;
}

std::optional<double> pressure(const QString &text) {
    static const QRegularExpression some(QStringLiteral(R"(some avg10=(\d+(?:\.\d+)?))"));
    const auto m = some.match(text);
    return m.hasMatch() ? std::optional(m.captured(1).toDouble()) : std::nullopt;
}

QString bytes(double value) {
    if (value >= 1e12) return Words::tr("%1 TB").arg(amount(value / 1e12));
    if (value >= 1e9) return Words::tr("%1 GB").arg(amount(value / 1e9));
    if (value >= 1e6) return Words::tr("%1 MB").arg(amount(value / 1e6));
    return Words::tr("%1 kB").arg(number(std::ceil(value / 1e3)));
}

// ── Processor layout ────────────────────────────────────────────────────────

QString groupName(const Topology &layout, const QString &cache) {
    QList<QPair<int, QString>> groups;
    for (const QString &g : layout.cache) {
        const auto cpus = cpuList(g);
        if (cpus.isEmpty()) continue;
        const QPair<int, QString> one{*std::min_element(cpus.cbegin(), cpus.cend()), g};
        if (!groups.contains(one)) groups << one;
    }
    if (groups.size() < 2) return {};
    std::sort(groups.begin(), groups.end());
    for (int i = 0; i < groups.size(); ++i)
        if (groups.at(i).second == cache) return layout.amd ? QStringLiteral("CCD%1").arg(i) : Words::tr("Group %1").arg(i + 1);
    return {};
}

QList<Core> cores(const Topology &layout) {
    QList<Core> result;
    QMap<QString, qsizetype> at;
    for (auto it = layout.threads.cbegin(); it != layout.threads.cend(); ++it) {  // in the order of the CPU numbers
        const QString key = it.value().isEmpty() ? QString::number(it.key()) : it.value();
        if (const auto known = at.constFind(key); known != at.cend()) { result[*known].cpus << it.key(); continue; }
        at.insert(key, result.size());
        result << Core{int(result.size()), groupName(layout, layout.cache.value(it.key())), {it.key()}};
    }
    std::stable_sort(result.begin(), result.end(), [](const Core &a, const Core &b) { return a.group < b.group; });
    return result;
}

// ── Storage ─────────────────────────────────────────────────────────────────

double Volume::percent(double of) const { return segments() > 0 ? std::clamp(100 * of / segments(), 0.0, 100.0) : 0; }

QList<Drive> parseDiskstats(const QString &text) {
    QList<Drive> result;
    for (const auto &line : text.split('\n')) {
        const auto f = fields(line);
        if (f.size() < 14) continue;
        Drive d;
        d.name = f[2];
        d.reads = f[3].toULongLong();
        d.readSectors = f[5].toULongLong();
        d.readMs = f[6].toULongLong();
        d.writes = f[7].toULongLong();
        d.writeSectors = f[9].toULongLong();
        d.writeMs = f[10].toULongLong();
        d.waiting = f[11].toULongLong();
        d.busyMs = f[12].toULongLong();
        d.queueMs = f[13].toULongLong();
        result << d;
    }
    return result;
}

QMap<QString, QString> parseMounts(const QString &mountinfo) {
    QMap<QString, QString> result;
    for (const auto &line : mountinfo.split('\n')) {
        const auto f = fields(line);
        if (f.size() < 5) continue;
        QString path = f[4];
        path.replace(QLatin1String("\\040"), QLatin1String(" "));
        const auto known = result.constFind(f[2]);
        if (known == result.cend() || path.size() < known->size()) result.insert(f[2], path);
    }
    return result;
}

Storage storage(const StorageReading &now, const StorageReading &before, const Counts &counts, const Counts &earlier, double seconds) {
    Storage s;
    s.compared = seconds > 0;
    s.seconds = seconds;
    s.held = now.held;
    s.volumes = now.volumes;
    double requests = 0, waited = 0, most = -1;
    for (const Drive &d : now.drives) {
        DriveRate r;
        r.drive = d;
        const auto old = std::find_if(before.drives.cbegin(), before.drives.cend(), [&d](const Drive &o) { return o.name == d.name; });
        if (s.compared && old != before.drives.cend() && d.reads >= old->reads && d.writes >= old->writes && d.readSectors >= old->readSectors &&
            d.writeSectors >= old->writeSectors && d.queueMs >= old->queueMs && d.busyMs >= old->busyMs && d.readMs >= old->readMs && d.writeMs >= old->writeMs) {
            r.read = double(d.readSectors - old->readSectors) * 512 / 1e6 / seconds;
            r.write = double(d.writeSectors - old->writeSectors) * 512 / 1e6 / seconds;
            const double reads = double(d.reads - old->reads), writes = double(d.writes - old->writes);
            if (reads > 0) r.readWait = double(d.readMs - old->readMs) / reads;
            if (writes > 0) r.writeWait = double(d.writeMs - old->writeMs) / writes;
            r.queue = double(d.queueMs - old->queueMs) / (seconds * 1000);
            r.busy = std::min(100.0, double(d.busyMs - old->busyMs) / (seconds * 10));
            if (!d.apart) {
                requests += reads + writes;
                waited += double(d.readMs - old->readMs) + double(d.writeMs - old->writeMs);
            }
        }
        if (d.apart) { s.apart << r; continue; }
        s.read += r.read;
        s.write += r.write;
        s.waiting += d.waiting;
        if (r.busy > most) { most = r.busy; s.busiest = int(s.drives.size()); }
        s.drives << r;
    }
    if (requests > 0) s.wait = waited / requests;
    if (!s.compared) return s;
    QMap<QString, double> writers;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("PID "))) continue;
        const auto more = increase(counts, earlier, it.key());
        if (!more || !*more) continue;
        QString name = it.key().section(' ', 2);
        if (name.startsWith(QLatin1String("kworker"))) name = Words::tr("kworker (write-back)");
        writers[name] += double(*more) / seconds;
    }
    s.writers = rowsOf(writers);
    return s;
}

Verdict judge(const Storage &s) {
    if (s.drives.isEmpty()) return {Level::Unknown, Words::tr("No drive could be read."), {}};
    Verdict bad{Level::Good, {}, {}};
    const auto worse = [&bad](Level level, const QString &strong, const QString &text) { if (level > bad.level) bad = {level, strong, text}; };
    if (s.held && *s.held >= limits::IO_PRESSURE_BAD)
        worse(Level::Problem, Words::tr("Programs are held up by the drives."), Words::tr("They waited %1% of the last ten seconds for a drive.").arg(number(*s.held)));
    if (s.held && *s.held >= limits::IO_PRESSURE_WATCH)
        worse(Level::Watch, Words::tr("Programs wait for the drives now and then."), Words::tr("They waited %1% of the last ten seconds.").arg(number(*s.held)));
    for (const DriveRate &d : s.drives) {
        const double allowed = d.drive.spinning ? limits::SPINNING : 1;
        const bool reads = d.readWait.value_or(0) > limits::READ_WAIT_MS * allowed, writes = d.writeWait.value_or(0) > limits::WRITE_WAIT_MS * allowed;
        if (reads || writes)
            worse(Level::Watch, Words::tr("%1 answers slowly.").arg(d.drive.name),
                  (reads ? Words::tr("A read takes %1 ms on average.") : Words::tr("A write takes %1 ms on average.")).arg(number(reads ? *d.readWait : *d.writeWait)));
    }
    for (const Volume &v : s.volumes) {
        if (!v.free || !v.size || v.percent(double(*v.free)) >= limits::FREE_SEGMENTS) continue;
        const QString name = v.mount.isEmpty() ? v.device : v.mount;
        worse(Level::Watch, Words::tr("The drives are fast, but %1 is fragmented.").arg(name),
              Words::tr("Only %1% of its space is still in whole free blocks; new files are written in pieces. Freeing some space helps most.").arg(number(v.percent(double(*v.free)), 0)));
    }
    if (bad.level > Level::Good) return bad;
    const QString blind = s.held ? QString() : QLatin1Char(' ') + Words::tr("How long programs waited is not known: this kernel has no I/O pressure readings (CONFIG_PSI).");
    if (!s.compared) return {Level::Unknown, Words::tr("Measure once more."), Words::tr("Speeds follow from two readings.")};
    if (s.read + s.write < 0.1) return {Level::Good, Words::tr("The drives are idle."), Words::tr("Nothing was read or written in the last %1 s.").arg(number(s.seconds)) + blind};
    return {Level::Good, Words::tr("The drives keep up."), (s.wait ? Words::tr("A request takes %1 ms on average.").arg(number(*s.wait, 2)) : QString()) + blind};
}

// ── Scheduler and interrupts ────────────────────────────────────────────────

QMap<int, double> loads(const Counts &now, const Counts &before) {
    QMap<int, double> result;
    for (auto it = now.cbegin(); it != now.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("CPU")) || !it.key().endsWith(QLatin1String(" total ticks"))) continue;
        const QString id = it.key().section(' ', 0, 0);
        const auto ticks = increase(now, before, it.key()), idle = increase(now, before, id + QStringLiteral(" idle ticks"));
        if (ticks && *ticks && idle && *idle <= *ticks) result.insert(id.mid(3).toInt(), 1.0 - double(*idle) / double(*ticks));
    }
    return result;
}

QList<int> suggestion(const IrqPlacement &placement, const QString &group, quint64 total, const QMap<int, double> &load, const QMap<int, QString> &threads) {
    if (total < 32 || placement.shared || placement.local.isEmpty()) return {};
    auto candidates = placement.local & placement.allowed & cpuList(group);
    if (candidates.isEmpty()) candidates = placement.local & placement.allowed;
    QList<QPair<double, int>> ranked;
    for (const int cpu : candidates) if (const auto l = load.constFind(cpu); l != load.cend()) ranked << qMakePair(*l, cpu);
    std::sort(ranked.begin(), ranked.end());
    QSet<QString> selectedCores;
    QSet<int> selected;
    for (const auto &one : ranked) {
        const QString core = threads.value(one.second).isEmpty() ? QString::number(one.second) : threads.value(one.second);
        if (selectedCores.contains(core)) continue;
        selectedCores.insert(core);
        selected.insert(one.second);
        if (selected.size() >= 2) break;
    }
    if (selected.isEmpty() || selected == placement.effective) return {};
    auto ids = selected.values();
    std::sort(ids.begin(), ids.end());
    return ids;
}

QString interruptName(const QString &key, const QString &device) {
    // "IRQ 45 0000:02:00.0 nvme IR-PCI-MSIX-0000:02:00.0 1-edge nvme0q1": the last word is the driver's own name for it.
    const QString own = key.section(' ', -1);
    if (device.isEmpty()) return own;
    const QString plain = device.size() > 34 ? device.left(33).trimmed() + QStringLiteral("…") : device;
    return QStringLiteral("%1 (%2)").arg(plain, own);
}

Scheduling scheduling(const SchedulerReading &now, const Counts &counts, const Counts &earlier, double seconds) {
    Scheduling s;
    s.compared = seconds > 0;
    s.balanced = now.balance;
    const auto load = loads(counts, earlier);
    double sum = 0, most = -1;
    for (const double l : load) sum += l;
    s.load = load.isEmpty() ? 0 : 100 * sum / double(load.size());
    for (const Core &c : cores(now.layout)) {
        CoreValue v{c, {}};
        for (const int cpu : c.cpus) if (load.contains(cpu)) v.value = std::max(v.value.value_or(0), 100 * load.value(cpu));
        if (v.value && *v.value > most) { most = *v.value; s.busiest = int(s.cores.size()); }
        s.cores << v;
    }
    if (!s.compared) return s;
    QMap<QString, quint64> totals;
    QMap<QString, QPair<quint64, QString>> homes;  // the L3 group that takes the most of it
    QMap<QString, quint64> perCpu;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("IRQ "))) continue;
        const auto more = increase(counts, earlier, it.key());
        if (!more || !*more) continue;
        const auto cut = it.key().lastIndexOf(QLatin1String(" / "));
        const QString irq = it.key().left(cut), where = it.key().mid(cut + 3);
        if (where.startsWith(QLatin1String("L3 CPUs "))) {
            if (*more > homes.value(irq).first) homes[irq] = {*more, where.mid(8)};
        } else {
            totals[irq] += *more;
            perCpu[where] += *more;
        }
    }
    quint64 all = 0;
    for (const quint64 n : std::as_const(totals)) all += n;
    s.perSecond = double(all) / seconds;
    for (auto it = perCpu.cbegin(); it != perCpu.cend(); ++it) {
        const double share = all ? 100.0 * double(it.value()) / double(all) : 0;
        if (share > s.oneCore) { s.oneCore = share; s.oneCpu = it.key().mid(3).toInt(); }
    }
    for (auto it = totals.cbegin(); it != totals.cend(); ++it)
        s.interrupts << Row{interruptName(it.key(), now.devices.value(it.key())), double(it.value()) / seconds, {}, it.key()};
    sortDown(s.interrupts);
    for (const Row &r : std::as_const(s.interrupts)) {
        if (s.placements.size() == 5) break;
        const auto home = homes.constFind(r.tip);
        if (home == homes.cend()) continue;
        const quint64 total = totals.value(r.tip);
        s.placements << Placement{r.name, r.tip, groupName(now.layout, home->second), 100.0 * double(home->first) / double(total),
                                  suggestion(now.placement.value(r.tip), home->second, total, load, now.layout.threads)};
    }
    return s;
}

Verdict judge(const Scheduling &s) {
    if (s.cores.isEmpty()) return {Level::Unknown, Words::tr("The processor cores could not be read."), {}};
    if (!s.compared) return {Level::Unknown, Words::tr("Measure once more."), Words::tr("Loads follow from two readings.")};
    if (s.busiest >= 0 && s.cores.at(s.busiest).value.value_or(0) >= limits::CORE_FULL && s.load < limits::CORES_IDLE)
        return {Level::Watch, Words::tr("Core %1 is full while the others have room.").arg(s.cores.at(s.busiest).core.number),
                Words::tr("A program that uses one core only sets the pace. All cores together: %1%.").arg(number(s.load))};
    if (s.oneCore >= limits::IRQ_SHARE && s.perSecond >= limits::IRQ_RATE)
        return {Level::Watch, Words::tr("One processor thread takes most interrupts."),
                Words::tr("CPU %1 handles %2% of %3 interrupts a second.").arg(s.oneCpu).arg(number(s.oneCore), number(s.perSecond))};
    if (s.load >= limits::CORE_FULL)
        return {Level::Good, Words::tr("All cores are busy."), Words::tr("The processor is %1% used; the work is spread over all of it.").arg(number(s.load))};
    return {Level::Good, Words::tr("The work is spread well."), Words::tr("The cores are %1% busy and no core is the bottleneck.").arg(number(s.load))};
}

QString schedulerName(const QString &extState, const QString &extName, const QString &config, bool eevdf) {
    if (extState == QLatin1String("enabled") && !extName.isEmpty()) return extName;
    if (config.contains(QLatin1String("CONFIG_SCHED_PDS=y"))) return QStringLiteral("PDS");
    if (config.contains(QLatin1String("CONFIG_SCHED_BMQ=y"))) return QStringLiteral("BMQ");
    return eevdf ? QStringLiteral("EEVDF") : QString();
}

// ── Latency ─────────────────────────────────────────────────────────────────

QString wakerName(const QString &source) {
    const QString name = source.section(QStringLiteral(" ("), 0, 0), where = source.section(QStringLiteral(" ("), 1);
    const auto has = [&](const char *part) { return name.contains(QLatin1String(part), Qt::CaseInsensitive) || where.contains(QLatin1String(part), Qt::CaseInsensitive); };
    if (has("PNP0C0D") || name.startsWith(QLatin1String("LID"))) return Words::tr("Lid switch");
    if (has("PNP0C0C") || has("LNXPWRBN")) return Words::tr("Power button");
    if (has("PNP0C0E")) return Words::tr("Sleep button");
    if (has("ACPI0003")) return Words::tr("Power adapter");
    if (has("PNP0C0A")) return Words::tr("Battery");
    if (has("PNP0C09")) return Words::tr("Embedded controller");
    if (has("alarmtimer") || has("rtc")) return Words::tr("Clock alarm");
    if (has("i8042") || has("serio")) return Words::tr("Built-in keyboard");
    static const QRegularExpression usb(QStringLiteral(R"(/usb\d+/(?:[^/]+/)*(\d+-[\d.]+)(?:[/):]|$))"));
    if (const auto m = usb.match(where + QLatin1Char(')')); m.hasMatch()) return Words::tr("USB device at port %1").arg(m.captured(1));
    if (has("/usb") || has("xhci")) return Words::tr("USB controller");
    return name;
}

Latency latency(const Counts &counts, const Counts &earlier, const Topology &layout, std::optional<double> held, bool counted, double seconds) {
    Latency l;
    l.compared = seconds > 0;
    l.counted = counted;
    l.seconds = seconds;
    l.held = held;
    QMap<int, double> perCpu;
    double waited = 0, slices = 0;
    QMap<QString, double> programs, wakers, softirqs;
    QMap<QString, QString> raw;
    double ticks = 0;
    bool timers = false;
    if (l.compared) {
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            const QString &key = it.key();
            const auto more = increase(counts, earlier, key);
            if (!more) continue;
            if (key.endsWith(QLatin1String(" timeslices"))) {
                const QString cpu = key.section(' ', 0, 0);
                const auto wait = increase(counts, earlier, cpu + QStringLiteral(" runnable wait (ns)"));
                if (!wait || !*more) continue;
                perCpu.insert(cpu.mid(3).toInt(), double(*wait) / double(*more) / 1000);
                waited += double(*wait);
                slices += double(*more);
            } else if (key.startsWith(QLatin1String("Leader "))) {
                if (*more >= 10000) programs[key.section(' ', 2).chopped(int(qstrlen(" runnable wait (ns)")))] += double(*more) / 1e6;
            } else if (key.startsWith(QLatin1String("Wake source "))) {
                if (!*more) continue;
                const QString name = wakerName(key.mid(12));
                l.wakes += *more;
                wakers[name] += double(*more);
                raw[name] = key.mid(12);
            } else if (key.startsWith(QLatin1String("Local timer "))) {
                timers = true;
                ticks += double(*more);
            } else if (key.contains(QLatin1String(": CPU"))) {
                softirqs[key.section(':', 0, 0)] += double(*more) / seconds;
            }
        }
    }
    if (slices > 0) l.mean = waited / slices / 1000;
    if (timers) l.ticks = ticks / seconds;
    double most = -1;
    for (const Core &c : cores(layout)) {
        CoreValue v{c, {}};
        for (const int cpu : c.cpus) if (perCpu.contains(cpu)) v.value = std::max(v.value.value_or(0), perCpu.value(cpu));
        if (v.value && *v.value > most) { most = *v.value; l.slowest = int(l.cores.size()); }
        l.cores << v;
    }
    l.programs = rowsOf(programs);
    l.wakers = rowsOf(wakers, raw);
    l.softirqs = rowsOf(softirqs);
    return l;
}

Verdict judge(const Latency &l) {
    if (!l.compared) return {Level::Unknown, Words::tr("Measure once more."), Words::tr("Waiting times follow from two readings.")};
    const double held = l.held.value_or(0);
    const QString stuck = Words::tr("Programs waited for a free core %1% of the last ten seconds.").arg(number(held));
    if (!l.mean && held >= limits::CPU_PRESSURE_WATCH)
        return {held >= limits::CPU_PRESSURE_BAD ? Level::Problem : Level::Watch,
                held >= limits::CPU_PRESSURE_BAD ? Words::tr("The processor has too much to do.") : Words::tr("Programs share the processor cores."), stuck};
    if (!l.mean) return {Level::Unknown, Words::tr("The kernel does not say how long programs wait."),
                         l.counted ? Words::tr("It has no scheduler statistics (CONFIG_SCHEDSTATS).") : Words::tr("Scheduler statistics are switched off (kernel.sched_schedstats).")};
    const double slow = l.slowest >= 0 ? l.cores.at(l.slowest).value.value_or(0) : *l.mean;
    const QString core = l.slowest >= 0 ? QString::number(l.cores.at(l.slowest).core.number) : QStringLiteral("–");
    const QString wait = Words::tr("On core %1 they waited %2 ms on average.").arg(core, number(slow / 1000, 1));
    if (slow >= limits::WAIT_BAD_US) return {Level::Problem, Words::tr("Programs start late; this can be felt."), wait};
    if (held >= limits::CPU_PRESSURE_BAD) return {Level::Problem, Words::tr("The processor has too much to do."), stuck};
    if (slow >= limits::WAIT_WATCH_US) return {Level::Watch, Words::tr("Programs sometimes start late."), wait};
    if (held >= limits::CPU_PRESSURE_WATCH) return {Level::Watch, Words::tr("Programs share the processor cores."), stuck};
    return {Level::Good, Words::tr("Programs start running almost at once."),
            Words::tr("They waited %1 µs on average; anything below 1 ms cannot be felt. Core %2 is the slowest.").arg(number(*l.mean), core)};
}

// ── Kernel changes ──────────────────────────────────────────────────────────

QString featureName(const QString &raw) {
    if (raw.startsWith(QLatin1String("module/"))) return Words::tr("Module: %1").arg(raw.mid(7));
    static const QRegularExpression sensor(QStringLiteral(R"(^([^/]+)//.*/((?:temp|fan|power)\d+)_input$)"));
    if (const auto m = sensor.match(raw); m.hasMatch()) return Words::tr("Sensor: %1, %2").arg(m.captured(1), m.captured(2));
    static const QMap<QString, const char *> files{
        {QStringLiteral("/sys/kernel/sched_ext/state"), QT_TRANSLATE_NOOP("measurements", "Schedulers as programs (sched_ext)")},
        {QStringLiteral("/sys/devices/system/cpu/amd_pstate/status"), QT_TRANSLATE_NOOP("measurements", "Processor clock driver (amd_pstate)")},
        {QStringLiteral("/sys/firmware/acpi/platform_profile"), QT_TRANSLATE_NOOP("measurements", "Power modes of the laptop (platform_profile)")},
        {QStringLiteral("/proc/schedstat"), QT_TRANSLATE_NOOP("measurements", "Scheduler statistics")},
        {QStringLiteral("/proc/pressure/io"), QT_TRANSLATE_NOOP("measurements", "I/O pressure readings")}};
    if (const auto known = files.constFind(raw); known != files.cend()) return Words::tr(*known);
    if (raw.startsWith(QLatin1Char('/'))) return raw;
    return Words::tr("Firmware setting: %1").arg(raw.section('/', 1));
}

Changes changes(const QString &running, const QJsonObject &now, const QJsonObject &baseline, const QDateTime &at) {
    Changes c;
    c.running = running;
    c.baseline = baseline.value(QStringLiteral("kernel")).toString();
    c.at = at;
    const QJsonObject before = baseline.value(QStringLiteral("capabilities")).toObject();
    c.saved = !before.isEmpty();
    if (!c.saved) return c;
    for (auto it = before.begin(); it != before.end(); ++it) {
        if (!it.value().toBool()) continue;
        if (now.value(it.key()).toBool()) ++c.same;
        else c.missing << Feature{featureName(it.key()), it.key()};
    }
    for (auto it = now.begin(); it != now.end(); ++it)
        if (it.value().toBool() && !before.value(it.key()).toBool()) c.added << Feature{featureName(it.key()), it.key()};
    return c;
}

Verdict judge(const Changes &c) {
    if (!c.saved) return {Level::Unknown, Words::tr("There is nothing to compare with yet."), Words::tr("Save the present kernel as the baseline, change kernels, then measure again.")};
    if (!c.missing.isEmpty())
        return {Level::Watch, c.missing.size() == 1 ? Words::tr("One feature is gone since the baseline.") : Words::tr("%1 features are gone since the baseline.").arg(c.missing.size()),
                c.running == c.baseline ? Words::tr("The kernel is the same, so a driver may not be loaded or a device may be switched off.") : Words::tr("Check whether you need them before you keep this kernel.")};
    if (!c.added.isEmpty()) return {Level::Good, Words::tr("Nothing is missing."), Words::tr("This kernel has everything the baseline had, and more.")};
    return {Level::Good, Words::tr("Nothing changed."), Words::tr("This kernel offers the same features as the baseline.")};
}

// ── USB ─────────────────────────────────────────────────────────────────────

QString usbKind(UsbKind kind) {
    switch (kind) {
    case UsbKind::Disconnect: return Words::tr("disconnected");
    case UsbKind::Reset: return Words::tr("reset");
    case UsbKind::Error: return Words::tr("error");
    case UsbKind::Power: return Words::tr("sleep or wake");
    case UsbKind::New: break;
    }
    return Words::tr("connected");
}

std::optional<UsbEvent> usbEvent(const QString &time, const QString &boot, const QString &text) {
    static const QRegularExpression match(
        QStringLiteral("(?:usb (?:[0-9]+-|usb)|xhci_hcd|device descriptor read).*(?:disconnect|reset|error|timeout|suspend|resume|new .*USB device)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression port(QStringLiteral(R"(\busb (\d+-[\d.]+):)"));
    if (!match.match(text).hasMatch()) return {};
    UsbEvent e{time, boot, text, port.match(text).captured(1), UsbKind::New, text.contains(QLatin1String("device descriptor read"), Qt::CaseInsensitive)};
    const auto has = [&text](const char *word) { return text.contains(QLatin1String(word), Qt::CaseInsensitive); };
    if (e.descriptor || has("error") || has("timeout")) e.kind = UsbKind::Error;
    else if (has("disconnect")) e.kind = UsbKind::Disconnect;
    else if (has("reset")) e.kind = UsbKind::Reset;
    else if (has("suspend") || has("resume")) e.kind = UsbKind::Power;
    return e;
}

Usb usb(const UsbReading &reading, const QDateTime &now) {
    Usb u;
    u.events = reading.events;
    for (const UsbDevice &d : reading.devices) (d.hub ? u.hubs : u.devices) << d;
    QMap<QString, int> recent;
    for (const UsbEvent &e : reading.events) {
        u.disconnects += e.kind == UsbKind::Disconnect;
        u.resets += e.kind == UsbKind::Reset;
        u.errors += e.kind == UsbKind::Error;
        if (e.kind == UsbKind::Power || e.kind == UsbKind::New) continue;
        ++u.problems;
        const auto at = QDateTime::fromString(e.time.left(19).replace(' ', 'T'), Qt::ISODate);
        if (!at.isValid() || at.secsTo(now) > limits::USB_HOURS * 3600) continue;
        if (e.descriptor) u.descriptor = true;
        if (!e.port.isEmpty() && ++recent[e.port] > u.worst) { u.worst = recent.value(e.port); u.worstPort = e.port; }
    }
    return u;
}

Verdict judge(const Usb &u) {
    const auto named = [&u] {
        for (const UsbDevice &d : u.devices) if (d.port == u.worstPort && !d.name.isEmpty()) return Words::tr("%1 (port %2)").arg(d.name, d.port);
        return Words::tr("The device at port %1").arg(u.worstPort);
    };
    if (u.descriptor) return {Level::Problem, Words::tr("A USB device did not answer in the last day."), Words::tr("The cable, the socket or the device itself is likely faulty. Try another socket first.")};
    if (u.worst >= limits::USB_EVENTS)
        return {Level::Watch, Words::tr("%1 dropped out %2 times in the last day.").arg(named()).arg(u.worst), Words::tr("Unplugging it yourself counts too. Otherwise try another cable or socket.")};
    if (!u.problems) return {Level::Good, Words::tr("No USB problems."), Words::tr("The saved kernel log has no disconnects, resets or errors.")};
    return {Level::Good, Words::tr("The USB devices work steadily."), Words::tr("No port had trouble again and again in the last day.")};
}

// ── Wi-Fi ───────────────────────────────────────────────────────────────────

QList<Link> parseWireless(const QString &text) {
    QList<Link> result;
    for (const auto &line : text.split('\n')) {
        const auto colon = line.indexOf(':');
        const auto f = fields(line.mid(colon + 1));
        if (colon < 0 || f.size() < 4) continue;
        Link l;
        l.interface = line.left(colon).trimmed();
        if (const auto dbm = leading(f[2]); dbm && *dbm < 0) { l.signal = int(*dbm); l.connected = true; }
        result << l;
    }
    return result;
}

void readLink(Link &link, const QString &text) {
    link.detailed = true;
    link.connected = text.contains(QLatin1String("Connected to"));
    if (!link.connected) { link.signal.reset(); return; }
    for (const auto &line : text.split('\n')) {
        const auto t = line.trimmed();
        const auto value = t.section(':', 1).trimmed();
        if (t.startsWith(QLatin1String("SSID:"))) link.network = value;
        else if (t.startsWith(QLatin1String("freq:"))) link.frequency = int(leading(value).value_or(0));
        else if (t.startsWith(QLatin1String("signal:"))) { if (const auto n = leading(value)) link.signal = int(*n); }
        else if (t.startsWith(QLatin1String("rx bitrate:"))) link.receive = leading(value);
        else if (t.startsWith(QLatin1String("tx bitrate:"))) link.send = leading(value);
        static const QRegularExpression wide(QStringLiteral(R"((\d+)MHz)"));
        if (t.contains(QLatin1String("bitrate:"))) if (const auto m = wide.match(value); m.hasMatch()) link.width = std::max(link.width, m.captured(1).toInt());
    }
}

void readStation(Link &link, const QString &dump) {
    for (const auto &line : dump.split('\n')) {
        const auto t = line.trimmed();
        const auto value = t.section(':', 1).trimmed();
        const auto count = [&value]() -> std::optional<quint64> { const auto n = leading(value); return n && *n >= 0 ? std::optional(quint64(*n)) : std::nullopt; };
        if (t.startsWith(QLatin1String("tx packets:"))) link.packets = count();
        else if (t.startsWith(QLatin1String("tx retries:"))) link.retries = count();
        else if (t.startsWith(QLatin1String("tx failed:"))) link.failed = count();
    }
}

void compare(Link &now, const Link &before) {
    if (now.packets && before.packets && now.retries && before.retries && *now.packets > *before.packets && *now.retries >= *before.retries)
        now.retried = std::min(100.0, 100.0 * double(*now.retries - *before.retries) / double(*now.packets - *before.packets));
    if (now.failed && before.failed && *now.failed >= *before.failed) now.lost = *now.failed - *before.failed;
}

double signalShare(int dbm) { return std::clamp(double(dbm - limits::SIGNAL_NONE) / (limits::SIGNAL_FULL - limits::SIGNAL_NONE), 0.0, 1.0); }

QString band(int f) {
    return f >= 5925 ? QStringLiteral("6 GHz") : f >= 5000 ? QStringLiteral("5 GHz") : f >= 2400 ? QStringLiteral("2.4 GHz") : QString();
}
int channel(int f) {
    if (f == 2484) return 14;
    if (f >= 5955) return (f - 5950) / 5;
    if (f >= 5000) return (f - 5000) / 5;
    return f >= 2412 ? (f - 2407) / 5 : 0;
}

double Probe::loss() const {
    const auto lost = std::count(replies.cbegin(), replies.cend(), std::nullopt);
    return replies.isEmpty() ? 0 : 100.0 * double(lost) / double(replies.size());
}

std::optional<Probe> parsePing(const QString &interface, const QString &address, const QString &text) {
    static const QRegularExpression sent(QStringLiteral(R"((\d+) packets transmitted)")), reply(QStringLiteral(R"(icmp_seq=(\d+).*?time[=<]([\d.]+))")),
        spread(QStringLiteral(R"(= ([\d.]+)/([\d.]+)/([\d.]+))"));
    const auto s = sent.match(text);
    if (!s.hasMatch()) return {};
    Probe p{interface, address, s.captured(1).toInt(), {}, {}, {}, {}};
    if (p.sent < 1 || p.sent > 1000) return {};
    p.replies.resize(p.sent);
    for (auto it = reply.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const int i = m.captured(1).toInt() - 1;
        if (i >= 0 && i < p.replies.size()) p.replies[i] = m.captured(2).toDouble();
    }
    if (const auto m = spread.match(text); m.hasMatch()) { p.least = m.captured(1).toDouble(); p.mean = m.captured(2).toDouble(); p.most = m.captured(3).toDouble(); }
    return p;
}

Verdict judge(const Wifi &w) {
    if (w.links.isEmpty()) return {Level::Unknown, Words::tr("No Wi-Fi device was found."), Words::tr("It may be switched off or not have a driver.")};
    const double loss = w.probe ? w.probe->loss() : 0;
    const auto best = std::find_if(w.links.cbegin(), w.links.cend(), [](const Link &l) { return l.connected; });
    if (best == w.links.cend()) return {Level::Unknown, Words::tr("Wi-Fi is not connected."), w.missing};
    const int dbm = best->signal.value_or(0);
    if (best->signal && dbm < limits::SIGNAL_BAD) return {Level::Problem, Words::tr("The signal is very weak."), Words::tr("%1 dBm: the connection can break at any time. Move closer to the access point.").arg(dbm)};
    if (loss >= limits::LOSS_BAD) return {Level::Problem, Words::tr("Packets get lost."), Words::tr("%1% of the test packets had no answer.").arg(number(loss))};
    if (best->signal && dbm < limits::SIGNAL_WATCH) return {Level::Watch, Words::tr("The signal is weak."), Words::tr("%1 dBm: speeds drop and delays grow. Good is −60 dBm or better.").arg(dbm)};
    if (loss > 0) return {Level::Watch, Words::tr("A few packets get lost."), Words::tr("%1% of the test packets had no answer.").arg(number(loss))};
    if (best->retried.value_or(0) > limits::RETRIES) return {Level::Watch, Words::tr("Many packets are sent twice."), Words::tr("%1% were repeated: other networks on the channel or walls get in the way.").arg(number(*best->retried))};
    if (!best->signal) return {Level::Unknown, Words::tr("The signal could not be read."), w.missing};
    return {Level::Good, Words::tr("The connection is good."), Words::tr("Signal %1 dBm.").arg(dbm) + (w.missing.isEmpty() ? QString() : QLatin1Char(' ') + w.missing)};
}

// ── PipeWire ────────────────────────────────────────────────────────────────

QList<Node> parseTop(const QString &all) {
    static const QRegularExpression header(QStringLiteral("^\\s*S\\s+ID\\s"), QRegularExpression::MultilineOption);
    const auto last = all.lastIndexOf(header);
    QList<Node> nodes;
    // S ID QUANT RATE WAIT BUSY W/Q B/Q ERR FORMAT NAME: FORMAT is empty for an idle node, and a node that follows
    // another one has " + " or " = " before its name.
    static const QRegularExpression line(QStringLiteral(R"(^\s*(\S)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)(?:\s+(.*))?$)"));
    static const QRegularExpression follower(QStringLiteral(R"(^(.*?)\s*(?<!\S)[+=]\s+(.+)$)"));
    static const QRegularExpression format(QStringLiteral(R"(^(\S+ \d+ \d+|\S+ \d+x\d+|CONTROL|DSD\d+ \d+)\s+(.+)$)"));
    for (const auto &text : all.mid(std::max<qsizetype>(0, last)).split('\n')) {
        const auto m = line.match(text);
        if (!m.hasMatch() || !m.captured(9).front().isDigit()) continue;
        Node n;
        n.state = m.captured(1).front();
        n.id = m.captured(2).toInt();
        n.quantum = int(leading(m.captured(3)).value_or(0));
        n.rate = int(leading(m.captured(4)).value_or(0));
        bool ok = false;
        if (const double share = m.captured(8).toDouble(&ok); ok) n.busy = 100 * share;
        n.errors = quint64(leading(m.captured(9)).value_or(0));
        QString rest = m.captured(10).trimmed();
        if (const auto f = follower.match(rest); f.hasMatch()) { n.follows = true; n.format = f.captured(1).trimmed(); rest = f.captured(2); }
        else if (const auto f = format.match(rest); f.hasMatch()) { n.format = f.captured(1); rest = f.captured(2); }
        n.name = rest.trimmed();
        nodes << n;
    }
    return nodes;
}

Audio audio(QList<Node> now, const QList<Node> &before, double seconds) {
    Audio a;
    a.compared = seconds > 0 && !before.isEmpty();
    a.seconds = seconds;
    double group = 0, most = -1;
    for (Node &n : now) {
        const auto old = std::find_if(before.cbegin(), before.cend(), [&n](const Node &o) { return o.id == n.id && o.name == n.name; });
        if (a.compared && old != before.cend() && n.errors >= old->errors) { n.fresh = n.errors - old->errors; a.fresh += *n.fresh; }
        a.total += n.errors;
        if (!n.runs()) { a.resting << n; continue; }
        if (!n.follows) group = 0;  // a driver starts the next group
        if (n.busy) { group += *n.busy; a.load = std::max(a.load.value_or(0), group); }
        if (!n.follows && n.period()) a.period = a.period ? std::min(*a.period, *n.period()) : *n.period();
        if (n.busy.value_or(0) > most && n.busy) { most = *n.busy; a.busiest = int(a.running.size()); }
        a.running << n;
    }
    return a;
}

Verdict judge(const Audio &a) {
    if (a.running.isEmpty() && a.resting.isEmpty()) return {Level::Unknown, Words::tr("PipeWire did not report any streams."), {}};
    const QString once = Words::tr("Measure again during playback to see new dropouts.");
    if (a.compared && a.fresh) {
        const double rate = 60.0 * double(a.fresh) / std::max(1.0, a.seconds);
        const QString said = a.fresh == 1 ? Words::tr("One new dropout in the last %1 s.").arg(number(a.seconds)) : Words::tr("%1 new dropouts in the last %2 s.").arg(a.fresh).arg(number(a.seconds));
        return rate >= limits::XRUNS_BAD ? Verdict{Level::Problem, Words::tr("The sound breaks up."), said} : Verdict{Level::Watch, Words::tr("The sound dropped out."), said};
    }
    if (a.running.isEmpty()) return {Level::Good, Words::tr("Nothing is playing."), once};
    if (!a.compared) return {Level::Unknown, Words::tr("Measure once more."), once};
    return {Level::Good, Words::tr("The sound plays without dropouts."), Words::tr("None in the last %1 s.").arg(number(a.seconds))};
}

// ── Results of the separate actions ─────────────────────────────────────────

QString sentence(const SsdWrites &w) {
    return Words::tr("For every 1 GB you wrote, the drive wrote %1 GB.").arg(number(w.ratio(), 1));
}

QList<Row> traced(const QJsonObject &reply, const QString &key) {
    const bool timed = key == QLatin1String("waits") || key == QLatin1String("work");
    QMap<QString, double> values;
    for (const auto &v : reply.value(QStringLiteral("report")).toObject().value(key).toArray()) {
        const auto row = v.toObject();
        if (timed) {
            double &worst = values[row.value(QStringLiteral("label")).toString()];
            worst = std::max(worst, row.value(QStringLiteral("max_us")).toDouble());
        } else {
            const QString device = row.value(QStringLiteral("device")).toString();
            values[row.value(QStringLiteral("task")).toString() + (device.isEmpty() ? QString() : QStringLiteral(" → ") + device)] += row.value(QStringLiteral("count")).toDouble();
        }
    }
    return rowsOf(values);
}

QList<Lane> lanes(const QJsonObject &reply) {
    QList<Lane> result;
    for (const auto &v : reply.value(QStringLiteral("report")).toObject().value(QStringLiteral("usb")).toArray()) {
        const auto row = v.toObject();
        const QString device = row.value(QStringLiteral("device")).toString(), event = row.value(QStringLiteral("event")).toString(), value = row.value(QStringLiteral("value")).toString();
        auto lane = std::find_if(result.begin(), result.end(), [&device](const Lane &l) { return l.device == device; });
        if (lane == result.end()) { result << Lane{device, {}, 0}; lane = result.end() - 1; }
        ++lane->requests;
        const double at = row.value(QStringLiteral("seconds")).toDouble();
        if (event == QLatin1String("status")) {
            if (value.contains(QLatin1String("SUSPENDED"))) lane->steps << qMakePair(at, false);
            else if (value.contains(QLatin1String("ACTIVE"))) lane->steps << qMakePair(at, true);
        }
    }
    return result;
}

}  // namespace measurements
