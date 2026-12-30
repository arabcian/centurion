// Health Center: power, sleep and cooling (features 10, 11, 13–18, 39–45).
#include "healthcenter_p.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>

namespace healthcenter {

using Report = diag::Report;  // (also keeps lupdate from taking "diag" for the translation context)

using diag::Level;

static QJsonArray flightSamples(const Sources &src) {
    QJsonArray all = src.flightPrev.value(QStringLiteral("samples")).toArray();
    for (const QJsonValue &v : src.flight.value(QStringLiteral("samples")).toArray()) all.append(v);
    return all;
}

static double median(QList<double> v) {
    if (v.isEmpty()) return std::nan("");
    std::sort(v.begin(), v.end());
    return v.size() % 2 ? v.at(v.size() / 2) : (v.at(v.size() / 2 - 1) + v.at(v.size() / 2)) / 2;
}

static qint64 dayStart(const QString &isoDate) {
    const QDate d = QDate::fromString(isoDate, Qt::ISODate);
    return d.isValid() ? d.startOfDay().toSecsSinceEpoch() : 0;
}

static void flatten(const QJsonObject &o, const QString &prefix, QMap<QString, QString> &out) {
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (it.key() == QStringLiteral("t")) continue;
        if (it.value().isObject()) flatten(it.value().toObject(), prefix + it.key() + QLatin1Char('/'), out);
        else out.insert(prefix + it.key(), it.value().toVariant().toString());
    }
}

QStringList limitsDiff(const QJsonObject &before, const QJsonObject &after) {
    QMap<QString, QString> a, b;
    flatten(before, QString(), a);
    flatten(after, QString(), b);
    QStringList keys = a.keys() + b.keys();
    keys.removeDuplicates();
    std::sort(keys.begin(), keys.end());
    QStringList out;
    for (const QString &k : keys)
        // Saved in the record: language-neutral, not tr("(none)") in the language of the moment.
        if (a.value(k) != b.value(k)) out << QStringLiteral("%1: %2 → %3").arg(k, a.value(k, QStringLiteral("—")), b.value(k, QStringLiteral("—")));
    return out;
}

// ── HC10 effective power limits ───────────────────────────────────────────────────────────────────────


static Report powerLimits(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC10"), tr("The power profile and the firmware targets beside the limits the CPU and GPU drivers report, "
                                                     "and every later change the samplers saw. The dGPU is not woken to read its limit."));
    const QJsonObject now = powerLimitsSample(src.root);
    QMap<QString, QString> flat;
    flatten(now, QString(), flat);
    diag::Table t;
    t.title = tr("Now");
    t.headers = {tr("Source"), tr("Value")};
    for (auto it = flat.cbegin(); it != flat.cend(); ++it) t.add({it.key(), it.value()});
    r.tables << t;
    // The firmware targets against the observed package power: a target the CPU never reaches is not in effect.
    const QJsonObject fw = now.value(QStringLiteral("firmware")).toObject();
    const QJsonObject rapl = now.value(QStringLiteral("rapl_w")).toObject();
    double peak = -1;
    for (const QJsonValue &v : src.flight.value(QStringLiteral("samples")).toArray()) peak = std::max(peak, v.toObject().value(QStringLiteral("pkg_w")).toDouble(-1));
    double sustained = std::nan("");
    for (auto it = fw.begin(); it != fw.end(); ++it)
        if (it.key().contains(QStringLiteral("spl"), Qt::CaseInsensitive) || it.key().contains(QStringLiteral("pl1"), Qt::CaseInsensitive))
            sustained = it.value().toVariant().toDouble();
    if (fw.isEmpty() && rapl.isEmpty())
        r.add(Level::Unknown, tr("Neither the firmware nor the CPU driver reports a power limit here"),
              tr("Only the platform profile (%1) is known.").arg(now.value(QStringLiteral("profile")).toString(tr("not exported"))));
    else if (std::isfinite(sustained) && peak > 0 && peak < sustained * 0.6)
        r.add(Level::Info, tr("The CPU reached at most %1 W of its %2 W sustained target in the recorded period").arg(fmt(peak, 0), fmt(sustained, 0)),
              tr("Either the load was light, or another limit (temperature, current, the driver) holds it lower. Throttling reasons (HC11) tells which."));
    else r.add(Level::Ok, tr("Power limits are reported"), tr("Profile: %1.").arg(now.value(QStringLiteral("profile")).toString(tr("not exported"))));
    const QMap<QString, QString> hw = [&] { QMap<QString, QString> m; flatten(now.value(QStringLiteral("gpu")).toObject(), QString(), m); return m; }();
    if (hw.isEmpty()) r.limits << tr("NVIDIA limits are read only by the GPU page while the dGPU is awake; here they would wake it.");
    // Changes the sampler recorded.
    const QJsonArray changes = src.stores.value(QStringLiteral("power-limits")).toObject().value(QStringLiteral("changes")).toArray();
    diag::Table c;
    c.title = tr("Changes");
    c.headers = {tr("When"), tr("Change")};
    for (const QJsonValue &item : newestFirst(changes)) {
        const QJsonObject o = item.toObject();
        c.add({when(o.value(QStringLiteral("t")).toInteger()), o.value(QStringLiteral("what")).toString()}, Level::Review);
    }
    r.tables << c;
    int recent = 0;
    for (const QJsonValue &v : changes) if (src.now - v.toObject().value(QStringLiteral("t")).toInteger() < 7 * 86400) ++recent;
    if (recent) r.add(Level::Review, tr("%1 power limit change(s) in the last 7 days").arg(recent),
                      tr("A limit that changes on its own (firmware, a daemon) can explain a sudden drop in performance."));
    if (changes.isEmpty()) r.limits << tr("Changes are recorded while you are logged in to a desktop session (centurion-health-collector) or Centurion runs.");
    return r;
}

// ── HC11 throttling reasons ───────────────────────────────────────────────────────────────────────────

static Report throttling(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC11"), tr("What limits the CPU: temperature, power, current, a frequency cap or the platform profile, from the counters this "
                                                     "hardware exposes and from the flight recorder."));
    const QString &root = src.root;
    diag::Table t;
    t.title = tr("Counters and caps");
    t.headers = {tr("Reason"), tr("Reading"), tr("Meaning")};
    // Intel thermal throttle counters (since boot).
    qint64 core = 0, pkg = -1;  // -1: no CPU exports a package counter
    bool counters = false;
    for (const QString &c : dirs(root, QStringLiteral("/sys/devices/system/cpu"), QStringLiteral("cpu[0-9]*"))) {
        bool ok = false;
        const double a = num(root, QStringLiteral("/sys/devices/system/cpu/") + c + QStringLiteral("/thermal_throttle/core_throttle_count"), &ok);
        if (!ok) continue;
        counters = true;
        core += qint64(a);
        const double p = num(root, QStringLiteral("/sys/devices/system/cpu/") + c + QStringLiteral("/thermal_throttle/package_throttle_count"), &ok);
        if (ok) pkg = std::max(pkg, qint64(p));
    }
    if (counters) {
        t.add({tr("Thermal (core)"), QString::number(core), tr("times a core hit its temperature limit since boot")}, core ? Level::Review : Level::Ok);
        if (pkg >= 0) t.add({tr("Thermal (package)"), QString::number(pkg), tr("times the package hit its temperature limit since boot")}, pkg ? Level::Review : Level::Ok);
        const qint64 hits = core + std::max<qint64>(pkg, 0);
        if (hits > 0) r.add(Level::Review, tr("The CPU hit its temperature limit %1 time(s) since boot").arg(hits),
                                  tr("Heavy sustained load does this on thin laptops; many hits at light load point to cooling."));
    } else r.limits << tr("This CPU exports no thermal throttle counters (AMD); temperature limiting is estimated from the flight recorder.");
    const double maxF = num(root, QStringLiteral("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq")), hwF = num(root, QStringLiteral("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq"));
    if (std::isfinite(maxF) && std::isfinite(hwF)) {
        const bool capped = maxF < hwF * 0.98;
        t.add({tr("Frequency cap"), tr("%1 of %2 MHz").arg(fmt(maxF / 1000, 0), fmt(hwF / 1000, 0)), capped ? tr("a software cap is set") : tr("no cap")},
              capped ? Level::Review : Level::Ok);
        if (capped) r.add(Level::Review, tr("The CPU frequency is capped at %1 MHz").arg(fmt(maxF / 1000, 0)), tr("Its hardware maximum is %1 MHz.").arg(fmt(hwF / 1000, 0)),
                          tr("A profile, a power daemon or a manual setting set scaling_max_freq."));
    }
    const QString boost = rd(root, QStringLiteral("/sys/devices/system/cpu/cpufreq/boost"), 10);
    if (!boost.isEmpty()) t.add({tr("Boost"), boost == QStringLiteral("1") ? tr("on") : tr("off"), tr("off holds the CPU at its base clock")}, boost == QStringLiteral("0") ? Level::Review : Level::Ok);
    // intel_pstate has its own switch, and the firmware one above it (MSR 0x1A0 bit 38, as root last read it).
    if (const QString noTurbo = rd(root, QStringLiteral("/sys/devices/system/cpu/intel_pstate/no_turbo"), 10); boost.isEmpty() && !noTurbo.isEmpty()) {
        const bool firmware = QJsonDocument::fromJson(rd(root, QStringLiteral("/run/centurion/debugfs.json"), 256 * 1024).toUtf8()).object()
                                  .value(QStringLiteral("firmware#turbo_off")).toBool();
        t.add({tr("Boost"), firmware ? tr("switched off by the firmware") : noTurbo == QStringLiteral("1") ? tr("off") : tr("on"), tr("off holds the CPU at its base clock")},
              firmware || noTurbo == QStringLiteral("1") ? Level::Review : Level::Ok);
        if (firmware) r.add(Level::Review, tr("The firmware has switched turbo off"), tr("The CPU stays at its base clock (MSR 0x1A0 bit 38). Linux cannot switch it back on."),
                            tr("Try another power profile, then the BIOS setup."));
    }
    const QString profile = rd(root, QStringLiteral("/sys/firmware/acpi/platform_profile"), 40);
    if (!profile.isEmpty()) t.add({tr("Platform profile"), profile, tr("the firmware's power and fan target")}, profile.contains(QStringLiteral("quiet")) || profile.contains(QStringLiteral("low-power")) ? Level::Info : Level::Ok);
    // Thermal zones near a passive trip point.
    for (const QString &z : dirs(root, QStringLiteral("/sys/class/thermal"), QStringLiteral("thermal_zone*"))) {
        const QString base = QStringLiteral("/sys/class/thermal/") + z;
        const double temp = num(root, base + QStringLiteral("/temp")) / 1000;
        for (int i = 0; i < 8; ++i) {
            const QString type = rd(root, base + QStringLiteral("/trip_point_%1_type").arg(i), 20);
            if (type.isEmpty()) break;
            if (type != QStringLiteral("passive")) continue;
            const double trip = num(root, base + QStringLiteral("/trip_point_%1_temp").arg(i)) / 1000;
            if (std::isfinite(temp) && std::isfinite(trip) && trip > 0 && temp >= trip - 3)  // 0 °C and below: a trip the firmware left out
                t.add({tr("Thermal zone %1").arg(rd(root, base + QStringLiteral("/type"), 40)), tr("%1 °C, passive at %2 °C").arg(fmt(temp, 0), fmt(trip, 0)),
                       tr("the kernel is reducing speed for this zone")}, Level::Review);
        }
    }
    // Flight recorder: frequency against temperature and power.
    const QJsonArray s = src.flight.value(QStringLiteral("samples")).toArray();
    int hot = 0, hotSlow = 0, n = 0;
    double topMhz = 0;
    for (const QJsonValue &v : s) topMhz = std::max(topMhz, v.toObject().value(QStringLiteral("mhz")).toDouble());
    for (const QJsonValue &v : s) {
        const QJsonObject o = v.toObject();
        const double c = o.value(QStringLiteral("cpu_c")).toDouble(-1), mhz = o.value(QStringLiteral("mhz")).toDouble(-1);
        if (c < 0 || mhz <= 0) continue;
        ++n;
        if (c >= 95) { ++hot; if (mhz < topMhz * 0.75) ++hotSlow; }
    }
    if (n) {
        t.add({tr("Time at ≥ 95 °C (flight recorder)"), tr("%1 of %2 samples").arg(hot).arg(n), tr("of those, %1 with the clock 25 % below its top").arg(hotSlow)},
              hotSlow * 10 > n ? Level::Review : Level::Info);
        if (hotSlow * 10 > n) r.add(Level::Review, tr("The CPU ran hot and slowed down in %1 % of the recorded samples").arg(hotSlow * 100 / n),
                                    tr("Temperature is the limiting factor in this period."), tr("See Passive cooling trend (HC39) for whether cooling got worse."));
    } else r.limits << tr("The flight recorder has no samples of this boot.");
    r.tables << t;
    r.limits << tr("Current (EDC/TDC) and NVIDIA throttle reasons are not readable without waking the dGPU or root access to model-specific registers.");
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("No throttling reason stands out"));
    return r;
}

// ── HC13 before / after sleep ─────────────────────────────────────────────────────────────────────────

QStringList sleepDiff(const QJsonObject &before, const QJsonObject &after) {
    QStringList out;
    const QJsonObject a = before.value(QStringLiteral("pci")).toObject(), b = after.value(QStringLiteral("pci")).toObject();
    for (auto it = a.begin(); it != a.end(); ++it) {
        const QJsonObject x = it.value().toObject();
        if (!b.contains(it.key())) { out << tr("%1 (%2) is gone after sleep").arg(it.key(), x.value(QStringLiteral("id")).toString()); continue; }
        const QJsonObject y = b.value(it.key()).toObject();
        if (x.value(QStringLiteral("driver")) != y.value(QStringLiteral("driver")))
            out << tr("%1: driver %2 → %3").arg(it.key(), x.value(QStringLiteral("driver")).toString(tr("(none)")), y.value(QStringLiteral("driver")).toString(tr("(none)")));
        if (x.contains(QStringLiteral("link")) && y.contains(QStringLiteral("link")) && x.value(QStringLiteral("link")) != y.value(QStringLiteral("link")))
            out << tr("%1: PCIe link %2 → %3").arg(it.key(), x.value(QStringLiteral("link")).toString(), y.value(QStringLiteral("link")).toString());
    }
    for (auto it = b.begin(); it != b.end(); ++it)
        if (!a.contains(it.key())) out << tr("%1 (%2) appeared after sleep").arg(it.key(), it.value().toObject().value(QStringLiteral("id")).toString());
    QMap<QString, QString> la, lb;
    flatten(before.value(QStringLiteral("limits")).toObject(), QString(), la);
    flatten(after.value(QStringLiteral("limits")).toObject(), QString(), lb);
    for (auto it = la.cbegin(); it != la.cend(); ++it)
        if (lb.contains(it.key()) && lb.value(it.key()) != it.value()) out << tr("Power limit %1: %2 → %3").arg(it.key(), it.value(), lb.value(it.key()));
    const QJsonObject ta = before.value(QStringLiteral("temps")).toObject(), tb = after.value(QStringLiteral("temps")).toObject();
    for (auto it = ta.begin(); it != ta.end(); ++it) {
        if (!tb.contains(it.key())) { out << tr("Sensor %1 no longer reads after sleep").arg(it.key()); continue; }
        const double d = tb.value(it.key()).toDouble() - it.value().toDouble();
        if (std::abs(d) >= 15) out << tr("Sensor %1: %2 → %3 °C").arg(it.key(), fmt(it.value().toDouble(), 0), fmt(tb.value(it.key()).toDouble(), 0));
    }
    return out;
}

static Report sleepDifferences(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC13"), tr("Before each sleep and after the wake, Centurion notes PCIe links, drivers, power limits, sensors and the GPUs. "
                                                     "This lists what came back different."));
    const QJsonArray items = src.stores.value(QStringLiteral("sleep-diffs")).toObject().value(QStringLiteral("items")).toArray();
    diag::Table t;
    t.title = tr("Sleeps");
    t.headers = {tr("Slept"), tr("Woke"), tr("Differences")};
    int withDiff = 0;
    QMap<QString, int> repeated;
    for (const QJsonValue &item : newestFirst(items)) {
        const QJsonObject o = item.toObject();
        const QJsonObject before = o.value(QStringLiteral("before")).toObject(), after = o.value(QStringLiteral("after")).toObject();
        const QStringList d = sleepDiff(before, after);
        if (!d.isEmpty()) ++withDiff;
        for (const QString &x : d) ++repeated[x];
        t.add({when(before.value(QStringLiteral("t")).toInteger()), when(after.value(QStringLiteral("t")).toInteger()),
               d.isEmpty() ? tr("none") : d.join(QStringLiteral("; "))}, d.isEmpty() ? Level::Ok : Level::Review);
    }
    r.tables << t;
    // The sleep log's own dGPU note.
    int dgpuChanged = 0;
    for (const QJsonObject &s : src.sleeps)
        if (s.contains(QStringLiteral("dgpu_before")) && s.value(QStringLiteral("dgpu_before")) != s.value(QStringLiteral("dgpu_after"))) ++dgpuChanged;
    if (dgpuChanged) r.add(Level::Info, tr("The dGPU state differed before and after %1 sleep(s) in the sleep log").arg(dgpuChanged));
    if (items.isEmpty()) r.add(Level::Info, tr("No sleep was recorded with Centurion running yet"));
    else if (withDiff) {
        for (auto it = repeated.cbegin(); it != repeated.cend(); ++it)
            if (it.value() > 1) r.add(Level::Review, tr("Repeats after %1 sleeps: %2").arg(it.value()).arg(it.key()));
        if (r.findings.isEmpty()) r.add(Level::Review, tr("%1 of %2 sleep(s) came back with a difference").arg(withDiff).arg(items.size()));
    } else r.add(Level::Ok, tr("All %1 recorded sleep(s) came back the same").arg(items.size()));
    r.limits << tr("Link speed of a device that was asleep before the sleep is not read (reading it would wake it).");
    return r;
}

// ── HC14 GPU power state residency / HC15 dGPU wake-ups ──────────────────────────────────────────────

static Report gpuResidency(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC14"), tr("Time each GPU spent active (D0) and in runtime suspend (D3hot or D3cold), and the failed transitions the log shows."));
    const QString &root = src.root;
    diag::Table t;
    t.title = tr("GPUs (since boot)");
    t.headers = {tr("Device"), tr("Driver"), tr("Now"), tr("Active"), tr("Suspended"), tr("Suspended share"), tr("D3cold allowed")};
    QStringList gpus;
    for (const QString &d : dirs(root, QStringLiteral("/sys/bus/pci/devices"))) {
        const QString base = QStringLiteral("/sys/bus/pci/devices/") + d;
        if (!rd(root, base + QStringLiteral("/class"), 20).startsWith(QStringLiteral("0x03"))) continue;
        const double a = num(root, base + QStringLiteral("/power/runtime_active_time")), s = num(root, base + QStringLiteral("/power/runtime_suspended_time"));
        const QString state = rd(root, base + QStringLiteral("/power_state"), 20);
        const QString status = rd(root, base + QStringLiteral("/power/runtime_status"), 20);
        const QString driver = QFileInfo(root + base + QStringLiteral("/driver")).symLinkTarget().section(QLatin1Char('/'), -1);
        const double share = std::isfinite(a) && std::isfinite(s) && a + s > 0 ? 100 * s / (a + s) : std::nan("");
        const auto time = [](double ms) { return std::isfinite(ms) ? diagsrc::duration(qint64(ms / 1000)) : QStringLiteral("—"); };
        gpus << d;
        t.add({d, driver, state.isEmpty() ? status : QStringLiteral("%1 (%2)").arg(state, status), time(a), time(s), std::isfinite(share) ? fmt(share, 0) + QStringLiteral(" %") : QStringLiteral("—"),
               rd(root, base + QStringLiteral("/d3cold_allowed"), 4) == QStringLiteral("1") ? tr("yes") : tr("no")});
    }
    r.tables << t;
    // Daily history (dgpu.json): awake / asleep on AC and battery.
    const QJsonObject days = src.stores.value(QStringLiteral("dgpu")).toObject().value(QStringLiteral("days")).toObject();
    diag::Table h;
    h.title = tr("dGPU by day");
    h.headers = {tr("Day"), tr("Awake on battery"), tr("Asleep on battery"), tr("Awake on AC")};
    QStringList keys = days.keys();
    std::sort(keys.begin(), keys.end(), std::greater<>());
    for (const QString &k : keys.mid(0, 30)) {
        const QJsonObject d = days.value(k).toObject();
        const QJsonObject bat = d.value(QStringLiteral("bat")).toObject(), ac = d.value(QStringLiteral("ac")).toObject();
        h.add({k, diagsrc::duration(qint64(bat.value(QStringLiteral("awake_ms")).toDouble() / 1000)), diagsrc::duration(qint64(bat.value(QStringLiteral("asleep_ms")).toDouble() / 1000)),
               diagsrc::duration(qint64(ac.value(QStringLiteral("awake_ms")).toDouble() / 1000))});
    }
    r.tables << h;
    // Any PCIe device can fail a transition. A GPU's line names an address of the table above or starts with its driver
    // (a GPU that fell off the bus is no longer in the table).
    static const QRegularExpression driverLine(QStringLiteral(R"(^(NVRM|nvidia|nouveau|amdgpu|i915|xe)\b)"));
    const auto ofGpu = [&gpus](const QString &text) {
        return driverLine.match(text).hasMatch() || std::any_of(gpus.cbegin(), gpus.cend(), [&text](const QString &d) { return text.contains(d, Qt::CaseInsensitive); });
    };
    // An event and the kernel line it was made from have the same boot and kernel sequence number: one failure.
    QSet<QString> failed;
    const auto count = [&failed](const diagsrc::LogLine &l) { failed.insert(l.boot.left(8) + QLatin1Char('/') + QString::number(l.seq)); };
    for (const diagsrc::LogLine &l : src.events) if (l.kind == QStringLiteral("d3cold") && ofGpu(l.text)) count(l);
    static const QRegularExpression fail(QStringLiteral(R"(Unable to change power state|not ready \d+ms after|fallen off the bus|D3cold.*fail)"), QRegularExpression::CaseInsensitiveOption);
    for (const diagsrc::LogLine &l : src.kernel) if (fail.match(l.text).hasMatch() && ofGpu(l.text)) count(l);
    if (!failed.isEmpty()) r.add(Level::Review, tr("%1 failed or slow power transition(s) in the saved logs").arg(failed.size()), tr("See the GPU recovery timeline (HC12) for what followed."));
    else r.add(t.rows.isEmpty() ? Level::Unknown : Level::Ok, t.rows.isEmpty() ? tr("No GPU found") : tr("No failed power transition in the saved logs"));
    r.limits << tr("The kernel counts D3hot and D3cold together as suspended; power_state shows only the state now.");
    return r;
}

static Report dgpuWakes(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC15"), tr("The dGPU's wake-ups with the processes that held it at the time, grouped, with regular repeats."));
    const QJsonArray wakes = src.stores.value(QStringLiteral("dgpu")).toObject().value(QStringLiteral("wakes")).toArray();
    if (wakes.isEmpty()) { r.add(Level::Info, tr("No dGPU wake-up recorded"), tr("They are recorded while Centurion runs on a laptop with a runtime-suspended dGPU.")); return r; }
    QMap<QString, QList<qint64>> by;
    for (const QJsonValue &v : wakes) {
        const QJsonObject o = v.toObject();
        QString who = o.value(QStringLiteral("holders")).toString().trimmed();
        if (who.isEmpty()) who = tr("(no process held it)");
        by[who] << o.value(QStringLiteral("t")).toInteger();
    }
    diag::Table t;
    t.title = tr("By holder");
    t.headers = {tr("Holders"), tr("Wakes"), tr("Typical gap"), tr("Most common hour"), tr("Last")};
    for (auto it = by.cbegin(); it != by.cend(); ++it) {
        QList<qint64> ts = it.value();
        std::sort(ts.begin(), ts.end());
        QList<double> gaps;
        for (int i = 1; i < ts.size(); ++i) gaps << double(ts[i] - ts[i - 1]);
        const double g = median(gaps);
        int hours[24] = {};
        for (qint64 x : ts) ++hours[QDateTime::fromSecsSinceEpoch(x).time().hour()];
        const int top = int(std::max_element(std::begin(hours), std::end(hours)) - std::begin(hours));
        // Regular: at least 4 wakes and most gaps within 20 % of the median.
        int near = 0;
        for (double x : gaps) if (std::isfinite(g) && std::abs(x - g) <= g * 0.2) ++near;
        const bool regular = ts.size() >= 4 && near * 10 >= gaps.size() * 7;
        t.add({it.key(), QString::number(ts.size()), std::isfinite(g) ? diagsrc::duration(qint64(g)) : QStringLiteral("—"),
               QStringLiteral("%1:00").arg(top, 2, 10, QLatin1Char('0')), when(ts.last())}, regular ? Level::Review : Level::Info);
        if (regular) r.add(Level::Review, tr("%1 wakes the dGPU regularly, about every %2").arg(it.key(), diagsrc::duration(qint64(g))),
                           tr("%1 wakes; a periodic poll (a monitor widget, a sensor reader, a browser) fits.").arg(ts.size()),
                           tr("Stop or reconfigure that program, or move it to the integrated GPU."));
    }
    r.tables << t;
    if (r.findings.isEmpty()) r.add(Level::Info, tr("%1 wake-up(s), no regular pattern").arg(wakes.size()));
    r.limits << tr("A holder is the process with the GPU device open right after the wake; a kernel-side wake (udev, a sensor read) shows no process.");
    return r;
}

// ── HC16 CPU effective frequency ──────────────────────────────────────────────────────────────────────

static Report effectiveFrequency(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC16"), tr("The clock the CPU reports under load against its rated and set maximum, per core now and over the flight recorder."));
    const QString &root = src.root;
    diag::Table t;
    t.title = tr("Cores now");
    t.headers = {tr("CPU"), tr("Reported MHz"), tr("Set maximum"), tr("Hardware maximum")};
    QList<double> cur;
    double hwMax = 0;
    for (const QString &c : dirs(root, QStringLiteral("/sys/devices/system/cpu"), QStringLiteral("cpu[0-9]*"))) {
        const QString base = QStringLiteral("/sys/devices/system/cpu/") + c + QStringLiteral("/cpufreq");
        const double f = num(root, base + QStringLiteral("/scaling_cur_freq")) / 1000, m = num(root, base + QStringLiteral("/scaling_max_freq")) / 1000,
                     h = num(root, base + QStringLiteral("/cpuinfo_max_freq")) / 1000;
        if (!std::isfinite(f)) continue;
        cur << f;
        if (std::isfinite(h)) hwMax = std::max(hwMax, h);
        t.add({c, fmt(f, 0), fmt(m, 0), fmt(h, 0)});
    }
    r.tables << t;
    // Under load in the flight recorder: load ≥ 75 % of the logical CPUs.
    const int cpus = std::max(1, int(cur.size()));
    QList<double> loaded;
    for (const QJsonValue &v : flightSamples(src)) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("load")).toDouble() >= cpus * 0.75 && o.value(QStringLiteral("mhz")).toDouble() > 0) loaded << o.value(QStringLiteral("mhz")).toDouble();
    }
    if (!loaded.isEmpty() && hwMax > 0) {
        const double m = median(loaded);
        const Level l = m < hwMax * 0.6 ? Level::Review : Level::Ok;
        r.add(l, tr("Under full load the CPU ran at a median %1 MHz, %2 % of its %3 MHz maximum").arg(fmt(m, 0), fmt(100 * m / hwMax, 0), fmt(hwMax, 0)),
              tr("%1 loaded sample(s). All-core clocks well under the single-core maximum are normal; under 60 % usually means a power or temperature limit.").arg(loaded.size()),
              l == Level::Review ? tr("See Throttling reasons (HC11).") : QString());
    } else r.add(Level::Info, tr("No fully loaded period in the flight recorder"));
    r.limits << tr("The effective clock (APERF/MPERF) needs root access to model-specific registers; the reported clock is the driver's request or its estimate.");
    return r;
}

// ── HC17 power management conflicts ───────────────────────────────────────────────────────────────────

static Report pmConflicts(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC17"), tr("Which power managers run beside Centurion, and the settings more than one of them changes."));
    const QString &root = src.root;
    struct Manager { const char *name; QStringList comms, units, settings; };
    const QList<Manager> managers = {
        {"Centurion", {}, {}, {"platform profile", "EPP", "governor", "charge limit"}},
        {"power-profiles-daemon", {"power-profiles-"}, {"power-profiles-daemon"}, {"platform profile", "EPP"}},
        {"tuned / tuned-ppd", {"tuned", "tuned-ppd"}, {"tuned", "tuned-ppd"}, {"platform profile", "EPP", "governor"}},
        {"TLP", {"tlp-pd"}, {"tlp", "tlp-pd"}, {"platform profile", "EPP", "governor", "charge limit", "runtime PM"}},
        {"auto-cpufreq", {"auto-cpufreq"}, {"auto-cpufreq"}, {"governor", "EPP", "boost"}},
        {"thermald", {"thermald"}, {"thermald"}, {"power limits"}},
        {"nvidia-powerd", {"nvidia-powerd"}, {"nvidia-powerd"}, {"GPU power"}},
        {"system76-power", {"system76-power"}, {"system76-power"}, {"platform profile", "governor", "GPU power"}},
        {"asusctl / supergfxctl", {"asusd", "supergfxd"}, {"asusd", "supergfxd"}, {"platform profile", "charge limit", "GPU power"}},
    };
    QHash<QString, bool> services;
    for (const QString &line : src.commands.value(QStringLiteral("power-systemd")).split(QLatin1Char('\n'))) {
        const auto fields = line.simplified().split(QLatin1Char(' '));
        if (fields.size() >= 4 && fields.first().endsWith(QStringLiteral(".service")))
            services.insert(fields.first().chopped(8), fields.at(2) == QStringLiteral("active") || fields.at(2) == QStringLiteral("reloading"));
    }
    static const QRegularExpression openrc(QStringLiteral(R"(^\s*(\S+)\s+\[\s*(\S+).*$)"));
    for (const QString &line : src.commands.value(QStringLiteral("power-openrc")).split(QLatin1Char('\n'))) {
        if (const auto m = openrc.match(line); m.hasMatch())
            services.insert(m.captured(1), m.captured(2) == QStringLiteral("started"));
    }
    QSet<QString> comms;
    for (const QString &d : dirs(root, QStringLiteral("/proc"))) {
        bool ok = false;
        d.toLongLong(&ok);
        if (ok) comms.insert(rd(root, QStringLiteral("/proc/") + d + QStringLiteral("/comm"), 64));
    }
    QMap<QString, QStringList> bySetting;
    diag::Table t;
    t.title = tr("Power managers");
    t.headers = {tr("Manager"), tr("Running"), tr("Changes")};
    for (const Manager &m : managers) {
        const QString name = QLatin1String(m.name);
        bool running = name == QStringLiteral("Centurion");  // this page runs inside it
        for (const QString &c : m.comms) for (const QString &x : comms) if (x.startsWith(c)) running = true;
        for (const QString &unit : m.units) running = running || services.value(unit);
        if (name == QStringLiteral("TLP") && !services.contains(QStringLiteral("tlp")))
            running = running || QFileInfo::exists(root + QStringLiteral("/run/tlp/last_pwr"));
        t.add({QLatin1String(m.name), running ? tr("yes") : tr("no"), m.settings.join(QStringLiteral(", "))}, Level::Info);
        if (running) for (const QString &s : m.settings) bySetting[s] << QLatin1String(m.name);
    }
    r.tables << t;
    for (auto it = bySetting.cbegin(); it != bySetting.cend(); ++it)
        if (it.value().size() > 1)
            // Beside Centurion only power-profiles-daemon (most desktops run it): a lead, not a finding.
            r.add(it.value().size() == 2 && it.value().contains(QStringLiteral("power-profiles-daemon")) ? Level::Info : Level::Review,
                  tr("%1 is managed by %2").arg(it.key(), it.value().join(QStringLiteral(", "))),
                  tr("Whoever writes last wins; a setting that flips back on its own is the usual sign."),
                  tr("Keep one manager for this setting and turn it off in the others. Centurion does not change their configuration."));
    if (r.findings.isEmpty()) r.add(Level::Ok, tr("No other power manager changes the settings Centurion manages"));
    r.limits << tr("A setting another tool actually changed back is reported by Centurion's drift notification.");
    r.limits << tr("Power managers are detected from service status and process names. If service status is unavailable, a TLP state file indicates prior activity.");
    return r;
}

// ── HC18 adapter stability ────────────────────────────────────────────────────────────────────────────

static Report adapterStability(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC18"), tr("Adapter disconnects, USB-C Power Delivery contract changes and battery drain while on the adapter, side by side by day."));
    const QJsonObject bat = src.stores.value(QStringLiteral("battery")).toObject();
    struct Day { int events = 0, drains = 0, pct = 0; double wh = 0, sec = 0; };
    QMap<QString, Day> days;
    for (const QJsonValue &v : bat.value(QStringLiteral("usb_power_events")).toArray())
        ++days[v.toObject().value(QStringLiteral("time")).toString().left(10)].events;
    for (const QJsonValue &v : bat.value(QStringLiteral("ac_drain")).toArray()) {
        const QJsonObject o = v.toObject();
        // BatteryPage stores epoch milliseconds, unlike the kernel log.
        const auto start = o.value("t").toInteger();
        const auto date = QDateTime::fromMSecsSinceEpoch(start).date();
        const double wh = o.value("wh").toDouble();
        const int pct = o.value("pct").toInt();
        // Older versions also saved stretches with no measured decrease.
        if (start <= 0 || !date.isValid() || (wh <= 0 && (pct <= 0 || pct > 100))) continue;
        Day &d = days[date.toString(Qt::ISODate)];
        ++d.drains;
        if (wh > 0) d.wh += wh;
        if (pct > 0 && pct <= 100) d.pct += pct;
        d.sec += o.value("sec").toDouble();
    }
    static const QRegularExpression ucsi(QStringLiteral(R"(ucsi|typec|USB-C|PD contract|power_supply.*(offline|disconnect))"), QRegularExpression::CaseInsensitiveOption);
    QMap<QString, int> kernelDays;
    for (const diagsrc::LogLine &l : src.kernel) if (ucsi.match(l.text).hasMatch()) ++kernelDays[l.time.left(10)];
    for (auto it = kernelDays.cbegin(); it != kernelDays.cend(); ++it) days[it.key()];
    diag::Table t;
    t.title = tr("By day");
    t.headers = {tr("Day"), tr("Port / contract changes"), tr("USB-C kernel messages"), tr("Drain on adapter"),
                 tr("Energy drained"), tr("Total charge drops")};
    int both = 0, drainDays = 0;
    QStringList dayKeys = days.keys();
    std::reverse(dayKeys.begin(), dayKeys.end());
    for (const QString &day : dayKeys) {
        const Day &d = days[day];
        const int k = kernelDays.value(day);
        const bool together = (d.events || k) && d.drains;
        if (together) ++both;
        if (d.drains) ++drainDays;
        t.add({day, QString::number(d.events), QString::number(k), d.drains ? diagsrc::duration(qint64(d.sec)) : QStringLiteral("—"),
               d.wh > 0 ? fmt(d.wh, 2) + QStringLiteral(" Wh") : QStringLiteral("—"),
               d.pct > 0 ? QString::number(d.pct) + QLatin1Char('%') : QStringLiteral("—")}, d.drains ? Level::Review : Level::Info);
    }
    r.tables << t;
    // The contract now (Type-C class).
    QStringList now;
    static const QRegularExpression portId(QStringLiteral(R"(^port[0-9]+$)"));
    for (const QString &p : dirs(src.root, QStringLiteral("/sys/class/typec"), QStringLiteral("port[0-9]*"))) {
        if (!portId.match(p).hasMatch()) continue;
        const QString mode = rd(src.root, QStringLiteral("/sys/class/typec/") + p + QStringLiteral("/power_operation_mode"), 40);
        const QString role = rd(src.root, QStringLiteral("/sys/class/typec/") + p + QStringLiteral("/power_role"), 40);
        if (!mode.isEmpty()) now << QStringLiteral("%1: %2 (%3)").arg(p, mode, role);
    }
    if (!now.isEmpty()) r.add(Level::Info, tr("USB-C power now"), now.join(QStringLiteral("; ")));
    if (drainDays) {
        r.add(Level::Review, tr("Battery charge fell on %1 day(s) with the adapter online").arg(drainDays),
              tr("Totals include observed drops only. The battery gauge and charge limits can affect readings. See Battery Use for times and scenes."));
        if (both) r.add(Level::Info, tr("USB-C messages or adapter changes were recorded on %1 of those days").arg(both),
                        tr("Events on the same day may be unrelated."));
    } else if (const QString state = src.storeState.value(QStringLiteral("battery"), QStringLiteral("valid")); state == QLatin1String("invalid")) {
        // USB-C kernel messages alone say nothing about the battery: without a readable history there is no verdict.
        r.add(Level::Unknown, tr("The battery history (battery.json) could not be read"),
              tr("The file is damaged or unreadable, so drops on the adapter cannot be checked. USB-C events above are listed on their own."));
    } else if (state == QLatin1String("missing")) {
        r.add(Level::Info, tr("Not enough data: no battery history yet"),
              tr("The Battery page records drops on the adapter while Centurion runs. USB-C events above are listed on their own."));
    } else if (days.isEmpty()) r.add(Level::Info, tr("No adapter event or drain on the adapter recorded"), tr("The Battery page records them while Centurion runs."));
    else r.add(Level::Ok, tr("No battery drop recorded on the adapter."));
    return r;
}

// ── HC39 passive cooling / HC41 thermal resistance ───────────────────────────────────────────────────

struct BinStats {
    double c = 0, r = 0, a = 0, ar = 0;
    int n = 0, rn = 0, an = 0, arn = 0;
};

/// Per power bin, the sums of the days from `from` to `to` (inclusive, ISO dates).
static QMap<int, BinStats> binsBetween(const QJsonObject &days, const QString &from, const QString &to) {
    QMap<int, BinStats> out;
    for (auto it = days.begin(); it != days.end(); ++it) {
        if (it.key() < from || it.key() > to) continue;
        const QJsonObject d = it.value().toObject();
        for (auto b = d.begin(); b != d.end(); ++b) {
            const QJsonObject x = b.value().toObject();
            BinStats &s = out[b.key().toInt()];
            s.c += x.value(QStringLiteral("c")).toDouble();
            s.n += x.value(QStringLiteral("n")).toInt();
            s.r += x.value(QStringLiteral("r")).toDouble();
            s.rn += x.value(QStringLiteral("rn")).toInt();
            s.a += x.value(QStringLiteral("a")).toDouble();
            s.an += x.value(QStringLiteral("an")).toInt();
        }
    }
    return out;
}

static Report coolingTrend(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC39"), tr("CPU temperature at the same package power, the oldest four weeks of the record against the newest two, beside the Cooling Test runs."));
    const QJsonObject days = src.stores.value(QStringLiteral("thermal-trend")).toObject().value(QStringLiteral("days")).toObject();
    QStringList keys = days.keys();
    std::sort(keys.begin(), keys.end());
    bool absolute = false;  // a row compared CPU temperatures without the room temperature
    if (keys.size() < 14) {
        r.add(Level::Unknown, tr("Not enough history yet (%1 day(s), 14 needed)").arg(keys.size()), tr("The trend is folded from the flight recorder every hour while Centurion runs."));
    } else {
        const QString oldEnd = keys.at(std::min<qsizetype>(27, keys.size() / 2 - 1));
        const QString newStart = QDate::fromString(keys.last(), Qt::ISODate).addDays(-13).toString(Qt::ISODate);
        const auto a = binsBetween(days, keys.first(), oldEnd), b = binsBetween(days, std::max(newStart, QDate::fromString(oldEnd, Qt::ISODate).addDays(1).toString(Qt::ISODate)), keys.last());
        diag::Table t;
        t.title = tr("CPU °C by package power");
        t.headers = {tr("Package power"), tr("Then (%1 – %2)").arg(keys.first(), oldEnd), tr("Now (last 14 days)"), tr("Change"), tr("Samples"), tr("Temperature basis")};
        double worst = 0;
        for (auto it = a.cbegin(); it != a.cend(); ++it) {
            if (!b.contains(it.key()) || it.value().n < 60 || b.value(it.key()).n < 60) continue;
            const BinStats &older = it.value(), newer = b.value(it.key());
            const bool ambient = older.an >= 60 && newer.an >= 60;
            const int nOld = ambient ? older.an : older.n, nNew = ambient ? newer.an : newer.n;
            const double then = (ambient ? older.a : older.c) / nOld, now = (ambient ? newer.a : newer.c) / nNew;
            const double d = now - then;
            if (it.key() >= 10) worst = std::max(worst, d);
            absolute = absolute || !ambient;
            t.add({QStringLiteral("%1–%2 W").arg(it.key()).arg(it.key() + 5), fmt(then, 1), fmt(now, 1), (d >= 0 ? QStringLiteral("+") : QString()) + fmt(d, 1),
                   QStringLiteral("%1 / %2").arg(nOld).arg(nNew), ambient ? tr("Above ambient") : tr("CPU temperature")}, d >= 5 ? Level::Review : Level::Info);
        }
        r.tables << t;
        if (t.rows.isEmpty()) r.add(Level::Unknown, tr("No power range has enough samples in both periods"));
        else if (worst >= 5) r.add(Level::Review, tr("At the same power the CPU runs %1 °C warmer than at the start of the record").arg(fmt(worst, 1)),
                                   absolute ? tr("Where ambient samples are missing, a warmer room can explain part of the increase.") : QString(),
                                   tr("Run the Cooling Test to confirm under a controlled load."));
        else r.add(Level::Ok, tr("Temperatures at the same power did not rise"),
                   absolute ? tr("Where ambient samples are missing, a cooler room can hide part of an increase.") : QString());
    }
    const QJsonArray runs = src.stores.value(QStringLiteral("cooling")).toObject().value(QStringLiteral("runs")).toArray();
    diag::Table c;
    c.title = tr("Cooling Test runs");
    c.headers = {tr("When"), tr("Steady °C"), tr("Start °C"), tr("Fan rpm"), tr("Baseline")};
    for (const QJsonValue &item : newestFirst(runs)) {
        const QJsonObject o = item.toObject();
        c.add({when(o.value(QStringLiteral("t")).toInteger()), fmt(o.value(QStringLiteral("steady_temp")).toDouble(std::nan("")), 1),
               fmt(o.value(QStringLiteral("start_temp")).toDouble(std::nan("")), 1), fmt(o.value(QStringLiteral("fan_rpm")).toDouble(std::nan("")), 0),
               o.value(QStringLiteral("baseline")).toBool() ? tr("yes") : QString()});
    }
    r.tables << c;
    if (absolute) r.limits << tr("Ambient adjustment needs at least 60 paired samples in both periods. Other rows use the CPU temperature.");
    return r;
}

static Report thermalResistance(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC41"), tr("CPU temperature per watt of package power above 10 W, week by week, and its slope."));
    const QJsonObject days = src.stores.value(QStringLiteral("thermal-trend")).toObject().value(QStringLiteral("days")).toObject();
    QMap<QString, BinStats> weeks;
    for (auto it = days.begin(); it != days.end(); ++it) {
        const QDate d = QDate::fromString(it.key(), Qt::ISODate);
        int year = 0;
        const int w = d.weekNumber(&year);
        BinStats &s = weeks[QStringLiteral("%1-W%2").arg(year).arg(w, 2, 10, QLatin1Char('0'))];
        const QJsonObject x = it.value().toObject();
        for (auto b = x.begin(); b != x.end(); ++b) {
            s.r += b.value().toObject().value(QStringLiteral("r")).toDouble();
            s.rn += b.value().toObject().value(QStringLiteral("rn")).toInt();
            s.ar += b.value().toObject().value(QStringLiteral("ar")).toDouble();
            s.arn += b.value().toObject().value(QStringLiteral("arn")).toInt();
        }
    }
    const bool ambient = std::count_if(weeks.cbegin(), weeks.cend(), [](const BinStats &week) { return week.arn >= 100; }) >= 4;
    diag::Table t;
    t.title = ambient ? tr("Weekly temperature above ambient per watt") : tr("Weeks");
    t.headers = {tr("Week"), tr("°C per W"), tr("Samples")};
    QList<QPair<double, double>> pts;
    int i = 0;
    for (auto it = weeks.cbegin(); it != weeks.cend(); ++it, ++i) {
        const int n = ambient ? it.value().arn : it.value().rn;
        if (n < 100) continue;
        const double v = (ambient ? it.value().ar : it.value().r) / n;
        pts << qMakePair(double(i), v);
        t.add({it.key(), fmt(v, 2), QString::number(n)});
    }
    r.tables << t;
    double slope = 0, icpt = 0;
    if (pts.size() >= 4 && linearFit(pts, &slope, &icpt)) {
        const double first = icpt + slope * pts.first().first, last = icpt + slope * pts.last().first;
        const double rel = first > 0 ? (last - first) / first : 0;
        const QString basis = ambient ? QString() : tr("Measured from the CPU temperature, not above ambient: a change in room temperature shows here too.");
        if (rel > 0.10) r.add(Level::Review, tr("Thermal resistance rose %1 % over %2 weeks").arg(fmt(rel * 100, 0)).arg(pts.size()),
                              tr("More degrees per watt means heat leaves the CPU less easily: dust, a fan, or the paste.") + (basis.isEmpty() ? QString() : QLatin1Char(' ') + basis),
                              tr("Clean the vents and run the Cooling Test."));
        else r.add(Level::Ok, tr("Thermal resistance is steady (%1 % over %2 weeks)").arg(fmt(rel * 100, 0)).arg(pts.size()), basis);
    } else r.add(Level::Unknown, tr("Not enough comparable weeks yet (%1, 4 needed with 100 samples above 10 W)").arg(pts.size()));
    if (!ambient) r.limits << tr("The ratio uses CPU temperature until four weeks have enough paired ambient readings.");
    return r;
}

// ── HC40 fan response / HC44 sensor reliability ──────────────────────────────────────────────────────

static Report fanResponse(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC40"), tr("How fast the fans follow a temperature rise, target against actual speed where the driver exports a target, and unexpected drops."));
    diag::Table targets;
    targets.title = tr("Target and actual speed");
    targets.headers = {tr("Fan"), tr("Target rpm"), tr("Actual rpm"), tr("Difference")};
    for (const QString &h : dirs(src.root, QStringLiteral("/sys/class/hwmon"))) {
        const QString base = QStringLiteral("/sys/class/hwmon/") + h;
        if (!hwmonSafe(src.root, base)) continue;
        for (const QString &f : dirs(src.root, base, QStringLiteral("fan*_target"))) {
            const QString idx = f.section(QLatin1Char('_'), 0, 0);
            const double target = num(src.root, base + QLatin1Char('/') + f), actual = num(src.root, base + QLatin1Char('/') + idx + QStringLiteral("_input"));
            if (!std::isfinite(target) || !std::isfinite(actual)) continue;
            const double d = actual - target;
            targets.add({rd(src.root, base + QStringLiteral("/name"), 40) + QLatin1Char('/') + idx, fmt(target, 0), fmt(actual, 0), fmt(d, 0)},
                        target > 1000 && std::abs(d) > target * 0.25 ? Level::Review : Level::Ok);
        }
    }
    if (!targets.rows.isEmpty()) r.tables << targets;
    else r.limits << tr("No fan target is exported here; only the actual speed from the flight recorder is compared.");
    const QJsonArray s = flightSamples(src);
    QList<double> responses;
    int drops = 0, stalls = 0;
    QStringList dropTimes;
    // A fan index that never reads above 0 is not a fan that stopped (an unused EC slot).
    QList<bool> spins;
    for (const QJsonValue &v : s) {
        const QJsonArray f = v.toObject().value(QStringLiteral("fan")).toArray();
        if (spins.size() < f.size()) spins.resize(f.size(), false);
        for (int i = 0; i < f.size(); ++i) spins[i] = spins[i] || f.at(i).toDouble() > 0;
    }
    const qint64 maxGap = 3 * std::max<qint64>(5, src.flight.value(QStringLiteral("interval")).toInteger());
    for (int i = 1; i < s.size(); ++i) {
        const QJsonObject a = s.at(i - 1).toObject(), b = s.at(i).toObject();
        const QJsonArray fa = a.value(QStringLiteral("fan")).toArray(), fb = b.value(QStringLiteral("fan")).toArray();
        if (fa.isEmpty() || fb.isEmpty()) continue;
        // Consecutive samples only (not across the previous boot's end or a sleep).
        if (b.value(QStringLiteral("t")).toInteger() - a.value(QStringLiteral("t")).toInteger() > maxGap) continue;
        const double ca = a.value(QStringLiteral("cpu_c")).toDouble(-1), cb = b.value(QStringLiteral("cpu_c")).toDouble(-1);
        for (int f = 0; f < std::min(fa.size(), fb.size()); ++f) {
            const double ra = fa.at(f).toDouble(), rb = fb.at(f).toDouble();
            if (ra > 1500 && rb < ra * 0.6 && cb >= 70 && cb >= ca - 1) { ++drops; dropTimes << when(b.value(QStringLiteral("t")).toInteger()); }
            if (rb == 0 && cb >= 85 && spins.value(f)) ++stalls;
        }
        // A rise of 8 °C or more within one sample: how long until a fan is 500 rpm faster.
        if (ca >= 0 && cb - ca >= 8) {
            const double base = fa.isEmpty() ? 0 : fa.at(0).toDouble();
            for (int j = i; j < std::min<int>(int(s.size()), i + 30); ++j) {
                const QJsonArray fj = s.at(j).toObject().value(QStringLiteral("fan")).toArray();
                if (!fj.isEmpty() && fj.at(0).toDouble() >= base + 500) {
                    responses << double(s.at(j).toObject().value(QStringLiteral("t")).toInteger() - a.value(QStringLiteral("t")).toInteger());
                    break;
                }
            }
        }
    }
    if (s.isEmpty()) r.add(Level::Unknown, tr("The flight recorder has no samples"));
    else {
        if (!responses.isEmpty()) {
            const double m = median(responses);
            r.add(m > 30 ? Level::Review : Level::Ok, tr("The fans answered a temperature jump in a median %1").arg(diagsrc::duration(qint64(m))),
                  tr("%1 jump(s) of 8 °C or more were followed.").arg(responses.size()));
        } else r.add(Level::Info, tr("No sudden temperature rise to measure the response against"));
        if (drops) r.add(Level::Review, tr("A fan slowed down sharply while the CPU stayed hot (%1 time(s))").arg(drops), dropTimes.mid(0, 5).join(QStringLiteral(", ")),
                         tr("A sticking fan or an EC curve problem; listen for the fan and compare with the Cooling Test."));
        if (stalls) r.add(Level::Attention, tr("A fan read 0 rpm at 85 °C or more (%1 sample(s))").arg(stalls), tr("A stopped fan under heat needs attention."),
                          tr("Check that the fan spins; clean it."));
    }
    return r;
}

static Report sensorReliability(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC44"), tr("Sensors that cannot be read, read impossible values, or stay frozen while the load changes."));
    diag::Table t;
    t.title = tr("Temperature sensors now");
    t.headers = {tr("Sensor"), tr("Reading"), tr("State")};
    int bad = 0;
    for (const QString &h : dirs(src.root, QStringLiteral("/sys/class/hwmon"))) {
        const QString base = QStringLiteral("/sys/class/hwmon/") + h;
        const QString name = rd(src.root, base + QStringLiteral("/name"), 40);
        if (!hwmonSafe(src.root, base)) continue;
        for (const QString &f : dirs(src.root, base, QStringLiteral("temp*_input"))) {
            bool ok = false;
            const double v = num(src.root, base + QLatin1Char('/') + f, &ok) / 1000;
            QString state = tr("ok");
            Level l = Level::Ok;
            if (!ok) { state = tr("cannot be read"); l = Level::Review; }
            // A sensor slot the drive does not fill reads 273 K, which is -0.15 °C.
            else if (name == QLatin1String("nvme") && v <= 0) { state = tr("no sensor"); l = Level::Info; }
            else if (v < -20 || v > 150 || v == 0) { state = tr("impossible value"); l = Level::Review; }
            if (l == Level::Review) ++bad;
            t.add({name + QLatin1Char('/') + f.section(QLatin1Char('_'), 0, 0), ok ? fmt(v, 1) + QStringLiteral(" °C") : QStringLiteral("—"), state}, l);
        }
    }
    r.tables << t;
    if (bad) r.add(Level::Review, tr("%1 temperature sensor(s) cannot be read or read impossible values").arg(bad),
                   tr("A check that uses them is shown as not covered, never as normal."));
    // Frozen readings in the flight recorder: the same value for 60 samples while power moves by 10 W or more.
    // Every stretch counts on its own; a sample without a power reading says nothing about the power.
    const QJsonArray s = src.flight.value(QStringLiteral("samples")).toArray();
    bool recorded = false;
    for (const char *key : {"cpu_c", "gpu_c"}) {
        struct Stretch { int n = 0, noPower = 0; double lo = 1e9, hi = -1e9; } run, frozen, unsure;
        double held = 0;
        for (const QJsonValue &v : s) {
            const QJsonValue temp = v.toObject().value(QLatin1String(key)), power = v.toObject().value(QStringLiteral("pkg_w"));
            if (!temp.isDouble()) { run = {}; continue; }
            recorded = true;
            if (temp.toDouble() != held) run = {};
            held = temp.toDouble();
            ++run.n;
            if (power.isDouble()) { run.lo = std::min(run.lo, power.toDouble()); run.hi = std::max(run.hi, power.toDouble()); }
            else ++run.noPower;
            if (run.n < 60) continue;
            if (run.hi - run.lo >= 10) { if (run.n > frozen.n) frozen = run; }
            else if (run.noPower && run.n > unsure.n) unsure = run;
        }
        if (frozen.n)
            r.add(Level::Review, tr("%1 stayed at one value for %2 samples while package power moved by %3 W").arg(QLatin1String(key)).arg(frozen.n).arg(fmt(frozen.hi - frozen.lo, 0)),
                  tr("A frozen sensor makes temperature-based decisions (fans, alerts) wrong."));
        else if (unsure.n)
            r.add(Level::Unknown, tr("%1 stayed at one value for %2 samples, but package power is missing in %3 of them").arg(QLatin1String(key)).arg(unsure.n).arg(unsure.noPower),
                  tr("Without the power, a frozen sensor cannot be told from a steady load."));
    }
    // The battery: charge above full or a full capacity above design by more than 10 %.
    for (const QString &b : dirs(src.root, QStringLiteral("/sys/class/power_supply"), QStringLiteral("BAT*"))) {
        const QString base = QStringLiteral("/sys/class/power_supply/") + b;
        const double now = num(src.root, base + QStringLiteral("/energy_now")), full = num(src.root, base + QStringLiteral("/energy_full")),
                     design = num(src.root, base + QStringLiteral("/energy_full_design"));
        if (std::isfinite(now) && std::isfinite(full) && full > 0 && now > full * 1.05)
            r.add(Level::Review, tr("%1 reports more charge than its full capacity").arg(b), tr("%1 of %2 Wh.").arg(fmt(now / 1e6, 1), fmt(full / 1e6, 1)));
        if (std::isfinite(full) && std::isfinite(design) && design > 0 && full > design * 1.1)
            r.add(Level::Info, tr("%1 reports a full capacity %2 % above its design").arg(b, fmt(100 * full / design - 100, 0)), tr("The gauge needs a full charge and discharge to recalibrate."));
    }
    if (t.rows.isEmpty() && !recorded) r.add(Level::Unknown, tr("No temperature sensor could be read"));
    else if (r.findings.isEmpty()) r.add(Level::Ok, tr("All sensors read plausible, changing values"));
    if (s.isEmpty()) r.limits << tr("The flight recorder has no samples of this boot.");
    r.limits << tr("The NVIDIA sensor is skipped: reading it would wake a sleeping dGPU.");
    return r;
}

// ── HC42 battery capacity confidence ─────────────────────────────────────────────────────────────────

static Report batteryConfidence(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC42"), tr("The capacity trend with how many readings it rests on and how much they scatter; sudden jumps are marked on their own."));
    const QJsonArray cap = src.stores.value(QStringLiteral("battery")).toObject().value(QStringLiteral("capacity")).toArray();
    QList<QPair<double, double>> pts;
    diag::Table jumps;
    jumps.title = tr("Jumps (more than 3 % from one reading to the next)");
    jumps.headers = {tr("Day"), tr("Before"), tr("After")};
    double design = 0;
    struct Reading { QString day; qint64 t; double full; };
    QList<Reading> readings;
    for (const QJsonValue &v : cap) {
        const QJsonObject o = v.toObject();
        const double full = o.value(QStringLiteral("full")).toDouble();
        const qint64 t = dayStart(o.value(QStringLiteral("d")).toString());
        if (full <= 0 || !t) continue;
        design = std::max(design, o.value(QStringLiteral("design")).toDouble());
        readings << Reading{o.value(QStringLiteral("d")).toString(), t, full};
    }
    // `base` is the last reading in the trend. A reading more than 3 % from it is a jump and is left out;
    // when the next reading comes back near `base` it was a single outlier, otherwise the level moved.
    double base = -1;
    for (int i = 0; i < readings.size(); ++i) {
        const Reading &x = readings.at(i);
        const auto far = [](double a, double b) { return std::abs(a - b) > b * 0.03; };
        if (base > 0 && far(x.full, base)) {
            jumps.add({x.day, fmt(base, 2), fmt(x.full, 2)}, Level::Review);
            if (i + 1 >= readings.size() || far(readings.at(i + 1).full, base)) base = x.full;
            continue;
        }
        pts << qMakePair(double(x.t) / 86400, x.full);
        base = x.full;
    }
    r.tables << jumps;
    double slope = 0, icpt = 0;
    if (pts.size() < 10 || !linearFit(pts, &slope, &icpt)) {
        r.add(Level::Unknown, tr("Not enough readings for a trend (%1, 10 needed)").arg(pts.size()));
        return r;
    }
    double ss = 0;
    for (const auto &[x, y] : pts) ss += (y - (icpt + slope * x)) * (y - (icpt + slope * x));
    const double sd = std::sqrt(ss / std::max<qsizetype>(1, pts.size() - 2));
    const double perYear = slope * 365;
    const double spanDays = pts.last().first - pts.first().first;
    // Confidence: many readings over a long span with a small scatter compared with the yearly change.
    const QString conf = pts.size() >= 60 && spanDays >= 90 && sd < std::max(0.2, std::abs(perYear) / 4) ? tr("high")
                       : pts.size() >= 20 && spanDays >= 30 ? tr("medium") : tr("low");
    diag::Table t;
    t.title = tr("Trend");
    t.headers = {tr("Measure"), tr("Value")};
    t.add({tr("Readings"), QString::number(pts.size())});
    t.add({tr("Span"), tr("%1 days").arg(fmt(spanDays, 0))});
    t.add({tr("Change per year"), fmt(perYear, 2) + QStringLiteral(" Wh") + (design > 0 ? QStringLiteral(" (%1 %)").arg(fmt(100 * perYear / design, 1)) : QString())});
    t.add({tr("Scatter (standard deviation)"), fmt(sd, 2) + QStringLiteral(" Wh")});
    t.add({tr("Confidence"), conf});
    r.tables << t;
    r.add(conf == tr("low") ? Level::Info : Level::Ok, tr("Capacity changes by %1 Wh a year, confidence %2").arg(fmt(perYear, 2), conf),
          tr("%1 readings over %2 days, scatter ±%3 Wh.").arg(pts.size()).arg(fmt(spanDays, 0), fmt(sd, 2)));
    if (!jumps.rows.isEmpty()) r.add(Level::Info, tr("%1 sudden jump(s) were left out of the trend").arg(jumps.rows.size()),
                                     tr("The battery gauge recalibrates after a full charge or discharge; a jump is not wear."));
    return r;
}

// ── HC43 sleep drain comparison ──────────────────────────────────────────────────────────────────────

static Report sleepDrain(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC43"), tr("Battery drain per hour of sleep, grouped by sleep mode, dGPU state, length, kernel version and connected devices."));
    QHash<QString, QString> kernelOf;
    for (const QJsonValue &v : src.boots) {
        const QJsonObject b = v.toObject();
        kernelOf.insert(b.value(QStringLiteral("boot")).toString().left(8), b.value(QStringLiteral("versions")).toObject().value(QStringLiteral("kernel")).toString());
    }
    struct G { double pct = 0, hours = 0; int n = 0; qsizetype kind = 0; };  // kind: index in `keys`
    QMap<QString, G> groups;
    int used = 0, withDevices = 0;
    for (const QJsonObject &s : src.sleeps) {
        const double before = s.value(QStringLiteral("energy_before")).toDouble(-1), after = s.value(QStringLiteral("energy_after")).toDouble(-1),
                     full = s.value(QStringLiteral("full")).toDouble(-1);
        const double h = (s.value(QStringLiteral("end")).toDouble() - s.value(QStringLiteral("start")).toDouble()) / 3600;
        if (before < 0 || after < 0 || full <= 0 || h < 0.25 || after > before) continue;
        // On the adapter the battery does not drain: such a sleep would set the "best" rate to zero.
        if (s.value(QStringLiteral("status_before")).toString() != QStringLiteral("Discharging")) continue;
        const QString afterStatus = s.value(QStringLiteral("status_after")).toString();
        if (afterStatus == QStringLiteral("Charging") || afterStatus == QStringLiteral("Full") || afterStatus == QStringLiteral("Not charging")) continue;
        if (s.contains(QStringLiteral("unit_after")) && s.value(QStringLiteral("unit_after")) != s.value(QStringLiteral("unit"))) continue;
        ++used;
        const double pct = 100 * (before - after) / full;
        QString mode = s.value(QStringLiteral("mode")).toString(), dgpu = s.value(QStringLiteral("dgpu_before")).toString();
        if (mode.isEmpty()) mode = tr("unknown mode");
        if (dgpu.isEmpty()) dgpu = tr("dGPU unknown");
        const QString len = h < 1 ? tr("< 1 h") : h <= 8 ? tr("1–8 h") : tr("> 8 h");
        const QString kernel = kernelOf.value(s.value(QStringLiteral("boot")).toString().left(8), tr("kernel unknown"));
        QStringList keys{tr("Mode: %1").arg(mode), tr("dGPU before: %1").arg(dgpu), tr("Length: %1").arg(len), tr("Kernel: %1").arg(kernel)};
        const QJsonValue inventory = s.value(QStringLiteral("connected_devices"));
        if (inventory.isArray()) {
            QStringList devices;
            for (const QJsonValue &v : inventory.toArray()) {
                if (v.isString() && !v.toString().isEmpty()) devices << v.toString();
            }
            devices.removeDuplicates();
            devices.sort();
            if (!devices.isEmpty()) {
                keys << tr("Connected devices: %1").arg(devices.join(QStringLiteral(", ")));
                ++withDevices;
            } else if (inventory.toArray().isEmpty()) {
                keys << tr("Connected devices: none");
                ++withDevices;
            }
        }
        for (qsizetype i = 0; i < keys.size(); ++i) {
            G &g = groups[keys.at(i)];
            g.pct += pct; g.hours += h; ++g.n; g.kind = i;
        }
    }
    diag::Table t;
    t.title = tr("Groups");
    t.headers = {tr("Group"), tr("Sleeps"), tr("Hours"), tr("% per hour")};
    double best = 1e9;
    QMap<qsizetype, int> perKind;
    for (const G &g : groups) if (g.n >= 2 && g.hours > 0) { best = std::min(best, g.pct / g.hours); ++perKind[g.kind]; }
    const bool comparable = std::any_of(perKind.cbegin(), perKind.cend(), [](int n) { return n >= 2; });
    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        const double rate = it.value().hours > 0 ? it.value().pct / it.value().hours : 0;
        const bool high = it.value().n >= 2 && best < 1e9 && rate > std::max(1.0, best * 2);
        t.add({it.key(), QString::number(it.value().n), fmt(it.value().hours, 1), fmt(rate, 2)}, high ? Level::Review : Level::Info);
        if (high) r.add(Level::Review, tr("%1 drains %2 % per hour, over twice the best group").arg(it.key(), fmt(rate, 2)),
                        tr("%1 sleep(s), %2 h.").arg(it.value().n).arg(fmt(it.value().hours, 1)));
    }
    r.tables << t;
    if (!used) r.add(Level::Unknown, tr("No sleep with battery readings on both sides"));
    else if (r.findings.isEmpty() && !comparable)
        r.add(Level::Unknown, tr("Too few sleeps to compare"),
              tr("%1 sleep(s) with battery readings. A comparison needs two groups of one kind, such as two sleep modes, with at least two sleeps each.").arg(used));
    else if (r.findings.isEmpty()) r.add(Level::Ok, tr("No group drains clearly more than the others"), tr("%1 sleep(s) compared.").arg(used));
    if (withDevices < used)
        r.limits << tr("A USB and Thunderbolt inventory was recorded for %1 of %2 compared sleeps. The other sleeps are omitted from device groups.").arg(withDevices).arg(used);
    if (withDevices)
        r.limits << tr("Device groups use the USB and Thunderbolt IDs and ports seen before sleep.");
    if (!src.bootsFetched) r.limits << tr("Without boot history the kernel version is unknown.");
    return r;
}

// ── HC45 maintenance ─────────────────────────────────────────────────────────────────────────────────

static Report maintenance(const Sources &src) {
    diag::Report r = make(QStringLiteral("HC45"), tr("Dates of fan cleaning, thermal paste, battery and SSD replacement, with the measurements before and after each."));
    const QJsonArray items = src.stores.value(QStringLiteral("maintenance")).toObject().value(QStringLiteral("items")).toArray();
    const QJsonObject days = src.stores.value(QStringLiteral("thermal-trend")).toObject().value(QStringLiteral("days")).toObject();
    const QJsonArray cap = src.stores.value(QStringLiteral("battery")).toObject().value(QStringLiteral("capacity")).toArray();
    static const QHash<QString, const char *> names = {{QStringLiteral("fans"), QT_TRANSLATE_NOOP("healthcenter", "Fan cleaning")},
                                                      {QStringLiteral("paste"), QT_TRANSLATE_NOOP("healthcenter", "Thermal paste")},
                                                      {QStringLiteral("battery"), QT_TRANSLATE_NOOP("healthcenter", "Battery replacement")},
                                                      {QStringLiteral("ssd"), QT_TRANSLATE_NOOP("healthcenter", "SSD replacement")},
                                                      {QStringLiteral("other"), QT_TRANSLATE_NOOP("healthcenter", "Other")}};
    diag::Table t;
    t.title = tr("Maintenance");
    t.headers = {tr("Date"), tr("Work"), tr("Note"), tr("Before"), tr("After")};
    for (const QJsonValue &item : newestFirst(items)) {
        const QJsonObject o = item.toObject();
        const QString kind = o.value(QStringLiteral("kind")).toString();
        const QDate d = QDate::fromString(o.value(QStringLiteral("date")).toString(), Qt::ISODate);
        QString before = QStringLiteral("—"), after = QStringLiteral("—");
        if (kind == QStringLiteral("fans") || kind == QStringLiteral("paste")) {
            const auto mean = [&](const QDate &from, const QDate &to) {
                double c = 0; int n = 0;
                const auto b = binsBetween(days, from.toString(Qt::ISODate), to.toString(Qt::ISODate));
                for (int bin : {20, 25, 30}) { c += b.value(bin).c; n += b.value(bin).n; }
                return n >= 60 ? fmt(c / n, 1) + QStringLiteral(" °C @20–35 W") : QStringLiteral("—");
            };
            before = mean(d.addDays(-30), d.addDays(-1));
            after = mean(d.addDays(1), d.addDays(30));
        } else if (kind == QStringLiteral("battery")) {
            for (const QJsonValue &v : cap) {
                const QJsonObject c = v.toObject();
                const QString day = c.value(QStringLiteral("d")).toString();
                if (day < d.toString(Qt::ISODate)) before = fmt(c.value(QStringLiteral("full")).toDouble(), 1) + QStringLiteral(" Wh");
                else if (after == QStringLiteral("—") && day > d.toString(Qt::ISODate)) after = fmt(c.value(QStringLiteral("full")).toDouble(), 1) + QStringLiteral(" Wh");
            }
        }
        t.add({d.toString(Qt::ISODate), QCoreApplication::translate("healthcenter", names.value(kind, "Other")), o.value(QStringLiteral("note")).toString(), before, after});
    }
    r.tables << t;
    QDate lastFans;
    for (const QJsonValue &v : items)
        if (v.toObject().value(QStringLiteral("kind")).toString() == QStringLiteral("fans"))
            lastFans = std::max(lastFans, QDate::fromString(v.toObject().value(QStringLiteral("date")).toString(), Qt::ISODate));
    if (items.isEmpty()) r.add(Level::Info, tr("No maintenance recorded"), tr("Use \"Add maintenance…\" after cleaning the fans or replacing a part."));
    else if (lastFans.isValid() && lastFans.daysTo(QDateTime::fromSecsSinceEpoch(src.now).date()) > 540)
        r.add(Level::Info, tr("The fans were last cleaned %1 days ago").arg(lastFans.daysTo(QDateTime::fromSecsSinceEpoch(src.now).date())),
              tr("Compare the cooling trend (HC39) before deciding."));
    else r.add(Level::Ok, tr("%1 maintenance record(s)").arg(items.size()));
    return r;
}

Report powerReport(const QString &code, const Sources &src) {
    if (code == QStringLiteral("HC10")) return powerLimits(src);
    if (code == QStringLiteral("HC11")) return throttling(src);
    if (code == QStringLiteral("HC13")) return sleepDifferences(src);
    if (code == QStringLiteral("HC14")) return gpuResidency(src);
    if (code == QStringLiteral("HC15")) return dgpuWakes(src);
    if (code == QStringLiteral("HC16")) return effectiveFrequency(src);
    if (code == QStringLiteral("HC17")) return pmConflicts(src);
    if (code == QStringLiteral("HC18")) return adapterStability(src);
    if (code == QStringLiteral("HC39")) return coolingTrend(src);
    if (code == QStringLiteral("HC40")) return fanResponse(src);
    if (code == QStringLiteral("HC41")) return thermalResistance(src);
    if (code == QStringLiteral("HC42")) return batteryConfidence(src);
    if (code == QStringLiteral("HC43")) return sleepDrain(src);
    if (code == QStringLiteral("HC44")) return sensorReliability(src);
    if (code == QStringLiteral("HC45")) return maintenance(src);
    return {};
}

}  // namespace healthcenter
