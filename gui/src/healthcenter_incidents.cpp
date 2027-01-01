// Health Center: incidents, diagnostics and history (features 1–9, 12, 29, 37, 46, 47, 52, 53, 55).
#include "healthcenter_p.h"

#include "advanceddiagnostics.h"
#include "archiveidentity.h"
#include "eventinfo.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace healthcenter {

using Report = diag::Report;  // (also keeps lupdate from taking "diag" for the translation context)

using diag::Level;
namespace ad = advanceddiagnostics;

Report make(const QString &code, const QString &about) {
    diag::Report r;
    r.code = code;
    for (const Feature &f : features())
        if (QLatin1String(f.code) == code) r.title = QCoreApplication::translate("healthcenter", f.name);
    r.about = about;
    return r;
}

QHash<QString, double> bootHours(const QJsonArray &boots) {
    QHash<QString, double> out;
    for (const QJsonValue &v : boots) {
        const QJsonObject b = v.toObject();
        double h = b.value(QStringLiteral("duration")).toDouble() / 3600;
        if (b.value(QStringLiteral("state")).toString() == QStringLiteral("unclean")) h = std::max(h, 0.25);
        out.insert(b.value(QStringLiteral("boot")).toString(), h);
    }
    return out;
}

QList<diagsrc::LogLine> kernelBetween(const QList<diagsrc::LogLine> &kernel, const QString &boot, qint64 from, qint64 to) {
    QList<diagsrc::LogLine> out;
    for (const diagsrc::LogLine &l : kernel) {
        if (!sameBoot(l.boot, boot)) continue;
        const qint64 t = lineTime(l);
        if (t >= from && t <= to) out << l;
    }
    return out;
}

static QString kindName(const diagsrc::LogLine &l) {
    const QJsonValue code = l.fields.value(QStringLiteral("code"));
    if (l.kind == QStringLiteral("xid")) {
        static const QRegularExpression re(QStringLiteral(R"(Xid (\d+))"));
        const int c = code.isDouble() ? code.toInt() : re.match(l.title).captured(1).toInt();
        return c ? QStringLiteral("Xid %1").arg(c) : QStringLiteral("Xid");
    }
    return l.kind.toUpper();
}

static int xidCode(const diagsrc::LogLine &l) {
    if (l.kind != QStringLiteral("xid")) return 0;
    const QJsonValue code = l.fields.value(QStringLiteral("code"));
    if (code.isDouble()) return code.toInt();
    static const QRegularExpression re(QStringLiteral(R"(Xid (\d+))"));
    return re.match(l.title).captured(1).toInt();
}

// ── HC01 correlation ───────────────────────────────────────────────────────────────────────────────────

struct Explanation { QString text; Level level = Level::Info; };

static Explanation explain(const Cluster &c) {
    QSet<QString> kinds;
    QSet<int> xids;
    for (const diagsrc::LogLine &l : c.lines) { kinds.insert(l.kind); if (int x = xidCode(l)) xids.insert(x); }
    const auto first = [&c](const QString &kind) {
        for (const diagsrc::LogLine &l : c.lines) if (l.kind == kind) return lineTime(l);
        return qint64(-1);
    };
    const bool lost = xids.contains(79) || xids.contains(119) || xids.contains(154);
    if (kinds.contains(QStringLiteral("d3cold")) && lost && first(QStringLiteral("d3cold")) <= first(QStringLiteral("xid")))
        return {tr("The dGPU did not come back from D3cold and the driver then lost it. A runtime power-management or firmware problem fits better than the application."), Level::Attention};
    if (kinds.contains(QStringLiteral("aer")) && lost && first(QStringLiteral("aer")) <= first(QStringLiteral("xid")))
        return {tr("PCIe errors came first and the GPU was lost after them: a link, power delivery or slot problem fits better than the application."), Level::Attention};
    if (kinds.contains(QStringLiteral("gsp")) && (lost || !xids.isEmpty()))
        return {tr("A GSP firmware timeout and the GPU errors that followed belong together; the Xid after it is the recovery, not a second cause."), Level::Review};
    if (kinds.contains(QStringLiteral("power")) && (kinds.contains(QStringLiteral("xid")) || kinds.contains(QStringLiteral("mce")) || kinds.contains(QStringLiteral("lockup"))))
        return {tr("A power limit or profile change came shortly before the fault. Check whether the fault follows that setting."), Level::Review};
    if (kinds.contains(QStringLiteral("thermal")) && (kinds.contains(QStringLiteral("mce")) || kinds.contains(QStringLiteral("lockup")) || kinds.contains(QStringLiteral("xid"))))
        return {tr("High temperature came with the fault. Cooling, a fan or a power limit may be involved."), Level::Review};
    if (kinds.contains(QStringLiteral("nvme")) && (kinds.contains(QStringLiteral("fs")) || kinds.contains(QStringLiteral("f2fs"))))
        return {tr("Storage timeouts came with file system errors: the drive or its power management fits better than the file system."), Level::Attention};
    if (kinds.contains(QStringLiteral("oom")) && kinds.contains(QStringLiteral("lockup")))
        return {tr("Memory ran out around the stall: memory pressure may explain the freeze."), Level::Review};
    if (kinds.contains(QStringLiteral("mce")) && kinds.contains(QStringLiteral("lockup")))
        return {tr("A machine check came with a CPU stall: an unstable CPU setting (Curve Optimizer, undervolt) fits."), Level::Review};
    QStringList k(kinds.cbegin(), kinds.cend());
    std::sort(k.begin(), k.end());
    return {tr("Events of %1 came within %2 of each other; no known pattern links them.").arg(k.join(QStringLiteral(", ")).toUpper(),
                                                                                              diagsrc::duration(c.end - c.start)), Level::Info};
}

/// Power limit / profile changes recorded by the sampler, as pseudo log lines (kind "power").
static QList<diagsrc::LogLine> powerChanges(const QJsonObject &store) {
    QList<diagsrc::LogLine> out;
    for (const QJsonValue &v : store.value(QStringLiteral("changes")).toArray()) {
        const QJsonObject o = v.toObject();
        diagsrc::LogLine l;
        l.time = QDateTime::fromSecsSinceEpoch(o.value(QStringLiteral("t")).toInteger()).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        l.boot = o.value(QStringLiteral("boot")).toString();
        l.level = QStringLiteral("info");
        l.kind = QStringLiteral("power");
        l.title = tr("Power setting changed");
        l.text = o.value(QStringLiteral("what")).toString();
        out << l;
    }
    return out;
}

static Report correlation(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC01"), tr("Matches Xid, GSP, AER, MCE, D3cold, thermal and power setting changes by time, boot and device. "
                                                     "Each group lists the explanations that fit and what they rest on; time proximity alone never proves a cause."));
    QList<diagsrc::LogLine> lines = src.events;
    lines += powerChanges(src.stores.value(QStringLiteral("power-limits")).toObject());
    lines += powerChanges(src.stores.value(QStringLiteral("system-profiles")).toObject());
    if (src.events.isEmpty()) {
        r.add(Level::Unknown, tr("No classified event is saved yet"), tr("Events & alerts records them while Centurion runs."));
        return r;
    }
    const QList<Cluster> all = clusters(lines, 120);
    diag::Table t;
    t.title = tr("Event groups");
    t.headers = {tr("When"), tr("Events"), tr("Explanation"), tr("Evidence"), tr("Basis")};
    int groups = 0;
    for (auto it = all.crbegin(); it != all.crend() && groups < 40; ++it) {
        QSet<QString> kinds;
        for (const diagsrc::LogLine &l : it->lines) kinds.insert(l.kind);
        if (kinds.size() < 2) continue;
        ++groups;
        QStringList what;
        QSet<QString> devices;
        for (const diagsrc::LogLine &l : it->lines) {
            what << kindName(l);
            if (const QString d = ad::incidentDevice(l); !d.isEmpty()) devices.insert(d);
        }
        what.removeDuplicates();
        const Explanation e = explain(*it);
        const bool kernelCovered = !kernelBetween(src.kernel, it->boot, it->start - 600, it->end + 600).isEmpty();
        const Evidence ev = evidenceStrength(kernelCovered ? 1.0 : 0.5, int(it->lines.size()), it->end - it->start, devices.size() == 1, true);
        t.add({when(it->start), what.join(QStringLiteral(" → ")), e.text, ev.grade, ev.basis}, e.level);
        if (e.level >= Level::Review)
            r.add(e.level, tr("%1 at %2").arg(what.join(QStringLiteral(" → ")), when(it->start)), e.text,
                  tr("Evidence: %1 (%2).").arg(ev.grade, ev.basis));
    }
    r.tables << t;
    if (!groups) r.add(Level::Ok, tr("No two different kinds of event happened close together"), tr("Each saved event stands alone in time."));
    r.limits << tr("Groups are events of one boot less than two minutes apart. A power change is visible only while the Health samplers run.");
    return r;
}

// ── HC02 pre-crash records ──────────────────────────────────────────────────────────────────────────────

static Report preCrash(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC02"), tr("When a critical event arrives, the flight recorder's samples from five minutes before to two minutes after it "
                                                     "are copied into a lasting record, so they survive the ring being overwritten."));
    const QJsonArray items = src.stores.value(QStringLiteral("incident-snapshots")).toObject().value(QStringLiteral("items")).toArray();
    diag::Table t;
    t.title = tr("Kept records");
    t.headers = {tr("Event"), tr("When"), tr("Samples"), tr("Peak CPU °C"), tr("Peak CPU W"), tr("Last sample before")};
    for (const QJsonValue &item : newestFirst(items)) {
        const QJsonObject o = item.toObject();
        const qint64 at = o.value(QStringLiteral("t")).toInteger();
        double c = -1, w = -1;
        qint64 lastBefore = 0;
        for (const QJsonValue &s : o.value(QStringLiteral("samples")).toArray()) {
            const QJsonObject x = s.toObject();
            c = std::max(c, x.value(QStringLiteral("cpu_c")).toDouble(-1));
            w = std::max(w, x.value(QStringLiteral("pkg_w")).toDouble(-1));
            const qint64 st = x.value(QStringLiteral("t")).toInteger();
            if (st <= at) lastBefore = std::max(lastBefore, st);
        }
        t.add({o.value(QStringLiteral("title")).toString(), when(at), QString::number(o.value(QStringLiteral("samples")).toArray().size()),
               c < 0 ? QStringLiteral("—") : fmt(c, 0), w < 0 ? QStringLiteral("—") : fmt(w, 1),
               lastBefore ? diagsrc::duration(at - lastBefore) : QStringLiteral("—")},
              o.value(QStringLiteral("level")).toString() == QStringLiteral("critical") ? Level::Review : Level::Info);
    }
    r.tables << t;
    if (items.isEmpty()) r.add(Level::Info, tr("No record kept yet"), tr("A record is made when a critical event arrives while the flight recorder runs."));
    else r.add(Level::Ok, tr("%1 record(s) kept").arg(items.size()), tr("The newest 40 are kept."));
    // The previous boot's ring when it ended uncleanly is its own pre-crash record.
    if (!src.flightPrev.isEmpty()) {
        const QJsonArray s = src.flightPrev.value(QStringLiteral("samples")).toArray();
        if (!s.isEmpty())
            r.add(Level::Info, tr("The previous boot's last %1 sample(s) are in flight-prev.ring").arg(s.size()),
                  tr("Its last sample: %1.").arg(when(s.last().toObject().value(QStringLiteral("t")).toInteger())));
    }
    r.limits << tr("The flight recorder must run (centurion-boot-guard watch). A hard hang loses at most one sample interval.");
    return r;
}

// ── HC03 recurring faults / HC07 families ──────────────────────────────────────────────────────────────

struct Family { QString key, kind, title, sample, device; int n = 0; QSet<QString> boots; qint64 first = 0, last = 0; QList<diagsrc::LogLine> lines; };

static QList<Family> families(const QList<diagsrc::LogLine> &events) {
    QMap<QString, Family> map;
    for (const diagsrc::LogLine &l : events) {
        if (l.level == QStringLiteral("info")) continue;
        const QString key = ad::errorSignature(l);
        Family &f = map[key];
        const qint64 t = lineTime(l);
        if (!f.n) { f.key = key; f.kind = l.kind; f.title = l.title; f.sample = ad::normalizedMessage(l.text); f.first = t; f.device = ad::incidentDevice(l); }
        ++f.n;
        f.boots.insert(l.boot.left(8));  // one boot in its 8-digit and its full form
        f.last = std::max(f.last, t);
        f.lines << l;
    }
    QList<Family> out = map.values();
    std::sort(out.begin(), out.end(), [](const Family &a, const Family &b) { return a.n != b.n ? a.n > b.n : a.last > b.last; });
    return out;
}

static Report errorFamilies(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC07"), tr("Groups saved events into families by removing what changes between occurrences (PIDs, process names, "
                                                     "addresses, timestamps, queue tags). The raw records are kept unchanged."));
    const QList<Family> f = families(src.events);
    diag::Table t;
    t.title = tr("Families");
    t.headers = {tr("Family"), tr("Kind"), tr("Event"), tr("Count"), tr("Boots"), tr("First"), tr("Last"), tr("Normalised message")};
    for (const Family &x : f)
        t.add({x.key.section(QLatin1Char(':'), 1), x.kind.toUpper(), x.title, QString::number(x.n), QString::number(x.boots.size()),
               when(x.first), when(x.last), x.sample.left(160)}, x.boots.size() > 1 ? Level::Review : Level::Info);
    r.tables << t;
    if (f.isEmpty()) r.add(Level::Unknown, tr("No classified event is saved yet"));
    else r.add(Level::Info, tr("%1 saved event(s) form %2 families").arg(src.events.size()).arg(f.size()));
    return r;
}

static double coveredHours(const Sources &src, qint64 since) {
    double h = 0;
    for (const QJsonValue &v : src.boots) {
        const QJsonObject b = v.toObject();
        const qint64 start = b.value(QStringLiteral("start")).toInteger();
        if (start + b.value(QStringLiteral("duration")).toDouble() < since) continue;
        double d = b.value(QStringLiteral("duration")).toDouble() / 3600;
        if (b.value(QStringLiteral("state")).toString() == QStringLiteral("unclean")) d = std::max(d, 0.25);
        h += d;
    }
    return h;
}

static Report recurring(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC03"), tr("Follows the same hardware fault across boots and gives its rate per 100 hours of the running time "
                                                     "the saved records cover."));
    const QList<Family> f = families(src.events);
    const qint64 since = src.events.isEmpty() ? 0 : lineTime(src.events.first());
    const double hours = src.bootsFetched ? coveredHours(src, since) : 0;
    const qint64 span = src.events.isEmpty() ? 0 : std::max<qint64>(1, src.now - since);
    diag::Table t;
    t.title = tr("Faults seen in more than one boot");
    t.headers = {tr("Event"), tr("Count"), tr("Boots"), tr("Rate / 100 h"), tr("Evidence"), tr("Last")};
    int recurringFamilies = 0;
    for (const Family &x : f) {
        if (x.boots.size() < 2) continue;
        ++recurringFamilies;
        const QString rate = hours > 0 ? fmt(100.0 * x.n / hours, 2) : QStringLiteral("—");
        const Evidence e = evidenceStrength(hours > 0 ? std::min(1.0, hours * 3600 / double(span)) : 0.3, x.n, -1, !x.device.isEmpty(), false);
        const bool critical = std::any_of(x.lines.cbegin(), x.lines.cend(), [](const diagsrc::LogLine &l) { return l.level == QStringLiteral("critical"); });
        t.add({x.title, QString::number(x.n), QString::number(x.boots.size()), rate, e.grade, when(x.last)}, critical ? Level::Attention : Level::Review);
        r.add(critical ? Level::Attention : Level::Review, tr("%1 happened in %2 boots").arg(x.title).arg(x.boots.size()),
              hours > 0 ? tr("%1 times in %2 h of covered running time (%3 per 100 h).").arg(x.n).arg(fmt(hours, 0), rate)
                        : tr("%1 times; the running time is unknown, so no rate is given.").arg(x.n),
              tr("Evidence: %1 (%2).").arg(e.grade, e.basis));
    }
    r.tables << t;
    if (f.isEmpty()) r.add(Level::Unknown, tr("No classified event is saved yet"));
    else if (!recurringFamilies) r.add(Level::Ok, tr("No fault repeated across boots"));
    if (!src.bootsFetched) r.limits << tr("Boot history was not available: rates need the running time of each boot.");
    r.limits << tr("Only boots after the oldest saved event count towards the running time.");
    return r;
}

// ── HC04 last stable reference ─────────────────────────────────────────────────────────────────────────

static Report stableReference(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC04"), tr("Keeps the configuration of a boot that ran at least 8 hours without an error or critical event, "
                                                     "and shows what differs from it now."));
    QJsonObject ref = src.stores.value(QStringLiteral("stable-reference")).toObject();
    QString source = tr("saved by Centurion");
    if (ref.isEmpty()) {
        // No saved one yet: the newest clean boot of the boot history with no fault and its versions.
        for (const QJsonValue &v : src.boots) {
            const QJsonObject b = v.toObject();
            if (b.value(QStringLiteral("state")).toString() != QStringLiteral("clean") || b.value(QStringLiteral("duration")).toDouble() < 8 * 3600) continue;
            bool faults = false;
            const QJsonObject ev = b.value(QStringLiteral("events")).toObject();
            for (auto it = ev.begin(); it != ev.end(); ++it) if (!it.key().endsWith(QStringLiteral(":warn"))) faults = true;
            if (faults || !b.value(QStringLiteral("versions")).isObject()) continue;
            ref = b.value(QStringLiteral("versions")).toObject();
            ref.insert(QStringLiteral("t"), b.value(QStringLiteral("start")));
            ref.insert(QStringLiteral("boot"), b.value(QStringLiteral("boot")));
            source = tr("from the boot history (versions only)");
            break;
        }
    }
    if (ref.isEmpty()) {
        r.add(Level::Unknown, tr("No stable reference yet"), tr("It is saved after a boot runs 8 hours without an error or critical event."));
        return r;
    }
    const qint64 t = ref.value(QStringLiteral("t")).toInteger();
    ref.remove(QStringLiteral("hours"));  // how long that boot ran, not a setting
    QJsonObject now = src.current;
    // Compare only what the reference holds (a history reference has versions only).
    for (const QString &k : now.keys()) if (!ref.contains(k)) now.remove(k);
    const QStringList diff = configDiff(ref, now);
    diag::Table d;
    d.title = tr("Differences from the reference (%1, %2)").arg(when(t), source);
    d.headers = {tr("Setting")};
    for (const QString &s : diff) d.add({s}, Level::Review);
    r.tables << d;
    int faults = 0;
    QMap<QString, int> byKind;
    for (const diagsrc::LogLine &l : src.events)
        if (lineTime(l) > t && (l.level == QStringLiteral("error") || l.level == QStringLiteral("critical"))) { ++faults; ++byKind[l.kind.toUpper()]; }
    QStringList kinds;
    for (auto it = byKind.cbegin(); it != byKind.cend(); ++it) kinds << QStringLiteral("%1 × %2").arg(it.key()).arg(it.value());
    if (diff.isEmpty()) r.add(Level::Ok, tr("The configuration matches the stable reference"), tr("Reference from %1.").arg(when(t)));
    else if (faults)
        r.add(Level::Review, tr("%n setting(s) differ from the last stable reference, and %1 fault(s) came since", nullptr, int(diff.size())).arg(faults),
              kinds.join(QStringLiteral(", ")), tr("Start with the differences above: returning one of them is the quickest test."));
    else r.add(Level::Info, tr("%n setting(s) differ from the last stable reference", nullptr, int(diff.size())), tr("No error or critical event since it."));
    return r;
}

// ── HC05 coverage / HC52 monitoring status ─────────────────────────────────────────────────────────────

struct Check { QString name; bool running; QString reason; };

static QList<Check> checks(const Sources &src) {
    const QString &root = src.root;
    QList<Check> out;
    const auto exists = [&root](const QString &p) { return QFileInfo::exists(root + p); };
    const QString restrict = rd(root, QStringLiteral("/proc/sys/kernel/dmesg_restrict"), 10);
    const QJsonObject mon = src.stores.value(QStringLiteral("monitor")).toObject();
    const QJsonObject capture = mon.value(QStringLiteral("kernelLog")).toObject();
    const bool captureFailing = capture.contains(QStringLiteral("failed")) && capture.value(QStringLiteral("failed")).toInteger() >= capture.value(QStringLiteral("ok")).toInteger();
    out << Check{tr("Kernel log"), !captureFailing,
                 captureFailing ? tr("not running or failing: %1").arg(capture.value(QStringLiteral("error")).toString())
                 : restrict == QStringLiteral("1") ? tr("restricted: read through pkexec on a timer (slower)") : tr("read directly")};
    if (!mon.isEmpty()) {
        const bool scanOk = mon.value(QStringLiteral("kernel_ok")).toBool();
        out << Check{tr("Kernel event scan"), scanOk, scanOk ? QString() : tr("not running or failing: %1").arg(mon.value(QStringLiteral("kernel_error")).toString())};
    }
    const qint64 newest = src.flight.value(QStringLiteral("samples")).toArray().isEmpty() ? 0
        : src.flight.value(QStringLiteral("samples")).toArray().last().toObject().value(QStringLiteral("t")).toInteger();
    const qint64 interval = std::max<qint64>(5, src.flight.value(QStringLiteral("interval")).toInteger());
    const bool flight = newest && src.now - newest <= 3 * interval && src.flight.value(QStringLiteral("boot")).toString() == src.currentBoot;
    out << Check{tr("Flight recorder"), flight, flight ? QString() : newest ? tr("stopped: last sample %1").arg(when(newest))
                                                                           : tr("not running (centurion-boot-guard watch is not active)")};
    if (src.bootsRequested) out << Check{tr("Boot history"), src.bootsFetched, src.bootsFetched ? QString() : tr("not read (health-reader needs authorization)")};
    bool cpuTemp = false, fans = false;
    for (const QString &h : dirs(root, QStringLiteral("/sys/class/hwmon"))) {
        const QString name = rd(root, QStringLiteral("/sys/class/hwmon/") + h + QStringLiteral("/name"), 40);
        if (name == QStringLiteral("k10temp") || name == QStringLiteral("coretemp") || name == QStringLiteral("zenpower")) cpuTemp = true;
        if (!dirs(root, QStringLiteral("/sys/class/hwmon/") + h, QStringLiteral("fan*_input")).isEmpty()) fans = true;
    }
    out << Check{tr("CPU temperature"), cpuTemp, cpuTemp ? QString() : tr("no k10temp / coretemp sensor (kernel driver)")};
    out << Check{tr("Fan speed"), fans, fans ? QString() : tr("no fan sensor exported (the EC driver is missing)")};
    const bool rapl = !rd(root, QStringLiteral("/sys/class/powercap/intel-rapl:0/energy_uj"), 40).isEmpty();
    out << Check{tr("CPU package power"), rapl, rapl ? QString() : exists(QStringLiteral("/sys/class/powercap/intel-rapl:0")) ? tr("RAPL is root-only (permission)")
                                                                                                                             : tr("no RAPL (kernel support)")};
    bool aer = false;
    for (const QString &d : dirs(root, QStringLiteral("/sys/bus/pci/devices")))
        if (exists(QStringLiteral("/sys/bus/pci/devices/") + d + QStringLiteral("/aer_dev_correctable"))) { aer = true; break; }
    out << Check{tr("PCIe AER counters"), aer, aer ? QString() : tr("not exported (firmware-first AER or kernel support)")};
    const bool edac = exists(QStringLiteral("/sys/devices/system/edac/mc/mc0"));
    out << Check{tr("Memory error reporting (EDAC)"), edac, edac ? QString() : tr("no EDAC memory controller (kernel driver or non-ECC memory)")};
    const bool psi = exists(QStringLiteral("/proc/pressure/memory"));
    out << Check{tr("Pressure stall information"), psi, psi ? QString() : tr("PSI is off (kernel: CONFIG_PSI or psi=0)")};
    const QJsonObject disks = src.stores.value(QStringLiteral("smart")).toObject().value(QStringLiteral("disks")).toObject();
    QString newestSmart;
    for (auto it = disks.begin(); it != disks.end(); ++it) {
        const QJsonArray s = it.value().toObject().value(QStringLiteral("samples")).toArray();
        if (!s.isEmpty()) newestSmart = std::max(newestSmart, s.last().toObject().value(QStringLiteral("d")).toString());
    }
    const bool smart = !newestSmart.isEmpty() && QDate::fromString(newestSmart, Qt::ISODate).daysTo(QDateTime::fromSecsSinceEpoch(src.now).date()) <= 7;
    out << Check{tr("Drive health (SMART)"), smart, smart ? QString() : newestSmart.isEmpty() ? tr("no sample yet (open Drive health once)") : tr("last sample %1").arg(newestSmart)};
    const bool sleepLog = QFileInfo(root + QStringLiteral("/var/log/centurion/sleep.log")).isReadable();
    out << Check{tr("Sleep log"), sleepLog, sleepLog ? QString() : tr("not installed or not readable (the sleep hook is missing)")};
    const QJsonArray ring = src.stores.value(QStringLiteral("pressure-ring")).toObject().value(QStringLiteral("samples")).toArray();
    const qint64 lastPressure = ring.isEmpty() ? 0 : ring.last().toObject().value(QStringLiteral("t")).toInteger();
    const bool samplers = src.stores.value(QStringLiteral("system-pressure-live")).toBool()
        || (lastPressure > 0 && src.now >= lastPressure && src.now - lastPressure <= 900);
    out << Check{tr("Health samplers"), samplers, samplers ? QString() : lastPressure ? tr("last saved sample %1").arg(when(lastPressure)) : tr("no sample saved yet")};
    return out;
}

Coverage coverage(const Sources &src) {
    Coverage c;
    for (const Check &x : checks(src)) {
        ++c.total;
        c.checks.append({x.name, x.running, x.reason});
        if (x.running) ++c.running;
        else c.blocked << x.name;
    }
    return c;
}

static Report coverageReport(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC05"), tr("Which checks are running and which cannot complete because of permissions, sensors or kernel support. "
                                                     "A check that cannot run is never counted as \"no problem\"."));
    diag::Table t;
    t.title = tr("Checks");
    t.headers = {tr("Check"), tr("State"), tr("Why")};
    const QList<Check> all = checks(src);
    QStringList blocked;
    for (const Check &c : all) {
        t.add({c.name, c.running ? tr("Running") : tr("Cannot complete"), c.reason}, c.running ? Level::Ok : Level::Unknown);
        if (!c.running) blocked << c.name;
    }
    r.tables << t;
    const int running = int(all.size() - blocked.size());
    if (blocked.isEmpty()) r.add(Level::Ok, tr("All %1 checks can run").arg(all.size()));
    else r.add(Level::Unknown, tr("%1 of %2 checks can run").arg(running).arg(all.size()), tr("Not covered: %1.").arg(blocked.join(QStringLiteral(", "))));
    return r;
}

static Report monitoringStatus(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC52"), tr("Whether the background collection works: sampling that stopped, logs that could not be written, "
                                                     "kernel records lost before they were read and helpers that failed."));
    const QJsonObject mon = src.stores.value(QStringLiteral("monitor")).toObject();
    diag::Table t;
    t.title = tr("Collection");
    t.headers = {tr("Part"), tr("Last success"), tr("Failures"), tr("Lost records"), tr("Last error")};
    const auto row = [&](const QString &name, const QString &key) {
        const QJsonObject c = mon.value(key).toObject();
        const qint64 ok = c.value(QStringLiteral("ok")).toInteger();
        const int failures = c.value(QStringLiteral("failures")).toInt();
        const qint64 lost = c.value(QStringLiteral("lost")).toInteger();
        const Level l = failures || lost ? Level::Review : ok ? Level::Ok : Level::Info;
        t.add({name, ok ? when(ok) : tr("never"), QString::number(failures), QString::number(lost), c.value(QStringLiteral("error")).toString()}, l);
        if (lost) r.add(Level::Review, tr("%1: %2 kernel record(s) were overwritten before they were read").arg(name).arg(lost),
                        tr("Events in that range may be missing; a burst of kernel messages fills the buffer faster than it is read."));
        if (failures) r.add(Level::Review, tr("%1 failed %2 time(s) this session").arg(name).arg(failures), c.value(QStringLiteral("error")).toString());
    };
    if (mon.isEmpty()) r.add(Level::Unknown, tr("The session's collection state was not available"));
    else {
        row(tr("Kernel event scan"), QStringLiteral("kernelScan"));
        row(tr("Kernel log capture"), QStringLiteral("kernelLog"));
        row(tr("Helpers"), QStringLiteral("helpers"));
        row(tr("Saved logs"), QStringLiteral("savedLogs"));
    }
    const auto fresh = [&](const QString &name, const QString &store, const QString &key, qint64 maxAge) {
        const QJsonArray a = src.stores.value(store).toObject().value(key).toArray();
        const qint64 last = a.isEmpty() ? src.stores.value(store).toObject().value(QStringLiteral("t")).toInteger()
                                        : a.last().toObject().value(QStringLiteral("t")).toInteger();
        const bool ok = last && src.now - last <= maxAge;
        t.add({name, last ? when(last) : tr("never"), QString(), QString(), ok ? QString() : tr("no recent sample")}, ok ? Level::Ok : Level::Review);
        if (!ok) r.add(Level::Review, tr("%1 has no recent sample").arg(name), last ? tr("Last: %1.").arg(when(last)) : tr("Nothing saved yet."));
    };
    fresh(tr("Pressure sampler"), QStringLiteral("pressure-ring"), QStringLiteral("samples"), 900);
    fresh(tr("Process memory sampler"), QStringLiteral("rss-history"), QStringLiteral("samples"), 3600);
    fresh(tr("File system sampler"), QStringLiteral("fs-usage"), QStringLiteral("samples"), 7 * 3600);
    const QJsonArray flight = src.flight.value(QStringLiteral("samples")).toArray();
    const qint64 lastFlight = flight.isEmpty() ? 0 : flight.last().toObject().value(QStringLiteral("t")).toInteger();
    const qint64 interval = std::max<qint64>(5, src.flight.value(QStringLiteral("interval")).toInteger());
    const bool flightOk = lastFlight && src.now - lastFlight <= 3 * interval;
    t.add({tr("Flight recorder"), lastFlight ? when(lastFlight) : tr("never"), QString(), QString(), flightOk ? QString() : tr("stopped or not installed")},
          flightOk ? Level::Ok : Level::Review);
    if (!flightOk) r.add(Level::Review, tr("The flight recorder is not sampling"), tr("Pre-crash records and cooling trends need it."));
    const bool writable = QFileInfo(diagsrc::stateDir()).isWritable() || !QFileInfo::exists(diagsrc::stateDir());
    if (!writable) r.add(Level::Attention, tr("The log folder is not writable"), diagsrc::stateDir());
    r.tables << t;
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("Every part of the collection reported in time"));
    return r;
}

// ── HC06 fix verification / HC09 evidence ──────────────────────────────────────────────────────────────

static Report fixVerification(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC06"), tr("For incidents marked Monitoring or Resolved, checks separately whether the configuration recorded with the fix is "
                                                     "still in effect and whether the same error family was seen again afterwards."));
    QHash<QString, diagsrc::LogLine> byKey;
    for (const diagsrc::LogLine &l : src.events) byKey.insert(l.key(), l);
    const QHash<QString, double> hours = bootHours(src.boots);
    diag::Table t;
    t.title = tr("Fixes under observation");
    t.headers = {tr("Incident"), tr("Fix recorded"), tr("Setting still applied"), tr("Seen again"), tr("Observed since")};
    int rows = 0;
    QList<QString> signatures;  // of src.events, made for the first fix that needs them
    for (auto it = src.notes.begin(); it != src.notes.end(); ++it) {
        const QJsonObject n = it.value().toObject();
        const QString status = n.value(QStringLiteral("status")).toString();
        const QJsonObject stamp = n.value(QStringLiteral("verify")).toObject();
        if ((status != QStringLiteral("Monitoring") && status != QStringLiteral("Resolved")) || stamp.isEmpty() || !byKey.contains(it.key())) continue;
        ++rows;
        const diagsrc::LogLine line = byKey.value(it.key());
        const QString family = ad::errorSignature(line);
        const qint64 t0 = stamp.value(QStringLiteral("t")).toInteger();
        QJsonObject now = src.current, then = stamp;
        then.remove(QStringLiteral("t")); then.remove(QStringLiteral("boot"));
        const QStringList diff = configDiff(then, now);
        int again = 0;
        if (signatures.isEmpty())
            for (const diagsrc::LogLine &l : src.events) signatures << ad::errorSignature(l);
        for (qsizetype i = 0; i < signatures.size(); ++i) if (signatures.at(i) == family && lineTime(src.events.at(i)) > t0) ++again;
        double observed = 0;
        for (const QJsonValue &v : src.boots) {
            const QJsonObject b = v.toObject();
            const qint64 start = b.value(QStringLiteral("start")).toInteger();
            const double h = hours.value(b.value(QStringLiteral("boot")).toString());
            if (start + h * 3600 <= t0) continue;
            observed += start >= t0 ? h : (start + h * 3600 - t0) / 3600.0;
        }
        if (!src.bootsFetched) observed = (src.now - t0) / 3600.0;
        const QString applied = diff.isEmpty() ? tr("Yes") : tr("No: %1").arg(diff.join(QStringLiteral("; ")));
        t.add({line.title, when(t0), applied, QString::number(again), tr("%1 h").arg(fmt(observed, 0))},
              again ? Level::Attention : !diff.isEmpty() ? Level::Review : Level::Ok);
        if (again) r.add(Level::Attention, tr("%1 was seen again %2 time(s) after the fix").arg(line.title).arg(again),
                         tr("The fix recorded on %1 did not stop it.").arg(when(t0)), tr("Reopen the incident and try the next step."));
        else if (!diff.isEmpty()) r.add(Level::Review, tr("The setting recorded with the fix for %1 is no longer in effect").arg(line.title), diff.join(QStringLiteral("; ")));
        else if (observed < 24) r.add(Level::Info, tr("%1: not seen again, but only %2 h observed").arg(line.title, fmt(observed, 0)), tr("A day or more of use makes the result meaningful."));
        else r.add(Level::Ok, tr("%1: not seen again in %2 h").arg(line.title, fmt(observed, 0)));
    }
    r.tables << t;
    if (!rows) r.add(Level::Info, tr("No fix is under observation"), tr("Set an incident to Monitoring or Resolved in the incident notebook; the configuration is recorded with it."));
    return r;
}

static Report evidenceReport(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC09"), tr("How much each correlation and recurrence rests on: data coverage, number of occurrences, time proximity and device match."));
    diag::Table t;
    t.title = tr("Findings and their basis");
    t.headers = {tr("Finding"), tr("Evidence"), tr("Score"), tr("Basis")};
    for (const Cluster &c : clusters(src.events, 120)) {
        QSet<QString> kinds, devices;
        for (const diagsrc::LogLine &l : c.lines) { kinds.insert(l.kind); if (const QString d = ad::incidentDevice(l); !d.isEmpty()) devices.insert(d); }
        if (kinds.size() < 2) continue;
        const bool covered = !kernelBetween(src.kernel, c.boot, c.start - 600, c.end + 600).isEmpty();
        const Evidence e = evidenceStrength(covered ? 1.0 : 0.5, int(c.lines.size()), c.end - c.start, devices.size() == 1, true);
        QStringList k(kinds.cbegin(), kinds.cend());
        std::sort(k.begin(), k.end());
        t.add({tr("Correlation at %1: %2").arg(when(c.start), k.join(QStringLiteral(" + ")).toUpper()), e.grade, QString::number(e.score), e.basis},
              e.score >= 70 ? Level::Review : Level::Info);
    }
    const qint64 since = src.events.isEmpty() ? 0 : lineTime(src.events.first());
    const double hours = src.bootsFetched ? coveredHours(src, since) : 0;
    const qint64 span = std::max<qint64>(1, src.now - since);
    for (const Family &f : families(src.events)) {
        if (f.boots.size() < 2) continue;
        const Evidence e = evidenceStrength(hours > 0 ? std::min(1.0, hours * 3600 / double(span)) : 0.3, f.n, -1, !f.device.isEmpty(), false);
        t.add({tr("Recurrence: %1").arg(f.title), e.grade, QString::number(e.score), e.basis}, Level::Info);
    }
    r.tables << t;
    if (t.rows.isEmpty()) r.add(Level::Info, tr("No correlation or recurrence to grade"));
    else r.add(Level::Info, tr("%1 finding(s) graded").arg(t.rows.size()), tr("Strong ≥ 70, Moderate ≥ 40, else Weak. A weak finding is a lead, not a conclusion."));
    return r;
}

// ── HC12 GPU recovery timeline ──────────────────────────────────────────────────────────────────────────

/// The NVIDIA GPUs' addresses without domain and function ("01:00"), as the kernel's PCIe error lines name them.
/// "01:00", a laptop's usual slot, when none is listed: a GPU that fell off the bus may be gone.
static QStringList gpuSlots(const QString &root) {
    QStringList out;
    for (const QString &device : dirs(root, QStringLiteral("/sys/bus/pci/devices"))) {
        const QString pci = QStringLiteral("/sys/bus/pci/devices/") + device;
        if (rd(root, pci + QStringLiteral("/vendor"), 20) == QStringLiteral("0x10de")
            && rd(root, pci + QStringLiteral("/class"), 20).startsWith(QStringLiteral("0x03")))
            out << device.section(QLatin1Char(':'), 1).section(QLatin1Char('.'), 0, 0);
    }
    return out.isEmpty() ? QStringList{QStringLiteral("01:00")} : out;
}

static Report gpuRecovery(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC12"), tr("GPU resets, GSP timeouts, Xid 79 / 119 / 154 and PCIe events in order, grouped into recovery episodes, "
                                                     "with how each episode ended."));
    static const QRegularExpression gpuKernel(QStringLiteral(R"(NVRM|nvidia|GPU reset|GSP|gsp|amdgpu.*reset|Xid)"));
    const QStringList gpus = gpuSlots(src.root);
    const auto ofGpu = [&gpus](const QString &text) {
        return text.contains(QStringLiteral("nvidia")) || std::any_of(gpus.begin(), gpus.end(), [&text](const QString &slot) { return text.contains(slot); });
    };
    QList<diagsrc::LogLine> lines;
    for (const diagsrc::LogLine &l : src.events)
        if (l.kind == QStringLiteral("xid") || l.kind == QStringLiteral("gsp") || l.kind == QStringLiteral("d3cold") || l.kind == QStringLiteral("amdgpu")
            || (l.kind == QStringLiteral("aer") && ofGpu(l.text))) lines << l;
    // The kernel line an event was made from is not a second step (same boot, second and message).
    const auto same = [](const diagsrc::LogLine &l) { return l.boot.left(8) + l.time + l.text.simplified().left(40); };
    QSet<QString> have;
    for (const diagsrc::LogLine &l : lines) have.insert(same(l));
    for (const diagsrc::LogLine &l : src.kernel)
        if (!have.contains(same(l)) && gpuKernel.match(l.text).hasMatch() && (l.text.contains(QStringLiteral("reset"), Qt::CaseInsensitive) || l.text.contains(QStringLiteral("timeout"), Qt::CaseInsensitive)
                                                   || l.text.contains(QStringLiteral("fallen off")))) {
            diagsrc::LogLine k = l;
            k.kind = QStringLiteral("kernel");
            k.title = l.text.left(120);
            lines << k;
        }
    const QList<Cluster> episodes = clusters(lines, 300);
    diag::Table t;
    t.title = tr("Recovery episodes");
    t.headers = {tr("Started"), tr("Steps"), tr("Ended with")};
    int lostEpisodes = 0;
    for (auto it = episodes.crbegin(); it != episodes.crend(); ++it) {
        QStringList steps;
        QString end = tr("no recovery recorded");
        Level l = Level::Review;
        for (const diagsrc::LogLine &x : it->lines) {
            steps << (x.kind == QStringLiteral("kernel") ? x.title.left(60) : kindName(x));
            const int code = xidCode(x);
            if (code == 154) {
                end = x.text.contains(QStringLiteral("Reboot"), Qt::CaseInsensitive) ? tr("reboot required")
                    : x.text.contains(QStringLiteral("Reset"), Qt::CaseInsensitive) ? tr("GPU reset required") : tr("recovery action reported");
                l = Level::Attention;
            } else if (code == 79 || code == 119) { l = Level::Attention; if (end == tr("no recovery recorded")) end = tr("GPU lost"); }
            else if (x.text.contains(QStringLiteral("GPU reset"), Qt::CaseInsensitive) && x.text.contains(QStringLiteral("succeeded"), Qt::CaseInsensitive)) end = tr("reset succeeded");
        }
        if (l == Level::Attention) ++lostEpisodes;
        steps.removeDuplicates();
        t.add({when(it->start), steps.join(QStringLiteral(" → ")), end}, l);
    }
    r.tables << t;
    if (episodes.isEmpty()) r.add(Level::Ok, tr("No GPU reset, GSP timeout or GPU loss is saved"));
    else if (lostEpisodes) r.add(Level::Attention, tr("%1 episode(s) ended with the GPU lost or a reset required").arg(lostEpisodes),
                                 tr("See HC01 for what came before each episode."), tr("Compare with the dGPU power page and the PCIe links."));
    else r.add(Level::Review, tr("%1 GPU recovery episode(s)").arg(episodes.size()));
    return r;
}

// ── HC29 kernel regressions / HC37 firmware ────────────────────────────────────────────────────────────

static Report kernelRegression(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC29"), tr("Per kernel version: running time, unclean ends and faults by kind and driver, as rates per 100 hours."));
    if (!src.bootsFetched || src.boots.isEmpty()) { r.add(Level::Unknown, tr("Boot history is not available")); return r; }
    struct K { double hours = 0; int boots = 0, unclean = 0; double faults = 0; QMap<QString, double> kinds; QSet<QString> drivers; };
    QMap<QString, K> per;
    QHash<QString, QString> kernelOf;
    for (const QJsonValue &v : src.boots) {
        const QJsonObject b = v.toObject();
        const QString kernel = b.value(QStringLiteral("versions")).toObject().value(QStringLiteral("kernel")).toString();
        if (kernel.isEmpty()) continue;
        K &k = per[kernel];
        const QString state = b.value(QStringLiteral("state")).toString();
        double h = b.value(QStringLiteral("duration")).toDouble() / 3600;
        if (state == QStringLiteral("unclean")) { h = std::max(h, 0.25); ++k.unclean; }
        k.hours += h;
        ++k.boots;
        kernelOf.insert(b.value(QStringLiteral("boot")).toString(), kernel);
        const QJsonObject ev = b.value(QStringLiteral("events")).toObject();
        for (auto it = ev.begin(); it != ev.end(); ++it) {
            if (it.key().endsWith(QStringLiteral(":warn"))) continue;
            k.faults += it.value().toDouble();
            k.kinds[it.key().section(QLatin1Char(':'), 0, 0).toUpper()] += it.value().toDouble();
        }
    }
    static const QRegularExpression module(QStringLiteral(R"(\bin (\w+)$|\[(\w+)\]\s*$)"));
    for (const diagsrc::LogLine &l : src.events) {
        for (auto it = kernelOf.cbegin(); it != kernelOf.cend(); ++it) {
            if (!sameBoot(l.boot, it.key())) continue;
            const auto m = module.match(l.title);
            if (m.hasMatch()) per[it.value()].drivers.insert(m.captured(1) + m.captured(2));
            else if (l.kind == QStringLiteral("xid") || l.kind == QStringLiteral("gsp")) per[it.value()].drivers.insert(QStringLiteral("nvidia"));
            else if (l.kind == QStringLiteral("amdgpu")) per[it.value()].drivers.insert(QStringLiteral("amdgpu"));
            break;
        }
    }
    double totalH = 0, totalF = 0;
    for (const K &k : per) { totalH += k.hours; totalF += k.faults; }
    diag::Table t;
    t.title = tr("Kernels");
    t.headers = {tr("Kernel"), tr("Boots"), tr("Hours"), tr("Unclean"), tr("Faults / 100 h"), tr("By kind"), tr("Drivers")};
    for (auto it = per.cbegin(); it != per.cend(); ++it) {
        const K &k = it.value();
        const double rate = k.hours > 0 ? 100 * k.faults / k.hours : 0;
        const double others = totalH - k.hours > 0 ? 100 * (totalF - k.faults) / (totalH - k.hours) : 0;
        QStringList kinds;
        for (auto j = k.kinds.cbegin(); j != k.kinds.cend(); ++j) kinds << QStringLiteral("%1 %2").arg(j.key()).arg(j.value());
        QStringList drivers(k.drivers.cbegin(), k.drivers.cend());
        std::sort(drivers.begin(), drivers.end());
        const bool worse = k.hours >= 10 && k.faults >= 3 && rate > 2 * std::max(others, 0.1);
        t.add({it.key(), QString::number(k.boots), fmt(k.hours, 0), QString::number(k.unclean), fmt(rate, 2), kinds.join(QStringLiteral(", ")),
               drivers.join(QStringLiteral(", "))}, worse ? Level::Review : Level::Info);
        if (worse) r.add(Level::Review, tr("Kernel %1 has %2× the fault rate of the others").arg(it.key(), fmt(rate / std::max(others, 0.1), 1)),
                         tr("%1 faults in %2 h (%3).").arg(k.faults).arg(fmt(k.hours, 0), kinds.join(QStringLiteral(", "))),
                         tr("Boot the previous kernel for a comparable time to confirm."));
    }
    r.tables << t;
    const QJsonObject ref = src.stores.value(QStringLiteral("stable-reference")).toObject();
    if (!ref.isEmpty() && ref.value(QStringLiteral("cmdline")) != src.current.value(QStringLiteral("cmdline")))
        r.add(Level::Info, tr("Boot parameters differ from the last stable reference"),
              tr("Then: %1\nNow: %2").arg(ref.value(QStringLiteral("cmdline")).toString(), src.current.value(QStringLiteral("cmdline")).toString()));
    if (r.findings.isEmpty()) r.add(per.size() > 1 ? Level::Ok : Level::Info, per.size() > 1 ? tr("No kernel stands out") : tr("Only one kernel version in the boot history"));
    r.limits << tr("A kernel needs at least 10 hours and 3 faults before it is called worse.");
    return r;
}

static Report firmwareChanges(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC37"), tr("Firmware files the kernel could not load, drivers that failed to load, per kernel version: what a kernel update left missing."));
    static const QRegularExpression fwRe(QStringLiteral(R"((?:Direct firmware load for|firmware: failed to load|failed to load firmware)\s+(\S+?)(?:\s|$|\())"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression modRe(QStringLiteral(R"((?:Unknown symbol|module verification failed|disagrees about version of symbol|probe of \S+ failed with error))"));
    QHash<QString, QString> kernelOf;
    for (const QJsonValue &v : src.boots) {
        const QJsonObject b = v.toObject();
        kernelOf.insert(b.value(QStringLiteral("boot")).toString(), b.value(QStringLiteral("versions")).toObject().value(QStringLiteral("kernel")).toString());
    }
    const auto kernelFor = [&](const QString &boot) {
        if (sameBoot(boot, src.currentBoot)) return src.current.value(QStringLiteral("kernel")).toString();
        for (auto it = kernelOf.cbegin(); it != kernelOf.cend(); ++it) if (sameBoot(boot, it.key())) return it.value();
        return QString();
    };
    QMap<QString, QSet<QString>> missing, failing;
    for (const diagsrc::LogLine &l : src.kernel) {
        const QString k = kernelFor(l.boot);
        const QString key = k.isEmpty() ? tr("unknown kernel") : k;
        if (const auto m = fwRe.match(l.text); m.hasMatch()) missing[key].insert(m.captured(1).remove(QLatin1Char(',')));
        else if (modRe.match(l.text).hasMatch()) failing[key].insert(l.text.left(120));
    }
    diag::Table t;
    t.title = tr("By kernel");
    t.headers = {tr("Kernel"), tr("Missing firmware"), tr("Driver load failures"), tr("Present now")};
    const QString current = src.current.value(QStringLiteral("kernel")).toString();
    QSet<QString> before;
    for (auto it = missing.cbegin(); it != missing.cend(); ++it) if (it.key() != current) before += it.value();
    QStringList keys = missing.keys() + failing.keys();
    keys.removeDuplicates();
    for (const QString &k : keys) {
        QStringList files(missing.value(k).cbegin(), missing.value(k).cend());
        std::sort(files.begin(), files.end());
        QStringList present;
        for (const QString &f : files)
            for (const QString &ext : {QString(), QStringLiteral(".zst"), QStringLiteral(".xz")})
                if (QFileInfo::exists(src.root + QStringLiteral("/lib/firmware/") + f + ext)) { present << f; break; }
        QStringList fails(failing.value(k).cbegin(), failing.value(k).cend());
        t.add({k, files.join(QStringLiteral(", ")), fails.join(QStringLiteral(" · ")).left(300), present.join(QStringLiteral(", "))},
              k == current && (!files.isEmpty() || !fails.isEmpty()) ? Level::Review : Level::Info);
        if (k == current) {
            QStringList fresh;
            for (const QString &f : files) if (!before.contains(f) && !present.contains(f)) fresh << f;
            if (!fresh.isEmpty()) r.add(Level::Review, tr("Firmware missing only with the running kernel %1").arg(k), fresh.join(QStringLiteral(", ")),
                                        tr("Install or update the firmware package (linux-firmware), then reboot."));
            if (!fails.isEmpty()) r.add(Level::Review, tr("%1 driver load failure(s) with the running kernel").arg(fails.size()), fails.join(QLatin1Char('\n')).left(600));
        }
    }
    r.tables << t;
    if (keys.isEmpty()) r.add(Level::Ok, tr("No missing firmware or driver load failure in the saved kernel log"));
    else if (r.findings.isEmpty()) r.add(Level::Info, tr("Missing firmware is recorded only for other kernels"));
    if (!src.bootsFetched) r.limits << tr("Without boot history, lines of earlier boots are listed under \"unknown kernel\".");
    return r;
}

// ── HC46 unified view ──────────────────────────────────────────────────────────────────────────────────

/// The text of the explanation's HTML (Qt Core only: no QTextDocument off the GUI thread).
static QString plainText(QString html) {
    static const QRegularExpression breaks(QStringLiteral(R"(<\s*(br|/p|/li|/h\d|/tr|/div)\b[^>]*>)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression items(QStringLiteral(R"(<\s*li\b[^>]*>)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    static const QRegularExpression blank(QStringLiteral("\n{3,}"));
    html.replace(breaks, QStringLiteral("\n"));
    html.replace(items, QStringLiteral("• "));
    html.remove(tags);
    html.replace(QStringLiteral("&nbsp;"), QStringLiteral(" ")).replace(QStringLiteral("&lt;"), QStringLiteral("<")).replace(QStringLiteral("&gt;"), QStringLiteral(">"))
        .replace(QStringLiteral("&quot;"), QStringLiteral("\"")).replace(QStringLiteral("&#39;"), QStringLiteral("'")).replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    html.replace(blank, QStringLiteral("\n\n"));
    return html.trimmed();
}

QString unifiedIncident(const diagsrc::LogLine &line, const Sources &src) {
    QStringList out;
    const qint64 t = lineTime(line);
    out << tr("INCIDENT: %1").arg(line.title) << tr("When: %1 · boot %2 · kind %3 · level %4").arg(line.time, line.boot.left(8), line.kind.toUpper(), line.level);
    out << QString();
    // Explanation (eventinfo is HTML; plain text here).
    QJsonObject ev = line.fields;
    ev.insert(QStringLiteral("kind"), line.kind);
    ev.insert(QStringLiteral("title"), line.title);
    ev.insert(QStringLiteral("text"), line.text);
    out << tr("── What it means ──") << plainText(eventinfo::html(ev, line.title)) << QString();
    out << tr("── Raw record ──") << line.text << QString();
    out << tr("── Kernel log ±2 min ──");
    const auto k = kernelBetween(src.kernel, line.boot, t - 120, t + 120);
    for (const diagsrc::LogLine &l : k.mid(std::max<qsizetype>(0, k.size() - 60))) out << QStringLiteral("%1  %2  %3").arg(l.time, l.level.toUpper(), l.text);
    if (k.isEmpty()) out << tr("(no saved kernel line of this boot in that range)");
    out << QString() << tr("── Sensor history (flight recorder) ──");
    QJsonArray samples;
    for (const QJsonObject &ring : {src.flight, src.flightPrev})
        if (sameBoot(ring.value(QStringLiteral("boot")).toString(), line.boot)) samples = samplesBetween(ring, t - 120, t + 60);
    if (samples.isEmpty())
        for (const QJsonValue &v : src.stores.value(QStringLiteral("incident-snapshots")).toObject().value(QStringLiteral("items")).toArray())
            if (v.toObject().value(QStringLiteral("key")).toString() == line.key()) samples = v.toObject().value(QStringLiteral("samples")).toArray();
    for (const QJsonValue &v : samples) {
        const QJsonObject s = v.toObject();
        out << QStringLiteral("%1  CPU %2 °C  GPU %3 °C  %4 W  %5 MHz  load %6  dGPU %7")
                   .arg(QDateTime::fromSecsSinceEpoch(s.value(QStringLiteral("t")).toInteger()).toString(QStringLiteral("HH:mm:ss")),
                        fmt(s.value(QStringLiteral("cpu_c")).toDouble(std::nan("")), 0), fmt(s.value(QStringLiteral("gpu_c")).toDouble(std::nan("")), 0),
                        fmt(s.value(QStringLiteral("pkg_w")).toDouble(std::nan("")), 1), fmt(s.value(QStringLiteral("mhz")).toDouble(std::nan("")), 0),
                        fmt(s.value(QStringLiteral("load")).toDouble(std::nan("")), 2), s.value(QStringLiteral("dgpu")).toString(QStringLiteral("—")));
    }
    if (samples.isEmpty()) out << tr("(no flight samples of this boot around the event)");
    out << QString() << tr("── Notes ──");
    const QJsonObject note = src.notes.value(line.key()).toObject();
    out << (note.isEmpty() ? tr("(no note)") : tr("Status: %1 · edited %2\n%3").arg(note.value(QStringLiteral("status")).toString(),
                                                                                       note.value(QStringLiteral("edited")).toString(), note.value(QStringLiteral("note")).toString()));
    out << QString() << tr("── Related findings ──");
    const QString family = ad::errorSignature(line);
    int same = 0;
    QSet<QString> boots;
    for (const diagsrc::LogLine &l : src.events) if (ad::errorSignature(l) == family) { ++same; boots.insert(l.boot.left(8)); }
    out << tr("Error family %1: %2 occurrence(s) in %3 boot(s).").arg(family.section(QLatin1Char(':'), 1)).arg(same).arg(boots.size());
    for (const Cluster &c : clusters(src.events, 120))
        if (sameBoot(c.boot, line.boot) && t >= c.start && t <= c.end && c.lines.size() > 1) {
            const Explanation e = explain(c);
            out << tr("Correlation: %1").arg(e.text);
        }
    return out.join(QLatin1Char('\n'));
}

Report incidentExport(const diagsrc::LogLine &line, const Sources &src) {
    diag::Report r;
    r.code = QStringLiteral("HC50");
    r.title = tr("Incident: %1").arg(line.title);
    r.about = tr("Everything recorded about one incident: what it means, the kernel lines around it, the sensors before it, the configuration, "
                 "your note and related findings. Copy / Save shows a preview and masks private details.");
    const Level level = line.level == QStringLiteral("critical") ? Level::Attention : line.level == QStringLiteral("error") ? Level::Review : Level::Info;
    r.add(level, line.title, tr("%1 · boot %2 · %3").arg(line.time, line.boot.left(8), line.kind.toUpper()));
    const qint64 t = lineTime(line);
    diag::Table k;
    k.title = tr("Kernel log ±2 min");
    k.headers = {tr("Time"), tr("Level"), tr("Line")};
    for (const diagsrc::LogLine &l : kernelBetween(src.kernel, line.boot, t - 120, t + 120)) k.add({l.time, l.level, l.text});
    r.tables << k;
    diag::Table s;
    s.title = tr("Sensors (flight recorder)");
    s.headers = {tr("Time"), tr("CPU °C"), tr("GPU °C"), tr("CPU W"), tr("MHz"), tr("Load"), tr("dGPU")};
    QJsonArray samples;
    for (const QJsonObject &ring : {src.flight, src.flightPrev})
        if (sameBoot(ring.value(QStringLiteral("boot")).toString(), line.boot)) samples = samplesBetween(ring, t - 300, t + 120);
    if (samples.isEmpty())
        for (const QJsonValue &v : src.stores.value(QStringLiteral("incident-snapshots")).toObject().value(QStringLiteral("items")).toArray())
            if (v.toObject().value(QStringLiteral("key")).toString() == line.key()) samples = v.toObject().value(QStringLiteral("samples")).toArray();
    for (const QJsonValue &v : samples) {
        const QJsonObject o = v.toObject();
        s.add({QDateTime::fromSecsSinceEpoch(o.value(QStringLiteral("t")).toInteger()).toString(QStringLiteral("HH:mm:ss")),
               fmt(o.value(QStringLiteral("cpu_c")).toDouble(std::nan("")), 0), fmt(o.value(QStringLiteral("gpu_c")).toDouble(std::nan("")), 0),
               fmt(o.value(QStringLiteral("pkg_w")).toDouble(std::nan("")), 1), fmt(o.value(QStringLiteral("mhz")).toDouble(std::nan("")), 0),
               fmt(o.value(QStringLiteral("load")).toDouble(std::nan("")), 2), o.value(QStringLiteral("dgpu")).toString()});
    }
    r.tables << s;
    diag::Table c;
    c.title = tr("Configuration now");
    c.headers = {tr("Setting"), tr("Value")};
    for (auto it = src.current.begin(); it != src.current.end(); ++it)
        c.add({it.key(), it.value().isArray() ? QString::number(it.value().toArray().size()) + tr(" device(s)") : it.value().toVariant().toString()});
    r.tables << c;
    if (k.rows.isEmpty()) r.limits << tr("No saved kernel line of this boot within two minutes of the event.");
    if (samples.isEmpty()) r.limits << tr("No flight recorder samples of this boot around the event.");
    r.raw = unifiedIncident(line, src);
    return r;
}

static Report unifiedReport(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC46"), tr("The newest error or critical incident with its explanation, kernel lines, sensor history, note and related findings in one view. "
                                                     "Any incident can be opened this way from the incident notebook."));
    for (auto it = src.events.crbegin(); it != src.events.crend(); ++it) {
        if (it->level != QStringLiteral("error") && it->level != QStringLiteral("critical")) continue;
        r.raw = unifiedIncident(*it, src);
        r.add(Level::Info, tr("Newest incident: %1").arg(it->title), tr("%1 · see Technical details for the whole view.").arg(it->time));
        return r;
    }
    r.add(Level::Ok, tr("No error or critical incident is saved"));
    return r;
}

// ── HC47 changes / HC53 backups / HC55 history comparison ─────────────────────────────────────────────

QStringList changesSinceCheck(const Sources &src) {
    const QJsonObject last = src.stores.value(QStringLiteral("last-check")).toObject();
    if (last.isEmpty()) return {};
    return configDiff(last, src.current);
}

static Report changesReport(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC47"), tr("BIOS, kernel, drivers, power profile, hardware and key settings that differ from the last time you marked the system checked."));
    const QJsonObject last = src.stores.value(QStringLiteral("last-check")).toObject();
    if (last.isEmpty()) {
        r.add(Level::Info, tr("Not marked checked yet"), tr("Press \"Mark as checked\" to keep the current state; later changes are listed here."));
        return r;
    }
    const qint64 t = last.value(QStringLiteral("t")).toInteger();
    const QStringList diff = changesSinceCheck(src);
    diag::Table d;
    d.title = tr("Since %1").arg(when(t));
    d.headers = {tr("Change")};
    for (const QString &s : diff) d.add({s}, Level::Review);
    int events = 0;
    for (const diagsrc::LogLine &l : src.events) if (lineTime(l) > t && (l.level == QStringLiteral("error") || l.level == QStringLiteral("critical"))) ++events;
    if (events) d.add({tr("%1 error or critical event(s) were recorded").arg(events)}, Level::Review);
    r.tables << d;
    if (diff.isEmpty()) r.add(Level::Ok, tr("Nothing changed since %1").arg(when(t)));
    else r.add(Level::Review, tr("%n change(s) since the last check", nullptr, int(diff.size())), diff.join(QLatin1Char('\n')).left(800));
    return r;
}

static Report backupReport(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC53"), tr("Each verified archive with when it was verified, the result, and whether the file is still the one that was verified."));
    const QJsonObject v = src.stores.value(QStringLiteral("backup-verify")).toObject();
    diag::Table t;
    t.title = tr("Verification records");
    t.headers = {tr("Archive"), tr("Verified"), tr("Result"), tr("Same file now")};
    QString newestOk;
    QString newestOkWhen;
    for (auto it = v.begin(); it != v.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        const auto id = archiveidentity::read(QFile::encodeName(src.root + it.key()).constData());
        const bool same = id && QString::fromStdString(*id) == o.value(QStringLiteral("identity")).toString();
        const bool ok = o.value(QStringLiteral("ok")).toBool();
        const QString at = o.value(QStringLiteral("when")).toString();
        t.add({QFileInfo(it.key()).fileName(), at.left(16).replace(QLatin1Char('T'), QLatin1Char(' ')),
               ok ? tr("passed") : tr("FAILED: %1").arg(o.value(QStringLiteral("error")).toString()),
               id ? (same ? tr("yes") : tr("no: changed since")) : tr("missing")}, !ok ? Level::Attention : same ? Level::Ok : Level::Review);
        if (ok && same && at > newestOkWhen) { newestOkWhen = at; newestOk = QFileInfo(it.key()).fileName(); }
        if (!ok && id && same) r.add(Level::Attention, tr("%1 failed verification").arg(QFileInfo(it.key()).fileName()), o.value(QStringLiteral("error")).toString());
    }
    r.tables << t;
    if (v.isEmpty()) r.add(Level::Info, tr("No archive has been verified yet"), tr("Health → Backup → Verify selected reads an archive end to end."));
    else if (!newestOk.isEmpty()) r.add(Level::Ok, tr("Newest verified archive: %1").arg(newestOk), tr("Verified %1.").arg(newestOkWhen.left(16).replace(QLatin1Char('T'), QLatin1Char(' '))));
    else r.add(Level::Review, tr("No archive both passed verification and is unchanged since"));
    return r;
}

static Report historyComparison(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC55"), tr("The last 30 days against the 30 days before: critical events, fault rate, thermal state, battery and drive changes."));
    if (src.events.isEmpty() && !src.bootsFetched && src.stores.value(QStringLiteral("thermal-trend")).toObject().isEmpty()) {
        r.add(Level::Unknown, tr("No saved history to compare"), tr("Events, boot history and the thermal trend are collected while Centurion runs."));
        return r;
    }
    const qint64 mid = src.now - 30 * 86400, start = src.now - 60 * 86400;
    struct P { int critical = 0, errors = 0, unclean = 0; double hours = 0; QSet<QString> families; };
    P a, b;  // a: older, b: recent
    for (const diagsrc::LogLine &l : src.events) {
        const qint64 t = lineTime(l);
        if (t < start) continue;
        P &p = t < mid ? a : b;
        if (l.level == QStringLiteral("critical")) ++p.critical;
        if (l.level == QStringLiteral("error") || l.level == QStringLiteral("critical")) ++p.errors;
        if (l.level != QStringLiteral("info")) p.families.insert(ad::errorSignature(l));
    }
    for (const QJsonValue &v : src.boots) {
        const QJsonObject o = v.toObject();
        const qint64 t = o.value(QStringLiteral("start")).toInteger();
        if (t < start) continue;
        P &p = t < mid ? a : b;
        p.hours += o.value(QStringLiteral("duration")).toDouble() / 3600;
        if (o.value(QStringLiteral("state")).toString() == QStringLiteral("unclean")) ++p.unclean;
    }
    diag::Table t;
    t.title = tr("Periods");
    t.headers = {tr("Measure"), tr("%1 – %2").arg(when(start).left(10), when(mid).left(10)), tr("%1 – now").arg(when(mid).left(10))};
    const auto rate = [](const P &p) { return p.hours > 0 ? fmt(100.0 * p.errors / p.hours, 2) : QStringLiteral("—"); };
    t.add({tr("Critical events"), QString::number(a.critical), QString::number(b.critical)}, b.critical > a.critical ? Level::Review : Level::Info);
    t.add({tr("Errors and critical events"), QString::number(a.errors), QString::number(b.errors)});
    t.add({tr("Running time (h)"), src.bootsFetched ? fmt(a.hours, 0) : QStringLiteral("—"), src.bootsFetched ? fmt(b.hours, 0) : QStringLiteral("—")});
    t.add({tr("Faults per 100 h"), rate(a), rate(b)});
    t.add({tr("Unclean ends"), QString::number(a.unclean), QString::number(b.unclean)}, b.unclean > a.unclean ? Level::Review : Level::Info);
    int fresh = 0;
    for (const QString &f : b.families) if (!a.families.contains(f)) ++fresh;
    t.add({tr("Error families new in the period"), QString(), QString::number(fresh)}, fresh ? Level::Review : Level::Info);
    // Thermal: mean CPU °C at 20–35 W in each period.
    const QJsonObject days = src.stores.value(QStringLiteral("thermal-trend")).toObject().value(QStringLiteral("days")).toObject();
    double ca[2] = {0, 0};
    int na[2] = {0, 0};
    for (auto it = days.begin(); it != days.end(); ++it) {
        const qint64 t0 = QDate::fromString(it.key(), Qt::ISODate).startOfDay().toSecsSinceEpoch();
        if (t0 < start) continue;
        const int i = t0 < mid ? 0 : 1;
        for (const QString &bin : {QStringLiteral("20"), QStringLiteral("25"), QStringLiteral("30")}) {
            const QJsonObject x = it.value().toObject().value(bin).toObject();
            ca[i] += x.value(QStringLiteral("c")).toDouble();
            na[i] += x.value(QStringLiteral("n")).toInt();
        }
    }
    t.add({tr("CPU °C at 20–35 W"), na[0] ? fmt(ca[0] / na[0], 1) : QStringLiteral("—"), na[1] ? fmt(ca[1] / na[1], 1) : QStringLiteral("—")},
          na[0] && na[1] && ca[1] / na[1] - ca[0] / na[0] > 4 ? Level::Review : Level::Info);
    // Battery: newest full capacity in each period.
    QString cap[2];
    for (const QJsonValue &v : src.stores.value(QStringLiteral("battery")).toObject().value(QStringLiteral("capacity")).toArray()) {
        const QJsonObject o = v.toObject();
        const qint64 t0 = QDate::fromString(o.value(QStringLiteral("d")).toString(), Qt::ISODate).startOfDay().toSecsSinceEpoch();
        if (t0 >= start) cap[t0 < mid ? 0 : 1] = fmt(o.value(QStringLiteral("full")).toDouble(), 1) + QStringLiteral(" Wh");
    }
    t.add({tr("Battery full capacity"), cap[0].isEmpty() ? QStringLiteral("—") : cap[0], cap[1].isEmpty() ? QStringLiteral("—") : cap[1]});
    // Drives: media errors and wear reached in each period.
    const QJsonObject disks = src.stores.value(QStringLiteral("smart")).toObject().value(QStringLiteral("disks")).toObject();
    for (auto it = disks.begin(); it != disks.end(); ++it) {
        QString media[2], wear[2];
        for (const QJsonValue &v : it.value().toObject().value(QStringLiteral("samples")).toArray()) {
            const QJsonObject o = v.toObject();
            const qint64 t0 = QDate::fromString(o.value(QStringLiteral("d")).toString(), Qt::ISODate).startOfDay().toSecsSinceEpoch();
            if (t0 < start) continue;
            const int i = t0 < mid ? 0 : 1;
            if (o.contains(QStringLiteral("media_errors"))) media[i] = QString::number(o.value(QStringLiteral("media_errors")).toInteger());
            if (o.contains(QStringLiteral("life_used_pct"))) wear[i] = fmt(o.value(QStringLiteral("life_used_pct")).toDouble(), 0) + QStringLiteral(" %");
        }
        const QString model = it.value().toObject().value(QStringLiteral("model")).toString();
        t.add({tr("%1: media errors").arg(model), media[0].isEmpty() ? QStringLiteral("—") : media[0], media[1].isEmpty() ? QStringLiteral("—") : media[1]},
              !media[0].isEmpty() && !media[1].isEmpty() && media[1].toLongLong() > media[0].toLongLong() ? Level::Attention : Level::Info);
        t.add({tr("%1: wear").arg(model), wear[0].isEmpty() ? QStringLiteral("—") : wear[0], wear[1].isEmpty() ? QStringLiteral("—") : wear[1]});
    }
    r.tables << t;
    for (int i = 0; i < t.rows.size(); ++i)
        if (t.levels.at(i) >= Level::Review) r.add(t.levels.at(i), tr("%1: %2 → %3").arg(t.rows.at(i).at(0), t.rows.at(i).at(1), t.rows.at(i).at(2)));
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("The recent period is not worse than the one before"));
    if (!src.bootsFetched) r.limits << tr("Without boot history the running time and rates are unknown.");
    return r;
}

Report incidentReport(const QString &code, const Sources &src) {
    if (code == QStringLiteral("HC01")) return correlation(src);
    if (code == QStringLiteral("HC02")) return preCrash(src);
    if (code == QStringLiteral("HC03")) return recurring(src);
    if (code == QStringLiteral("HC04")) return stableReference(src);
    if (code == QStringLiteral("HC05")) return coverageReport(src);
    if (code == QStringLiteral("HC06")) return fixVerification(src);
    if (code == QStringLiteral("HC07")) return errorFamilies(src);
    if (code == QStringLiteral("HC09")) return evidenceReport(src);
    if (code == QStringLiteral("HC12")) return gpuRecovery(src);
    if (code == QStringLiteral("HC29")) return kernelRegression(src);
    if (code == QStringLiteral("HC37")) return firmwareChanges(src);
    if (code == QStringLiteral("HC46")) return unifiedReport(src);
    if (code == QStringLiteral("HC47")) return changesReport(src);
    if (code == QStringLiteral("HC52")) return monitoringStatus(src);
    if (code == QStringLiteral("HC53")) return backupReport(src);
    if (code == QStringLiteral("HC55")) return historyComparison(src);
    return {};
}

Report report(const QString &code, const Sources &src) {
    diag::Report r = incidentReport(code, src);
    if (r.code.isEmpty()) r = powerReport(code, src);
    if (r.code.isEmpty()) r = systemReport(code, src);
    return r;
}

}  // namespace healthcenter
