#pragma once
// Diagnostic history v1 schema and bounded reader.
#include "diagnostichistory.h"
#include "diagreport.h"
#include "diagsources.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
namespace diagnostichistory {
// Values are stored in workspace preferences.
enum class RecordSource { All = 0, Report = 1, HealthLog = 2, KernelLog = 3 };
enum class BootScope { All = 0, Identified = 1, Unresolved = 2 };

constexpr bool matchesScope(RecordSource source, bool identified, RecordSource sourceFilter, BootScope bootFilter) {
    return (sourceFilter == RecordSource::All || source == sourceFilter)
        && (bootFilter == BootScope::All || identified == (bootFilter == BootScope::Identified));
}

struct RecordedEvent {
    QString boot, reportedBoot, time, level, title, detail, id;
    quint64 sequence;
    RecordSource source;
    bool current = false, rotated = false, imported = false;
};

inline QString logName(RecordSource source) {
    return source == RecordSource::HealthLog ? QStringLiteral("health.log") : QStringLiteral("kernel.log");
}

inline RecordedEvent recordedEvent(const diagsrc::LogLine &line, RecordSource source) {
    const QJsonArray fields{logName(source), line.boot, QString::number(line.seq), line.time, line.level,
                            line.kind, line.title, line.text};
    const auto key = QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact),
                                              QCryptographicHash::Sha256);
    return {QString::fromStdString(fullBoot(line.boot.toStdString())),
            diag::redactPrivateText(line.boot).left(80), line.time.left(80), line.level.left(80),
            diag::redactPrivateText(line.title).left(300), diag::redactPrivateText(line.text).left(8192),
            QString::fromLatin1(key.toHex()), line.seq, source};
}

inline QList<RecordedEvent> recordedEvents(const diagsrc::LogTail &health, const diagsrc::LogTail &kernel,
                                           const QList<RecordedEvent> &imported = {}) {
    QList<RecordedEvent> out;
    QHash<QString, qsizetype> seen;
    const auto add = [&](const RecordedEvent &record) {
        if (const auto it = seen.constFind(record.id); it != seen.cend()) {
            auto &event = out[it.value()];
            event.current |= record.current;
            event.rotated |= record.rotated;
            event.imported |= record.imported;
        } else {
            seen.insert(record.id, out.size());
            out.append(record);
        }
    };
    const auto addLog = [&](const diagsrc::LogTail &tail, RecordSource source) {
        for (const auto &line : tail.lines) {
            auto record = recordedEvent(line, source);
            record.current = !line.rotated;
            record.rotated = line.rotated;
            add(record);
        }
    };
    addLog(health, RecordSource::HealthLog);
    addLog(kernel, RecordSource::KernelLog);
    for (const auto &record : imported) add(record);
    // Sequence is only comparable within a known boot. Keep unknown records
    // in scan order and keep tied sequence numbers without assigning causality.
    std::stable_sort(out.begin(), out.end(), [](const RecordedEvent &a, const RecordedEvent &b) {
        if (a.boot != b.boot) return a.boot < b.boot;
        return !a.boot.isEmpty() && a.sequence > b.sequence;
    });
    return out;
}

inline constexpr int ArchiveEntriesPerReport = 20;
inline constexpr int ArchiveFiles = 128;
inline constexpr qint64 ArchiveFileBytes = 1 << 20;
inline constexpr qint64 ArchiveBytes = 32LL << 20;

struct Entry {
    QString id,code,title,boot,reportedBoot,time,locale,note;
    // Compact JSON, parsed only when shown: a QJsonObject costs about nine
    // times the file size, and the archive may hold 32 MiB of snapshots.
    QByteArray snapshot;
    QDateTime capturedAt;
    bool imported = false;
};
struct Archive { QList<Entry> entries; QSet<QString> ambiguousIds; int rejected=0; bool limited=false; };
inline bool validSnapshot(const QJsonObject &snap) {
    if(snap.value("version").toInt()!=1 || !snap.value("code").isString() || !snap.value("title").isString() || !snap.value("records").isArray()) return false;
    const auto level=[](const QJsonValue &v) {return v.isDouble()&&v.toDouble()>=0&&v.toDouble()<=4&&v.toDouble()==v.toInt(-1);};
    const auto strings=[](const QJsonValue &v) {if(!v.isArray()) return false;for(const auto &x:v.toArray()) if(!x.isString()) return false;return true;};
    if(!level(snap.value("verdict"))) return false;
    for(const auto &v:snap.value("records").toArray()) {
        if(!v.isArray()) return false;
        const auto r=v.toArray();if(r.isEmpty()) return false;
        const auto kind=r.at(0).toString();
        if(kind==QLatin1String("finding")) {if(r.size()!=5 || !level(r.at(1)) || !r.at(2).isString() || !r.at(3).isString() || !r.at(4).isString()) return false;}
        else if(kind==QLatin1String("table")) {if(r.size()!=4 || !r.at(1).isString() || !strings(r.at(2)) || !r.at(3).isString()) return false;}
        else if(kind==QLatin1String("row")) {if(r.size()!=5 || !r.at(1).isString() || !strings(r.at(2)) || !strings(r.at(3)) || !level(r.at(4))) return false;}
        else if(kind==QLatin1String("limit")) {if(r.size()!=2 || !r.at(1).isString()) return false;}
        else return false;
    }
    return true;
}
inline QString full(const QString &s) { return QString::fromStdString(fullBoot(s.toStdString())); }
inline QString archiveFileName(const QString &code) {
    return QString::fromLatin1(QCryptographicHash::hash(code.toUtf8(), QCryptographicHash::Sha256).toHex()) + QStringLiteral(".json");
}
inline bool validEntry(const QJsonObject &entry) {
    const auto snapshot = entry.value("snapshot").toObject();
    const auto code = snapshot.value("code").toString();
    return !full(entry.value("id").toString()).isEmpty()
        && !code.trimmed().isEmpty() && code.size() <= 128 && validSnapshot(snapshot);
}
inline bool validArchive(const QJsonObject &archive) {
    return archive.value("version").toInt() == 1 && archive.value("entries").isArray()
        && archive.value("entries").toArray().size() <= ArchiveEntriesPerReport;
}
inline Archive load(const QString &dir) {
    Archive out;
    const auto files=QDir(dir).entryInfoList({QStringLiteral("*.json")},QDir::Files|QDir::NoSymLinks,QDir::Name);
    QSet<QString> ids;
    qsizetype bytes=0; int fileCount=0;
    for(const auto &fi:files) {
        if(++fileCount > ArchiveFiles || bytes >= ArchiveBytes) {out.limited=true;break;}
        if (fi.size() > ArchiveFileBytes) { ++out.rejected; continue; }
        if (fi.size() > ArchiveBytes - bytes) { out.limited=true; continue; }
        const auto data=diagsrc::readRecord(fi.absoluteFilePath(),qMin<qint64>(ArchiveFileBytes,ArchiveBytes - bytes));
        if(!data) {++out.rejected;continue;}
        bytes+=data->size();
        const auto o=QJsonDocument::fromJson(*data).object(); const auto entries=o.value("entries").toArray();
        if (!validArchive(o)) {++out.rejected;continue;}
        for(const auto &v:entries) {
            const auto e=v.toObject(), snap=e.value("snapshot").toObject();
            const auto id=full(e.value("id").toString()), code=snap.value("code").toString();
            if (!validEntry(e) || archiveFileName(code) != fi.fileName()) {++out.rejected;continue;}
            if(ids.contains(id)) {out.ambiguousIds.insert(id);++out.rejected;continue;}
            ids.insert(id);
            const auto boot=e.value("boot").toString();
            const auto time=e.value("time").toString().left(80);
            auto capturedAt=QDateTime::fromString(time,Qt::ISODate);
            if (capturedAt.timeSpec()==Qt::LocalTime) capturedAt=QDateTime();
            out.entries.append({id,code,diag::redactPrivateText(snap.value("title").toString()),full(boot),diag::redactPrivateText(boot).left(80),time,e.value("locale").toString().left(32),diag::redactPrivateText(e.value("note").toString()).left(4096),QJsonDocument(snap).toJson(QJsonDocument::Compact),capturedAt,e.value("imported").toBool()});
        }
    }
    for(qsizetype i=out.entries.size();i>0;--i) if(out.ambiguousIds.contains(out.entries.at(i-1).id)) {out.entries.removeAt(i-1);++out.rejected;}
    // Presentation order only. Wall timestamps are not monotonic causal evidence.
    std::sort(out.entries.begin(),out.entries.end(),[](const Entry &a,const Entry &b) {
        if (a.capturedAt.isValid()!=b.capturedAt.isValid()) return a.capturedAt.isValid();
        if (a.capturedAt.isValid() && a.capturedAt!=b.capturedAt) return a.capturedAt>b.capturedAt;
        return a.id<b.id;
    });
    return out;
}
}
