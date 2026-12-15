#pragma once
// Health → Monitoring status: what the background collection did this session. The kernel event scan,
// the Kernel Log capture, the helpers and the saved logs report here as they run, so a stalled sampler,
// an unwritable log or kernel records lost before they were read become visible instead of silently
// reading as "no problems". GUI thread only; Qt Core only.
#include <QDateTime>
#include <QJsonObject>
#include <QString>

namespace monitorstatus {

struct Channel {
    QDateTime lastOk, lastFailure;   // invalid = never
    int failures = 0;                // since start-up
    qint64 lost = 0;                 // kernel records overwritten before they were read
    int overruns = 0;                // EPIPE reports
    QString lastError;
};

struct State {
    Channel kernelScan;   // Events & alerts: classified events → health.log
    Channel kernelLog;    // Kernel Log: warnings and worse → kernel.log
    Channel helpers;      // helper processes that failed or returned invalid data
    Channel savedLogs;    // appends to health.log / kernel.log that failed
    QDateTime started = QDateTime::currentDateTimeUtc();
};

State &state();
void noteKernelScan(bool saved, qint64 lost, bool overrun);
void noteKernelLog(bool saved, qint64 lost, bool overrun);
void noteHelperFailure(const QString &what, const QString &error);
void noteLogWriteFailure(const QString &which);
void noteHelperOk();
/// The state as Health Center's Monitoring status (HC52) and coverage (HC05) read it:
/// {kernelScan|kernelLog|helpers|savedLogs: {ok, failures, lost, overruns, error}, kernel_ok, kernel_error}.
QJsonObject toJson();

}  // namespace monitorstatus
