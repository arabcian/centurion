#include "uvevidence.h"
#include "diagsources.h"
#include "gpustress.h"
#include <cmath>
#include <QRegularExpression>

namespace uvevidence {

// How far the stock base may have moved with temperature (two driver steps, nvcurve's V3_AGREE_KHZ).
constexpr double BASE_DRIFT_MHZ = 30;

/// The recorded curve on today's base. `unknownPower` is null for evidence against a curve: that holds under any
/// power limit. A pass needs the same limit; where neither side can read one it is set, and the pass is weak.
static std::optional<QVector<QPointF>> observedCurve(const QJsonObject &values,const Gpu &gpu,bool *unknownPower) {
    const auto observed=values.value("observed").toObject();
    const auto dev=observed.value("device").toObject();
    if (gpu.device.isEmpty() || dev!=gpu.device || gpu.base.size()!=gpu.ids.size()) return std::nullopt;
    // No inferred comparison across a different memory offset, power limit or
    // VRAM lock configuration. Unknown metadata is not evidence of equality.
    for (const auto *key: {"memory","mem_lock"}) {
        const auto v=observed.value(key);
        if (v.isNull() || v.isUndefined() || v!=gpu.readback.value(key)) return std::nullopt;
    }
    if (unknownPower) {
        const auto then=observed.value("power_mw"), now=gpu.readback.value("power_mw");
        const auto unread=[](const QJsonValue &v) { return v.isNull() || v.isUndefined(); };
        *unknownPower=unread(then) && unread(now);
        if (!*unknownPower && then!=now) return std::nullopt;
    }
    const auto rows=observed.value("points").toArray();
    if (rows.size()!=gpu.base.size()) return std::nullopt;
    // A flat top is a clock, set against whatever the base is; the other points are offsets on the base.
    const int flat=values.value("flatten_mhz").toInt()>0 ? int(gpu.ids.indexOf(values.value("flatten_from").toInt(-1))) : -1;
    QVector<QPointF> out;
    for (qsizetype i=0;i<rows.size();++i) {
        const auto r=rows.at(i).toArray();
        if (r.size()!=5 || r[0].toInt(-1)!=gpu.ids.at(i) || !r[2].isDouble() || !r[3].isDouble() ||
            std::abs(r[1].toDouble()/1000.0-gpu.base.at(i).x())>=1.0 ||
            std::abs(r[2].toDouble()/1000.0-gpu.base.at(i).y())>BASE_DRIFT_MHZ) return std::nullopt;
        const double offset=(r[3].toDouble()-r[2].toDouble())/1000.0;
        out.append(QPointF(gpu.base.at(i).x(),flat>=0 && i>=flat ? r[3].toDouble()/1000.0 : gpu.base.at(i).y()+offset));
    }
    return out;
}
// A full suite is useful evidence only when all workloads actually completed sufficient work.
// Host wait time is not GPU execution time. The thresholds are conservative engineering
// requirements, not a statistical claim of stability; the user can still inspect weak runs.
static void gradePass(uvplan::Evidence &e, const QJsonObject &r) {
    const auto loads = r.value("test_loads").toObject();
    const auto timing = r.value("submissions").toObject();
    const bool gpuTimed = timing.value("timing").toString() == "gpu";
    bool coverage = true;
    double total = 0;
    const double requested = r.value("requested_seconds").toDouble();
    // Least GPU time of each load, as a share of the requested time. Step has a tenth of the mix like exact, but idles
    // for most of it on purpose: a clean mix measured about 3 % (RTX 5080 Laptop), and a faster calibration gives about 2 %.
    const std::pair<const char *, double> shares[]{{"classic", 0.40}, {"exact", 0.035}, {"droop", 0.035}, {"step", 0.015}};
    for (const auto &[n, share] : shares) {
        const auto load = loads.value(n).toObject();
        const double seconds = gpuTimed ? load.value("gpu_s").toDouble() : 0;
        const double valid = std::isfinite(seconds) && seconds > 0 ? seconds : 0;
        if (QLatin1String(n) == QLatin1String("classic")) e.classicSeconds = valid;
        total += valid;
        if (load.value("passes").toInteger() <= 0 || !load.value("errors").isDouble() || load.value("errors").toInteger() != 0 || valid < requested*share)
            coverage = false;
    }
    e.gpuSeconds = total;
    const double active = r.value("active_s").toDouble();
    e.weak = r.value("suite").toInt() < gpustress::SUITE || r.value("test_load").toString() != "mix" ||
        requested < 300 || r.value("seconds").toDouble() < requested-2 || active < requested-2 ||
        r.value("kernel_log") != QJsonValue(true) || !r.value("curve_journal_verified").toBool() || !gpuTimed ||
        timing.value("timing_invalid").toInteger(-1) != 0 || !timing.value("coverage_complete").toBool() ||
        !coverage || total < requested*0.70 || total > active+2;
}

static QString pciAddress(const QString &pci) {
    static const QRegularExpression pattern(QStringLiteral("^([0-9a-fA-F]{4,8}):([0-9a-fA-F]{2}):([0-9a-fA-F]{2}\\.[0-7])$"));
    const auto m = pattern.match(pci);
    bool ok=false;
    if (!m.hasMatch()) return {};
    const auto domain=m.captured(1).toUInt(&ok,16);
    if (!ok) return {};
    return QString::number(domain,16)+":"+m.captured(2).toLower()+":"+m.captured(3).toLower();
}

std::optional<uvplan::Evidence> fromTest(const QJsonObject &record, const Gpu &gpu, const QString &bootId) {
    using Kind = uvplan::Evidence::Kind;
    if (record.value(QStringLiteral("mode")).toString() != QLatin1String("core") || !record.value("curve_unchanged").toBool()) return std::nullopt;
    uvplan::Evidence out;
    const QString verdict = record.value(QStringLiteral("verdict")).toString();
    if (verdict == QLatin1String("pass")) {
        // One load alone is an experiment: it can show that a curve fails, not that it holds. `classic` was the whole
        // test once, and records from before the field have no name.
        const QString load = record.value(QStringLiteral("test_load")).toString();
        const bool contradiction = record.value("errors").toDouble()>0 || record.value("faults").toDouble()>0;
        if (!contradiction && !load.isEmpty() && load != QLatin1String("mix") && load != QLatin1String("classic")) return std::nullopt;
        out.kind = contradiction ? Kind::Fail : Kind::Pass;
    }
    else if (verdict == QLatin1String("fail")) out.kind = Kind::Fail;
    else if (verdict == QLatin1String("crashed") || (verdict == QLatin1String("running") && !bootId.isEmpty()
             && record.value(QStringLiteral("boot")).toString() != bootId)) out.kind = Kind::Crash;
    else return std::nullopt;
    const auto address=pciAddress(gpu.pci);
    if (address.isEmpty() || pciAddress(record.value("pci").toString())!=address) return std::nullopt;
    if (out.kind == Kind::Pass) gradePass(out, record);
    const auto values = record.value(QStringLiteral("curve_values"));
    out.stock = record.value(QStringLiteral("curve")).toString() == QLatin1String("stock");
    if (!out.stock && !values.isObject()) return std::nullopt;
    bool unknownPower = false;
    const auto curve = observedCurve(values.toObject(),gpu,out.kind == Kind::Pass ? &unknownPower : nullptr);
    if (!curve) return std::nullopt;
    if (unknownPower) out.weak = true;
    out.curve = *curve;
    out.t = record.value(QStringLiteral("t")).toInteger();
    out.seconds = record.value(QStringLiteral("seconds")).toInt();
    out.errors = int(std::min(1e9, record.value(QStringLiteral("errors")).toDouble() + record.value(QStringLiteral("faults")).toDouble()));
    out.timeout = out.kind == Kind::Fail && !out.errors && record.value(QStringLiteral("reason")).toString() == QLatin1String("timeout");
    const auto load = record.value(QStringLiteral("load")).toObject();
    out.mhz = load.value(QStringLiteral("mhz")).toDouble();
    out.watts = load.value(QStringLiteral("watts")).toDouble();
    out.celsius = load.value(QStringLiteral("celsius")).toDouble();
    out.powerLimited = load.value(QStringLiteral("power_limited")).toBool();
    return out;
}

QVector<uvplan::Evidence> fromUse(const QMap<QString, curvehistory::Stat> &stats, const Gpu &gpu) {
    QVector<uvplan::Evidence> out;
    const auto stock = stats.value(QStringLiteral("gpu|stock|"));
    for (auto it = stats.cbegin(); it != stats.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("gpu|")) || !it->values.isObject() || !curvehistory::suspect(*it, stock)) continue;
        const auto curve = observedCurve(it->values.toObject(),gpu,nullptr);
        if (!curve) continue;
        uvplan::Evidence e;
        e.curve = *curve;
        e.kind = uvplan::Evidence::Kind::Use;
        e.t = it->lastT;
        e.hours = it->hours;
        e.errors = it->errors;
        out.append(e);
    }
    return out;
}

QVector<uvplan::Evidence> collect(const Gpu &gpu, const curvehistory::Sources &sources) {
    QVector<uvplan::Evidence> out = fromUse(curvehistory::stats(nullptr, sources), gpu);
    const QString boot = diagsrc::bootId();
    for (const auto &record : gpustress::load())
        if (const auto one = fromTest(record.toObject(), gpu, boot)) out.append(*one);
    return out;
}

} // namespace uvevidence
