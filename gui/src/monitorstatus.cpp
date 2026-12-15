#include "monitorstatus.h"

#include <algorithm>

namespace monitorstatus {

State &state() {
    static State s;
    return s;
}

static void note(Channel &c, bool ok, qint64 lost, bool overrun, const QString &error = {}) {
    const QDateTime now = QDateTime::currentDateTimeUtc();
    if (ok) c.lastOk = now;
    else { c.lastFailure = now; ++c.failures; c.lastError = error; }
    c.lost += std::max<qint64>(0, lost);
    if (overrun) ++c.overruns;
}

void noteKernelScan(bool saved, qint64 lost, bool overrun) {
    note(state().kernelScan, saved, lost, overrun, saved ? QString() : QStringLiteral("health.log"));
    if (!saved) noteLogWriteFailure(QStringLiteral("health.log"));
}

void noteKernelLog(bool saved, qint64 lost, bool overrun) {
    note(state().kernelLog, saved, lost, overrun, saved ? QString() : QStringLiteral("kernel.log"));
    if (!saved) noteLogWriteFailure(QStringLiteral("kernel.log"));
}

void noteHelperFailure(const QString &what, const QString &error) {
    note(state().helpers, false, 0, false, what + QStringLiteral(": ") + error.left(200));
}

void noteLogWriteFailure(const QString &which) { note(state().savedLogs, false, 0, false, which); }

void noteHelperOk() { state().helpers.lastOk = QDateTime::currentDateTimeUtc(); }

static QJsonObject channel(const Channel &c) {
    QJsonObject o{{"failures", c.failures}, {"lost", c.lost}, {"overruns", c.overruns}, {"error", c.lastError}};
    if (c.lastOk.isValid()) o.insert(QStringLiteral("ok"), c.lastOk.toSecsSinceEpoch());
    if (c.lastFailure.isValid()) o.insert(QStringLiteral("failed"), c.lastFailure.toSecsSinceEpoch());
    return o;
}

QJsonObject toJson() {
    const State &s = state();
    const Channel &k = s.kernelScan;
    // The scan works when its last run succeeded (a failure after the last success means it is failing now).
    const bool ok = k.lastOk.isValid() && (!k.lastFailure.isValid() || k.lastOk >= k.lastFailure);
    return QJsonObject{{"kernelScan", channel(s.kernelScan)}, {"kernelLog", channel(s.kernelLog)}, {"helpers", channel(s.helpers)},
                       {"savedLogs", channel(s.savedLogs)}, {"kernel_ok", ok},
                       {"kernel_error", k.lastError.isEmpty() && !k.lastOk.isValid() ? QStringLiteral("no scan has finished yet") : k.lastError},
                       {"started", s.started.toSecsSinceEpoch()}};
}

}  // namespace monitorstatus
