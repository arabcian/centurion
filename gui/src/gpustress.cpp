#include "gpustress.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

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

Plan plan(Mode m, const QString &pci, int percent, int seconds) {
    Plan p;
    if (pci.isEmpty()) { p.error = QStringLiteral("device"); return p; }
    if (m == Mode::Vram && (percent < MIN_PERCENT || percent > MAX_PERCENT)) { p.error = QStringLiteral("percent"); return p; }
    if (seconds < 1) { p.error = QStringLiteral("seconds"); return p; }
    p.args = {modeName(m), QStringLiteral("--device"), pci};
    if (m == Mode::Vram) p.args << QStringLiteral("--percent") << QString::number(percent);
    p.args << QStringLiteral("--seconds") << QString::number(seconds);
    return p;
}

void feed(Run &r, const QString &line) {
    const QJsonObject o = QJsonDocument::fromJson(line.toUtf8()).object();
    const QString ev = o.value(QStringLiteral("ev")).toString();
    if (ev == QLatin1String("start")) {
        r.bytes = o.value(QStringLiteral("bytes")).toInteger();
        r.name = o.value(QStringLiteral("name")).toString();
        r.load = o.value(QStringLiteral("load")).toString();
        r.suite = o.value(QStringLiteral("suite")).toInt();
    } else if (ev == QLatin1String("progress") || ev == QLatin1String("end")) {
        // progress / end carry the full count; the error lines are capped (16 a pass, 200 a run).
        r.errors = std::max<qint64>(r.errors, o.value(QStringLiteral("errors")).toInteger());
        r.passes = std::max<qint64>(r.passes, o.value(QStringLiteral("passes")).toInteger());
        if (ev == QLatin1String("end")) {
            r.ended = true;
            r.status = o.value(QStringLiteral("status")).toString();
            r.msg = o.value(QStringLiteral("msg")).toString();
            r.reason = o.value(QStringLiteral("reason")).toString();
            r.loads = o.value(QStringLiteral("loads")).toObject();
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

QString stateFile() {
    QString dir = qEnvironmentVariable("XDG_STATE_HOME");
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
    return dir + QStringLiteral("/centurion/gpustress.json");
}

QJsonArray load() {
    QFile f(stateFile());
    if (!f.open(QIODevice::ReadOnly) || f.size() > 1024 * 1024) return {};
    return QJsonDocument::fromJson(f.readAll()).array();
}

static bool save(const QJsonArray &all) {
    QDir().mkpath(QFileInfo(stateFile()).absolutePath());
    QSaveFile f(stateFile());
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QJsonDocument(all).toJson(QJsonDocument::Compact));
    return f.commit();
}

bool store(const QJsonObject &result) {
    QJsonArray all = load();
    const QJsonObject last = all.isEmpty() ? QJsonObject() : all.last().toObject();
    if (last.value(QStringLiteral("verdict")).toString() == QLatin1String("running")
        && last.value(QStringLiteral("id")) == result.value(QStringLiteral("id")))
        all.removeLast();
    all.append(result);
    while (all.size() > KEEP) all.removeFirst();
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

void Load::add(unsigned busy, unsigned clock, std::optional<unsigned> milliwatts, std::optional<unsigned> temperature, bool powerLimited) {
    if (busy < 50 || !clock) return;
    ++samples;
    limited += powerLimited;
    mhz += clock;
    watts += milliwatts.value_or(0) / 1000.0;
    celsius += temperature.value_or(0);
}

QJsonObject Load::summary() const {
    if (samples < MIN_SAMPLES) return {};
    return {{QStringLiteral("mhz"), qRound(mhz / samples)}, {QStringLiteral("watts"), qRound(watts / samples * 10) / 10.0},
            {QStringLiteral("celsius"), qRound(celsius / samples)}, {QStringLiteral("power_limited"), limited * 2 > samples}};
}

QString loadText(const QJsonObject &summary) {
    QStringList out;
    if (const int mhz = summary.value(QStringLiteral("mhz")).toInt(); mhz > 0) out << QStringLiteral("%1 MHz").arg(mhz);
    if (const double watts = summary.value(QStringLiteral("watts")).toDouble(); watts > 0) out << QStringLiteral("%1 W").arg(watts, 0, 'f', 0);
    if (const int celsius = summary.value(QStringLiteral("celsius")).toInt(); celsius > 0) out << QStringLiteral("%1 °C").arg(celsius);
    return out.join(QStringLiteral(" · "));
}

} // namespace gpustress
