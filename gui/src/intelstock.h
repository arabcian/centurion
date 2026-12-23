#pragma once
// Intel Undervolt → Stock and current values: what the helper recorded before Centurion's first write of this boot
// (/run/centurion/intel-stock.json, passed on in the status reply) beside what the CPU holds now.
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

namespace intelstock {

struct Row {
    QString name, stock, now;  // `stock` is empty when nothing was recorded: Centurion has not written it since boot
    bool changed = false;
};

/// One row per setting this CPU answers for. A setting without a reading now has no row.
inline QList<Row> rows(const QJsonObject &status, const QList<QPair<QString, QString>> &planes, const QList<QPair<QString, QString>> &currents) {
    QList<Row> out;
    const QJsonObject st = status.value("stock").toObject(), power = status.value("power").toObject();
    const auto num = [](double v, int digits, const char *unit) { return QString::number(v, 'f', digits) + QString::fromUtf8(unit); };
    const auto add = [&out](const QString &name, const QString &stock, const QString &now) {
        if (!now.isEmpty()) out.append({name, stock, now, !stock.isEmpty() && stock != now});
    };
    const auto amount = [&num](const QJsonValue &v, int digits, const char *unit) { return v.isDouble() ? num(v.toDouble(), digits, unit) : QString(); };
    const auto onOff = [](const QJsonValue &v) { return v.isBool() ? (v.toBool() ? QCoreApplication::translate("IntelTab", "on") : QCoreApplication::translate("IntelTab", "off")) : QString(); };
    const auto range = [](const QJsonValue &a, const QJsonValue &b, double scale, const char *unit) {
        return a.isDouble() && b.isDouble() ? QStringLiteral("%1–%2").arg(a.toDouble() / scale, 0, 'f', 0).arg(b.toDouble() / scale, 0, 'f', 0) + QString::fromUtf8(unit) : QString();
    };
    const auto limit = [&num](const QJsonObject &o, double watts) {
        QString t = num(watts, 1, " W");
        if (o.value("seconds").isDouble()) t += QStringLiteral(" · %1 s").arg(o.value("seconds").toDouble(), 0, 'g', 4);
        return o.value("enabled").isBool() && !o.value("enabled").toBool() ? t + QCoreApplication::translate("IntelTab", " (off)") : t;
    };
    const auto term = [&limit](const QJsonObject &o) { return o.value("watts").isDouble() ? limit(o, o.value("watts").toDouble()) : QString(); };
    const auto first = [](const QJsonValue &v) { const QJsonObject o = v.toObject(); return o.isEmpty() ? QJsonValue(QJsonValue::Undefined) : o.begin().value(); };

    for (const auto &[key, label] : planes) {
        const QJsonObject o = status.value("voltage").toObject().value(key).toObject();
        if (o.value("status").toInt(-1) == 0) add(label, amount(st.value("uv").toObject().value(key), 1, " mV"), amount(o.value("mv"), 1, " mV"));
    }
    for (const auto &[key, label] : currents) {
        const QJsonObject o = status.value("iccmax").toObject().value(key).toObject();
        const auto text = [&](const QJsonValue &amps, bool unlimited) { return amps.isDouble() ? amount(amps, 2, " A") + (unlimited ? QCoreApplication::translate("IntelTab", " (unlimited)") : QString()) : QString(); };
        add(QStringLiteral("IccMax ") + label, text(st.value("icc").toObject().value(key), st.value("icc_unlimited").toObject().value(key).toBool()),
            text(o.value("amps"), o.value("unlimited").toBool()));
    }
    add(QCoreApplication::translate("IntelTab", "TCC offset"), amount(st.value("tcc"), 0, " °C"), amount(status.value("temp").toObject().value("offset"), 0, " °C"));
    // The record of PL1/PL2 is made only of an enabled limit.
    for (const char *k : {"pl1", "pl2"}) add(QString::fromLatin1(k).toUpper(), term(st.value(k).toObject()), term(power.value(k).toObject()));
    const QJsonObject copy = power.value("mchbar").toObject(), copyStock = st.value("mchbar").toObject();
    for (const char *k : {"pl1", "pl2"}) add(QStringLiteral("MCHBAR ") + QString::fromLatin1(k).toUpper(), term(copyStock.value(k).toObject()), term(copy.value(k).toObject()));
    add(QStringLiteral("PL4"), st.value("pl4_uw").isDouble() ? num(st.value("pl4_uw").toDouble() / 1e6, 1, " W") : QString(), term(power.value("pl4").toObject()));
    const QJsonObject pp0 = st.value("pp0").toObject();
    add(QCoreApplication::translate("IntelTab", "PP0 (cores)"), pp0.isEmpty() ? QString() : limit(pp0, pp0.value("uw").toDouble() / 1e6), term(power.value("pp0").toObject()));

    const QJsonObject turbo = status.value("turbo_ratio").toObject();
    const auto ratios = [](const QJsonValue &v) {
        QStringList t;
        for (const auto &x : v.toArray()) if (x.toInt() > 0) t << QString::number(x.toInt());
        return t.join(QLatin1Char(' '));
    };
    add(QCoreApplication::translate("IntelTab", "Turbo ratios"), st.contains("turbo_raw") ? ratios(turbo.value("stock")) : QString(), ratios(turbo.value("current")));
    add(QStringLiteral("cTDP"), amount(st.value("ctdp"), 0, ""), amount(status.value("ctdp").toObject().value("current"), 0, ""));
    const QJsonValue bd = st.value("bdprochot_disabled");
    add(QStringLiteral("BD PROCHOT"), bd.isBool() ? onOff(!bd.toBool()) : QString(), onOff(status.value("bdprochot").toObject().value("enabled")));
    add(QStringLiteral("C1E"), onOff(st.value("c1e")), onOff(status.value("c1e").toObject().value("enabled")));
    add(QCoreApplication::translate("IntelTab", "Package C-state limit"), amount(st.value("cstate").toObject().value("0"), 0, ""), amount(status.value("pkg_cstate").toObject().value("limit"), 0, ""));
    const QJsonObject hwp = status.value("hwp").toObject(), uncore = status.value("uncore").toObject();
    add(QStringLiteral("Speed Shift"), range(st.value("hwp").toObject().value("min"), st.value("hwp").toObject().value("max"), 1, " %"),
        range(hwp.value("min_pct"), hwp.value("max_pct"), 1, " %"));
    // The status names the first policy and the first domain; so do the records, which are sorted by name too.
    add(QStringLiteral("EPP"), first(st.value("epp")).toString(), hwp.value("epp").toString());
    const QJsonObject unc = first(st.value("uncore")).toObject();
    add(QCoreApplication::translate("IntelTab", "Ring / uncore"), range(unc.value("min"), unc.value("max"), 1000, " MHz"), range(uncore.value("min_khz"), uncore.value("max_khz"), 1000, " MHz"));
    return out;
}

} // namespace intelstock
