#include "memtest.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <optional>

namespace memtest {

QString toolName(Tool t) {
    switch (t) {
    case Tool::Stressapptest: return QStringLiteral("stressapptest");
    case Tool::Memtester: return QStringLiteral("memtester");
    case Tool::Builtin: return QStringLiteral("centurion-cpustress");
    case Tool::None: break;
    }
    return {};
}

qint64 availableKib(const QByteArray &meminfo) {
    static const QRegularExpression re(QStringLiteral("^MemAvailable:\\s+(\\d+) kB"), QRegularExpression::MultilineOption);
    const auto m = re.match(QString::fromLatin1(meminfo));
    return m.hasMatch() ? m.captured(1).toLongLong() : -1;
}

Plan plan(Tool t, qint64 availKib, int percent, int seconds, qint64 memlockBytes) {
    Plan p;
    p.mib = availKib > 0 ? availKib * percent / 100 / 1024 : 0;
    if (t == Tool::Memtester && memlockBytes >= 0 && memlockBytes / (1024 * 1024) < p.mib) {
        p.mib = memlockBytes / (1024 * 1024);
        p.clamped = true;
    }
    if (t == Tool::None) { p.error = QStringLiteral("no tool"); return p; }
    if (p.mib < MIN_MIB) { p.error = p.clamped ? QStringLiteral("memlock") : QStringLiteral("memory"); return p; }
    if (t == Tool::Builtin) {
        p.mib = std::min<qint64>(p.mib, std::min<qint64>(8192, availKib / 2048));
        if (p.mib < MIN_MIB) { p.error = QStringLiteral("memory"); return p; }
        p.args = {QStringLiteral("dram"), QString::number(p.mib), QString::number(seconds)};
    } else if (t == Tool::Stressapptest)
        p.args = {QStringLiteral("-M"), QString::number(p.mib), QStringLiteral("-s"), QString::number(seconds)};
    else
        p.args = {QString::number(p.mib) + QLatin1Char('M')};  // no loop count: runs until stopped at the deadline
    return p;
}

void feed(Run &r, Tool t, const QString &line) {
    if (t == Tool::Memtester) {
        if (line.contains(QLatin1String("FAILURE"))) ++r.errors;
        if (line.contains(QLatin1String("unlocked"))) r.unlocked = true;
        return;
    }
    if (t==Tool::Builtin && line.startsWith("DRAM cache flush: ")) r.flushActive=line.endsWith("true");
    if (line.contains(QLatin1String("Hardware Error:"))) {
        ++r.errors;
        if (r.firstIncident.isEmpty()) r.firstIncident=line.left(384);
    }
    static const QRegularExpression stats(QStringLiteral("Found (\\d+) hardware incidents"));
    if (const auto m = stats.match(line); m.hasMatch()) r.errors = std::max(r.errors, m.captured(1).toInt());
    if (line.contains(QLatin1String("Status: PASS"))) r.statusPass = true;
    if (line.contains(QLatin1String("Status: FAIL"))) r.statusFail = true;
}

Verdict verdict(const Run &r, Tool t, int exitCode, bool crashed, bool stopped, bool cancelled, int mce) {
    // An error seen is real however the run ended.
    if (r.errors > 0 || r.statusFail || mce > 0) return Verdict::Fail;
    if (t == Tool::Memtester && !crashed && (exitCode & 0x06)) return Verdict::Fail;  // address-line / test failure bits
    if (cancelled) return Verdict::Incomplete;
    if (t == Tool::Stressapptest || t == Tool::Builtin) return !crashed && exitCode == 0 && r.statusPass ? Verdict::Pass : Verdict::Incomplete;
    return stopped || (!crashed && exitCode == 0) ? Verdict::Pass : Verdict::Incomplete;
}

QString verdictName(Verdict v) {
    switch (v) {
    case Verdict::Pass: return QStringLiteral("pass");
    case Verdict::Fail: return QStringLiteral("fail");
    case Verdict::Incomplete: break;
    }
    return QStringLiteral("incomplete");
}

QString stateFile() {
    QString dir = qEnvironmentVariable("XDG_STATE_HOME");
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
    return dir + QStringLiteral("/centurion/memtest.json");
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

} // namespace memtest
