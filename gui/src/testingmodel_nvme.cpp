// NVMe drives: load runs, thermal limits and temperature curves.
#include "diagsources.h"
#include "testingmodel_parts.h"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonValue>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace healthtesting {

namespace {
struct LoadResult {
    double seconds = 0, startTemp = 0, peakTemp = 0;
    double startSpeed = 0, endSpeed = 0; // MB/s, medians of the first and last ten seconds; 0 = too short
    double slow = 0;                     // seconds under 85% of the start speed
    std::optional<double> light, heavy;  // seconds of host-managed throttling, as the drive counts them
    int events = 0;                      // throttling transitions
    std::optional<double> throttledAt;
};

LoadResult loadResult(const QJsonArray &samples) {
    LoadResult out;
    const auto first = samples.first().toObject(), last = samples.last().toObject();
    const auto grown = [](const QJsonObject &from, const QJsonObject &to, const char *key) -> std::optional<double> {
        const auto a = number(from.value(QLatin1String(key))), b = number(to.value(QLatin1String(key)));
        if (!a || !b || *b < *a) return {};
        return *b - *a;
    };
    const auto median = [](QList<double> values) {
        std::sort(values.begin(), values.end());
        return values.at(values.size() / 2);
    };
    out.seconds = last.value("t").toDouble();
    out.startTemp = out.peakTemp = first.value("temp_c").toDouble();
    out.light = grown(first, last, "throttle_light_s");
    out.heavy = grown(first, last, "throttle_heavy_s");
    out.events = int(grown(first, last, "throttle_light").value_or(0) + grown(first, last, "throttle_heavy").value_or(0));
    QList<double> speeds;
    for (const auto &item : samples) {
        const auto sample = item.toObject();
        out.peakTemp = std::max(out.peakTemp, sample.value("temp_c").toDouble());
        if (sample.contains("mbs")) speeds << sample.value("mbs").toDouble();
        if (out.throttledAt) continue;
        for (const auto *key : {"throttle_light_s", "throttle_heavy_s", "throttle_light", "throttle_heavy"})
            if (grown(first, sample, key).value_or(0) > 0) out.throttledAt = sample.value("t").toDouble();
    }
    if (speeds.size() < 20) return out;
    out.startSpeed = median(speeds.first(10));
    out.endSpeed = median(speeds.last(10));
    double previous = 0;
    for (const auto &item : samples) {
        const auto sample = item.toObject();
        const double t = sample.value("t").toDouble();
        if (sample.contains("mbs") && sample.value("mbs").toDouble() < 0.85 * out.startSpeed) out.slow += t - previous;
        previous = t;
    }
    return out;
}
}

diag::Report nvmeLoad(const QJsonArray &runs) {
    auto out = report(QStringLiteral("nvme-load"), Text::tr("NVMe Load Test"));
    const auto seconds = [](double value) { return Text::tr("%1 s").arg(value, 0, 'f', 0); };
    const auto celsius = [](double value) { return Text::tr("%1 °C").arg(value, 0, 'f', 0); };
    const auto speed = [](double value) { return value > 0 ? Text::tr("%1 MB/s").arg(value, 0, 'f', 0) : Text::tr("Unknown"); };
    diag::Table table;
    table.title = Text::tr("Load Tests on This Visit");
    table.headers = {Text::tr("Test"), Text::tr("Drive"), Text::tr("T1 / T2"), Text::tr("Length"), Text::tr("Temperature, start to peak"),
                     Text::tr("Speed, start to end"), Text::tr("Slower than at the start"), Text::tr("T1 / T2 throttling")};
    table.note = Text::tr("Slower means under 85% of the median speed in the first ten seconds. The drive itself counts the time of T1 (light) and T2 (heavy) throttling.");
    for (qsizetype i = runs.size(); i-- > 0;) {
        const auto run = runs.at(i).toObject();
        const auto samples = run.value("samples").toArray();
        if (samples.isEmpty()) continue;
        const auto thermal = run.value("thermal").toObject();
        const auto name = run.value("name").toString();
        const auto threshold = [&](const char *key) {
            const auto kelvin = number(thermal.value(QLatin1String(key)));
            return !kelvin ? Text::tr("Unknown") : *kelvin == 0 ? Text::tr("Off") : celsius(*kelvin - 273);
        };
        const auto r = loadResult(samples);
        table.add({QString::number(i + 1), name, QStringLiteral("%1 / %2").arg(threshold("tmt1_k"), threshold("tmt2_k")), seconds(r.seconds),
                   QStringLiteral("%1 → %2").arg(celsius(r.startTemp), celsius(r.peakTemp)),
                   QStringLiteral("%1 → %2").arg(speed(r.startSpeed), speed(r.endSpeed)), r.startSpeed > 0 ? seconds(r.slow) : Text::tr("Unknown"),
                   QStringLiteral("%1 / %2").arg(r.light ? seconds(*r.light) : Text::tr("Unknown"), r.heavy ? seconds(*r.heavy) : Text::tr("Unknown"))});
        if (i != runs.size() - 1) continue;

        const auto stopped = run.value("stopped").toString();
        const double throttled = r.light.value_or(0) + r.heavy.value_or(0);
        if (stopped == QLatin1String("limit"))
            out.add(diag::Level::Review, Text::tr("%1 reached its limit of %2 after %3. The load stopped there.").arg(name, celsius(run.value("limit_c").toDouble()), seconds(r.seconds)),
                    Text::tr("The limit is the drive's warning temperature, or 80 °C when it reports none."), Text::tr("Check the airflow and the contact between the drive and its heatsink."));
        if (throttled > 0 || r.events > 0)
            out.add(diag::Level::Review, throttled > 0 ? Text::tr("%1 throttled for %2 of %3.").arg(name, seconds(throttled), seconds(r.seconds))
                                                        : Text::tr("%1 throttled for less than a second.").arg(name),
                    Text::tr("Light throttling %1, heavy %2. It started after %3.").arg(seconds(r.light.value_or(0)), seconds(r.heavy.value_or(0)), seconds(r.throttledAt.value_or(0))));
        const bool slower = r.slow >= 5;
        if (slower)
            out.add(diag::Level::Review, Text::tr("%1 read slower than at the start for %2 of %3.").arg(name, seconds(r.slow), seconds(r.seconds)),
                    Text::tr("Speed %1 at the start, %2 at the end.").arg(speed(r.startSpeed), speed(r.endSpeed))
                        + (throttled > 0 || r.events > 0 ? QString() : QLatin1Char(' ') + Text::tr("The drive counted no T1 or T2 throttling. Its own firmware limits or other programs can also slow it down.")));
        if (r.startSpeed <= 0)
            out.add(diag::Level::Unknown, Text::tr("The test was too short to compare speeds."), Text::tr("It needs at least 20 seconds."));
        else if (!slower && throttled <= 0 && !r.events)
            out.add(diag::Level::Info, Text::tr("%1 kept its speed for %2. The peak was %3.").arg(name, seconds(r.seconds), celsius(r.peakTemp)));
        if (stopped == QLatin1String("read")) out.add(diag::Level::Review, Text::tr("A read from %1 failed and ended the test.").arg(name), {}, Text::tr("Check the drive in Drive health."));
        if (stopped == QLatin1String("temperature")) out.add(diag::Level::Unknown, Text::tr("The temperature could no longer be read, so the load stopped."));
        if (const double other = run.value("other_mb").toDouble(); other > 0.05 * run.value("read_mb").toDouble())
            out.add(diag::Level::Info, Text::tr("Other programs used the drive during the test."), Text::tr("They moved %1 MB. Close them and run the test again for a clean result.").arg(other, 0, 'f', 0));
    }
    if (table.rows.isEmpty()) out.add(diag::Level::Unknown, Text::tr("The load test gave no readings."));
    else out.tables << table;
    return out;
}

diag::Report nvmeThermal(const QJsonObject &before, const QJsonObject &now) {
    auto out = report(QStringLiteral("nvme"), Text::tr("NVMe Thermal Experiment"));
    diag::Table table;
    table.title = Text::tr("Controller Thermal Settings");
    table.headers = {Text::tr("Controller"), Text::tr("HCTM"), Text::tr("Allowed range"), Text::tr("Warning / critical"), Text::tr("Active T1 / T2"),
                     Text::tr("Temperature"), Text::tr("Headroom"), Text::tr("New T1 / T2 events"), Text::tr("New warning / critical minutes")};
    const auto temperature = [](const QJsonValue &v, bool threshold) {
        const auto n = number(v);
        if (!n) return Text::tr("Unknown");
        if (threshold && *n == 0) return Text::tr("Off");
        return Text::tr("%1 °C").arg(*n - (threshold ? 273.0 : 0.0), 0, 'f', 0);
    };
    QMap<QString, QJsonObject> saved;
    const QString boot = now.value(QStringLiteral("boot")).toString();
    if (!boot.isEmpty() && boot == before.value(QStringLiteral("boot")).toString())
        for (const auto &item : before.value(QStringLiteral("controllers")).toArray()) {
            const auto d = item.toObject();
            const QString id = d.value(QStringLiteral("identity")).toString();
            if (!id.isEmpty()) saved.insert(id, d);
        }
    for (const auto &item : now.value(QStringLiteral("controllers")).toArray()) {
        const auto dev = item.toObject(), thermal = dev.value(QStringLiteral("thermal")).toObject(), smart = dev.value(QStringLiteral("smart")).toObject();
        const auto previous = saved.value(dev.value(QStringLiteral("identity")).toString());
        const bool matching = previous.value(QStringLiteral("model")) == dev.value(QStringLiteral("model"))
            && previous.value(QStringLiteral("firmware")) == dev.value(QStringLiteral("firmware"));
        const auto old = matching ? previous.value(QStringLiteral("smart")).toObject() : QJsonObject{};
        const auto name = dev.value(QStringLiteral("name")).toString();
        const auto cap = thermal.value(QStringLiteral("supported"));
        const auto t1 = thermal.value(QStringLiteral("tmt1_k")), t2 = thermal.value(QStringLiteral("tmt2_k"));
        const auto temp = smart.value(QStringLiteral("temp_c"));
        double limit = 0;
        for (const auto &v : {t1, t2, thermal.value(QStringLiteral("warning_k"))}) {
            const double candidate = v.toDouble();
            if (candidate > 0 && (limit == 0 || candidate < limit)) limit = candidate;
        }
        QString headroom = Text::tr("Unknown");
        if (limit > 0 && number(temp)) headroom = Text::tr("%1 °C").arg(limit - 273.0 - temp.toDouble(), 0, 'f', 0);
        const auto pair = [&](const char *x, const char *y) {
            return QStringLiteral("%1 / %2").arg(temperature(thermal.value(QLatin1String(x)), true),
                                                  temperature(thermal.value(QLatin1String(y)), true));
        };
        table.add({name, cap.isBool() ? (cap.toBool() ? Text::tr("Supported") : Text::tr("Unsupported")) : Text::tr("Unknown"),
                   pair("min_k","max_k"), pair("warning_k","critical_k"), pair("tmt1_k","tmt2_k"),
                   temperature(temp, false), headroom,
                   QStringLiteral("%1 / %2").arg(countDelta(old.value(QStringLiteral("throttle_light")), smart.value(QStringLiteral("throttle_light"))),
                        countDelta(old.value(QStringLiteral("throttle_heavy")), smart.value(QStringLiteral("throttle_heavy")))),
                   QStringLiteral("%1 / %2").arg(countDelta(old.value("warning_temp_minutes"), smart.value("warning_temp_minutes")),
                        countDelta(old.value("critical_temp_minutes"), smart.value("critical_temp_minutes")))});
        const auto status = thermal.value(QStringLiteral("status")).toString();
        const auto min = number(thermal.value(QStringLiteral("min_k")));
        const auto max = number(thermal.value(QStringLiteral("max_k")));
        const auto outside = [&](const QJsonValue &value) {
            const auto kelvin = number(value);
            return min && max && kelvin && *kelvin > 0 && (*kelvin < *min || *kelvin > *max);
        };
        if (outside(t1) || outside(t2) || (t1.toDouble() > 0 && t2.toDouble() > 0 && t1.toDouble() > t2.toDouble()))
            out.add(diag::Level::Review, Text::tr("%1 reports unexpected active thermal thresholds.").arg(name));
        if (!status.isEmpty()) out.add(diag::Level::Unknown, name, status);
        if (thermal.isEmpty()) out.add(diag::Level::Unknown, name, dev.value(QStringLiteral("smart_status")).toString());
    }
    table.note = Text::tr("Headroom uses the lowest readable enabled threshold or warning temperature. Counter deltas require the same controller and boot.");
    if (table.rows.isEmpty()) out.add(diag::Level::Unknown, Text::tr("No NVMe controller was found."));
    else out.tables << table;
    return out;
}

namespace {
constexpr double NearStart = 3; // °C
const QString CompositeSensor = QStringLiteral("Composite");

/// {label, value} of every "temp*_<suffix>" of the controller, °C.
QMap<QString, double> nvmeTemperatures(const QString &controller, const QString &suffix, const QString &root) {
    const auto device = QFileInfo(root + QStringLiteral("/sys/class/nvme/") + controller).canonicalFilePath();
    QMap<QString, double> out;
    if (device.isEmpty()) return out;
    const auto hwmon = root + QStringLiteral("/sys/class/hwmon/");
    for (const auto &entry : diagsrc::dir(hwmon)) {
        const auto base = hwmon + entry + QLatin1Char('/');
        const auto parent = QFileInfo(base + QLatin1String("device")).canonicalFilePath();
        if (diagsrc::read(base + QLatin1String("name"), 32) != QLatin1String("nvme")
            || (parent != device && parent != QFileInfo(device + QLatin1String("/device")).canonicalFilePath())) continue;
        for (const auto &file : diagsrc::dir(base, {QStringLiteral("temp*_label")})) {
            bool ok = false;
            const double value = diagsrc::read(base + file.section(QLatin1Char('_'), 0, 0) + suffix, 32).toDouble(&ok) / 1000;
            if (ok && value > -40 && value < 150) out.insert(diagsrc::read(base + file, 32), value); // no drive means 65261.8 °C
        }
        break;
    }
    return out;
}

QJsonObject nvmeController(const QJsonObject &reply, const QString &name) {
    for (const auto &item : reply.value("controllers").toArray()) if (item.toObject().value("name") == name) return item.toObject();
    return {};
}

QString span(qint64 ms) {
    const auto s = ms / 1000;
    return s < 60 ? Text::tr("%1 s").arg(s) : Text::tr("%1 min %2 s").arg(s / 60).arg(s % 60);
}
}

NvmeSample nvmeSample(const QString &controller, const QString &root) {
    NvmeSample out;
    out.temps = nvmeTemperatures(controller, QStringLiteral("_input"), root);
    static const QRegularExpression disk(QStringLiteral("^nvme[0-9]+n[0-9]+$"));
    for (const auto &name : diagsrc::dir(root + QStringLiteral("/sys/block/"), {controller + QLatin1String("n*")})) {
        if (!disk.match(name).hasMatch()) continue;
        const auto fields = diagsrc::read(root + QStringLiteral("/sys/block/%1/stat").arg(name)).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 7) continue;
        out.readMb = out.readMb.value_or(0) + fields.at(2).toDouble() * 512 / 1e6;
        out.writtenMb = out.writtenMb.value_or(0) + fields.at(6).toDouble() * 512 / 1e6;
    }
    return out;
}
QString nvmeComposite(const NvmeSample &sample) {
    return sample.temps.contains(CompositeSensor) ? Text::tr("%1 °C").arg(sample.temps.value(CompositeSensor), 0, 'f', 0) : Text::tr("N/A");
}
QMap<QString, double> nvmeLimits(const QString &controller, const QString &root) {
    auto out = nvmeTemperatures(controller, QStringLiteral("_max"), root);
    for (const auto &label : out.keys()) if (out.value(label) <= 0) out.remove(label);
    return out;
}
QString nvmeTolerance(const QString &controller, const QString &root) {
    return rd(root, QStringLiteral("/sys/class/nvme/%1/power/pm_qos_latency_tolerance_us").arg(controller));
}

void attachLatency(QList<NvmeRun> &runs, const QJsonArray &disks, const QString &root) {
    QSet<QString> seen;
    for (auto run = runs.rbegin(); run != runs.rend(); ++run) {
        if (seen.contains(run->name)) continue;
        seen << run->name;
        if (run->apstAfter.isEmpty() || run->apstAfter != nvmeTolerance(run->name, root)
            || run->after.value("boot").toString() != rd(root, QStringLiteral("/proc/sys/kernel/random/boot_id"))) continue;
        const auto thermal = nvmeController(run->after, run->name).value("thermal").toObject();
        for (const auto &item : disks) {
            const auto disk = item.toObject();
            if (!disk.value("name").toString().startsWith(run->name + QLatin1Char('n'))) continue; // nvme0n1 belongs to nvme0
            // Absent when HCTM could not be read or changed during the measurement.
            if (thermal.value("supported") == QJsonValue(false)
                || (number(thermal.value("tmt1_k")) && disk.value("hctm_k").toArray() == QJsonArray{thermal.value("tmt1_k"), thermal.value("tmt2_k")}))
                run->latency = disk;
            break;
        }
    }
}

QJsonObject saveNvmeRuns(const QList<NvmeRun> &runs) {
    QJsonArray out;
    for (const auto &run : runs) {
        const auto reply = [&](const QJsonObject &all) {
            return all.isEmpty() ? all : QJsonObject{{"boot", all.value("boot")}, {"controllers", QJsonArray{nvmeController(all, run.name)}}};
        };
        QJsonObject saved{{"name", run.name}, {"before", reply(run.before)}, {"after", reply(run.after)},
                          {"apst", QJsonArray{run.apstBefore, run.apstAfter}}, {"latency", run.latency}};
        if (!run.samples.isEmpty()) {
            const auto &a = run.samples.first(), &b = run.samples.last();
            saved.insert("at", QJsonArray{a.at.toMSecsSinceEpoch(), b.at.toMSecsSinceEpoch()});
            if (a.readMb && a.writtenMb && b.readMb && b.writtenMb) saved.insert("mb", QJsonArray{*a.readMb, *a.writtenMb, *b.readMb, *b.writtenMb});
            double peak = 0;
            for (const auto &sample : run.samples) peak = std::max(peak, sample.temps.value(CompositeSensor));
            if (peak > 0) saved.insert("peak", peak);
        }
        out << saved;
    }
    return {{"runs", out}};
}

QList<NvmeRun> savedNvmeRuns(const QJsonObject &saved) {
    QList<NvmeRun> out;
    for (const auto &item : saved.value("runs").toArray()) {
        const auto o = item.toObject();
        const auto at = o.value("at").toArray(), mb = o.value("mb").toArray(), apst = o.value("apst").toArray();
        if (o.value("name").toString().isEmpty() || at.size() != 2) continue;
        NvmeRun run;
        run.name = o.value("name").toString();
        run.before = o.value("before").toObject();
        run.after = o.value("after").toObject();
        run.apstBefore = apst.at(0).toString();
        run.apstAfter = apst.at(1).toString();
        run.latency = o.value("latency").toObject();
        for (int i = 0; i < 2; ++i) {
            NvmeSample sample;
            sample.at = QDateTime::fromMSecsSinceEpoch(at.at(i).toInteger());
            if (mb.size() == 4) { sample.readMb = mb.at(2 * i).toDouble(); sample.writtenMb = mb.at(2 * i + 1).toDouble(); }
            if (const double peak = o.value("peak").toDouble(); i == 1 && peak > 0) sample.temps.insert(CompositeSensor, peak);
            run.samples << sample;
        }
        out << run;
    }
    while (out.size() > MaxNvmeRuns) out.removeFirst();
    return out;
}

bool nvmeGap(const NvmeRun &run, qsizetype i) {
    if (i <= 0) return false;
    const auto &a = run.samples.at(i - 1), &b = run.samples.at(i);
    return a.at.msecsTo(b.at) > 2.5 * NvmeWatchIntervalMs || a.suspendNs != b.suspendNs || a.temps.keys() != b.temps.keys();
}

bool nvmeCooled(const NvmeRun &run) {
    if (run.samples.size() < 2) return false;
    const auto &first = run.samples.first().temps;
    for (const auto *sample : {&run.samples.at(run.samples.size() - 2), &run.samples.last()})
        for (auto it = first.begin(); it != first.end(); ++it)
            if (!sample->temps.contains(it.key()) || sample->temps.value(it.key()) > it.value() + NearStart) return false;
    return true;
}

void nvmeCurve(const NvmeRun &run, diag::Report &out) {
    if (run.samples.isEmpty()) return;
    const auto celsius = [](double value) { return Text::tr("%1 °C").arg(value, 0, 'f', 0); };
    diag::Table table;
    table.title = Text::tr("Temperature Watch, %1").arg(run.name);
    table.headers = {Text::tr("Sensor"), Text::tr("At the start"), Text::tr("Peak"), Text::tr("Time to the peak"), Text::tr("Limit"),
                     Text::tr("Least headroom"), Text::tr("At the end"), Text::tr("Back within 3 °C of the start, after the peak")};
    table.note = Text::tr("Watched for %1, one reading every 10 s. Each reading asks the drive for its temperature, which can keep it from its deepest sleep state. Every sensor is compared with its own limit only.")
        .arg(span(run.samples.first().at.msecsTo(run.samples.last().at)));
    QSet<QString> sensors;
    for (const auto &sample : run.samples) for (const auto &label : sample.temps.keys()) sensors << label;
    auto labels = sensors.values();
    labels.sort();
    for (const auto &label : labels) {
        std::optional<double> start, last;
        double peak = 0;
        qsizetype top = -1;
        for (qsizetype i = 0; i < run.samples.size(); ++i) {
            const auto it = run.samples.at(i).temps.constFind(label);
            if (it == run.samples.at(i).temps.cend()) { last.reset(); continue; }
            last = *it;
            if (!start) start = *it;
            if (top < 0 || *it > peak) { peak = *it; top = i; }
        }
        const auto &hot = run.samples.at(top).at;
        QString back;
        const bool rose = peak - *start >= NearStart;
        if (!rose) back = Text::tr("It rose by less than 3 °C");
        bool gap = false, found = false;
        qsizetype previous = top; // the last reading before a possible return
        const auto near = [&](qsizetype i) { return run.samples.at(i).temps.contains(label) && run.samples.at(i).temps.value(label) <= *start + NearStart; };
        for (qsizetype i = top + 1; rose && i < run.samples.size() && !found; ++i) {
            gap |= nvmeGap(run, i);
            if (!run.samples.at(i).temps.contains(label)) continue;
            if (near(i) && i + 1 < run.samples.size() && near(i + 1) && !nvmeGap(run, i + 1)) {
                back = Text::tr("After %1 to %2").arg(span(hot.msecsTo(run.samples.at(previous).at)), span(hot.msecsTo(run.samples.at(i).at)));
                found = true;
            }
            previous = i;
        }
        if (rose && !found) back = gap ? Text::tr("Unknown, readings are missing") : Text::tr("Not yet back");
        const auto limit = run.limits.constFind(label);
        const bool limited = limit != run.limits.cend();
        table.add({label, celsius(*start), celsius(peak), span(run.samples.first().at.msecsTo(hot)), limited ? celsius(*limit) : Text::tr("Not reported"),
                   limited ? celsius(*limit - peak) : Text::tr("Unknown"), last ? celsius(*last) : Text::tr("Unknown"), back},
                  limited && peak >= *limit ? diag::Level::Review : diag::Level::Info);
        if (limited && peak >= *limit)
            out.add(diag::Level::Review, Text::tr("%1, %2: %3 reached the sensor's limit of %4.").arg(run.name, label, celsius(peak), celsius(*limit)), {},
                    Text::tr("Check the airflow and the contact between the drive and its heatsink."));
        else if (label == CompositeSensor)
            out.add(diag::Level::Info, Text::tr("%1 went from %2 to %3.").arg(run.name, celsius(*start), celsius(peak)),
                    rose ? Text::tr("Back within 3 °C of the start, after the peak: %1.").arg(back) : QString());
    }
    if (labels.isEmpty()) out.add(diag::Level::Unknown, Text::tr("%1 reports no temperature.").arg(run.name));
    else out.tables << table;
}

void nvmeSettings(const QList<NvmeRun> &runs, diag::Report &out) {
    struct Side { QJsonObject drive, thermal, smart; };
    const auto side = [](const NvmeRun &run, const QJsonObject &reply) {
        const auto drive = nvmeController(reply, run.name);
        return Side{drive, drive.value("thermal").toObject(), drive.value("smart").toObject()};
    };
    // The same drive, firmware and boot, known on both sides.
    const auto same = [](const QJsonObject &bootA, const Side &a, const QJsonObject &bootB, const Side &b) {
        if (bootA.value("boot").toString().isEmpty() || bootA.value("boot") != bootB.value("boot") || a.drive.value("identity").toString().isEmpty()) return false;
        for (const char *key : {"identity", "model", "firmware"}) if (a.drive.value(QLatin1String(key)) != b.drive.value(QLatin1String(key))) return false;
        return true;
    };
    const auto hctm = [](const Side &s) -> std::optional<QPair<double, double>> {
        const auto t1 = number(s.thermal.value("tmt1_k")), t2 = number(s.thermal.value("tmt2_k"));
        if (!t1 || !t2) return {};
        return QPair<double, double>{*t1, *t2};
    };
    const auto shownHctm = [](const std::optional<QPair<double, double>> &value) {
        if (!value) return Text::tr("Unknown");
        const auto one = [](double k) { return k == 0 ? Text::tr("Off") : Text::tr("%1 °C").arg(k - 273, 0, 'f', 0); };
        return QStringLiteral("%1 / %2").arg(one(value->first), one(value->second));
    };
    const auto tolerance = [](const QString &us) { return us.isEmpty() ? Text::tr("Unknown") : Text::tr("%1 µs").arg(us); };
    struct Result { qsizetype number; Side start, end; bool steady; std::optional<double> moved; double peak; };
    QList<Result> results;
    diag::Table table;
    table.title = Text::tr("HCTM and APST, Watched Runs");
    table.headers = {Text::tr("Run"), Text::tr("Drive"), Text::tr("T1 / T2"), Text::tr("APST latency tolerance"), Text::tr("Read and written"), Text::tr("Composite, peak"),
                     Text::tr("New T1 / T2 events"), Text::tr("T1 / T2 time"), Text::tr("New warning / critical minutes"), Text::tr("Read latency, 3 s pause, median / p95")};
    table.note = Text::tr("The drive's counters are read at the start and end of a run, and only the same drive, firmware and boot are compared. The latency comes from Measure drive latency on the PCIe tab, when it runs after the watch with the same HCTM and APST values. Runs are kept when Centurion closes. The tolerance is a permission: whether the drive entered its deepest sleep state is not read.");
    for (qsizetype i = 0; i < runs.size(); ++i) {
        const auto &run = runs.at(i);
        if (run.before.isEmpty() && run.after.isEmpty()) continue; // the watch beside a load test
        Result r{i, side(run, run.before), side(run, run.after), false, {}, 0};
        const bool matching = same(run.before, r.start, run.after, r.end);
        const auto t = hctm(r.start), t2 = hctm(r.end);
        r.steady = matching && t == t2 && (t || r.start.thermal.value("supported") == QJsonValue(false)) && !run.apstBefore.isEmpty() && run.apstBefore == run.apstAfter;
        if (!run.samples.isEmpty()) {
            const auto &a = run.samples.first(), &b = run.samples.last();
            if (a.readMb && b.readMb && a.writtenMb && b.writtenMb && *b.readMb >= *a.readMb && *b.writtenMb >= *a.writtenMb)
                r.moved = *b.readMb - *a.readMb + *b.writtenMb - *a.writtenMb;
        }
        for (const auto &sample : run.samples) r.peak = std::max(r.peak, sample.temps.value(CompositeSensor));
        const auto delta = [&](const char *x, const char *y, const QString &unit = {}) {
            const auto one = [&](const char *key) {
                return matching ? countDelta(r.start.smart.value(QLatin1String(key)), r.end.smart.value(QLatin1String(key)), unit) : Text::tr("Unknown");
            };
            return QStringLiteral("%1 / %2").arg(one(x), one(y));
        };
        const auto between = [](const QString &a, const QString &b) { return a == b ? a : QStringLiteral("%1 → %2").arg(a, b); };
        table.add({QString::number(i + 1), run.name, between(shownHctm(t), shownHctm(t2)), between(tolerance(run.apstBefore), tolerance(run.apstAfter)),
                   r.moved ? Text::tr("%1 GB").arg(*r.moved / 1000, 0, 'f', 1) : Text::tr("Unknown"), r.peak > 0 ? Text::tr("%1 °C").arg(r.peak, 0, 'f', 0) : Text::tr("Unknown"),
                   delta("throttle_light", "throttle_heavy"), delta("throttle_light_s", "throttle_heavy_s", Text::tr("%1 s")),
                   delta("warning_temp_minutes", "critical_temp_minutes"),
                   run.latency.isEmpty() ? Text::tr("Not measured") : shownLatency(latency(run.latency, latencyGaps[0]))},
                  r.steady ? diag::Level::Info : diag::Level::Unknown);
        results << r;
    }
    if (results.isEmpty()) return;
    out.tables << table;
    const auto &last = results.last();
    const auto &run = runs.at(last.number);
    if (!last.steady)
        out.add(diag::Level::Unknown, Text::tr("Run %1 cannot show the effect of a setting.").arg(last.number + 1),
                Text::tr("The drive, its firmware, the boot, HCTM or APST changed during the run or could not be read at both ends."));
    const auto earlier = std::find_if(results.crbegin() + 1, results.crend(), [&](const Result &r) { return runs.at(r.number).name == run.name; });
    if (!last.steady || earlier == results.crend()) return;
    const auto &old = runs.at(earlier->number);
    const auto pair = Text::tr("Runs %1 and %2").arg(earlier->number + 1).arg(last.number + 1);
    if (!earlier->steady || !same(old.after, earlier->end, run.before, last.start)) {
        out.add(diag::Level::Unknown, Text::tr("%1 are not compared.").arg(pair), Text::tr("They need the same drive, firmware and boot, and settings that stayed the same during each run."));
        return;
    }
    const bool thermal = hctm(earlier->end) != hctm(last.start), apst = old.apstAfter != run.apstBefore;
    QStringList detail{Text::tr("Composite peak %1 °C → %2 °C.").arg(earlier->peak, 0, 'f', 0).arg(last.peak, 0, 'f', 0)};
    if (!earlier->moved || !last.moved) detail << Text::tr("The amount of data could not be compared.");
    else if (std::abs(*last.moved - *earlier->moved) > 0.2 * std::max(*last.moved, *earlier->moved))
        detail << Text::tr("The runs moved different amounts of data, %1 GB and %2 GB, so temperature and throttling cannot be put down to the setting.")
                      .arg(*earlier->moved / 1000, 0, 'f', 1).arg(*last.moved / 1000, 0, 'f', 1);
    if (thermal && apst)
        out.add(diag::Level::Review, Text::tr("%1: HCTM and APST both changed. This is an observation only.").arg(pair), detail.join(QLatin1Char(' ')), Text::tr("Change one of them at a time."));
    else
        out.add(diag::Level::Info, thermal ? Text::tr("%1: only HCTM changed.").arg(pair) : apst ? Text::tr("%1: only the APST latency tolerance changed.").arg(pair)
                                                                                                    : Text::tr("%1: no setting changed, so the difference between them is chance or workload.").arg(pair),
                detail.join(QLatin1Char(' ')), thermal || apst ? Text::tr("Repeat with the old value to confirm.") : QString());
}

}  // namespace healthtesting
