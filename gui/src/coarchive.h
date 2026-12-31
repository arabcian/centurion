#pragma once
// Local evidence archive, deliberately separate from the recovery journal.
#include "diagsources.h"
#include <QFile>
#include <QMap>
#include <QCoreApplication>
#include <QStringList>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QXmlStreamWriter>
#include <optional>
#include <utility>

namespace coarchive {
inline constexpr qint64 limit = 1LL << 20;
inline std::optional<QJsonArray> read(const QString &path) {
    bool missing = false;
    const auto o = diagsrc::loadJson(path, limit, &missing);
    if (missing) return QJsonArray{};
    if (o.value("version").toInt() != 2 || !o.value("history").isArray()) return std::nullopt;
    const auto rows = o.value("history").toArray();
    if (rows.size() > 40) return std::nullopt;
    for (const auto &v : rows) if (!v.isObject()) return std::nullopt;
    return rows;
}
inline QByteArray encode(const QJsonArray &rows) {
    return QJsonDocument(QJsonObject{{"version", 2}, {"history", rows}}).toJson(QJsonDocument::Compact);
}
inline QStringList compare(const QJsonObject &a, const QJsonObject &b) {
    auto tr=[](const char *s){return QCoreApplication::translate("CoSearchDialog",s);};
    const auto fp=a.value("cpu_fingerprint").toString();
    if (fp.isEmpty() || fp!=b.value("cpu_fingerprint").toString()) return {tr("Unknown or different CPU topology. Per-core comparison is unavailable.")};
    auto decode=[](const QJsonObject &r,QMap<QString,int>& values){
        const auto rows=r.value("topology").toArray(); if(rows.isEmpty()||rows.size()>512)return false;
        for(const auto &v:rows){const auto c=v.toObject(); const auto ccd=c.value("ccd").toInteger(-1), slot=c.value("slot").toInteger(-1), val=c.value("value").toInteger(1);
            if(ccd<0||slot<0||val>0||val< -50)return false;
            const auto key=QStringLiteral("CCD %1 / %2").arg(ccd).arg(slot); if(values.contains(key))return false; values.insert(key,int(val));}
        return true;
    };
    QMap<QString,int> x,y;
    if (!decode(a,x)||!decode(b,y)||x.keys()!=y.keys())return {tr("Missing or ambiguous core identity.")};
    QStringList out{tr("Recorded offsets only; this is not a stability comparison.")};
    if(a.value("bios")!=b.value("bios"))out<<tr("BIOS versions differ.");
    if(a.value("mode")!=b.value("mode"))out<<tr("Search modes differ.");
    for(auto it=x.cbegin();it!=x.cend();++it) if(it.value()!=y.value(it.key()))out<<QStringLiteral("%1: %2 → %3").arg(it.key()).arg(it.value()).arg(y.value(it.key()));
    if(x==y)out<<tr("No recorded offset differences.");
    return out;
}
/// One recorded session as Markdown: fixed labels and numeric fields only.
inline QByteArray exportMarkdown(const QJsonObject &record) {
    auto tr=[](const char *s){return QCoreApplication::translate("CoSearchDialog",s);};
    // Export fixed labels and numeric fields only. Do not render archive text as markup.
    QString md=QStringLiteral("# Centurion CO Search\n\n");
    md+=tr("Unexpected reboots: %1").arg(record.value("reboots").toInt());
    md+=QStringLiteral("\n\n")+tr("Verification passed: %1").arg(record.value("verification_passed").toBool()?tr("Yes"):tr("No"));
    md+=QStringLiteral("\n\n")+tr("Stock reset confirmed: %1").arg(record.value("reset_ok").toBool()?tr("Yes"):tr("No"));
    md+=QStringLiteral("\n\n| # | Core index | CO | Planned seconds | Result |\n|---:|---:|---:|---:|---|\n");
    int number=0;
    for (const auto &v:record.value("attempts").toArray()) {
        const auto a=v.toObject();
        auto cell=[&](const char *key) {
            return a.value(key).isDouble()?QString::number(a.value(key).toInt()):QStringLiteral("—");
        };
        const auto result=a.value("observed_result").toString();
        const QString status=result=="interrupted"?tr("Interrupted"):
            !a.value("pass").isBool()?tr("Unknown"):a.value("pass").toBool()?tr("Pass"):tr("Fail");
        md+=QStringLiteral("| %1 | %2 | %3 | %4 | %5 |\n")
            .arg(++number).arg(cell("core"),cell("value"),cell("planned_seconds"),status);
    }
    return md.toUtf8();
}
/// One recorded session as a Phoronix Test Suite result; nullopt when a text of it cannot be written as XML.
inline std::optional<QByteArray> exportXml(const QJsonObject &record) {
    QByteArray bytes;
    QXmlStreamWriter xml(&bytes);
    xml.setAutoFormatting(true);
    xml.writeStartDocument();
    xml.writeStartElement("PhoronixTestSuite");
    xml.writeStartElement("Generated");
    xml.writeTextElement("Title", "Centurion CO Search");
    xml.writeTextElement("Description", record.value("id").toString());
    xml.writeEndElement();
    xml.writeStartElement("System");
    xml.writeTextElement("Identifier", record.value("id").toString());
    xml.writeTextElement("Hardware", record.value("cpu_model").toString());
    xml.writeTextElement("Software", record.value("bios").toString());
    xml.writeEndElement();
    xml.writeStartElement("Result");
    xml.writeTextElement("Identifier","local/centurion-co-1.0.0");
    xml.writeTextElement("Title","CO search attempts");
    xml.writeTextElement("Scale","Attempts");
    xml.writeTextElement("DisplayFormat","BAR_GRAPH");
    xml.writeStartElement("Data");
    xml.writeStartElement("Entry");
    xml.writeTextElement("Identifier",record.value("id").toString());
    xml.writeTextElement("Value",QString::number(record.value("attempts").toArray().size()));
    xml.writeEndElement(); xml.writeEndElement(); xml.writeEndElement();
    auto metric=[&](const QString &title,const QString &scale,int value) {
        xml.writeStartElement("Result");
        xml.writeTextElement("Identifier","local/centurion-co-1.0.0");
        xml.writeTextElement("Title",title);
        xml.writeTextElement("Scale",scale);
        xml.writeTextElement("DisplayFormat","BAR_GRAPH");
        xml.writeStartElement("Data");
        xml.writeStartElement("Entry");
        xml.writeTextElement("Identifier",record.value("id").toString());
        xml.writeTextElement("Value",QString::number(value));
        xml.writeEndElement(); xml.writeEndElement(); xml.writeEndElement();
    };
    metric("Unexpected reboots","Reboots",record.value("reboots").toInt());
    metric("Verification passed","Boolean",int(record.value("verification_passed").toBool()));
    if (record.value("verification_passed").toBool() && record.value("reset_ok").toBool())
        for (const auto &v:record.value("topology").toArray()) {
            const auto core=v.toObject();
            if (!core.value("excluded").toBool() && core.value("value").isDouble())
                metric(QStringLiteral("CCD %1 slot %2").arg(core.value("ccd").toInt()).arg(core.value("slot").toInt()),
                       "CO points",core.value("value").toInt());
        }
    const auto stock=record.value("initial_stock_chunks").toObject();
    for (auto it=stock.constBegin();it!=stock.constEnd();++it)
        metric(QStringLiteral("Stock CPU %1").arg(it.key()),"Chunks per 5 s",it.value().toInt());
    xml.writeEndDocument();
    if (xml.hasError()) return std::nullopt;
    return bytes;
}
// Compare the entire displayed snapshot under the same lock as append. A new
// session or concurrent deletion invalidates the old row index (including legacy IDs).
inline bool remove(const QString &path, const QJsonArray &expected, qsizetype index) {
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(0)) return false;
    auto rows = read(path);
    if (!rows || *rows != expected || index < 0 || index >= rows->size()) return false;
    rows->removeAt(index);
    const auto bytes = encode(*rows);
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        && f.write(bytes) == bytes.size() && f.commit();
}
inline bool append(const QString &path, QJsonObject record) {
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(0)) return false;
    auto rows = read(path);
    if (!rows) return false; // never silently overwrite unreadable or incompatible evidence
    // If an unusually long session exceeds the cap on its own, retain its newest trials
    // and explicitly report how many oldest trials are omitted.
    auto attempts = record.value("attempts").toArray();
    const qsizetype original = attempts.size();
    // Halve the retained tail on each pass to bound serialization work for long runs.
    while (encode(QJsonArray{record}).size() > limit && !attempts.isEmpty()) {
        QJsonArray tail;
        for (qsizetype i = (attempts.size() + 1) / 2; i < attempts.size(); ++i) tail.append(attempts.at(i));
        attempts = std::move(tail);
        record["attempts"] = attempts;
        record["omitted_attempts"] = qint64(original - attempts.size());
    }
    if (encode(QJsonArray{record}).size() > limit) return false;
    rows->append(record);
    while (rows->size() > 40 || encode(*rows).size() > limit) rows->removeAt(0);
    const auto bytes = encode(*rows);
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) && f.write(bytes) == bytes.size() && f.commit();
}
} // namespace coarchive
