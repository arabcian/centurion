#include "ryzentopology.h"
#include "diagsources.h"
#include "platformprofile.h"
#include "slotmap.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <utility>
#include <vector>

using ryzen::SLOTS_PER_CCD;

static QList<int> expandCpuList(const QString &s) {
    QList<int> out;
    for (const QString &part : s.split(',', Qt::SkipEmptyParts)) {
        const QStringList lh = part.trimmed().split('-');
        bool a = false, b = true;
        int lo = lh.value(0).toInt(&a), hi = lh.size() > 1 ? lh[1].toInt(&b) : lo;
        if (a && b && hi >= lo && hi - lo < 4096) for (int i = lo; i <= hi; ++i) out << i;
    }
    return out;
}

// Stable identity of an L3 domain: cache/index3/id (derived from the APIC ID, i.e. the
// physical die position) plus its size. Independent of which CPUs happen to be online and of
// every Optimizations knob (x3d_mode, EPP, boost... change CPPC/frequency, never the APIC ID).
struct L3Info { int id = -1, kib = 0; };
static L3Info l3Info(const QString &cpuDir) {
    const QDir cache(cpuDir + "/cache");
    for (const QString &idx : cache.entryList({"index*"}, QDir::Dirs, QDir::Name))
        if (pp::readText(cache.filePath(idx) + "/level") == QStringLiteral("3")) {
            bool ok = false;
            L3Info li;
            const int v = pp::readText(cache.filePath(idx) + "/id").value_or(QString()).toInt(&ok);
            if (ok) li.id = v;
            QString sz = pp::readText(cache.filePath(idx) + "/size").value_or(QString());
            const int mul = sz.endsWith('M') ? 1024 : 1;
            if (sz.endsWith('K') || sz.endsWith('M')) sz.chop(1);
            li.kib = sz.toInt() * mul;
            return li;
        }
    return {};
}

// Per-boot record of each CPU's L3 identity. An offline CPU (parked CCD, SMT off, mid hot-plug)
// has no cache/ directory, so without this a GUI started while a CCD is parked could only order
// CCDs by CPU number, which is not the SMU's die order. Kept in the user's runtime dir (tmpfs)
// and tied to boot_id, since APIC IDs are only fixed for one boot.
static QString topoCachePath() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    return dir.isEmpty() ? QString() : dir + QStringLiteral("/centurion-cpu-l3.json");
}

static QMap<int, L3Info> loadTopoCache() {
    QMap<int, L3Info> out;
    QFile f(topoCachePath());
    if (topoCachePath().isEmpty() || !f.open(QIODevice::ReadOnly) || f.size() > 65536) return out;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (diagsrc::bootId().isEmpty() || o.value("boot_id").toString() != diagsrc::bootId()) return out;
    const QJsonObject cpus = o.value("cpus").toObject();
    for (auto it = cpus.begin(); it != cpus.end(); ++it) {
        bool ok = false;
        const int n = it.key().toInt(&ok);
        const QJsonArray a = it.value().toArray();
        if (ok && a.size() == 2 && a[0].toInt(-1) >= 0) out[n] = {a[0].toInt(), a[1].toInt()};
    }
    return out;
}

static void saveTopoCache(const QMap<int, L3Info> &m) {
    if (topoCachePath().isEmpty() || diagsrc::bootId().isEmpty()) return;
    QJsonObject cpus;
    for (auto it = m.cbegin(); it != m.cend(); ++it) cpus[QString::number(it.key())] = QJsonArray{it->id, it->kib};
    QSaveFile f(topoCachePath());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(QJsonObject{{"boot_id", diagsrc::bootId()}, {"cpus", cpus}}).toJson(QJsonDocument::Compact));
    f.commit();
}

static std::optional<QString> l3Shared(const QString &cpuDir) {
    const QDir cache(cpuDir + "/cache");
    for (const QString &idx : cache.entryList({"index*"}, QDir::Dirs, QDir::Name))
        if (pp::readText(cache.filePath(idx) + "/level") == QStringLiteral("3"))
            return pp::readText(cache.filePath(idx) + "/shared_cpu_list");
    return std::nullopt;
}

QList<int> ryzen::parkedCpus() {
    // Written by tune-helper (root) when it parks a CCD; valid while all its CPUs are offline.
    QFile f(QStringLiteral("/run/centurion/tune/ccd-park.json"));
    if (!f.open(QIODevice::ReadOnly) || f.size() > 4096) return {};
    QList<int> cpus;
    for (const auto &v : QJsonDocument::fromJson(f.readAll()).object().value("cpus").toArray()) cpus << v.toInt();
    const QList<int> online = expandCpuList(pp::readText(QStringLiteral("/sys/devices/system/cpu/online")).value_or(QString()));
    if (cpus.isEmpty() || std::any_of(cpus.begin(), cpus.end(), [&](int c) { return online.contains(c); })) return {};
    std::sort(cpus.begin(), cpus.end());
    return cpus;
}

static std::pair<int, int> cpuFamilyModel() {
    static const std::pair<int, int> id = [] {
        QFile f(QStringLiteral("/proc/cpuinfo"));
        if (!f.open(QIODevice::ReadOnly)) return std::pair(0, 0);
        int family = -1, model = -1;
        // The first processor block is enough: every core of a CPU has the same family and model.
        for (const QByteArray &line : f.read(64 * 1024).split('\n')) {
            const int colon = line.indexOf(':');
            if (colon < 0) continue;
            const QByteArray key = line.left(colon).trimmed(), value = line.mid(colon + 1).trimmed();
            if (key == "cpu family" && family < 0) family = value.toInt();
            else if (key == "model" && model < 0) model = value.toInt();
            if (family >= 0 && model >= 0) break;
        }
        return std::pair(family, model);
    }();
    return id;
}

int ryzen::coFloor() { return coFloorFor(cpuFamilyModel().first, cpuFamilyModel().second); }
bool ryzen::perCoreSupported() { return perCoreSupportedFor(cpuFamilyModel().first, cpuFamilyModel().second); }

static QMap<int, QList<int>> smuSlots;
void ryzen::rememberSmuSlots(const QMap<int, QList<int>> &slots) { smuSlots = slots; }

ryzen::Layout ryzen::detect() {
    Layout out;
    out.smuSlots = smuSlots;
    const QDir sys(QStringLiteral("/sys/devices/system/cpu"));
    // Online CPUs only, and L3 lists that overlap are one CCD: during hot-plug
    // one CPU can still report "0-7,16-23" and its neighbour "0-7" for the
    // same L3 (same merge rule as tune.rs group_l3).
    const QList<int> online = expandCpuList(pp::readText(sys.filePath("online")).value_or(QString()));
    auto isOnline = [&](int c) { return online.isEmpty() || online.contains(c); };
    QList<QList<int>> groups;
    QMap<int, L3Info> info = loadTopoCache();  // cpu -> L3 identity (live values override the record)
    bool dirty = false;
    for (const QString &c : sys.entryList({"cpu[0-9]*"}, QDir::Dirs)) {
        const int n = c.mid(3).toInt();
        if (!isOnline(n)) continue;
        const auto s = l3Shared(sys.filePath(c));
        if (!s) continue;
        if (const L3Info li = l3Info(sys.filePath(c)); li.id >= 0 && (info.value(n).id != li.id || info.value(n).kib != li.kib)) {
            info[n] = li;
            dirty = true;
        }
        QList<int> g;
        for (int x : expandCpuList(*s)) if (isOnline(x) && !g.contains(x)) g << x;
        if (!g.contains(n)) g << n;
        for (int i = groups.size() - 1; i >= 0; --i) {
            if (std::none_of(groups[i].begin(), groups[i].end(), [&](int x) { return g.contains(x); })) continue;
            for (int x : groups[i]) if (!g.contains(x)) g << x;
            groups.removeAt(i);
        }
        std::sort(g.begin(), g.end());
        groups << g;
    }
    // A parked CCD has no online CPU, so sysfs no longer lists it: add it back
    // from the park record so it keeps its slot in the grid (shown greyed out).
    const QList<int> parked = parkedCpus();
    if (!parked.isEmpty() && std::none_of(groups.begin(), groups.end(), [&](const QList<int> &g) {
            return std::any_of(parked.begin(), parked.end(), [&](int c) { return g.contains(c); }); }))
        groups << parked;
    if (dirty) saveTopoCache(info);
    // Present CPUs that are offline without belonging to the parked CCD: their cores are missing from
    // the lists below, which shifts every later core's position (= its assumed SMU slot).
    if (!online.isEmpty())
        for (int c : expandCpuList(pp::readText(sys.filePath("present")).value_or(QString())))
            if (!online.contains(c) && !parked.contains(c)) out.offline << c;
    // Order by L3 id (the die order the SMU's CO slots follow). Offline CPUs take their id from
    // the per-boot record, so a parked CCD keeps its place even in a freshly started GUI.
    auto keyOf = [&](const QList<int> &g) {
        for (int c : g) if (info.value(c).id >= 0) return info.value(c).id;
        return -1;
    };
    const bool haveIds = std::all_of(groups.begin(), groups.end(), [&](const QList<int> &g) { return keyOf(g) >= 0; });
    // Remember the L3-id order (by each CCD's lowest CPU, which survives SMT/park) and reuse it
    // whenever ids are unreadable (hot-plug transition), instead of flipping to CPU-number order.
    static thread_local QList<int> stableOrder;
    auto known = [&] {
        if (stableOrder.size() != groups.size()) return false;
        return std::all_of(groups.begin(), groups.end(), [&](const QList<int> &g) { return stableOrder.contains(g.first()); });
    };
    std::sort(groups.begin(), groups.end(), [&](const QList<int> &a, const QList<int> &b) {
        if (haveIds) return keyOf(a) < keyOf(b);
        if (known()) return stableOrder.indexOf(a.first()) < stableOrder.indexOf(b.first());
        return a.first() < b.first(); });
    if (haveIds) { stableOrder.clear(); for (const auto &g : groups) stableOrder << g.first(); }
    out.ccdCount = groups.size();
    for (int ccd = 0; ccd < groups.size(); ++ccd) {
        int kib = 0;
        for (int c : groups[ccd]) kib = std::max(kib, info.value(c).kib);
        if (kib > 0) out.l3Kib[ccd] = kib;
    }
    for (int ccd = 0; ccd < groups.size(); ++ccd) {
        if (groups[ccd] != parked) continue;
        // Offline CPUs have no topology/: pair thread i with i + n/2 when the die has SMT.
        out.parked.insert(ccd);
        const int n = parked.size(), cores = n > SLOTS_PER_CCD ? n / 2 : n;
        for (int i = 0; i < cores; ++i)
            out.cores[ccd].append({n > SLOTS_PER_CCD ? QList<int>{parked[i], parked[i + cores]} : QList<int>{parked[i]}, std::nullopt, std::nullopt});
    }
    for (int ccd = 0; ccd < groups.size(); ++ccd) {
        if (out.parked.contains(ccd)) continue;
        // Physical core = its online SMT siblings; offline siblings (SMT off)
        // must not become extra "cores" and shift the slot numbering.
        QList<QList<int>> phys;
        for (int cpu : groups[ccd]) {
            if (std::any_of(phys.begin(), phys.end(), [&](const QList<int> &p) { return p.contains(cpu); })) continue;
            const QString t = sys.filePath(QStringLiteral("cpu%1/topology/").arg(cpu));
            QList<int> sib;
            for (int x : expandCpuList(pp::readText(t + "core_cpus_list").value_or(
                         pp::readText(t + "thread_siblings_list").value_or(QString::number(cpu)))))
                if (groups[ccd].contains(x)) sib << x;
            if (!sib.contains(cpu)) sib << cpu;
            std::sort(sib.begin(), sib.end());
            phys << sib;
        }
        for (const QList<int> &cpus : phys) {
            bool ok = false;
            int hp = pp::readText(sys.filePath(QStringLiteral("cpu%1/acpi_cppc/highest_perf").arg(cpus.first())))
                         .value_or(QString()).toInt(&ok);
            bool idOk = false;
            const int coreId = pp::readText(sys.filePath(QStringLiteral("cpu%1/topology/core_id").arg(cpus.first()))).value_or(QString()).toInt(&idOk);
            out.cores[ccd].append({cpus, ok ? std::optional(hp) : std::nullopt, idOk ? std::optional(coreId) : std::nullopt});
        }
    }
    return out;
}

QString ryzen::slotMappingProblem(const Layout &layout) {
    std::vector<slotmap::CoreIds> ccds;
    std::vector<std::vector<int>> smu;
    for (auto it = layout.cores.cbegin(); it != layout.cores.cend(); ++it) {
        if (layout.parked.contains(it.key())) continue;
        slotmap::CoreIds ids;
        for (const PhysCore &c : it.value()) ids.push_back(c.coreId);
        ccds.push_back(std::move(ids));
        const QList<int> answered = layout.smuSlots.value(it.key());
        smu.emplace_back(answered.cbegin(), answered.cend());
    }
    return QString::fromStdString(slotmap::problem(ccds, std::vector<int>(layout.offline.cbegin(), layout.offline.cend()), smu));
}

QString ryzen::profilesDir() {
    // Same location as the standalone applet so existing profiles carry over.
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
           QStringLiteral("/ryzen-curve-optimizer/profiles");
}
