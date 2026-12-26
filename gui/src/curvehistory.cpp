#include "curvehistory.h"

#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QList>
#include <QRegularExpression>
#include <algorithm>
#include <utility>

namespace curvehistory {
namespace {

constexpr qint64 EVENT_SLACK_S = 60;  // an error logged just after the interval still counts for it

QString groupOf(const QString &kind) { return kind == QLatin1String("gpu_curve") ? QStringLiteral("gpu") : QStringLiteral("cpu"); }

struct Rec { qint64 t; QString boot, group, state, kind, fp; QJsonValue values; };

QList<Rec> journal(const QString &path) {
    QList<Rec> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > (1 << 20)) return out;
    for (const QByteArray &l : f.readAll().split('\n')) {
        const QJsonObject o = QJsonDocument::fromJson(l).object();
        if (o.isEmpty()) continue;
        QString st = o.value("state").toString();
        if (st == QLatin1String("reset")) st = QStringLiteral("stock");
        // fp / values: written by newer helpers (the values themselves; equal names with other values differ in fp).
        QString fp = o.value("fp").toString();
        if (fp.size() != 8 || st == QLatin1String("stock")) fp.clear();
        out.append({o.value("t").toInteger(), o.value("boot").toString(), groupOf(o.value("kind").toString()), st,
                    o.value("kind").toString(), fp, o.value("values")});
    }
    std::stable_sort(out.begin(), out.end(), [](const Rec &a, const Rec &b) { return a.t < b.t; });
    return out;
}

struct Boot { QString id; qint64 start = 0, end = 0; };
struct Interval { QString group, boot8, key; qint64 from, to; };

} // namespace

QString bootId() {
    QFile f(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
}

std::optional<QByteArray> gpuJournalToken(const Sources &from, bool *complete) {
    if (complete) *complete = false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QFile f(from.journal);
    if (!f.exists()) return hash.result();  // nothing has written a curve yet
    if (!f.open(QIODevice::ReadOnly) || f.size() > (4 << 20)) return std::nullopt;
    const auto bytes = f.readAll();
    if (f.error() != QFileDevice::NoError) return std::nullopt;
    if (complete) *complete = true;
    const auto lines = bytes.split('\n');
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto &line = lines.at(i);
        if (line.trimmed().isEmpty()) continue;
        const auto doc = QJsonDocument::fromJson(line);
        // The last one may still be being written. A torn line further up (the machine went down) counts as it is.
        if (!doc.isObject() && i + 1 == lines.size()) { if (complete) *complete = false; continue; }
        if (doc.isObject() && doc.object().value(QStringLiteral("kind")).toString() != QLatin1String("gpu_curve")) continue;
        hash.addData(line);
        hash.addData(QByteArrayView("\n", 1));
    }
    return hash.result();
}

QJsonObject current(const QString &group, const Sources &from) {
    const QString boot = bootId();
    QJsonObject out{{"state", QStringLiteral("stock")}};
    for (const Rec &r : journal(from.journal)) if (r.boot == boot && r.group == group) {
        out = QJsonObject{{"state", r.state}, {"kind", r.kind}};
        if (!r.fp.isEmpty()) out["fp"] = r.fp;
        if (!r.values.isUndefined() && !r.values.isNull()) out["values"] = r.values;
    }
    return out;
}

bool suspect(const Stat &curve, const Stat &stock) {
    return curve.state != QLatin1String("stock") && curve.errors >= 2 && curve.hours >= 0.5
        && curve.rate() > std::max(0.2, 2 * stock.rate());
}

QMap<QString, Stat> stats(int *unmatched, const Sources &from) {
    const QList<Rec> recs = journal(from.journal);
    const QString cur = bootId();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    // Boots: centurion-boot-guard's record, completed by the journal for boots it did not see.
    QMap<QString, Boot> boots;
    {
        QFile f(from.exposure);
        if (f.open(QIODevice::ReadOnly) && f.size() < (4 << 20)) {
            for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).object().value("boots").toArray()) {
                const QJsonObject b = v.toObject();
                Boot x{b.value("boot").toString(), b.value("start").toInteger(), b.value("end").toInteger()};
                if (!x.id.isEmpty()) boots.insert(x.id, x);
            }
        }
    }
    for (const Rec &r : recs) {
        Boot &b = boots[r.boot];
        if (b.id.isEmpty()) { b.id = r.boot; b.start = r.t; }
        b.start = std::min(b.start, r.t);
        if (!b.end || b.end < r.t) b.end = std::max(b.end, r.t);
    }
    if (boots.contains(cur)) boots[cur].end = now;
    // A boot that died without its end: until the next boot started (a lower bound for its last state).
    QList<Boot> order = boots.values();
    std::sort(order.begin(), order.end(), [](const Boot &a, const Boot &b) { return a.start < b.start; });
    for (int i = 0; i + 1 < order.size(); ++i)
        if (order[i].end <= order[i].start) order[i].end = order[i + 1].start;

    QList<Interval> iv;
    QMap<QString, Stat> stats;  // "group|state|fp": the same name with other values is another curve
    for (const Boot &b : order) {
        if (b.end <= b.start) continue;
        for (const char *gc : {"gpu", "cpu"}) {
            const QString g = QLatin1String(gc);
            Rec cur{0, b.id, g, QStringLiteral("stock"), QString(), QString(), QJsonValue()};
            qint64 since = b.start;
            auto close = [&](qint64 to) {
                if (to <= since) return;
                const QString key = g + '|' + cur.state + '|' + cur.fp;
                iv.append({g, b.id.left(8), key, since, to});
                Stat &st = stats[key];
                st.hours += (to - since) / 3600.0;
                st.state = cur.state; st.fp = cur.fp; st.kind = cur.kind;
                if (!cur.values.isUndefined() && !cur.values.isNull()) st.values = cur.values;
            };
            for (const Rec &r : recs) {
                if (r.boot != b.id || r.group != g || r.t < b.start) continue;
                close(r.t);
                cur = r;
                since = r.t;
            }
            close(b.end);
        }
    }

    // Errors from the saved kernel-error log (Monitor page).
    QString dir = from.logDir;
    if (dir.isEmpty()) {
        dir = qEnvironmentVariable("XDG_STATE_HOME");
        if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
        dir += QStringLiteral("/centurion");
    }
    static const QRegularExpression re(QStringLiteral("^(\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d)\\s+boot=(\\S+) seq=\\d+\\s+\\S+\\s+(\\S+)\\s+(.*?)\\s+\\|"));
    for (const QString &name : {QStringLiteral("health.log.1"), QStringLiteral("health.log")}) {
        QFile f(dir + QLatin1Char('/') + name);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        while (!f.atEnd()) {
            const QRegularExpressionMatch m = re.match(QString::fromUtf8(f.readLine()));
            if (!m.hasMatch()) continue;
            const QString kind = m.captured(3).toUpper(), title = m.captured(4);
            QString g;
            if (kind == QLatin1String("XID")) {
                if (title.startsWith(QLatin1String("Xid 154")) || title.startsWith(QLatin1String("Xid 45:"))) continue;
                g = QStringLiteral("gpu");
            } else if (kind == QLatin1String("GSP") || kind == QLatin1String("D3COLD")) g = QStringLiteral("gpu");
            else if (kind == QLatin1String("MCE") || kind == QLatin1String("LOCKUP")) g = QStringLiteral("cpu");
            else continue;
            const qint64 t = QDateTime::fromString(m.captured(1), QStringLiteral("yyyy-MM-dd HH:mm:ss")).toSecsSinceEpoch();
            const QString b8 = m.captured(2);
            const Interval *hit = nullptr;
            for (const Interval &x : std::as_const(iv))
                if (x.group == g && x.boot8 == b8 && t >= x.from && t <= x.to + EVENT_SLACK_S) hit = &x;
            if (!hit) { if (unmatched) ++*unmatched; continue; }
            Stat &s = stats[hit->key];
            ++s.errors;
            if (t >= s.lastT) { s.lastT = t; s.last = m.captured(1) + QStringLiteral("  ") + title.left(60); }
        }
    }
    return stats;
}

} // namespace curvehistory
