// Live Health Center runner (not part of the default build; see run_health_live.py).
//
// Runs the selected Health → Investigations reports one at a time through the normal path
// (healthcenter::sourcesFromSystem(code, {}) then healthcenter::report(code, sources)) and samples every
// NVIDIA display-class PCI function's power/runtime_status and power/runtime_active_time before, during and
// after each report. The sampler only reads those two files. A run counts as a sleeping-dGPU test only when
// every NVIDIA GPU was "suspended" when it started; after a wake the report is repeated once the GPU has gone
// back to sleep by itself.
//
//   health-live --list
//   health-live [--codes HC01,HC30] [--interval-ms 20] [--settle-s 120] [--retries 1] [--out file.jsonl]
//   health-live --report-json HC34      the report's findings and tables as JSON (for HC30 / HC34 comparisons)
//   health-live --audio-sample          one sampleAudioErrors() pass, as the five-minute samplers do
#include "diagsources.h"
#include "healthcenter.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>

#include <atomic>
#include <chrono>
#include <fcntl.h>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace {

qint64 wallMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
qint64 monoUs() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Gpu { QString bdf; int status = -1, active = -1; };

QString readFd(int fd) {
    char buf[64];
    const ssize_t n = fd < 0 ? -1 : ::pread(fd, buf, sizeof buf - 1, 0);
    return n > 0 ? QString::fromLatin1(buf, int(n)).trimmed() : QString();
}

QList<Gpu> nvidiaGpus() {
    QList<Gpu> out;
    const QString base = QStringLiteral("/sys/bus/pci/devices/");
    for (const QString &d : QDir(base).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile v(base + d + QStringLiteral("/vendor")), c(base + d + QStringLiteral("/class"));
        if (!v.open(QIODevice::ReadOnly) || !c.open(QIODevice::ReadOnly)) continue;
        if (v.readAll().trimmed() != "0x10de" || !c.readAll().trimmed().startsWith("0x03")) continue;
        Gpu g;
        g.bdf = d;
        g.status = ::open(QFile::encodeName(base + d + QStringLiteral("/power/runtime_status")).constData(), O_RDONLY | O_CLOEXEC);
        g.active = ::open(QFile::encodeName(base + d + QStringLiteral("/power/runtime_active_time")).constData(), O_RDONLY | O_CLOEXEC);
        out << g;
    }
    return out;
}

enum Phase { Before, Collect, Build, After };
const char *phaseName(int p) { return p == Before ? "before" : p == Collect ? "collect" : p == Build ? "report" : "after"; }

/// Samples the GPUs every `intervalMs` until stopped. Keeps the first and last sample and every change.
struct Sampler {
    QList<Gpu> gpus;
    int intervalMs = 20;
    std::atomic<int> phase{Before};
    std::atomic<bool> stop{false};
    std::mutex lock;
    QJsonArray samples;
    QHash<QString, QString> last;
    QHash<QString, qint64> firstActive, lastActive;
    QJsonObject wake;  // first non-"suspended" sample
    int count = 0;
    std::thread thread;

    void take(bool force) {
        for (const Gpu &g : gpus) {
            const QString status = readFd(g.status), active = readFd(g.active);
            const qint64 t = wallMs(), mono = monoUs();
            std::lock_guard<std::mutex> guard(lock);
            ++count;
            bool ok = false;
            const qint64 a = active.toLongLong(&ok);
            if (ok) { if (!firstActive.contains(g.bdf)) firstActive[g.bdf] = a; lastActive[g.bdf] = a; }
            if (status != QLatin1String("suspended") && wake.isEmpty())
                wake = QJsonObject{{"t_ms", t}, {"mono_us", mono}, {"bdf", g.bdf}, {"status", status}, {"phase", phaseName(phase)}};
            if (force || last.value(g.bdf) != status) {
                samples.append(QJsonObject{{"t_ms", t}, {"mono_us", mono}, {"bdf", g.bdf}, {"status", status},
                                           {"active_ms", ok ? QJsonValue(a) : QJsonValue()}, {"phase", phaseName(phase)}});
                last[g.bdf] = status;
            }
        }
    }
    void start() {
        take(true);
        thread = std::thread([this] {
            while (!stop) {
                std::this_thread::sleep_for(std::chrono::milliseconds(intervalMs));
                take(false);
            }
        });
    }
    void finish() {
        stop = true;
        thread.join();
        take(true);
    }
};

bool allSuspended(const QList<Gpu> &gpus) {
    for (const Gpu &g : gpus) if (readFd(g.status) != QLatin1String("suspended")) return false;
    return !gpus.isEmpty();
}

/// Waits (polling only the status files) until every GPU is suspended; false after `seconds`.
bool settle(const QList<Gpu> &gpus, int seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!allSuspended(gpus)) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return true;
}

QJsonObject runOnce(const QString &code, const QList<Gpu> &gpus, int intervalMs, int attempt) {
    Sampler s;
    s.gpus = gpus;
    s.intervalMs = intervalMs;
    const bool asleep = allSuspended(gpus);
    s.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const qint64 t0 = monoUs();
    s.phase = Collect;
    const healthcenter::Sources src = healthcenter::sourcesFromSystem(code, {});
    const qint64 t1 = monoUs();
    s.phase = Build;
    const diag::Report r = healthcenter::report(code, src);
    const qint64 t2 = monoUs();
    s.phase = After;
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    s.finish();
    // A wake shorter than the sampling interval still advances runtime_active_time.
    QJsonObject delta;
    bool brief = false;
    for (auto it = s.lastActive.cbegin(); it != s.lastActive.cend(); ++it) {
        const qint64 d = it.value() - s.firstActive.value(it.key());
        delta.insert(it.key(), d);
        brief = brief || d > 0;
    }
    QJsonArray commands;
    for (auto it = src.commands.cbegin(); it != src.commands.cend(); ++it) commands.append(it.key());
    return QJsonObject{
        {"code", code}, {"attempt", attempt}, {"counted", asleep}, {"gpus", int(gpus.size())},
        {"collect_from_us", t0}, {"collect_to_us", t1}, {"report_to_us", t2},
        {"collect_ms", (t1 - t0) / 1000.0}, {"report_ms", (t2 - t1) / 1000.0},
        {"result", !r.code.isEmpty() && (!r.findings.isEmpty() || !r.tables.isEmpty() || !r.limits.isEmpty())},
        {"findings", int(r.findings.size())}, {"tables", int(r.tables.size())}, {"commands", commands},
        {"samples_taken", s.count}, {"transitions", s.samples}, {"active_time_delta_ms", delta},
        {"woke", !s.wake.isEmpty() || brief}, {"wake", s.wake}};
}

QJsonObject reportJson(const diag::Report &r) {
    QJsonArray findings, tables;
    for (const auto &f : r.findings) findings.append(QJsonObject{{"level", diag::levelName(f.level)}, {"title", f.title}, {"detail", f.detail}});
    for (const auto &t : r.tables) {
        QJsonArray rows;
        for (const auto &row : t.rows) rows.append(QJsonArray::fromStringList(row));
        tables.append(QJsonObject{{"title", t.title}, {"headers", QJsonArray::fromStringList(t.headers)}, {"rows", rows}});
    }
    return QJsonObject{{"code", r.code}, {"findings", findings}, {"tables", tables}, {"limits", QJsonArray::fromStringList(r.limits)}};
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments().mid(1);
    const auto value = [&args](const QString &name, const QString &fallback) {
        const auto i = args.indexOf(name);
        return i >= 0 && i + 1 < args.size() ? args.at(i + 1) : fallback;
    };
    QTextStream out(stdout);
    if (args.contains(QStringLiteral("--list"))) {
        for (const auto &f : healthcenter::features())
            out << f.code << '\t' << healthcenter::sectionName(f.section) << '\t' << f.name << '\n';
        return 0;
    }
    if (args.contains(QStringLiteral("--audio-sample"))) {
        healthcenter::sampleAudioErrors(diagsrc::bootId(), QDateTime::currentSecsSinceEpoch());
        out << QJsonDocument(healthcenter::loadStore(QStringLiteral("audio-errors"))).toJson(QJsonDocument::Compact) << '\n';
        return 0;
    }
    if (args.contains(QStringLiteral("--report-json"))) {
        const QString code = value(QStringLiteral("--report-json"), {});
        const auto src = healthcenter::sourcesFromSystem(code, {});
        QJsonObject o = reportJson(healthcenter::report(code, src));
        QJsonObject commands;
        for (auto it = src.commands.cbegin(); it != src.commands.cend(); ++it) commands.insert(it.key(), it.value());
        o.insert(QStringLiteral("commands"), commands);
        out << QJsonDocument(o).toJson(QJsonDocument::Compact) << '\n';
        return 0;
    }
    QStringList codes = value(QStringLiteral("--codes"), {}).split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (codes.isEmpty()) for (const auto &f : healthcenter::features()) codes << QLatin1String(f.code);
    for (const auto &c : codes) if (!healthcenter::isFeature(c)) { out << "unknown report " << c << '\n'; return 2; }
    const int interval = std::max(5, value(QStringLiteral("--interval-ms"), QStringLiteral("20")).toInt());
    const int settleS = value(QStringLiteral("--settle-s"), QStringLiteral("120")).toInt();
    const int retries = value(QStringLiteral("--retries"), QStringLiteral("1")).toInt();
    QFile file;
    const QString path = value(QStringLiteral("--out"), {});
    if (!path.isEmpty()) { file.setFileName(path); if (!file.open(QIODevice::Append | QIODevice::Text)) return 1; }
    QTextStream sink(path.isEmpty() ? static_cast<QIODevice *>(nullptr) : &file);
    const auto write = [&](const QJsonObject &o) {
        const QByteArray line = QJsonDocument(o).toJson(QJsonDocument::Compact);
        out << line << '\n';
        out.flush();
        if (!path.isEmpty()) { sink << line << '\n'; sink.flush(); }
    };
    const QList<Gpu> gpus = nvidiaGpus();
    if (gpus.isEmpty()) write(QJsonObject{{"note", "no NVIDIA display-class PCI function: runs are not sleeping-dGPU tests"}});
    for (const QString &code : codes) {
        for (int attempt = 0; attempt <= retries; ++attempt) {
            // Natural suspend only: nothing here asks the GPU to sleep.
            const bool settled = gpus.isEmpty() || settle(gpus, settleS);
            QJsonObject run = runOnce(code, gpus, interval, attempt);
            run.insert(QStringLiteral("settled"), settled);
            write(run);
            if (!run.value(QStringLiteral("woke")).toBool() || !run.value(QStringLiteral("counted")).toBool()) break;
        }
    }
    for (const Gpu &g : gpus) { if (g.status >= 0) ::close(g.status); if (g.active >= 0) ::close(g.active); }
    return 0;
}
