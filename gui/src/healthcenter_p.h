#pragma once
// Internals shared by the healthcenter*.cpp files.
#include "healthcenter.h"
#include <QMap>

#include <cmath>

namespace healthcenter {

QString tr(const char *s, const char *disambiguation = nullptr, int n = -1);
/// Same boot: equal ids, or one is the 8-character short form of the other.
inline bool sameBoot(const QString &a, const QString &b) {
    if (a.isEmpty() || b.isEmpty()) return false;
    return a == b || (a.size() == 8 && b.startsWith(a)) || (b.size() == 8 && a.startsWith(b));
}
/// diagsrc::read(root + path).
QString rd(const QString &root, const QString &path, qint64 limit = 64 * 1024);
/// A number read from root + path; NaN when missing or not a number.
double num(const QString &root, const QString &path, bool *ok = nullptr);
QStringList dirs(const QString &root, const QString &path, const QString &pattern = QStringLiteral("*"));
QString when(qint64 secs);
QString fmt(double v, int decimals = 1);
/// The entries of a JSON array, newest (last) first.
inline QList<QJsonValue> newestFirst(const QJsonArray &a) {
    QList<QJsonValue> out;
    out.reserve(a.size());
    for (qsizetype i = a.size(); i-- > 0;) out << a.at(i);
    return out;
}
/// The boot guard already keeps a pressure ring or filesystem history for this machine. The pressure ring counts
/// only with a valid sample of this boot from the last 30 s (pressureRows), not by its modification time alone.
bool systemPressureFresh(qint64 now);
/// The valid rows of the system pressure ring (slot = seq % slots, this boot, at most 6 h old) by time.
QMap<qint64, QJsonObject> pressureRows(const QByteArray &contents, const QString &boot, qint64 now);
/// Same verdict as "the newest pressureRows() sample is at most 30 s old", without parsing every slot.
bool pressureFresh(const QByteArray &contents, const QString &boot, qint64 now);
bool systemFilesystemsFresh(qint64 now);
/// Reading a sleeping or unverified GPU's hwmon attributes can trigger runtime resume.
bool hwmonSafe(const QString &root, const QString &base);
/// Runs the optional commands a report reads (bounded, with timeouts); a report without one runs none.
void readCommands(const QString &code, Sources &s);
/// The run of one command: its stdout, empty when it is missing, failed or timed out.
QString command(const QString &program, const QStringList &args, int timeoutMs = 3000);

// Report groups (healthcenter_incidents.cpp, healthcenter_power.cpp, healthcenter_system.cpp).
diag::Report incidentReport(const QString &code, const Sources &src);
diag::Report powerReport(const QString &code, const Sources &src);
diag::Report systemReport(const QString &code, const Sources &src);

/// A report with code, title and about filled in.
diag::Report make(const QString &code, const QString &about);
/// Hours each boot of `boots` ran (unclean boots: at least a quarter hour), keyed by boot id.
QHash<QString, double> bootHours(const QJsonArray &boots);
/// The kernel.log lines of one boot between two times.
QList<diagsrc::LogLine> kernelBetween(const QList<diagsrc::LogLine> &kernel, const QString &boot, qint64 from, qint64 to);

}  // namespace healthcenter
