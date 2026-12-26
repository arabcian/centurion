#include "uvevidence.h"
#include "gpustress.h"
#include <cmath>

namespace uvevidence {

static std::optional<QVector<QPointF>> observedCurve(const QJsonObject &values,const Gpu &gpu) {
    const auto observed=values.value("observed").toObject();
    const auto dev=observed.value("device").toObject();
    if (gpu.device.isEmpty() || dev!=gpu.device || gpu.base.size()!=gpu.ids.size()) return std::nullopt;
    // No inferred comparison across a different memory offset, power limit or
    // VRAM lock configuration. Unknown metadata is not evidence of equality.
    for (const auto *key: {"memory","power_mw","mem_lock"}) {
        const auto v=observed.value(key);
        if (v.isNull() || v.isUndefined() || v!=gpu.readback.value(key)) return std::nullopt;
    }
    const auto rows=observed.value("points").toArray();
    if (rows.size()!=gpu.base.size()) return std::nullopt;
    QVector<QPointF> out;
    for (qsizetype i=0;i<rows.size();++i) {
        const auto r=rows.at(i).toArray();
        if (r.size()!=5 || r[0].toInt(-1)!=gpu.ids.at(i) || !r[2].isDouble() || !r[3].isDouble() ||
            std::abs(r[1].toDouble()/1000.0-gpu.base.at(i).x())>=1.0 ||
            std::abs(r[2].toDouble()/1000.0-gpu.base.at(i).y())>uvplan::TOLERANCE) return std::nullopt;
        out.append(QPointF(gpu.base.at(i).x(),r[3].toDouble()/1000.0));
    }
    return out;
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
        if (!load.isEmpty() && load != QLatin1String("mix") && load != QLatin1String("classic")) return std::nullopt;
        out.kind = Kind::Pass;
    }
    else if (verdict == QLatin1String("fail")) out.kind = Kind::Fail;
    else if (verdict == QLatin1String("crashed") || (verdict == QLatin1String("running") && !bootId.isEmpty()
             && record.value(QStringLiteral("boot")).toString() != bootId)) out.kind = Kind::Crash;
    else return std::nullopt;
    const auto address=[](const QString &pci){return pci.section(QLatin1Char(':'),-2).toLower();};
    if (gpu.pci.isEmpty() || address(record.value("pci").toString())!=address(gpu.pci)) return std::nullopt;
    out.weak = out.kind == Kind::Pass && (record.value(QStringLiteral("suite")).toInt() < gpustress::SUITE ||
        record.value("seconds").toInt()<300 || record.value("seconds").toInt()<record.value("requested_seconds").toInt()-2 ||
        record.value("kernel_log")==QJsonValue(false));
    const auto values = record.value(QStringLiteral("curve_values"));
    out.stock = record.value(QStringLiteral("curve")).toString() == QLatin1String("stock");
    if (!out.stock && !values.isObject()) return std::nullopt;
    const auto curve = observedCurve(values.toObject(),gpu);
    if (!curve) return std::nullopt;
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
        const auto curve = observedCurve(it->values.toObject(),gpu);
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
    const QString boot = curvehistory::bootId();
    for (const auto &record : gpustress::load())
        if (const auto one = fromTest(record.toObject(), gpu, boot)) out.append(*one);
    return out;
}

} // namespace uvevidence
