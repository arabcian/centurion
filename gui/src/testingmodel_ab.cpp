// A/B runs of one setting: power, latency, the record of a run and what repeats say.
#include "diagsources.h"
#include "testingmodel_parts.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace healthtesting {

namespace {
QString gapText(const QString &gap) { return gap == QLatin1String("long") ? Text::tr("3 s") : Text::tr("0.1 s"); }

QString latencyNote() {
    return Text::tr("Median and 95th percentile of single 4 KiB reads, each after a pause in which nothing else used the drive. Under 20 readings the 95th percentile is the largest of them.");
}

QJsonObject diskNamed(const QJsonArray &disks, const QJsonValue &name) {
    for (const auto &disk : disks) if (disk.toObject().value("name") == name) return disk.toObject();
    return {};
}

void compareLatency(const AbRun &run, diag::Report &out) {
    diag::Table table;
    table.title = Text::tr("Drive Latency After a Pause");
    table.headers = {Text::tr("Drive"), Text::tr("Pause"), Text::tr("A median / p95"), Text::tr("B median / p95")};
    table.note = latencyNote();
    QList<diag::Finding> findings;
    bool unknown = false;
    for (const auto &item : run.latencyA) {
        const auto a = item.toObject();
        const auto name = a.value("name").toString();
        const auto b = diskNamed(run.latencyB, name);
        for (const auto &gap : latencyGaps) {
            const auto first = latency(a, gap), second = latency(b, gap);
            table.add({name, gapText(gap), shownLatency(first), shownLatency(second)});
            if (!first.enough || !second.enough) { unknown = true; continue; }
            const int change = latencyChange(first, second);
            if (!change) continue;
            const bool slower = change > 0;
            diag::Finding finding;
            finding.level = slower ? diag::Level::Review : diag::Level::Info;
            finding.title = (slower ? Text::tr("%1 took %2 longer to answer with B after a %3 pause.")
                                    : Text::tr("%1 answered %2 sooner with B after a %3 pause."))
                .arg(name, duration(std::abs(second.median - first.median)), gapText(gap));
            finding.detail = Text::tr("Median read time A %1 · B %2.").arg(duration(first.median), duration(second.median));
            findings << finding;
        }
    }
    if (unknown) findings << diag::Finding{diag::Level::Unknown, Text::tr("Drive latency could not be compared completely."),
                                           Text::tr("The drive was in use or could not be read."), {}, {}, {}, {}};
    else if (findings.isEmpty()) findings << diag::Finding{diag::Level::Info, Text::tr("No clear difference in drive latency between A and B."), {}, {}, {}, {}, {}};
    out.findings = findings + out.findings;
    out.tables.prepend(table);
}
}

diag::Report latencyReport(const QJsonArray &disks) {
    auto out = report(QStringLiteral("latency"), Text::tr("Drive Latency After a Pause"));
    diag::Table table;
    table.title = out.title;
    table.headers = {Text::tr("Drive"), Text::tr("Pause"), Text::tr("Median / p95"), Text::tr("Reads"), Text::tr("Skipped, drive in use")};
    table.note = latencyNote();
    for (const auto &item : disks) {
        const auto disk = item.toObject();
        const auto name = disk.value("name").toString();
        if (const auto error = disk.value("error").toString(); !error.isEmpty()) {
            out.add(diag::Level::Unknown, Text::tr("%1 could not be read.").arg(name), error);
            continue;
        }
        bool enough = true;
        for (const auto &gap : latencyGaps) {
            const auto value = latency(disk, gap);
            enough &= value.enough;
            table.add({name, gapText(gap), shownLatency(value), QString::number(disk.value(gap).toArray().size()),
                       QString::number(disk.value("busy").toInt())});
        }
        if (!enough) out.add(diag::Level::Unknown, Text::tr("%1 was in use too often to measure its latency.").arg(name), {},
                             Text::tr("Close programs that use the drive and measure again."));
    }
    if (!table.rows.isEmpty()) out.tables << table;
    if (disks.isEmpty()) out.add(diag::Level::Info, Text::tr("No NVMe drive was found."));
    else if (out.findings.isEmpty()) out.add(diag::Level::Info, Text::tr("Drive latency was measured."), {},
        Text::tr("To see what a setting changes, run A/B in Edit settings."));
    return out;
}

namespace {
QString signedWatts(double watts) { return Text::tr("%1 W").arg((watts > 0 ? QStringLiteral("+") : QString()) + QString::number(watts, 'f', 2)); }

struct Block { double mean = 0, low = 0, high = 0, variance = 0; int fresh = 0; };
struct AbPower {
    QList<Block> blocks;
    double a = 0, b = 0, noise = 0; // W
    bool enough = false;
    int change = 0; // -1 = B uses less, 1 = B uses more, 0 = within the noise
    double pairs[2] = {0, 0}; // B - A of blocks 1 and 2, and of blocks 4 and 3
    bool inconsistent = false; // the pairs point in opposite directions, each by more than the noise inside its blocks
};

AbPower abPower(const AbRun &run) {
    AbPower out;
    for (const auto &samples : run.blocks) {
        // The battery repeats a reading until its controller has a new one: only changes count as evidence.
        QList<double> fresh;
        double sum = 0;
        for (const auto &sample : samples) {
            const double watts = sample.watts.value_or(0);
            sum += watts;
            if (fresh.isEmpty() || fresh.last() != watts) fresh << watts;
        }
        Block block;
        block.fresh = int(fresh.size());
        if (!samples.isEmpty()) {
            block.mean = sum / double(samples.size());
            block.low = *std::min_element(fresh.cbegin(), fresh.cend());
            block.high = *std::max_element(fresh.cbegin(), fresh.cend());
            for (double w : fresh) block.variance += (w - block.mean) * (w - block.mean);
            block.variance /= std::max(1, block.fresh - 1);
        }
        out.blocks << block;
    }
    const auto &blocks = out.blocks;
    out.enough = blocks.size() == 4 && std::all_of(blocks.cbegin(), blocks.cend(), [](const Block &block) { return block.fresh >= 3; });
    if (!out.enough) return out;
    out.a = (blocks[0].mean + blocks[3].mean) / 2;
    out.b = (blocks[1].mean + blocks[2].mean) / 2;
    double error = 0;
    for (const auto &block : blocks) error += block.variance / block.fresh / 4;
    out.noise = std::max({std::abs(blocks[0].mean - blocks[3].mean), std::abs(blocks[1].mean - blocks[2].mean), 2 * std::sqrt(error)});
    if (std::abs(out.b - out.a) > out.noise) out.change = out.b < out.a ? -1 : 1;
    const auto clear = [&](int pair, const Block &a, const Block &b) {
        out.pairs[pair] = b.mean - a.mean;
        return std::abs(out.pairs[pair]) > 2 * std::sqrt(a.variance / a.fresh + b.variance / b.fresh);
    };
    const bool first = clear(0, blocks[0], blocks[1]), second = clear(1, blocks[3], blocks[2]);
    out.inconsistent = !out.change && first && second && out.pairs[0] * out.pairs[1] < 0;
    return out;
}
}

diag::Report abReport(const AbRun &run) {
    const auto measured = abPower(run);
    const auto &blocks = measured.blocks;
    LinkRun a = run.a, b = run.b;
    a.captureOrder = 1;
    b.captureOrder = 2;
    a.power = run.blocks.value(0);
    b.power = run.blocks.value(1) + run.blocks.value(2);
    auto out = pcieComparison(a, b, false);
    out.title = Text::tr("Automatic A/B Experiment");
    if (!run.latencyError.isEmpty()) out.findings.prepend({diag::Level::Unknown, Text::tr("Drive latency could not be measured."), run.latencyError, {}, {}, {}, {}});
    else if (!run.latencyA.isEmpty()) compareLatency(run, out);
    else out.limits << Text::tr("Latency was not measured because no NVMe drive is behind this setting. Deeper link sleep can save power and still make the first access after idle slower.");
    if (blocks.size() != 4) return out;

    diag::Table table;
    table.title = Text::tr("Battery Draw in A-B-B-A Order");
    table.headers = {Text::tr("Step"), run.setting, Text::tr("Average"), Text::tr("Lowest to highest"), Text::tr("New battery readings"), Text::tr("B − A of the pair")};
    table.note = Text::tr("Measuring A before and after B cancels a steady drift, such as a machine that is cooling down. The average is used because the battery repeats each value until it has a new one: every value counts for as long as it was reported. The journal keeps the same averages.");
    for (int i = 0; i < 4; ++i) {
        const bool second = i == 1 || i == 2;
        const auto &block = blocks.at(i);
        table.add({QStringLiteral("%1 · %2").arg(i + 1).arg(second ? QLatin1Char('B') : QLatin1Char('A')), second ? run.valueB : run.valueA,
                   Text::tr("%1 W").arg(block.mean, 0, 'f', 2),
                   Text::tr("%1 to %2 W").arg(block.low, 0, 'f', 2).arg(block.high, 0, 'f', 2), QString::number(block.fresh),
                   !second ? QString() : measured.enough ? signedWatts(measured.pairs[i - 1]) : Text::tr("Unknown")});
    }
    out.tables.prepend(table);

    diag::Finding power;
    if (!measured.enough) {
        power.level = diag::Level::Unknown;
        power.title = Text::tr("The battery reported too few new readings to compare A and B.");
    } else {
        const double delta = measured.b - measured.a;
        const auto amount = Text::tr("%1 W (%2%)").arg(std::abs(delta), 0, 'f', 2)
            .arg(measured.a > 0 ? 100 * std::abs(delta) / measured.a : 0, 0, 'f', 1);
        power.title = !measured.change ? Text::tr("No clear difference in battery draw between A and B.")
            : measured.change < 0 ? Text::tr("B used %1 less than A.").arg(amount) : Text::tr("B used %1 more than A.").arg(amount);
        power.detail = Text::tr("Measured difference %1 W. Repeats of the same value varied by up to %2 W.")
            .arg(delta, 0, 'f', 2).arg(measured.noise, 0, 'f', 2);
        if (measured.inconsistent) {
            const auto mean = [&](int i) { return blocks.at(i).mean; };
            power.level = diag::Level::Review;
            power.title = Text::tr("The two pairs disagree: B − A was %1 in the first and %2 in the second.").arg(signedWatts(measured.pairs[0]), signedWatts(measured.pairs[1]));
            if ((mean(0) < mean(1)) == (mean(1) < mean(2)) && (mean(1) < mean(2)) == (mean(2) < mean(3)))
                power.detail += QLatin1Char(' ') + Text::tr("The draw moved one way through all four steps. A steady drift, such as cooling down, looks like this without any effect of B.");
            power.action = Text::tr("Let the machine settle, keep the workload and screen brightness the same and run it again.");
        } else if (!measured.change) power.action = Text::tr("If you expect a small effect, close background programs and run it again.");
    }
    if (measured.change < 0) addErrorCost(a, b, out);
    out.findings.prepend(power);
    return out;
}

namespace {
constexpr int MaxRuns = 200;
QString runsPath() { return diagsrc::dataDir() + QStringLiteral("/testing-experiments.json"); }
}

/// The device a row ID names, without what changes over a restart: nvme0 and nvme1 can swap.
QString stableTarget(const QString &id, const QString &root) {
    const auto device = id.section(QLatin1Char('/'), 0, 0), setting = id.section(QLatin1Char('/'), 1);
    const auto address = device.startsWith(QLatin1String("nvme")) ? rd(root, QStringLiteral("/sys/class/nvme/%1/address").arg(device)) : device;
    const auto pci = QStringLiteral("/sys/bus/pci/devices/%1/").arg(address);
    return QStringLiteral("%1 %2:%3 %4").arg(address, rd(root, pci + QLatin1String("vendor")), rd(root, pci + QLatin1String("device")), setting);
}

QJsonObject abRecord(const AbRun &run, const QJsonObject &write, const QString &root) {
    const auto power = abPower(run);
    QJsonArray latencies;
    for (const auto &item : run.latencyA) {
        const auto a = item.toObject(), b = diskNamed(run.latencyB, a.value("name"));
        for (const auto &gap : latencyGaps) {
            const auto first = latency(a, gap), second = latency(b, gap);
            if (first.enough && second.enough)
                latencies << QJsonObject{{"disk", a.value("name")}, {"gap", gap}, {"a_us", first.median}, {"b_us", second.median},
                                         {"change", latencyChange(first, second)}};
        }
    }
    const auto profile = run.blocks.value(0).value(0).profile;
    const auto values = QJsonDocument(QJsonArray{write.value("expected"), write.value("values")}).toJson(QJsonDocument::Compact);
    return {{"key", QStringList{write.value("kind").toString(), stableTarget(write.value("id").toString(), root), QString::fromUtf8(values), profile}
                        .join(QLatin1Char('|'))},
            {"time", QDateTime::currentSecsSinceEpoch()}, {"setting", run.setting}, {"a", run.valueA}, {"b", run.valueB},
            {"enough", power.enough}, {"a_w", power.a}, {"b_w", power.b}, {"change", power.change}, {"inconsistent", power.inconsistent}, {"latency", latencies},
            {"profile", profile}, {"kernel", rd(root, QStringLiteral("/proc/sys/kernel/osrelease"))},
            {"bios", rd(root, QStringLiteral("/sys/class/dmi/id/bios_version"))},
            {"nvidia", rd(root, QStringLiteral("/sys/module/nvidia/version"))}};
}

QJsonArray savedRuns(bool *readable) {
    bool missing = false;
    const auto runs = diagsrc::loadJson(runsPath(), 1 << 20, &missing).value("runs");
    if (readable) *readable = missing || runs.isArray();
    return runs.toArray();
}

QString saveRun(const QJsonObject &record, QJsonArray &runs) {
    bool readable = false;
    runs = savedRuns(&readable);
    while (runs.size() >= MaxRuns) runs.removeFirst();
    runs.append(record);
    if (!readable) return Text::tr("The experiment journal is unreadable and was not overwritten: %1").arg(runsPath());
    return diagsrc::saveJson(runsPath(), {{"runs", runs}});
}

diag::Finding repeatFinding(const QJsonArray &runs, const QJsonObject &record) {
    int total = 0, less = 0, more = 0;
    double sum = 0;
    QMap<QString, int> timed, slower, sooner; // by pause
    QSet<QString> systems;
    for (const auto &item : runs) {
        const auto run = item.toObject();
        if (run.value("key") != record.value("key")) continue;
        systems << QStringList{run.value("kernel").toString(), run.value("bios").toString(), run.value("nvidia").toString()}.join(QLatin1Char('|'));
        QMap<QString, QSet<int>> changes;
        for (const auto &entry : run.value("latency").toArray())
            changes[entry.toObject().value("gap").toString()] << entry.toObject().value("change").toInt();
        for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
            ++timed[it.key()];
            slower[it.key()] += it.value().contains(1);
            sooner[it.key()] += it.value().contains(-1);
        }
        if (!run.value("enough").toBool()) continue;
        ++total;
        sum += run.value("b_w").toDouble() - run.value("a_w").toDouble();
        less += run.value("change").toInt() < 0;
        more += run.value("change").toInt() > 0;
    }
    diag::Finding out;
    QStringList detail{Text::tr("A %1 · B %2 · profile %3.").arg(record.value("a").toString(), record.value("b").toString(), shown(record.value("profile").toString()))};
    QString result;
    if (!total) {
        out.level = diag::Level::Unknown;
        result = Text::tr("no run had enough battery readings");
    } else {
        result = less && more ? Text::tr("repeats disagree, B used less power in %1 and more in %2 of %3 runs").arg(less).arg(more).arg(total)
            : less ? Text::tr("B used less power in %1 of %2 runs").arg(less).arg(total)
            : more ? Text::tr("B used more power in %1 of %2 runs").arg(more).arg(total)
                   : Text::tr("no clear difference in battery draw in %1 of %2 runs").arg(total).arg(total);
        detail << Text::tr("Average difference %1.").arg(signedWatts(sum / total));
    }
    for (const auto &gap : latencyGaps) {
        if (slower.value(gap)) detail << Text::tr("After a %1 pause a drive answered later with B in %2 of %3 runs.").arg(gapText(gap)).arg(slower[gap]).arg(timed[gap]);
        if (sooner.value(gap)) detail << Text::tr("After a %1 pause a drive answered sooner with B in %2 of %3 runs.").arg(gapText(gap)).arg(sooner[gap]).arg(timed[gap]);
    }
    if (systems.size() > 1) detail << Text::tr("The kernel, BIOS or NVIDIA driver changed between these runs.");
    out.title = QStringLiteral("%1: %2.").arg(record.value("setting").toString(), result);
    out.detail = detail.join(QLatin1Char(' '));
    const bool agree = less == total || more == total || (!less && !more);
    if (total < 3) out.action = Text::tr("Collect at least three runs. A real effect shows the same direction every time.");
    else if (!agree) out.action = Text::tr("Runs differ. Keep the workload and screen brightness the same and run it again.");
    return out;
}

diag::Report runJournal(const QJsonArray &runs, bool readable) {
    auto out = report(QStringLiteral("journal"), Text::tr("Experiment Journal"));
    if (!readable) {
        out.add(diag::Level::Unknown, Text::tr("The experiment journal could not be read."), runsPath());
        return out;
    }
    if (runs.isEmpty()) {
        out.add(diag::Level::Info, Text::tr("No A/B experiment has been saved yet."), {}, Text::tr("Run A/B in Edit settings. Each finished run is saved here."));
        return out;
    }
    diag::Table table;
    table.title = Text::tr("Saved A/B Experiments");
    table.headers = {Text::tr("Date"), Text::tr("Setting"), Text::tr("A"), Text::tr("B"), Text::tr("Battery A"), Text::tr("Battery B"), Text::tr("Difference"),
                     Text::tr("Drive latency"), Text::tr("Profile"), Text::tr("Kernel"), Text::tr("BIOS"), Text::tr("NVIDIA driver")};
    table.note = Text::tr("The newest %1 runs are kept on this computer.").arg(MaxRuns);
    QSet<QString> seen;
    for (qsizetype i = runs.size(); i-- > 0;) {
        const auto run = runs.at(i).toObject();
        if (const auto key = run.value("key").toString(); !seen.contains(key)) {
            seen << key;
            out.findings << repeatFinding(runs, run);
        }
        const bool enough = run.value("enough").toBool();
        const double a = run.value("a_w").toDouble(), b = run.value("b_w").toDouble();
        const auto entries = run.value("latency").toArray();
        QStringList changed;
        for (const auto &item : entries) {
            const auto entry = item.toObject();
            if (entry.value("change").toInt())
                changed << QStringLiteral("%1, %2: %3 → %4").arg(entry.value("disk").toString(), gapText(entry.value("gap").toString()),
                    duration(entry.value("a_us").toDouble()), duration(entry.value("b_us").toDouble()));
        }
        table.add({diagsrc::when(run.value("time").toInteger()), run.value("setting").toString(), run.value("a").toString(), run.value("b").toString(),
                   enough ? Text::tr("%1 W").arg(a, 0, 'f', 2) : Text::tr("Unknown"), enough ? Text::tr("%1 W").arg(b, 0, 'f', 2) : Text::tr("Unknown"),
                   !enough ? Text::tr("Unknown") : run.value("change").toInt() ? signedWatts(b - a)
                       : run.value("inconsistent").toBool() ? Text::tr("Inconsistent") : Text::tr("Not clear"),
                   entries.isEmpty() ? Text::tr("Not measured") : changed.isEmpty() ? Text::tr("Not clear") : changed.join(QStringLiteral("; ")),
                   shown(run.value("profile").toString()), shown(run.value("kernel").toString()), shown(run.value("bios").toString()),
                   run.value("nvidia").toString().isEmpty() ? Text::tr("Not loaded") : run.value("nvidia").toString()});
    }
    out.tables << table;
    return out;
}

}  // namespace healthtesting
