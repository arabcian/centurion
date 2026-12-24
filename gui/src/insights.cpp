#include "pageparts.h"
#include "insights.h"
#include "theme.h"
#include "glyphs.h"
#include "outputtables.h"
#include "runtimedeps.h"
#ifndef CENTURION_HELPER_DIR
#define CENTURION_HELPER_DIR "/usr/libexec/centurion"
#endif
#include "autotunereport.h"
#include "diagnostichistory.h"
#include "diagsources.h"
#include "flightrec.h"
#include "kernelwalltime.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QMap>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QPointer>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QThreadPool>
#include <QScrollArea>
#include <QSet>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <utility>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace {
struct Insights { Q_DECLARE_TR_FUNCTIONS(Insights) };

QByteArray readFile(const QString &path, qint64 max = 4 * 1024 * 1024) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > max) return {};
    return f.read(max);
}
QString human(const QJsonValue &v) {
    if (v.isNull() || v.isUndefined()) return Insights::tr("unknown");
    if (v.isString()) return v.toString();
    if (v.isBool()) return v.toBool() ? Insights::tr("yes") : Insights::tr("no");
    return QString::number(v.toDouble(), 'g', 8);
}
QString firstLine(const QString &p) { return QString::fromUtf8(readFile(p, 4096)).trimmed(); }
}

namespace insights {
void show(QWidget *parent, const QString &title, const QStringList &lines) {
    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("insightsTable"));
    dlg.setWindowTitle(title);
    dlg.resize(790, 570);
    auto *v = new QVBoxLayout(&dlg);
    auto *text = new outputtables::View;
    text->setText(lines.join(QLatin1Char('\n')));
    for (auto *raw : text->findChildren<QPlainTextEdit *>()) raw->setLineWrapMode(QPlainTextEdit::WidgetWidth);  // sentences
    v->addWidget(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    v->addWidget(buttons);
    dlg.exec();
}

QStringList confidence(const QJsonObject &report) {
    QStringList out{Insights::tr("CALIBRATION CONFIDENCE EXPLORER"),
        Insights::tr("Evidence is not a stability guarantee; estimates and measured samples are distinct."), QString()};
    struct Entry { QString key, source, detail, recommendation; double uncertainty = 0; bool unknown = false; };
    QList<Entry> entries;
    for (const auto &v : report.value("decisions").toArray()) {
        const QJsonObject d = v.toObject();
        Entry e;
        e.key = d.value("key").toString();
        if (e.key.isEmpty()) continue;
        e.source = autotunereport::badge(d.value("source").toString("unknown"));
        e.detail = autotunereport::confidence(d);
        const QJsonArray ci = d.value("in_context").toArray().size() == 2
            ? d.value("in_context").toArray() : d.value("alone").toArray();
        if (ci.size() == 2) e.uncertainty = std::abs(ci.at(1).toDouble());
        const QString source = d.value("source").toString();
        const bool noSamples = d.value("n").toDouble() <= 0;
        e.unknown = d.value("seen_unknown").toBool() || (d.value("seen").isBool() && !d.value("seen").toBool()) ||
                    (noSamples && (source == "estimate" || source == "joint" || source == "measured"));
        e.recommendation = e.unknown ? Insights::tr("PRIORITY: validate in this workload")
              : (ci.size() == 2 && e.uncertainty > std::abs(ci.at(0).toDouble())
                  ? Insights::tr("uncertainty overlaps zero: test before trusting ranking")
                  : Insights::tr("context-bound evidence; repeat after environment changes"));
        entries << e;
    }
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        if (a.unknown != b.unknown) return a.unknown;
        return a.uncertainty > b.uncertainty;
    });
    if (entries.isEmpty()) return out << Insights::tr("No structured 'decisions' in this report. Run a recent Autotune helper for evidence details.");
    const int unknown = std::count_if(entries.begin(), entries.end(), [](const Entry &e) { return e.unknown; });
    out << Insights::tr("%1 decisions · %2 insufficiently observed · ordered by evidence gap").arg(entries.size()).arg(unknown) << QString();
    for (const Entry &e : entries) {
        out << QStringLiteral("%1  [%2]  %3").arg(e.key, e.source, e.detail.isEmpty() ? Insights::tr("confidence not reported") : e.detail)
            << QStringLiteral("    %1").arg(e.recommendation);
    }
    const QJsonObject timings = report.value("timings_ms").toObject();
    if (report.value("explore_truncated").toBool() || report.value("explore_available").toBool())
        out << QString() << Insights::tr("Sensitivity exploration was skipped or truncated. Do not interpret missing alternatives as certainty.");
    if (!timings.isEmpty()) out << Insights::tr("Decision/model time (ms): %1 / %2").arg(human(timings.value("decision")), human(timings.value("model")));
    return out;
}

QStringList pareto(const QJsonArray &runs) {
    QStringList out{Insights::tr("FAN / TEMPERATURE PARETO LAB"),
        Insights::tr("Uses the existing CPU cooling load only; no gaming frametimes or acoustic dB are measured."),
        Insights::tr("Lower fan RPM and die temperature are better; higher sustained MHz is better."), QString()};
    struct Run { QString id, key; double rpm, temp, mhz, start; int secs; };
    QList<Run> usable;
    for (const QJsonValue &v : runs) {
        const auto o = v.toObject();
        if (o.value("noisy").toBool() || !o.value("fan_rpm").isDouble() ||
            !o.value("steady_temp").isDouble() || !o.value("mhz").isDouble()) continue;
        const double rpm = o.value("fan_rpm").toDouble(), temp = o.value("steady_temp").toDouble(), mhz = o.value("mhz").toDouble();
        const int secs = o.value("secs").toInt();
        if (!(rpm > 0 && temp > 0 && mhz > 0 && secs > 0) || !std::isfinite(rpm + temp + mhz)) continue;
        usable << Run{QDateTime::fromSecsSinceEpoch(qint64(o.value("t").toDouble())).toString("yyyy-MM-dd HH:mm"),
                     o.value("key").toString(), rpm, temp, mhz,
                     o.value("start_temp").isDouble() ? o.value("start_temp").toDouble() : std::nan(""), secs};
    }
    if (usable.size() < 2) return out << Insights::tr("Need at least two clean runs with fan, temperature, MHz and duration data. Run matching cooling tests first.");
    // No comparing tests with different platform profiles, firmware limits, test revision or duration.
    QMap<QString, QList<Run>> groups;
    for (const auto &r : usable) groups[r.key + ':' + QString::number(r.secs)].append(r);
    int groupsShown = 0;
    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        const auto &g = it.value();
        if (g.size() < 2) continue;
        double lowStart = std::numeric_limits<double>::infinity(), highStart = -std::numeric_limits<double>::infinity();
        // Only the runs actually compared below (a run dropped for missing data must not block the group).
        for (const Run &r : g) {
            if (std::isnan(r.start)) continue;
            lowStart = std::min(lowStart, r.start);
            highStart = std::max(highStart, r.start);
        }
        if (std::isfinite(highStart - lowStart) && highStart - lowStart > 3.0) {
            out << Insights::tr("Context %1: start temperatures differ by %2 °C; repeat runs after equal cooldown before comparing.")
                       .arg(it.key().left(15)).arg(highStart - lowStart, 0, 'f', 1);
            continue;
        }
        ++groupsShown;
        if (!std::isfinite(highStart - lowStart))
            out << Insights::tr("Starting temperatures missing: environmental comparability unverified.");
        out << Insights::tr("Context %1 · %2 matching %3-second runs").arg(it.key().left(15)).arg(g.size()).arg(g.first().secs);
        for (int i = 0; i < g.size(); ++i) {
            const auto &a = g.at(i);
            bool dominated = false;
            for (int j = 0; j < g.size(); ++j) {
                if (i == j) continue;
                const auto &b = g.at(j);
                if (b.rpm <= a.rpm && b.temp <= a.temp && b.mhz >= a.mhz &&
                    (b.rpm < a.rpm || b.temp < a.temp || b.mhz > a.mhz)) { dominated = true; break; }
            }
            out << Insights::tr("%1 · %2 rpm · %3 °C · %4 MHz · %5")
                       .arg(a.id).arg(a.rpm, 0, 'f', 0).arg(a.temp, 0, 'f', 1).arg(a.mhz, 0, 'f', 0)
                       .arg(dominated ? Insights::tr("dominated") : Insights::tr("PARETO FRONTIER"));
        }
        const auto silent = *std::min_element(g.begin(), g.end(), [](const Run &a, const Run &b) { return a.rpm < b.rpm; });
        const auto fast = *std::max_element(g.begin(), g.end(), [](const Run &a, const Run &b) { return a.mhz < b.mhz; });
        const auto cool = *std::min_element(g.begin(), g.end(), [](const Run &a, const Run &b) { return a.temp < b.temp; });
        out << Insights::tr("Lowest fan speed: %1 · Highest sustained clock: %2 · Coolest: %3")
                       .arg(silent.id, fast.id, cool.id) << QString();
    }
    if (!groupsShown) out << Insights::tr("No comparable runs: firmware context or test duration differs. Keep the same profile, limits, power source and duration.");
    out << Insights::tr("Important: RPM is not measured sound pressure. Different room conditions can invalidate comparisons.");
    return out;
}

namespace {
QString needName(runtimedeps::Need need) {
    switch (need) {
    case runtimedeps::Need::Required: return Insights::tr("Required");
    case runtimedeps::Need::Recommended: return Insights::tr("Recommended");
    case runtimedeps::Need::Optional: break;
    }
    return Insights::tr("Optional");
}
// What a dependency's row says, and the picture that says it.
std::pair<QString, QString> dependencyState(const runtimedeps::Dependency &d) {
    if (d.installed()) return {Insights::tr("Installed"), QStringLiteral("ok")};
    if (!d.relevant) return {Insights::tr("Not needed here"), QStringLiteral("off")};
    if (d.need == runtimedeps::Need::Optional) return {Insights::tr("Not installed"), QStringLiteral("off")};
    return {Insights::tr("Not found"), d.need == runtimedeps::Need::Required ? QStringLiteral("missing") : QStringLiteral("notice")};
}
// Installed ones, of those that this computer has a use for.
std::pair<int, int> dependencyCount(const QList<runtimedeps::Dependency> &all, runtimedeps::Need need) {
    std::pair<int, int> n{0, 0};
    for (const auto &d : all)
        if (d.need == need && (d.installed() || d.relevant)) { n.first += d.installed(); ++n.second; }
    return n;
}
QStringList dependencyLines(const QList<runtimedeps::Dependency> &all) {
    QStringList o;
    for (const auto need : {runtimedeps::Need::Required, runtimedeps::Need::Recommended, runtimedeps::Need::Optional}) {
        const auto [there, of] = dependencyCount(all, need);
        o << QStringLiteral("%1 · %2/%3").arg(needName(need)).arg(there).arg(of);
        for (const auto &d : all) {
            if (d.need != need) continue;
            o << QStringLiteral("[%1] %2").arg(dependencyState(d).first, d.name);
            if (d.installed()) o << QStringLiteral("    ") + d.found;
            o << QStringLiteral("    ") + Insights::tr("Used for: %1").arg(d.purpose);
        }
    }
    return o;
}
// The groups below the features, in the same table: component, state, where it is, what it is for.
void addDependencyRows(outputtables::Table &t, const QList<runtimedeps::Dependency> &all) {
    for (const auto need : {runtimedeps::Need::Required, runtimedeps::Need::Recommended, runtimedeps::Need::Optional}) {
        const auto [there, of] = dependencyCount(all, need);
        const int group = int(t.rows.size());
        t.rows.append({{QStringLiteral("%1: %2 · %3/%4").arg(Insights::tr("Runtime dependencies"), needName(need)).arg(there).arg(of)}, -1, true, {QStringLiteral("plug")}});
        for (const bool installed : {true, false})  // what is there first
            for (const auto &d : all) {
                if (d.need != need || d.installed() != installed) continue;
                const auto [state, glyph] = dependencyState(d);
                t.rows.append({{d.name, state, installed ? d.found : QStringLiteral("—"), d.purpose}, group, false, {d.glyph, glyph}});
            }
    }
}
}  // namespace

QStringList capabilities() {
    QStringList o{Insights::tr("CAPABILITY DOCTOR · READ ONLY"),
        Insights::tr("This probes sysfs, procfs and installed executables. No device is woken or written."), QString()};
    auto report = [&](const QString &name, bool ok, const QString &reason, const QString &fix) {
        o << QStringLiteral("[%1] %2").arg(ok ? Insights::tr("available") : Insights::tr("missing"), name);
        o << QStringLiteral("    %1").arg(reason);
        if (!ok) o << Insights::tr("    Check: %1").arg(fix);
    };
    // ryzen-co-helper uses the ryzen_smu driver when it is loaded, else the raw SMN mailbox through the
    // host bridge's PCI config space (centurion_helpers::smu): the module is optional.
    const bool smuDriver = QDir("/sys/kernel/ryzen_smu_drv").exists();
    const bool amd = readFile("/proc/cpuinfo", 1 << 20).contains("AuthenticAMD");
    report(Insights::tr("Ryzen CO (SMU)"), amd && (smuDriver || QFile::exists("/sys/bus/pci/devices/0000:00:00.0/config")),
           smuDriver ? Insights::tr("ryzen_smu driver") : Insights::tr("raw SMN mailbox via /sys/bus/pci/devices/0000:00:00.0/config (no ryzen_smu module)"),
           Insights::tr("AMD CPU of a supported family, kernel lockdown off; Ryzen Curve → probe shows the exact reason"));
    report(Insights::tr("CPU temperature sensors"), QDir("/sys/class/hwmon").exists(),
           QStringLiteral("/sys/class/hwmon"), Insights::tr("k10temp, zenpower or coretemp driver and hwmon support"));
    report(Insights::tr("Firmware attributes"), QDir("/sys/class/firmware-attributes").exists(),
           QStringLiteral("/sys/class/firmware-attributes"), Insights::tr("vendor WMI kernel driver, supported BIOS"));
    report(Insights::tr("NVIDIA kernel interface"), QDir("/proc/driver/nvidia").exists(),
           QStringLiteral("/proc/driver/nvidia"), Insights::tr("nvidia kernel modules and driver build compatibility"));
    report(Insights::tr("NVIDIA dGPU initialized"), !QDir("/proc/driver/nvidia/gpus").entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(),
           QStringLiteral("/proc/driver/nvidia/gpus (directory only; no NVML call)"),
           Insights::tr("dGPU power state, driver initialization and MUX; intentionally do not wake sleeping GPU"));
    report(Insights::tr("CPU frequency controls"), QFile::exists("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor"),
           Insights::tr("cpufreq policy0"), Insights::tr("cpufreq scaling driver and kernel configuration"));
    // Counters exist only where the kernel enabled AER for a device: look for one counter file, not just PCI sysfs.
    const bool aer = [] {
        const QDir pci(QStringLiteral("/sys/bus/pci/devices"));
        for (const QString &dev : pci.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System))
            if (QFile::exists(pci.filePath(dev) + QStringLiteral("/aer_dev_correctable"))) return true;
        return false;
    }();
    report(Insights::tr("PCIe AER counters"), aer,
           Insights::tr("PCI sysfs (aer_dev_correctable)"), Insights::tr("CONFIG_PCIEAER and device support; errors may still require kernel log access"));
    report(Insights::tr("Flight recorder"), QFile::exists("/var/lib/centurion/flight.ring"),
           QStringLiteral("/var/lib/centurion/flight.ring"), Insights::tr("enable the centurion boot service and check state-directory permissions"));
    for (const QString &program : {QStringLiteral("centurion-cpustress"), QStringLiteral("centurion-cooltest"), QStringLiteral("ryzen-co-helper")}) {
        const QString p = program == "ryzen-co-helper"
                ? QStringLiteral(CENTURION_HELPER_DIR "/") + program
                : QStandardPaths::findExecutable(program);
        report(program, QFileInfo::exists(p) && QFileInfo(p).isExecutable(), p,
               Insights::tr("install Centurion's compiled helper binaries with matching version"));
    }
    o << QString() << Insights::tr("RUNTIME DEPENDENCIES") << dependencyLines(runtimedeps::scan());
    o << QString() << Insights::tr("A missing interface is not proof the hardware lacks that capability. Some files are only visible after driver load, and installed helpers may use a custom prefix.");
    return o;
}

void showIncident(QWidget *parent, const QString &title, const QJsonObject &event) {
    // B6: the journal, flight ring and saved-log reads run on a worker. Only the newest request is shown:
    // a slow earlier one that finishes later is dropped instead of covering the event asked for last.
    static std::atomic<quint64> generation{0};
    const quint64 mine = ++generation;
    QPointer<QWidget> owner(parent);
    QThreadPool::globalInstance()->start([owner, title, event, mine] {
        const QStringList lines = incident(event, event.value(QStringLiteral("boot_id")).toString());
        QMetaObject::invokeMethod(QCoreApplication::instance(), [owner, title, lines, mine] {
            if (owner && generation.load() == mine) show(owner, title, lines);
        }, Qt::QueuedConnection);
    });
}

namespace {
// How many of a kind are there: picture, name, count and a bar.
class CountTile final : public QFrame {
public:
    CountTile(const char *glyph, const QString &name) : value_(new QLabel), bar_(new QProgressBar) {
        setProperty("card", true);
        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
        row->setSpacing(theme::GAP_S);
        row->addWidget(new glyphs::Tile(QString::fromLatin1(glyph)));
        auto *column = new QVBoxLayout;
        column->setSpacing(theme::GAP_XS);
        auto *line = new QHBoxLayout;
        auto *caption = new QLabel(name);
        caption->setProperty("tone", "dim");
        value_->setProperty("role", "rowValue");
        line->addWidget(caption, 1);
        line->addWidget(value_);
        column->addLayout(line);
        bar_->setObjectName(QStringLiteral("meterBar"));
        bar_->setTextVisible(false);
        bar_->setAccessibleName(name);
        column->addWidget(bar_);
        row->addLayout(column, 1);
    }
    void set(std::pair<int, int> n) {
        value_->setText(QStringLiteral("%1 / %2").arg(n.first).arg(n.second));
        bar_->setRange(0, std::max(1, n.second));
        bar_->setValue(n.first);
    }
private:
    QLabel *value_;
    QProgressBar *bar_;
};
}  // namespace

QWidget *capabilityPage(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *v = new QVBoxLayout(page);
    auto *intro = new QLabel(QObject::tr("Read-only diagnosis of why hardware controls may be unavailable. No root prompts or GPU wake-up."));
    intro->setWordWrap(true);
    auto *refresh = new QPushButton(QObject::tr("Scan capabilities"));
    glyphs::button(refresh, "sync");
    auto *view = new outputtables::View;
    if (!theme::experimentalEnabled()) {
        v->addWidget(intro);
        v->addWidget(view, 1);
        v->addWidget(refresh);
        const auto scan = [view] { view->setTables({}, capabilities().join(QLatin1Char('\n'))); };
        QObject::connect(refresh, &QPushButton::clicked, page, scan);
        scan();
        return page;
    }
    v->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
    v->setSpacing(theme::GAP_S);
    refresh->setToolTip(intro->text());  // the line above the page says what it answers
    delete intro;
    auto *counts = new QHBoxLayout;
    counts->setSpacing(theme::GAP_S);
    using runtimedeps::Need;
    const std::array tiles{new CountTile("checklist", Insights::tr("Features available")), new CountTile("shield", needName(Need::Required)),
                           new CountTile("star", needName(Need::Recommended)), new CountTile("plug", needName(Need::Optional))};
    counts->addWidget(new pageparts::FoldRow({tiles[0], tiles[1], tiles[2], tiles[3]}, theme::GAP_S));
    v->addLayout(counts);
    v->addWidget(view, 1);
    auto *note = new QLabel;
    note->setWordWrap(true);
    note->setProperty("role", "muted");
    auto *foot = new QHBoxLayout;
    foot->addWidget(note, 1);
    v->addLayout(foot);
    pageparts::centred({note});
    pageparts::finish(v, new pageparts::ActionBar(nullptr, pageparts::primary(refresh), nullptr));
    const auto scan = [view, note, tiles] {
        // "[state] feature", then its source and, where it is missing, what to check; the dependencies follow.
        const QStringList lines = capabilities();
        const QStringList own = lines.mid(0, lines.indexOf(Insights::tr("RUNTIME DEPENDENCIES")));
        // In the order capabilities() reports them.
        static constexpr const char *pictures[] = {"cores", "temp", "limit", "card", "power", "clock", "link", "history", "load", "fan", "wrench"};
        outputtables::Table t{Insights::tr("Features"), {QStringLiteral("Feature"), QStringLiteral("State"), QStringLiteral("Source"), QStringLiteral("Used for / what to check")}, {}};
        t.rows.append({{}, -1, true, {QStringLiteral("checklist")}});  // its count is known below
        int available = 0;
        for (const QString &line : own) {
            if (line.startsWith(QLatin1Char('['))) {
                const QString state = line.section(QLatin1Char(']'), 0, 0).mid(1);
                const bool ok = state == Insights::tr("available");
                available += ok;
                t.rows.append({{line.section(QStringLiteral("] "), 1), state}, 0, false,
                               {QString::fromLatin1(pictures[std::min<qsizetype>(t.rows.size() - 1, std::size(pictures) - 1)]),
                                ok ? QStringLiteral("ok") : QStringLiteral("missing")}});
            } else if (line.startsWith(QLatin1String("    ")) && t.rows.size() > 1) {
                t.rows.last().cells << (t.rows.last().cells.size() == 3 ? line.section(QStringLiteral(": "), 1) : line.trimmed());
            }
        }
        const int features = int(t.rows.size()) - 1;
        t.rows.first().cells = {QStringLiteral("%1 · %2/%3").arg(Insights::tr("Features")).arg(available).arg(features)};
        const auto all = runtimedeps::scan();
        addDependencyRows(t, all);
        t.fill = true;
        view->setTables({t}, lines.join(QLatin1Char('\n')));
        tiles[0]->set({available, features});
        tiles[1]->set(dependencyCount(all, Need::Required));
        tiles[2]->set(dependencyCount(all, Need::Recommended));
        tiles[3]->set(dependencyCount(all, Need::Optional));
        note->setText(lines.last());
    };
    QObject::connect(refresh, &QPushButton::clicked, page, scan);
    scan();
    return page;
}

QStringList incident(const QJsonObject &event, const QString &bootId) {
    QStringList out{Insights::tr("HARDWARE INCIDENT TIMELINE"),
        Insights::tr("Time proximity suggests correlation, never establishes root cause."), QString()};
    const QString b = bootId.trimmed().toLower();
    const auto canonicalBoot = [](const QString &id) {
        return QString::fromStdString(diagnostichistory::fullBoot(id.toStdString()));
    };
    const auto identity = canonicalBoot(b);
    const QString kind = event.value("kind").toString();
    const QString title = event.value("title").toString();
    const qint64 ts = event.value("ts_us").toInteger(-1);
    out << Insights::tr("Event: %1 · %2 · boot %3").arg(kind, title, b.left(8));
    const auto validTime = [](double seconds) -> qint64 {
        // Limit to a representable, plausible calendar range; malformed JSON is unknown.
        return std::isfinite(seconds) && seconds > 0 && seconds < 253402300800.0 ? qint64(seconds) : 0;
    };
    qint64 when = validTime(event.value("wall_ms").toDouble() / 1000);
    struct Entry { qint64 time; QString source, detail; };
    QList<Entry> timeline;
    auto append = [&](qint64 time, const QString &source, const QString &detail) { if(time > 0) timeline.append({time,source,detail}); };
    constexpr qsizetype maxSceneEntries = 50;
    constexpr qsizetype maxHealthEntries = 12;
    const QString curBoot = canonicalBoot(firstLine("/proc/sys/kernel/random/boot_id"));
    const bool currentBoot = !identity.isEmpty() && identity == curBoot;
    if (!when && currentBoot) {
        if (const auto clock = kernelwalltime::Anchor::capture())
            when = clock->toWallMs(ts) / 1000;
    }
    if (when) { out << Insights::tr("Event wall time: %1").arg(QDateTime::fromSecsSinceEpoch(when).toString(Qt::ISODate)); append(when, Insights::tr("SELECTED EVENT"), kind + QStringLiteral(" · ") + title); }
    if (!when && !currentBoot) out << Insights::tr("Historical event: wall clock timestamp missing; temporal correlation unavailable.");
    if (!b.isEmpty() && b.size() < 32)
        out << Insights::tr("Archived log retained only a boot-ID prefix. Full-boot flight/curve/scene attribution is deliberately unavailable.");
    if (currentBoot) {
        out << Insights::tr("Current kernel: %1").arg(firstLine("/proc/sys/kernel/osrelease"));
        out << Insights::tr("Current BIOS: %1 · NVIDIA driver: %2")
                   .arg(firstLine("/sys/class/dmi/id/bios_version"), firstLine("/proc/driver/nvidia/version").section('\n', 0, 0));
        out << Insights::tr("Version data is current; it is not a historical version snapshot.");
    }
    if (b.isEmpty()) out << Insights::tr("Boot ID absent: refusing to attribute samples across boots.");
    // Journal is bounded and read-only. Only matching boot records are correlated.
    const QStringList journals = QString::fromUtf8(readFile("/var/lib/centurion/oc-journal.jsonl", 512 * 1024)).split('\n');
    for (const QString &line : journals) {
        const QJsonObject j = QJsonDocument::fromJson(line.toUtf8()).object();
        if (identity.isEmpty() || canonicalBoot(j.value("boot").toString()) != identity) continue;
        const qint64 t = validTime(j.value("t").toDouble());
        if (when && t && t <= when && when - t <= 7200)
            append(t, Insights::tr("CURVE"), QStringLiteral("%1 = %2").arg(j.value("kind").toString(), j.value("state").toString()));
    }
    const QString ring = currentBoot ? QStringLiteral("/var/lib/centurion/flight.ring") : QStringLiteral("/var/lib/centurion/flight-prev.ring");
    const auto bytes = diagsrc::readRecord(ring, flightrec::RING_BYTES).value_or(QByteArray{});
    QList<QJsonObject> samples;
    const auto flight = flightrec::parseRing(bytes);
    if (identity.isEmpty() || flight.value("boot").toString() != identity) {
        out << Insights::tr("No matching flight ring for this boot; no cross-boot sample mixing.");
    } else if (!when) {
        out << Insights::tr("Event time unavailable; flight samples cannot be aligned.");
    } else {
        for (const auto &sample : flight.value("samples").toArray())
            samples.append(sample.toObject());
        std::sort(samples.begin(), samples.end(), [](const QJsonObject &a, const QJsonObject &b) { return a.value("t").toDouble() < b.value("t").toDouble(); });
        int count = 0;
        for (const auto &s : samples) {
            const qint64 t = validTime(s.value("t").toDouble());
            if (!t || std::abs(t - when) > 180 || (count++ >= 100)) continue;
            append(t, Insights::tr("SENSOR"), Insights::tr("CPU %1°C · GPU %2°C · CPU %3 MHz · %4 W · load %5 · dGPU %6")
                  .arg(human(s.value("cpu_c")), human(s.value("gpu_c")), human(s.value("mhz")),
                                     human(s.value("pkg_w")), human(s.value("load")), human(s.value("dgpu"))));
        }
        if (!count) out << Insights::tr("No sensor samples within ±180 seconds of the fault (sampling interval may be too long).");
    }
    // Keep only the entries the timeline can show. Inserting after equally
    // distant entries preserves file order at the cutoff.
    const auto retainNearest = [when](QList<Entry> &entries, qsizetype limit, qint64 time,
                                      const QString &source, const auto &describe) {
        const auto distance = std::abs(time - when);
        if (entries.size() == limit && distance >= std::abs(entries.constLast().time - when)) return;
        const auto position = std::upper_bound(entries.cbegin(), entries.cend(), distance,
            [when](qint64 value, const Entry &entry) { return value < std::abs(entry.time - when); });
        const auto index = position - entries.cbegin();
        if (entries.size() == limit) entries.removeLast();
        entries.insert(index, Entry{time, source, describe()});
    };
    // Transactions are recorded with boot IDs. Do not infer causality from a neighboring action.
    if (when && !identity.isEmpty()) {
        QList<Entry> transactions;
        transactions.reserve(maxSceneEntries);
        diagsrc::scanSavedLog(diagsrc::SavedLog::SceneTransactions, 768 * 1024, [&](const QString &line, bool) {
            const auto rec = QJsonDocument::fromJson(line.toUtf8()).object();
            const qint64 t = validTime(rec.value("t").toDouble());
            if (!t || !rec.value("scene").isString()) return false;
            if (canonicalBoot(rec.value("boot").toString()) != identity || std::abs(t - when) > 1800) return true;
            retainNearest(transactions, maxSceneEntries, t, Insights::tr("SCENE"), [&] {
                const auto outcome = rec.value("outcome").isString() ? rec.value("outcome").toString()
                    : rec.value("ok").isBool() ? (rec.value("ok").toBool() ? Insights::tr("legacy helper success, unverified")
                                                                         : Insights::tr("failure / rollback")) : Insights::tr("unknown");
                return QStringLiteral("%1 · %2").arg(rec.value("scene").toString(), outcome);
            });
            return true;
        });
        timeline.append(transactions);
    }
    if (when && !identity.isEmpty()) {
        QList<Entry> healthEvents;
        healthEvents.reserve(maxHealthEntries);
        QSet<quint64> seen;
        const auto selected = event.value("seq").toInteger(-1);
        diagsrc::scanSavedLog(diagsrc::SavedLog::Health, 8 * 1024 * 1024, [&](const QString &line, bool) {
            const auto record = diagsrc::parseLine(line);
            if (!record || record->kind.isEmpty()) return false;
            if (record->boot != identity || (selected >= 0 && record->seq == quint64(selected))) return true;
            const auto timestamp = QDateTime::fromString(record->time, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            if (!timestamp.isValid()) return false;
            const auto t = timestamp.toSecsSinceEpoch();
            if (std::abs(t - when) <= 300 && !seen.contains(record->seq)) {
                seen.insert(record->seq);
                retainNearest(healthEvents, maxHealthEntries, t, Insights::tr("HEALTH"), [&] {
                    return QStringLiteral("%1 · %2").arg(record->title, record->text.left(180));
                });
            }
            return true;
        });
        timeline.append(healthEvents);
    }
    std::stable_sort(timeline.begin(), timeline.end(), [](const Entry &a,const Entry &b){return a.time<b.time;});
    if (!timeline.isEmpty()) out << QString() << Insights::tr("CHRONOLOGICAL RECORDS (source / offset from selected event)");
    for (const auto &entry : timeline) out << QStringLiteral("%1 [%2 s] %3: %4")
        .arg(QDateTime::fromSecsSinceEpoch(entry.time).toString(Qt::ISODate)).arg(entry.time-when).arg(entry.source,entry.detail);
    out << QString() << Insights::tr("Missing data means unknown, not normal. Incident history is local and no information is uploaded.");
    return out;
}
} // namespace insights
