#include "decisionmargins.h"
#include "autotunereport.h"

#include <QCoreApplication>
#include <QStringList>
#include <cmath>
#include <optional>

namespace autotunereport {

QHash<QString, QJsonObject> decisionsByKey(const QJsonObject &report) {
    QHash<QString, QJsonObject> out;
    for (const auto &v : report.value(QStringLiteral("decisions")).toArray()) {
        const QJsonObject o = v.toObject();
        out.insert(o.value(QStringLiteral("key")).toString(), o);
    }
    return out;
}

QHash<QString, QJsonObject> leftOut(const QJsonObject &report, bool forGoal) {
    QHash<QString, QJsonObject> out;
    for (const auto &v : report.value(QStringLiteral("skipped")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("code")).toString().isEmpty() != forGoal) out.insert(o.value(QStringLiteral("key")).toString(), o);
    }
    return out;
}

static QString label(const char *text) { return QCoreApplication::translate("AutotuneReport", text); }

QString badge(const QString &source) {
    static const QHash<QString, const char *> names{
        {QStringLiteral("structural"), QT_TRANSLATE_NOOP("AutotuneReport", "Rule")}, {QStringLiteral("estimate"), QT_TRANSLATE_NOOP("AutotuneReport", "Estimate")},
        {QStringLiteral("measured"), QT_TRANSLATE_NOOP("AutotuneReport", "Measured")}, {QStringLiteral("joint"), QT_TRANSLATE_NOOP("AutotuneReport", "Joint")},
        {QStringLiteral("pinned"), QT_TRANSLATE_NOOP("AutotuneReport", "Pinned")}, {QStringLiteral("evidence"), QT_TRANSLATE_NOOP("AutotuneReport", "Evidence")},
        {QStringLiteral("audit"), QT_TRANSLATE_NOOP("AutotuneReport", "Audit")}, {QStringLiteral("retired"), QT_TRANSLATE_NOOP("AutotuneReport", "Retired")},
        {QStringLiteral("researched"), QT_TRANSLATE_NOOP("AutotuneReport", "Researched")}};
    const char *name = names.value(source);
    return name ? label(name) : source;
}

QString objectiveName(const QString &key) {
    static const char *const names[] = {
        QT_TRANSLATE_NOOP("AutotuneReport", "latency"), QT_TRANSLATE_NOOP("AutotuneReport", "throughput"), QT_TRANSLATE_NOOP("AutotuneReport", "power"),
        QT_TRANSLATE_NOOP("AutotuneReport", "footprint"), QT_TRANSLATE_NOOP("AutotuneReport", "memory"), QT_TRANSLATE_NOOP("AutotuneReport", "stability"),
        QT_TRANSLATE_NOOP("AutotuneReport", "storage"), QT_TRANSLATE_NOOP("AutotuneReport", "load"), QT_TRANSLATE_NOOP("AutotuneReport", "heat"),
        QT_TRANSLATE_NOOP("AutotuneReport", "budget")};
    for (const char *name : names) if (key == QLatin1String(name)) return label(name);
    return key;
}

QString confidence(const QJsonObject &d) {
    QStringList p;
    QJsonArray g = d.value(QStringLiteral("in_context")).toArray();
    auto valid = [](const QJsonArray &a) { return a.size() == 2 && a[0].isDouble() && a[1].isDouble() && std::isfinite(a[0].toDouble()) && std::isfinite(a[1].toDouble()) && a[1].toDouble() >= 0; };
    if (!valid(g)) g = d.value(QStringLiteral("alone")).toArray();
    if (valid(g)) p << QStringLiteral("%1 ± %2").arg(g[0].toDouble(), 0, 'f', 3).arg(g[1].toDouble(), 0, 'f', 3).prepend(g[0].toDouble() >= 0 ? QStringLiteral("+") : QString());
    if (const double n = d.value(QStringLiteral("n")).toDouble(); std::isfinite(n) && n > 0 && std::trunc(n) == n) p << QStringLiteral("n %1").arg(n, 0, 'g', 3);
    if (d.value(QStringLiteral("seen_unknown")).toBool())
        p << QCoreApplication::translate("AutotuneReport", "Observability unknown");
    else if (d.value(QStringLiteral("seen")).isBool() && !d.value(QStringLiteral("seen")).toBool())
        p << QCoreApplication::translate("AutotuneReport", "unseen");
    return p.join(QStringLiteral(" · "));
}

QHash<QString, QString> changedSinceLast(const QJsonObject &report) {
    QHash<QString, QString> out;
    for (const auto &v : report.value(QStringLiteral("diff_vs_last")).toArray()) {
        const QJsonObject o = v.toObject();
        const QJsonValue from = o.value(QStringLiteral("from"));
        const QString was = from.isNull() || from.isUndefined() ? QCoreApplication::translate("AutotuneReport", "not set") : from.isString() ? from.toString() : QString::number(from.toDouble(), 'g', 12);
        out.insert(o.value(QStringLiteral("key")).toString(), QCoreApplication::translate("AutotuneReport", "was %1 (%2)").arg(was, o.value(QStringLiteral("why")).toString()));
    }
    return out;
}

QString scoreTrace(const QJsonArray &trace) {
    QStringList p;
    for (const auto &v : trace) {
        const QJsonObject o = v.toObject();
        const QJsonValue val = o.value(QStringLiteral("value"));
        const QString s = val.isString() ? val.toString() : QString::number(val.toDouble(), 'g', 12);
        const auto score = o.value(QStringLiteral("u"));
        if ((!val.isString() && !val.isDouble()) || !score.isDouble() || !std::isfinite(score.toDouble())) continue;
        p << QStringLiteral("%1 %2").arg(s).arg(score.toDouble(), 0, 'f', 2);
    }
    return p.join(QStringLiteral(" → "));
}


static const char *const OBJECTIVES[] = {"latency", "throughput", "power", "footprint", "stability"};

QString tradeoff(const QJsonObject &candidate) {
    const QJsonObject fx = candidate.value(QStringLiteral("fx")).toObject();
    QStringList p;
    for (const char *k : OBJECTIVES) {
        const QJsonValue v = fx.value(QLatin1String(k));
        if (v.isDouble() && std::isfinite(v.toDouble()) && std::abs(v.toDouble()) >= 0.005)
            p << QStringLiteral("%1 %2").arg(objectiveName(QLatin1String(k))).arg(QString::asprintf("%+.2f", v.toDouble()));
    }
    return p.join(QStringLiteral(" · "));
}

static std::optional<double> utility(const QJsonObject &c, const QJsonObject &w) {
    const QJsonObject fx = c.value(c.contains("score_fx") ? QStringLiteral("score_fx") : QStringLiteral("fx")).toObject();
    if (fx.isEmpty()) return std::nullopt;
    double u = -c.value(c.contains("score_modesty") ? QStringLiteral("score_modesty") : QStringLiteral("modesty")).toDouble(0);
    for (const char *k : OBJECTIVES) u += w.value(QLatin1String(k)).toDouble(0) * fx.value(QLatin1String(k)).toDouble(0);
    return u;
}

int winnerUnder(const QJsonArray &trace, const QJsonObject &weights) {
    const double margin = decisionmargins::value(trace.isEmpty() ? QJsonValue() : trace.first().toObject().value("margin"));
    int best = -1;
    double bestU = 0, reference = 0;
    for (int i = 0; i < trace.size(); ++i) {
        const auto u = utility(trace.at(i).toObject(), weights);
        if (!u) return -1;
        // An alternative has to beat the reference by the helper's margin (autotune.rs MARGIN).
        if (i == 0) reference = *u;
        else if (*u - reference < margin - 1e-9) continue;
        if (best < 0 || *u > bestU) { best = i; bestU = *u; }
    }
    return best;
}

QString decidingObjective(const QJsonArray &trace, const QJsonObject &before, const QJsonObject &after) {
    const int a = winnerUnder(trace, before), b = winnerUnder(trace, after);
    if (a < 0 || b < 0 || a == b) return {};
    const QJsonObject fa = trace.at(a).toObject().value(QStringLiteral("fx")).toObject();
    const QJsonObject fb = trace.at(b).toObject().value(QStringLiteral("fx")).toObject();
    QString which;
    double most = 0;
    for (const char *k : OBJECTIVES) {
        const double dw = after.value(QLatin1String(k)).toDouble(0) - before.value(QLatin1String(k)).toDouble(0);
        const double gain = dw * (fb.value(QLatin1String(k)).toDouble(0) - fa.value(QLatin1String(k)).toDouble(0));
        if (gain > most) { most = gain; which = QLatin1String(k); }
    }
    return which;
}

QString frameReduction(const QJsonObject &figure) {
    const QJsonValue reduction = figure.value(QStringLiteral("reduction"));
    if (!reduction.isDouble()) return QCoreApplication::translate("AutotuneReport", "Unknown");
    const QJsonArray ci = figure.value(QStringLiteral("ci95")).toArray();
    const auto pct = [](const QJsonValue &v) { return QString::number(v.toDouble(), 'f', 1); };
    return ci.size() == 2 ? QStringLiteral("%1% (%2 … %3)").arg(pct(reduction), pct(ci.at(0)), pct(ci.at(1)))
                          : QCoreApplication::translate("AutotuneReport", "%1% (needs two launches of each)").arg(pct(reduction));
}
}
