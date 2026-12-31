// Health Center: GPU drivers, memory, storage, PCIe, desktop, services and device identity
// (features 19–28, 30–36, 38, 51), and the optional commands some of them read.
#include "healthcenter_p.h"

#include "advanceddiagnostics.h"
#include "consolelog.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <cstring>
#include <grp.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace healthcenter {

using Report = diag::Report;  // (also keeps lupdate from taking "diag" for the translation context)

using diag::Level;

// ── Commands ────────────────────────────────────────────────────────────────────────────────────────

struct CommandResult { QString output; bool ok = false; bool truncated = false; };
static CommandResult runCommand(const QString &program, const QStringList &args, int timeoutMs) {
    bool truncated = false;
    const QString executable = QStandardPaths::findExecutable(program);
    if (executable.isEmpty()) return {};
    QByteArray output;
    QProcess p;
    consolelog::watch(&p);
    p.setStandardErrorFile(QProcess::nullDevice());
    // Drain while waiting, including after the retained prefix is full.
    const auto drain = [&] {
        constexpr qsizetype cap = 1 << 20;
        const auto chunk = p.readAllStandardOutput();
        truncated |= chunk.size() > cap - output.size();
        output.append(chunk.constData(), std::min(chunk.size(), cap - output.size()));
    };
    QObject::connect(&p, &QProcess::readyReadStandardOutput, &p, drain);
    p.start(executable, args, QIODevice::ReadOnly);
    if (!p.waitForStarted(timeoutMs)) return {};
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        return {};
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) return {};
    drain();
    return {QString::fromUtf8(output), true, truncated};
}

QString command(const QString &program, const QStringList &args, int timeoutMs) {
    return runCommand(program, args, timeoutMs).output;
}

static const QStringList &serviceUnits() {
    static const QStringList units = {QStringLiteral("centurion-boot-guard"), QStringLiteral("centurion-tune"), QStringLiteral("centurion-netguard"),
                                      QStringLiteral("centurion-calibrate-boot"), QStringLiteral("centurion-intel-uv-daemon"), QStringLiteral("nvcurve-autoload")};
    return units;
}

static bool kscreenSafe(const QString &root) {
    for (const QString &device : dirs(root, QStringLiteral("/sys/bus/pci/devices"))) {
        const QString pci = QStringLiteral("/sys/bus/pci/devices/") + device;
        if (rd(root, pci + QStringLiteral("/vendor"), 20) == QStringLiteral("0x10de")
            && rd(root, pci + QStringLiteral("/class"), 20).startsWith(QStringLiteral("0x03"))
            && rd(root, pci + QStringLiteral("/power/runtime_status"), 20) != QStringLiteral("active"))
            return false;
    }
    return true;
}

static QString readPipeWireTop() {
    return command(QStringLiteral("pw-top"), {QStringLiteral("-b"), QStringLiteral("-n"), QStringLiteral("2")}, 5000);
}

static QString recentEarlyoomLog(const QString &root) {
    for (const QString &name : {QStringLiteral("earlyoom.log"), QStringLiteral("messages"), QStringLiteral("syslog")}) {
        const QString path = root + QStringLiteral("/var/log/") + name;
        if (!QFileInfo(path).isFile()) continue;
        QFile log(path);
        if (!log.open(QIODevice::ReadOnly)) continue;
        const qint64 start = std::max<qint64>(0, log.size() - (256 << 10));
        if (!log.seek(start)) continue;
        QStringList lines;
        auto tail = log.read(256 << 10);
        if (start) tail.remove(0, tail.indexOf('\n') + 1);
        for (const QString &line : QString::fromUtf8(tail).split(QLatin1Char('\n')))
            if (line.contains(QStringLiteral("sending SIG"))
                && (name == QStringLiteral("earlyoom.log") || line.contains(QStringLiteral("earlyoom"))))
                lines << line;
        if (!lines.isEmpty()) return lines.mid(std::max<qsizetype>(0, lines.size() - 200)).join(QLatin1Char('\n'));
    }
    return {};
}

/// Whether journalctl can show this user the system journal: without it, systemd-oomd and earlyoom
/// entries are hidden while journalctl still succeeds with no output.
static QString journalAccess() {
    if (QStandardPaths::findExecutable(QStringLiteral("journalctl")).isEmpty()) return QStringLiteral("no-journalctl");
    if (::geteuid() == 0) return QStringLiteral("yes");
    const int n = ::getgroups(0, nullptr);
    std::vector<gid_t> ids(std::max(n, 0) + 1);
    const int got = ::getgroups(n, ids.data());
    ids.resize(std::max(got, 0));
    ids.push_back(::getegid());
    for (const gid_t id : ids)
        if (const struct group *g = ::getgrgid(id))
            for (const char *name : {"systemd-journal", "adm", "wheel"})
                if (std::strcmp(g->gr_name, name) == 0) return QStringLiteral("yes");
    return QStringLiteral("no-permission");
}

void readCommands(const QString &code, Sources &s) {
    const bool all = code.isEmpty();
    if (all || code == QStringLiteral("HC30")) {
        if (kscreenSafe(s.root))
            s.commands.insert(QStringLiteral("kscreen-doctor"), command(QStringLiteral("kscreen-doctor"), {QStringLiteral("-j")}));
        else
            s.commands.insert(QStringLiteral("kscreen-skipped"), QStringLiteral("dgpu"));
    }
    if (all || code == QStringLiteral("HC34")) s.commands.insert(QStringLiteral("pw-top"), readPipeWireTop());
    const bool systemd = QFileInfo::exists(s.root + QStringLiteral("/run/systemd/system"));
    if (all || code == QStringLiteral("HC17")) {
        if (systemd)
            s.commands.insert(QStringLiteral("power-systemd"), command(QStringLiteral("systemctl"),
                {QStringLiteral("list-units"), QStringLiteral("--type=service"), QStringLiteral("--all"),
                 QStringLiteral("--no-legend"), QStringLiteral("--plain"), QStringLiteral("--no-pager")}));
        else if (QFileInfo::exists(s.root + QStringLiteral("/run/openrc")))
            s.commands.insert(QStringLiteral("power-openrc"), command(QStringLiteral("rc-status"), {QStringLiteral("-s"), QStringLiteral("-C")}));
    }
    if (all || code == QStringLiteral("HC21")) {
        const auto journal = runCommand(QStringLiteral("journalctl"),
            {QStringLiteral("--quiet"), QStringLiteral("--no-pager"), QStringLiteral("-o"), QStringLiteral("json"),
             QStringLiteral("-n"), QStringLiteral("200"), QStringLiteral("-t"), QStringLiteral("systemd-oomd"), QStringLiteral("-t"), QStringLiteral("earlyoom")}, 3000);
        s.commands.insert(QStringLiteral("oom-journal"), journal.output);
        s.commands.insert(QStringLiteral("oom-earlyoom"), recentEarlyoomLog(s.root));
        const auto access = journalAccess();
        s.commands.insert(QStringLiteral("oom-journal-access"), access == QStringLiteral("yes") && (!journal.ok || journal.truncated) ? QStringLiteral("read-failed") : access);
    }
    if ((all || code == QStringLiteral("HC36")) && systemd)
        for (const QString &u : serviceUnits())
            s.commands.insert(QStringLiteral("systemctl:") + u,
                              command(QStringLiteral("systemctl"), {QStringLiteral("show"), u + QStringLiteral(".service"),
                                                                   QStringLiteral("-p"), QStringLiteral("LoadState,ActiveState,SubState,NRestarts,Result,ExecMainStatus,ActiveEnterTimestamp")}));
}

static QJsonArray pressure(const Sources &src) { return src.stores.value(QStringLiteral("pressure-ring")).toObject().value(QStringLiteral("samples")).toArray(); }

static double median(QList<double> v) {
    if (v.isEmpty()) return std::nan("");
    std::sort(v.begin(), v.end());
    return v.at(v.size() / 2);
}

// ── HC19 GPU driver components ─────────────────────────────────────────────────────────────────────────

static Report driverConsistency(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC19"), tr("The NVIDIA kernel module beside the user-space libraries, NVML, the Vulkan driver and the GSP firmware: "
                                                     "versions that do not match. Nothing is loaded and the dGPU is not woken."));
    const QString &root = src.root;
    const QString module = rd(root, QStringLiteral("/sys/module/nvidia/version"), 40);
    const QString drm = rd(root, QStringLiteral("/sys/module/nvidia_drm/version"), 40);
    static const QRegularExpression ver(QStringLiteral(R"(\.so\.(\d+\.\d+(?:\.\d+)?)$)"));
    QMap<QString, QSet<QString>> found;  // component → versions
    const QStringList libDirs = {QStringLiteral("/usr/lib"), QStringLiteral("/usr/lib64"), QStringLiteral("/usr/lib/x86_64-linux-gnu"),
                                 QStringLiteral("/usr/lib32"), QStringLiteral("/usr/lib/i386-linux-gnu")};
    const QList<QPair<QString, QString>> libs = {{QStringLiteral("libnvidia-glcore.so.*"), tr("OpenGL core")},
                                                 {QStringLiteral("libnvidia-ml.so.*"), tr("NVML")},
                                                 {QStringLiteral("libGLX_nvidia.so.*"), tr("GLX")},
                                                 {QStringLiteral("libnvidia-eglcore.so.*"), tr("EGL core")},
                                                 {QStringLiteral("libcuda.so.*"), tr("CUDA")}};
    for (const QString &dir : libDirs) {
        const bool lib32 = dir.contains(QStringLiteral("32")) || dir.contains(QStringLiteral("i386"));
        for (const auto &[pattern, name] : libs)
            for (const QString &f : dirs(root, dir, pattern))
                if (const auto m = ver.match(f); m.hasMatch() && m.captured(1).count(QLatin1Char('.')) >= 1)
                    found[lib32 ? name + tr(" (32-bit)") : name].insert(m.captured(1));
    }
    // Vulkan ICD manifest of the NVIDIA driver: names its library, not a version.
    const QString icdLibrary = tr("Vulkan ICD library");
    for (const QString &dir : {QStringLiteral("/usr/share/vulkan/icd.d"), QStringLiteral("/etc/vulkan/icd.d")})
        for (const QString &f : dirs(root, dir, QStringLiteral("nvidia*.json"))) {
            const QJsonObject icd = QJsonDocument::fromJson(rd(root, dir + QLatin1Char('/') + f, 16384).toUtf8()).object().value(QStringLiteral("ICD")).toObject();
            const QString lib = icd.value(QStringLiteral("library_path")).toString();
            found[icdLibrary].insert(lib.isEmpty() ? tr("(no library_path)") : lib);
        }
    QStringList gsp;
    for (const QString &d : dirs(root, QStringLiteral("/lib/firmware/nvidia"))) if (QFileInfo::exists(root + QStringLiteral("/lib/firmware/nvidia/") + d + QStringLiteral("/gsp_ga10x.bin")) || !dirs(root, QStringLiteral("/lib/firmware/nvidia/") + d, QStringLiteral("gsp*.bin")).isEmpty()) gsp << d;
    diag::Table t;
    t.title = tr("Components");
    t.headers = {tr("Component"), tr("Version"), tr("Matches the kernel module")};
    t.add({tr("Kernel module (nvidia)"), module.isEmpty() ? tr("not loaded") : module, QString()}, module.isEmpty() ? Level::Info : Level::Ok);
    if (!drm.isEmpty()) t.add({tr("Kernel module (nvidia_drm)"), drm, drm == module ? tr("yes") : tr("no")}, drm == module ? Level::Ok : Level::Attention);
    QStringList mismatched;
    for (auto it = found.cbegin(); it != found.cend(); ++it) {
        QStringList v(it.value().cbegin(), it.value().cend());
        std::sort(v.begin(), v.end());
        const bool isLib = it.key() != icdLibrary;
        const bool ok = module.isEmpty() || !isLib || (v.size() == 1 && v.first() == module);
        t.add({it.key(), v.join(QStringLiteral(", ")), !isLib || module.isEmpty() ? QString() : ok ? tr("yes") : tr("no")}, ok ? Level::Ok : Level::Attention);
        if (!ok) mismatched << QStringLiteral("%1 %2").arg(it.key(), v.join(QStringLiteral("/")));
    }
    if (!gsp.isEmpty()) t.add({tr("GSP firmware folders"), gsp.join(QStringLiteral(", ")), gsp.contains(module) || module.isEmpty() ? tr("yes") : tr("no")},
                              gsp.contains(module) || module.isEmpty() ? Level::Ok : Level::Review);
    r.tables << t;
    if (module.isEmpty() && found.isEmpty()) r.add(Level::Info, tr("No NVIDIA driver is installed or loaded"));
    else if (module.isEmpty()) r.add(Level::Info, tr("The NVIDIA kernel module is not loaded"), tr("User-space versions are listed; they are compared once the module loads."));
    else if (!mismatched.isEmpty())
        r.add(Level::Attention, tr("User-space NVIDIA components do not match the %1 kernel module").arg(module), mismatched.join(QStringLiteral("; ")),
              tr("A half-finished driver update: reinstall the driver packages for one version (both 64- and 32-bit) and reboot."));
    else r.add(Level::Ok, tr("All NVIDIA components found match the %1 kernel module").arg(module));
    r.limits << tr("NVML is not called (it would wake the dGPU); its library version stands for it.");
    return r;
}

// ── HC20 memory pressure / HC21 OOM / HC22 zram / HC23 leaks ──────────────────────────────────────────

static Report pressureTimeline(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC20"), tr("RAM, swap, PSI, major page faults and reclaim around stalls and freezes, from the 10-second pressure samples."));
    const QJsonArray ring = pressure(src);
    if (ring.isEmpty()) { r.add(Level::Unknown, tr("No pressure sample saved yet"), tr("Pressure samples are collected by the boot guard or while Centurion runs.")); return r; }
    const qint64 from = ring.first().toObject().value(QStringLiteral("t")).toInteger(), to = ring.last().toObject().value(QStringLiteral("t")).toInteger();
    // Events in the sampled period that stand for a freeze.
    static const QRegularExpression freeze(QStringLiteral(R"(hung_task|blocked for more than|soft lockup|hard LOCKUP|rcu.*stall|Out of memory|oom-kill)"), QRegularExpression::CaseInsensitiveOption);
    QList<qint64> marks;
    for (const diagsrc::LogLine &l : src.events) {
        const qint64 t = lineTime(l);
        if (t >= from && t <= to && sameBoot(l.boot, src.currentBoot) && (l.kind == QStringLiteral("lockup") || l.kind == QStringLiteral("oom"))) marks << t;
    }
    for (const diagsrc::LogLine &l : src.kernel) {
        const qint64 t = lineTime(l);
        if (t >= from && t <= to && sameBoot(l.boot, src.currentBoot) && freeze.match(l.text).hasMatch()) marks << t;
    }
    const qint64 centre = marks.isEmpty() ? 0 : *std::max_element(marks.cbegin(), marks.cend());
    diag::Table t;
    t.title = centre == 0 ? tr("Sampled period (every minute)") : tr("Around the stall at %1").arg(when(centre));
    t.headers = {tr("Time"), tr("Available"), tr("Swap used"), tr("Memory PSI some / full"), tr("IO PSI full"), tr("Major faults"), tr("Reclaim scans")};
    QJsonObject prev;
    int shown = 0;
    double peakFull = std::nan("");
    for (const QJsonValue &v : ring) {
        const QJsonObject o = v.toObject();
        const qint64 ts = o.value(QStringLiteral("t")).toInteger();
        if (centre && std::abs(ts - centre) > 300) continue;
        const double full = o.value(QStringLiteral("mem_full")).toDouble(std::nan(""));
        if (std::isfinite(full)) peakFull = std::isfinite(peakFull) ? std::max(peakFull, full) : full;
        if (!centre && shown && ts - prev.value(QStringLiteral("t")).toInteger() < 60) continue;
        const auto delta = [&](const char *k) {
            const auto key = QLatin1String(k);
            if (!prev.value(key).isDouble() || !o.value(key).isDouble() || ts - prev.value(QStringLiteral("t")).toInteger() > 120) return QStringLiteral("—");
            const double change = o.value(key).toDouble() - prev.value(key).toDouble();
            return change < 0 ? QStringLiteral("—") : QString::number(qint64(change));
        };
        const auto gib = [&](const char *key) {
            const auto value = o.value(QLatin1String(key));
            return value.isDouble() ? fmt(value.toDouble() / 1048576, 1) + QStringLiteral(" GiB") : QStringLiteral("—");
        };
        t.add({QDateTime::fromSecsSinceEpoch(ts).toString(QStringLiteral("HH:mm:ss")), gib("avail_kb"), gib("swap_used_kb"),
               QStringLiteral("%1 / %2").arg(fmt(o.value(QStringLiteral("mem_some")).toDouble(std::nan("")), 1), fmt(full, 1)),
               fmt(o.value(QStringLiteral("io_full")).toDouble(std::nan("")), 1),
               delta("pgmajfault"), delta("pgscan")}, full >= 10 ? Level::Review : Level::Info);
        prev = o;
        ++shown;
    }
    r.tables << t;
    if (!std::isfinite(peakFull)) r.add(Level::Unknown, tr("Memory PSI was unavailable in the selected period"));
    else if (peakFull >= 10)
        r.add(Level::Review, tr("All tasks stalled on memory up to %1 % of the time in the sampled period").arg(fmt(peakFull, 0)),
              tr("Memory PSI \"full\" above 10 % feels like a freeze: the system waits for reclaim and swap."),
              tr("Close the largest programs (Memory leak suspects, HC23), or add zram or swap."));
    else if (!marks.isEmpty()) r.add(Level::Info, tr("Memory pressure was low around the stall"), tr("The stall at %1 is not explained by memory; see Storage stalls (HC25).").arg(when(centre)));
    else r.add(Level::Ok, tr("No memory stall in the sampled period"), tr("%1 – %2.").arg(when(from), when(to)));
    r.limits << tr("The boot guard keeps up to six hours of pressure data. Without it, Centurion keeps one hour while its window is open.");
    return r;
}

static Report oomScope(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC21"), tr("Whether each out-of-memory kill was the whole system running out or a cgroup reaching its own limit, with the process killed."));
    static const QRegularExpression constraint(QStringLiteral(R"(oom-kill:constraint=(\w+)(?:.*?oom_memcg=([^,]+))?.*?task=([^,]+),pid=(\d+))"));
    static const QRegularExpression killed(QStringLiteral(R"((?:Out of memory|Memory cgroup out of memory): Killed process (\d+) \(([^)]+)\).*?anon-rss:(\d+)kB)"));
    diag::Table t;
    t.title = tr("Kills");
    t.headers = {tr("When"), tr("Scope"), tr("Process"), tr("Resident memory")};
    struct Scope { bool memcg = false; QString text; };
    QHash<QString, Scope> scope;  // boot and pid → scope
    int system = 0, cgroup = 0, userspace = 0;
    const auto scopeKey = [](const QString &boot, const QString &pid) { return boot + QLatin1Char('/') + pid; };
    for (const diagsrc::LogLine &l : src.kernel) {
        if (const auto m = constraint.match(l.text); m.hasMatch()) {
            const bool memcg = m.captured(1) == QStringLiteral("CONSTRAINT_MEMCG");
            scope.insert(scopeKey(l.boot, m.captured(4)), {memcg, memcg ? tr("cgroup limit: %1").arg(m.captured(2).isEmpty() ? tr("(unknown)") : m.captured(2)) : tr("whole system")});
        }
        if (const auto m = killed.match(l.text); m.hasMatch()) {
            const Scope saved = scope.take(scopeKey(l.boot, m.captured(1)));
            const bool memcg = l.text.startsWith(QStringLiteral("Memory cgroup")) || saved.memcg;
            const QString sc = saved.text.isEmpty() ? (memcg ? tr("cgroup limit") : tr("whole system")) : saved.text;
            (memcg ? cgroup : system)++;
            t.add({l.time, sc, QStringLiteral("%1 (%2)").arg(m.captured(2), m.captured(1)), fmt(m.captured(3).toDouble() / 1024, 0) + QStringLiteral(" MiB")},
                  memcg ? Level::Info : Level::Review);
        }
    }
    static const QRegularExpression oomd(QStringLiteral(R"(^Killed (.+?) due to (?:memory pressure|memory used|swap used)\b)"));
    static const QRegularExpression earlyoom(QStringLiteral(R"hc(sending (SIGTERM|SIGKILL) to process (\d+) uid \d+ "([^"]+)".*?VmRSS (\d+) MiB)hc"));
    const auto addEarlyoom = [&](const QString &time, const QRegularExpressionMatch &m) {
        t.add({time, tr("earlyoom: %1 sent").arg(m.captured(1)), QStringLiteral("%1 (%2)").arg(m.captured(3), m.captured(2)),
               m.captured(4) + QStringLiteral(" MiB")}, Level::Review);
        ++userspace;
    };
    bool earlyoomJournal = false;
    for (const QString &line : src.commands.value(QStringLiteral("oom-journal")).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const auto entry = QJsonDocument::fromJson(line.toUtf8()).object();
        const QString service = entry.value(QStringLiteral("SYSLOG_IDENTIFIER")).toString();
        const QString message = entry.value(QStringLiteral("MESSAGE")).toString();
        const qint64 stamp = entry.value(QStringLiteral("__REALTIME_TIMESTAMP")).toString().toLongLong() / 1000000;
        const QString time = stamp > 0 ? when(stamp) : QStringLiteral("—");
        if (service == QStringLiteral("systemd-oomd")) {
            if (const auto m = oomd.match(message); m.hasMatch()) {
                t.add({time, tr("systemd-oomd cgroup kill"), m.captured(1), QStringLiteral("—")}, Level::Review);
                ++userspace;
            }
        } else if (service == QStringLiteral("earlyoom")) {
            if (const auto m = earlyoom.match(message); m.hasMatch()) {
                addEarlyoom(time, m);
                earlyoomJournal = true;
            }
        }
    }
    if (!earlyoomJournal) {
        for (const QString &line : src.commands.value(QStringLiteral("oom-earlyoom")).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            if (const auto m = earlyoom.match(line); m.hasMatch()) {
                const auto service = line.indexOf(QStringLiteral("earlyoom"));
                const QString time = service > 0 ? line.left(service).simplified().section(QLatin1Char(' '), 0, 2) : QStringLiteral("—");
                addEarlyoom(time, m);
            }
        }
    }
    int events = 0;
    for (const diagsrc::LogLine &l : src.events) if (l.kind == QStringLiteral("oom")) ++events;
    r.tables << t;
    if (system) r.add(Level::Review, tr("The whole system ran out of memory %1 time(s)").arg(system), tr("Everything was short of memory; the kernel chose a victim."),
                      tr("See the memory pressure timeline (HC20) and the leak suspects (HC23)."));
    if (cgroup) r.add(Level::Info, tr("%1 kill(s) were a cgroup reaching its own limit").arg(cgroup),
                      tr("The rest of the system had memory; a container, a systemd unit or a browser sandbox has a limit set."));
    if (userspace) r.add(Level::Review, tr("%1 memory pressure action(s) by userspace OOM managers").arg(userspace));
    // Unreadable is not healthy: without the system journal no userspace kill can be ruled out.
    const QString access = src.commands.value(QStringLiteral("oom-journal-access"));
    const bool journalRead = access == QStringLiteral("yes");
    if (!journalRead)
        r.add(Level::Unknown, tr("Userspace OOM managers could not be checked"),
              access == QStringLiteral("no-journalctl") ? tr("journalctl is not installed: systemd-oomd and earlyoom journal entries are not read.")
              : access == QStringLiteral("no-permission") ? tr("This user cannot read the system journal (not root and not in the systemd-journal, adm or wheel group): systemd-oomd and earlyoom entries are hidden.")
              : tr("The journal was not read."));
    if (!system && !cgroup) {
        if (events) r.add(Level::Unknown, tr("%1 OOM event(s), but their kernel lines are not saved").arg(events));
        else if (src.kernel.isEmpty()) r.add(Level::Unknown, tr("No readable kernel log for the OOM check"));
        else if (!userspace && journalRead) r.add(Level::Ok, tr("No out-of-memory kill in the saved kernel log"));
    }
    r.limits << tr("Userspace coverage is limited to recent readable journal entries and earlyoom log messages.");
    return r;
}

static Report zramEfficiency(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC22"), tr("Compression ratio, the real RAM zram costs, swap traffic and recompression support, now and over the covered hour."));
    const QString &root = src.root;
    diag::Table t;
    t.title = tr("Devices");
    t.headers = {tr("Device"), tr("Algorithm"), tr("Stored"), tr("Compressed"), tr("RAM used"), tr("Ratio"), tr("Incompressible pages"), tr("Recompression")};
    bool poor = false;
    for (const QString &z : dirs(root, QStringLiteral("/sys/block"), QStringLiteral("zram*"))) {
        const QString base = QStringLiteral("/sys/block/") + z;
        const QStringList f = rd(root, base + QStringLiteral("/mm_stat"), 512).simplified().split(QLatin1Char(' '));
        if (f.size() < 3) continue;
        const double orig = f.at(0).toDouble(), compr = f.at(1).toDouble(), used = f.at(2).toDouble();
        const QString alg = rd(root, base + QStringLiteral("/comp_algorithm"), 200).section(QLatin1Char('['), 1).section(QLatin1Char(']'), 0, 0);
        const bool recomp = QFileInfo::exists(root + base + QStringLiteral("/recomp_algorithm"));
        const double ratio = used > 0 ? orig / used : 0;
        t.add({z, alg, fmt(orig / 1048576, 0) + QStringLiteral(" MiB"), fmt(compr / 1048576, 0) + QStringLiteral(" MiB"), fmt(used / 1048576, 0) + QStringLiteral(" MiB"),
               used > 0 ? fmt(ratio, 2) + QStringLiteral(" : 1") : QStringLiteral("—"), f.size() >= 8 ? f.at(7) : QStringLiteral("—"), recomp ? tr("supported") : tr("not supported")},
              used > 0 && ratio < 1.5 ? Level::Review : Level::Info);
        if (used > 64 << 20 && ratio < 1.5) {
            poor = true;
            r.add(Level::Review, tr("%1 saves little: %2 : 1").arg(z, fmt(ratio, 2)), tr("The data swapped out compresses badly (media, encrypted data); zram costs RAM for little gain."),
                  tr("A stronger algorithm (zstd) or a disk swap for this workload."));
        }
    }
    r.tables << t;
    const QJsonArray ring = pressure(src);
    if (ring.size() >= 2) {
        const QJsonObject a = ring.first().toObject(), b = ring.last().toObject();
        const double mins = std::max<qint64>(1, b.value(QStringLiteral("t")).toInteger() - a.value(QStringLiteral("t")).toInteger()) / 60.0;
        const double in = (b.value(QStringLiteral("pswpin")).toDouble() - a.value(QStringLiteral("pswpin")).toDouble()) / mins;
        const double out = (b.value(QStringLiteral("pswpout")).toDouble() - a.value(QStringLiteral("pswpout")).toDouble()) / mins;
        r.add(in > 5000 ? Level::Review : Level::Info, tr("Swap traffic: %1 pages in, %2 pages out per minute over %3").arg(fmt(in, 0), fmt(out, 0), diagsrc::duration(qint64(mins * 60))),
              in > 5000 ? tr("Constant swapping in: the working set does not fit in RAM.") : QString());
    }
    if (t.rows.isEmpty()) r.add(Level::Info, tr("No zram device is set up"));
    else if (!poor) r.add(Level::Ok, tr("zram compresses well"));
    return r;
}

static Report leakSuspects(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC23"), tr("Long-running processes whose memory keeps growing, across the last day of samples. A reused PID or a restart starts a new series."));
    const QJsonArray samples = src.stores.value(QStringLiteral("rss-history")).toObject().value(QStringLiteral("samples")).toArray();
    struct S { QString comm; QList<QPair<double, double>> pts; };
    QMap<QString, S> series;
    QMap<QString, QSet<QString>> restarts;  // comm → series keys
    for (const QJsonValue &v : samples) {
        const QJsonObject o = v.toObject();
        const qint64 t = o.value(QStringLiteral("t")).toInteger();
        const QString boot = o.value(QStringLiteral("boot")).toString();
        for (const QJsonValue &p : o.value(QStringLiteral("procs")).toArray()) {
            const QJsonObject x = p.toObject();
            const QString key = QStringLiteral("%1/%2/%3").arg(boot).arg(x.value(QStringLiteral("pid")).toInteger()).arg(x.value(QStringLiteral("start")).toInteger());
            S &s = series[key];
            s.comm = x.value(QStringLiteral("comm")).toString();
            s.pts << qMakePair(double(t), x.value(QStringLiteral("rss_kb")).toDouble() / 1024);
            restarts[s.comm].insert(key);
        }
    }
    diag::Table t;
    t.title = tr("Growing processes");
    t.headers = {tr("Process"), tr("From"), tr("To"), tr("Growth per hour"), tr("Observed"), tr("Series of this name")};
    for (auto it = series.cbegin(); it != series.cend(); ++it) {
        const auto &pts = it.value().pts;
        if (pts.size() < 12) continue;
        const double span = pts.last().first - pts.first().first;
        double slope = 0, icpt = 0;
        if (span < 6 * 3600 || !linearFit(pts, &slope, &icpt)) continue;
        const double perHour = slope * 3600, rise = pts.last().second - pts.first().second;
        // Mostly rising: at least 75 % of the steps go up or stay.
        int up = 0;
        for (int i = 1; i < pts.size(); ++i) if (pts[i].second >= pts[i - 1].second) ++up;
        if (perHour < 50 || rise < 500 || up * 4 < (pts.size() - 1) * 3) continue;
        const int n = int(restarts.value(it.value().comm).size());
        t.add({QStringLiteral("%1 (%2)").arg(it.value().comm, it.key().section(QLatin1Char('/'), 1, 1)), fmt(pts.first().second, 0) + QStringLiteral(" MiB"),
               fmt(pts.last().second, 0) + QStringLiteral(" MiB"), fmt(perHour, 0) + QStringLiteral(" MiB"), diagsrc::duration(qint64(span)), QString::number(n)}, Level::Review);
        r.add(Level::Review, tr("%1 grew from %2 to %3 MiB in %4").arg(it.value().comm, fmt(pts.first().second, 0), fmt(pts.last().second, 0), diagsrc::duration(qint64(span))),
              tr("Steady growth over hours is the shape of a leak; caches also grow, but level off."), tr("Restart it and watch whether it grows again."));
    }
    r.tables << t;
    if (series.isEmpty()) r.add(Level::Unknown, tr("No process memory sample saved yet"), tr("The sampler saves the largest processes every 10 minutes."));
    else if (t.rows.isEmpty()) r.add(Level::Ok, tr("No process grew steadily for 6 hours or more"));
    return r;
}

// ── HC24 NVMe trends / HC25 storage stalls / HC26 fill forecast ──────────────────────────────────────

static Report nvmeTrends(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC24"), tr("Media errors, temperature, wear and unsafe shutdowns over the SMART history of each drive."));
    const QJsonObject disks = src.stores.value(QStringLiteral("smart")).toObject().value(QStringLiteral("disks")).toObject();
    diag::Table t;
    t.title = tr("Drives");
    t.headers = {tr("Drive"), tr("Samples"), tr("Media errors"), tr("Wear per year"), tr("Unsafe shutdowns per month"), tr("Hottest"), tr("Spare")};
    for (auto it = disks.begin(); it != disks.end(); ++it) {
        const QJsonObject d = it.value().toObject();
        const QJsonArray s = d.value(QStringLiteral("samples")).toArray();
        if (s.size() < 2) continue;
        const QJsonObject a = s.first().toObject(), b = s.last().toObject();
        const double days = std::max<qint64>(1, QDate::fromString(a.value(QStringLiteral("d")).toString(), Qt::ISODate).daysTo(QDate::fromString(b.value(QStringLiteral("d")).toString(), Qt::ISODate)));
        const double media = b.value(QStringLiteral("media_errors")).toDouble() - a.value(QStringLiteral("media_errors")).toDouble();
        QList<QPair<double, double>> wear;
        double hottest = -1;
        for (const QJsonValue &v : s) {
            const QJsonObject o = v.toObject();
            const qint64 t0 = QDate::fromString(o.value(QStringLiteral("d")).toString(), Qt::ISODate).startOfDay().toSecsSinceEpoch();
            if (o.contains(QStringLiteral("life_used_pct"))) wear << qMakePair(double(t0) / 86400, o.value(QStringLiteral("life_used_pct")).toDouble());
            hottest = std::max(hottest, o.value(QStringLiteral("temp_c")).toDouble(-1));
        }
        double slope = 0, icpt = 0;
        const bool trend = linearFit(wear, &slope, &icpt);
        const double unsafe = (b.value(QStringLiteral("unsafe_shutdowns")).toDouble() - a.value(QStringLiteral("unsafe_shutdowns")).toDouble()) * 30 / days;
        const QString model = d.value(QStringLiteral("model")).toString();
        Level l = Level::Ok;
        if (media > 0 || b.value(QStringLiteral("critical_warning")).toInt()) l = Level::Attention;
        else if (unsafe > 4 || (trend && slope * 365 > 20)) l = Level::Review;
        t.add({model, QString::number(s.size()), QStringLiteral("%1 (+%2)").arg(b.value(QStringLiteral("media_errors")).toInteger()).arg(qint64(media)),
               trend ? fmt(slope * 365, 1) + QStringLiteral(" %") : QStringLiteral("—"), fmt(unsafe, 1), hottest >= 0 ? fmt(hottest, 0) + QStringLiteral(" °C") : QStringLiteral("—"),
               b.contains(QStringLiteral("spare_pct")) ? fmt(b.value(QStringLiteral("spare_pct")).toDouble(), 0) + QStringLiteral(" %") : QStringLiteral("—")}, l);
        if (media > 0) r.add(Level::Attention, tr("%1: %2 new media error(s) since %3").arg(model).arg(qint64(media)).arg(a.value(QStringLiteral("d")).toString()),
                             tr("The drive could not read or write data reliably."), tr("Back up now and check the drive's warranty."));
        if (trend && slope * 365 > 20) r.add(Level::Review, tr("%1 wears %2 % a year").arg(model, fmt(slope * 365, 1)), tr("At this rate its rated endurance runs out in %1 years.").arg(fmt((100 - b.value(QStringLiteral("life_used_pct")).toDouble()) / (slope * 365), 1)));
        if (unsafe > 4) r.add(Level::Review, tr("%1 has %2 unsafe shutdowns a month").arg(model, fmt(unsafe, 1)),
                              tr("Power was cut without the drive being told: hard resets, freezes or a battery that ran flat."));
        if (hottest >= 75) r.add(Level::Review, tr("%1 reached %2 °C").arg(model, fmt(hottest, 0)), tr("Above about 70 °C NVMe drives slow down to protect themselves."));
    }
    r.tables << t;
    if (disks.isEmpty()) r.add(Level::Unknown, tr("No SMART history yet"), tr("Open Health → Drive health once to take a sample."));
    else if (r.findings.isEmpty()) r.add(Level::Ok, tr("No drive shows a worsening trend"));
    return r;
}

static Report storageStalls(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC25"), tr("I/O pressure peaks beside NVMe timeouts, controller resets and file system events within two minutes."));
    static const QRegularExpression io(QStringLiteral(R"(nvme.*(timeout|reset|abort)|I/O error|blk_update_request|EXT4-fs error|BTRFS (error|warning)|F2FS-fs.*error|task .* blocked for more than)"), QRegularExpression::CaseInsensitiveOption);
    QList<diagsrc::LogLine> storage;
    for (const diagsrc::LogLine &l : src.events)
        if (l.kind == QStringLiteral("nvme") || l.kind == QStringLiteral("fs") || l.kind == QStringLiteral("f2fs")) storage << l;
    for (const diagsrc::LogLine &l : src.kernel) if (io.match(l.text).hasMatch()) storage << l;
    const QJsonArray ring = pressure(src);
    diag::Table t;
    t.title = tr("I/O pressure peaks (IO PSI full ≥ 10 %)");
    t.headers = {tr("When"), tr("IO PSI some / full"), tr("Storage events within 2 min")};
    int peaks = 0, explained = 0;
    qint64 lastPeak = 0;
    for (const QJsonValue &v : ring) {
        const QJsonObject o = v.toObject();
        const qint64 ts = o.value(QStringLiteral("t")).toInteger();
        if (o.value(QStringLiteral("io_full")).toDouble() < 10 || ts - lastPeak < 120) continue;
        lastPeak = ts;
        ++peaks;
        QStringList near;
        for (const diagsrc::LogLine &l : storage) if (std::abs(lineTime(l) - ts) <= 120) near << l.text.left(100);
        near.removeDuplicates();
        if (!near.isEmpty()) ++explained;
        t.add({when(ts), QStringLiteral("%1 / %2").arg(fmt(o.value(QStringLiteral("io_some")).toDouble(), 0), fmt(o.value(QStringLiteral("io_full")).toDouble(), 0)),
               near.isEmpty() ? tr("none") : near.mid(0, 3).join(QStringLiteral(" · "))}, near.isEmpty() ? Level::Info : Level::Review);
    }
    r.tables << t;
    diag::Table e;
    e.title = tr("Storage events");
    e.headers = {tr("When"), tr("Line")};
    for (auto it = storage.crbegin(); it != storage.crend() && e.rows.size() < 50; ++it) e.add({it->time, (it->title.isEmpty() ? it->text : it->title).left(160)}, Level::Review);
    r.tables << e;
    if (explained) r.add(Level::Review, tr("%1 of %2 I/O stall(s) came with a storage error").arg(explained).arg(peaks),
                         tr("The drive or its controller, not the load, held the system up."), tr("See NVMe trends (HC24); check APST / power-saving quirks for this drive."));
    else if (peaks) r.add(Level::Info, tr("%1 I/O stall(s), none with a storage error").arg(peaks), tr("Heavy I/O (an update, a copy, swapping) explains them."));
    else if (ring.isEmpty()) r.add(Level::Unknown, tr("No pressure sample saved yet"));
    else r.add(storage.isEmpty() ? Level::Ok : Level::Review, storage.isEmpty() ? tr("No I/O stall in the covered hour") : tr("%1 storage event(s) are saved").arg(storage.size()));
    return r;
}

static Report fillForecast(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC26"), tr("When each local file system fills up at its recent rate, in space and in inodes, once there are a few days of samples."));
    const QJsonArray samples = src.stores.value(QStringLiteral("fs-usage")).toObject().value(QStringLiteral("samples")).toArray();
    QMap<QString, QList<QPair<double, double>>> used, inodes;
    QHash<QString, QJsonObject> last;
    for (const QJsonValue &v : samples) {
        const QJsonObject o = v.toObject();
        const double t = o.value(QStringLiteral("t")).toDouble();
        if (src.now - t > 30 * 86400) continue;
        for (const QJsonValue &f : o.value(QStringLiteral("fs")).toArray()) {
            const QJsonObject x = f.toObject();
            const QString m = x.value(QStringLiteral("mount")).toString();
            used[m] << qMakePair(t, x.value(QStringLiteral("used")).toDouble());
            if (x.contains(QStringLiteral("iused"))) inodes[m] << qMakePair(t, x.value(QStringLiteral("iused")).toDouble());
            last.insert(m, x);
        }
    }
    diag::Table t;
    t.title = tr("File systems");
    t.headers = {tr("Mount"), tr("Used"), tr("Growth per day"), tr("Full in (space)"), tr("Full in (inodes)")};
    const auto eta = [](const QList<QPair<double, double>> &pts, double cap, double *perDay) -> double {
        double slope = 0, icpt = 0;
        if (pts.size() < 5 || pts.last().first - pts.first().first < 3 * 86400 || !linearFit(pts, &slope, &icpt)) return -1;
        if (perDay) *perDay = slope * 86400;
        if (slope <= 0) return 0;
        return (cap - pts.last().second) / slope / 86400;
    };
    for (auto it = used.cbegin(); it != used.cend(); ++it) {
        const QJsonObject x = last.value(it.key());
        double perDay = 0;
        const double days = eta(it.value(), x.value(QStringLiteral("size")).toDouble(), &perDay);
        const double iDays = eta(inodes.value(it.key()), x.value(QStringLiteral("inodes")).toDouble(), nullptr);
        const auto show = [](double d) { return d < 0 ? QStringLiteral("—") : d == 0 ? tr("not growing") : tr("%1 days").arg(fmt(d, 0)); };
        const double soonest = std::min(days > 0 ? days : 1e9, iDays > 0 ? iDays : 1e9);
        const Level l = soonest < 14 ? Level::Attention : soonest < 60 ? Level::Review : Level::Info;
        t.add({it.key(), QStringLiteral("%1 %").arg(fmt(100 * x.value(QStringLiteral("used")).toDouble() / std::max(1.0, x.value(QStringLiteral("size")).toDouble()), 0)),
               days < 0 ? QStringLiteral("—") : fmt(perDay / 1073741824, 2) + QStringLiteral(" GiB"), show(days), show(iDays)}, l);
        if (l >= Level::Review) r.add(l, tr("%1 fills up in about %2 days at its recent rate").arg(it.key(), fmt(soonest, 0)),
                                     tr("Rate from %1 samples of the last 30 days.").arg(it.value().size()), tr("Find what grows (logs, caches, snapshots) before it is full."));
    }
    r.tables << t;
    if (used.isEmpty()) r.add(Level::Unknown, tr("No file system sample saved yet"), tr("The sampler saves usage every 6 hours."));
    else if (r.findings.isEmpty()) r.add(Level::Ok, tr("No file system fills up within 60 days at its recent rate"));
    r.limits << tr("A forecast needs at least 5 samples over 3 days; one big download bends it.");
    return r;
}

// ── HC27 PCIe reliability / HC28 memory stability ────────────────────────────────────────────────────

/// AER totals per device now: {addr: {id, cor, nonfatal, fatal}}.
QJsonObject aerCounts(const QString &root) {
    QJsonObject out;
    static const QRegularExpression total(QStringLiteral(R"(TOTAL_ERR_(?:COR|NONFATAL|FATAL)\s+(\d+))"));
    for (const QString &d : dirs(root, QStringLiteral("/sys/bus/pci/devices"))) {
        const QString base = QStringLiteral("/sys/bus/pci/devices/") + d;
        QJsonObject o;
        for (const auto &[file, key] : {std::pair{"/aer_dev_correctable", "cor"}, std::pair{"/aer_dev_nonfatal", "nonfatal"}, std::pair{"/aer_dev_fatal", "fatal"}}) {
            const QString text = rd(root, base + QLatin1String(file), 4096);
            if (const auto m = total.match(text); m.hasMatch()) o.insert(QLatin1String(key), m.captured(1).toDouble());
        }
        if (o.isEmpty()) continue;
        o.insert(QStringLiteral("id"), rd(root, base + QStringLiteral("/vendor"), 20).mid(2) + QLatin1Char(':') + rd(root, base + QStringLiteral("/device"), 20).mid(2));
        out.insert(d, o);
    }
    return out;
}

static Report pcieHistory(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC27"), tr("Corrected and uncorrected PCIe AER errors per device and boot, as rates per hour of running time."));
    QJsonObject boots = src.stores.value(QStringLiteral("aer-history")).toObject().value(QStringLiteral("boots")).toObject();
    // The running boot now (also when the sampler has not saved it yet).
    const QJsonObject now = aerCounts(src.root);
    if (!now.isEmpty()) {
        // /proc/uptime holds two numbers (running and idle seconds): the first is the running time.
        bool ok = false;
        const double up = rd(src.root, QStringLiteral("/proc/uptime"), 100).section(QLatin1Char(' '), 0, 0).toDouble(&ok);
        boots.insert(src.currentBoot, QJsonObject{{"t", src.now}, {"up", ok ? up / 3600 : 0}, {"devices", now}});
    }
    struct Dev { QString id; QList<QPair<QString, double>> rates; double uncorrected = 0; };
    QMap<QString, Dev> devs;
    QStringList order = boots.keys();
    std::sort(order.begin(), order.end(), [&boots](const QString &a, const QString &b) {
        return boots.value(a).toObject().value(QStringLiteral("t")).toInteger() < boots.value(b).toObject().value(QStringLiteral("t")).toInteger();
    });
    for (const QString &b : order) {
        const QJsonObject e = boots.value(b).toObject();
        const double hours = std::max(0.1, e.value(QStringLiteral("up")).toDouble());
        const QJsonObject d = e.value(QStringLiteral("devices")).toObject();
        for (auto it = d.begin(); it != d.end(); ++it) {
            const QJsonObject o = it.value().toObject();
            // An address keeps its history only while the same device sits there (feature 51).
            const QString key = it.key() + QLatin1Char('@') + o.value(QStringLiteral("id")).toString();
            Dev &x = devs[key];
            x.id = o.value(QStringLiteral("id")).toString();
            x.rates << qMakePair(b, o.value(QStringLiteral("cor")).toDouble() / hours);
            if (b == src.currentBoot) x.uncorrected += o.value(QStringLiteral("nonfatal")).toDouble() + o.value(QStringLiteral("fatal")).toDouble();
        }
    }
    diag::Table t;
    t.title = tr("Devices");
    t.headers = {tr("Device"), tr("Boots"), tr("Corrected / h now"), tr("Corrected / h, median of earlier boots"), tr("Uncorrected this boot")};
    for (auto it = devs.cbegin(); it != devs.cend(); ++it) {
        const Dev &d = it.value();
        double cur = -1;
        QList<double> earlier;
        for (const auto &[b, rate] : d.rates) {
            if (b == src.currentBoot) cur = rate;
            else earlier << rate;
        }
        const double med = median(earlier);
        const bool worse = cur > 1 && (!std::isfinite(med) || cur > 5 * std::max(med, 0.2));
        t.add({it.key().section(QLatin1Char('@'), 0, 0) + QStringLiteral(" (") + d.id + QLatin1Char(')'), QString::number(d.rates.size()), cur < 0 ? QStringLiteral("—") : fmt(cur, 2),
               std::isfinite(med) ? fmt(med, 2) : QStringLiteral("—"), QString::number(qint64(d.uncorrected))},
              d.uncorrected ? Level::Attention : worse ? Level::Review : Level::Info);
        if (d.uncorrected) r.add(Level::Attention, tr("%1 reported %2 uncorrected PCIe error(s) this boot").arg(it.key().section(QLatin1Char('@'), 0, 0)).arg(qint64(d.uncorrected)),
                                 tr("Uncorrected errors lose data on the link; a GPU or drive behind it may fail."));
        else if (worse) r.add(Level::Review, tr("%1 has %2 corrected errors per hour, more than in earlier boots").arg(it.key().section(QLatin1Char('@'), 0, 0), fmt(cur, 1)),
                              tr("A link that suddenly corrects many errors: a seating, power-saving (ASPM) or signal problem."));
    }
    r.tables << t;
    if (devs.isEmpty()) r.add(Level::Unknown, tr("No device exports AER counters"), tr("The firmware handles AER (firmware-first) or the kernel lacks support."));
    else if (r.findings.isEmpty()) r.add(Level::Ok, tr("PCIe error rates are steady"));
    return r;
}

static Report memoryStability(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC28"), tr("Machine check and EDAC memory errors with the context that can be read: memory controllers, BIOS, temperature at the time."));
    const QString &root = src.root;
    static const QRegularExpression edac(QStringLiteral(R"(EDAC|Hardware Error|Machine check|mce:)"), QRegularExpression::CaseInsensitiveOption);
    QList<diagsrc::LogLine> lines;
    const auto same = [](const diagsrc::LogLine &l) { return l.boot.left(8) + l.time + l.text.simplified().left(40); };
    QSet<QString> have;  // the kernel line an event was made from is not a second error
    for (const diagsrc::LogLine &l : src.events) if (l.kind == QStringLiteral("mce")) { lines << l; have.insert(same(l)); }
    for (const diagsrc::LogLine &l : src.kernel) if (!have.contains(same(l)) && edac.match(l.text).hasMatch()) lines << l;
    diag::Table t;
    t.title = tr("Errors with context");
    t.headers = {tr("When"), tr("Error"), tr("CPU °C at the time"), tr("Package W")};
    for (auto it = lines.crbegin(); it != lines.crend() && t.rows.size() < 50; ++it) {
        const qint64 ts = lineTime(*it);
        QString c = QStringLiteral("—"), w = QStringLiteral("—");
        for (const QJsonObject &ring : {src.flight, src.flightPrev}) {
            if (!sameBoot(ring.value(QStringLiteral("boot")).toString(), it->boot)) continue;
            const QJsonArray s = samplesBetween(ring, ts - 30, ts);
            if (!s.isEmpty()) { c = fmt(s.last().toObject().value(QStringLiteral("cpu_c")).toDouble(), 0); w = fmt(s.last().toObject().value(QStringLiteral("pkg_w")).toDouble(), 1); }
        }
        t.add({it->time, (it->title.isEmpty() ? it->text : it->title).left(140), c, w}, Level::Review);
    }
    r.tables << t;
    diag::Table ctx;
    ctx.title = tr("Memory context");
    ctx.headers = {tr("Item"), tr("Value")};
    ctx.add({tr("BIOS"), rd(root, QStringLiteral("/sys/class/dmi/id/bios_version"), 100)});
    const auto mi = rd(root, QStringLiteral("/proc/meminfo"), 4096);
    static const QRegularExpression total(QStringLiteral(R"(MemTotal:\s+(\d+))"));
    ctx.add({tr("Installed (visible)"), fmt(total.match(mi).captured(1).toDouble() / 1048576, 1) + QStringLiteral(" GiB")});
    int mcs = 0;
    for (const QString &mc : dirs(root, QStringLiteral("/sys/devices/system/edac/mc"), QStringLiteral("mc*"))) {
        ++mcs;
        const QString base = QStringLiteral("/sys/devices/system/edac/mc/") + mc;
        ctx.add({mc, tr("%1 corrected, %2 uncorrected · %3").arg(rd(root, base + QStringLiteral("/ce_count"), 20), rd(root, base + QStringLiteral("/ue_count"), 20),
                                                                rd(root, base + QStringLiteral("/mc_name"), 60))},
                rd(root, base + QStringLiteral("/ue_count"), 20).toInt() ? Level::Attention : rd(root, base + QStringLiteral("/ce_count"), 20).toInt() ? Level::Review : Level::Ok);
        for (const QString &dimm : dirs(root, base, QStringLiteral("dimm*")))
            ctx.add({QStringLiteral("%1/%2").arg(mc, dimm), QStringLiteral("%1 · %2 MiB · %3").arg(rd(root, base + QLatin1Char('/') + dimm + QStringLiteral("/dimm_label"), 60),
                                                                                                    rd(root, base + QLatin1Char('/') + dimm + QStringLiteral("/size"), 20),
                                                                                                    rd(root, base + QLatin1Char('/') + dimm + QStringLiteral("/dimm_mem_type"), 30))});
    }
    r.tables << ctx;
    if (!lines.isEmpty()) r.add(Level::Review, tr("%1 machine check or memory error line(s) are saved").arg(lines.size()),
                                tr("Errors at high temperature point to heat; errors at idle after a BIOS or memory setting change point to the setting (EXPO/XMP, Curve Optimizer)."),
                                tr("Return memory and CPU tuning to defaults and run a memory test."));
    else r.add(Level::Ok, tr("No machine check or memory error is saved"));
    if (!mcs) r.limits << tr("No EDAC memory controller: corrected memory errors are not counted (common without ECC memory).");
    r.limits << tr("The memory speed and timings are in the SMBIOS tables, which only root can read; the Memory devices check (H-series) shows them.");
    return r;
}

// ── HC30 Wayland and display / HC31 Vulkan ───────────────────────────────────────────────────────────

static Report display(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC30"), tr("KWin, DRM/KMS, NVIDIA modeset, HDR, VRR, EDID and the outputs: what the hardware supports and, separately, what the session has on."));
    const QString &root = src.root;
    diag::Table hw;
    hw.title = tr("Connectors (hardware)");
    hw.headers = {tr("Connector"), tr("Status"), tr("Enabled"), tr("EDID"), tr("Modes")};
    for (const QString &c : dirs(root, QStringLiteral("/sys/class/drm"), QStringLiteral("card*-*"))) {
        const QString base = QStringLiteral("/sys/class/drm/") + c;
        const QString status = rd(root, base + QStringLiteral("/status"), 20);
        QFile edid(root + base + QStringLiteral("/edid"));
        const bool connected = status == QStringLiteral("connected");
        // A DRM sysfs attribute can report size zero while exposing a cached EDID.
        const bool edidReadable = connected && edid.open(QIODevice::ReadOnly) && edid.read(8).size() == 8;
        const int modes = int(rd(root, base + QStringLiteral("/modes"), 16384).split(QLatin1Char('\n'), Qt::SkipEmptyParts).size());
        hw.add({c, status, rd(root, base + QStringLiteral("/enabled"), 20), connected ? (edidReadable ? tr("present") : tr("unreadable")) : QString(),
                QString::number(modes)}, connected && !edidReadable ? Level::Review : Level::Info);
        if (connected && !edidReadable)
            r.add(Level::Unknown, tr("EDID could not be read for %1").arg(c));
    }
    r.tables << hw;
    diag::Table s;
    s.title = tr("Session");
    s.headers = {tr("Item"), tr("Value")};
    s.add({tr("Session type"), qEnvironmentVariable("XDG_SESSION_TYPE", tr("unknown"))});
    s.add({tr("Desktop"), qEnvironmentVariable("XDG_CURRENT_DESKTOP", tr("unknown"))});
    const QString modeset = rd(root, QStringLiteral("/sys/module/nvidia_drm/parameters/modeset"), 10), fbdev = rd(root, QStringLiteral("/sys/module/nvidia_drm/parameters/fbdev"), 10);
    if (!rd(root, QStringLiteral("/sys/module/nvidia/version"), 40).isEmpty()) {
        s.add({tr("NVIDIA modeset"), modeset.isEmpty() ? tr("unknown") : modeset},
              modeset == QStringLiteral("Y") ? Level::Ok : modeset == QStringLiteral("N") ? Level::Attention : Level::Unknown);
        if (modeset.isEmpty() && qEnvironmentVariable("XDG_SESSION_TYPE") == QStringLiteral("wayland"))
            r.add(Level::Unknown, tr("The NVIDIA modeset parameter could not be read"));
        if (!fbdev.isEmpty()) s.add({tr("NVIDIA fbdev"), fbdev});
        if (modeset == QStringLiteral("N") && qEnvironmentVariable("XDG_SESSION_TYPE") == QStringLiteral("wayland"))
            r.add(Level::Attention, tr("Wayland runs with NVIDIA modeset off"), tr("Wayland needs nvidia_drm.modeset=1; outputs on the NVIDIA GPU stay dark or fall back."),
                  tr("Add nvidia_drm.modeset=1 to the boot parameters."));
    }
    // KWin outputs (kscreen-doctor -j).
    const QJsonArray outputs = QJsonDocument::fromJson(src.commands.value(QStringLiteral("kscreen-doctor")).toUtf8()).object().value(QStringLiteral("outputs")).toArray();
    diag::Table o;
    o.title = tr("Outputs in the session (KWin)");
    o.headers = {tr("Output"), tr("Enabled"), tr("Mode"), tr("HDR"), tr("VRR"), tr("Scale")};
    bool complete = true;
    for (const QJsonValue &v : outputs) {
        const QJsonObject x = v.toObject();
        const QJsonValue connected = x.value(QStringLiteral("connected"));
        if (!connected.isBool()) complete = false;
        if (!connected.toBool()) continue;
        const QString name = x.value(QStringLiteral("name")).toString();
        const QJsonValue enabled = x.value(QStringLiteral("enabled"));
        const QJsonValue hdr = x.value(QStringLiteral("hdr"));
        const QString cur = x.value(QStringLiteral("currentModeId")).toString();
        QString mode;
        for (const QJsonValue &m : x.value(QStringLiteral("modes")).toArray())
            if (m.toObject().value(QStringLiteral("id")).toString() == cur) {
                const QJsonObject size = m.toObject().value(QStringLiteral("size")).toObject();
                mode = QStringLiteral("%1×%2 @ %3 Hz").arg(size.value(QStringLiteral("width")).toInt()).arg(size.value(QStringLiteral("height")).toInt()).arg(fmt(m.toObject().value(QStringLiteral("refreshRate")).toDouble(), 0));
            }
        const QString hdrText = hdr.isUndefined() ? tr("not supported") : hdr.isBool() ? (hdr.toBool() ? tr("on") : tr("off")) : tr("unknown");
        const QJsonValue vrr = x.value(QStringLiteral("vrrPolicy"));
        const int policy = vrr.toInt(-1);
        const QString vrrText = vrr.isUndefined() ? tr("not supported") : policy == 0 ? tr("never") : policy == 1 ? tr("always")
                                                                             : policy == 2 ? tr("automatic") : tr("unknown");
        if (name.isEmpty() || (!enabled.isBool() && mode.isEmpty()) || (enabled.toBool() && mode.isEmpty())
            || (!vrr.isUndefined() && (policy < 0 || policy > 2)) || (!hdr.isUndefined() && !hdr.isBool()))
            complete = false;
        const QString enabledText = enabled.isBool() ? (enabled.toBool() ? tr("yes") : tr("no")) : mode.isEmpty() ? tr("unknown") : tr("yes");
        o.add({name, enabledText, mode, hdrText, vrrText, fmt(x.value(QStringLiteral("scale")).toDouble(std::nan("")), 2)});
    }
    if (!o.rows.isEmpty()) r.tables << o;
    if (src.commands.contains(QStringLiteral("kscreen-skipped")))
        r.add(Level::Unknown, tr("The session check was skipped to keep the NVIDIA GPU asleep"));
    else if (o.rows.isEmpty() || !complete)
        r.add(Level::Unknown, tr("The display session could not be read completely"),
              tr("kscreen-doctor is not available or gave no output; the session's HDR and VRR state is unknown."));
    r.tables << s;
    int dark = 0;
    for (int i = 0; i < hw.rows.size(); ++i) if (hw.rows[i].at(1) == QStringLiteral("connected") && hw.rows[i].at(2) == QStringLiteral("disabled")) ++dark;
    if (dark) r.add(Level::Info, tr("%1 connected output(s) are disabled at the DRM level").arg(dark), tr("Off in the display settings, or the compositor could not drive them."));
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("Display configuration is consistent"));
    r.limits << tr("Whether a panel supports VRR or HDR is a DRM property the compositor reads; it is shown here only as KWin reports it.");
    return r;
}

static Report vulkanAudit(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC31"), tr("Vulkan driver manifests (ICDs), 32- and 64-bit drivers, implicit layers and conflicting manifests. vulkaninfo is not run (it would wake the dGPU)."));
    const QString &root = src.root;
    const QString home = QDir::homePath();
    const QStringList icdDirs = {QStringLiteral("/usr/share/vulkan/icd.d"), QStringLiteral("/etc/vulkan/icd.d"), home + QStringLiteral("/.local/share/vulkan/icd.d")};
    diag::Table t;
    t.title = tr("Drivers (ICDs)");
    t.headers = {tr("Manifest"), tr("Library"), tr("API"), tr("Architecture"), tr("Library found")};
    QMap<QString, QStringList> byLibrary;
    bool has32 = false, has64 = false;
    for (const QString &dir : icdDirs)
        for (const QString &f : dirs(root, dir, QStringLiteral("*.json"))) {
            const QJsonObject icd = QJsonDocument::fromJson(rd(root, dir + QLatin1Char('/') + f, 16384).toUtf8()).object().value(QStringLiteral("ICD")).toObject();
            const QString lib = icd.value(QStringLiteral("library_path")).toString();
            QString arch = icd.value(QStringLiteral("library_arch")).toString();
            if (arch.isEmpty()) arch = f.contains(QStringLiteral("i686")) || f.contains(QStringLiteral("i386")) || lib.contains(QStringLiteral("32")) ? QStringLiteral("32") : QStringLiteral("64");
            (arch == QStringLiteral("32") ? has32 : has64) = true;
            const bool found = !lib.startsWith(QLatin1Char('/')) || QFileInfo::exists(root + lib);
            t.add({dir + QLatin1Char('/') + f, lib, icd.value(QStringLiteral("api_version")).toString(), arch + QStringLiteral("-bit"), found ? tr("yes") : tr("no")},
                  found ? Level::Ok : Level::Review);
            if (!found) r.add(Level::Review, tr("%1 points to a missing library").arg(f), lib, tr("Remove the stale manifest or reinstall its driver."));
            byLibrary[QFileInfo(lib).fileName() + QLatin1Char('/') + arch] << dir + QLatin1Char('/') + f;
        }
    r.tables << t;
    for (auto it = byLibrary.cbegin(); it != byLibrary.cend(); ++it)
        if (it.value().size() > 1) r.add(Level::Review, tr("%1 manifests load the same driver %2").arg(it.value().size()).arg(it.key().section(QLatin1Char('/'), 0, 0)),
                                         it.value().join(QLatin1Char('\n')), tr("Applications may see the GPU twice; keep one manifest."));
    diag::Table l;
    l.title = tr("Implicit layers");
    l.headers = {tr("Manifest"), tr("Layer"), tr("Turned off by")};
    for (const QString &dir : {QStringLiteral("/usr/share/vulkan/implicit_layer.d"), QStringLiteral("/etc/vulkan/implicit_layer.d"), home + QStringLiteral("/.local/share/vulkan/implicit_layer.d")})
        for (const QString &f : dirs(root, dir, QStringLiteral("*.json"))) {
            const QJsonObject o = QJsonDocument::fromJson(rd(root, dir + QLatin1Char('/') + f, 32768).toUtf8()).object();
            const QJsonObject layer = o.value(QStringLiteral("layer")).toObject();
            l.add({dir + QLatin1Char('/') + f, layer.value(QStringLiteral("name")).toString(), layer.value(QStringLiteral("disable_environment")).toObject().keys().join(QStringLiteral(", "))});
        }
    r.tables << l;
    QStringList env;
    for (const char *v : {"VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_LOADER_LAYERS_DISABLE", "__VK_LAYER_NV_optimus"})
        if (qEnvironmentVariableIsSet(v)) env << QStringLiteral("%1=%2").arg(QLatin1String(v), qEnvironmentVariable(v));
    if (!env.isEmpty()) r.add(Level::Info, tr("Vulkan loader variables are set"), env.join(QLatin1Char('\n')), tr("They override the manifests for programs started from this session."));
    if (t.rows.isEmpty()) r.add(Level::Unknown, tr("No Vulkan driver manifest found"));
    else if (has64 && !has32) r.add(Level::Info, tr("Only 64-bit Vulkan drivers are installed"), tr("32-bit games (Steam, Wine) need the 32-bit driver packages."));
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("Vulkan manifests are consistent"));
    return r;
}

// ── HC32 USB / HC33 IRQ / HC34 audio / HC35 driver bindings ─────────────────────────────────────────

static Report usbDisconnects(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC32"), tr("USB disconnects per port with autosuspend, controller resets, the port's place in the topology and nearby sleeps."));
    static const QRegularExpression disc(QStringLiteral(R"(usb (\d+-[\d.]+): USB disconnect)"));
    static const QRegularExpression hc(QStringLiteral(R"(xhci.*(HC died|not responding|Host halt failed|controller not responding)|reset (?:high|full|super|SuperSpeed)[-\w ]* USB device number \d+ using)"), QRegularExpression::CaseInsensitiveOption);
    QMap<QString, QList<qint64>> ports;
    QList<qint64> resets;
    for (const diagsrc::LogLine &l : src.kernel) {
        if (const auto m = disc.match(l.text); m.hasMatch()) ports[m.captured(1)] << lineTime(l);
        else if (hc.match(l.text).hasMatch()) resets << lineTime(l);
    }
    diag::Table t;
    t.title = tr("Ports");
    t.headers = {tr("Port"), tr("Parent hub"), tr("Disconnects"), tr("Near a sleep"), tr("Near a controller reset"), tr("Power control now"), tr("Device now")};
    for (auto it = ports.cbegin(); it != ports.cend(); ++it) {
        int nearSleep = 0, nearReset = 0;
        for (qint64 ts : it.value()) {
            for (const QJsonObject &s : src.sleeps)
                if (std::abs(ts - qint64(s.value(QStringLiteral("start")).toDouble())) <= 60 || std::abs(ts - qint64(s.value(QStringLiteral("end")).toDouble())) <= 60) { ++nearSleep; break; }
            for (qint64 x : resets) if (std::abs(ts - x) <= 30) { ++nearReset; break; }
        }
        const QString base = QStringLiteral("/sys/bus/usb/devices/") + it.key();
        const QString control = rd(src.root, base + QStringLiteral("/power/control"), 20);
        const QString parent = it.key().contains(QLatin1Char('.')) ? it.key().section(QLatin1Char('.'), 0, -2) : QStringLiteral("usb") + it.key().section(QLatin1Char('-'), 0, 0);
        const int n = int(it.value().size());
        t.add({it.key(), parent, QString::number(n), QString::number(nearSleep), QString::number(nearReset), control, rd(src.root, base + QStringLiteral("/product"), 80)},
              n >= 3 ? Level::Review : Level::Info);
        if (n >= 3) r.add(Level::Review, tr("Port %1 disconnected %2 times").arg(it.key()).arg(n),
                          nearReset ? tr("%1 of them came with a controller reset: the controller, not the device, dropped.").arg(nearReset)
                          : nearSleep ? tr("%1 of them came around a sleep: the device does not survive suspend.").arg(nearSleep)
                          : control == QStringLiteral("auto") ? tr("Autosuspend is on for it: a device that does not wake from autosuspend reconnects.")
                                                              : tr("A loose cable or connector, or the device resets itself."),
                          control == QStringLiteral("auto") ? tr("Try turning autosuspend off for this device (Power page).") : QString());
    }
    r.tables << t;
    if (!resets.isEmpty()) r.add(Level::Review, tr("%1 USB controller reset or failure line(s)").arg(resets.size()), tr("Every device behind the controller drops together."));
    if (ports.isEmpty() && resets.isEmpty()) r.add(Level::Ok, tr("No USB disconnect in the saved kernel log"));
    else if (r.findings.isEmpty()) r.add(Level::Info, tr("A few USB disconnects; none repeats"));
    r.limits << tr("The saved kernel log keeps warnings and worse; ordinary unplugging may be missing from it.");
    return r;
}

static Report irqLatency(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC33"), tr("Interrupt and softirq rates from the 10-second samples beside CPU pressure, and the kernel's latency warnings."));
    const QJsonArray ring = pressure(src);
    QList<double> softRates;
    struct Spike { qint64 t; double soft, irq, cpu; };
    QList<Spike> all;
    for (int i = 1; i < ring.size(); ++i) {
        const QJsonObject a = ring.at(i - 1).toObject(), b = ring.at(i).toObject();
        const double dt = b.value(QStringLiteral("t")).toDouble() - a.value(QStringLiteral("t")).toDouble();
        if (dt <= 0 || dt > 60 || !a.value(QStringLiteral("softirq")).isDouble() || !b.value(QStringLiteral("softirq")).isDouble()
            || !a.value(QStringLiteral("irq")).isDouble() || !b.value(QStringLiteral("irq")).isDouble()) continue;
        const double soft = (b.value(QStringLiteral("softirq")).toDouble() - a.value(QStringLiteral("softirq")).toDouble()) / dt;
        const double irq = (b.value(QStringLiteral("irq")).toDouble() - a.value(QStringLiteral("irq")).toDouble()) / dt;
        if (soft < 0 || irq < 0) continue;
        softRates << soft;
        all << Spike{b.value(QStringLiteral("t")).toInteger(), soft, irq, b.value(QStringLiteral("cpu_some")).toDouble(std::nan(""))};
    }
    const double med = median(softRates);
    static const QRegularExpression lat(QStringLiteral(R"(hrtimer: interrupt took|perf: interrupt took too long|irq \d+: nobody cared|NOHZ tick-stop error|sched: RT throttling activated|watchdog: BUG: soft lockup)"));
    QList<diagsrc::LogLine> warnings;
    for (const diagsrc::LogLine &l : src.kernel) if (lat.match(l.text).hasMatch()) warnings << l;
    diag::Table t;
    t.title = tr("Softirq peaks (3× the median or more)");
    t.headers = {tr("When"), tr("Softirq / s"), tr("IRQ / s"), tr("CPU PSI some"), tr("Latency warnings within 1 min")};
    int withPressure = 0;
    for (const Spike &s : all) {
        if (!std::isfinite(med) || s.soft < 3 * std::max(med, 100.0)) continue;
        QStringList near;
        for (const diagsrc::LogLine &l : warnings) if (std::abs(lineTime(l) - s.t) <= 60) near << l.text.left(80);
        if (s.cpu >= 20) ++withPressure;
        t.add({when(s.t), fmt(s.soft, 0), fmt(s.irq, 0), fmt(s.cpu, 1), near.join(QStringLiteral(" · "))}, s.cpu >= 20 || !near.isEmpty() ? Level::Review : Level::Info);
    }
    r.tables << t;
    // The busiest interrupt lines now.
    QList<QPair<double, QString>> lines;
    for (const QString &line : rd(src.root, QStringLiteral("/proc/interrupts"), 256 * 1024).split(QLatin1Char('\n'))) {
        const QStringList f = line.simplified().split(QLatin1Char(' '));
        if (f.size() < 3 || !f.first().endsWith(QLatin1Char(':'))) continue;
        double sum = 0;
        int i = 1;
        for (; i < f.size(); ++i) { bool ok = false; const double v = f.at(i).toDouble(&ok); if (!ok) break; sum += v; }
        lines << qMakePair(sum, f.first().chopped(1) + QStringLiteral(" ") + f.mid(i).join(QLatin1Char(' ')).left(60));
    }
    std::sort(lines.begin(), lines.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    diag::Table top;
    top.title = tr("Busiest interrupts since boot");
    top.headers = {tr("IRQ"), tr("Count")};
    for (const auto &[n, name] : lines.mid(0, 10)) top.add({name, QString::number(qint64(n))});
    r.tables << top;
    if (!warnings.isEmpty()) r.add(Level::Review, tr("%1 kernel latency warning(s) are saved").arg(warnings.size()), warnings.last().text.left(200),
                                   tr("An interrupt storm or a long handler: compare the busiest IRQ above with the device that misbehaves."));
    if (withPressure) r.add(Level::Review, tr("%1 softirq peak(s) came with CPU pressure").arg(withPressure), tr("Interrupt work took CPU time from programs: audio dropouts and stutter fit."));
    if (all.isEmpty()) r.add(Level::Unknown, tr("No comparable interrupt counter samples"));
    else if (r.findings.isEmpty()) r.add(Level::Ok, tr("No interrupt peak with pressure or latency warning in the sampled period"));
    return r;
}

struct AudioNode { QString name, quantum, rate; quint32 errors = 0; };

static QMap<quint32, AudioNode> audioNodes(const QString &output, bool &complete) {
    const QStringList lines = output.split(QLatin1Char('\n'));
    const QString prefix = QStringLiteral("S ID QUANT RATE WAIT BUSY W/Q B/Q ERR ");
    bool format = false;
    qsizetype start = -1;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString header = lines.at(i).simplified();
        if (header == prefix + QStringLiteral("NAME") || header == prefix + QStringLiteral("FORMAT NAME")) {
            format = header.endsWith(QStringLiteral("FORMAT NAME"));
            start = i + 1;
        }
    }
    complete = start >= 0;
    QMap<quint32, AudioNode> nodes;
    if (!complete) return nodes;
    static const QRegularExpression row(QStringLiteral(R"(^\s*(?:[A-Za-z!]\s+)?(\d+)\s+(\d+)\s+(\d+)(?:\s+\S+){4}\s+(\d+)( .+)$)"));
    for (qsizetype i = start; i < lines.size(); ++i) {
        if (lines.at(i).trimmed().isEmpty()) continue;
        const auto m = row.match(lines.at(i));
        bool idOk = false, errOk = false;
        const quint32 id = m.captured(1).toUInt(&idOk), errors = m.captured(4).toUInt(&errOk);
        const QString tail = m.captured(5);
        // With FORMAT, pw-top prints one separator, a 16-character field and another separator.
        QString name = format && tail.size() > 17 && tail.at(17).isSpace() ? tail.mid(18).trimmed() : tail.trimmed();
        if (name.startsWith(QStringLiteral("+ ")) || name.startsWith(QStringLiteral("= "))) name = name.mid(2).trimmed();
        if (!idOk || !errOk || name.isEmpty()) {
            complete = false;
            continue;
        }
        nodes.insert(id, AudioNode{name, m.captured(2), m.captured(3), errors});
    }
    return nodes;
}

static QString pipeWireSocketId() {
    const QString runtime = qEnvironmentVariable("PIPEWIRE_RUNTIME_DIR", QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation));
    const QString remote = qEnvironmentVariable("PIPEWIRE_REMOTE", QStringLiteral("pipewire-0"));
    if (runtime.isEmpty() || remote.isEmpty()) return {};
    const QString path = QDir::isAbsolutePath(remote) ? remote : runtime + QLatin1Char('/') + remote;
    struct stat info{};
    if (::stat(QFile::encodeName(path).constData(), &info) != 0 || !S_ISSOCK(info.st_mode)) return {};
    return QStringLiteral("%1:%2:%3:%4").arg(info.st_dev).arg(info.st_ino).arg(info.st_ctim.tv_sec).arg(info.st_ctim.tv_nsec);
}

bool sampleAudioErrors(const QString &boot, qint64 now) {
    const QString server = pipeWireSocketId();
    if (server.isEmpty() || boot.isEmpty()) return false;

    const QString storeName = QStringLiteral("audio-errors");
    const QString path = storePath(storeName);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    // The Centurion window and the session collector both sample: one writer at a time, and a sample of the same
    // graph the other one saved less than AUDIO_SAMPLE_SPACING_S ago is enough.
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock()) return false;
    QJsonObject store = loadStore(storeName);
    const QJsonObject last = store.value(QStringLiteral("last")).toObject();
    const qint64 previous = last.value(QStringLiteral("t")).toInteger();
    const bool sameGraph = last.value(QStringLiteral("boot")).toString() == boot && last.value(QStringLiteral("server")).toString() == server;
    if (sameGraph && now - previous >= 0 && now - previous < AUDIO_SAMPLE_SPACING_S) return false;
    bool complete = false;
    const auto nodes = audioNodes(readPipeWireTop(), complete);
    if (!complete || nodes.isEmpty() || nodes.size() > 256 || server != pipeWireSocketId()) return false;
    const QJsonObject oldNodes = last.value(QStringLiteral("nodes")).toObject();
    // Compare the same node in the same running graph. A disappearance, reset, or long gap starts a new baseline.
    const bool compare = sameGraph && now - previous > 0 && now - previous <= 10 * 60;
    QJsonObject current;
    QJsonArray changes;
    int matched = 0;
    for (auto it = nodes.cbegin(); it != nodes.cend(); ++it) {
        const QString id = QString::number(it.key());
        const AudioNode &node = it.value();
        const QString name = node.name.left(200);
        current.insert(id, QJsonObject{{"name", name}, {"errors", qint64(node.errors)}});
        const QJsonObject old = oldNodes.value(id).toObject();
        const qint64 before = old.value(QStringLiteral("errors")).toInteger(-1);
        if (!compare || old.value(QStringLiteral("name")).toString() != name || before < 0 || before > node.errors) continue;
        ++matched;
        if (before < node.errors && changes.size() < 64)
            changes.append(QJsonObject{{"name", name}, {"errors", node.errors - before}});
    }
    if (matched)
        appendBounded(store, QStringLiteral("samples"), QJsonObject{{"from", previous}, {"t", now}, {"boot", boot}, {"changes", changes}}, 288);
    store.insert(QStringLiteral("schema"), 1);
    store.insert(QStringLiteral("last"), QJsonObject{{"t", now}, {"boot", boot}, {"server", server}, {"nodes", current}});
    return saveStore(storeName, store).isEmpty();
}

static Report audioDropouts(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC34"), tr("PipeWire XRUN counts per node beside CPU pressure, USB audio disconnects and the audio device's power state."));
    diag::Table t;
    t.title = tr("PipeWire nodes (pw-top)");
    t.headers = {tr("Node"), tr("Errors (XRUNs)"), tr("Quantum"), tr("Rate")};
    bool complete = false;
    const auto nodes = audioNodes(src.commands.value(QStringLiteral("pw-top")), complete);
    qint64 xruns = 0;
    for (const AudioNode &node : nodes) {
        xruns += node.errors;
        t.add({node.name, QString::number(node.errors), node.quantum, node.rate}, node.errors ? Level::Review : Level::Info);
    }
    if (!nodes.isEmpty()) r.tables << t;
    if (!complete || nodes.isEmpty()) r.add(Level::Unknown, tr("PipeWire's counters could not be read"));
    const QJsonArray ring = pressure(src);
    double cpu = 0;
    for (const QJsonValue &v : ring) cpu = std::max(cpu, v.toObject().value(QStringLiteral("cpu_some")).toDouble());
    int usbAudio = 0;
    static const QRegularExpression ua(QStringLiteral(R"(snd-usb-audio|snd_usb_audio|USB Audio)"), QRegularExpression::CaseInsensitiveOption);
    for (const diagsrc::LogLine &l : src.kernel) if (ua.match(l.text).hasMatch()) ++usbAudio;
    const QString powerSave = rd(src.root, QStringLiteral("/sys/module/snd_hda_intel/parameters/power_save"), 10);
    diag::Table c;
    c.title = tr("Context");
    c.headers = {tr("Item"), tr("Value")};
    c.add({tr("Peak CPU pressure (sampled period)"), ring.isEmpty() ? QStringLiteral("—") : fmt(cpu, 1) + QStringLiteral(" %")}, cpu >= 20 ? Level::Review : Level::Info);
    c.add({tr("USB audio kernel messages"), QString::number(usbAudio)}, usbAudio ? Level::Review : Level::Info);
    c.add({tr("HDA power saving (s)"), powerSave.isEmpty() ? QStringLiteral("—") : powerSave});
    for (const QString &d : dirs(src.root, QStringLiteral("/sys/bus/pci/devices")))
        if (rd(src.root, QStringLiteral("/sys/bus/pci/devices/") + d + QStringLiteral("/class"), 20).startsWith(QStringLiteral("0x0403")))
            c.add({tr("Audio controller %1").arg(d), rd(src.root, QStringLiteral("/sys/bus/pci/devices/") + d + QStringLiteral("/power/runtime_status"), 20)});
    r.tables << c;
    diag::Table trend;
    trend.title = tr("Audio counter increases (last 24 hours)");
    trend.headers = {tr("From"), tr("To"), tr("Node"), tr("New errors"), tr("Peak CPU pressure"), tr("USB audio kernel messages")};
    const auto history = src.stores.value(QStringLiteral("audio-errors")).toObject().value(QStringLiteral("samples")).toArray();
    int windows = 0;
    for (const auto &v : newestFirst(history)) {
        const QJsonObject interval = v.toObject();
        const qint64 from = interval.value(QStringLiteral("from")).toInteger(), to = interval.value(QStringLiteral("t")).toInteger();
        const QString boot = interval.value(QStringLiteral("boot")).toString();
        if (from <= 0 || to <= from || to > src.now || src.now - to > 24 * 3600) continue;
        ++windows;
        const QJsonArray changes = interval.value(QStringLiteral("changes")).toArray();
        if (changes.isEmpty() || trend.rows.size() >= 100) continue;
        double peak = std::nan("");
        for (const auto &value : ring) {
            const QJsonObject sample = value.toObject();
            const qint64 t = sample.value(QStringLiteral("t")).toInteger();
            if (t < from || t > to || !sameBoot(boot, sample.value(QStringLiteral("boot")).toString())) continue;
            const QJsonValue pressure = sample.value(QStringLiteral("cpu_some"));
            if (pressure.isDouble()) peak = std::isfinite(peak) ? std::max(peak, pressure.toDouble()) : pressure.toDouble();
        }
        const auto logs = kernelBetween(src.kernel, boot, from, to);
        const auto nearbyUsb = std::count_if(logs.begin(), logs.end(), [](const auto &line) { return ua.match(line.text).hasMatch(); });
        for (const auto &change : changes) {
            const auto item = change.toObject();
            trend.add({when(from), when(to), item.value(QStringLiteral("name")).toString(), QString::number(item.value(QStringLiteral("errors")).toInteger()),
                       std::isfinite(peak) ? fmt(peak, 1) + QStringLiteral(" %") : QStringLiteral("—"), QString::number(nearbyUsb)}, Level::Review);
            if (trend.rows.size() >= 100) break;
        }
    }
    if (!trend.rows.isEmpty()) {
        r.tables << trend;
        r.add(Level::Review, tr("PipeWire error counters rose in the recorded history"));
    }
    if (xruns)
        r.add(Level::Review, tr("%1 XRUN(s) in the running PipeWire graph").arg(xruns),
              tr("Current counts cannot date an error. Use the recorded increases to compare with CPU pressure and USB audio messages."));
    else if (complete && !nodes.isEmpty()) r.add(Level::Ok, tr("No XRUN in the running PipeWire graph"));
    if (!windows)
        r.limits << tr("No two comparable PipeWire samples have been saved yet.");
    r.limits << tr("PipeWire is sampled every five minutes while you are logged in to a desktop session (centurion-health-collector) or the window is open. Error increases are shown per node and may share the same cause.");
    return r;
}

static Report bindingChanges(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC35"), tr("PCI and USB devices whose driver changed, that lost their driver or disappeared since the previous boot."));
    const QJsonArray boots = src.stores.value(QStringLiteral("driver-bindings")).toObject().value(QStringLiteral("boots")).toArray();
    QJsonObject prev;
    for (const QJsonValue &item : newestFirst(boots))
        if (!sameBoot(item.toObject().value(QStringLiteral("boot")).toString(), src.currentBoot)) { prev = item.toObject(); break; }
    if (prev.isEmpty()) { r.add(Level::Info, tr("No earlier boot recorded yet"), tr("The bindings are saved once per boot while Centurion runs.")); return r; }
    const auto index = [](const QJsonArray &a) { QHash<QString, QJsonObject> m; for (const QJsonValue &v : a) m.insert(v.toObject().value(QStringLiteral("bus")).toString() + QLatin1Char(':') + v.toObject().value(QStringLiteral("addr")).toString(), v.toObject()); return m; };
    const auto before = index(prev.value(QStringLiteral("devices")).toArray()), after = index(driverBindings(src.root));
    diag::Table t;
    t.title = tr("Changes since %1").arg(when(prev.value(QStringLiteral("t")).toInteger()));
    t.headers = {tr("Device"), tr("ID"), tr("Before"), tr("Now")};
    for (auto it = before.cbegin(); it != before.cend(); ++it) {
        const QJsonObject b = it.value();
        if (!after.contains(it.key())) { t.add({it.key(), b.value(QStringLiteral("id")).toString(), b.value(QStringLiteral("driver")).toString(), tr("gone")}, b.value(QStringLiteral("bus")).toString() == QStringLiteral("pci") ? Level::Review : Level::Info); continue; }
        const QJsonObject a = after.value(it.key());
        if (a.value(QStringLiteral("id")) != b.value(QStringLiteral("id"))) {
            t.add({it.key(), b.value(QStringLiteral("id")).toString() + QStringLiteral(" → ") + a.value(QStringLiteral("id")).toString(), tr("another device"), tr("another device")}, Level::Info);
            continue;
        }
        if (a.value(QStringLiteral("driver")) != b.value(QStringLiteral("driver")))
            t.add({it.key(), a.value(QStringLiteral("id")).toString(), b.value(QStringLiteral("driver")).toString(tr("(none)")), a.value(QStringLiteral("driver")).toString().isEmpty() ? tr("(none)") : a.value(QStringLiteral("driver")).toString()},
                  a.value(QStringLiteral("driver")).toString().isEmpty() ? Level::Review : Level::Info);
    }
    for (auto it = after.cbegin(); it != after.cend(); ++it)
        if (!before.contains(it.key()) && it.value().value(QStringLiteral("bus")).toString() == QStringLiteral("pci"))
            t.add({it.key(), it.value().value(QStringLiteral("id")).toString(), tr("absent"), it.value().value(QStringLiteral("driver")).toString()});
    r.tables << t;
    int lost = 0, gone = 0;
    for (int i = 0; i < t.rows.size(); ++i) {
        if (t.rows[i].at(3) == tr("(none)")) ++lost;
        if (t.rows[i].at(3) == tr("gone") && t.levels[i] == Level::Review) ++gone;
    }
    if (lost) r.add(Level::Review, tr("%1 device(s) have no driver now that had one before").arg(lost), tr("A kernel or driver update did not bring the module back, or it failed to load."),
                    tr("See Firmware changes (HC37) for load failures."));
    if (gone) r.add(Level::Review, tr("%1 PCI device(s) are gone since the previous boot").arg(gone), tr("A device that falls off the bus (dGPU, Wi-Fi, NVMe) or was turned off in the BIOS."));
    if (r.findings.isEmpty()) r.add(Level::Ok, t.rows.isEmpty() ? tr("No driver binding changed since the previous boot") : tr("Only expected changes (USB devices plugged in or out)"));
    return r;
}

// ── HC36 service health / HC38 system clock / HC51 device identity ──────────────────────────────────

static Report serviceHealth(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC36"), tr("Centurion's services under systemd or OpenRC: running state, restarts, and whether what they produce is fresh."));
    const bool systemd = QFileInfo::exists(src.root + QStringLiteral("/run/systemd/system"));
    const bool openrc = QFileInfo::exists(src.root + QStringLiteral("/run/openrc"));
    diag::Table t;
    t.title = systemd ? tr("Services (systemd)") : openrc ? tr("Services (OpenRC)") : tr("Services");
    t.headers = {tr("Service"), tr("State"), tr("Restarts"), tr("Last result")};
    for (const QString &u : serviceUnits()) {
        if (systemd) {
            const QString out = src.commands.value(QStringLiteral("systemctl:") + u);
            QHash<QString, QString> p;
            for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) p.insert(line.section(QLatin1Char('='), 0, 0), line.section(QLatin1Char('='), 1));
            if (p.value(QStringLiteral("LoadState")) == QStringLiteral("not-found") || out.isEmpty()) continue;
            const QString state = p.value(QStringLiteral("ActiveState")) + QLatin1Char('/') + p.value(QStringLiteral("SubState"));
            const int restarts = p.value(QStringLiteral("NRestarts")).toInt();
            const QString result = p.value(QStringLiteral("Result"));
            const bool failed = p.value(QStringLiteral("ActiveState")) == QStringLiteral("failed");
            t.add({u, state, QString::number(restarts), result}, failed ? Level::Attention : restarts > 2 ? Level::Review : Level::Ok);
            if (failed) r.add(Level::Attention, tr("%1 has failed").arg(u), tr("Result: %1, exit status %2.").arg(result, p.value(QStringLiteral("ExecMainStatus"))),
                              tr("journalctl -u %1 shows why.").arg(u));
            else if (restarts > 2) r.add(Level::Review, tr("%1 restarted %2 times").arg(u).arg(restarts));
        } else if (openrc) {
            const bool started = QFileInfo::exists(src.root + QStringLiteral("/run/openrc/started/") + u);
            const bool failed = QFileInfo::exists(src.root + QStringLiteral("/run/openrc/failed/") + u);
            const bool installed = QFileInfo::exists(src.root + QStringLiteral("/etc/init.d/") + u);
            if (!installed) continue;
            t.add({u, failed ? tr("failed") : started ? tr("started") : tr("stopped"), QStringLiteral("—"), QString()}, failed ? Level::Attention : Level::Info);
            if (failed) r.add(Level::Attention, tr("%1 has failed").arg(u), QString(), tr("rc-service %1 status, and its log.").arg(u));
        }
    }
    r.tables << t;
    // Expected outputs.
    diag::Table o;
    o.title = tr("Expected outputs");
    o.headers = {tr("Output"), tr("Last written"), tr("State")};
    const auto fresh = [&](const QString &name, const QString &path, qint64 maxAge) {
        const QFileInfo fi(src.root + path);
        const qint64 m = fi.exists() ? fi.lastModified().toSecsSinceEpoch() : 0;
        const bool ok = m && src.now - m <= maxAge;
        o.add({name, m ? when(m) : tr("missing"), ok ? tr("fresh") : tr("stale")}, ok ? Level::Ok : Level::Review);
        return ok;
    };
    const qint64 interval = std::max<qint64>(5, src.flight.value(QStringLiteral("interval")).toInteger());
    if (!fresh(tr("Flight recorder ring (boot-guard watch)"), QStringLiteral("/var/lib/centurion/flight.ring"), 3 * interval))
        r.add(Level::Review, tr("The flight recorder ring is not being written"), tr("centurion-boot-guard watch is stopped or not installed."));
    r.tables << o;
    if (!systemd && !openrc) r.limits << tr("Neither systemd nor OpenRC is detected; service states are not read.");
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("Centurion's services run and their outputs are fresh"));
    return r;
}

static Report systemClock(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC38"), tr("Clock jumps, clocksource changes and time inconsistencies after sleep."));
    const QString &root = src.root;
    const QString cs = rd(root, QStringLiteral("/sys/devices/system/clocksource/clocksource0/current_clocksource"), 40);
    const QString avail = rd(root, QStringLiteral("/sys/devices/system/clocksource/clocksource0/available_clocksource"), 200);
    diag::Table t;
    t.title = tr("Clock");
    t.headers = {tr("Item"), tr("Value")};
    t.add({tr("Clocksource"), cs}, cs == QStringLiteral("tsc") || cs.isEmpty() ? Level::Ok : Level::Review);
    t.add({tr("Available"), avail});
    const double rtc = num(root, QStringLiteral("/sys/class/rtc/rtc0/since_epoch"));
    if (std::isfinite(rtc)) {
        double off = rtc - double(src.now);
        // An RTC kept in local time is off by the UTC offset: that is a setting, not drift.
        const int utcOff = QDateTime::currentDateTime().offsetFromUtc();
        if (std::abs(off - utcOff) < std::abs(off)) off -= utcOff;
        t.add({tr("Hardware clock offset"), tr("%1 s").arg(fmt(off, 0))}, std::abs(off) > 120 ? Level::Review : Level::Ok);
        if (std::abs(off) > 120) r.add(Level::Review, tr("The hardware clock is %1 s off the system time").arg(fmt(off, 0)), tr("Time after a cold boot starts wrong until it syncs."));
    }
    r.tables << t;
    static const QRegularExpression unstable(QStringLiteral(R"(clocksource.*unstable|Marking clock source .* as unstable|Switched to clocksource|TSC.*(unstable|skew|marked)|timekeeping watchdog)"), QRegularExpression::CaseInsensitiveOption);
    diag::Table k;
    k.title = tr("Kernel clock messages");
    k.headers = {tr("When"), tr("Line")};
    for (const diagsrc::LogLine &l : src.kernel) if (unstable.match(l.text).hasMatch()) k.add({l.time, l.text.left(160)}, l.text.contains(QStringLiteral("unstable"), Qt::CaseInsensitive) ? Level::Review : Level::Info);
    r.tables << k;
    for (int i = 0; i < k.rows.size(); ++i)
        if (k.levels[i] == Level::Review) {
            r.add(Level::Review, tr("The kernel marked a clocksource unstable"), k.rows[i].at(1), tr("Often after a firmware update or with an unstable CPU tuning; the kernel falls back to a slower clock."));
            break;
        }
    // Flight recorder: time going backwards or gaps far larger than the interval within one boot.
    int back = 0;
    const QJsonArray s = src.flight.value(QStringLiteral("samples")).toArray();
    for (int i = 1; i < s.size(); ++i)
        if (s.at(i).toObject().value(QStringLiteral("t")).toInteger() < s.at(i - 1).toObject().value(QStringLiteral("t")).toInteger()) ++back;
    if (back) r.add(Level::Review, tr("The wall clock went backwards %1 time(s) in the flight recorder").arg(back), tr("A time sync step or a manual change; logs ordered by time can mislead around it."));
    // Sleep log: hardware sleep longer than the wall time it took.
    int bad = 0;
    for (const QJsonObject &x : src.sleeps) {
        const double wall = x.value(QStringLiteral("end")).toDouble() - x.value(QStringLiteral("start")).toDouble();
        const double hw = x.value(QStringLiteral("hw_sleep_us")).toDouble(-1) / 1e6;
        if (wall < 0 || (hw > 0 && hw > wall + 60)) ++bad;
    }
    if (bad) r.add(Level::Review, tr("%1 sleep(s) have inconsistent times").arg(bad), tr("The recorded wake is before the sleep, or the hardware slept longer than the wall clock passed."));
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("No clock jump or clocksource problem found"));
    return r;
}

static Report deviceIdentity(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC51"), tr("Devices replaced at the same place: each one keeps its own history, so an old device's errors or wear are not counted for the new one."));
    diag::Table t;
    t.title = tr("Replacements");
    t.headers = {tr("Place"), tr("Earlier device"), tr("Now"), tr("Seen from")};
    // PCI and USB: one address, several ids across the recorded boots.
    const QJsonArray boots = src.stores.value(QStringLiteral("driver-bindings")).toObject().value(QStringLiteral("boots")).toArray();
    QHash<QString, QList<QPair<qint64, QString>>> at;
    for (const QJsonValue &b : boots)
        for (const QJsonValue &d : b.toObject().value(QStringLiteral("devices")).toArray()) {
            const QJsonObject o = d.toObject();
            if (o.value(QStringLiteral("bus")).toString() != QStringLiteral("pci")) continue;  // USB ports change devices all the time
            auto &list = at[o.value(QStringLiteral("addr")).toString()];
            const QString id = o.value(QStringLiteral("id")).toString() + QLatin1Char(' ') + o.value(QStringLiteral("sub")).toString();
            if (list.isEmpty() || list.last().second != id) list << qMakePair(b.toObject().value(QStringLiteral("t")).toInteger(), id);
        }
    for (auto it = at.cbegin(); it != at.cend(); ++it)
        for (int i = 1; i < it.value().size(); ++i)
            t.add({tr("PCI %1").arg(it.key()), it.value()[i - 1].second, it.value()[i].second, when(it.value()[i].first)}, Level::Info);
    // Drives: the same model under more than one identity.
    const QJsonObject disks = src.stores.value(QStringLiteral("smart")).toObject().value(QStringLiteral("disks")).toObject();
    QHash<QString, QStringList> byModel;
    for (auto it = disks.begin(); it != disks.end(); ++it) byModel[it.value().toObject().value(QStringLiteral("model")).toString()] << it.key();
    for (auto it = byModel.cbegin(); it != byModel.cend(); ++it)
        if (it.value().size() > 1) t.add({tr("Drive model %1").arg(it.key()), tr("%n separate drive record(s)", nullptr, int(it.value().size())), QString(), QString()}, Level::Info);
    // Battery: the design capacity changed.
    double design = 0;
    QString since;
    for (const QJsonValue &v : src.stores.value(QStringLiteral("battery")).toObject().value(QStringLiteral("capacity")).toArray()) {
        const double d = v.toObject().value(QStringLiteral("design")).toDouble();
        if (d <= 0) continue;
        if (design > 0 && std::abs(d - design) > design * 0.02)
            t.add({tr("Battery"), tr("design %1 Wh").arg(fmt(design, 1)), tr("design %1 Wh").arg(fmt(d, 1)), v.toObject().value(QStringLiteral("d")).toString()}, Level::Review);
        design = d;
    }
    r.tables << t;
    if (t.rows.isEmpty()) r.add(Level::Ok, tr("No replaced device in the records"));
    else {
        r.add(Level::Info, tr("%1 replacement(s) or separate record(s)").arg(t.rows.size()),
              tr("PCIe error history (HC27) and drive trends (HC24) keep each device apart by its id; a battery whose design capacity changed starts a new trend."));
        for (int i = 0; i < t.rows.size(); ++i)
            if (t.levels[i] == Level::Review) r.add(Level::Review, tr("The battery's design capacity changed on %1").arg(t.rows[i].at(3)),
                                                   tr("A new battery: wear and capacity confidence (HC42) before this date belong to the old one."));
    }
    return r;
}

Report systemReport(const QString &code, const Sources &src) {
    if (code == QStringLiteral("HC19")) return driverConsistency(src);
    if (code == QStringLiteral("HC20")) return pressureTimeline(src);
    if (code == QStringLiteral("HC21")) return oomScope(src);
    if (code == QStringLiteral("HC22")) return zramEfficiency(src);
    if (code == QStringLiteral("HC23")) return leakSuspects(src);
    if (code == QStringLiteral("HC24")) return nvmeTrends(src);
    if (code == QStringLiteral("HC25")) return storageStalls(src);
    if (code == QStringLiteral("HC26")) return fillForecast(src);
    if (code == QStringLiteral("HC27")) return pcieHistory(src);
    if (code == QStringLiteral("HC28")) return memoryStability(src);
    if (code == QStringLiteral("HC30")) return display(src);
    if (code == QStringLiteral("HC31")) return vulkanAudit(src);
    if (code == QStringLiteral("HC32")) return usbDisconnects(src);
    if (code == QStringLiteral("HC33")) return irqLatency(src);
    if (code == QStringLiteral("HC34")) return audioDropouts(src);
    if (code == QStringLiteral("HC35")) return bindingChanges(src);
    if (code == QStringLiteral("HC36")) return serviceHealth(src);
    if (code == QStringLiteral("HC38")) return systemClock(src);
    if (code == QStringLiteral("HC51")) return deviceIdentity(src);
    return {};
}

}  // namespace healthcenter
