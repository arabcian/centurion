#include "healthcenter.h"
#include "healthcenter_p.h"

#include "advanceddiagnostics.h"
#include "diagnostichistory.h"
#include "diagnostictools.h"
#include "flightrec.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>
#include <functional>
#include <atomic>
#include <utility>
#include <cmath>
#include <sys/statvfs.h>
#include <unistd.h>

namespace healthcenter {

QString tr(const char *s, const char *disambiguation, int n) { return QCoreApplication::translate("healthcenter", s, disambiguation, n); }

// ── Registry ─────────────────────────────────────────────────────────────────────────────────────────────

const QList<Feature> &features() {
    using S = Section;
    static const QList<Feature> f = {
        // Incidents: events, error families, timeline, notes and recurrences.
        {"HC01", QT_TRANSLATE_NOOP("healthcenter", "Event correlation"), S::Incidents, true, false},
        {"HC02", QT_TRANSLATE_NOOP("healthcenter", "Pre-crash records"), S::Incidents, false, false},
        {"HC03", QT_TRANSLATE_NOOP("healthcenter", "Recurring faults"), S::Incidents, true, false},
        {"HC07", QT_TRANSLATE_NOOP("healthcenter", "Error families"), S::Incidents, false, false},
        {"HC12", QT_TRANSLATE_NOOP("healthcenter", "GPU recovery timeline"), S::Incidents, false, false},
        {"HC46", QT_TRANSLATE_NOOP("healthcenter", "Unified incident view"), S::Incidents, true, false},
        // Diagnostics: coverage, correlation and verification.
        {"HC05", QT_TRANSLATE_NOOP("healthcenter", "Diagnostic coverage"), S::Diagnostics, true, false},
        {"HC52", QT_TRANSLATE_NOOP("healthcenter", "Monitoring status"), S::Diagnostics, false, false},
        {"HC06", QT_TRANSLATE_NOOP("healthcenter", "Fix verification"), S::Diagnostics, true, false},
        {"HC09", QT_TRANSLATE_NOOP("healthcenter", "Evidence strength"), S::Diagnostics, true, false},
        {"HC17", QT_TRANSLATE_NOOP("healthcenter", "Power management conflicts"), S::Diagnostics, false, false},
        {"HC19", QT_TRANSLATE_NOOP("healthcenter", "GPU driver component consistency"), S::Diagnostics, false, false},
        {"HC30", QT_TRANSLATE_NOOP("healthcenter", "Wayland and display diagnosis"), S::Diagnostics, false, false},
        {"HC31", QT_TRANSLATE_NOOP("healthcenter", "Vulkan environment audit"), S::Diagnostics, false, false},
        {"HC36", QT_TRANSLATE_NOOP("healthcenter", "Service health"), S::Diagnostics, false, false},
        {"HC38", QT_TRANSLATE_NOOP("healthcenter", "System clock diagnosis"), S::Diagnostics, false, false},
        // Hardware health: CPU, GPU, RAM, PCIe, SSD, battery and cooling.
        {"HC20", QT_TRANSLATE_NOOP("healthcenter", "Memory pressure timeline"), S::HardwareHealth, false, false},
        {"HC21", QT_TRANSLATE_NOOP("healthcenter", "OOM scope"), S::HardwareHealth, false, false},
        {"HC22", QT_TRANSLATE_NOOP("healthcenter", "Zram efficiency"), S::HardwareHealth, false, false},
        {"HC23", QT_TRANSLATE_NOOP("healthcenter", "Memory leak suspects"), S::HardwareHealth, false, false},
        {"HC24", QT_TRANSLATE_NOOP("healthcenter", "NVMe wear and error trends"), S::HardwareHealth, false, false},
        {"HC25", QT_TRANSLATE_NOOP("healthcenter", "Storage stalls"), S::HardwareHealth, false, false},
        {"HC26", QT_TRANSLATE_NOOP("healthcenter", "File system fill forecast"), S::HardwareHealth, false, false},
        {"HC27", QT_TRANSLATE_NOOP("healthcenter", "PCIe reliability history"), S::HardwareHealth, false, false},
        {"HC28", QT_TRANSLATE_NOOP("healthcenter", "Memory stability context"), S::HardwareHealth, false, false},
        {"HC16", QT_TRANSLATE_NOOP("healthcenter", "CPU effective frequency"), S::HardwareHealth, false, false},
        {"HC32", QT_TRANSLATE_NOOP("healthcenter", "USB disconnect analysis"), S::HardwareHealth, false, false},
        {"HC33", QT_TRANSLATE_NOOP("healthcenter", "IRQ and latency"), S::HardwareHealth, false, false},
        {"HC34", QT_TRANSLATE_NOOP("healthcenter", "Audio dropout analysis"), S::HardwareHealth, false, false},
        {"HC35", QT_TRANSLATE_NOOP("healthcenter", "Driver binding changes"), S::HardwareHealth, false, false},
        {"HC51", QT_TRANSLATE_NOOP("healthcenter", "Device identity history"), S::HardwareHealth, false, false},
        {"HC40", QT_TRANSLATE_NOOP("healthcenter", "Fan response"), S::HardwareHealth, false, false},
        {"HC44", QT_TRANSLATE_NOOP("healthcenter", "Sensor reliability"), S::HardwareHealth, false, false},
        {"HC42", QT_TRANSLATE_NOOP("healthcenter", "Battery capacity confidence"), S::HardwareHealth, false, false},
        // Power & sleep: limits, dGPU, adapter and sleep.
        {"HC10", QT_TRANSLATE_NOOP("healthcenter", "Effective power limits"), S::PowerSleep, false, false},
        {"HC11", QT_TRANSLATE_NOOP("healthcenter", "Throttling reasons"), S::PowerSleep, false, false},
        {"HC13", QT_TRANSLATE_NOOP("healthcenter", "Before / after sleep differences"), S::PowerSleep, false, false},
        {"HC14", QT_TRANSLATE_NOOP("healthcenter", "GPU power state residency"), S::PowerSleep, false, false},
        {"HC15", QT_TRANSLATE_NOOP("healthcenter", "Unexpected dGPU wake-ups"), S::PowerSleep, false, false},
        {"HC18", QT_TRANSLATE_NOOP("healthcenter", "Adapter stability"), S::PowerSleep, false, false},
        {"HC43", QT_TRANSLATE_NOOP("healthcenter", "Sleep drain comparison"), S::PowerSleep, true, false},
        // History: regressions, references and comparisons.
        {"HC04", QT_TRANSLATE_NOOP("healthcenter", "Last stable reference"), S::History, true, false},
        {"HC47", QT_TRANSLATE_NOOP("healthcenter", "What changed since the last check?"), S::History, false, false},
        {"HC29", QT_TRANSLATE_NOOP("healthcenter", "Kernel regression analysis"), S::History, true, false},
        {"HC37", QT_TRANSLATE_NOOP("healthcenter", "Firmware changes"), S::History, true, false},
        {"HC55", QT_TRANSLATE_NOOP("healthcenter", "Health history comparison"), S::History, true, false},
        {"HC39", QT_TRANSLATE_NOOP("healthcenter", "Passive cooling trend"), S::History, false, false},
        {"HC41", QT_TRANSLATE_NOOP("healthcenter", "Thermal resistance trend"), S::History, false, false},
        // Maintenance: backups, maintenance log and reminders.
        {"HC45", QT_TRANSLATE_NOOP("healthcenter", "Maintenance history"), S::Maintenance, false, false},
        {"HC53", QT_TRANSLATE_NOOP("healthcenter", "Verified backup status"), S::Maintenance, false, false},
    };
    return f;
}

QString sectionName(Section s) {
    switch (s) {
    case Section::Incidents: return tr("Incidents");
    case Section::Diagnostics: return tr("Diagnostics");
    case Section::HardwareHealth: return tr("Hardware Health");
    case Section::PowerSleep: return tr("Power & Sleep");
    case Section::History: return tr("History");
    case Section::Maintenance: return tr("Maintenance");
    }
    return {};
}

static const Feature *find(const QString &code) {
    for (const Feature &f : features()) if (QLatin1String(f.code) == code) return &f;
    return nullptr;
}

bool isFeature(const QString &code) { return find(code) != nullptr; }

QStringList opsFor(const QString &code) {
    QStringList ops;
    if (const Feature *f = find(code)) {
        if (f->needsBoots) ops << QStringLiteral("boots");
        if (f->needsEvidence) ops << QStringLiteral("diagnostics");
    }
    return ops;
}

// ── Stores ───────────────────────────────────────────────────────────────────────────────────────────────

QString storePath(const QString &name) {
    // Files other pages own keep their own place ($XDG_STATE_HOME/centurion).
    static const QHash<QString, QString> foreign = {{QStringLiteral("smart"), QStringLiteral("smart.json")},
                                                   {QStringLiteral("battery"), QStringLiteral("battery.json")},
                                                   {QStringLiteral("cooling"), QStringLiteral("cooling.json")},
                                                   {QStringLiteral("dgpu"), QStringLiteral("dgpu.json")},
                                                   {QStringLiteral("backup-verify"), QStringLiteral("backup-verify.json")}};
    if (foreign.contains(name)) return diagsrc::stateDir() + QLatin1Char('/') + foreign.value(name);
    return diagsrc::dataDir() + QStringLiteral("/hc-") + name + QStringLiteral(".json");
}

QJsonObject loadStore(const QString &name) { return diagsrc::loadJson(storePath(name), 8 << 20); }

QJsonObject loadStore(const QString &name, QString *state) {
    bool missing = false, valid = false;
    const QJsonObject o = diagsrc::loadJson(storePath(name), 8 << 20, &missing, &valid);
    if (state) *state = missing ? QStringLiteral("missing") : valid ? QStringLiteral("valid") : QStringLiteral("invalid");
    return o;
}

QString saveStore(const QString &name, const QJsonObject &o) {
    const QString path = storePath(name);
    bool missing = false, valid = false;
    diagsrc::loadJson(path, 8 << 20, &missing, &valid);
    if (!missing && !valid) return tr("The record %1 is unreadable; not overwriting it").arg(path);
    QDir().mkpath(QFileInfo(path).absolutePath());
    return diagsrc::saveJson(path, o);
}

void appendBounded(QJsonObject &store, const QString &key, const QJsonValue &sample, int max) {
    if (max <= 0) { store.insert(key, QJsonArray{}); return; }
    QJsonArray a = store.value(key).toArray();
    if (a.size() > max) {
        // Bound work on oversized imports without repeatedly shifting the array.
        QJsonArray tail;
        for (qsizetype i = a.size() - max + 1; i < a.size(); ++i) tail.append(a.at(i));
        a = std::move(tail);
    } else if (a.size() == max) a.removeFirst();
    a.append(sample);
    store.insert(key, a);
}

// ── Small readers ────────────────────────────────────────────────────────────────────────────────────────

QString rd(const QString &root, const QString &path, qint64 limit) { return diagsrc::read(root + path, limit); }

double num(const QString &root, const QString &path, bool *ok) {
    bool good = false;
    const double v = rd(root, path, 256).toDouble(&good);
    if (ok) *ok = good;
    return good ? v : std::nan("");
}

QStringList dirs(const QString &root, const QString &path, const QString &pattern) {
    return diagsrc::dir(root + path, {pattern}, 1024);
}

qint64 lineTime(const diagsrc::LogLine &l) {
    const QDateTime t = QDateTime::fromString(l.time, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    return t.isValid() ? t.toSecsSinceEpoch() : 0;
}

QString when(qint64 secs) { return diagsrc::when(secs); }

QString fmt(double v, int decimals) { return std::isfinite(v) ? QString::number(v, 'f', decimals) : QStringLiteral("—"); }

// ── Evidence (feature 9) ─────────────────────────────────────────────────────────────────────────────────

Evidence evidenceStrength(double coverage, int samples, qint64 gapSeconds, bool sameDevice, bool sameBoot) {
    Evidence e;
    QStringList basis;
    coverage = std::clamp(coverage, 0.0, 1.0);
    e.score += int(std::round(coverage * 30));
    basis << tr("records cover %1 % of the period").arg(qRound(coverage * 100));
    e.score += std::min(samples, 10) * 3;
    basis << tr("%n occurrence(s)", nullptr, samples);
    if (gapSeconds >= 0) {
        const int near = gapSeconds <= 5 ? 20 : gapSeconds <= 60 ? 14 : gapSeconds <= 600 ? 7 : 0;
        e.score += near;
        basis << tr("%1 apart").arg(diagsrc::duration(gapSeconds));
    }
    if (sameDevice) { e.score += 10; basis << tr("same device"); }
    if (sameBoot) { e.score += 10; basis << tr("same boot"); }
    e.score = std::clamp(e.score, 0, 100);
    e.grade = e.score >= 70 ? tr("Strong") : e.score >= 40 ? tr("Moderate") : tr("Weak");
    e.basis = basis.join(QStringLiteral(" · "));
    return e;
}

// ── Configuration (features 4, 6, 47) ──────────────────────────────────────────────────────────────────

QJsonObject configSnapshot(const QString &root) {
    QJsonObject c;
    auto put = [&c](const char *k, const QString &v) { if (!v.isEmpty()) c.insert(QLatin1String(k), v.left(200)); };
    put("kernel", rd(root, QStringLiteral("/proc/sys/kernel/osrelease"), 200));
    put("bios", rd(root, QStringLiteral("/sys/class/dmi/id/bios_version"), 200));
    put("nvidia", rd(root, QStringLiteral("/sys/module/nvidia/version"), 200));
    static const QRegularExpression mc(QStringLiteral(R"(^microcode\s*:\s*(\S+))"), QRegularExpression::MultilineOption);
    put("microcode", mc.match(rd(root, QStringLiteral("/proc/cpuinfo"), 64 * 1024)).captured(1));
    put("cmdline", diagnostictools::bootParameters(rd(root, QStringLiteral("/proc/cmdline"), 4096)));
    put("platform_profile", rd(root, QStringLiteral("/sys/firmware/acpi/platform_profile"), 100));
    put("governor", rd(root, QStringLiteral("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"), 100));
    put("epp", rd(root, QStringLiteral("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference"), 100));
    put("pstate", rd(root, QStringLiteral("/sys/devices/system/cpu/amd_pstate/status"), 100) + rd(root, QStringLiteral("/sys/devices/system/cpu/intel_pstate/status"), 100));
    put("nvidia_modeset", rd(root, QStringLiteral("/sys/module/nvidia_drm/parameters/modeset"), 20));
    put("boost", rd(root, QStringLiteral("/sys/devices/system/cpu/cpufreq/boost"), 20));
    put("mem_sleep", rd(root, QStringLiteral("/sys/power/mem_sleep"), 100));
    QStringList pci;
    for (const QString &d : dirs(root, QStringLiteral("/sys/bus/pci/devices"))) {
        const QString base = QStringLiteral("/sys/bus/pci/devices/") + d;
        const QString id = rd(root, base + QStringLiteral("/vendor"), 20).mid(2) + QLatin1Char(':') + rd(root, base + QStringLiteral("/device"), 20).mid(2);
        if (id.size() > 1) pci << id;
    }
    std::sort(pci.begin(), pci.end());
    if (!pci.isEmpty()) c.insert(QStringLiteral("pci"), QJsonArray::fromStringList(pci));
    return c;
}

static QString fieldName(const QString &k) {
    static const QHash<QString, const char *> names = {
        {"kernel", QT_TRANSLATE_NOOP("healthcenter", "Kernel")}, {"bios", QT_TRANSLATE_NOOP("healthcenter", "BIOS")},
        {"nvidia", QT_TRANSLATE_NOOP("healthcenter", "NVIDIA driver")}, {"microcode", QT_TRANSLATE_NOOP("healthcenter", "CPU microcode")},
        {"cmdline", QT_TRANSLATE_NOOP("healthcenter", "Boot parameters")}, {"platform_profile", QT_TRANSLATE_NOOP("healthcenter", "Platform profile")},
        {"governor", QT_TRANSLATE_NOOP("healthcenter", "CPU governor")}, {"epp", QT_TRANSLATE_NOOP("healthcenter", "Energy preference")},
        {"pstate", QT_TRANSLATE_NOOP("healthcenter", "CPU P-state driver")}, {"nvidia_modeset", QT_TRANSLATE_NOOP("healthcenter", "NVIDIA modeset")},
        {"boost", QT_TRANSLATE_NOOP("healthcenter", "CPU boost")}, {"mem_sleep", QT_TRANSLATE_NOOP("healthcenter", "Sleep mode")},
        {"pci", QT_TRANSLATE_NOOP("healthcenter", "PCI devices")}};
    const auto it = names.constFind(k);
    return it == names.cend() ? k : QCoreApplication::translate("healthcenter", *it);
}

QStringList configDiff(const QJsonObject &before, const QJsonObject &after) {
    QStringList out;
    QStringList keys = before.keys() + after.keys();
    keys.removeDuplicates();
    std::sort(keys.begin(), keys.end());
    for (const QString &k : keys) {
        if (k == QStringLiteral("t") || k == QStringLiteral("boot")) continue;
        const QJsonValue a = before.value(k), b = after.value(k);
        if (a.isArray() || b.isArray()) {
            QSet<QString> x, y;
            for (const QJsonValue &v : a.toArray()) x.insert(v.toString());
            for (const QJsonValue &v : b.toArray()) y.insert(v.toString());
            if (x == y) continue;
            QStringList added(QStringList(y.cbegin(), y.cend())), removed(QStringList(x.cbegin(), x.cend()));
            added.erase(std::remove_if(added.begin(), added.end(), [&x](const QString &s) { return x.contains(s); }), added.end());
            removed.erase(std::remove_if(removed.begin(), removed.end(), [&y](const QString &s) { return y.contains(s); }), removed.end());
            std::sort(added.begin(), added.end());
            std::sort(removed.begin(), removed.end());
            QStringList parts;
            if (!added.isEmpty()) parts << tr("added %1").arg(added.join(QStringLiteral(", ")));
            if (!removed.isEmpty()) parts << tr("removed %1").arg(removed.join(QStringLiteral(", ")));
            out << QStringLiteral("%1: %2").arg(fieldName(k), parts.join(QStringLiteral("; ")));
            continue;
        }
        if (a == b) continue;
        out << QStringLiteral("%1: %2 → %3").arg(fieldName(k), a.isUndefined() ? tr("(none)") : a.toVariant().toString(),
                                                  b.isUndefined() ? tr("(none)") : b.toVariant().toString());
    }
    return out;
}

QString markChecked() {
    QJsonObject c = configSnapshot();
    c.insert(QStringLiteral("t"), QDateTime::currentSecsSinceEpoch());
    c.insert(QStringLiteral("boot"), diagsrc::bootId());
    return saveStore(QStringLiteral("last-check"), c);
}

bool maybeSaveStableReference(const QList<diagsrc::LogLine> &events, double uptimeHours, double minHours) {
    if (uptimeHours < minHours) return false;
    const QString boot = diagsrc::bootId();
    for (const diagsrc::LogLine &l : events)
        if (sameBoot(l.boot, boot) && (l.level == QStringLiteral("error") || l.level == QStringLiteral("critical"))) return false;
    const QJsonObject old = loadStore(QStringLiteral("stable-reference"));
    if (old.value(QStringLiteral("boot")).toString() == boot) return false;  // this boot is already the reference
    QJsonObject c = configSnapshot();
    c.insert(QStringLiteral("t"), QDateTime::currentSecsSinceEpoch());
    c.insert(QStringLiteral("boot"), boot);
    c.insert(QStringLiteral("hours"), uptimeHours);
    return saveStore(QStringLiteral("stable-reference"), c).isEmpty();
}

QJsonObject verificationStamp(const QString &root) {
    QJsonObject c = configSnapshot(root);
    c.insert(QStringLiteral("t"), QDateTime::currentSecsSinceEpoch());
    c.insert(QStringLiteral("boot"), root.isEmpty() ? diagsrc::bootId() : rd(root, QStringLiteral("/proc/sys/kernel/random/boot_id"), 80));
    return c;
}

// ── Clusters (feature 1) ────────────────────────────────────────────────────────────────────────────────

QList<Cluster> clusters(const QList<diagsrc::LogLine> &lines, qint64 windowS) {
    QList<diagsrc::LogLine> sorted;
    for (const diagsrc::LogLine &l : lines) if (lineTime(l) > 0) sorted << l;
    std::stable_sort(sorted.begin(), sorted.end(), [](const diagsrc::LogLine &a, const diagsrc::LogLine &b) {
        const QString x = a.boot.left(8), y = b.boot.left(8);  // one boot in its 8-digit and its full form
        return x != y ? x < y : lineTime(a) < lineTime(b);
    });
    QList<Cluster> out;
    for (const diagsrc::LogLine &l : sorted) {
        const qint64 t = lineTime(l);
        if (out.isEmpty() || !sameBoot(out.last().boot, l.boot) || t - out.last().end > windowS) out << Cluster{l.boot, t, t, {}};
        out.last().end = t;
        out.last().lines << l;
    }
    std::sort(out.begin(), out.end(), [](const Cluster &a, const Cluster &b) { return a.start < b.start; });
    return out;
}

bool linearFit(const QList<QPair<double, double>> &points, double *slope, double *intercept) {
    if (points.size() < 3) return false;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (const auto &[x, y] : points) { sx += x; sy += y; sxx += x * x; sxy += x * y; }
    const double n = double(points.size());
    const double den = n * sxx - sx * sx;
    if (std::abs(den) < 1e-9) return false;
    *slope = (n * sxy - sx * sy) / den;
    *intercept = (sy - *slope * sx) / n;
    return std::isfinite(*slope) && std::isfinite(*intercept);
}

QJsonArray samplesBetween(const QJsonObject &ring, qint64 from, qint64 to) {
    QJsonArray out;
    for (const QJsonValue &v : ring.value(QStringLiteral("samples")).toArray()) {
        const qint64 t = v.toObject().value(QStringLiteral("t")).toInteger();
        if (t >= from && t <= to) out.append(v);
    }
    return out;
}

// ── Samplers ─────────────────────────────────────────────────────────────────────────────────────────────

// "name: value unit" (sep ':') or "name value" lines. /proc/vmstat has about 200 of them, so no line is copied.
static QHash<QString, double> keyValues(const QString &text, QChar sep = QLatin1Char(' ')) {
    QHash<QString, double> out;
    for (const QStringView part : QStringTokenizer(text, QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringView line = part.trimmed();
        const qsizetype cut = line.indexOf(sep);
        if (cut < 0) continue;
        const QStringView value = line.mid(cut + 1).trimmed();
        const qsizetype end = value.indexOf(QLatin1Char(' '));
        bool ok = false;
        const double v = value.left(end < 0 ? value.size() : end).toDouble(&ok);
        if (ok) out.insert(line.left(cut).trimmed().toString(), v);
    }
    return out;
}

static double psi(const QString &text, const char *kind, const char *field) {
    static const QRegularExpression re(QStringLiteral(R"((\w+)=([0-9.]+))"));
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (!line.startsWith(QLatin1String(kind))) continue;
        for (auto it = re.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            if (m.captured(1) == QLatin1String(field)) return m.captured(2).toDouble();
        }
    }
    return std::nan("");
}

QJsonObject pressureSample(const QString &root) {
    QJsonObject s;
    s.insert(QStringLiteral("t"), QDateTime::currentSecsSinceEpoch());
    s.insert(QStringLiteral("boot"), rd(root, QStringLiteral("/proc/sys/kernel/random/boot_id"), 80));
    auto put = [&s](const char *k, double v) { if (std::isfinite(v)) s.insert(QLatin1String(k), std::round(v * 100) / 100); };
    const QString cpu = rd(root, QStringLiteral("/proc/pressure/cpu"), 1024), mem = rd(root, QStringLiteral("/proc/pressure/memory"), 1024),
                  io = rd(root, QStringLiteral("/proc/pressure/io"), 1024);
    put("cpu_some", psi(cpu, "some", "avg10"));
    put("mem_some", psi(mem, "some", "avg10"));
    put("mem_full", psi(mem, "full", "avg10"));
    put("io_some", psi(io, "some", "avg10"));
    put("io_full", psi(io, "full", "avg10"));
    const auto mi = keyValues(rd(root, QStringLiteral("/proc/meminfo"), 16 * 1024), QLatin1Char(':'));
    if (mi.contains(QStringLiteral("MemAvailable"))) put("avail_kb", mi.value(QStringLiteral("MemAvailable")));
    if (mi.contains(QStringLiteral("MemTotal"))) put("total_kb", mi.value(QStringLiteral("MemTotal")));
    if (mi.contains(QStringLiteral("SwapTotal")) && mi.contains(QStringLiteral("SwapFree")))
        put("swap_used_kb", mi.value(QStringLiteral("SwapTotal")) - mi.value(QStringLiteral("SwapFree")));
    const auto vm = keyValues(rd(root, QStringLiteral("/proc/vmstat"), 64 * 1024));
    put("pgmajfault", vm.value(QStringLiteral("pgmajfault"), std::nan("")));
    const auto reclaim = [&vm](const QString &key) {
        const QString anon = key + QStringLiteral("_anon"), file = key + QStringLiteral("_file");
        if (vm.contains(anon) || vm.contains(file)) return vm.value(anon) + vm.value(file);
        double total = 0;
        bool found = false;
        for (const char *name : {"_kswapd", "_direct", "_khugepaged", "_proactive"}) {
            const QString k = key + QLatin1String(name);
            if (!vm.contains(k)) continue;
            total += vm.value(k);
            found = true;
        }
        return found ? total : std::nan("");
    };
    put("pgscan", reclaim(QStringLiteral("pgscan")));
    put("pgsteal", reclaim(QStringLiteral("pgsteal")));
    put("pswpin", vm.value(QStringLiteral("pswpin"), std::nan("")));
    put("pswpout", vm.value(QStringLiteral("pswpout"), std::nan("")));
    put("oom_kill", vm.value(QStringLiteral("oom_kill"), std::nan("")));
    // zram: mm_stat = orig_data_size compr_data_size mem_used_total mem_limit mem_used_max same_pages pages_compacted huge_pages
    double orig = 0, compr = 0, used = 0;
    bool zram = false;
    for (const QString &z : dirs(root, QStringLiteral("/sys/block"), QStringLiteral("zram*"))) {
        const QStringList f = rd(root, QStringLiteral("/sys/block/") + z + QStringLiteral("/mm_stat"), 512).simplified().split(QLatin1Char(' '));
        if (f.size() < 3) continue;
        zram = true;
        orig += f.at(0).toDouble(); compr += f.at(1).toDouble(); used += f.at(2).toDouble();
    }
    if (zram) { put("zram_orig", orig); put("zram_compr", compr); put("zram_used", used); }
    // Interrupt and softirq totals: the first number of each line summed over CPUs.
    double irq = 0;
    for (const QString &line : rd(root, QStringLiteral("/proc/stat"), 64 * 1024).split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("intr "))) irq = line.section(QLatin1Char(' '), 1, 1).toDouble();
        if (line.startsWith(QLatin1String("softirq "))) put("softirq", line.section(QLatin1Char(' '), 1, 1).toDouble());
        if (line.startsWith(QLatin1String("ctxt "))) put("ctxt", line.section(QLatin1Char(' '), 1, 1).toDouble());
    }
    if (irq > 0) put("irq", irq);
    return s;
}

QJsonArray processSample(const QString &root, int top) {
    struct P { qint64 pid; qint64 start; QString comm; qint64 rss; };
    QList<P> all;
    for (const QString &d : dirs(root, QStringLiteral("/proc"))) {
        bool ok = false;
        const qint64 pid = d.toLongLong(&ok);
        if (!ok) continue;
        const QString stat = rd(root, QStringLiteral("/proc/%1/stat").arg(pid), 2048);
        const qsizetype close = stat.lastIndexOf(QLatin1Char(')'));
        if (close < 0) continue;
        const QString comm = stat.mid(stat.indexOf(QLatin1Char('(')) + 1, close - stat.indexOf(QLatin1Char('(')) - 1);
        const QStringList rest = stat.mid(close + 2).split(QLatin1Char(' '));
        if (rest.size() < 22) continue;
        // Field 22 (starttime) is the 20th after the state field: with the PID it tells reused PIDs apart.
        const qint64 start = rest.at(19).toLongLong();
        const qint64 rssPages = rest.at(21).toLongLong();
        if (rssPages <= 0) continue;
        static const qint64 pageKiB = std::max<qint64>(1, ::sysconf(_SC_PAGESIZE) / 1024);
        all << P{pid, start, comm, rssPages * pageKiB};
    }
    std::sort(all.begin(), all.end(), [](const P &a, const P &b) { return a.rss > b.rss; });
    QJsonArray out;
    for (int i = 0; i < std::min<int>(top, int(all.size())); ++i)
        out.append(QJsonObject{{"pid", all[i].pid}, {"start", all[i].start}, {"comm", all[i].comm.left(32)}, {"rss_kb", all[i].rss}});
    return out;
}

static QSettings guiSettings() {
    return QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"), QSettings::IniFormat);
}
static const QString COLLECT_KEY = QStringLiteral("health/collect_in_background");

bool collectInBackground() { return guiSettings().value(COLLECT_KEY, true).toBool(); }

bool setCollectInBackground(bool on) {
    QSettings st = guiSettings();
    st.setValue(COLLECT_KEY, on);
    st.sync();
    return st.status() == QSettings::NoError;
}

QStringList deleteCollected() {
    QStringList stayed;
    for (const char *name : {"rss-history", "power-limits", "audio-errors"}) {
        const QString path = storePath(QString::fromLatin1(name));
        if (!QFileInfo::exists(path)) continue;
        QLockFile lock(path + QStringLiteral(".lock"));  // a sampler that has read the old record must not write it back
        if (!lock.tryLock(3000) || !QFile::remove(path)) stayed << path;
    }
    return stayed;
}

bool sampleProcesses(const QString &boot, qint64 now, const QString &root) {
    if (boot.isEmpty()) return false;
    const QString name = QStringLiteral("rss-history");
    const QString path = storePath(name);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    // The Centurion window and the session collector both write this record: one writer at a time, and a
    // sample the other one saved less than PROCESS_SAMPLE_SPACING_S ago is enough.
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock()) return false;
    QJsonObject store = loadStore(name);
    const QJsonArray samples = store.value(QStringLiteral("samples")).toArray();
    if (!samples.isEmpty()) {
        const QJsonObject last = samples.last().toObject();
        const qint64 age = now - last.value(QStringLiteral("t")).toInteger();
        if (last.value(QStringLiteral("boot")).toString() == boot.left(8) && age >= 0 && age < PROCESS_SAMPLE_SPACING_S) return false;
    }
    appendBounded(store, QStringLiteral("samples"), QJsonObject{{"t", now}, {"boot", boot.left(8)}, {"procs", processSample(root, 20)}}, 144);
    store.insert(QStringLiteral("schema"), 1);
    return saveStore(name, store).isEmpty();
}

QJsonArray fsSample(const QString &root) {
    static const QSet<QString> local = {"ext2", "ext3", "ext4", "btrfs", "xfs", "f2fs", "vfat", "exfat", "ntfs3", "ntfs", "bcachefs", "zfs", "jfs", "reiserfs", "nilfs2"};
    QJsonArray out;
    QSet<QString> seen;
    for (const QString &line : rd(root, QStringLiteral("/proc/self/mounts"), 256 * 1024).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList f = line.split(QLatin1Char(' '));
        if (f.size() < 3 || !local.contains(f.at(2)) || seen.contains(f.at(0))) continue;  // one row per device (bind mounts, subvolumes)
        seen.insert(f.at(0));
        QString mount = f.at(1);
        mount.replace(QStringLiteral("\\040"), QStringLiteral(" "));
        struct statvfs st{};
        if (::statvfs(QFile::encodeName(root + mount).constData(), &st) != 0 || st.f_blocks == 0) continue;
        const double size = double(st.f_blocks) * st.f_frsize, avail = double(st.f_bavail) * st.f_frsize;
        QJsonObject o{{"mount", mount}, {"type", f.at(2)}, {"size", size}, {"used", size - avail}};
        if (st.f_files > 0) { o.insert(QStringLiteral("inodes"), double(st.f_files)); o.insert(QStringLiteral("iused"), double(st.f_files - st.f_favail)); }
        out.append(o);
    }
    return out;
}

QJsonArray driverBindings(const QString &root) {
    QJsonArray out;
    for (const QString &d : dirs(root, QStringLiteral("/sys/bus/pci/devices"))) {
        const QString base = QStringLiteral("/sys/bus/pci/devices/") + d;
        const QString driver = QFileInfo(root + base + QStringLiteral("/driver")).symLinkTarget().section(QLatin1Char('/'), -1);
        out.append(QJsonObject{{"bus", "pci"}, {"addr", d},
                               {"id", rd(root, base + QStringLiteral("/vendor"), 20).mid(2) + QLatin1Char(':') + rd(root, base + QStringLiteral("/device"), 20).mid(2)},
                               {"sub", rd(root, base + QStringLiteral("/subsystem_vendor"), 20).mid(2) + QLatin1Char(':') + rd(root, base + QStringLiteral("/subsystem_device"), 20).mid(2)},
                               {"cls", rd(root, base + QStringLiteral("/class"), 20)}, {"driver", driver}});
    }
    for (const QString &d : dirs(root, QStringLiteral("/sys/bus/usb/devices"))) {
        if (d.contains(QLatin1Char(':'))) continue;  // interfaces carry the drivers; the device row names the product
        const QString base = QStringLiteral("/sys/bus/usb/devices/") + d;
        const QString id = rd(root, base + QStringLiteral("/idVendor"), 20) + QLatin1Char(':') + rd(root, base + QStringLiteral("/idProduct"), 20);
        if (id.size() < 3) continue;
        QStringList drivers;
        for (const QString &i : dirs(root, QStringLiteral("/sys/bus/usb/devices"), d + QStringLiteral(":*"))) {
            const QString drv = QFileInfo(root + QStringLiteral("/sys/bus/usb/devices/") + i + QStringLiteral("/driver")).symLinkTarget().section(QLatin1Char('/'), -1);
            if (!drv.isEmpty() && !drivers.contains(drv)) drivers << drv;
        }
        out.append(QJsonObject{{"bus", "usb"}, {"addr", d}, {"id", id}, {"cls", rd(root, base + QStringLiteral("/product"), 100)},
                               {"driver", drivers.join(QLatin1Char(','))}});
    }
    return out;
}

bool sampleFilesystems(qint64 now, const QString &root) {
    QJsonObject fs = loadStore(QStringLiteral("fs-usage"));
    const auto samples = fs.value(QStringLiteral("samples")).toArray();
    const auto last = samples.isEmpty() ? QJsonObject{} : samples.last().toObject();
    const auto t = last.value(QStringLiteral("t")).toInteger();
    if (t > 0 && t <= now && now - t < 6 * 3600 - 60 && !last.value(QStringLiteral("fs")).toArray().isEmpty()) return false;
    const auto devices = fsSample(root);
    if (devices.isEmpty()) return false;
    appendBounded(fs, QStringLiteral("samples"), QJsonObject{{"t", now}, {"fs", devices}}, 240);
    fs.insert(QStringLiteral("schema"), 1);
    return saveStore(QStringLiteral("fs-usage"), fs).isEmpty();
}

bool sampleAer(const QString &boot, qint64 now, const QString &root) {
    const QJsonObject aer = aerCounts(root);
    if (boot.isEmpty() || aer.isEmpty()) return false;
    QJsonObject store = loadStore(QStringLiteral("aer-history"));
    QJsonObject boots = store.value(QStringLiteral("boots")).toObject();
    const double up = rd(root, QStringLiteral("/proc/uptime"), 100).section(QLatin1Char(' '), 0, 0).toDouble() / 3600;
    boots.insert(boot, QJsonObject{{"t", now}, {"up", up}, {"devices", aer}});
    if (boots.size() > 30) {
        // Bound work even on oversized histories. Keep the current boot
        // independently of clock changes or bogus future timestamps.
        QList<QPair<qint64, QString>> previous;
        for (auto it = boots.constBegin(); it != boots.constEnd(); ++it) {
            if (it.key() == boot) continue;
            const auto at = it.value().toObject().value(QStringLiteral("t")).toInteger();
            if (at > 0 && at <= now) previous.append(qMakePair(at, it.key()));
        }
        const auto keep = std::min<qsizetype>(29, previous.size());
        std::partial_sort(previous.begin(), previous.begin() + keep, previous.end(), std::greater<>());
        QJsonObject newest{{boot, boots.value(boot)}};
        for (qsizetype i = 0; i < keep; ++i) {
            const auto &key = previous.at(i).second;
            newest.insert(key, boots.value(key));
        }
        boots = std::move(newest);
    }
    store.insert(QStringLiteral("boots"), boots);
    store.insert(QStringLiteral("schema"), 1);
    return saveStore(QStringLiteral("aer-history"), store).isEmpty();
}

bool sampleDriverBindings(const QString &boot, qint64 now, const QString &root) {
    if (boot.isEmpty()) return false;
    QJsonObject store = loadStore(QStringLiteral("driver-bindings"));
    const auto saved = store.value(QStringLiteral("boots")).toArray();
    QJsonArray boots;
    for (qsizetype i = saved.size(); i > 0 && boots.size() < 19; --i) {
        const auto row = saved.at(i - 1);
        if (row.toObject().value(QStringLiteral("boot")).toString() != boot) boots.prepend(row);
    }
    boots.append(QJsonObject{{"boot", boot}, {"t", now}, {"devices", driverBindings(root)}});
    store.insert(QStringLiteral("boots"), boots);
    store.insert(QStringLiteral("schema"), 1);
    return saveStore(QStringLiteral("driver-bindings"), store).isEmpty();
}

bool hwmonSafe(const QString &root, const QString &base) {
    const QString name = rd(root, base + QStringLiteral("/name"), 40);
    const QString device = base + QStringLiteral("/device");
    const bool gpu = name == QStringLiteral("amdgpu") || name == QStringLiteral("nouveau") || name == QStringLiteral("nvidia")
        || rd(root, device + QStringLiteral("/class"), 20).startsWith(QStringLiteral("0x03"));
    return !gpu || rd(root, device + QStringLiteral("/power/runtime_status"), 40) == QStringLiteral("active");
}

QJsonObject powerLimitsSample(const QString &root) {
    QJsonObject s;
    s.insert(QStringLiteral("t"), QDateTime::currentSecsSinceEpoch());
    s.insert(QStringLiteral("profile"), rd(root, QStringLiteral("/sys/firmware/acpi/platform_profile"), 100));
    // Firmware targets (Lenovo / ASUS / Dell firmware-attributes: ppt_pl1_spl, ppt_pl2_sppt …).
    QJsonObject fw;
    for (const QString &dev : dirs(root, QStringLiteral("/sys/class/firmware-attributes"))) {
        const QString base = QStringLiteral("/sys/class/firmware-attributes/") + dev + QStringLiteral("/attributes");
        for (const QString &a : dirs(root, base)) {
            const QString lower = a.toLower();
            if (!(lower.contains(QLatin1String("ppt")) || lower.contains(QLatin1String("tgp")) || lower.contains(QLatin1String("pl1"))
                  || lower.contains(QLatin1String("pl2")) || lower.contains(QLatin1String("power_limit")) || lower.contains(QLatin1String("nv_dynamic")))) continue;
            const QString v = rd(root, base + QLatin1Char('/') + a + QStringLiteral("/current_value"), 64);
            if (!v.isEmpty()) fw.insert(a, v);
        }
    }
    if (!fw.isEmpty()) s.insert(QStringLiteral("firmware"), fw);
    // Driver-reported CPU limits: RAPL constraints (Intel, some AMD) in µW.
    QJsonObject rapl;
    for (const QString &z : dirs(root, QStringLiteral("/sys/class/powercap"), QStringLiteral("intel-rapl:*"))) {
        if (z.count(QLatin1Char(':')) != 1) continue;  // package domains only
        const QString base = QStringLiteral("/sys/class/powercap/") + z;
        for (int i = 0; i < 4; ++i) {
            bool ok = false;
            const double uw = num(root, base + QStringLiteral("/constraint_%1_power_limit_uw").arg(i), &ok);
            if (!ok) continue;
            const QString name = rd(root, base + QStringLiteral("/constraint_%1_name").arg(i), 40);
            rapl.insert(z + QLatin1Char('/') + (name.isEmpty() ? QString::number(i) : name), std::round(uw / 1e5) / 10);
        }
    }
    if (!rapl.isEmpty()) s.insert(QStringLiteral("rapl_w"), rapl);
    // GPU: only from sysfs that does not wake the device (hwmon power cap of amdgpu; NVIDIA only while active).
    QJsonObject gpu;
    for (const QString &h : dirs(root, QStringLiteral("/sys/class/hwmon"))) {
        const QString base = QStringLiteral("/sys/class/hwmon/") + h;
        if (rd(root, base + QStringLiteral("/name"), 40) != QStringLiteral("amdgpu") || !hwmonSafe(root, base)) continue;
        bool ok = false;
        const double cap = num(root, base + QStringLiteral("/power1_cap"), &ok);
        if (ok) gpu.insert(QStringLiteral("amdgpu_cap_w"), std::round(cap / 1e5) / 10);
    }
    if (!gpu.isEmpty()) s.insert(QStringLiteral("gpu"), gpu);
    s.insert(QStringLiteral("max_mhz"), num(root, QStringLiteral("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq")) / 1000);
    s.insert(QStringLiteral("hw_max_mhz"), num(root, QStringLiteral("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq")) / 1000);
    for (const QString &k : {QStringLiteral("max_mhz"), QStringLiteral("hw_max_mhz")})
        if (!std::isfinite(s.value(k).toDouble())) s.remove(k);
    return s;
}

bool samplePowerLimits(const QString &boot, qint64 now, const QString &root) {
    const QString name = QStringLiteral("power-limits");
    const QString path = storePath(name);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    // The Centurion window and the session collector both write this record: one writer at a time.
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock()) return false;
    QJsonObject limits = loadStore(name);
    QJsonObject sample = powerLimitsSample(root);
    sample.remove(QStringLiteral("t"));
    const QJsonObject last = limits.value(QStringLiteral("last")).toObject();
    if (!last.isEmpty() && last != sample) {
        const QStringList diff = limitsDiff(last, sample);
        if (!diff.isEmpty())
            appendBounded(limits, QStringLiteral("changes"), QJsonObject{{"t", now}, {"boot", boot}, {"what", diff.join(QStringLiteral("; ")).left(400)}}, 200);
    }
    if (last == sample && limits.value(QStringLiteral("schema")).toInt() == 1) return false;
    limits.insert(QStringLiteral("last"), sample);
    limits.insert(QStringLiteral("schema"), 1);
    return saveStore(name, limits).isEmpty();
}

QJsonObject sleepSide(const QString &root) {
    QJsonObject s;
    s.insert(QStringLiteral("t"), QDateTime::currentSecsSinceEpoch());
    QJsonObject pci;
    for (const QString &d : dirs(root, QStringLiteral("/sys/bus/pci/devices"))) {
        const QString base = QStringLiteral("/sys/bus/pci/devices/") + d;
        QJsonObject o;
        o.insert(QStringLiteral("driver"), QFileInfo(root + base + QStringLiteral("/driver")).symLinkTarget().section(QLatin1Char('/'), -1));
        o.insert(QStringLiteral("rpm"), rd(root, base + QStringLiteral("/power/runtime_status"), 40));
        // Link speed and width are read only for awake devices: the reads are cheap but must not wake one.
        if (o.value(QStringLiteral("rpm")).toString() == QStringLiteral("active")) {
            const QString speed = rd(root, base + QStringLiteral("/current_link_speed"), 40), width = rd(root, base + QStringLiteral("/current_link_width"), 10);
            if (!speed.isEmpty()) o.insert(QStringLiteral("link"), speed + QStringLiteral(" x") + width);
        }
        o.insert(QStringLiteral("id"), rd(root, base + QStringLiteral("/vendor"), 20).mid(2) + QLatin1Char(':') + rd(root, base + QStringLiteral("/device"), 20).mid(2));
        pci.insert(d, o);
    }
    s.insert(QStringLiteral("pci"), pci);
    s.insert(QStringLiteral("limits"), powerLimitsSample(root));
    QJsonObject temps;
    for (const QString &h : dirs(root, QStringLiteral("/sys/class/hwmon"))) {
        const QString base = QStringLiteral("/sys/class/hwmon/") + h;
        const QString name = rd(root, base + QStringLiteral("/name"), 40);
        if (name.isEmpty() || !hwmonSafe(root, base)) continue;
        bool ok = false;
        const double t = num(root, base + QStringLiteral("/temp1_input"), &ok);
        if (ok) temps.insert(name + QLatin1Char('/') + h, t / 1000);
    }
    s.insert(QStringLiteral("temps"), temps);
    return s;
}

// ── Thermal trend (features 39, 41) ────────────────────────────────────────────────────────────────────

void foldThermal(QJsonObject &trend, const QJsonArray &samples) {
    // Per day and 5-W CPU package bin: count, sum of CPU °C, sum of °C per W (only above 10 W, where it means
    // something), max fan rpm. A sample is folded once: the newest folded time is kept.
    qint64 last = trend.value(QStringLiteral("last")).toInteger();
    QJsonObject days = trend.value(QStringLiteral("days")).toObject();
    for (const QJsonValue &v : samples) {
        const QJsonObject s = v.toObject();
        const qint64 t = s.value(QStringLiteral("t")).toInteger();
        if (t <= last) continue;
        last = t;
        const double w = s.value(QStringLiteral("pkg_w")).toDouble(-1), c = s.value(QStringLiteral("cpu_c")).toDouble(-300);
        if (w < 0 || c < -50 || c > 130) continue;
        const QString day = QDateTime::fromSecsSinceEpoch(t).date().toString(Qt::ISODate);
        const QString bin = QString::number(int(w / 5) * 5);
        QJsonObject d = days.value(day).toObject();
        QJsonObject b = d.value(bin).toObject();
        b.insert(QStringLiteral("n"), b.value(QStringLiteral("n")).toInt() + 1);
        b.insert(QStringLiteral("c"), b.value(QStringLiteral("c")).toDouble() + c);
        if (w >= 10) {
            b.insert(QStringLiteral("r"), b.value(QStringLiteral("r")).toDouble() + c / w);
            b.insert(QStringLiteral("rn"), b.value(QStringLiteral("rn")).toInt() + 1);
        }
        const QJsonValue ambient = s.value(QStringLiteral("ambient_c"));
        if (ambient.isDouble() && ambient.toDouble() >= 0 && ambient.toDouble() <= 55 && c > ambient.toDouble()) {
            const double above = c - ambient.toDouble();
            b.insert(QStringLiteral("an"), b.value(QStringLiteral("an")).toInt() + 1);
            b.insert(QStringLiteral("a"), b.value(QStringLiteral("a")).toDouble() + above);
            if (w >= 10) {
                b.insert(QStringLiteral("arn"), b.value(QStringLiteral("arn")).toInt() + 1);
                b.insert(QStringLiteral("ar"), b.value(QStringLiteral("ar")).toDouble() + above / w);
            }
        }
        int fan = 0;
        for (const QJsonValue &f : s.value(QStringLiteral("fan")).toArray()) fan = std::max(fan, f.toInt());
        if (fan > b.value(QStringLiteral("fan")).toInt()) b.insert(QStringLiteral("fan"), fan);
        d.insert(bin, b);
        days.insert(day, d);
    }
    // Bounded: 400 days.
    QStringList keys = days.keys();
    std::sort(keys.begin(), keys.end());
    while (keys.size() > 400) days.remove(keys.takeFirst());
    trend.insert(QStringLiteral("days"), days);
    trend.insert(QStringLiteral("last"), last);
}

// ── Alerts (feature 49) ─────────────────────────────────────────────────────────────────────────────────

bool alertDue(AlertState &state, const QString &family, int severity, qint64 now, qint64 windowS) {
    const bool inWindow = state.lastShown > 0 && now - state.lastShown < windowS;
    if (inWindow && severity <= state.severity) {
        ++state.suppressed;
        return false;
    }
    state.lastShown = now;
    state.severity = inWindow ? std::max(state.severity, severity) : severity;
    state.family = family;
    state.suppressed = 0;
    return true;
}

// ── Incident snapshots (feature 2) ─────────────────────────────────────────────────────────────────────

QString captureIncidentSnapshot(const QJsonObject &event, const QString &bootId) {
    const QString boot = QString::fromStdString(diagnostichistory::fullBoot(bootId.toStdString()));
    if (boot.isEmpty()) return tr("No boot identity");
    const QJsonObject ring = flightrec::parseRing(diagsrc::readRecord(QStringLiteral("/var/lib/centurion/flight.ring"), flightrec::RING_BYTES).value_or(QByteArray{}));
    if (ring.value(QStringLiteral("boot")).toString() != boot) return tr("The flight recorder has no samples of this boot");
    const qint64 t = event.value(QStringLiteral("wall_ms")).toInteger() / 1000;
    if (t <= 0) return tr("The event has no wall-clock time");
    QJsonArray before = samplesBetween(ring, t - 300, t + 120);
    if (before.isEmpty()) return tr("No flight samples around the event");
    // Several captures run at once on the thread pool: one read-modify-write at a time.
    static QMutex mutex;
    const QMutexLocker lock(&mutex);
    QJsonObject store = loadStore(QStringLiteral("incident-snapshots"));
    QJsonArray items = store.value(QStringLiteral("items")).toArray();
    const QString key = boot + QLatin1Char('/') + QString::number(event.value(QStringLiteral("seq")).toInteger());
    // A second capture of the same event (after it, with more samples) replaces the first.
    for (qsizetype i = 0; i < items.size(); ++i)
        if (items.at(i).toObject().value(QStringLiteral("key")).toString() == key) { items.removeAt(i); break; }
    items.append(QJsonObject{{"key", key}, {"t", t}, {"kind", event.value(QStringLiteral("kind"))}, {"level", event.value(QStringLiteral("level"))},
                             {"title", event.value(QStringLiteral("title")).toString().left(200)}, {"interval", ring.value(QStringLiteral("interval"))},
                             {"samples", before}, {"captured", QDateTime::currentSecsSinceEpoch()}});
    while (items.size() > 40) items.removeFirst();
    store.insert(QStringLiteral("schema"), 1);
    store.insert(QStringLiteral("items"), items);
    return saveStore(QStringLiteral("incident-snapshots"), store);
}

// ── Maintenance (45) and presets (54) ──────────────────────────────────────────────────────────────────

QStringList maintenanceKinds() { return {QStringLiteral("fans"), QStringLiteral("paste"), QStringLiteral("battery"), QStringLiteral("ssd"), QStringLiteral("other")}; }

QString addMaintenance(const QString &kind, const QString &date, const QString &note) {
    if (!maintenanceKinds().contains(kind)) return tr("Unknown maintenance kind");
    if (!QDate::fromString(date, Qt::ISODate).isValid()) return tr("Invalid date");
    if (note.size() > 500) return tr("Note too long");
    QJsonObject store = loadStore(QStringLiteral("maintenance"));
    appendBounded(store, QStringLiteral("items"), QJsonObject{{"kind", kind}, {"date", date}, {"note", note}}, 200);
    store.insert(QStringLiteral("schema"), 1);
    return saveStore(QStringLiteral("maintenance"), store);
}

QStringList presetCandidates() {
    QStringList out{QStringLiteral("H01"), QStringLiteral("H02"), QStringLiteral("H04"), QStringLiteral("H05"), QStringLiteral("H10"),
                    QStringLiteral("H12"), QStringLiteral("H15"), QStringLiteral("H19"), QStringLiteral("H20"), QStringLiteral("H21"),
                    QStringLiteral("H22"), QStringLiteral("H23"), QStringLiteral("H24")};
    for (const Feature &f : features()) out << QLatin1String(f.code);
    return out;
}

QList<Preset> presets() {
    QList<Preset> out;
    const QJsonObject store = loadStore(QStringLiteral("presets"));
    for (const QJsonValue &v : store.value(QStringLiteral("items")).toArray()) {
        const QJsonObject o = v.toObject();
        Preset p{o.value(QStringLiteral("name")).toString(), {}};
        for (const QJsonValue &c : o.value(QStringLiteral("codes")).toArray())
            if (presetCandidates().contains(c.toString())) p.codes << c.toString();
        if (!p.name.isEmpty() && !p.codes.isEmpty()) out << p;
    }
    return out;
}

QString savePreset(const Preset &p) {
    const QString name = p.name.simplified();
    if (name.isEmpty() || name.size() > 60) return tr("Give the preset a name (at most 60 characters)");
    QStringList codes;
    for (const QString &c : p.codes) if (presetCandidates().contains(c) && !codes.contains(c)) codes << c;
    if (codes.isEmpty()) return tr("Choose at least one check");
    if (codes.size() > 12) return tr("A preset holds at most 12 checks");
    QJsonObject store = loadStore(QStringLiteral("presets"));
    QJsonArray items;
    for (const QJsonValue &v : store.value(QStringLiteral("items")).toArray())
        if (v.toObject().value(QStringLiteral("name")).toString() != name) items.append(v);
    if (items.size() >= 20) return tr("At most 20 presets");
    items.append(QJsonObject{{"name", name}, {"codes", QJsonArray::fromStringList(codes)}});
    store.insert(QStringLiteral("schema"), 1);
    store.insert(QStringLiteral("items"), items);
    return saveStore(QStringLiteral("presets"), store);
}

QString deletePreset(const QString &name) {
    QJsonObject store = loadStore(QStringLiteral("presets"));
    QJsonArray items;
    for (const QJsonValue &v : store.value(QStringLiteral("items")).toArray())
        if (v.toObject().value(QStringLiteral("name")).toString() != name) items.append(v);
    store.insert(QStringLiteral("items"), items);
    return saveStore(QStringLiteral("presets"), store);
}

// ── Sources ──────────────────────────────────────────────────────────────────────────────────────────────

static const QString pressureRingPath = QStringLiteral("/var/lib/centurion/health-pressure.ring");
static const QString filesystemsPath = QStringLiteral("/var/lib/centurion/health-filesystems.json");

static bool recentFile(const QString &path, qint64 now, qint64 limit) {
    const QDateTime modified = QFileInfo(path).lastModified();
    const qint64 age = now - modified.toSecsSinceEpoch();
    return modified.isValid() && age >= 0 && age <= limit;
}

static constexpr qsizetype pressureSlot = 512, pressureSlots = 2160;

// The sampler and full reports must accept exactly the same records.
static QJsonObject pressureRow(const QByteArray &contents, qsizetype index, const QString &boot, qint64 now, qint64 ageLimit) {
    const auto row = QByteArray::fromRawData(contents.constData() + index * pressureSlot, pressureSlot);
    if (row.back() != '\n') return {};
    auto sample = QJsonDocument::fromJson(row).object();
    const qint64 seq = sample.take(QStringLiteral("seq")).toInteger(-1);
    const qint64 time = sample.value(QStringLiteral("t")).toInteger();
    if (seq < 0 || seq % pressureSlots != index || time <= 0 || now < time || now - time > ageLimit
        || sample.value(QStringLiteral("boot")).toString() != boot) return {};
    return sample;
}

QMap<qint64, QJsonObject> pressureRows(const QByteArray &contents, const QString &boot, qint64 now) {
    QMap<qint64, QJsonObject> samples;
    if (boot.isEmpty()) return samples;
    const auto count = std::min(pressureSlots, contents.size() / pressureSlot);
    for (qsizetype i = 0; i < count; ++i) {
        const auto sample = pressureRow(contents, i, boot, now, 6 * 3600);
        if (!sample.isEmpty()) samples.insert(sample.value(QStringLiteral("t")).toInteger(), sample);
    }
    return samples;
}

bool pressureFresh(const QByteArray &contents, const QString &boot, qint64 now) {
    if (contents.size() < pressureSlot || boot.isEmpty()) return false;
    // This hint only changes the search order. Never reuse a previous verdict.
    // Normally the writer has advanced one slot since the last ten-second tick.
    static std::atomic<qsizetype> hint{0};
    const auto count = std::min(pressureSlots, contents.size() / pressureSlot);
    const auto start = hint.load(std::memory_order_relaxed) % count;
    // Check the preceding slot second if this tick beat the producer.
    for (qsizetype n = 0; n < count; ++n) {
        const auto offset = n == 0 ? 0 : (n == 1 ? count - 1 : n - 1);
        const auto i = (start + offset) % count;
        if (!pressureRow(contents, i, boot, now, 30).isEmpty()) {
            hint.store((i + 1) % count, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool systemPressureFresh(qint64 now) {
    if (!recentFile(pressureRingPath, now, 30)) return false;
    const auto contents = diagsrc::readRecord(pressureRingPath, pressureSlot * pressureSlots);
    return contents && pressureFresh(*contents, diagsrc::bootId(), now);
}

bool systemFilesystemsFresh(qint64 now) {
    constexpr qint64 limit = 6 * 3600 + 300;
    if (!recentFile(filesystemsPath, now, limit)) return false;
    const auto rows = diagsrc::loadJson(filesystemsPath, 4 << 20).value(QStringLiteral("samples")).toArray();
    for (qsizetype i = rows.size(); i > 0; --i) {
        const auto row = rows.at(i - 1).toObject();
        const auto t = row.value(QStringLiteral("t")).toInteger();
        if (t > 0 && t <= now && now - t <= limit && !row.value(QStringLiteral("fs")).toArray().isEmpty()) return true;
    }
    return false;
}

static QJsonObject systemPressure(const QString &boot, qint64 now, const QJsonObject &local) {
    if (boot.isEmpty()) return local;
    const auto contents = diagsrc::readRecord(pressureRingPath, 512 * 2160);
    if (!contents) return local;
    QMap<qint64, QJsonObject> samples = pressureRows(*contents, boot, now);
    if (samples.isEmpty()) return local;
    const auto lastSystem = samples.lastKey();
    const auto session = local.value(QStringLiteral("samples")).toArray();
    for (const QJsonValue &v : session) {
        const QJsonObject sample = v.toObject();
        const qint64 t = sample.value(QStringLiteral("t")).toInteger();
        if (t > lastSystem && t <= now && sample.value(QStringLiteral("boot")).toString() == boot)
            samples.insert(t, sample);
    }
    QJsonArray chronology;
    for (const auto &sample : samples) chronology.append(sample);
    return QJsonObject{{"schema", 1}, {"system", true}, {"samples", chronology}};
}

static QJsonObject combinedFileHistory(const QJsonObject &local) {
    const auto system = diagsrc::loadJson(filesystemsPath, 4 << 20).value(QStringLiteral("samples")).toArray();
    if (system.isEmpty()) return local;
    QMap<qint64, QJsonObject> samples;
    for (const auto &v : system) {
        const QJsonObject sample = v.toObject();
        const qint64 t = sample.value(QStringLiteral("t")).toInteger();
        if (t > 0) samples.insert(t, sample);
    }
    for (const auto &v : local.value(QStringLiteral("samples")).toArray()) {
        const QJsonObject sample = v.toObject();
        const qint64 t = sample.value(QStringLiteral("t")).toInteger();
        if (t > 0) samples.insert(t, sample);
    }
    QJsonArray chronology;
    const auto values = samples.values();
    for (const auto &sample : values.mid(std::max<qsizetype>(0, values.size() - 480))) chronology.append(sample);
    return QJsonObject{{"schema", 1}, {"samples", chronology}};
}

Sources commonSourcesFromSystem(const QHash<QString, QJsonObject> &fetched) {
    Sources s;
    s.now = QDateTime::currentSecsSinceEpoch();
    s.currentBoot = diagsrc::bootId();
    s.events = diagsrc::savedEvents();
    s.kernel = diagsrc::savedKernel();
    if (fetched.contains(QStringLiteral("boots"))) {
        s.boots = fetched.value(QStringLiteral("boots")).value(QStringLiteral("boots")).toArray();
        s.bootsFetched = true;
    }
    s.evidence = fetched.value(QStringLiteral("diagnostics"));
    s.flight = flightrec::parseRing(diagsrc::readRecord(QStringLiteral("/var/lib/centurion/flight.ring"), flightrec::RING_BYTES).value_or(QByteArray{}));
    s.flightPrev = flightrec::parseRing(diagsrc::readRecord(QStringLiteral("/var/lib/centurion/flight-prev.ring"), flightrec::RING_BYTES).value_or(QByteArray{}));
    s.sleeps = advanceddiagnostics::sleepInputsFromSystem().sleeps;
    for (const char *name : {"incident-snapshots", "stable-reference", "last-check", "pressure-ring", "rss-history", "fs-usage", "thermal-trend",
                             "power-limits", "aer-history", "driver-bindings", "sleep-diffs", "maintenance", "smart", "battery", "cooling", "dgpu",
                             "backup-verify"}) {
        QString state;
        s.stores.insert(QLatin1String(name), loadStore(QLatin1String(name), &state));
        s.storeState.insert(QLatin1String(name), state);
    }
    // The GUI's own collection state (monitorstatus), handed over by the caller.
    if (fetched.contains(QStringLiteral("monitor"))) s.stores.insert(QStringLiteral("monitor"), fetched.value(QStringLiteral("monitor")));
    s.current = configSnapshot();
    s.notes = advanceddiagnostics::incidentNotes();
    return s;
}

Sources sourcesForCheck(const QString &code, const Sources &common) {
    Sources s = common;
    s.bootsRequested = opsFor(code).contains(QStringLiteral("boots"));
    if (code.isEmpty() || code == QStringLiteral("HC01"))
        s.stores.insert(QStringLiteral("system-profiles"), diagsrc::loadJson(QStringLiteral("/var/lib/centurion/health-profiles.json"), 1 << 20));
    static const QSet<QString> pressureReports{"HC05", "HC20", "HC22", "HC25", "HC33", "HC34", "HC52"};
    if (code.isEmpty() || pressureReports.contains(code))
        s.stores.insert(QStringLiteral("pressure-ring"), systemPressure(s.currentBoot, s.now, s.stores.value(QStringLiteral("pressure-ring")).toObject()));
    if (code.isEmpty() || code == QStringLiteral("HC26") || code == QStringLiteral("HC52"))
        s.stores.insert(QStringLiteral("fs-usage"), combinedFileHistory(s.stores.value(QStringLiteral("fs-usage")).toObject()));
    if (code.isEmpty() || code == QStringLiteral("HC34"))
        s.stores.insert(QStringLiteral("audio-errors"), loadStore(QStringLiteral("audio-errors")));
    readCommands(code, s);
    return s;
}

Sources sourcesFromSystem(const QString &code, const QHash<QString, QJsonObject> &fetched) {
    return sourcesForCheck(code, commonSourcesFromSystem(fetched));
}

Sources overviewSources(const QJsonObject &monitor) {
    Sources s;
    s.now = QDateTime::currentSecsSinceEpoch();
    s.currentBoot = diagsrc::bootId();
    s.flight = flightrec::parseRing(diagsrc::readRecord(QStringLiteral("/var/lib/centurion/flight.ring"), flightrec::RING_BYTES).value_or(QByteArray{}));
    for (const char *name : {"smart", "pressure-ring", "last-check"}) s.stores.insert(QLatin1String(name), loadStore(QLatin1String(name)));
    s.stores.insert(QStringLiteral("system-pressure-live"), systemPressureFresh(s.now));
    s.stores.insert(QStringLiteral("monitor"), monitor);
    s.current = configSnapshot();
    return s;
}

QString overviewLine(const Sources &src) {
    const Coverage c = coverage(src);
    QString line = c.blocked.isEmpty() ? tr("Diagnostic coverage: all %1 checks can run.").arg(c.total)
                                       : tr("Diagnostic coverage: %1 of %2 checks can run (not covered: %3).").arg(c.running).arg(c.total).arg(c.blocked.join(QStringLiteral(", ")));
    if (!src.stores.value(QStringLiteral("last-check")).toObject().isEmpty()) {
        const int n = int(changesSinceCheck(src).size());
        line += QLatin1Char(' ') + (n ? tr("%n change(s) since you last marked the system checked (Investigations → What changed).", nullptr, n)
                                      : tr("Nothing changed since you last marked the system checked."));
    }
    return line;
}

}  // namespace healthcenter
