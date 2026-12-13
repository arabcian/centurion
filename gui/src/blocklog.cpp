#include "blocklog.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

#include <algorithm>

static constexpr int ALERT_GAP_MS = 10000;

static QString str(const QJsonObject &o, const char *k) { return o.value(QLatin1String(k)).toString(); }
static QString endpoint(const QString &ip, int port) {
    return (ip.contains(QLatin1Char(':')) ? QLatin1Char('[') + ip + QLatin1Char(']') : ip) + QLatin1Char(':') + QString::number(port);
}
static QString baseName(const QString &path) {
    return path.mid(std::max(path.lastIndexOf(QLatin1Char('/')), path.lastIndexOf(QLatin1Char('\\'))) + 1);
}

BlockLog::BlockLog(QObject *parent, const QString &file)
    : QObject(parent), file_(file), dir_(QFileInfo(file).absolutePath()), watch_(new QFileSystemWatcher(this)) {
    // inotify, also while the window sits in the tray (tray alerts).
    auto *settle = new QTimer(this);
    settle->setSingleShot(true);
    settle->setInterval(400);
    connect(settle, &QTimer::timeout, this, [this] { watch(); read(true); });
    connect(watch_, &QFileSystemWatcher::fileChanged, settle, qOverload<>(&QTimer::start));
    connect(watch_, &QFileSystemWatcher::directoryChanged, settle, qOverload<>(&QTimer::start));
    watch();
    read(false);
}

void BlockLog::watch() {
    for (const QString &p : {dir_, file_})
        if (QFileInfo::exists(p) && !watch_->files().contains(p) && !watch_->directories().contains(p)) watch_->addPath(p);
}

QStringList BlockLog::keysOldestFirst() const {
    QStringList keys = rows_.keys();
    std::sort(keys.begin(), keys.end(), [this](const QString &a, const QString &b) { return rows_.value(a).seq < rows_.value(b).seq; });
    return keys;
}

void BlockLog::read(bool announce) {
    QFile f{file_};
    if (!f.open(QIODevice::ReadOnly) || f.size() < pos_) {  // cleared or rotated: start over
        const bool had = !rows_.isEmpty() || pos_;
        rows_.clear();
        pos_ = 0;
        if (had) Q_EMIT reset();
        if (!f.isOpen()) return;
    }
    f.seek(pos_);
    // One light record per program|destination; the hits of a batch add up before anything is shown.
    QHash<QString, Row> seen;
    int fresh = 0;
    QString first;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine();
        if (!line.endsWith('\n')) break;  // half-written line: next time
        pos_ += line.size();
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        const QString exe = str(o, "exe"), dst = str(o, "dst");
        if (exe.isEmpty() || dst.isEmpty()) continue;
        const QString dest = str(o, "proto").toUpper() + QLatin1Char(' ') + endpoint(dst, o.value(QLatin1String("dport")).toInt());
        Row &e = seen[exe + QLatin1Char('|') + dest];
        if (!e.hits++) { e.exe = exe; e.dst = dst; e.dest = dest; e.host = str(o, "host"); }
        e.seq = ++seq_;
        e.when = QDateTime::fromSecsSinceEpoch(o.value(QLatin1String("ts")).toInteger()).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (!fresh++) first = baseName(exe) + QStringLiteral(" → ") + dest;
    }
    if (seen.isEmpty()) return;
    // Merge with what was kept (hits add up; the first sighting's DNS name stays), then keep the newest MAX_ROWS.
    QStringList touched;
    touched.reserve(seen.size());
    for (auto e = seen.cbegin(); e != seen.cend(); ++e) {
        Row &r = rows_[e.key()];
        if (r.hits) {
            r.hits += e->hits;
            r.seq = e->seq;
            r.when = e->when;
        } else {
            r = e.value();
        }
        touched << e.key();
    }
    if (rows_.size() > MAX_ROWS) {
        QStringList keys = keysOldestFirst();
        for (int i = 0, drop = int(rows_.size()) - MAX_ROWS; i < drop; ++i) rows_.remove(keys.at(i));
    }
    touched.removeIf([this](const QString &k) { return !rows_.contains(k); });
    std::sort(touched.begin(), touched.end(), [this](const QString &a, const QString &b) { return rows_.value(a).seq < rows_.value(b).seq; });
    Q_EMIT updated(touched);
    if (announce && fresh && (!lastAlert_.isValid() || lastAlert_.elapsed() > ALERT_GAP_MS)) {
        lastAlert_.start();
        Q_EMIT alert(QStringLiteral("Network Guard"),
                     QStringLiteral("Blocked ") + first + (fresh > 1 ? QStringLiteral(" (+%1 more)").arg(fresh - 1) : QString()));
    }
}
