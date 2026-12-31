// The areas of Health → Overview: one table row and three texts each. Every reading comes from the helper's card.
#include "overviewcards.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>

namespace overviewcards {

static QString tr(const char *text) { return QCoreApplication::translate("OverviewPage", text); }

static int number(const QJsonObject &c, const char *key) { return c.value(QLatin1String(key)).toInt(); }
static QString count(const QJsonObject &c, const char *key) { return QString::number(number(c, key)); }

static QString recordedDay(const QJsonObject &c) {
    const QDate day = QDate::fromString(c.value(QStringLiteral("date")).toString(), Qt::ISODate);
    return day.isValid() ? day.toString(Qt::ISODate) : tr("Unknown");
}

static QString sampleDate(const QJsonObject &c) {
    const QString raw = c.value(QStringLiteral("date")).toString();
    const QDate day = QDate::fromString(raw, Qt::ISODate);
    return day.isValid() && day.toString(Qt::ISODate) == raw ? raw : tr("Unknown");
}

static QString kernelFigure(const QJsonObject &c) {
    return tr("%1 in 24 h").arg(number(c, "crit24") + number(c, "err24"));
}

static Facts kernelFacts(const QJsonObject &c) {
    return {{tr("Critical, last 24 h"), count(c, "crit24")}, {tr("Errors, last 24 h"), count(c, "err24")},
            {tr("Critical, last 7 days"), count(c, "crit7")}, {tr("Errors, last 7 days"), count(c, "err7")}};
}

static QString kernelBody(const QJsonObject &c) {
    return tr("Last 24 h: %1 critical, %2 errors. Last 7 days: %3 critical, %4 errors.")
        .arg(number(c, "crit24")).arg(number(c, "err24"))
        .arg(number(c, "crit7")).arg(number(c, "err7"));
}

static QString uncleanFigure(const QJsonObject &c) {
    return tr("%1 of %2 boots").arg(number(c, "unclean")).arg(number(c, "boots"));
}

static Facts uncleanFacts(const QJsonObject &c) {
    return {{tr("Boots checked"), count(c, "boots")}, {tr("Ended unexpectedly"), count(c, "unclean")}, {tr("Marked reviewed"), count(c, "reviewed")}};
}

static QString uncleanBody(const QJsonObject &c) {
    QString text = tr("%1 of the last %2 boots ended unexpectedly.")
                       .arg(number(c, "unclean")).arg(number(c, "boots"));
    if (const int reviewed = number(c, "reviewed")) text += QLatin1Char(' ') + tr("%1 more marked reviewed.").arg(reviewed);
    return text;
}

static QString batteryFigure(const QJsonObject &c) {
    return QStringLiteral("%1 %").arg(c.value(QStringLiteral("health")).toDouble(), 0, 'f', 0);
}

static Facts batteryFacts(const QJsonObject &c) {
    return {{tr("Full charge"), QStringLiteral("%1 Wh").arg(c.value(QStringLiteral("full_wh")).toDouble(), 0, 'f', 1)}, {tr("Measured"), recordedDay(c)}};
}

static QString batteryBody(const QJsonObject &c) {
    return tr("%1 % of design capacity (%2 Wh full, measured %3).")
        .arg(QString::number(c.value(QStringLiteral("health")).toDouble(), 'f', 0))
        .arg(QString::number(c.value(QStringLiteral("full_wh")).toDouble(), 'f', 1))
        .arg(sampleDate(c));
}

static QString diskFigure(const QJsonObject &c) {
    return tr("%1 of %2 clean").arg(number(c, "disks") - number(c, "faulty") - number(c, "caution")).arg(number(c, "disks"));
}

static Facts diskFacts(const QJsonObject &c) {
    Facts facts{{tr("Drives"), count(c, "disks")}, {tr("SMART warnings"), count(c, "faulty")},
                                             {tr("Wear or new media errors"), count(c, "caution")}, {tr("Checked"), recordedDay(c)}};
    if (const QString name = c.value(QStringLiteral("name")).toString(); !name.isEmpty()) facts.append({tr("Drive"), name});
    return facts;
}

static QString diskBody(const QJsonObject &c) {
    // From the recorded SMART samples (Drive health keeps one per day); nothing is read from the drives here.
    const int disks = number(c, "disks");
    const QString date = sampleDate(c);
    const QString name = c.value(QStringLiteral("name")).toString();
    if (const int faulty = number(c, "faulty"))
        return tr("%1 of %2 drive(s) report a SMART warning (%3; checked %4).").arg(faulty).arg(disks).arg(name, date);
    if (const int caution = number(c, "caution"))
        return tr("%1 of %2 drive(s) show wear or new media errors (%3; checked %4).").arg(caution).arg(disks).arg(name, date);
    return tr("%1 drive(s), no SMART warnings (checked %2).").arg(disks).arg(date);
}

static QString coolingFigure(const QJsonObject &c) {
    const QString verdict = c.value(QStringLiteral("verdict")).toString();
    return verdict == QLatin1String("ok") ? tr("Stable") : verdict == QLatin1String("watch") ? tr("Near the limit")
         : verdict == QLatin1String("warn") ? tr("At the limit") : tr("Inconclusive");
}

static Facts coolingFacts(const QJsonObject &c) {
    const qint64 stamp = c.value(QStringLiteral("t")).toInteger();
    return {{tr("Last load test"), stamp > 0 && stamp <= QDateTime::currentSecsSinceEpoch()
                 ? QDateTime::fromSecsSinceEpoch(stamp).date().toString(Qt::ISODate) : tr("Unknown")}};
}

static QString coolingBody(const QJsonObject &c) {
    const QString unknown = tr("Unknown");
    const qint64 stamp = c.value(QStringLiteral("t")).toInteger();
    // The helper uses zero when no cooling run time was recorded.
    const QDate day = stamp > 0 && stamp <= QDateTime::currentSecsSinceEpoch()
        ? QDateTime::fromSecsSinceEpoch(stamp).date() : QDate();
    const QString when = day.isValid() ? day.toString(Qt::ISODate) : unknown;
    const QString verdict = c.value(QStringLiteral("verdict")).toString();
    if (verdict == QLatin1String("ok")) return tr("Last load test (%1): stable.").arg(when);
    if (verdict == QLatin1String("watch")) return tr("Last load test (%1): ran close to the limit.").arg(when);
    if (verdict == QLatin1String("warn")) return tr("Last load test (%1): reached the limit.").arg(when);
    return tr("Last load test (%1): inconclusive.").arg(when);
}

static QString sleepFigure(const QJsonObject &c) {
    const QJsonValue perHour = c.value(QStringLiteral("per_hour"));
    return perHour.isDouble() ? tr("%1 % per hour").arg(perHour.toDouble(), 0, 'f', 1) : tr("%1 sleep(s)").arg(number(c, "sleeps"));
}

static Facts sleepFacts(const QJsonObject &c) {
    const QJsonValue perHour = c.value(QStringLiteral("per_hour"));
    return {{tr("Sleeps, last 7 days"), count(c, "sleeps")},
            {tr("Drain on battery"), perHour.isDouble() ? tr("%1 % per hour").arg(perHour.toDouble(), 0, 'f', 1) : tr("Not measured")},
            {tr("dGPU errors on wake"), count(c, "dgpu_errors")}};
}

static QString sleepBody(const QJsonObject &c) {
    // "sleeps" counts every sleep of the week; the drain comes only from those on battery that were long
    // enough to measure. Without one there is no rate: it used to read "draining 0.0 % per hour".
    const QJsonValue perHour = c.value(QStringLiteral("per_hour"));
    if (!perHour.isDouble())
        return tr("%1 sleep(s) in the last 7 days, none long enough on battery to measure the drain; %2 dGPU error(s) on wake.")
            .arg(number(c, "sleeps"))
            .arg(number(c, "dgpu_errors"));
    return tr("%1 sleep(s) in the last 7 days, draining %2 % per hour on battery; %3 dGPU error(s) on wake.")
        .arg(number(c, "sleeps"))
        .arg(QString::number(perHour.toDouble(), 'f', 1))
        .arg(number(c, "dgpu_errors"));
}

static QString dgpuFigure(const QJsonObject &c) {
    return tr("%1 % awake").arg(c.value(QStringLiteral("awake_pct")).toDouble(), 0, 'f', 0);
}

static Facts dgpuFacts(const QJsonObject &c) {
    // "hours" is the battery time watched today; "awake_pct" the GPU's awake share of it.
    const double hours = c.value(QStringLiteral("hours")).toDouble();
    const double awake = hours * c.value(QStringLiteral("awake_pct")).toDouble() / 100;
    const auto h = [](double v) { return QStringLiteral("%1 h").arg(v, 0, 'f', 1); };
    return {{tr("Time on battery"), h(hours)}, {tr("Awake"), h(awake)}, {tr("Asleep"), h(hours - awake)}};
}

static QString dgpuBody(const QJsonObject &c) {
    return tr("Awake %1 % of the time today (%2 h).")
        .arg(QString::number(c.value(QStringLiteral("awake_pct")).toDouble(), 'f', 0))
        .arg(QString::number(c.value(QStringLiteral("hours")).toDouble(), 'f', 1));
}

static QString backupFigure(const QJsonObject &c) {
    const qint64 age = c.value(QStringLiteral("age_days")).toInteger(-1);
    return age < 0 ? QStringLiteral("—") : age == 0 ? tr("Today") : age == 1 ? tr("1 day ago") : tr("%1 days ago").arg(age);
}

static Facts backupFacts(const QJsonObject &c) {
    const QJsonObject v = c.value(QStringLiteral("verified")).toObject();
    const bool verified = c.value(QStringLiteral("newest_verified")).toBool();
    Facts facts{{tr("Verified"), verified ? tr("Yes") : v.isEmpty() || v.value(QStringLiteral("ok")).toBool() ? tr("Not yet") : tr("Failed")}};
    if (v.isEmpty()) return facts;
    const QDateTime when = QDateTime::fromString(v.value(QStringLiteral("when")).toString(), Qt::ISODate);
    facts.append({v.value(QStringLiteral("ok")).toBool() || verified ? tr("Last verified") : tr("Last tried"),
                  when.isValid() ? when.date().toString(Qt::ISODate) : tr("Unknown")});
    return facts;
}

static QString backupBody(const QJsonObject &c) {
    const QString unknown = tr("Unknown");
    // Feature 53: the newest archive, and the newest one whose verification still matches the file.
    const qint64 age = c.value(QStringLiteral("age_days")).toInteger(-1);
    QString text = age >= 0 ? tr("Last backup %1 day(s) ago.").arg(age) : tr("Last backup date unknown.");
    const QJsonObject v = c.value(QStringLiteral("verified")).toObject();
    const QString rawWhen = v.value(QStringLiteral("when")).toString();
    QString when = unknown;
    if (rawWhen.size() == 10) {
        const QDate day = QDate::fromString(rawWhen, Qt::ISODate);
        if (day.isValid()) when = day.toString(Qt::ISODate);
    } else {
        const QDateTime checked = QDateTime::fromString(rawWhen, Qt::ISODate);
        if (checked.isValid()) when = checked.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    }
    if (c.value(QStringLiteral("newest_verified")).toBool())
        text += QLatin1Char(' ') + (when == unknown ? tr("Archive verified. Verification date unknown.")
                                                  : tr("It was verified on %1.").arg(when));
    else if (!v.isEmpty())
        text += QLatin1Char(' ') + (v.value(QStringLiteral("ok")).toBool()
            ? tr("Not verified yet; the last verified archive is %1 (%2).").arg(v.value(QStringLiteral("name")).toString(), when)
            : tr("Not verified yet; verification of %1 FAILED (%2).").arg(v.value(QStringLiteral("name")).toString(), when));
    else if (c.contains(QStringLiteral("newest")))
        text += QLatin1Char(' ') + tr("No archive has a matching verification record.");
    return text;
}

static constexpr Area Areas[] = {
    {"kernel", QT_TRANSLATE_NOOP("OverviewPage", "Kernel errors"), "monitor", "bug", "danger",
     QT_TRANSLATE_NOOP("OverviewPage", "Live monitoring is unconfirmed. Check Events & Alerts."),
     QT_TRANSLATE_NOOP("OverviewPage", "A recent kernel or driver error was recorded. Review the events before changing any tuning settings."),
     kernelFigure, kernelFacts, kernelBody},
    {"unclean", QT_TRANSLATE_NOOP("OverviewPage", "Unclean shutdowns"), "boot", "plug", "warn",
     QT_TRANSLATE_NOOP("OverviewPage", "No usable boot history. Inspect the recorded sessions."),
     QT_TRANSLATE_NOOP("OverviewPage", "One or more sessions ended unexpectedly. Check the boot history for timing and possible causes."),
     uncleanFigure, uncleanFacts, uncleanBody},
    {"battery", QT_TRANSLATE_NOOP("OverviewPage", "Battery Health"), "battery", "battery", "gpu",
     QT_TRANSLATE_NOOP("OverviewPage", "Capacity data unavailable. Check the battery history."),
     QT_TRANSLATE_NOOP("OverviewPage", "Battery capacity or behavior may need attention. Compare the measured values with previous readings."),
     batteryFigure, batteryFacts, batteryBody},
    {"disk", QT_TRANSLATE_NOOP("OverviewPage", "Drive Health"), "smart", "disk", "cpu",
     // SMART needs the administrator helper, so the Overview never reads it itself: say where the check is.
     QT_TRANSLATE_NOOP("OverviewPage", "No drive check in the last 30 days. Open the details to run one."),
     QT_TRANSLATE_NOOP("OverviewPage", "A drive reports a SMART warning or wear. Back up important files, then review the drive's values."),
     diskFigure, diskFacts, diskBody},
    {"cooling", QT_TRANSLATE_NOOP("OverviewPage", "Cooling test"), "cooling", "fan", "cpu",
     QT_TRANSLATE_NOOP("OverviewPage", "No conclusive result. Open Cooling to run a test."),
     QT_TRANSLATE_NOOP("OverviewPage", "Review the last cooling test and temperatures. A missing test is not evidence of faulty cooling."),
     coolingFigure, coolingFacts, coolingBody},
    {"sleep", QT_TRANSLATE_NOOP("OverviewPage", "Sleep drain"), "sleep", "moon", "purple",
     QT_TRANSLATE_NOOP("OverviewPage", "No recent sleep sessions. Check Sleep & Wake after resuming."),
     QT_TRANSLATE_NOOP("OverviewPage", "Sleep or wake behavior deserves inspection; check the recorded battery drain and resume events."),
     sleepFigure, sleepFacts, sleepBody},
    {"dgpu", QT_TRANSLATE_NOOP("OverviewPage", "dGPU awake time today"), "dgpu", "gpu", "gpu",
     QT_TRANSLATE_NOOP("OverviewPage", "No usable GPU activity sample today. Check dGPU Power."),
     QT_TRANSLATE_NOOP("OverviewPage", "The discrete GPU may be staying awake. Inspect processes keeping it active."),
     dgpuFigure, dgpuFacts, dgpuBody},
    {"backup", QT_TRANSLATE_NOOP("OverviewPage", "Last backup"), "backup", "archive", "accent",
     QT_TRANSLATE_NOOP("OverviewPage", "No backup found in the configured folders. Check the backup paths."),
     QT_TRANSLATE_NOOP("OverviewPage", "Check your most recent backup before making further system changes."),
     backupFigure, backupFacts, backupBody},
};

std::span<const Area> all() { return Areas; }

const Area *find(const QString &id) {
    for (const Area &area : Areas)
        if (id == QLatin1String(area.id)) return &area;
    return nullptr;
}

static const Area *of(const QJsonObject &card) { return find(card.value(QStringLiteral("id")).toString()); }
static bool read(const QJsonObject &card) { return card.value(QStringLiteral("level")).toInt(kNoData) != kNoData; }

QString title(const QString &id) {
    const Area *area = find(id);
    return area ? tr(area->title) : id;
}

QString target(const QString &id) {
    const Area *area = find(id);
    return area ? QString::fromLatin1(area->target) : QStringLiteral("monitor");
}

QString advice(const QString &id) {
    const Area *area = find(id);
    return area ? tr(area->advice) : tr("Review the recorded details of the highlighted item.");
}

QString figure(const QJsonObject &card) {
    const Area *area = of(card);
    return area && read(card) ? area->figure(card) : QStringLiteral("—");
}

Facts facts(const QJsonObject &card) {
    const Area *area = of(card);
    return area && read(card) ? area->facts(card) : Facts{};
}

QString body(const QJsonObject &card) {
    const Area *area = of(card);
    if (!read(card)) return area ? tr(area->empty) : tr("No data yet.");
    return area ? area->body(card) : QString();
}

} // namespace overviewcards
