#pragma once
#include <QJsonObject>
#include <QString>
#include <QRegularExpression>
#include <algorithm>

namespace calibrationjob {
struct Status {
    QString id, state, phase, message, detail, preset, goal, reapply;
    int session = 0, sessions = 0;
    int minutesLeft = 0;  ///< of the time given; 0 when unknown or used up
    int reapplied = -1;   ///< the preset active before it: 1 applied again, 0 failed, -1 not asked or not yet
    bool writeLimited = false;  ///< the daily disk write limit shortened the storage tests or left them out
    bool valid = false, active = false, stale = false, verify = false;
};
inline Status parse(const QJsonObject &o, qint64 now) {
    Status s;
    s.id = o.value("run_id").toString();
    s.state = o.value("state").toString();
    static const QRegularExpression idPattern(QStringLiteral("^[a-fA-F0-9]{32}$"));
    if (o.value("version").toInteger(-1) != 1 || !idPattern.match(s.id).hasMatch()) return {};
    s.active = s.state == "starting" || s.state == "running" || s.state == "stopping";
    if (!s.active && s.state != "done" && s.state != "stopped" && s.state != "failed" && s.state != "recovery_required") return {};
    const qint64 updated = o.value("updated").toInteger(-1);
    s.stale = s.active && (updated < 0 || updated > now + 5 || now - updated > 20);
    const auto kind=o.value("kind");
    if (!kind.isUndefined() && kind != QLatin1String("verify") && kind != QLatin1String("calibrate")) return {};
    s.verify=kind==QLatin1String("verify");
    if (s.verify) {
        s.preset=o.value("preset").toString();
        s.goal=o.value("goal").toString();
        static const QRegularExpression namePattern(QStringLiteral("^[A-Za-z0-9_ ][A-Za-z0-9 _.\\-]{0,63}$"));
        if (!namePattern.match(s.preset).hasMatch() || s.preset.contains("..") ||
            (s.goal!="gaming" && s.goal!="desktop" && s.goal!="throughput" && s.goal!="powersave")) return {};
    }
    s.sessions = o.value("sessions").toInt();
    s.session = o.value("session").toInt();
    if (s.sessions < 1 || s.sessions > 12 || s.session < 0 || s.session > s.sessions) return {};
    if (s.verify && s.sessions != 4) return {};
    s.phase = o.value("phase").toString();
    if (s.phase != "idle" && s.phase != "load" && s.phase != "io" && s.phase != "dev" && s.phase != "restoring") s.phase = "preparing";
    s.message = o.value("message").toString().left(500);
    s.detail = o.value("detail").toString().left(500);
    if (!s.verify) {
        s.writeLimited = o.value("write_limited").toBool();
        const qint64 started = o.value("started").toInteger(0), budget = o.value("budget").toInteger(0);
        if (started > 0 && now >= started && budget >= 5 && budget <= 60) s.minutesLeft = int(std::max<qint64>(0, s.sessions * budget - (now - started) / 60));
        s.reapply = o.value("reapply").toString().left(64);
        if (!s.reapply.isEmpty() && o.value("reapplied").isBool()) s.reapplied = o.value("reapplied").toBool();
    }
    s.valid = true;
    return s;
}
}
