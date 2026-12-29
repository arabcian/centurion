#include "gpustress.h"

#include <QDir>
#include <QMap>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QLockFile>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <limits>

namespace gpustress {

QString modeName(Mode m) { return m == Mode::Vram ? QStringLiteral("vram") : QStringLiteral("core"); }

QList<Device> parseDevices(const QByteArray &listJson) {
    QList<Device> out;
    for (const QJsonValue &v : QJsonDocument::fromJson(listJson).array()) {
        const QJsonObject o = v.toObject();
        const QString type = o.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("cpu") || o.value(QStringLiteral("pci")).toString().isEmpty()) continue;
        out.append({o.value(QStringLiteral("pci")).toString(), o.value(QStringLiteral("name")).toString(), type,
                    o.value(QStringLiteral("vram_mib")).toInteger(), o.value(QStringLiteral("vendor_id")).toInt()});
    }
    return out;
}

int preselect(const QList<Device> &devices) {
    for (qsizetype i = 0; i < devices.size(); ++i)
        if (devices.at(i).type == QLatin1String("discrete")) return int(i);
    return 0;
}

Plan plan(Mode m, const QString &pci, int percent, int seconds, const QString &profile) {
    Plan p;
    if (pci.isEmpty()) { p.error = QStringLiteral("device"); return p; }
    if (m == Mode::Vram && (percent < MIN_PERCENT || percent > MAX_PERCENT)) { p.error = QStringLiteral("percent"); return p; }
    if (seconds < 1) { p.error = QStringLiteral("seconds"); return p; }
    p.args = {modeName(m), QStringLiteral("--device"), pci};
    if (m == Mode::Vram) p.args << QStringLiteral("--percent") << QString::number(percent);
    p.args << QStringLiteral("--seconds") << QString::number(seconds);
    if (m == Mode::Vram && !profile.isEmpty() && profile != QLatin1String("patterns")) {
        const QStringList allowed{"invert","combo-power","combo-droop","scattered","retention"};
        if (!allowed.contains(profile)) { p.args.clear(); p.error = QStringLiteral("profile"); return p; }
        if (profile == "retention" && seconds <= 30) { p.args.clear(); p.error = QStringLiteral("seconds"); return p; }
        p.args << QStringLiteral("--vram-profile") << profile;
    }
    if (m == Mode::Core && !profile.isEmpty() && profile != QLatin1String("mix")) {
        const QStringList allowed{"classic","exact","droop","step","cache","branch","power-1","power-2","power-4","power-mem64","power-mem256",
                                  "droop-fma-control","droop-fma-barrier","droop-fma"};
        if (!allowed.contains(profile)) { p.args.clear(); p.error = QStringLiteral("profile"); return p; }
        p.args << QStringLiteral("--load") << profile;
    }
    return p;
}

void feed(Run &r, const QString &line) {
    const QJsonObject o = QJsonDocument::fromJson(line.toUtf8()).object();
    const QString ev = o.value(QStringLiteral("ev")).toString();
    if (ev == QLatin1String("start")) {
        r.bytes = o.value(QStringLiteral("bytes")).toInteger();
        r.name = o.value(QStringLiteral("name")).toString();
        r.driver = o.value("driver").toString();
        r.vramProfile = o.value("vram_profile").toString();
        r.load = o.value(QStringLiteral("load")).toString();
        r.suite = o.value(QStringLiteral("suite")).toInt();
        r.experiment = o.value("experiment").toObject();
    } else if (ev == QLatin1String("phase")) {
        r.active = o.value("phase").toString() == QLatin1String("active") || o.value("phase").toString() == QLatin1String("hold");
    } else if (ev == QLatin1String("progress") || ev == QLatin1String("end")) {
        // progress / end carry the full count; the error lines are capped (16 a pass, 200 a run).
        r.errors = std::max<qint64>(r.errors, o.value(QStringLiteral("errors")).toInteger());
        r.passes = std::max<qint64>(r.passes, o.value(QStringLiteral("passes")).toInteger());
        if (o.contains("traffic")) r.traffic = o.value("traffic").toObject();
        if (ev == QLatin1String("end")) {
            r.ended = true;
            r.active = false;
            r.status = o.value(QStringLiteral("status")).toString();
            r.msg = o.value(QStringLiteral("msg")).toString();
            r.reason = o.value(QStringLiteral("reason")).toString();
            r.loads = o.value(QStringLiteral("loads")).toObject();
            r.errorStats = o.value("error_stats").toObject();
            if (o.contains("vram_profile")) r.vramProfile = o.value("vram_profile").toString();
            r.activeSeconds = o.value("active_s").toDouble();
            if (o.contains("experiment")) r.experiment = o.value("experiment").toObject();
            if (o.contains("coverage_complete")) r.timing["coverage_complete"] = o.value("coverage_complete");
            for (const char *key : {"gpu_busy_pct", "submit_ms_max", "submit_max_in", "timing", "timing_invalid"})
                if (o.contains(QLatin1String(key))) r.timing[QLatin1String(key)] = o.value(QLatin1String(key));
            if (r.status == QLatin1String("device_lost")) r.deviceLost = true;
        }
    } else if (ev == QLatin1String("error")) {
        r.errors = std::max(r.errors, ++r.errorLines);
    }
}

bool isGpuFault(const QString &kind, int code, int vendorId) {
    switch (vendorId) {
    case NVIDIA: return kind == QLatin1String("xid") && code != 45 && code != 154;
    case AMD: return kind == QLatin1String("amdgpu");
    case INTEL: return kind == QLatin1String("igpu");
    }
    return false;
}

/// "dddd:bb:dd" of the first PCI address in `text`, lower case; empty without one. An Xid gives no function.
static QString pciOf(const QString &text) {
    static const QRegularExpression re(QStringLiteral(R"(\b(?:[0-9a-fA-F]{4})?([0-9a-fA-F]{4}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2})\b)"));
    return re.match(text).captured(1).toLower();
}

bool faultOf(const QJsonObject &event, int vendorId, const QString &pci) {
    if (!isGpuFault(event.value(QStringLiteral("kind")).toString(), event.value(QStringLiteral("code")).toInt(), vendorId)) return false;
    QString from = pciOf(event.value(QStringLiteral("pci")).toString());
    if (from.isEmpty()) from = pciOf(event.value(QStringLiteral("text")).toString());
    const QString tested = pciOf(pci);
    return from.isEmpty() || tested.isEmpty() || from == tested;
}

Verdict verdict(const Run &r, int exitCode, bool crashed, bool cancelled, int gpuFaults) {
    // An error found is real however the run ended.
    if (r.errors > 0 || r.deviceLost || gpuFaults > 0) return Verdict::Fail;
    if (cancelled || crashed || !r.ended) return Verdict::Incomplete;
    return r.status == QLatin1String("pass") && exitCode == 0 ? Verdict::Pass : Verdict::Incomplete;
}

QString verdictName(Verdict v) {
    switch (v) {
    case Verdict::Pass: return QStringLiteral("pass");
    case Verdict::Fail: return QStringLiteral("fail");
    case Verdict::Incomplete: break;
    }
    return QStringLiteral("incomplete");
}

std::optional<QString> powerWinner(const QJsonArray &history, const QString &pci) {
    const QStringList names{"power-1","power-2","power-4","power-mem64","power-mem256"};
    if (pci.isEmpty()) return std::nullopt;
    QJsonObject anchor;
    QMap<QString,QList<double>> measurements;
    QMap<QString,QJsonObject> shapes;
    for (qsizetype i=history.size(); i>0; --i) {
        const auto r=history.at(i-1).toObject();
        if (r.value("pci").toString()!=pci || r.value("mode").toString()!="core") continue;
        const QString name=r.value("test_load").toString();
        if (!names.contains(name)) continue;
        // Do not cherry-pick past a more recent failed or incomplete run.
        const auto summary=r.value("load").toObject();
        const auto timing=r.value("submissions").toObject();
        auto experiment=r.value("experiment").toObject();
        // Fitted to the clock at the start of each run, so it differs between repeats. A fixed size is in requested_rounds.
        experiment.remove("rounds");
        const auto checked=r.value("test_loads").toObject().value(name).toObject();
        double w=summary.value("window_watts").toDouble();
        if (r.value("verdict").toString()!="pass" || !r.value("curve_unchanged").toBool() ||
            !r.value("curve_journal_verified").toBool() || r.value("errors").toInteger(-1)!=0 ||
            r.value("faults").toInteger(-1)!=0 || !timing.value("coverage_complete").toBool() ||
            timing.value("timing_invalid").toInteger(-1)!=0 || checked.value("passes").toInteger()<=0 ||
            experiment.value("profile").toString()!=name || !summary.value("window_power_valid").toBool() ||
            summary.value("window_intervals").toInt()<30 || r.value("active_s").toDouble()<35 ||
            !std::isfinite(w) || w<=0 || (r.value("curve_fp").toString().isEmpty() && !r.value("curve").toString().isEmpty() && r.value("curve").toString()!="stock") ||
            r.value("driver").toString().isEmpty() || r.value("boot").toString().isEmpty()) {
            if (measurements.value(name).size()<2) return std::nullopt;
            continue;
        }
        if (anchor.isEmpty()) anchor=r;
        for (const auto *key:{"boot","driver","curve","curve_fp","requested_seconds"}) {
            if (r.value(key)!=anchor.value(key)) {
                // A different condition bounds the comparable history.
                goto finished;
            }
        }
        if (measurements.value(name).size()>=2) continue;
        if (shapes.contains(name) && shapes.value(name)!=experiment) return std::nullopt;
        shapes[name]=experiment;
        measurements[name].append(w);
    }
finished:
    for (const auto &name:names) if (measurements.value(name).size()!=2) return std::nullopt;
    for (const auto &name:names) {
        const auto a=measurements.value(name);
        const double floor=std::min(a[0],a[1]);
        bool wins=true;
        for (const auto &other:names) if(other!=name) {
            const auto b=measurements.value(other);
            // Require separation beyond both observed repeat spread and a 1 W floor.
            const double spread=std::max({1.0,std::abs(a[0]-a[1]),std::abs(b[0]-b[1])});
            if (floor<=std::max(b[0],b[1])+spread) {wins=false;break;}
        }
        if(wins)return name;
    }
    return std::nullopt;
}

QString stateFile() {
    QString dir = qEnvironmentVariable("XDG_STATE_HOME");
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
    return dir + QStringLiteral("/centurion/gpustress.json");
}

static constexpr qsizetype MAX_HISTORY_BYTES = 1024 * 1024;

static std::optional<QJsonArray> readHistory() {
    QFile f(stateFile());
    if (!f.exists()) return QJsonArray{};
    if (!f.open(QIODevice::ReadOnly) || f.size() > MAX_HISTORY_BYTES) return std::nullopt;
    const auto bytes = f.read(MAX_HISTORY_BYTES + 1);
    if (f.error() != QFileDevice::NoError || bytes.size() > MAX_HISTORY_BYTES || !f.atEnd()) return std::nullopt;
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !doc.isArray()) return std::nullopt;
    return doc.array();
}

QJsonArray load() { return readHistory().value_or(QJsonArray{}); }

static bool save(const QJsonArray &all) {
    const auto bytes = QJsonDocument(all).toJson(QJsonDocument::Compact);
    if (bytes.size() > MAX_HISTORY_BYTES) return false;
    QSaveFile f(stateFile());
    if (!f.open(QIODevice::WriteOnly)) return false;
    if (f.write(bytes) != bytes.size()) return false;
    return f.commit();
}

bool store(const QJsonObject &result) {
    if (!QDir().mkpath(QFileInfo(stateFile()).absolutePath())) return false;
    QLockFile lock(stateFile() + QStringLiteral(".lock"));
    if (!lock.tryLock(1000)) return false;
    auto previous = readHistory();
    if (!previous) return false; // never replace an unreadable history
    QJsonArray all = *previous;
    const QJsonObject last = all.isEmpty() ? QJsonObject() : all.last().toObject();
    if (last.value(QStringLiteral("verdict")).toString() == QLatin1String("running")
        && last.value(QStringLiteral("id")) == result.value(QStringLiteral("id")))
        all.removeLast();
    all.append(result);
    while (all.size() > KEEP) all.removeFirst();
    while (all.size() > 1 && QJsonDocument(all).toJson(QJsonDocument::Compact).size() > MAX_HISTORY_BYTES)
        all.removeFirst();
    return save(all);
}

QJsonArray settle(const QString &bootId) {
    QLockFile lock(stateFile() + QStringLiteral(".lock"));
    if (!lock.tryLock(1000)) return {};
    auto previous = readHistory();
    if (!previous) return {};
    QJsonArray all = *previous, crashed;
    bool changed = false;
    for (qsizetype i = 0; i < all.size(); ++i) {
        QJsonObject o = all.at(i).toObject();
        if (o.value(QStringLiteral("verdict")).toString() != QLatin1String("running")) continue;
        const bool other = o.value(QStringLiteral("boot")).toString() != bootId;
        o[QStringLiteral("verdict")] = other ? QStringLiteral("crashed") : QStringLiteral("incomplete");
        if (other) crashed.append(o);
        all[i] = o;
        changed = true;
    }
    if (changed) save(all);
    return crashed;
}

void Load::add(std::optional<unsigned> busy, unsigned clock, std::optional<unsigned> milliwatts,
               std::optional<unsigned> temperature, std::optional<bool> powerLimited, std::optional<unsigned> memoryClock) {
    // Entire measurement window is independent of the legacy busy-filtered summary.
    ++intervals;
    if (milliwatts) { ++windowSamples; windowWatts += *milliwatts / 1000.0; }
    if (clock) { ++windowClockSamples; windowMhz += clock; }
    if (memoryClock && *memoryClock) { ++windowMemSamples; windowMemMhz += *memoryClock; }
    if (temperature) { ++windowTempSamples; windowCelsius += *temperature; }
    if (!busy || *busy < 50) return;
    if (memoryClock && *memoryClock) { ++memSamples; memMhz += *memoryClock; }
    ++busySamples;
    if (clock) { ++samples; mhz += clock; }
    if (powerLimited) { ++limitSamples; limited += *powerLimited; }
    if (milliwatts) { ++powerSamples; watts += *milliwatts / 1000.0; }
    if (temperature) { ++temperatureSamples; celsius += *temperature; }
}

void Load::merge(const Load &o) {
    samples += o.samples; mhz += o.mhz; busySamples += o.busySamples;
    limited += o.limited; limitSamples += o.limitSamples;
    watts += o.watts; powerSamples += o.powerSamples;
    celsius += o.celsius; temperatureSamples += o.temperatureSamples;
    windowWatts += o.windowWatts; windowSamples += o.windowSamples; intervals += o.intervals;
    memSamples += o.memSamples; memMhz += o.memMhz;
    windowClockSamples += o.windowClockSamples; windowMhz += o.windowMhz;
    windowMemSamples += o.windowMemSamples; windowMemMhz += o.windowMemMhz;
    windowTempSamples += o.windowTempSamples; windowCelsius += o.windowCelsius;
}

QJsonObject Load::summary() const {
    QJsonObject out;
    if (busySamples >= MIN_SAMPLES) {
        if (samples >= MIN_SAMPLES) out["mhz"] = qRound(mhz / samples);
        if (memSamples >= MIN_SAMPLES) out["mem_mhz"] = qRound(memMhz / memSamples);
        out["mem_samples"] = memSamples;
        if (powerSamples) out["watts"] = qRound(watts / powerSamples * 10) / 10.0;
        if (temperatureSamples) out["celsius"] = qRound(celsius / temperatureSamples);
        if (limitSamples) out["power_limited"] = limited * 2 > limitSamples;
        out["power_samples"] = powerSamples;
        out["temperature_samples"] = temperatureSamples;
        out["clock_samples"] = samples;
        out["limit_samples"] = limitSamples;
    }
    if (intervals >= MIN_SAMPLES) {
        out["window_intervals"] = intervals;
        const auto covered = [this](int n) { return n >= MIN_SAMPLES && qint64(n)*5 >= qint64(intervals)*4; };
        if (covered(windowClockSamples)) out["window_mhz"] = qRound(windowMhz/windowClockSamples);
        if (covered(windowMemSamples)) out["window_mem_mhz"] = qRound(windowMemMhz/windowMemSamples);
        if (covered(windowTempSamples)) out["window_celsius"] = qRound(windowCelsius/windowTempSamples);
        out["window_clock_samples"] = windowClockSamples;
        out["window_mem_samples"] = windowMemSamples;
        out["window_temp_samples"] = windowTempSamples;
        out["window_power_samples"] = windowSamples;
        if (windowSamples) out["window_watts"] = qRound(windowWatts / windowSamples * 10) / 10.0;
        out["window_power_valid"] = intervals >= 30 && windowSamples >= MIN_SAMPLES && qint64(windowSamples) * 5 >= qint64(intervals) * 4;
    }
    return out;
}

QString loadText(const QJsonObject &summary) {
    QStringList out;
    if (const int mhz = summary.value(QStringLiteral("mhz")).toInt(); mhz > 0) out << QStringLiteral("%1 MHz").arg(mhz);
    if (const int mem = summary.value("mem_mhz").toInt(); mem > 0) out << QStringLiteral("VRAM %1 MHz").arg(mem);
    if (const double watts = summary.value(QStringLiteral("watts")).toDouble(); watts > 0) out << QStringLiteral("%1 W").arg(watts, 0, 'f', 0);
    if (const int celsius = summary.value(QStringLiteral("celsius")).toInt(); celsius > 0) out << QStringLiteral("%1 °C").arg(celsius);
    return out.join(QStringLiteral(" · "));
}

QString windowText(const QJsonObject &summary) {
    QJsonObject active;
    for (const auto *key : {"mhz", "mem_mhz", "celsius"}) {
        const auto v = summary.value(QStringLiteral("window_") + QLatin1String(key));
        if (v.isDouble()) active[key] = v;
    }
    if (summary.value("window_power_valid").toBool()) active["watts"] = summary.value("window_watts");
    return loadText(active);
}

static QByteArray attribute(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.read(128).trimmed() : QByteArray{};
}
static std::optional<quint64> number(const QString &path) {
    bool ok = false;
    const auto raw = attribute(path);
    if (raw.isEmpty() || raw.startsWith('-')) return std::nullopt;
    const auto n = raw.toULongLong(&ok);
    return ok ? std::optional<quint64>(n) : std::nullopt;
}
static std::optional<unsigned> scaled(const std::optional<quint64> &v, quint64 divisor) {
    if (!v || *v/divisor > std::numeric_limits<unsigned>::max()) return std::nullopt;
    return unsigned(*v/divisor);
}

Load SysfsMeter::read(const QString &root, const QString &pci, int vendor, qint64 nowMs) {
    Load one;
    const auto empty = [&] {
        lastEnergy_.reset(); energyPath_.clear(); lastMs_ = -1;
        one.add(std::nullopt, 0, std::nullopt, std::nullopt, std::nullopt);
        return one;
    };
    static const QRegularExpression address(QStringLiteral("^[0-9a-fA-F]{4}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\\.[0-7]$"));
    if (vendor != AMD && vendor != INTEL) return empty();
    if (!address.match(pci).hasMatch()) return empty();
    const QString dev = root + QStringLiteral("/bus/pci/devices/") + pci.toLower();
    bool ok = false;
    const auto id = attribute(dev + "/vendor").toUInt(&ok,16);
    if (!ok || id != unsigned(vendor)) return empty();
    const auto awake = [&] { return attribute(dev + "/power/runtime_status") == "active"; };
    if (!awake()) return empty(); // no attempt to wake a suspended/unknown GPU
    const QString driver = QFileInfo(QFileInfo(dev + "/driver").symLinkTarget()).fileName();
    if ((vendor == AMD && driver != "amdgpu") || (vendor == INTEL && driver != "xe" && driver != "i915")) return empty();

    std::optional<unsigned> busy, clock, mem, power, temp;
    if (auto v = scaled(number(dev + "/gpu_busy_percent"), 1); v && *v <= 100) busy = v;
    QString energyFile;
    const QDir hw(dev + "/hwmon");
    for (const auto &name : hw.entryList({QStringLiteral("hwmon*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!awake()) return empty();
        const auto base = hw.filePath(name);
        const auto chip = attribute(base + "/name");
        if (chip != driver.toLatin1() && !(driver == "xe" && chip.startsWith("xe_"))) continue;
        if (!power) {
            auto w = number(base + "/power1_average"); if (!w) w = number(base + "/power1_input");
            power = scaled(w,1000); // microwatts -> milliwatts
        }
        if (energyFile.isEmpty() && QFileInfo::exists(base + "/energy1_input")) energyFile = base + "/energy1_input";
        if (!temp) temp = scaled(number(base + "/temp1_input"),1000); // millidegrees
        if (vendor == AMD) {
            if (!clock) clock = scaled(number(base + "/freq1_input"),1000000); // Hz -> MHz
            if (!mem) mem = scaled(number(base + "/freq2_input"),1000000);
        }
    }
    if (!awake()) return empty();
    if (vendor == INTEL && driver == "i915") {
        // i915 puts its frequency files on the DRM card node, not on the PCI device itself.
        const QDir drm(dev + "/drm");
        for (const auto &card : drm.entryList({QStringLiteral("card*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (!clock) clock = scaled(number(drm.filePath(card) + "/gt/gt0/rps_act_freq_mhz"),1);
            if (!clock) clock = scaled(number(drm.filePath(card) + "/gt_act_freq_mhz"),1);
        }
    } else if (vendor == INTEL && driver == "xe") {
        // The primary GT; do not invent an average over unrelated engines.
        clock = scaled(number(dev + "/tile0/gt0/freq0/act_freq"),1);
    }
    if (vendor == INTEL && !energyFile.isEmpty()) {
        const auto energy = number(energyFile);
        const qint64 dt = nowMs - lastMs_;
        if (!power && energy && lastEnergy_ && energyPath_ == energyFile && dt > 0 && dt <= 5000 && *energy >= *lastEnergy_) {
            // Energy in microjoules divided by elapsed milliseconds is milliwatts.
            power = scaled(*energy - *lastEnergy_, quint64(dt));
        }
        lastEnergy_ = energy; lastMs_ = nowMs; energyPath_ = energyFile;
    } else { lastEnergy_.reset(); energyPath_.clear(); lastMs_ = -1; }
    if (!awake()) return empty();
    one.add(busy, clock.value_or(0), power, temp, std::nullopt, mem);
    return one;
}

std::optional<double> vramDrop(const QJsonObject &r, const QJsonArray &history) {
    const auto eligible = [](const QJsonObject &o) {
        const auto t = o.value("traffic").toObject();
        return o.value("mode").toString() == "vram" && o.value("verdict").toString() == "pass" &&
            o.value("curve_unchanged").toBool() && o.value("errors").toInteger() == 0 && o.value("faults").toInteger() == 0 &&
            o.value("passes").toInteger() >= 5 && o.value("tested_bytes").toInteger() > 0 &&
            o.value("requested_seconds").toInt() >= 60 && !o.value("driver").toString().isEmpty() &&
            !o.value("pci").toString().isEmpty() && t.value("schema").toInt() == 1 &&
            t.value("elapsed_s").toDouble() >= o.value("requested_seconds").toInt()-2 &&
            t.value("gbps").toDouble() > 0 && std::isfinite(t.value("gbps").toDouble());
    };
    const auto profile=[](const QJsonObject &o) {
        const auto n=o.value("vram_profile").toString();
        return n.isEmpty() ? QStringLiteral("patterns") : n;
    };
    // Combined wall-clock throughput depends on the amount of FMA work: it is not a VRAM baseline.
    if (!eligible(r) || profile(r).startsWith("combo-") || profile(r) == "retention") return std::nullopt;
    for (qsizetype i=history.size(); i>0; --i) {
        const auto old=history.at(i-1).toObject();
        if (!eligible(old) || old.value("id") == r.value("id")) continue;
        if (profile(old) != profile(r)) continue;
        bool match=true;
        for (const auto *k : {"pci","device","driver","tested_bytes","requested_seconds"}) if (old.value(k)!=r.value(k)) match=false;
        if (!match) continue;
        const double oldRate=old.value("traffic").toObject().value("gbps").toDouble();
        return 100.0*(1.0-r.value("traffic").toObject().value("gbps").toDouble()/oldRate);
    }
    return std::nullopt;
}

} // namespace gpustress
