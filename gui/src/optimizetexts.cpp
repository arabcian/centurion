// The texts Optimizations makes from an answer of the helper; see optimizetexts.h.
#include "optimizetexts.h"
#include "theme.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <algorithm>

namespace optimizetexts {

static QString tr(const char *text) { return QCoreApplication::translate("OptimizeTab", text); }

QStringList swapTiers(const QJsonObject &d) {
    QStringList swap;
    for (const QJsonValue &v : d.value("swap_tiers").toArray()) {
        const QJsonObject o = v.toObject();
        swap << QStringLiteral("%1 (prio %2, %3 MiB used)")
            .arg(o.value("device").toString())
            .arg(o.value("priority").toInt())
            .arg(o.value("used_kib").toVariant().toLongLong() / 1024);
    }
    return swap;
}

QString firmwareLimits(const QJsonObject &d) {
    const QJsonObject fw = d.value("firmware_limits").toObject();
    QStringList values;
    struct Item { const char *label; const char *key; const char *unit; };
    for (const Item &item : { Item{"PL1", "ppt_pl1_spl", "W"}, Item{"PL2", "ppt_pl2_sppt", "W"},
            Item{"PL3", "ppt_pl3_fppt", "W"}, Item{"CPU CL", "ppt_cpu_cl", "W"},
            Item{"GPU cTGP", "gpu_nv_ctgp", "W"}, Item{"CPU temp", "cpu_temp", "°C"},
            Item{"GPU temp", "gpu_temp", "°C"} }) {
        if (fw.contains(QLatin1String(item.key))) values << QString::fromLatin1(item.label) + QLatin1Char(' ')
            + QString::number(fw.value(QLatin1String(item.key)).toInt()) + QString::fromUtf8(item.unit);
    }
    return values.join(QStringLiteral(" · "));
}

QString conflictReport(const QJsonObject &d) {
    QStringList issues;
    for (const QJsonValue &v : d.value("conflicts").toArray()) {
        const QString message = v.toObject().value("message").toString();
        if (!message.isEmpty()) issues << message;
    }
    QString report;
    if (!issues.isEmpty()) report = tr("Optimization conflicts: ") + issues.join(QStringLiteral(" | "));
    if (!d.value("firmware_limits").toObject().isEmpty()) {
        if (!report.isEmpty()) report += QLatin1Char('\n');
        report += tr("Firmware limits (readback): ") + firmwareLimits(d);
    }
    if (const QStringList swap = swapTiers(d); !swap.isEmpty()) {
        if (!report.isEmpty()) report += QLatin1Char('\n');
        report += tr("Swap tiers (read-only): ") + swap.join(QStringLiteral(" → "));
    }
    return report;
}

QString topologyText(const QJsonObject &topology) {
    QStringList lines;
    const int cache = topology.value("cache_ccd").toInt(-1), freq = topology.value("frequency_ccd").toInt(-1);
    for (const auto &cv : topology.value("ccds").toArray()) {
        const QJsonObject c = cv.toObject();
        const int i = c.value("index").toInt();
        QString role = i == cache ? QStringLiteral(" <b style='color:%1'>V-Cache</b>").arg(theme::OK)
                     : i == freq ? QStringLiteral(" <b style='color:%1'>frequency</b>").arg(theme::ACCENT) : QString();
        lines << QStringLiteral("<b>CCD%1</b> · CPUs %2 · %3 MB L3 · max %4 MHz%5").arg(i)
                     .arg(c.value("cpus").toString()).arg(c.value("l3_kib").toInt() / 1024)
                     .arg(c.value("max_khz").toInt() / 1000).arg(role);
    }
    const QJsonObject hy = topology.value("hybrid").toObject();
    if (!hy.isEmpty()) {
        // Intel hybrid: one shared L3, the useful split is P-cores vs E-cores.
        lines.clear();
        const QJsonArray cc = topology.value("ccds").toArray();
        const int l3 = cc.isEmpty() ? 0 : cc.first().toObject().value("l3_kib").toInt() / 1024;
        lines << QStringLiteral("<b style='color:%1'>P-cores</b> · CPUs %2 · max %3 MHz")
                     .arg(theme::ACCENT, hy.value("pcores").toString()).arg(hy.value("pcore_max_khz").toInt() / 1000);
        lines << QStringLiteral("<b style='color:%1'>E-cores</b> · CPUs %2 · max %3 MHz")
                     .arg(theme::OK, hy.value("ecores").toString()).arg(hy.value("ecore_max_khz").toInt() / 1000);
        if (l3 > 0) lines << QStringLiteral("Shared L3 · %1 MB").arg(l3);
    }
    if (lines.isEmpty()) lines << "No L3 topology found.";
    if (topology.value("online").toString() != topology.value("present").toString())
        lines << QStringLiteral("<span style='color:%1'>Online CPUs: %2 of %3 — %4 parked or SMT is off.</span>")
                     .arg(theme::WARN, topology.value("online").toString(), topology.value("present").toString(),
                          hy.isEmpty() ? QStringLiteral("a CCD is") : QStringLiteral("E-cores are"));
    else if (hy.isEmpty() && topology.value("ccds").toArray().size() < 2)
        lines << QStringLiteral("<span style='color:%1'>Single CCD: affinity, workqueue/IRQ steering and CCD parking do not apply.</span>").arg(theme::MUTED);
    return lines.join("<br>");
}

QString liveTip(const QString &key, bool available, const QString &current, const QJsonObject &o) {
    QString liveTip = available ? tr("%1 file(s)").arg(o.value("files").toInt())
                                : tr("Not present on this kernel/hardware");
    if (available && o.value("zone_reclaim_off").toBool())
        liveTip += QLatin1Char('\n') + tr("Local reclaim is off (zone_reclaim_mode = 0). This threshold has no effect.");
    if (const auto irqs = o.value("irqs").toObject(); irqs.value("kept").toInt() > 0) {
        const int kept = irqs.value("kept").toInt(), movable = irqs.value("movable").toInt();
        liveTip += QLatin1Char('\n') + (movable ? tr("%1 of %2 interrupts can be moved. The kernel places the other %3 itself; that is no error.").arg(movable).arg(movable + kept).arg(kept)
                                                : tr("None of the %1 interrupts can be moved: the kernel places them itself.").arg(kept));
        if (key.startsWith(QLatin1String("irq.nvme"))) liveTip += QLatin1Char(' ') + tr("They belong to the disk queues and answer on the core that asked for the data.");
    }
    if (available && o.value("pressure_denom").isDouble() && !current.isEmpty())
        liveTip += QLatin1Char('\n') + tr("VFS cache pressure ratio %1 / %2").arg(current).arg(o.value("pressure_denom").toInteger());
    if (available && o.contains("gc_context")) {
        const auto gc = o.value("gc_context").toObject();
        const auto counter = [&](const char *key, const QString &label) {
            const auto n = gc.value(QLatin1String(key));
            if (n.isDouble()) liveTip += QLatin1Char('\n') + label.arg(n.toInteger());
        };
        counter("gc_min_sleep_time", tr("Minimum GC sleep (ms)  %1"));
        counter("free_segments", tr("Free segments  %1"));
        counter("dirty_segments", tr("Dirty segments  %1"));
        counter("pending_discard", tr("Pending discard commands  %1"));
    }
    if (available && o.contains("npu")) {
        const auto npu = o.value("npu").toObject();
        const auto value = [&](const char *key) { return npu.value(QLatin1String(key)).toVariant().toString(); };
        const auto line = [&](const char *key, const QString &label) { if (npu.contains(QLatin1String(key))) liveTip += QLatin1Char('\n') + label; };
        line("name", tr("NPU  %1").arg(value("name")));
        line("firmware", tr("NPU firmware  %1").arg(value("firmware")));
        line("columns", tr("NPU size  %1 columns × %2 rows").arg(value("columns"), value("rows")));
        line("npu_mhz", tr("NPU clocks  %1 / %2 MHz").arg(value("npu_mhz"), value("h_mhz")));
        line("watts", tr("NPU power  %1 W").arg(value("watts")));
        line("tops", tr("NPU load  %1 of %2 TOPS, %3 of %4 tasks").arg(value("tops"), value("tops_max"), value("tasks"), value("tasks_max")));
    }
    return liveTip;
}

QString runningCalibration(const calibrationjob::Status &job) {
    QString phase;
    if (job.phase == "idle") phase = tr("Idle");
    else if (job.phase == "load") phase = tr("Load");
    else if (job.phase == "io") phase = tr("Storage");
    else if (job.phase == "dev") phase = tr("Devices");
    else if (job.phase == "restoring") phase = tr("Restoring / saving");
    else phase = tr("Preparing");
    if (job.verify) {
        if (job.stale) return tr("Verification status is stale — check recovery before restarting.");
        if (job.state == "stopping") return tr("Stopping verification safely… waiting for restoration.");
        if (job.phase == "restoring") return tr("Verifying %1: restoring / saving results").arg(job.preset);
        return tr("Verifying %1: ABBA block %2/%3 · %4").arg(job.preset).arg(std::max(1,job.session)).arg(job.sessions).arg(phase);
    }
    if (job.stale) return tr("Calibration status is stale — check recovery; start/stop rechecks the active run.");
    if (job.state == "stopping") return tr("Stopping calibration safely… waiting for restoration.");
    if (job.session == 0) return tr("Calibration: preparing session 1 of %1").arg(job.sessions);
    return tr("Calibration: session %1/%2 · %3").arg(job.session).arg(job.sessions).arg(phase)
           + (job.minutesLeft > 0 ? QStringLiteral(" · ") + tr("about %1 min left").arg(job.minutesLeft) : QString());
}

CalibrationText calibrationText(const calibrationjob::Status &job, const QJsonObject &st, const QJsonObject &flag, bool studio) {
    const QString state = st.value("state").toString();
    const QString details = (job.message + (job.detail.isEmpty() ? QString() : QStringLiteral("\n") + job.detail)).toHtmlEscaped();
    QString t, toolTip;
    if (job.valid && job.verify && !job.active &&
        (job.state == "recovery_required" || job.state == "failed" || (state != "running" && state != "waiting"))) {
        if (job.state == "done") t = tr("Verification completed: %1 — see Verification results; no preset applied.").arg(job.preset);
        else if (job.state == "stopped") t = tr("Verification stopped: %1 — recovery journals clear.").arg(job.preset);
        else if (job.state == "recovery_required") t = tr("Verification needs recovery: sudo centurion-calibrate --restore");
        else t = tr("Verification failed or incomplete: %1 — see status and results.").arg(job.preset);
        toolTip = details;
    } else if (job.valid && (job.state == "recovery_required" || job.state == "failed")) {
        t = job.state == "recovery_required" ? tr("Calibration needs recovery: sudo centurion-calibrate --restore") : tr("Calibration failed — see status details.");
        toolTip = details;
    } else if (state == QLatin1String("waiting")) t = tr("boot calibration: %1").arg(st.value("why").toString());
    else if (state == QLatin1String("running")) t = tr("boot calibration: session %1 of %2 running").arg(st.value("session").toInt()).arg(st.value("sessions").toInt());
    else if (job.valid) {
        t = job.state == "done" ? tr("Calibration completed — recovery journals clear.") : tr("Calibration stopped — recovery journals clear.");
        if (job.writeLimited && job.state == "done") t += QLatin1Char(' ') + tr("The storage tests ended at the daily write limit, the others got their time.");
        if (job.reapplied == 1) t += QLatin1Char(' ') + tr("“%1” is active again.").arg(job.reapply);
        else if (job.reapplied == 0) t += QLatin1Char(' ') + tr("“%1” could not be applied again.").arg(job.reapply);
        toolTip = details;
        if (!flag.isEmpty()) toolTip += QStringLiteral("<br>") + tr("Another calibration is scheduled for the next boot.");
    } else if (!flag.isEmpty()) t = tr("calibration scheduled for the next boot (%1 × %2 min)").arg(flag.value("sessions").toInt()).arg(flag.value("budget").toDouble(), 0, 'f', 0);
    else if (state == QLatin1String("done") || state == QLatin1String("incomplete") || state == QLatin1String("stopped"))
        t = tr("boot calibration %1: %2 of %3 session(s)").arg(state).arg(st.value("done").toInt()).arg(st.value("sessions").toInt());
    else t = studio ? tr("Measures what the settings do on this computer. Autotune weighs its proposals with the result.")
                     : tr("Autotune: a hardware-aware preset for the chosen goal, reviewed before anything is applied.");
    return {t, toolTip};
}

}  // namespace optimizetexts
