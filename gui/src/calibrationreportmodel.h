#pragma once
// Native validation and bounded rendering data. No model fitting or inference.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVector>
#include <cmath>
#include <optional>

namespace calibrationreport {
inline constexpr qsizetype maxBytes=16*1024*1024;
inline constexpr qsizetype pageSize=16;
struct Estimate { double mean,lo,hi,sd; };
inline std::optional<Estimate> interval(const QJsonValue &v) {
    if(!v.isObject())return std::nullopt;
    const auto o=v.toObject();
    for(const char *k:{"mean","lo90","hi90","sd"})if(!o.value(k).isDouble()||!std::isfinite(o.value(k).toDouble()))return std::nullopt;
    Estimate e{o.value("mean").toDouble(),o.value("lo90").toDouble(),o.value("hi90").toDouble(),o.value("sd").toDouble()};
    if(e.sd<0||e.lo>e.mean||e.mean>e.hi)return std::nullopt;
    return e;
}
inline std::optional<QJsonObject> parse(const QByteArray &bytes, bool plan) {
    if(bytes.size()>maxBytes)return std::nullopt;
    QJsonParseError error;
    auto doc=QJsonDocument::fromJson(bytes,&error);
    if(error.error!=QJsonParseError::NoError||!doc.isObject())return std::nullopt;
    auto o=doc.object();
    if(o.value("schema").toDouble()!=1||o.value("kind").toString()!=(plan?QStringLiteral("calibration_plan"):QStringLiteral("calibration_report"))
       ||!o.value("phases").isArray()||o.value("phases").toArray().size()>4||!o.value("signature_status").isString())return std::nullopt;
    if(plan && (!o.value("items").isArray()||!o.value("skipped").isArray()||o.value("items").toArray().size()>4096||o.value("skipped").toArray().size()>4096))return std::nullopt;
    if(!plan)for(const auto &p:o.value("phases").toArray()) {
        const auto phase=p.toObject();
        if(!p.isObject()||!phase.value("effects").isArray()||phase.value("effects").toArray().size()>2000)return std::nullopt;
    }
    return o;
}
struct PairedInterval { double mean,se,lo,hi,level; int blocks; };
inline std::optional<PairedInterval> pairedInterval(const QJsonValue &v) {
    const auto o=v.toObject();
    for(const char *k:{"mean","se","blocks","level"})
        if(!o.value(k).isDouble() || !std::isfinite(o.value(k).toDouble()))return {};
    const auto ci=o.value("ci").toArray();
    if(ci.size()!=2 || !ci[0].isDouble() || !ci[1].isDouble() ||
       !std::isfinite(ci[0].toDouble()) || !std::isfinite(ci[1].toDouble()))return {};
    const double n=o.value("blocks").toDouble();
    if(n<2 || n>12 || n!=std::trunc(n))return {};
    PairedInterval x{o.value("mean").toDouble(),o.value("se").toDouble(),ci[0].toDouble(),ci[1].toDouble(),o.value("level").toDouble(),int(n)};
    if(x.se<0 || x.lo>x.mean || x.hi<x.mean || x.level<0.95-1e-9 || x.level>=1)return {};
    return x;
}
inline std::optional<QJsonObject> parseHistory(const QByteArray &bytes) {
    if(bytes.size()>maxBytes)return {};
    QJsonParseError error;
    const auto doc=QJsonDocument::fromJson(bytes,&error);
    if(error.error!=QJsonParseError::NoError || !doc.isObject())return {};
    const auto o=doc.object(), h=o.value("verify").toObject();
    const auto rows=h.value("records").toArray();
    if(o.value("schema").toDouble()!=1 || o.value("kind").toString()!="verification_history" ||
       !o.value("signature_status").isString() || !h.value("records").isArray() || rows.size()>100 ||
       !h.value("total").isDouble() || h.value("total").toDouble()<rows.size())return {};
    for(const auto &r:rows)if(!r.isObject())return {};
    return o;
}
struct Effect { QString key,reference,value; Estimate estimate; QJsonValue seen,z,threshold,unsafe,softUnsafe; };
inline QVector<Effect> effects(const QJsonArray &rows,int objective,const QString &query) {
    QVector<Effect> out;
    if(objective<0||objective>=4)return out;
    for(const auto &v:rows) {
        const auto row=v.toObject();
        if(!row.value("key").isString()||!row.value("reference").isString()||!row.value("value").isString())continue;
        const auto key=row.value("key").toString(),ref=row.value("reference").toString(),value=row.value("value").toString();
        if(!query.isEmpty()&&!QStringLiteral("%1 %2 %3").arg(key,ref,value).contains(query,Qt::CaseInsensitive))continue;
        const auto objectives=row.value("objectives").toArray();
        if(objective>=objectives.size())continue;
        const auto e=interval(objectives.at(objective)); if(!e)continue;
        out.push_back({key,ref,value,*e,row.value("seen"),row.value("seen_z"),row.value("seen_threshold"),row.value("unsafe"),row.value("soft_unsafe")});
    }
    return out;
}
} // namespace calibrationreport
