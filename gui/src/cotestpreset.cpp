#include "cotestpreset.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>

namespace cotest {

namespace {
constexpr int CYCLE = 60, SHORT_CYCLE = 24;  // the two cycle lengths of centurion-cpustress --load co
constexpr int MAX_CYCLES = 100;              // of one run
constexpr int LEAST_PER_CORE = 5;

bool knownLoad(const QString &load) {
    static const QSet<QString> all{"sse", "avx2", "avx512", "power", "co", "hop", "fftram", "transient", "mixed", "int", "fp", "cache", "mem"};
    return all.contains(load);
}
}

bool ownSchedule(const QString &load) { return load == QLatin1String("co") || load == QLatin1String("hop"); }

bool validName(const QString &name) {
    return !name.isEmpty() && name.size() <= 64 && name == name.trimmed()
        && std::none_of(name.begin(), name.end(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

bool Preset::valid() const {
    if (!validName(name) || rounds < 1 || rounds > MAX_ROUNDS || steps.isEmpty() || steps.size() > MAX_STEPS) return false;
    return std::all_of(steps.begin(), steps.end(), [](const Step &s) {
        return knownLoad(s.load) && s.minutes >= 1 && s.minutes <= MAX_STEP_MINUTES && (s.perCore || s.load != QLatin1String("hop"));
    });
}

QList<Run> runs(const Preset &preset, const QList<int> &cpus) {
    QList<Run> out;
    if (!preset.valid() || cpus.isEmpty()) return out;
    const int cores = int(cpus.size());
    QStringList names;
    for (int cpu : cpus) names << QString::number(cpu);
    const QStringList only{QStringLiteral("--cpus"), names.join(',')};
    int kernel = 0;  // each run of the CO cycle starts with another of its three kernels
    for (int round = 0; round < preset.rounds; ++round) {
        for (const Step &step : preset.steps) {
            const int total = step.minutes * 60;
            const QStringList head{step.perCore ? QStringLiteral("percore") : QStringLiteral("allcore"), QStringLiteral("--load"), step.load};
            if (step.load == QLatin1String("co")) {
                // Only whole cycles exist. Per core the short one comes closer to the chosen time.
                const int one = step.perCore ? SHORT_CYCLE : CYCLE, visit = step.perCore ? one * cores : one;
                for (int left = std::max(1, (total + visit / 2) / visit); left > 0; left -= MAX_CYCLES) {
                    const int cycles = std::min(left, MAX_CYCLES);
                    QStringList args = head + QStringList{QStringLiteral("--cycles"), QString::number(cycles), QStringLiteral("--kernel"), QString::number(kernel++ % 3)};
                    if (step.perCore) args += QStringList{QStringLiteral("--seconds"), QString::number(one)} + only;
                    out << Run{args, cycles * visit};
                }
                continue;
            }
            if (step.load == QLatin1String("hop") && cores < 2) continue;
            const bool each = step.perCore && step.load != QLatin1String("hop");
            const int length = each ? std::max(LEAST_PER_CORE, total / cores) : total;
            QStringList args = head + QStringList{QStringLiteral("--seconds"), QString::number(length)};
            if (step.transitions && !ownSchedule(step.load)) args << QStringLiteral("--transitions");
            if (step.perCore) args += only;
            out << Run{args, each ? length * cores : length};
        }
    }
    return out;
}

int seconds(const Preset &preset, int cores) {
    QList<int> cpus;
    for (int i = 0; i < cores; ++i) cpus << i;
    int sum = 0;
    for (const Run &run : runs(preset, cpus)) sum += run.seconds;
    return sum;
}

QString duration(int seconds) {
    const int minutes = (seconds + 59) / 60;
    return minutes < 60 ? QCoreApplication::translate("cotest", "%1 min").arg(minutes)
                        : QCoreApplication::translate("cotest", "%1 h %2 min").arg(minutes / 60).arg(minutes % 60);
}

QJsonObject toJson(const Preset &preset) {
    QJsonArray steps;
    for (const Step &s : preset.steps)
        steps << QJsonObject{{"load", s.load}, {"mode", s.perCore ? "percore" : "allcore"}, {"minutes", s.minutes}, {"transitions", s.transitions}};
    return {{"name", preset.name}, {"rounds", preset.rounds}, {"steps", steps}};
}

std::optional<Preset> fromJson(const QJsonObject &o) {
    Preset p;
    p.name = o.value("name").toString();
    p.rounds = o.value("rounds").toInt();
    const QJsonArray steps = o.value("steps").toArray();
    for (const QJsonValue &v : steps) {
        const QJsonObject s = v.toObject();
        const QString mode = s.value("mode").toString();
        if (mode != QLatin1String("percore") && mode != QLatin1String("allcore")) return std::nullopt;
        p.steps << Step{s.value("load").toString(), mode == QLatin1String("percore"), s.value("minutes").toInt(), s.value("transitions").toBool()};
    }
    if (!p.valid()) return std::nullopt;
    return p;
}

QString file() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/co-test-presets.json");
}

QList<Preset> load() {
    QFile f(file());
    QList<Preset> out;
    if (!f.open(QIODevice::ReadOnly) || f.size() > 256 * 1024) return out;
    const QJsonArray all = QJsonDocument::fromJson(f.readAll()).object().value("presets").toArray();
    QSet<QString> seen;
    for (const QJsonValue &v : all) {
        const auto p = fromJson(v.toObject());
        if (!p || seen.contains(p->name) || out.size() >= MAX_PRESETS) continue;
        seen.insert(p->name);
        out << *p;
    }
    return out;
}

std::optional<Preset> find(const QString &name) {
    if (!name.isEmpty())
        for (const Preset &p : load()) if (p.name == name) return p;
    return std::nullopt;
}

bool save(const QList<Preset> &presets) {
    QJsonArray all;
    for (const Preset &p : presets) all << toJson(p);
    QDir().mkpath(QFileInfo(file()).absolutePath());
    QSaveFile f(file());
    const QByteArray data = QJsonDocument(QJsonObject{{"version", 1}, {"presets", all}}).toJson();
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()) return false;
    Q_EMIT events().changed();
    return true;
}

QList<Step> starter() {
    return {{QStringLiteral("co"), true, 10, false}, {QStringLiteral("power"), false, 3, false}, {QStringLiteral("co"), false, 2, false},
            {QStringLiteral("hop"), true, 5, false}, {QStringLiteral("sse"), true, 8, true}, {QStringLiteral("power"), false, 2, false}};
}

Events &events() {
    static Events instance;
    return instance;
}

} // namespace cotest
