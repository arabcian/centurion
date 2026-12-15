#include "sysinfo.h"
#include "telemetrycache.h"
#include <functional>
#include <time.h>
#include <cmath>
#include <QElapsedTimer>
#include <QMutex>
#include <QHash>
#include <QMap>
#include <QLocale>
#include "platformprofile.h"
#include "ryzentab.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <fstream>
#include <chrono>
#include <mutex>
#include <utility>
#include <thread>
#include <sys/utsname.h>

namespace sysinfo {

static const QString SEP = QStringLiteral("  ·  ");
static Opt rd(const QString &p) { return pp::readText(p); }
// Numbers parse straight from the bytes: no UTF-16 round trip per attribute.
static std::optional<long long> rdInt(const QString &p) {
    const auto s = pp::readRaw(p);
    bool ok = false;
    const long long v = s ? s->trimmed().toLongLong(&ok) : 0;
    return ok ? std::optional(v) : std::nullopt;
}
static Opt joined(const QStringList &l) { return l.isEmpty() ? Opt() : Opt(l.join(SEP)); }

Opt dmi(const QString &f) { return rd(QStringLiteral("/sys/class/dmi/id/") + f); }

static bool additionalLenovoModel(const QString &product, const QString &version, const QString &family) {
    static const struct { const char *type; const char *name; } models[] = {
#define MODEL(type, name) {type, name},
#include "../../crates/centurion-helpers/src/additional_lenovo_models.inc"
#undef MODEL
    };
    static const QRegularExpression machineType(QStringLiteral("^[A-Za-z0-9]{4}([A-Za-z0-9]{6})?$"));
    const QString code = machineType.match(product).hasMatch() ? product.left(4) : QString();
    auto normalized = [](QString name) {
        name = name.simplified();
        if (name.startsWith(QLatin1String("Lenovo "), Qt::CaseInsensitive)) name.remove(0, 7);
        return name;
    };
    const QString marketing = normalized(version), series = normalized(family);
    for (const auto &model : models) {
        if (code.compare(QLatin1String(model.type), Qt::CaseInsensitive) == 0
            || marketing.compare(QLatin1String(model.name), Qt::CaseInsensitive) == 0
            || series.compare(QLatin1String(model.name), Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

bool supportedMachine(QString *reason) {
    // Word-anchored: "Legion Pro 7", "LOQ 15IRH8", "IdeaPad Gaming 3" — not "Legionnaire".
    static const QRegularExpression family(QStringLiteral("\\b(legion|loq|ideapad gaming)\\b"),
                                           QRegularExpression::CaseInsensitiveOption);
    const QString vendor = dmi(QStringLiteral("sys_vendor")).value_or(QString());
    const QString version = dmi(QStringLiteral("product_version")).value_or(QString());
    const QString fam = dmi(QStringLiteral("product_family")).value_or(QString());
    const QString product = dmi(QStringLiteral("product_name")).value_or(QString());
    const QString shown = !version.isEmpty() ? version : !fam.isEmpty() ? fam : product;
    const bool lenovo = vendor.compare(QLatin1String("LENOVO"), Qt::CaseInsensitive) == 0;
    // China-market names that may omit "Legion" (Y9000P, R9000K, GeekPro G5000…);
    // same list as the helpers (crates/centurion-helpers/src/machine.rs, CN_MODELS).
    static const QRegularExpression cn(QStringLiteral("(^|[^A-Za-z0-9])(Y9000|R9000|Y7000|R7000|G5000)"),
                                       QRegularExpression::CaseInsensitiveOption);
    if (lenovo && (family.match(version).hasMatch() || family.match(fam).hasMatch()
                   || cn.match(version).hasMatch() || cn.match(fam).hasMatch()
                   || additionalLenovoModel(product, version, fam))) return true;
    if (reason) {
        QString what = QStringList{vendor, shown}.filter(QRegularExpression(QStringLiteral("\\S"))).join(' ');
        if (what.isEmpty()) what = QStringLiteral("no DMI information");
        *reason = QStringLiteral("This computer (%1) is not supported. See Centurion’s supported hardware list.").arg(what);
    }
    return false;
}

bool knownModel() {
    if (additionalLenovoModel(dmi(QStringLiteral("product_name")).value_or(QString()),
                              dmi(QStringLiteral("product_version")).value_or(QString()),
                              dmi(QStringLiteral("product_family")).value_or(QString()))) return true;
    // LenovoLegionToolkit platform-code hints for the original gaming families.
    static const char *const prefixes[] = {
        "8APU1",                                                    // Legion Go
        "17ACH", "17ARH", "17ITH", "17IMH", "17ITL",
        "16ACH", "16ADR", "16AFR", "16AHP", "16APH", "16ARH", "16ARP", "16ARX",
        "16IAH", "16IAX", "16IMH", "16IRH", "16IRX", "16ITH",
        "18IAX", "NX",
        "15ACH", "15AHP", "15ALC", "15IPH", "15AKP", "15APH", "15ARH", "15ARP",
        "15ASH", "15IAH", "15IAX", "15IHU", "15IMH", "15IRH", "15IRX", "15ITH",
        "14AHP", "14APH", "14IRP", "14AKP", "14IRH", "14IAP",
        "G5000", "R9000", "R7000", "Y9000", "Y7000",                // China market
        "17IR", "15IR", "15IC", "15IK",                             // limited compatibility
    };
    for (const char *f : {"product_version", "product_family"}) {
        const QString name = dmi(QLatin1String(f)).value_or(QString());
        for (const char *p : prefixes)
            if (name.contains(QLatin1String(p), Qt::CaseInsensitive)) return true;
    }
    return false;
}

QString reportInfo() {
    QStringList out;
    auto add = [&out](const char *k, const Opt &v) { out << QStringLiteral("%1: %2").arg(QLatin1String(k), v.value_or(QStringLiteral("-"))); };
    for (const char *f : {"sys_vendor", "product_name", "product_version", "product_family", "product_sku",
                          "board_name", "bios_version", "bios_date", "ec_firmware_release"})
        add(f, dmiClean(QLatin1String(f)));
    add("cpu", cpuModel());
    add("kernel", kernel());
    out << QStringLiteral("centurion: %1").arg(QLatin1String(CENTURION_VERSION));
    return out.join('\n');
}

bool fnLockInverted() {
    for (const char *f : {"product_version", "product_family"})
        if (dmi(QLatin1String(f)).value_or(QString()).contains(QLatin1String("ideapad gaming"), Qt::CaseInsensitive)) return true;
    return false;
}

Opt dmiClean(const QString &f) {
    static const QSet<QString> junk{"", "none", "not specified", "n/a", "to be filled by o.e.m.", "default string"};
    auto v = dmi(f);
    if (!v || junk.contains(v->trimmed().toLower())) return std::nullopt;
    return v->trimmed();
}

/// First line starting with `prefix` (case-insensitive). `field < 0` → the part
/// after ':', otherwise the whitespace-separated field index.
///
/// Read with std::ifstream, not QFile: procfs files report size 0, and
/// QFile::atEnd() trusts the size, so a `while (!f.atEnd())` loop never ran
/// and /proc/cpuinfo looked empty ("unknown CPU", no Memory row).
static Opt grepFile(const QString &path, const QString &prefix, int field) {
    std::ifstream in(path.toStdString());
    std::string raw;
    while (std::getline(in, raw)) {
        const QString line = QString::fromStdString(raw);
        if (!line.startsWith(prefix, Qt::CaseInsensitive)) continue;
        if (field < 0) return line.section(':', 1).trimmed();
        return line.simplified().section(' ', field, field);
    }
    return std::nullopt;
}

Opt cpuModel() { return grepFile(QStringLiteral("/proc/cpuinfo"), QStringLiteral("model name"), -1); }

CpuVendor cpuVendor() {
    static const CpuVendor v = [] {
        const QString o = qEnvironmentVariable("CENTURION_CPU_VENDOR").toLower();
        if (o == "amd") return CpuVendor::Amd;
        if (o == "intel") return CpuVendor::Intel;
        const QString id = grepFile(QStringLiteral("/proc/cpuinfo"), QStringLiteral("vendor_id"), -1).value_or(QString());
        if (id == "GenuineIntel") return CpuVendor::Intel;
        if (id == "AuthenticAMD" || id == "HygonGenuine") return CpuVendor::Amd;
        return CpuVendor::Other;
    }();
    return v;
}

Opt ramTotal() {
    auto kib = grepFile(QStringLiteral("/proc/meminfo"), QStringLiteral("MemTotal:"), 1);
    bool ok = false;
    double v = kib ? kib->toDouble(&ok) : 0;
    return ok ? Opt(QStringLiteral("%1 GiB").arg(v / (1024.0 * 1024.0), 0, 'f', 1)) : std::nullopt;
}

Opt kernel() {
    utsname u{};
    return uname(&u) == 0 ? Opt(QString::fromUtf8(u.release)) : std::nullopt;
}

Opt biosInfo() {
    QStringList bits;
    auto vendor = dmiClean("bios_vendor"), version = dmiClean("bios_version");
    if (vendor && version) bits << *vendor + ' ' + *version;
    else if (vendor || version) bits << vendor.value_or(version.value_or(QString()));
    if (auto d = dmiClean("bios_date")) bits << '(' + *d + ')';
    if (auto r = dmiClean("bios_release")) bits << '[' + *r + ']';
    const QString t = bits.join(' ').trimmed();
    return t.isEmpty() ? Opt() : Opt(t);
}

Opt systemInfo() {
    QStringList parts;
    if (auto v = dmiClean("sys_vendor")) parts << *v;
    if (auto f = dmiClean("product_family")) parts << *f;
    else if (auto v = dmiClean("product_version")) parts << *v;  // the model, when the family is not filled in
    const QString t = parts.join(' ');  // no SKU: a long code that says nothing the model does not
    return t.isEmpty() ? Opt() : Opt(t);
}

/// Directory entries that only change on hot-plug (power supplies, powercap
/// zones, DRM cards). Reapply `keep` on replacement even inside the 30 s
/// discovery window: a new occupant can have a different scope or vendor.
/// Thread-safe: the Live getters run on a worker thread.
struct CachedDir {
    QString path;
    sensorincarnation::Identity identity;

    bool current() const {
        return sensorincarnation::same(QFile::encodeName(path).constData(), identity);
    }
};

// Each call site's lambda has a distinct type. Keep one scan and lock per
// filter, so a blocked battery attribute cannot stall USB-C, DRM or RAPL.
template<class Filter>
static QList<CachedDir> cachedDirs(const QString &dir, Filter keep) {
#ifdef CENTURION_HOME_TEST
    extern QString testPower, testPowercap, testDrm;
    QString root;
    if (dir == QStringLiteral("/sys/class/power_supply")) root = testPower;
    if (dir == QStringLiteral("/sys/class/powercap")) root = testPowercap;
    if (dir == QStringLiteral("/sys/class/drm")) root = testDrm;
    if (root.isEmpty()) return {};
#else
    const QString &root = dir;
#endif
    static QMutex mu;
    static QString scannedRoot;
    static QList<CachedDir> dirs;
    static std::optional<telemetry::Tick> scanned;
    const QMutexLocker lock(&mu);
    const auto now = presentationClock();
    if (root != scannedRoot || !scanned || now < *scanned || now - *scanned >= telemetry::Tick(30000) ||
        std::any_of(dirs.cbegin(), dirs.cend(), [](const CachedDir &d) { return !d.current(); })) {
        dirs.clear();
        const QDir d(root);
        for (const QString &n : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
            const QString p = d.filePath(n);
            const auto id = sensorincarnation::identify(QFile::encodeName(p).constData());
            if (!id || !keep(p, n)) continue;
            CachedDir candidate{p, *id};
            if (candidate.current()) dirs.append(candidate);
        }
        scannedRoot = root;
        scanned = now;
    }
    return dirs;
}

// ── hwmon ───────────────────────────────────────────────────────────────────

struct Input { QString path; int index; };

// Label reads can block in the driver. Share them across copies of the
// same temperature input, never under the global discovery lock. A rescan
// creates new labels even when a different device reuses the same path.
struct TempInput : Input {
    struct Label {
        std::once_flag once;
        QString text, lower;
    };
    std::shared_ptr<Label> cached = std::make_shared<Label>();

    const Label &label() const {
        std::call_once(cached->once, [this] {
            cached->text = rd(path.chopped(6) + QStringLiteral("_label")).value_or(QString()).trimmed();
            cached->lower = cached->text.toLower();
        });
        return *cached;
    }
};
struct Chip {
    QString path;
    QList<TempInput> temp;
    QList<Input> fan, power;
    std::optional<sensorincarnation::Identity> identity;
    QString canonical;
    struct Name {
        QMutex mutex;
        QString value;
    };
    std::shared_ptr<Name> cachedName = std::make_shared<Name>();
    QString name(bool *busy = nullptr) const;
};
static bool chipCurrent(const Chip &c) {
#ifdef CENTURION_HOME_TEST
    extern std::function<void()> testChipCheck;
    if (testChipCheck) testChipCheck();
#endif
    return !c.canonical.isEmpty() && QFileInfo(c.path).canonicalFilePath() == c.canonical &&
        sensorincarnation::same(QFile::encodeName(c.path).constData(),c.identity);
}
// Copies of the same incarnation share a name lookup. A failed read is
// retryable and can never authorize a sensor with an unknown driver.
QString Chip::name(bool *busy) const {
    std::unique_lock lock(cachedName->mutex, std::defer_lock);
    if (busy) {
        *busy = !lock.try_lock();
        if (*busy) return {};
    } else {
        lock.lock();
    }
    if (cachedName->value.isEmpty() && chipCurrent(*this)) {
        const auto value = rd(path + QStringLiteral("/name"));
        if (value && chipCurrent(*this)) cachedName->value = *value;
    }
    return cachedName->value;
}
using Sources = QList<PresentationReading::Source>;

// Record metadata before reading. Checking it again at
// delivery catches both a reused hwmon number and a replaced input file.
static std::optional<long long> displayInput(const QString &path, Sources &sources) {
    const auto bytes = QFile::encodeName(path);
    const auto id = sensorincarnation::identify(bytes.constData(), false);
    if (!id) return {};
    const auto value = rdInt(path);
    if (value) sources.append({bytes, *id, false});
    return value;
}

static std::optional<long long> chipRead(const Chip &c, const QString &path, Sources *sources = nullptr) {
    if (!chipCurrent(c)) return {};
    const auto value = sources ? displayInput(path, *sources) : rdInt(path);
    if (!chipCurrent(c)) return {};
    if (sources && value) {
        const auto dir = QFile::encodeName(c.path);
        if (std::none_of(sources->cbegin(), sources->cend(), [&](const auto &s) { return s.path == dir; }))
            sources->append({dir, *c.identity, true});
    }
    return value;
}

static QList<Chip> scanChips();
// Cache names and input paths for up to 30 s, checking the identity of
// each chip before reuse. Never open a sysfs attribute during discovery.
static QList<Chip> chips() {
    static QMutex mu;
    static QList<Chip> cache;
    static std::optional<telemetry::Tick> scanned;
    static quint64 revision = 0;
    std::unique_lock lock(mu);
    const auto snapshot = cache;
    const auto last = scanned;
    const auto observed = revision;
    lock.unlock();

    // canonicalFilePath, stat and directory enumeration can all stall.
    // Only copy or publish the shared list under the mutex.
    const auto now = presentationClock();
    if (last && now >= *last && now - *last < telemetry::Tick(30000) && !snapshot.isEmpty() &&
        std::all_of(snapshot.cbegin(), snapshot.cend(), chipCurrent))
        return snapshot;

    auto fresh = scanChips();
    lock.lock();
    // A concurrent discovery may already have published new identities.
    // Keep its shared name and label caches instead of overwriting them.
    if (revision == observed) {
        cache = std::move(fresh);
        scanned = now;
        ++revision;
    }
    return cache;
}

/// N of ".../<kind>N_input" (0 if absent). Plain scan instead of a shared
/// static QRegularExpression: runs on a worker thread, and in sort comparators.
static int trailingIndex(const QString &file) {
    static const QLatin1String suffix("_input");
    if (!file.endsWith(suffix)) return 0;
    const qsizetype end = file.size() - suffix.size();
    qsizetype b = end;
    while (b > 0 && file.at(b - 1).isDigit()) --b;
    return b < end ? QStringView(file).mid(b, end - b).toInt() : 0;
}

/// Sensor files `<kind>N_input` sorted by N (not lexically: temp10 > temp2), one
/// directory listing per chip for all three kinds.
static void scanInputs(Chip &c) {
    const QStringList all = QDir(c.path).entryList({QStringLiteral("temp*_input"), QStringLiteral("fan*_input"),
                                                    QStringLiteral("power*_input")}, QDir::Files | QDir::System);
    for (const QString &f : all) {
        Input in{c.path + '/' + f, trailingIndex(f)};
        if (f.startsWith(QLatin1String("temp"))) c.temp.append(TempInput{in});
        else (f.startsWith(QLatin1String("fan")) ? c.fan : c.power).append(in);
    }
    const auto byIndex = [](const Input &a, const Input &b) { return a.index < b.index; };
    std::sort(c.temp.begin(), c.temp.end(), byIndex);
    std::sort(c.fan.begin(), c.fan.end(), byIndex);
    std::sort(c.power.begin(), c.power.end(), byIndex);
}

static QList<Chip> scanChips() {
    QList<Chip> out;
#ifdef CENTURION_HOME_TEST
    extern QString testHwmon;
    const QDir d(testHwmon);
#else
    const QDir d(QStringLiteral("/sys/class/hwmon"));
#endif
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
        const QString p = d.filePath(e);
        const auto identity = sensorincarnation::identify(QFile::encodeName(p).constData());
        const auto canonical = QFileInfo(p).canonicalFilePath();
        if (!identity || canonical.isEmpty()) continue;
        Chip c{p, {}, {}, {}, identity, canonical};
        scanInputs(c);
        if (chipCurrent(c)) out.append(std::move(c));
    }
    return out;
}

static const Input *temperatureInput(const Chip &chip) {
    if (chip.temp.isEmpty()) return nullptr;
    for (const auto &f : chip.temp) {
        const auto &label = f.label().lower;
        if (label.contains(QLatin1String("tctl")) || label.contains(QLatin1String("tdie"))
            || label.contains(QLatin1String("package"))) return &f;
    }
    return &chip.temp.first();
}
static std::optional<double> chipTemp(const Chip &chip, Sources *sources = nullptr) {
    if (!chipCurrent(chip)) return std::nullopt;
    const auto *chosen = temperatureInput(chip);
    if (!chosen) return std::nullopt;
    auto v = chipRead(chip, chosen->path, sources);
    return v ? std::optional(*v / 1000.0) : std::nullopt;
}

// A name lookup in flight may belong to an unrelated driver. Try the
// available CPU sensors first, then wait for unresolved chips if needed.
// In particular, contention alone must not turn a safety read into "missing".
template<class Read>
static auto readCpuSensor(Read read) -> decltype(read(std::declval<const Chip &>())) {
    const auto cs = chips();
    QList<const Chip *> pending;
    QList<const Chip *> zenpower, coretemp;
    for (const Chip &c : cs) {
        if (c.temp.isEmpty()) continue;
        bool busy = false;
        const auto name = c.name(&busy);
        if (busy) pending.append(&c);
        else if (name == QLatin1String("k10temp")) {
            if (auto result = read(c)) return result;
        } else if (name == QLatin1String("zenpower")) zenpower.append(&c);
        else if (name == QLatin1String("coretemp")) coretemp.append(&c);
    }
    for (const auto *group : {&zenpower, &coretemp})
        for (const auto *c : std::as_const(*group))
            if (auto result = read(*c)) return result;
    // Take unresolved chips as their locks free up. Waiting on them in list
    // order parks this reader behind a stalled chip even after a k10temp that
    // another reader held only briefly has become available.
    zenpower.clear();
    coretemp.clear();
    while (!pending.isEmpty()) {
        for (qsizetype i = 0; i < pending.size();) {
            bool busy = false;
            const auto name = pending[i]->name(&busy);
            if (busy) { ++i; continue; }
            const Chip *c = pending.takeAt(i);
            if (name == QLatin1String("k10temp")) {
                if (auto result = read(*c)) return result;
            } else if (name == QLatin1String("zenpower")) zenpower.append(c);
            else if (name == QLatin1String("coretemp")) coretemp.append(c);
        }
        if (!pending.isEmpty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (const auto *group : {&zenpower, &coretemp})
        for (const auto *c : std::as_const(*group))
            if (auto result = read(*c)) return result;
    return std::nullopt;
}

static std::optional<PresentationReading> cpuDisplay(const Chip &c) {
    Sources sources;
    auto main = chipTemp(c, &sources);
    if (!main) return std::nullopt;
    QString t = QStringLiteral("%1 °C").arg(*main, 0, 'f', 0);
    long long hottest = -1;
    for (const auto &f : c.temp) {
        const auto &label = f.label().lower;
        // coretemp: "Core N" per physical core; show the hottest next to the package.
        if (label.startsWith(QLatin1String("core "))) { if (auto v = chipRead(c, f.path, &sources)) hottest = std::max(hottest, *v); continue; }
        if (!label.startsWith(QLatin1String("tccd"))) continue;
        if (auto v = chipRead(c, f.path, &sources))
            t += SEP + QString(label).replace(QLatin1String("tccd"), QLatin1String("CCD")) + QStringLiteral(" %1°C").arg(*v / 1000.0, 0, 'f', 0);
    }
    if (hottest >= 0) t += SEP + QStringLiteral("hottest core %1°C").arg(hottest / 1000.0, 0, 'f', 0);
    if (!chipCurrent(c)) return std::nullopt;
    PresentationReading r{t, {{QStringLiteral("cpu_temp_c"), *main}}};
    r.metrics.append({QStringLiteral("cpu_temp_c"), temperatureInput(c)->path, QFileInfo(c.path + "/device").canonicalFilePath(), MetricUnit::Celsius, *main});
    r.sources = std::move(sources);
    return r;
}

static std::optional<PresentationReading> read_cpuTemp() {
    return readCpuSensor(cpuDisplay);
}

std::optional<double> cpuTempC() {
    return readCpuSensor([](const Chip &c) { return chipTemp(c); });
}

static bool presentationHwmonAllowed(const Chip &c);

static std::optional<PresentationReading> read_fans() {
    Sources sources;
    // Several drivers (lenovo_wmi_other, legion hwmon, …) report the same physical
    // fans under the same index. One reading per index, from the chip with the
    // most fans first, so a fan only one driver knows (fan4) still shows up.
    QList<Chip> cs = chips();
    std::stable_sort(cs.begin(), cs.end(), [](const Chip &a, const Chip &b) { return a.fan.size() > b.fan.size(); });
    QMap<int, long long> rpmByIndex;
    QMap<int, NumericMetric> provenance;
    for (const Chip &c : std::as_const(cs)) {
        if (c.fan.isEmpty() || !presentationHwmonAllowed(c)) continue;
        for (const Input &f : c.fan)
            if (!rpmByIndex.contains(f.index) || rpmByIndex.value(f.index) == 0)
                if (auto rpm = chipRead(c, f.path, &sources); rpm && *rpm >= 0) {
                    rpmByIndex.insert(f.index, *rpm);
                    provenance.insert(f.index, {QStringLiteral("fan%1_rpm").arg(f.index), f.path, QFileInfo(c.path + "/device").canonicalFilePath(), MetricUnit::Rpm, double(*rpm)});
                }
    }
    QStringList l; QMap<QString, double> values;
    for (auto it = rpmByIndex.cbegin(); it != rpmByIndex.cend(); ++it) {
        if (it.value() > 0) l << QStringLiteral("Fan %1 %2 RPM").arg(it.key()).arg(it.value());
        values.insert(QStringLiteral("fan%1_rpm").arg(it.key()), double(it.value()));
    }
    if (values.isEmpty()) return std::nullopt;
    PresentationReading r{joined(l), values};
    r.metrics = provenance.values();
    r.sources = std::move(sources);
    return r;
}

static std::optional<PresentationReading> read_storage() {
    Sources sources;
    QStringList l; QMap<QString, double> values;
    int n = 0; QList<NumericMetric> metrics;
    for (const Chip &c : chips()) {
        if (c.name() != QLatin1String("nvme")) continue;
        ++n;
        if (auto t = chipTemp(c, &sources)) {
            l << QStringLiteral("NVMe %1 %2°C").arg(n).arg(*t, 0, 'f', 0);
            const auto key = QStringLiteral("nvme%1_temp_c").arg(n);
            values.insert(key, *t);
            metrics.append({key, temperatureInput(c)->path, QFileInfo(c.path + "/device").canonicalFilePath(), MetricUnit::Celsius, *t});
        }
    }
    if (values.isEmpty()) return std::nullopt;
    PresentationReading r{joined(l), values};
    r.metrics = std::move(metrics);
    r.sources = std::move(sources);
    return r;
}

// A display-class PCI sensor read may runtime-resume the GPU. Only sample
// when runtime PM reports active; unknown/suspended devices are not queried.
// This is a best-effort gate, not an atomic PM reservation.
static bool presentationHwmonAllowed(const Chip &c) {
    const auto name = c.name();
    if (name.isEmpty() || !chipCurrent(c)) return false;
    const QString device = c.path + QStringLiteral("/device");
    const auto klass = rd(device + QStringLiteral("/class"));
    if (!klass || !klass->startsWith(QLatin1String("0x03"))) {
        // Known GPU hwmon without PCI evidence: don't assume it is integrated.
        return name != QLatin1String("amdgpu") && name != QLatin1String("nouveau") && name != QLatin1String("nvidia");
    }
    return rd(device + QStringLiteral("/power/runtime_status")) == QStringLiteral("active") && chipCurrent(c);
}

static std::optional<PresentationReading> read_power() {
    Sources sources;
    QStringList l; QMap<QString, double> values; QList<NumericMetric> metrics;
    for (const Chip &c : chips()) {
        if (c.power.isEmpty() || !presentationHwmonAllowed(c)) continue;
        const auto name = c.name();
        for (const Input &f : c.power) {
            const auto key = QStringLiteral("power_%1_w").arg(name);
            // Text shows the first four reported rails; numeric API keeps the
            // first rail for each hwmon name, as before. Never read a rail twice.
            if (l.size() >= 4 && values.contains(key)) continue;
            if (auto uw = chipRead(c, f.path, &sources); uw && *uw > 0) {
                if (l.size() < 4) l << QStringLiteral("%1 %2 W").arg(name).arg(*uw / 1e6, 0, 'f', 1);
                if (!values.contains(key)) { values.insert(key, *uw / 1e6); metrics.append({key,f.path,QFileInfo(c.path + "/device").canonicalFilePath(),MetricUnit::Watts,*uw / 1e6}); }
            }
        }
    }
    if (values.isEmpty()) return std::nullopt;
    PresentationReading r{joined(l), values};
    r.metrics = std::move(metrics);
    r.sources = std::move(sources);
    return r;
}

static std::optional<PresentationReading> read_igpu() {
    for (const Chip &c : chips()) {
        if (c.name() != "amdgpu" || !presentationHwmonAllowed(c)) continue;
        Sources sources;
        QStringList b; QMap<QString, double> values;
        if (auto t = chipTemp(c, &sources)) { b << QStringLiteral("%1°C").arg(*t, 0, 'f', 0); values.insert(QStringLiteral("igpu_temp_c"), *t); }
        if (!c.power.isEmpty())
            if (auto uw = chipRead(c, c.power.first().path, &sources)) b << QStringLiteral("%1W").arg(*uw / 1e6, 0, 'f', 1);
        if (auto hz = chipRead(c, c.path + "/freq1_input", &sources)) b << QStringLiteral("%1MHz").arg(*hz / 1000000);
        if (b.isEmpty() || !chipCurrent(c)) continue;
        PresentationReading r{joined(b), values};
        if (values.contains(QStringLiteral("igpu_temp_c"))) r.metrics.append({QStringLiteral("igpu_temp_c"),temperatureInput(c)->path,QFileInfo(c.path + "/device").canonicalFilePath(),MetricUnit::Celsius,values.value(QStringLiteral("igpu_temp_c"))});
        r.sources = std::move(sources);
        return r;
    }
    // Intel iGPU (i915 / xe): no hwmon temp on most parts, the actual GT clock is enough.
    const auto cards = cachedDirs(QStringLiteral("/sys/class/drm"), [](const QString &p, const QString &e) {
        return e.startsWith(QLatin1String("card")) && !e.contains('-') && rd(p + QStringLiteral("/device/vendor")) == QStringLiteral("0x8086");
    });
    for (const auto &entry : cards) {
        const QString &card = entry.path;
        if (rd(card + QStringLiteral("/device/power/runtime_status")) != QStringLiteral("active")) continue;
        Sources sources;
        sources.append({QFile::encodeName(card), entry.identity, true});
        auto mhz = displayInput(card + "/gt/gt0/rps_act_freq_mhz", sources);                    // i915
        if (!mhz) mhz = displayInput(card + "/device/tile0/gt0/freq0/act_freq", sources);        // xe
        if (!mhz) continue;
        QStringList b{QStringLiteral("%1MHz").arg(*mhz)};
        if (auto max = displayInput(card + "/gt/gt0/rps_max_freq_mhz", sources)) b << QStringLiteral("max %1MHz").arg(*max);
        PresentationReading r{joined(b), {}};
        r.sources = std::move(sources);
        return r;
    }
    return std::nullopt;
}

/// The system battery (type Battery, not a peripheral's scope=Device one); empty when there is none.
static std::optional<CachedDir> batteryDir() {
    const auto bats = cachedDirs(QStringLiteral("/sys/class/power_supply"), [](const QString &p, const QString &) {
        return rd(p + QStringLiteral("/type")) == QStringLiteral("Battery") && rd(p + QStringLiteral("/scope")).value_or(QString()) != QStringLiteral("Device");
    });
    if (bats.isEmpty()) return {};
    return bats.first();
}

bool batteryPresent() { return batteryDir().has_value(); }

static BatteryState batteryStateAt(const QString &p) {
    BatteryState b;
    b.present = true;
    b.status = rd(p + "/status").value_or(QString());
    if (auto c = rdInt(p + "/capacity")) b.capacity = int(*c);
    if (auto c = rdInt(p + "/cycle_count"); c && *c > 0) b.cycles = int(*c);
    const auto uv = rdInt(p + "/voltage_now");
    auto vmin = rdInt(p + "/voltage_min_design");
    if (!vmin) vmin = uv;
    auto wh = [&](const char *e, const char *c, std::optional<long long> volt) -> double {
        if (auto x = rdInt(p + '/' + QLatin1String(e)); x && *x >= 0) return *x / 1e6;
        if (auto x = rdInt(p + '/' + QLatin1String(c)); x && *x >= 0 && volt && *volt > 0) return *x / 1e6 * (*volt / 1e6);
        return -1;
    };
    b.energyWh = wh("energy_now", "charge_now", vmin);
    b.fullWh = wh("energy_full", "charge_full", vmin);
    b.designWh = wh("energy_full_design", "charge_full_design", vmin);
    if (auto pw = rdInt(p + "/power_now"); pw && *pw > 0) b.powerW = *pw / 1e6;
    else if (auto cur = rdInt(p + "/current_now"); cur && uv && *cur != 0) b.powerW = std::abs(double(*cur)) / 1e6 * (*uv / 1e6);
    return b;
}

BatteryState batteryState() {
    const auto battery = batteryDir();
    if (!battery) return {};
    auto state = batteryStateAt(battery->path);
    state.source = battery->identity;
    return battery->current() ? state : BatteryState{};
}

int BatteryState::minutesLeft() const {
    if (powerW < 0.5 || energyWh < 0) return -1;
    if (status == QLatin1String("Discharging")) return int(energyWh / powerW * 60);
    if (status == QLatin1String("Charging") && fullWh > energyWh) return int((fullWh - energyWh) / powerW * 60);
    return -1;
}

QString formatMinutes(int m) {
    if (m < 0) return QString();
    return m >= 60 ? QStringLiteral("%1 h %2 min").arg(m / 60).arg(m % 60, 2, 10, QLatin1Char('0')) : QStringLiteral("%1 min").arg(m);
}

static std::optional<PresentationReading> read_battery() {
    const auto battery = batteryDir();
    if (!battery) return std::nullopt;
    const QString &p = battery->path;
    const BatteryState st = batteryStateAt(p);
    QStringList b;
    if (st.capacity >= 0) b << QString::number(st.capacity) + '%';
    if (!st.status.isEmpty()) b << st.status;
    if (st.fullWh >= 0 && st.designWh > 0) b << QStringLiteral("health %1%").arg(100.0 * st.fullWh / st.designWh, 0, 'f', 0);
    // Draw and time left / to full at the current rate.
    if (st.powerW >= 0.1 && (st.status == QLatin1String("Discharging") || st.status == QLatin1String("Charging")))
        b << QStringLiteral("%1 W").arg(st.powerW, 0, 'f', 1);
    if (const int m = st.minutesLeft(); m >= 0 && m < 48 * 60)
        b << (st.status == QLatin1String("Charging") ? QStringLiteral("full in ~") : QStringLiteral("~")) + formatMinutes(m)
                 + (st.status == QLatin1String("Charging") ? QString() : QStringLiteral(" left"));
    else if (auto uv = rdInt(p + "/voltage_now")) b << QStringLiteral("%1V").arg(*uv / 1e6, 0, 'f', 2);
    QMap<QString, double> values;
    if (st.capacity >= 0) values.insert(QStringLiteral("battery_percent"), st.capacity);
    if (st.powerW >= 0) values.insert(QStringLiteral("battery_power_w"), st.powerW);
    if (st.fullWh > 0 && st.designWh > 0) values.insert(QStringLiteral("battery_health_percent"), 100.0 * st.fullWh / st.designWh);
    if (b.isEmpty() && values.isEmpty() && (st.energyWh < 0 || st.fullWh <= 0)) return std::nullopt;
    PresentationReading r{joined(b), values};
    r.batteryDetails = std::make_shared<const BatteryState>(st);
    r.sources.append({QFile::encodeName(p), battery->identity, true});
    for (auto i=values.cbegin(); i!=values.cend(); ++i) r.metrics.append({i.key(),p,QFileInfo(p).canonicalFilePath(),i.key()==QStringLiteral("battery_power_w") ? MetricUnit::Watts : MetricUnit::Percent,i.value()});
    return r;
}

// Shared display slots for Home and both D-Bus APIs. CLOCK_BOOTTIME includes
// suspend. CPU fan guard and direct battery/transaction reads remain independent.
#ifdef CENTURION_HOME_TEST
extern telemetry::Tick testClock;
extern std::function<PresentationReading(PresentationMetric)> testReader;
#endif
telemetry::Tick presentationClock() {
#ifdef CENTURION_HOME_TEST
    return testClock;
#endif
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) == 0)
        return std::chrono::duration_cast<telemetry::Tick>(std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec));
    return std::chrono::duration_cast<telemetry::Tick>(std::chrono::steady_clock::now().time_since_epoch());
}
qint64 suspendOffsetNs() {
#ifdef CENTURION_HOME_TEST
    extern qint64 testSuspend;
    return testSuspend;
#endif
    timespec before{}, boot{}, after{};
    if (::clock_gettime(CLOCK_MONOTONIC, &before) != 0 ||
        ::clock_gettime(CLOCK_BOOTTIME, &boot) != 0 ||
        ::clock_gettime(CLOCK_MONOTONIC, &after) != 0) return -1;
    const auto ns = [](const timespec &t) { return qint64(t.tv_sec) * 1000000000LL + t.tv_nsec; };
    const auto samplingNs = ns(after) - ns(before);
    // A deschedule or suspend between the clock reads makes this sample ambiguous.
    if (samplingNs < 0 || samplingNs > 10000000) return -1;
    return std::max(0LL, ns(boot) - ns(before) - samplingNs / 2);
}

bool sameAwakePeriod(qint64 before, qint64 after) {
    // Each offset sample has at most 5 ms uncertainty.
    return before >= 0 && after >= 0 && std::abs(after - before) <= 10000000;
}

bool PresentationReading::fresh() const {
    if (!telemetry::freshAt(quality, captured, ttl, presentationClock())) return false;
    if (suspendNs && !sameAwakePeriod(*suspendNs, suspendOffsetNs())) return false;
    for (const auto &source : sources)
        if (sensorincarnation::identify(source.path.constData(), source.directory) != source.identity) return false;
    return true;
}
static auto acquireDisplay(std::optional<PresentationReading> (*reader)()) {
    const auto offset = suspendOffsetNs();
    auto reading = reader();
    if (reading) reading->suspendNs = offset;
    return reading;
}

static std::optional<PresentationReading> read_cpuPackagePower();

#define DISPLAY_SENSOR(name, lifetime) \
    static PresentationReading name##Presentation() { \
        static telemetry::Slot<PresentationReading> slot; \
        const auto sample = slot.read(telemetry::Tick(lifetime), presentationClock, [] { return acquireDisplay(read_##name); }); \
        auto value = sample.value.value_or(PresentationReading{}); \
        static const auto boot = rd(QStringLiteral("/proc/sys/kernel/random/boot_id")).value_or(QString()); \
        value.bootId = boot; value.generation = sample.generation; \
        value.quality = sample.quality; value.captured = sample.captured; value.ttl = telemetry::Tick(lifetime); \
        return value; \
    } \
    Opt name() { const auto value = name##Presentation(); return value.fresh() ? value.text : Opt{}; }
DISPLAY_SENSOR(cpuTemp, 1500)
DISPLAY_SENSOR(fans, 1500)
DISPLAY_SENSOR(storage, 1500)
DISPLAY_SENSOR(power, 1500)
DISPLAY_SENSOR(igpu, 1500)
DISPLAY_SENSOR(battery, 2000)
DISPLAY_SENSOR(cpuPackagePower, 1000)
#undef DISPLAY_SENSOR

PresentationReading presentationReading(PresentationMetric metric) {
#ifdef CENTURION_HOME_TEST
    if (testReader) return testReader(metric);
#endif
    switch (metric) {
    case PresentationMetric::CpuTemp: return cpuTempPresentation();
    case PresentationMetric::Fans: return fansPresentation();
    case PresentationMetric::Storage: return storagePresentation();
    case PresentationMetric::Power: return powerPresentation();
    case PresentationMetric::Igpu: return igpuPresentation();
    case PresentationMetric::Battery: return batteryPresentation();
    case PresentationMetric::PackagePower: return cpuPackagePowerPresentation();
    }
    return {};
}

QMap<QString, QString> PresentationSnapshot::text() const {
    QMap<QString, QString> result;
    for (const auto &[key, reading] : readings)
        if (reading.fresh() && reading.text && !reading.text->isEmpty()) result.insert(key, *reading.text);
    return result;
}
QMap<QString, double> PresentationSnapshot::values() const {
    QMap<QString, double> result;
    for (const auto &entry : readings) {
        const auto &reading = entry.second;
        if (reading.fresh()) for (auto i = reading.values.cbegin(); i != reading.values.cend(); ++i) result.insert(i.key(), i.value());
    }
    return result;
}
PresentationSnapshot presentationSnapshot() {
    return {{
        {QStringLiteral("cpu"), cpuTempPresentation()}, {QStringLiteral("fans"), fansPresentation()},
        {QStringLiteral("storage"), storagePresentation()}, {QStringLiteral("power"), powerPresentation()},
        {QStringLiteral("igpu"), igpuPresentation()}, {QStringLiteral("battery"), batteryPresentation()}}};
}
QMap<QString, double> sensorValues() { return presentationSnapshot().values(); }

QList<TemperatureSensor> temperatureSensors() {
    QList<TemperatureSensor> out;
    const auto cs = chips();
    QHash<QString, int> sameName;
    for (const Chip &c : cs) if (!c.temp.isEmpty()) ++sameName[c.name()];
    for (const Chip &c : cs) {
        if (c.temp.isEmpty()) continue;
        const auto name = c.name();
        if (name.isEmpty()) continue;
        // hwmonN is renumbered at boot; the device it hangs off is not.
        QString device = c.canonical.section('/', 0, -2);
        if (device.endsWith(QLatin1String("/hwmon"))) device.chop(6);
        QString hardware = name;
        if (sameName.value(name) > 1) hardware += QStringLiteral(" (%1)").arg(device.section('/', -1));
        const bool readable = presentationHwmonAllowed(c);
        for (const auto &f : c.temp) {
            const auto text = readable ? f.label().text : QString{};
            TemperatureSensor t{device + '/' + name + QStringLiteral("/temp") + QString::number(f.index), hardware,
                                text.isEmpty() ? QStringLiteral("temp%1").arg(f.index) : text, std::nullopt};
            if (readable)
                if (auto v = chipRead(c, f.path)) t.celsius = *v / 1000.0;
            out.append(t);
        }
    }
    return out;
}

static std::optional<PresentationReading> read_cpuPackagePower() {
    // energy_uj is a free-running counter: power = Δenergy / Δt between two polls.
    struct Sample {
        sensorincarnation::Identity zone, counter;
        long long uj;
        telemetry::Tick time;
        qint64 suspendNs;
    };
    static QMutex mu;
    const QMutexLocker lock(&mu);
    static QHash<QString, Sample> last;
    QHash<QString, Sample> next;
    const auto zones = cachedDirs(QStringLiteral("/sys/class/powercap"), [](const QString &, const QString &e) {
        if (e.count(':') < 1 || e.count(':') > 2) return false;  // intel-rapl:0 (package), intel-rapl:0:0 (core)
        // intel-rapl-mmio mirrors the MSR package counter; showing both reads as two packages.
        return !(e.startsWith(QLatin1String("intel-rapl-mmio")) && QDir(QStringLiteral("/sys/class/powercap")).exists(QStringLiteral("intel-rapl:0")));
    });
    QStringList l;
    PresentationReading reading;
    for (const auto &entry : zones) {
        const QString &p = entry.path;
        const QString input = p + "/energy_uj";
        const auto bytes = QFile::encodeName(input);
        const auto counter = sensorincarnation::identify(bytes.constData(), false);
        if (!counter) continue;
        const auto offset = suspendOffsetNs();
        const auto uj = rdInt(input);
        const auto now = presentationClock();
        const auto name = rd(p + "/name");
        if (!uj || *uj < 0 || !name || !entry.current() ||
            sensorincarnation::identify(bytes.constData(), false) != counter ||
            !sameAwakePeriod(offset, suspendOffsetNs())) continue;

        const auto prev = last.constFind(p);
        const auto label = name->section('-', 0, 0);
        if (prev == last.cend() || prev->zone != entry.identity || prev->counter != *counter ||
            !sameAwakePeriod(prev->suspendNs, offset) || *uj < prev->uj || now < prev->time) {
            l << QStringLiteral("%1 …").arg(label);
        } else if (now > prev->time) {
            const double w = double(*uj - prev->uj) / double((now - prev->time).count()) / 1000.0;
            if (label == QLatin1String("package") && !reading.packageWatts)
                reading.packageWatts = w;
            l << QStringLiteral("%1 %2 W").arg(label, QString::number(w, 'f', 1));
        }
        reading.sources.append({QFile::encodeName(p), entry.identity, true});
        reading.sources.append({bytes, *counter, false});
        next.insert(p, Sample{entry.identity, *counter, *uj, now, offset});
    }
    // A missing or unreadable counter breaks continuity even if it comes
    // back with the same identity on the next poll.
    last = std::move(next);
    if (l.isEmpty()) return std::nullopt;
    reading.text = joined(l);
    return reading;
}

Opt memoryTemps() {
    // SPD hub (DDR5 spd5118) / thermal sensor (DDR4 jc42) on each module: a few SMBus bytes, no device wakes.
    QStringList l;
    int n = 0;
    for (const Chip &c : chips()) {
        if (c.name() != QLatin1String("spd5118") && c.name() != QLatin1String("jc42")) continue;
        ++n;
        if (!chipCurrent(c)) continue;
        if (auto t = chipTemp(c)) l << QStringLiteral("DIMM %1 %2°C").arg(n).arg(*t, 0, 'f', 0);
    }
    if (l.isEmpty()) return std::nullopt;
    return l.join(SEP);
}

Opt usbcInputs() {
    const auto ports = cachedDirs(QStringLiteral("/sys/class/power_supply"), [](const QString &, const QString &e) {
        return e.startsWith(QLatin1String("ucsi-source-psy"));
    });
    QStringList l;
    bool any = false;
    for (const auto &entry : ports) {
        const QString &p = entry.path;
        const QString e = p.section('/', -1);
        any = true;
        if (rdInt(p + "/online").value_or(0) != 1) continue;
        const auto uv = rdInt(p + "/voltage_now"), ua = rdInt(p + "/current_now"), max = rdInt(p + "/current_max");
        const QString port = QStringLiteral("Port %1").arg(e.section(':', -1).toInt());
        // current_max: what the charger agreed to deliver (USB PD contract), so "of N W" is the charger's limit at this voltage.
        const QString limit = uv && max && *uv > 0 && *max > 0 ? QStringLiteral(" of %1 W").arg(*uv / 1e6 * (*max / 1e6), 0, 'f', 0) : QString();
        if (uv && ua && *uv > 0 && *ua > 0)
            l << QStringLiteral("%1 %2 W%3 (%4 V)").arg(port).arg(*uv / 1e6 * (*ua / 1e6), 0, 'f', 1).arg(limit).arg(*uv / 1e6, 0, 'f', 0);
        else if (!limit.isEmpty())
            l << port + QStringLiteral(" connected, up to") + limit.mid(3);
        else
            l << port + QStringLiteral(" connected");
    }
    if (!any) return std::nullopt;  // no UCSI at all: row hidden
    return l.isEmpty() ? Opt(QStringLiteral("none")) : joined(l);
}

Opt gpuMode() {
    // Display-class PCI functions: an AMD one next to the NVIDIA one = hybrid.
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    // iGPU = an AMD *or* Intel display function (Legion/LOQ ship both CPU vendors).
    bool igpu = false, nv = false;
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        const QString p = d.filePath(e);
        if (!rd(p + "/class").value_or(QString()).startsWith(QStringLiteral("0x03"))) continue;
        const QString v = rd(p + "/vendor").value_or(QString());
        igpu |= v == QStringLiteral("0x1002") || v == QStringLiteral("0x8086");
        nv |= v == QStringLiteral("0x10de");
    }
    if (igpu && nv) return QStringLiteral("Hybrid (iGPU + dGPU)");
    if (nv) return QStringLiteral("dGPU only (MUX) — iGPU disabled in firmware");
    return std::nullopt;
}

Opt parseGpuName(const QByteArray &out) {
    const QString first = QString::fromUtf8(out).trimmed().section('\n', 0, 0).trimmed();
    return first.isEmpty() ? Opt() : Opt(first);
}

Opt parseGpuLive(const QByteArray &out) {
    const QStringList parts = QString::fromUtf8(out).trimmed().section('\n', 0, 0).split(',');
    if (parts.size() < 4) return std::nullopt;
    const char *suffix[] = {"°C", "W", "MHz", "% util"};
    QStringList b;
    for (int i = 0; i < 4; ++i)
        if (const QString v = parts[i].trimmed(); !v.isEmpty() && !v.contains("N/A")) b << v + QString::fromUtf8(suffix[i]);
    return joined(b);
}


static QString trimmed(const QString &p) { return rd(p).value_or(QString()).trimmed(); }

Opt schedulerSummary() {
    QStringList b;
    utsname u{};
    const QString ver = uname(&u) == 0 ? QString::fromUtf8(u.version) : QString();
    // 6.6 replaced CFS with EEVDF; BORE (CachyOS) is a layer on top of it, switched by this sysctl.
    b << QStringLiteral("EEVDF");
    if (QFile::exists(QStringLiteral("/proc/sys/kernel/sched_bore")))
        b.last() += trimmed(QStringLiteral("/proc/sys/kernel/sched_bore")) == QLatin1String("1") ? QStringLiteral(" + BORE")
                                                                                                    : QStringLiteral(" (BORE off)");
    for (const char *m : {"PREEMPT_RT", "PREEMPT_DYNAMIC", "PREEMPT_LAZY", "PREEMPT"})
        if (ver.contains(QLatin1String(m))) { b << QString::fromLatin1(m); break; }
    if (QDir(QStringLiteral("/sys/kernel/sched_ext")).exists()) b << QStringLiteral("sched_ext");
    return joined(b);
}

Opt cpuLayout() {
    const QString base = QStringLiteral("/sys/devices/system/cpu/");
    QSet<QString> cores;
    int threads = 0;
    QMap<QString, long long> l3;  // shared_cpu_list -> KiB, one entry per cache domain
    for (const QString &e : QDir(base).entryList({QStringLiteral("cpu[0-9]*")}, QDir::Dirs)) {
        const QString d = base + e;
        if (rd(d + QStringLiteral("/online")).value_or(QStringLiteral("1")).trimmed() == QLatin1String("0")) continue;
        ++threads;
        cores << trimmed(d + QStringLiteral("/topology/physical_package_id")) + ':' + trimmed(d + QStringLiteral("/topology/core_id"));
        for (const QString &c : QDir(d + QStringLiteral("/cache")).entryList({QStringLiteral("index[0-9]*")}, QDir::Dirs)) {
            const QString cd = d + QStringLiteral("/cache/") + c;
            if (trimmed(cd + QStringLiteral("/level")) != QLatin1String("3")) continue;
            QString sz = trimmed(cd + QStringLiteral("/size"));
            const bool m = sz.endsWith('M');
            sz.chop(1);
            l3.insert(trimmed(cd + QStringLiteral("/shared_cpu_list")), sz.toLongLong() * (m ? 1024 : 1));
        }
    }
    if (threads == 0) return std::nullopt;
    QStringList b{QStringLiteral("%1C/%2T").arg(cores.size()).arg(threads)};
    const QString smt = trimmed(base + QStringLiteral("smt/control"));
    if (!smt.isEmpty()) b << QStringLiteral("SMT ") + smt;
    if (!l3.isEmpty()) {
        QStringList sizes;
        for (long long kib : l3) sizes << QStringLiteral("%1 MiB").arg(kib / 1024);
        b << QStringLiteral("L3 ") + sizes.join(QStringLiteral(" + "));
    }
    return joined(b);
}

Opt cpuPowerSummary() {
    const QString pol = QStringLiteral("/sys/devices/system/cpu/cpufreq/policy0/");
    QStringList b;
    const QString drv = trimmed(pol + QStringLiteral("scaling_driver"));
    if (drv.isEmpty()) return std::nullopt;
    b << drv;
    if (const QString g = trimmed(pol + QStringLiteral("scaling_governor")); !g.isEmpty()) b << g;
    if (const QString e = trimmed(pol + QStringLiteral("energy_performance_preference")); !e.isEmpty()) b << QStringLiteral("EPP ") + e;
    QString boost = trimmed(QStringLiteral("/sys/devices/system/cpu/cpufreq/boost"));
    if (!boost.isEmpty()) b << QStringLiteral("boost ") + (boost == QLatin1String("1") ? QStringLiteral("on") : QStringLiteral("off"));
    return joined(b);
}

Opt ccdPowerSummary() {
    const QString base = QStringLiteral("/sys/devices/system/cpu/");
    if (!isAmd()) return {};
    if (!QFileInfo::exists(base + QStringLiteral("cpufreq/policy0/scaling_driver"))) return {};

    static thread_local ryzen::Layout layout;
    static thread_local QElapsedTimer refreshed;
    static thread_local QString online;
    const QString current = trimmed(base + QStringLiteral("online"));
    if (!refreshed.isValid() || refreshed.elapsed() >= 5000 || online != current) {
        layout = ryzen::detect();
        online = current;
        refreshed.start();
    }
    if (layout.ccdCount < 2) return {};

    const auto distinct = [&](const QSet<QString> &values) {
        if (values.isEmpty() || values.contains(QString())) return QCoreApplication::translate("sysinfo", "Unknown");
        return values.size() == 1 ? *values.cbegin() : QCoreApplication::translate("sysinfo", "Mixed");
    };
    QStringList lines;
    for (auto it = layout.cores.cbegin(); it != layout.cores.cend(); ++it) {
        const QString label = QStringLiteral("CCD%1").arg(it.key());
        if (layout.parked.contains(it.key())) {
            lines << QCoreApplication::translate("sysinfo", "%1 · Parked").arg(label);
            continue;
        }
        QSet<QString> policies;
        for (const auto &core : *it)
            for (int cpu : core.cpus) {
                const QString path = QFileInfo(base + QStringLiteral("cpu%1/cpufreq").arg(cpu)).canonicalFilePath();
                if (!path.isEmpty()) policies.insert(path + QLatin1Char('/'));
            }
        QSet<QString> epp, boost;
        QList<qlonglong> caps;
        for (const QString &p : policies) {
            const QString preference = trimmed(p + QStringLiteral("energy_performance_preference"));
            epp.insert(preference);
            const QString b = trimmed(p + QStringLiteral("boost"));
            if (b == QLatin1String("1")) boost.insert(QCoreApplication::translate("sysinfo", "On"));
            else if (b == QLatin1String("0")) boost.insert(QCoreApplication::translate("sysinfo", "Off"));
            else boost.insert(QString());
            if (const qlonglong cap = trimmed(p + QStringLiteral("scaling_max_freq")).toLongLong(); cap > 0) caps.append(cap);
        }
        QString cap = QCoreApplication::translate("sysinfo", "Unknown");
        const QLocale locale;
        if (!caps.isEmpty() && caps.size() == policies.size()) {
            const auto [min, max] = std::minmax_element(caps.cbegin(), caps.cend());
            const auto ghz = [&](qlonglong kHz) { return locale.toString(double(kHz) / 1000000., 'f', 2); };
            cap = *min == *max ? QCoreApplication::translate("sysinfo", "%1 GHz").arg(ghz(*max)) : QCoreApplication::translate("sysinfo", "%1–%2 GHz").arg(ghz(*min), ghz(*max));
        }
        lines << QCoreApplication::translate("sysinfo", "%1 · EPP %2 · Boost %3 · cap %4").arg(label, distinct(epp), distinct(boost), cap);
    }
    return lines.isEmpty() ? Opt{} : Opt{lines.join(QLatin1Char('\n'))};
}

Opt memoryPolicy() {
    QStringList b;
    const QString thp = trimmed(QStringLiteral("/sys/kernel/mm/transparent_hugepage/enabled"));
    const int o = thp.indexOf('['), c = thp.indexOf(']');
    if (o >= 0 && c > o) b << QStringLiteral("THP ") + thp.mid(o + 1, c - o - 1);
    if (const QString sw = trimmed(QStringLiteral("/proc/sys/vm/swappiness")); !sw.isEmpty()) b << QStringLiteral("swappiness ") + sw;
    int zram = 0;
    for (const QString &l : rd(QStringLiteral("/proc/swaps")).value_or(QString()).split('\n'))
        if (l.startsWith(QLatin1String("/dev/zram"))) ++zram;
    if (zram) b << QStringLiteral("zram %1").arg(zram);
    return joined(b);
}

} // namespace sysinfo
