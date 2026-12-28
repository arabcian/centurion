#pragma once
// Native validation and bounded rendering data. No model fitting or inference.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <algorithm>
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
/// The settings left out of the measurements (`--parked --json`).
inline std::optional<QJsonObject> parseParked(const QByteArray &bytes) {
    const auto o=QJsonDocument::fromJson(bytes).object();
    if(o.value("schema").toDouble()!=1||o.value("kind").toString()!=QStringLiteral("calibration_parked")||!o.value("signature_status").isString()
       ||!o.value("parked").isArray()||!o.value("taken_back").isArray()||o.value("parked").toArray().size()>4096)return std::nullopt;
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
// Baseline drift (C6): reference-run medians and robust SDs per session and phase, oldest first.
// A record without a valid time or a finite median is left out; a missing SD stays missing.
struct BaselinePoint { qint64 t; QJsonValue session; double median; std::optional<double> sd; QJsonValue src,cx; };
inline bool validTime(const QJsonValue &t) { return t.isDouble()&&t.toDouble()>0&&t.toDouble()<253402300800.0; }
inline std::optional<double> baselineMedian(const QJsonValue &m) {
    const auto a=m.toArray();
    if(a.isEmpty()||!a.at(0).isDouble()||!std::isfinite(a.at(0).toDouble()))return std::nullopt;
    return a.at(0).toDouble();
}
inline QStringList baselineMetrics(const QJsonArray &records,const QString &phase) {
    QStringList out;
    for(const auto &v:records) {
        const auto o=v.toObject();
        if(o.value("phase").toString()!=phase||!validTime(o.value("t")))continue;
        const auto m=o.value("m").toObject();
        for(auto it=m.begin();it!=m.end();++it)if(baselineMedian(it.value())&&!out.contains(it.key()))out<<it.key();
    }
    out.sort();
    return out;
}
inline QVector<BaselinePoint> baselineSeries(const QJsonArray &records,const QString &phase,const QString &metric) {
    QVector<BaselinePoint> out;
    for(const auto &v:records) {
        const auto o=v.toObject();
        if(o.value("phase").toString()!=phase||!validTime(o.value("t")))continue;
        const auto x=o.value("m").toObject().value(metric);
        const auto median=baselineMedian(x);if(!median)continue;
        const auto sd=x.toArray().size()>1?x.toArray().at(1):QJsonValue();
        out.push_back({o.value("t").toInteger(),o.value("sess"),*median,
                       sd.isDouble()&&std::isfinite(sd.toDouble())&&sd.toDouble()>=0?std::optional(sd.toDouble()):std::nullopt,
                       o.value("src"),o.value("cx")});
    }
    std::stable_sort(out.begin(),out.end(),[](const auto &a,const auto &b){return a.t<b.t;});
    return out;
}
// Whether the session's quality record flagged a baseline shift: nullopt when no quality record exists.
inline std::optional<bool> shiftRecorded(const QJsonArray &quality,const QJsonValue &session,const QString &phase) {
    std::optional<bool> out;
    for(const auto &v:quality) {
        const auto o=v.toObject();
        if(o.value("sess")!=session||o.value("phase").toString()!=phase)continue;
        out=o.value("baseline_shift").isArray()&&!o.value("baseline_shift").toArray().isEmpty();
    }
    return out;
}
// Per-session relative run noise of one objective (quality "noise": latency, throughput, power, memory).
struct NoisePoint { qint64 t; QJsonValue session; double noise; };
inline QVector<NoisePoint> noiseSeries(const QJsonArray &quality,const QString &phase,int objective) {
    QVector<NoisePoint> out;
    if(objective<0||objective>=4)return out;
    for(const auto &v:quality) {
        const auto o=v.toObject();const auto n=o.value("noise").toArray();
        if(o.value("phase").toString()!=phase||!validTime(o.value("t"))||objective>=n.size())continue;
        const auto x=n.at(objective);
        if(x.isDouble()&&std::isfinite(x.toDouble())&&x.toDouble()>=0)out.push_back({o.value("t").toInteger(),o.value("sess"),x.toDouble()});
    }
    std::stable_sort(out.begin(),out.end(),[](const auto &a,const auto &b){return a.t<b.t;});
    return out;
}
} // namespace calibrationreport
