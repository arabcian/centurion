#include "cpustress.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <optional>

namespace cpustress {

PresetApply presetApply(const QJsonObject &reply) {
    if (reply.value(QStringLiteral("applied")).toBool())
        return reply.value(QStringLiteral("ok")).toBool() ? PresetApply::Applied : PresetApply::Partial;
    if (reply.value(QStringLiteral("ok")).toBool()) return PresetApply::Shared;
    // The game-mode helper only returns a results array after opening a session.
    if (reply.value(QStringLiteral("results")).isArray()) return PresetApply::Partial;
    return PresetApply::Rejected;
}

QString modeName(Mode m) { return m == Mode::PerCore ? QStringLiteral("percore") : QStringLiteral("allcore"); }

static QList<int> ints(const QJsonValue &v) {
    QList<int> out;
    for (const QJsonValue &x : v.toArray()) out.append(x.toInt());
    return out;
}

Info parseInfo(const QByteArray &infoJson) {
    const QJsonObject o = QJsonDocument::fromJson(infoJson).object();
    Info info;
    for (const QJsonValue &c : o.value(QStringLiteral("cores")).toArray()) {
        const QList<int> cpus = ints(c.toObject().value(QStringLiteral("cpus")));
        if (!cpus.isEmpty()) info.cores.append(cpus);
    }
    const QJsonObject loads = o.value(QStringLiteral("loads")).toObject();
    for (const QString &l : allLoads())
        if (loads.value(l).toBool()) info.loads.append(l);
    return info;
}

const QStringList &allLoads() {
    static const QStringList l{QStringLiteral("sse"), QStringLiteral("avx2"), QStringLiteral("avx512"), QStringLiteral("power"),
                               QStringLiteral("co"), QStringLiteral("hop"), QStringLiteral("fftram"),
                               QStringLiteral("transient"), QStringLiteral("mixed"), QStringLiteral("int"),
                               QStringLiteral("fp"), QStringLiteral("cache"), QStringLiteral("mem")};
    return l;
}

Plan plan(Mode m, const QString &load, int seconds, bool transitions, int cycles) {
    Plan p;
    if (!allLoads().contains(load) || (hops(load) && m != Mode::PerCore)) { p.error = QStringLiteral("load"); return p; }
    if (seconds < 1 || (m == Mode::PerCore && (cycles < 1 || cycles > MAX_CYCLES))) { p.error = QStringLiteral("seconds"); return p; }
    if (load == QLatin1String("co")) {
        if (seconds % 60 || seconds > 100 * 60) { p.error = QStringLiteral("seconds"); return p; }  // the tool takes 1..100 cycles
        p.args = {modeName(m), QStringLiteral("--load"), load, QStringLiteral("--cycles"), QString::number(seconds / 60)};
        return p;
    }
    p.args = {modeName(m), QStringLiteral("--load"), load, QStringLiteral("--seconds"), QString::number(seconds)};
    if (hops(load)) return p;
    if (m == Mode::PerCore && cycles > 1) p.args << QStringLiteral("--cycles") << QString::number(cycles);
    if (transitions) p.args << QStringLiteral("--transitions");
    return p;
}

bool feed(Run &r, const QString &line) {
    const QJsonObject o = QJsonDocument::fromJson(line.toUtf8()).object();
    const QString ev = o.value(QStringLiteral("ev")).toString();
    if (ev == QLatin1String("start")) {
        r.cpus = ints(o.value(QStringLiteral("cpus")));
    } else if (ev == QLatin1String("core")) {
        r.cpu = o.value(QStringLiteral("cpu")).toInt(-1);
        return true;
    } else if (ev == QLatin1String("core_end")) {
        r.done.append(o.value(QStringLiteral("cpu")).toInt(-1));
    } else if (ev == QLatin1String("progress") || ev == QLatin1String("end")) {
        // progress / end carry the full count; the error lines are capped (200 a run).
        r.errors = std::max<qint64>(r.errors, o.value(QStringLiteral("errors")).toInteger());
        r.chunks = std::max<qint64>(r.chunks, o.value(QStringLiteral("chunks")).toInteger());
        if (ev == QLatin1String("end")) {
            r.ended = true;
            r.status = o.value(QStringLiteral("status")).toString();
            r.msg = o.value(QStringLiteral("msg")).toString();
            for (int c : ints(o.value(QStringLiteral("failed")))) if (!r.failed.contains(c)) r.failed.append(c);
        }
    } else if (ev == QLatin1String("error")) {
        r.errors = std::max(r.errors, ++r.errorLines);
        const int c = o.value(QStringLiteral("cpu")).toInt(-1);
        if (c >= 0 && !r.failed.contains(c)) r.failed.append(c);
    }
    return false;
}

bool isCpuFault(const QString &kind) { return kind == QLatin1String("mce") || kind == QLatin1String("lockup"); }

int eventCpu(const QString &text) {
    static const QRegularExpression re(QStringLiteral(R"(\bCPU ?#?(\d{1,4})\b)"));
    const QRegularExpressionMatch m = re.match(text);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

Verdict verdict(const Run &r, int exitCode, bool crashed, bool cancelled, int cpuFaults) {
    // An error found is real however the run ended.
    if (r.errors > 0 || cpuFaults > 0) return Verdict::Fail;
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

QString profileHash(const QByteArray &profileFile) {
    return QString::fromLatin1(QCryptographicHash::hash(profileFile, QCryptographicHash::Sha1).toHex().left(16));
}

QJsonObject verification(const QJsonArray &all, const QString &profile, const QString &hash) {
    const QString curve = QStringLiteral("profile:") + profile;
    for (qsizetype i = all.size() - 1; i >= 0; --i) {
        const QJsonObject o = all.at(i).toObject();
        const QString v = o.value(QStringLiteral("verdict")).toString();
        if (o.value(QStringLiteral("curve")).toString() != curve || o.value(QStringLiteral("profile_hash")).toString() != hash) continue;
        if (v == QLatin1String("pass") || v == QLatin1String("fail") || v == QLatin1String("crashed")) return o;
    }
    return {};
}

bool ramSuspect(const QJsonObject &record) {
    return record.value(QStringLiteral("verdict")).toString() == QLatin1String("fail")
        && usesRam(record.value(QStringLiteral("load")).toString()) && record.value(QStringLiteral("faults")).toInt() == 0;
}

QString stateFile() {
    QString dir = qEnvironmentVariable("XDG_STATE_HOME");
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
    return dir + QStringLiteral("/centurion/cpustress.json");
}

static constexpr qsizetype MAX_HISTORY_BYTES = 1024 * 1024;

/// No file is an empty history; one that cannot be read, is too large or is not a JSON array is nullopt.
static std::optional<QJsonArray> readHistory() {
    QFile f(stateFile());
    if (!f.exists()) return QJsonArray{};
    if (!f.open(QIODevice::ReadOnly) || f.size() > MAX_HISTORY_BYTES) return std::nullopt;
    const QByteArray bytes = f.readAll();
    if (f.error() != QFileDevice::NoError) return std::nullopt;
    const auto doc = QJsonDocument::fromJson(bytes);
    if (!doc.isArray()) return std::nullopt;
    return doc.array();
}

QJsonArray load() { return readHistory().value_or(QJsonArray{}); }

static bool save(const QJsonArray &all) {
    QDir().mkpath(QFileInfo(stateFile()).absolutePath());
    QSaveFile f(stateFile());
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QJsonDocument(all).toJson(QJsonDocument::Compact));
    return f.commit();
}

bool store(const QJsonObject &result) {
    const auto previous = readHistory();
    if (!previous) return false;  // never replace an unreadable history
    QJsonArray all = *previous;
    const QJsonObject last = all.isEmpty() ? QJsonObject() : all.last().toObject();
    if (last.value(QStringLiteral("verdict")).toString() == QLatin1String("running")
        && last.value(QStringLiteral("id")) == result.value(QStringLiteral("id")))
        all.removeLast();
    all.append(result);
    while (all.size() > KEEP) all.removeFirst();
    while (all.size() > 1 && QJsonDocument(all).toJson(QJsonDocument::Compact).size() > MAX_HISTORY_BYTES) all.removeFirst();
    return save(all);
}

QJsonArray settle(const QString &bootId) {
    QJsonArray all = load(), crashed;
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

} // namespace cpustress
