#include "uvevidence.h"
#include "gpustress.h"

namespace uvevidence {

static bool sameGpu(const QJsonObject &record, const Gpu &gpu) {
    // NVML writes the PCI domain with eight digits, Vulkan and sysfs with four.
    const auto address = [](const QString &pci) { return pci.section(QLatin1Char(':'), -2).toLower(); };
    const QString tested = record.value(QStringLiteral("pci")).toString();
    if (gpu.pci.contains(QLatin1Char(':')) && tested.contains(QLatin1Char(':'))) return address(tested) == address(gpu.pci);
    QString name = gpu.name;
    name.remove(QStringLiteral("NVIDIA "), Qt::CaseInsensitive);
    return !name.isEmpty() && record.value(QStringLiteral("device")).toString().contains(name, Qt::CaseInsensitive);
}

std::optional<uvplan::Evidence> fromTest(const QJsonObject &record, const Gpu &gpu, const QString &bootId) {
    using Kind = uvplan::Evidence::Kind;
    if (record.value(QStringLiteral("mode")).toString() != QLatin1String("core") || !sameGpu(record, gpu)) return std::nullopt;
    uvplan::Evidence out;
    const QString verdict = record.value(QStringLiteral("verdict")).toString();
    if (verdict == QLatin1String("pass")) out.kind = Kind::Pass;
    else if (verdict == QLatin1String("fail")) out.kind = Kind::Fail;
    else if (verdict == QLatin1String("crashed") || (verdict == QLatin1String("running") && !bootId.isEmpty()
             && record.value(QStringLiteral("boot")).toString() != bootId)) out.kind = Kind::Crash;
    else return std::nullopt;
    out.weak = out.kind == Kind::Pass && record.value(QStringLiteral("suite")).toInt() < gpustress::SUITE;
    const auto values = record.value(QStringLiteral("curve_values"));
    out.stock = record.value(QStringLiteral("curve")).toString() == QLatin1String("stock");
    if (!out.stock && !values.isObject()) return std::nullopt;
    const auto curve = uvplan::curveOf(out.stock ? QJsonObject() : values.toObject(), gpu.base, gpu.ids);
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
        const auto curve = uvplan::curveOf(it->values.toObject(), gpu.base, gpu.ids);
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
