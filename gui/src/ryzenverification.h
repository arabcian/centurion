#pragma once
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

// CO command acknowledgements and sampled readback are different evidence.
namespace ryzenverification {
inline QString tr(const char *s) { return QCoreApplication::translate("RyzenTab", s); }

struct Report {
    QString summary;
    QString tone;
    QStringList samples;
};

inline Report describe(const QJsonObject &reply, bool ok) {
    const auto verification = reply.value("verification").toString();
    const auto detail = reply.value("verification_detail").toString();
    Report report;
    if (verification == "verified") {
        report.summary = tr("Live CO values verified.");
        report.tone = ok ? "ok" : "cmd";
    } else if (verification == "conflict") {
        report.summary = tr("Live CO values changed between reads; verification conflict.");
        report.tone = "err";
    } else if (verification == "mismatch") {
        report.summary = tr("Live CO values did not match.");
        if (reply.value("verification_class").toString() == "clamped" ||
            reply.value("possible_clamp").toBool()) {
            report.summary += " " + tr("Possible firmware clamping; the cause is not confirmed.");
            if (reply.value("verification_class").toString() == "clamped")
                report.summary += " " + tr("Three stable bounded readbacks support this inference.");
        }
        report.tone = "err";
    } else {
        report.summary = ok ? tr("The SMU acknowledged the write; live CO readback is not verified.")
                            : tr("Live CO readback is not verified.");
        report.tone = "cmd";
    }
    if (!detail.isEmpty()) report.summary += " " + detail;
    for (const auto &entry : reply.value("verification_rows").toArray()) {
        const auto row = entry.toObject();
        if (!row.value("ccd").isDouble() || !row.value("slot").isDouble() ||
            !row.value("requested").isDouble() || !row.value("observed").isDouble()) continue;
        report.samples << tr("CCD%1/S%2: requested %3, observed %4")
            .arg(row.value("ccd").toInt()).arg(row.value("slot").toInt())
            .arg(row.value("requested").toInt()).arg(row.value("observed").toInt());
    }
    return report;
}
}
