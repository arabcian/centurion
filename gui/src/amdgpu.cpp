#include "amdgpu.h"
#include "platformprofile.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>
#include <sys/stat.h>

namespace amdgpu {

QByteArray readFile(const QString &path) {
    QByteArray b = pp::readRaw(path).value_or(QByteArray());
    b.replace('\0', "");  // several SMUs pad their tables with NULs
    return b;
}
static QString text(const QString &p) { return QString::fromUtf8(readFile(p)).trimmed(); }
static std::optional<qint64> integer(const QString &p) {
    bool ok = false;
    const qint64 v = text(p).toLongLong(&ok);
    return ok ? std::optional(v) : std::nullopt;
}

/// Signed integers in a line, in order ("-450mv  0mv" → -450, 0).
static QList<int> numbers(const QString &s) {
    static const QRegularExpression re(QStringLiteral("-?\\d+"));
    QList<int> out;
    for (auto it = re.globalMatch(s); it.hasNext();) out << it.next().captured().toInt();
    return out;
}

static QString incarnation(const QString &path) {
    struct stat st{};
    if (path.isEmpty() || ::stat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISDIR(st.st_mode)) return {};
    return QStringLiteral("%1:%2").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino));
}

QList<Card> cards() {
    QList<Card> out;
    // Dev aid (like CENTURION_FWATTR_BASE): CENTURION_AMDGPU_DRM=<dir with cardN/device> for screenshots and tests.
    const QDir drm(qEnvironmentVariableIsSet("CENTURION_AMDGPU_DRM") ? qEnvironmentVariable("CENTURION_AMDGPU_DRM")
                                                               : QStringLiteral("/sys/class/drm"));
    static const QRegularExpression cardRe(QStringLiteral("^card\\d+\\z"));
    for (const QString &n : drm.entryList(QDir::Dirs | QDir::System | QDir::NoDotAndDotDot, QDir::Name)) {
        if (!cardRe.match(n).hasMatch()) continue;
        const QString dev = drm.filePath(n) + QStringLiteral("/device");
        if (QFileInfo(QFileInfo(dev + QStringLiteral("/driver")).symLinkTarget()).fileName() != QLatin1String("amdgpu")) continue;
        Card c;
        c.name = n;
        c.dev = dev;
        c.devicePath = QFileInfo(dev).canonicalFilePath();
        c.incarnation = incarnation(c.devicePath);
        for (const QString &h : QDir(dev + QStringLiteral("/hwmon")).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            if (text(dev + "/hwmon/" + h + "/name") == QLatin1String("amdgpu")) { c.hwmon = dev + "/hwmon/" + h; break; }
        c.pciId = text(dev + "/vendor").mid(2) + ':' + text(dev + "/device").mid(2);
        if (c.pciId.endsWith(':')) c.pciId.chop(1);
        // The driver gives only APUs a northbridge voltage sensor (amdgpu_pm.c: "only APUs … have vddnb"). The size of the
        // memory says little: firmware can set aside many GiB for an APU, and there are 2 GiB cards without a power limit.
        const qint64 vram = integer(dev + "/mem_info_vram_total").value_or(0);
        c.integrated = c.hwmon.isEmpty() ? vram > 0 && vram <= (qint64(2) << 30)
                                         : text(c.hwmon + "/in1_label") == QLatin1String("vddnb");
        QString product = text(dev + "/product_name");
        if (product.isEmpty()) product = c.integrated ? QStringLiteral("Integrated Radeon") : QStringLiteral("Radeon");
        c.label = QStringLiteral("%1  ·  %2  ·  %3").arg(product, c.pciId, n);
        out << c;
    }
    return out;
}

std::optional<quint64> featureMask() {
    const QString s = text(QStringLiteral("/sys/module/amdgpu/parameters/ppfeaturemask"));
    if (s.isEmpty()) return std::nullopt;
    bool ok = false;
    const quint64 v = s.startsWith(QLatin1String("0x")) ? s.mid(2).toULongLong(&ok, 16) : s.toULongLong(&ok, 0);
    return ok ? std::optional(v) : std::nullopt;
}

std::optional<int> Od::sclkAt(int idx) const {
    for (const State &s : sclk) if (s.index == idx) return s.mhz;
    return std::nullopt;
}
std::optional<int> Od::mclkAt(int idx) const {
    for (const State &s : mclk) if (s.index == idx) return s.mhz;
    return std::nullopt;
}

Od parseOd(const QByteArray &raw) {
    Od t;
    QString section;
    for (QString line : QString::fromUtf8(raw).split('\n')) {
        line = line.trimmed();
        if (line.isEmpty()) continue;
        if (line.startsWith(QLatin1String("OD_")) && line.endsWith(':')) { section = line.chopped(1); continue; }
        const int colon = line.indexOf(':');
        if (section == QLatin1String("OD_SCLK") || section == QLatin1String("OD_MCLK") || section == QLatin1String("OD_VDDC_CURVE")) {
            bool ok = false;
            const int idx = line.left(colon).trimmed().toInt(&ok);
            const QList<int> v = numbers(line.mid(colon + 1));
            if (colon < 0 || !ok || v.isEmpty()) continue;
            const State s{idx, v[0], v.size() > 1 ? v[1] : -1};
            if (section == QLatin1String("OD_SCLK")) t.sclk << s;
            else if (section == QLatin1String("OD_MCLK")) t.mclk << s;
            else if (s.mv >= 0) t.curve << s;
        } else if (section == QLatin1String("OD_SCLK_OFFSET") || section == QLatin1String("OD_VDDGFX_OFFSET")) {
            const QList<int> v = numbers(line);
            if (v.isEmpty()) continue;
            (section == QLatin1String("OD_SCLK_OFFSET") ? t.sclkOffset : t.voltageOffset) = v[0];
        } else if (section == QLatin1String("OD_RANGE") && colon > 0) {
            const QList<int> v = numbers(line.mid(colon + 1));
            if (v.size() >= 2) t.ranges.insert(line.left(colon).trimmed(), {v[0], v[1]});
        }
    }
    const bool perState = std::any_of(t.sclk.cbegin(), t.sclk.cend(), [](const State &s) { return s.mv >= 0; });
    t.kind = t.sclkOffset ? Od::Offset : !t.curve.isEmpty() ? Od::Curve : perState ? Od::PerState
           : !t.sclk.isEmpty() ? Od::MinMax : t.voltageOffset ? Od::VoltageOnly : Od::None;
    return t;
}

QList<Profile> parseProfiles(const QByteArray &raw) {
    // "  1 3D_FULL_SCREEN *:" (Polaris) / " 0 BOOTUP_DEFAULT*:" (Navi+)
    static const QRegularExpression re(QStringLiteral("^\\s*(\\d+)\\s+([A-Z0-9_]+)\\s*(\\*?)\\s*:"));
    // Some SMU 13 parts (RX 7700S) print one header row of "<index> <NAME>[*]" pairs above a per-parameter table, with
    // no ':' anywhere in it. Same rules as parse_profiles() in crates/centurion-helpers/src/amdgpu.rs.
    static const QRegularExpression header(QStringLiteral("^\\s*\\d+\\s+[A-Z0-9_]+\\*?(\\s+\\d+\\s+[A-Z0-9_]+\\*?)+\\s*$"));
    static const QRegularExpression pair(QStringLiteral("(\\d+)\\s+([A-Z0-9_]+)(\\*?)"));
    QList<Profile> out;
    const QStringList lines = QString::fromUtf8(raw).split('\n');
    for (const QString &l : lines) {
        if (l.count('*') > 1 || !header.match(l).hasMatch()) continue;
        for (auto it = pair.globalMatch(l); it.hasNext();) {
            const auto m = it.next();
            out << Profile{m.captured(1).toInt(), m.captured(2), !m.captured(3).isEmpty()};
        }
        return out;
    }
    for (const QString &l : lines)
        if (const auto m = re.match(l); m.hasMatch()) out << Profile{m.captured(1).toInt(), m.captured(2), !m.captured(3).isEmpty()};
    return out;
}

std::optional<FanValue> parseFanValue(const QByteArray &raw) {
    QStringList l;
    for (const QString &s : QString::fromUtf8(raw).split('\n')) if (!s.trimmed().isEmpty()) l << s.trimmed();
    const int r = l.indexOf(QStringLiteral("OD_RANGE:"));
    if (l.size() < 2 || r < 0 || r + 1 >= l.size()) return std::nullopt;
    const QList<int> v = numbers(l[1]), range = numbers(l[r + 1].section(':', 1));
    if (v.isEmpty() || range.size() < 2) return std::nullopt;
    return FanValue{v[0], range[0], range[1]};
}

std::optional<FanCurve> parseFanCurve(const QByteArray &raw) {
    FanCurve c;
    bool inRange = false, t = false, s = false;
    for (QString l : QString::fromUtf8(raw).split('\n')) {
        l = l.trimmed();
        if (l == QLatin1String("OD_RANGE:")) { inRange = true; continue; }
        if (l.isEmpty() || l.endsWith(':')) continue;
        const QList<int> v = numbers(l.section(':', 1));
        if (v.size() < 2) continue;
        if (!inRange) c.points << QPair<int, int>{v[0], v[1]};
        else if (l.contains(QLatin1String("temp"))) { c.temp = {v[0], v[1]}; t = true; }
        else if (l.contains(QLatin1String("speed"))) { c.speed = {v[0], v[1]}; s = true; }
    }
    return t && s && !c.points.isEmpty() ? std::optional(c) : std::nullopt;
}

static const std::pair<const char *, const char *> FAN_FILES[] = {
    {"zero_rpm", "fan_zero_rpm_enable"}, {"zero_rpm_stop", "fan_zero_rpm_stop_temperature"},
    {"min_pwm", "fan_minimum_pwm"}, {"target_temp", "fan_target_temperature"},
    {"acoustic_limit", "acoustic_limit_rpm_threshold"}, {"acoustic_target", "acoustic_target_rpm_threshold"},
};

Snapshot read(const Card &c) {
    Snapshot s;
    const QString od = c.dev + QStringLiteral("/pp_od_clk_voltage");
    s.odFilePresent = QFile::exists(od);
    s.od = parseOd(readFile(od));
    s.perfLevel = text(c.dev + "/power_dpm_force_performance_level");
    s.profiles = parseProfiles(readFile(c.dev + "/pp_power_profile_mode"));
    if (!c.hwmon.isEmpty()) {
        auto w = [&](const char *f) -> std::optional<double> {
            if (auto v = integer(c.hwmon + '/' + QLatin1String(f))) return *v / 1e6;
            return std::nullopt;
        };
        s.capW = w("power1_cap"); s.capMinW = w("power1_cap_min");
        s.capMaxW = w("power1_cap_max"); s.capDefaultW = w("power1_cap_default");
    }
    const QString fan = c.dev + QStringLiteral("/gpu_od/fan_ctrl/");
    for (const auto &[key, file] : FAN_FILES)
        if (auto v = parseFanValue(readFile(fan + QLatin1String(file)))) s.fan.insert(QLatin1String(key), *v);
    s.fanCurve = parseFanCurve(readFile(fan + QStringLiteral("fan_curve")));
    return s;
}

bool sameDevice(const Card &c) {
    if (c.devicePath.isEmpty() || c.incarnation.isEmpty() || QFileInfo(c.dev).canonicalFilePath() != c.devicePath ||
        incarnation(c.devicePath) != c.incarnation) return false;
    if (QFileInfo(QFileInfo(c.dev + "/driver").symLinkTarget()).fileName() != QLatin1String("amdgpu")) return false;
    const auto vendor = text(c.dev + "/vendor"), device = text(c.dev + "/device");
    return !vendor.isEmpty() && !device.isEmpty() && vendor.mid(2) + ':' + device.mid(2) == c.pciId &&
        QFileInfo(c.dev).canonicalFilePath() == c.devicePath && incarnation(c.devicePath) == c.incarnation;
}

bool runtimeActive(const Card &c) {
    return sameDevice(c) && text(c.dev + "/power/runtime_status") == QLatin1String("active");
}

std::optional<std::vector<topologyfields::Dpm>> readDpm(const Card &c, bool memory) {
    // No explicit wake or power-state changes. A runtime transition may race a read;
    // discard results if status/identity no longer match after it.
    if (!runtimeActive(c)) return {};
    const auto raw = readFile(c.dev + (memory ? "/pp_dpm_mclk" : "/pp_dpm_sclk"));
    if (raw.size() >= 65536 || !runtimeActive(c)) return {};
    return topologyfields::dpm(std::string_view(raw.constData(), size_t(raw.size())));
}

Live readLive(const Card &c) {
    Live l;
    auto i = [](const QString &p) -> std::optional<int> { if (auto v = integer(p)) return int(*v); return std::nullopt; };
    l.busy = i(c.dev + "/gpu_busy_percent");
    if (c.hwmon.isEmpty()) return l;
    // hwmon inputs are matched by label: the numbering differs between dGPUs and
    // APUs. Labels are fixed for the hwmon device's lifetime, so the listing and
    // the label reads happen once per hwmon path (GUI thread only), not per 1.5 s poll.
    static QHash<QString, QList<QPair<QString, QString>>> labelCache;  // hwmon → (label, input)
    auto it = labelCache.constFind(c.hwmon);
    if (it == labelCache.constEnd()) {
        QList<QPair<QString, QString>> found;
        const QDir h(c.hwmon);
        for (const QString &f : h.entryList({QStringLiteral("*_label")}, QDir::Files | QDir::System))
            found.append({text(h.filePath(f)), h.filePath(f.chopped(6) + QStringLiteral("_input"))});
        if (!found.isEmpty()) it = labelCache.insert(c.hwmon, found);  // empty: retried next poll (driver still probing)
    }
    const QList<QPair<QString, QString>> none;
    for (const auto &[label, input] : (it == labelCache.constEnd() ? none : *it)) {
        if (label == QLatin1String("sclk")) { if (auto v = integer(input)) l.sclk = int(*v / 1000000); }
        else if (label == QLatin1String("mclk")) { if (auto v = integer(input)) l.mclk = int(*v / 1000000); }
        else if (label == QLatin1String("edge")) { if (auto v = integer(input)) l.edgeC = *v / 1000.0; }
        else if (label == QLatin1String("junction")) { if (auto v = integer(input)) l.junctionC = *v / 1000.0; }
        else if (label == QLatin1String("vddgfx")) l.vddgfxMv = i(input);
    }
    for (const char *p : {"power1_average", "power1_input"})
        if (auto v = integer(c.hwmon + '/' + QLatin1String(p))) { l.powerW = *v / 1e6; break; }
    l.fanRpm = i(c.hwmon + "/fan1_input");
    return l;
}

// procfs identifies a process by PID and start time. Names may contain spaces
// or parentheses, so start at the end of the parenthesized comm field.
static QByteArray processStart(const QString &base) {
    const auto stat = readFile(base + QStringLiteral("/stat"));
    const auto end = stat.lastIndexOf(')');
    return end < 0 ? QByteArray() : stat.mid(end + 1).trimmed().split(' ').value(19);
}

static std::optional<quint64> memoryBytes(const QByteArray &field) {
    const auto parts = field.simplified().split(' ');
    bool ok = false;
    const auto value = parts.value(0).toULongLong(&ok);
    const auto unit = parts.value(1);
    if (!ok || parts.size() > 2) return {};
    const quint64 scale = unit.isEmpty() ? 1 : unit == "KiB" ? 1024 : unit == "MiB" ? 1048576 : 0;
    if (!scale || value > std::numeric_limits<quint64>::max() / scale) return {};
    return value * scale;
}

namespace {
using Clock = std::chrono::steady_clock;
struct ClientSample {
    QMap<QString, quint64> counters;
    Clock::time_point at;
};
struct ProcessSample {
    QByteArray start;
    QMap<quint64, ClientSample> clients;
};
using Samples = QMap<QString, ProcessSample>;

std::optional<ProcessSnapshot> scanProcesses(const Card &c, Samples &samples) {
    const auto active = [&c] { return c.integrated ? sameDevice(c) : runtimeActive(c); };
    if (!active()) return {};
    const QByteArray slot = QFileInfo(c.devicePath).fileName().toLatin1();
    QSet<QString> nodes;
    const QDir drm(c.devicePath + QStringLiteral("/drm"));
    for (const auto &node : drm.entryList({QStringLiteral("card*"), QStringLiteral("renderD*")},
                                          QDir::Dirs | QDir::System)) {
        nodes.insert(QStringLiteral("/dev/dri/") + node);
    }
    if (nodes.isEmpty()) return {};

    QElapsedTimer timer;
    timer.start();
    const auto stop = [&timer] { return timer.hasExpired(2000) || QThread::currentThread()->isInterruptionRequested(); };
    ProcessSnapshot result;
    QDirIterator processes(QStringLiteral("/proc"), QDir::Dirs | QDir::NoDotAndDotDot);
    while (processes.hasNext() && !stop()) {
        const QString base = processes.next();
        const QString pid = processes.fileName();
        bool pidOk = false;
        pid.toUInt(&pidOk);
        if (!pidOk) continue;
        const auto start = processStart(base);
        if (start.isEmpty()) continue;
        QHash<quint64, std::optional<quint64>> clients;
        ProcessSample sample{start, {}};
        QDirIterator fds(base + QStringLiteral("/fd"), QDir::Files | QDir::System | QDir::NoDotAndDotDot);
        while (fds.hasNext() && !stop()) {
            const QString fd = fds.next();
            if (!nodes.contains(QFileInfo(fd).symLinkTarget())) continue;
            if (!active()) return {};
            const auto info = readFile(base + QStringLiteral("/fdinfo/") + fds.fileName());
            if (info.size() >= 65536) continue;
            QByteArray driver, device;
            bool clientOk = false;
            quint64 client = 0;
            std::optional<quint64> resident, legacy;
            ClientSample engineSample{{}, Clock::now()};
            for (const auto &line : info.split('\n')) {
                const auto colon = line.indexOf(':');
                if (colon < 0) continue;
                const QByteArray key = line.left(colon), value = line.mid(colon + 1).trimmed();
                if (key == "drm-driver") driver = value;
                else if (key == "drm-pdev") device = value;
                else if (key == "drm-client-id") client = value.toULongLong(&clientOk);
                else if (key == "drm-resident-vram") resident = memoryBytes(value);
                else if (key == "drm-memory-vram") legacy = memoryBytes(value);
                else if (key.startsWith("drm-engine-") && !key.startsWith("drm-engine-capacity-")) {
                    const auto name = key.mid(11);
                    const auto fields = value.simplified().split(' ');
                    bool ok = false;
                    const auto ns = fields.value(0).toULongLong(&ok);
                    if (!name.isEmpty() && name.size() <= 64 && ok && fields.size() == 2 && fields[1] == "ns")
                        engineSample.counters.insert(QString::fromLatin1(name), ns);
                }
            }
            if (driver != "amdgpu" || device != slot || !clientOk) continue;
            // Keep a single coherent observation per DRM client (duplicated FDs
            // must not multiply time). A client with no counters stays visible.
            if (!sample.clients.contains(client)) sample.clients.insert(client, engineSample);
            auto &bytes = clients[client];
            if (const auto value = resident ? resident : legacy)
                bytes = std::max(bytes.value_or(0), *value);
        }
        // A stopped scan may have missed more descriptors from this process.
        if (stop()) break;
        if (clients.isEmpty()) continue;
        const QString name = QString::fromUtf8(readFile(base + QStringLiteral("/comm")).trimmed());
        if (processStart(base) != start) continue;
        std::optional<quint64> total = 0;
        for (const auto &bytes : std::as_const(clients)) {
            if (!bytes || *bytes > std::numeric_limits<quint64>::max() - *total) {
                total.reset();
                break;
            }
            *total += *bytes;
        }
        samples.insert(pid, sample);
        result.processes.append(ProcessVram{pid, name, total, {}});
    }
    result.partial = stop();
    if (!active()) return {};
    std::stable_sort(result.processes.begin(), result.processes.end(), [](const auto &left, const auto &right) {
        return left.residentBytes > right.residentBytes;
    });
    return result;
}

} // namespace

std::optional<ProcessSnapshot> readProcessVram(const Card &c) {
    Samples before, after;
    auto first = scanProcesses(c, before);
    if (!first || first->partial || QThread::currentThread()->isInterruptionRequested()) return first;
    // Sleep in short interruptible slices, never on the GUI thread.
    for (int i = 0; i < 10; ++i) {
        if (QThread::currentThread()->isInterruptionRequested()) return {};
        QThread::msleep(50);
    }
    auto second = scanProcesses(c, after);
    if (!second || second->partial) return second;
    for (auto &entry : second->processes) {
        const auto a = before.constFind(entry.pid), b = after.constFind(entry.pid);
        if (a == before.cend() || b == after.cend() || a->start != b->start ||
            a->clients.keys() != b->clients.keys()) continue;
        QMap<QString, double> usage;
        QSet<QString> invalid;
        for (auto it = b->clients.cbegin(); it != b->clients.cend(); ++it) {
            const auto old = a->clients.constFind(it.key());
            const double elapsed = std::chrono::duration<double, std::nano>(it->at - old->at).count();
            for (auto counter = it->counters.cbegin(); counter != it->counters.cend(); ++counter) {
                const auto prev = old->counters.constFind(counter.key());
                if (elapsed <= 0 || prev == old->counters.cend() || counter.value() < prev.value()) {
                    invalid.insert(counter.key());
                    continue;
                }
                usage[counter.key()] += 100.0 * double(counter.value() - prev.value()) / elapsed;
            }
            for (auto prev = old->counters.cbegin(); prev != old->counters.cend(); ++prev)
                if (!it->counters.contains(prev.key())) invalid.insert(prev.key());
        }
        for (const auto &key : invalid) usage.remove(key);
        entry.engineUsage = usage;
    }
    if (!sameDevice(c) || (!c.integrated && !runtimeActive(c))) return {};
    return second;
}

} // namespace amdgpu
