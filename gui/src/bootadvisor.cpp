#include "bootadvisor.h"
#include "knobrow.h"
#include "sysinfo.h"
#include "theme.h"
#include "userhelper.h"
#include "tunejournal.h"
#include "bootreceiptcoverage.h"
#include "diagnostichistory.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDir>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QHeaderView>
#include <QTableWidget>
#include <QPointer>
#include <QVariantMap>
#include <QFile>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSysInfo>
#include <QTabWidget>
#include <QVBoxLayout>

static QString readAll(const QString &p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    QByteArray data;
    char buf[4096];
    while (data.size() < 256 * 1024) {  // chunked: QFile::read(256 KiB) allocates the full size per call
        const qint64 n = f.read(buf, sizeof buf);
        if (n <= 0) break;
        data.append(buf, int(n));
    }
    return QString::fromUtf8(data).trimmed();
}

// Read once per refresh (≈45 status checks consult it), not once per check.
static QStringList g_cmdline;
static void reloadCmdline() { g_cmdline = readAll("/proc/cmdline").split(' ', Qt::SkipEmptyParts); }
static bool onCmdline(const QString &tok) { return g_cmdline.contains(tok); }

static bool cpuFlag(const QString &f) {
    // First "flags" line of /proc/cpuinfo, parsed once (the file is ~100 KB on a 32-thread CPU).
    static const QStringList flags = [] {
        QFile file(QStringLiteral("/proc/cpuinfo"));
        if (!file.open(QIODevice::ReadOnly)) return QStringList();
        while (!file.atEnd()) {
            const QByteArray line = file.readLine();
            if (line.startsWith("flags")) return QString::fromLatin1(line.mid(line.indexOf(':') + 1)).split(' ', Qt::SkipEmptyParts);
        }
        return QStringList();
    }();
    return flags.contains(f);
}

static QLabel *muted(const QString &t) {
    auto *l = new QLabel(t);
    l->setProperty("role", "muted");
    l->setWordWrap(true);
    return l;
}

namespace {
// Explicitly requested, read-only. Do not run systemctl/rc-service or infer
// successful application from a service's enabled/started state.
void inspectBootService(QWidget *parent) {
    auto tr = [](const char *s) { return QCoreApplication::translate("BootServiceInspector", s); };
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("bootServiceInspector")); dlg.setWindowTitle(tr("Boot Service Inspector")); dlg.resize(900, 680);
    auto *layout = new QVBoxLayout(&dlg);
    auto *hint = new QLabel(tr("Service state is not proof that tuning was applied. Compare saved values with live readback in Optimizations. No services are started or changed.")); hint->setWordWrap(true); layout->addWidget(hint);
    auto *out = new QPlainTextEdit; out->setReadOnly(true); layout->addWidget(out, 1);
    auto append = [out](const QString &line) { out->appendPlainText(line); };
    const auto boot = readAll(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    append(tr("Current boot ID: %1").arg(boot.isEmpty() ? tr("Unknown") : boot));
    QFile guard(QStringLiteral("/var/lib/centurion/boot-guard.json"));
    const auto unknown = tr("Unknown");
    if (guard.open(QIODevice::ReadOnly)) {
        const auto data = guard.read(16385); const auto obj = data.size() <= 16384 ? QJsonDocument::fromJson(data).object() : QJsonObject{};
        const auto id = obj.value("boot_id").toString(), state = obj.value("state").toString();
        append(tr("Boot guard: %1").arg(!boot.isEmpty() && id == boot && (state == "armed" || state == "ok" || state == "paused") ? state : unknown));
        if (!id.isEmpty() && id != boot) append(tr("Guard record belongs to another boot: %1").arg(id));
        if (obj.value("tripped").isBool()) append(tr("Recorded guard trip: %1").arg(obj.value("tripped").toBool() ? tr("Yes") : tr("No")));
    } else append(tr("Boot guard record unavailable: %1").arg(guard.errorString()));
    if (QFileInfo::exists(QStringLiteral("/run/openrc"))) {
        append(tr("OpenRC evidence"));
        const QDir runlevels(QStringLiteral("/etc/runlevels")); QStringList enabled;
        bool readable = runlevels.exists() && QFileInfo(runlevels.absolutePath()).isReadable();
        if (readable) for (const auto &name : runlevels.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const auto dir = runlevels.filePath(name); if (!QFileInfo(dir).isReadable()) { readable = false; continue; }
            const QFileInfo link(QDir(dir).filePath(QStringLiteral("centurion-tune")));
            if (link.exists() || link.isSymLink()) enabled << name;
        }
        append(tr("Runlevel entries: %1").arg(!enabled.isEmpty() ? enabled.join(", ") : readable ? tr("None found") : unknown));
        const auto marker = [&](const QString &state) { const QFileInfo dir(QStringLiteral("/run/openrc/") + state); if (!dir.isDir() || !dir.isReadable()) return unknown; const QFileInfo f(dir.absoluteFilePath() + QStringLiteral("/centurion-tune")); return f.exists() || f.isSymLink() ? tr("Present") : tr("Not found"); };
        append(tr("Started marker: %1").arg(marker(QStringLiteral("started"))));
        append(tr("Failed marker: %1").arg(marker(QStringLiteral("failed"))));
        append(tr("OpenRC markers do not establish when or which settings were applied."));
    }
    if (QFileInfo::exists(QStringLiteral("/run/systemd/system"))) {
        append(tr("systemd read-only properties"));
        const auto bus = QDBusConnection::systemBus();
        const QString svc = QStringLiteral("org.freedesktop.systemd1"), mgr = QStringLiteral("/org/freedesktop/systemd1"), manager = svc + QStringLiteral(".Manager");
        auto query = [bus,svc,mgr,manager](const QString &method) { auto m = QDBusMessage::createMethodCall(svc,mgr,manager,method); m << QStringLiteral("centurion-tune.service"); return bus.asyncCall(m, 3000); };
        auto *enabled = new QDBusPendingCallWatcher(query(QStringLiteral("GetUnitFileState")), &dlg);
        QObject::connect(enabled, &QDBusPendingCallWatcher::finished, &dlg, [append,tr](QDBusPendingCallWatcher *w) { QDBusPendingReply<QString> r = *w; append(tr("Unit file state: %1").arg(r.isError() ? r.error().name() : r.value())); w->deleteLater(); });
        auto *unit = new QDBusPendingCallWatcher(query(QStringLiteral("GetUnit")), &dlg);
        QObject::connect(unit, &QDBusPendingCallWatcher::finished, &dlg, [&,append,tr,bus,svc](QDBusPendingCallWatcher *w) {
            QDBusPendingReply<QDBusObjectPath> r = *w; w->deleteLater();
            if (r.isError()) { append(tr("Loaded unit unavailable: %1").arg(r.error().name())); return; }
            for (const auto &type : {QStringLiteral("Unit"), QStringLiteral("Service")}) {
                auto m = QDBusMessage::createMethodCall(svc,r.value().path(),QStringLiteral("org.freedesktop.DBus.Properties"),QStringLiteral("GetAll")); m << (svc + QLatin1Char('.') + type);
                auto *props = new QDBusPendingCallWatcher(bus.asyncCall(m, 3000), &dlg);
                QObject::connect(props, &QDBusPendingCallWatcher::finished, &dlg, [append,tr,type,unknown](QDBusPendingCallWatcher *w2) {
                    QDBusPendingReply<QVariantMap> pr = *w2; w2->deleteLater(); if (pr.isError()) { append(tr("Properties unavailable: %1").arg(pr.error().name())); return; }
                    const auto v = pr.value();
                    const auto field = [&](const char *k) { const auto val = v.value(QLatin1String(k)); return val.isValid() ? val.toString() : unknown; };
                    if (type == "Unit") { append(tr("Load state: %1").arg(field("LoadState"))); append(tr("Active state: %1").arg(field("ActiveState"))); append(tr("Substate: %1").arg(field("SubState"))); }
                    else { append(tr("Service result: %1").arg(field("Result"))); append(tr("Main exit status: %1").arg(field("ExecMainStatus"))); bool ok = false; const auto us = v.value("ExecMainExitTimestamp").toULongLong(&ok); append(tr("Last main process exit: %1").arg(ok && us > 0 && us/1000 < 253402300800000ULL ? QDateTime::fromMSecsSinceEpoch(qint64(us/1000)).toString(Qt::ISODate) : unknown)); }
                });
            }
        });
    } else if (!QFileInfo::exists(QStringLiteral("/run/openrc"))) append(tr("Supported running init system not detected."));
    auto *receiptBox = new QGroupBox(tr("Last recorded boot helper attempt"), &dlg);
    auto *receiptLayout = new QVBoxLayout(receiptBox);
    auto *receiptInfo = new QLabel(tr("Reading boot helper receipt…")); receiptInfo->setWordWrap(true); receiptInfo->setTextFormat(Qt::PlainText); receiptLayout->addWidget(receiptInfo);
    auto *table = new QTableWidget(0,6); table->setHorizontalHeaderLabels({tr("Setting"),tr("Requested value"),tr("Written"),tr("Verified"),tr("Missing"),tr("Outcome")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows); table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch); table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::ResizeToContents); table->horizontalHeader()->setStretchLastSection(true);
    receiptLayout->addWidget(table); layout->addWidget(receiptBox,2);
    userhelper::run(QJsonObject{{"op","boot_receipt"}}, &dlg, [boot,receiptInfo,table,tr](const QJsonObject &reply) {
        const auto r=reply.value("receipt").toObject();
        if (!reply.value("ok").toBool() || r.value("version").toInt()!=1 || diagnostichistory::fullBoot(boot.toStdString()).empty() || r.value("boot_id").toString()!=boot) {
            receiptInfo->setText(tr("No current-boot helper receipt is available. Enabled or active does not imply applied.")); return;
        }
        auto timestamp = [tr](const QJsonValue &v) { const auto t=v.toInteger(-1); return t>0 && t<253402300800LL ? QDateTime::fromSecsSinceEpoch(t).toLocalTime().toString(Qt::ISODate) : tr("Unknown"); };
        const QString started=timestamp(r.value("started"));
        if (r.value("phase").toString()==QStringLiteral("pending")) { receiptInfo->setText(tr("Started: %1 — no completed helper receipt (running or interrupted).").arg(started)); return; }
        if (r.value("phase").toString()!=QStringLiteral("returned") || !r.value("ok").isBool()) { receiptInfo->setText(tr("Invalid boot helper receipt.")); return; }
        const auto rows=r.value("results").toArray(); const auto requested=r.value("boot_requested").toArray();
        if (rows.size()>1024 || requested.size()>1024) { receiptInfo->setText(tr("Invalid boot helper receipt.")); return; }
        QStringList lines{tr("Started: %1; returned: %2").arg(started,timestamp(r.value("finished"))),
            tr("Helper reported result: %1").arg(r.value("ok").toBool()?tr("Returned success"):tr("Returned failure"))};
        if (r.value("applied").isBool() && !r.value("applied").toBool()) lines << tr("Preset was not applied by this invocation.");
        if (r.value("boot_preset_name").isString()) lines << tr("Preset: %1").arg(r.value("boot_preset_name").toString());
        if (r.value("message").isString()) lines << r.value("message").toString().left(1024);
        if (r.value("has_error").toBool()) lines << tr("Helper reported an error. See the service log for details.");
        if (r.value("wake_error_count").toInteger()>0) lines << tr("Wake source errors: %1").arg(r.value("wake_error_count").toInteger());
        if (r.value("wireless_warning_count").toInteger()>0) lines << tr("Wireless policy warnings: %1").arg(r.value("wireless_warning_count").toInteger());
        if (r.value("guard_armed").toBool()) lines << tr("A pressure guard was armed; later rollback is not covered by this receipt.");
        using tunereceipt::Status;
        auto statusText=[tr](Status status) { switch(status) {
            case Status::Match:return tr("Matched at readback"); case Status::Mismatch:return tr("Mismatch"); case Status::Skipped:return tr("Skipped");
            case Status::Failed:return tr("Failed"); case Status::Partial:return tr("Partial"); case Status::Unverified:return tr("Unverified"); default:return tr("Unknown"); }};
        std::vector<std::string> expected; std::vector<bootreceiptcoverage::Row> evidence;
        for (const auto &v : requested) expected.push_back(v.toString().toStdString());
        auto count=[](const QJsonObject &o,const char *key) { const auto n=o.value(QLatin1String(key)).toInteger(-1); return n>=0?QString::number(n):QStringLiteral("—"); };
        auto add=[table](const QStringList &cells) { const int i=table->rowCount(); table->insertRow(i); for(int j=0;j<cells.size();++j) table->setItem(i,j,new QTableWidgetItem(cells.at(j))); };
        for (const auto &v:rows) { const auto o=v.toObject(); const auto key=o.value("key").toString();
            const auto status=tunejournal::status(o); evidence.push_back({key.toStdString(),status});
            const auto value=o.value("value"); add({key,value.isString()?value.toString():value.isDouble()?QString::number(value.toInteger()):QStringLiteral("—"),count(o,"written"),count(o,"readback_matched"),count(o,"readback_missing"),statusText(status)});
        }
        const auto coverage=bootreceiptcoverage::assess(expected,evidence);
        for (const auto &key:coverage.missing) add({QString::fromStdString(key),QStringLiteral("—"),QStringLiteral("—"),QStringLiteral("—"),QStringLiteral("—"),tr("No receipt")});
        if (!coverage.consistent) lines << tr("Receipt keys are inconsistent; no aggregate verification is claimed.");
        else if (coverage.requested>0) lines << tr("Matched at recorded readback: %1 / %2 requested settings.").arg(qulonglong(coverage.matched)).arg(qulonglong(coverage.requested));
        lines << tr("Historical boot-helper result only; not proof of current values or service invocation.");
        receiptInfo->setText(lines.join(QLatin1Char('\n')));
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons); QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
}
}

BootAdvisor::BootAdvisor(QWidget *parent) : QWidget(parent) {
    reloadCmdline();
    const bool amd = sysinfo::isAmd();
    const auto always = [] { return true; };
    QString grp;  // section the following cmd() items go to
    auto cmd = [&](QString text, QString why, bool suggest, bool caution, std::function<bool()> app, std::function<int()> st) {
        const QString key = text.contains('=') && !text.contains(' ') && !text.startsWith("pci=")
            ? text.section('=', 0, 0) : QString();
        items_.append({grp, text, why, suggest && !caution, caution, app, st, key});
    };
    auto param = [](const QString &mod, const QString &p) { return readAll("/sys/module/" + mod + "/parameters/" + p); };
    auto hasParam = [](const QString &mod, const QString &p) { return QFile::exists("/sys/module/" + mod + "/parameters/" + p); };
    auto vuln = [](const QString &name) { return readAll("/sys/devices/system/cpu/vulnerabilities/" + name); };
    auto excl = [this](const QString &key) { items_.last().excl = key; };
    // Hybrid mode = an AMD *display* controller on the PCI bus (any other AMD
    // device — USB, audio, PSP — is there on every AMD platform).
    const bool hybrid = [] {
        const QDir d(QStringLiteral("/sys/bus/pci/devices"));
        for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System))
            if (readAll(d.filePath(e) + "/vendor") == "0x1002" && readAll(d.filePath(e) + "/class").startsWith("0x03")) return true;
        return false;
    }();
    auto tokenOr = [](QString tok, std::function<int()> live) { return [tok, live] { return onCmdline(tok) ? 1 : live ? live() : 0; }; };

    // ── kernel command line ──
    grp = QStringLiteral("Latency");
    cmd("preempt=full", tr("Fully preemptible kernel (PREEMPT_DYNAMIC kernels only): lower worst-case scheduling latency for the "
        "desktop, audio and games, at a small throughput cost."),
        true, false, [] { return QSysInfo::kernelVersion().contains("PREEMPT_DYNAMIC") || readAll("/proc/version").contains("PREEMPT_DYNAMIC"); },
        tokenOr("preempt=full", {}));
    excl("preempt-mode");
    cmd("nowatchdog", tr("Disables the soft/hard lockup detectors (a periodic timer interrupt on every CPU). Less background jitter; "
        "the kernel no longer reports lockups by itself."), false, true, always, tokenOr("nowatchdog", {}));
    cmd("nmi_watchdog=0", tr("No NMI watchdog: frees one hardware performance counter per CPU (profilers, MangoHud) and removes its "
        "periodic NMI."), false, true, always,
        tokenOr("nmi_watchdog=0", [] { return readAll("/proc/sys/kernel/nmi_watchdog") == "0" ? 1 : 0; }));
    cmd("tsc=nowatchdog", tr("Stops the clocksource watchdog from periodically cross-checking the TSC against HPET: one less "
        "timer interrupt source, meant for tight latency requirements. Only on a stable TSC — if dmesg ever shows "
        "\"Marking TSC unstable\", leave this out."), false, true, always, tokenOr("tsc=nowatchdog", {}));
    excl("tsc-reliability");
    cmd("threadirqs", tr("Runs device interrupt handlers as kernel threads, so their priority can be set (rtirq, rtkit): "
        "the classic fix for audio crackle and input jitter under load. Slightly more overhead per interrupt."),
        false, false, always, tokenOr("threadirqs", {}));
    cmd("skew_tick=1", tr("Offsets each CPU's timer tick so they do not all fire at once and contend on the same kernel locks: "
        "smoother jitter on many-core CPUs. Costs a little power (CPUs wake at different moments)."),
        false, false, always, tokenOr("skew_tick=1", {}));
    cmd("rcupdate.rcu_expedited=1", tr("Makes RCU grace periods expedited: kernel operations that wait for RCU (module load, "
        "network and cgroup changes, some driver paths) finish much sooner. Sends more IPIs; small power cost. "
        "Kernel documentation warns that it can raise real-time latency and power draw. Optimize → Scheduler changes it without a reboot."),
        false, false, always, tokenOr("rcupdate.rcu_expedited=1", [param] { return param("rcupdate", "rcu_expedited") == "1" ? 1 : 0; }));
    cmd("cpuidle.governor=teo", tr("Boot with the teo idle governor (CPU tab switches it at runtime): better C-state choices on CPUs "
        "with few idle states, like Zen."), false, false,
        [] { return readAll("/sys/devices/system/cpu/cpuidle/available_governors").contains("teo"); },
        tokenOr("cpuidle.governor=teo", [] { return readAll("/sys/devices/system/cpu/cpuidle/current_governor") == "teo" ? 1 : 0; }));
    excl("idle-governor");

    cmd("rcu_nocbs=all", tr("Offloads RCU callback processing from every CPU to rcuo kthreads the scheduler can move around: "
        "fewer softirq bursts on the CPU a game or audio thread is running on. Needs CONFIG_RCU_NOCB_CPU (no-op without it)."),
        false, false, always, tokenOr("rcu_nocbs=all", {}));
    cmd("usbcore.autosuspend=-1", tr("Never autosuspend USB devices: no wake-up lag on the first move of a mouse / wireless dongle, "
        "and fixes devices that drop off after idle. A little idle power per device."), false, false,
        [hasParam] { return hasParam("usbcore", "autosuspend"); },
        tokenOr("usbcore.autosuspend=-1", [param] { return param("usbcore", "autosuspend") == "-1" ? 1 : 0; }));
    cmd("mce=ignore_ce", tr("Ignores corrected machine-check errors: removes the periodic CMCI/MCE polling timer (a real-time tuning "
        "classic). Corrected cache / memory errors are then no longer logged — you lose the early warning of failing RAM."),
        false, true, always, tokenOr("mce=ignore_ce", {}));
    cmd("tsc=reliable", tr("Declares the TSC reliable: no clocksource watchdog and no fallback to HPET at runtime. Stronger than "
        "tsc=nowatchdog — only when the TSC has never been marked unstable on this machine."), false, true,
        [] { return cpuFlag("constant_tsc") && cpuFlag("nonstop_tsc"); }, tokenOr("tsc=reliable", {}));

    // Extra opt-in choices: no automatic bootloader writes; documented kernel parameters.
    // https://docs.kernel.org/admin-guide/kernel-parameters.html
    excl("tsc-reliability");
    cmd("cpuidle.governor=menu", tr("Alternative idle-state predictor; compare wake latency and idle power with teo."), false, false,
        [] {return readAll("/sys/devices/system/cpu/cpuidle/available_governors").split(' ').contains("menu");}, tokenOr("cpuidle.governor=menu",{}));
    excl("idle-governor");
    cmd("preempt=voluntary", tr("Fewer preemption points for throughput-oriented workloads; may increase UI latency."), false, false,
        [] {return readAll("/proc/version").contains("PREEMPT_DYNAMIC");}, tokenOr("preempt=voluntary",{}));
    excl("preempt-mode");
    cmd("noautogroup", tr("Disable automatic scheduler task grouping; may help specialized scheduling tests but can worsen desktop responsiveness."), false, true,
        [] {return QFile::exists("/proc/sys/kernel/sched_autogroup_enabled");},tokenOr("noautogroup",{}));
    grp = QStringLiteral("Performance");
    cmd("amd_pstate=active", tr("Boot straight into the amd-pstate EPP driver (the mode the CPU tab's EPP / dynamic EPP settings need). "
        "The CPU tab can switch it at runtime too; this makes it the default from the first second."),
        true, false, [amd] { return amd; },
        tokenOr("amd_pstate=active", [] { return readAll("/sys/devices/system/cpu/amd_pstate/status") == "active" ? 1 : 0; }));
    cmd("split_lock_detect=off", tr("Games that do split-locked atomics (some Windows titles under Proton) get throttled by the kernel's "
        "split-/bus-lock mitigation, which shows as sudden stutter. off = never throttle them."),
        false, true, [] { return cpuFlag("split_lock_detect") || cpuFlag("bus_lock_detect"); }, tokenOr("split_lock_detect=off", {}));
    cmd("transparent_hugepage=madvise", tr("THP only where programs ask for it — the low-stutter default for gaming (Memory tab has the "
        "runtime switch)."), false, false, always,
        tokenOr("transparent_hugepage=madvise", [] { return readAll("/sys/kernel/mm/transparent_hugepage/enabled").contains("[madvise]") ? 1 : 0; }));
    cmd("zswap.enabled=1", tr("Compressed cache in RAM in front of swap: much smoother behaviour under memory pressure than going "
        "straight to the swap device."), true, false,
        [] { return readAll("/proc/swaps").count('\n') >= 1; },
        tokenOr("zswap.enabled=1", [] { return readAll("/sys/module/zswap/parameters/enabled") == "Y" ? 1 : 0; }));
    cmd("iommu=pt", tr("IOMMU in pass-through for devices the host drives itself: no DMA address translation on NVMe / GPU / "
        "network I/O. VFIO passthrough still works; only matters if you do not rely on DMA isolation."),
        false, true, always, tokenOr("iommu=pt", {}));
    cmd("audit=0", tr("Turns the kernel audit subsystem off: less overhead on every audited syscall. Only if nothing on the "
        "system uses auditd / SELinux audit logs."), false, true, always, tokenOr("audit=0", {}));
    cmd("nvme_core.default_ps_max_latency_us=0", tr("Disables NVMe autonomous power states (APST): no wake-up delay on the first "
        "access after idle. Costs idle power on battery — the opposite of a battery setup."), false, false,
        [] { return QFile::exists("/sys/module/nvme_core/parameters/default_ps_max_latency_us"); },
        tokenOr("nvme_core.default_ps_max_latency_us=0", [param] { return param("nvme_core", "default_ps_max_latency_us") == "0" ? 1 : 0; }));
    cmd("lenovo_wmi_other.expose_all_fans=1", tr("Lenovo fan driver: show every fan the firmware answers for, even when its capability list does not "
        "name it. Only for a fan that is missing from the sensors; an extra entry may show wrong values."), false, true,
        [hasParam] { return hasParam("lenovo_wmi_other", "expose_all_fans"); },
        tokenOr("lenovo_wmi_other.expose_all_fans=1", [param] { return param("lenovo_wmi_other", "expose_all_fans") == "Y" ? 1 : 0; }));
    cmd("lenovo_wmi_other.relax_fan_constraint=1", tr("Lenovo fan driver: accept fan targets outside the firmware's own minimum and maximum. Not recommended: "
        "the driver warns that a target that is too low stops the fan, and the machine can overheat."), false, true,
        [hasParam] { return hasParam("lenovo_wmi_other", "relax_fan_constraint"); },
        tokenOr("lenovo_wmi_other.relax_fan_constraint=1", [param] { return param("lenovo_wmi_other", "relax_fan_constraint") == "Y" ? 1 : 0; }));
    cmd("init_on_alloc=0", tr("Stops zeroing every page and slab object at allocation (hardened kernels turn it on): measurably "
        "faster allocation-heavy work. Leftover kernel data is no longer scrubbed."), false, true, always,
        tokenOr("init_on_alloc=0", {}));
    cmd("mitigations=off", tr("Turns off every CPU vulnerability mitigation. A few percent more CPU performance in some workloads, "
        "but code in a browser or a game can then read other processes' memory. Not recommended on a daily machine."),
        false, true, always, tokenOr("mitigations=off", {}));

    cmd("zswap.compressor=zstd", tr("zstd for zswap: noticeably better compression than the lzo default, so more pages stay in RAM "
        "instead of hitting the swap device. Slightly more CPU per page."), false, false,
        [hasParam] { return hasParam("zswap", "compressor") && readAll("/proc/swaps").count('\n') >= 1; },
        tokenOr("zswap.compressor=zstd", [param] { return param("zswap", "compressor") == "zstd" ? 1 : 0; }));
    excl("zswap-comp");
    cmd("zswap.compressor=lz4", tr("lz4 for zswap: the fastest compressor (lowest decompression latency on a swap-in), at a worse "
        "ratio than zstd. Needs lz4 built in or in the initramfs."), false, false,
        [hasParam] { return hasParam("zswap", "compressor") && readAll("/proc/swaps").count('\n') >= 1; },
        tokenOr("zswap.compressor=lz4", [param] { return param("zswap", "compressor") == "lz4" ? 1 : 0; }));
    excl("zswap-comp");
    cmd("zswap.shrinker_enabled=1", tr("Lets zswap write cold compressed pages back to swap under memory pressure instead of "
        "filling up and rejecting new pages (kernel 6.8+)."), false, false,
        [hasParam] { return hasParam("zswap", "shrinker_enabled"); },
        tokenOr("zswap.shrinker_enabled=1", [param] { return param("zswap", "shrinker_enabled") == "Y" ? 1 : 0; }));
    cmd("init_on_free=0", tr("Stops wiping pages and slab objects when they are freed (hardened kernels enable it): less work on every "
        "free. Freed kernel data lingers until reused."), false, true, always, tokenOr("init_on_free=0", {}));
    cmd("spec_rstack_overflow=off", tr("Only the SRSO (Inception) mitigation off instead of all of them: it is the one with the "
        "largest cost on Zen 3/4 (every return is affected), and the rest stay on. Same risk class as mitigations=off, "
        "narrower."), false, true,
        [vuln] { const QString v = vuln("spec_rstack_overflow"); return !v.isEmpty() && !v.startsWith("Not affected"); },
        tokenOr("spec_rstack_overflow=off", [vuln] { return vuln("spec_rstack_overflow").startsWith("Vulnerable") ? 1 : 0; }));
    cmd("tsa=off", tr("Only the Transient Scheduler Attacks (TSA, AMD Zen 3/4/5) mitigation off, the rest stay on: it clears CPU buffers "
        "(VERW) on every return to user mode and from a guest. The mitigation needs a CPU microcode (BIOS) update that provides the "
        "VERW behaviour; until then the kernel reports \"Vulnerable: No microcode\" and this switch changes nothing. Same risk "
        "class as mitigations=off, narrower."), false, true,
        [vuln] { const QString v = vuln("tsa"); return !v.isEmpty() && !v.startsWith("Not affected"); },
        tokenOr("tsa=off", [vuln] { return vuln("tsa") == "Vulnerable" ? 1 : 0; }));
    cmd("vmscape=off", tr("Only the VMSCAPE mitigation off (an IBPB when the CPU leaves a KVM guest for the host's user space): it costs "
        "something only while virtual machines run (QEMU, libvirt, Waydroid); on a machine without VMs it does nothing either way. "
        "Off lets a malicious guest read the host's user-space memory."), false, true,
        [vuln] { const QString v = vuln("vmscape"); return !v.isEmpty() && !v.startsWith("Not affected"); },
        tokenOr("vmscape=off", [vuln] { return vuln("vmscape") == "Vulnerable" ? 1 : 0; }));
    cmd("sched_proxy_exec", tr("Proxy execution (kernel 6.17+, needs CONFIG_SCHED_PROXY_EXEC; ignored without it): when a task waits on a "
        "mutex held by a lower-priority task, the lock holder runs with the waiter's scheduling context, so a busy background task "
        "cannot hold up a game or audio thread through a lock. Experimental: whether it is already on depends on the kernel "
        "build, and it can cost some throughput under heavy lock contention. Compare frame times before keeping it."), false, true,
        [] { const auto v = QSysInfo::kernelVersion().split(QLatin1Char('.')); return v.size() >= 2 && (v[0].toInt() > 6 || (v[0].toInt() == 6 && v[1].toInt() >= 17)); },
        tokenOr("sched_proxy_exec", {}));

    cmd("page_alloc.shuffle=1", tr("Randomize page allocator free lists; workload-dependent cache placement and less predictable allocation order."), false,false,
        [hasParam]{return hasParam("page_alloc","shuffle");},tokenOr("page_alloc.shuffle=1",{}));
    cmd("transparent_hugepage_shmem=advise", tr("Use shared-memory huge pages only for advised regions; requires the shmem THP policy."),false,false,
        []{return QFile::exists("/sys/kernel/mm/transparent_hugepage/shmem_enabled");},tokenOr("transparent_hugepage_shmem=advise",{}));
    excl("shmem-thp");
    cmd("transparent_hugepage_shmem=never", tr("Disable shared-memory THP by default; compare fragmentation and latency in the actual workload."),false,false,
        []{return QFile::exists("/sys/kernel/mm/transparent_hugepage/shmem_enabled");},tokenOr("transparent_hugepage_shmem=never",{}));
    excl("shmem-thp");
    cmd("numa_balancing=disable", tr("Disable automatic NUMA page migration; may reduce scanning overhead for pinned workloads but worsen multi-node placement."),false,true,
        []{return QFile::exists("/proc/sys/kernel/numa_balancing");},tokenOr("numa_balancing=disable",{}));
    excl("numa-balancing");
    cmd("numa_balancing=enable", tr("Enable automatic NUMA placement; useful for workloads spanning memory nodes, with sampling overhead."),false,false,
        []{return QFile::exists("/proc/sys/kernel/numa_balancing");},tokenOr("numa_balancing=enable",{}));
    excl("numa-balancing");
    cmd("pci=pcie_bus_perf", tr("Tune PCIe payload/read request sizes against the upstream bus; compare throughput and device stability."),false,true,
        []{return QFile::exists("/sys/bus/pci/devices");},tokenOr("pci=pcie_bus_perf",{}));
    excl("pci-payload");
    cmd("iommu.strict=1", tr("Synchronous DMA unmap invalidation; improves device isolation where supported, with possible throughput cost."),false,false,
        []{return QFile::exists("/sys/class/iommu");},tokenOr("iommu.strict=1",{}));
    excl("iommu-strict");
    cmd("iommu.strict=0", tr("Deferred DMA invalidation may reduce I/O overhead but weakens isolation; not for untrusted devices."),false,true,
        []{return QFile::exists("/sys/class/iommu");},tokenOr("iommu.strict=0",{}));
    excl("iommu-strict");
    grp = QStringLiteral("Stability");
    cmd("amdgpu.sg_display=0", tr("Keeps the AMD iGPU's scanout buffer in VRAM instead of system memory: the known fix for white "
        "or flickering screens on Raphael / Phoenix iGPUs (Hybrid mode)."), false, true,
        [hybrid] { return hybrid; },
        tokenOr("amdgpu.sg_display=0", [param] { return param("amdgpu", "sg_display") == "0" ? 1 : 0; }));
    cmd("amdgpu.dcdebugmask=0x10", tr("Disables Panel Self Refresh on the AMD iGPU: fixes freezes, stale frames and artifacts on "
        "the internal panel when the desktop is idle or scrolling. Costs a little idle power."), false, true,
        [hybrid] { return hybrid; },
        tokenOr("amdgpu.dcdebugmask=0x10", [param] { const QString v = param("amdgpu", "dcdebugmask");
            bool ok = false; return (v.toUInt(&ok, 0) & 0x10) && ok ? 1 : 0; }));
    cmd("pcie_aspm=off", tr("Stops Linux from changing ASPM. Firmware-configured link states can remain enabled. Use to investigate devices that drop out after idle."), false, true,
        [] { return QFile::exists("/sys/module/pcie_aspm"); }, tokenOr("pcie_aspm=off", {}));
    excl("aspm");
    cmd("pci=noaer", tr("Silences PCIe Advanced Error Reporting: stops a flood of corrected-error messages (and the interrupt "
        "load that comes with it). Hides real link problems too — fix the cause first if you can."),
        false, true, always, tokenOr("pci=noaer", {}));
    cmd("processor.max_cstate=1", tr("Keeps idle CPUs out of deep C-states: the workaround for random idle freezes/reboots on "
        "some Ryzen systems and the lowest wake-up latency. Large idle power and heat cost on a laptop."), false, true,
        always, tokenOr("processor.max_cstate=1", {}));
    cmd("btusb.enable_autosuspend=0", tr("No USB autosuspend for the Bluetooth adapter: fixes controllers, headsets and audio "
        "that drop out or reconnect slowly after idle."), false, false,
        [hasParam] { return hasParam("btusb", "enable_autosuspend"); },
        tokenOr("btusb.enable_autosuspend=0", [param] { return param("btusb", "enable_autosuspend") == "N" ? 1 : 0; }));
    cmd("sysrq_always_enabled=1", tr("Magic SysRq always on: Alt+SysRq+R/E/I/S/U/B syncs and reboots cleanly when the desktop "
        "or GPU is hung, instead of a hard power-off."), false, true, always,
        tokenOr("sysrq_always_enabled=1", [] { return readAll("/proc/sys/kernel/sysrq") == "1" ? 1 : 0; }));
    cmd("panic=10", tr("Reboot 10 s after a kernel panic instead of hanging with a frozen screen (the log survives in pstore if "
        "the platform has it). Repeated panics can cause a reboot loop."), false, true, always,
        tokenOr("panic=10", [] { return readAll("/proc/sys/kernel/panic") == "10" ? 1 : 0; }));

    cmd("log_buf_len=4M", tr("Increase the kernel log ring for long failure traces; reserves more memory."),false,false,always,tokenOr("log_buf_len=4M",{}));
    cmd("printk.time=1", tr("Include timing in kernel console messages to help diagnose boot and resume delays."),false,false,
        [hasParam]{return hasParam("printk","time");},tokenOr("printk.time=1",{}));
    cmd("no_console_suspend", tr("Keep the console active during suspend troubleshooting; may affect sleep timing and power use."),false,true,always,tokenOr("no_console_suspend",{}));
    cmd("cpuhp.parallel=0", tr("Serialize secondary CPU bring-up for boot/hotplug troubleshooting; may slow boot and has no effect without parallel hotplug support."),false,true,always,tokenOr("cpuhp.parallel=0",{}));
    grp = QStringLiteral("Power saving");
    cmd("mem_sleep_default=deep", tr("Suspend to S3 instead of s2idle by default: far lower overnight drain, slower resume. "
        "(Devices tab: Suspend mode switches it at runtime.)"), false, true,
        [] { return readAll("/sys/power/mem_sleep").contains("deep"); },
        tokenOr("mem_sleep_default=deep", [] { return readAll("/sys/power/mem_sleep").contains("[deep]") ? 1 : 0; }));
    cmd("rcu_nocbs=all rcutree.enable_rcu_lazy=1", tr("Lazy RCU: batches RCU callbacks and delays them by seconds instead of waking "
        "idle CPUs for each one — a measurable idle-power saving on laptops (it is what ChromeOS and Android ship). Needs a "
        "kernel built with CONFIG_RCU_LAZY."), false, false,
        [] { return QFile::exists("/sys/module/rcutree/parameters/enable_rcu_lazy"); },
        [param] { return onCmdline("rcu_nocbs=all") && param("rcutree", "enable_rcu_lazy") == "Y" ? 1 : 0; });
    cmd("pcie_aspm.policy=powersupersave", tr("Boot with the deepest PCIe link power states (L1 substates) where devices allow "
        "them. The Devices tab switches the policy at runtime; this makes it the default."), false, false,
        [] { return QFile::exists("/sys/module/pcie_aspm/parameters/policy"); },
        tokenOr("pcie_aspm.policy=powersupersave", [] { return readAll("/sys/module/pcie_aspm/parameters/policy").contains("[powersupersave]") ? 1 : 0; }));
    excl("aspm");
    cmd("workqueue.power_efficient=1", tr("Lets per-CPU kernel work run on whichever CPU is already awake instead of waking an "
        "idle one. Saves power; can move work away from the CPU that queued it."), false, false,
        [] { return QFile::exists("/sys/module/workqueue/parameters/power_efficient"); },
        tokenOr("workqueue.power_efficient=1", [param] { return param("workqueue", "power_efficient") == "Y" ? 1 : 0; }));

    // Build-time availability varies across kernels. These options are opt-in.
    const auto documented = [&](const char *option, const char *purpose, bool risk) {
        const QString token = QString::fromLatin1(option);
        cmd(token, tr(purpose), false, risk, always, tokenOr(token, {}));
    };
    grp = QStringLiteral("Latency");
    documented("preempt=none", QT_TR_NOOP("Use the throughput-oriented preemption mode on PREEMPT_DYNAMIC kernels. Interactive latency can increase."), true);
    excl("preempt-mode");
    documented("nohz=off", QT_TR_NOOP("Keep the scheduler tick running on idle CPUs to diagnose timing issues. Idle power and wakeups may rise."), true);

    grp = QStringLiteral("Performance");
    cmd("amd_pstate=guided", tr("Let supported AMD CPUs select performance within the limits requested by the operating system."),
        false, false, [amd] { return amd; }, tokenOr("amd_pstate=guided", [] { return readAll("/sys/devices/system/cpu/amd_pstate/status") == "guided" ? 1 : 0; }));
    cmd("amd_pstate=passive", tr("Let the CPU scaling governor request a desired performance level on supported AMD systems."),
        false, false, [amd] { return amd; }, tokenOr("amd_pstate=passive", [] { return readAll("/sys/devices/system/cpu/amd_pstate/status") == "passive" ? 1 : 0; }));
    documented("transparent_hugepage=never", QT_TR_NOOP("Disable automatic anonymous transparent huge pages. Compare latency and memory overhead on the same workload."), false);
    documented("zswap.enabled=0", QT_TR_NOOP("Disable zswap at boot. Swap pages go directly to the configured backing device."), false);
    documented("pci=pcie_bus_safe", QT_TR_NOOP("Use PCIe payload sizes supported by the devices on each branch. Useful for comparing compatibility and throughput."), true);
    excl("pci-payload");

    grp = QStringLiteral("Stability");
    documented("initcall_debug", QT_TR_NOOP("Log kernel initialization calls and their duration to diagnose a slow or stuck boot."), false);
    documented("ignore_loglevel", QT_TR_NOOP("Print all kernel message levels to the console. Heavy console output can slow boot or resume."), true);
    documented("loglevel=7", QT_TR_NOOP("Show kernel messages through informational priority on the console during troubleshooting."), false);
    documented("oops=panic", QT_TR_NOOP("Escalate a kernel oops to a panic. The system can stop or reboot and unsaved work can be lost."), true);
    documented("panic=0", QT_TR_NOOP("Wait indefinitely after a kernel panic so the console can be inspected. Unattended recovery requires a manual restart."), true);
    documented("pci=nomsi", QT_TR_NOOP("Disable PCI message-signaled interrupts system-wide. Devices can lose functionality or performance."), true);
    documented("pcie_pme=nomsi", QT_TR_NOOP("Use legacy INTx for PCIe root port services. Test wake or interrupt problems on one boot."), true);

    grp = QStringLiteral("Power saving");
    cmd("mem_sleep_default=s2idle", tr("Select suspend-to-idle at boot when available. Compare resume reliability and battery drain with deep sleep."),
        false, false, [] { return readAll("/sys/power/mem_sleep").contains("s2idle"); }, tokenOr("mem_sleep_default=s2idle", {}));
    documented("pcie_port_pm=off", QT_TR_NOOP("Disable PCIe port power management to diagnose suspend or device availability. Battery drain can increase."), true);

    if (theme::experimentalEnabled()) { arrangeStudio(); return; }

    // ── layout ──
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    auto *page = new QWidget;
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(8, 8, 8, 8);
    v->setSpacing(5);

    cmdline_ = muted(QString());
    cmdline_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *service = new QPushButton(tr("Boot Service Inspector…"));
    connect(service, &QPushButton::clicked, this, [this] { inspectBootService(this); });
    v->addWidget(cmdline_);
    v->addWidget(service);
    v->addWidget(muted(tr("Use caution with options marked ! in red. Test one change at a time and keep a known-good boot entry. Replace conflicting values already in the boot entry.")));

    // Same column widths in every section, so names / states line up across boxes.
    QList<QLabel *> nameLabels, statusLabels;
    auto section = [&](const QString &title, const QString &group) {
        auto *box = new QGroupBox(title);
        auto *g = new QGridLayout(box);
        g->setHorizontalSpacing(10);
        g->setVerticalSpacing(4);
        g->setColumnStretch(3, 1);
        int row = 0;
        for (Item &it : items_) {
            if (it.group != group || !it.applicable()) continue;
            it.box = new QCheckBox;
            auto *name = new QLabel(it.text);
            name->setTextFormat(Qt::PlainText);
            name->setStyleSheet(QStringLiteral("font-family: monospace;"));
            if (it.caution) {
                name->setTextFormat(Qt::RichText);
                theme::setLiveSheet(name, [name, text = it.text.toHtmlEscaped()] {
                    name->setText(QStringLiteral("%1 <b style='color:%2'>!</b>").arg(text, theme::DANGER));
                    return QStringLiteral("font-family: monospace;");
                });
            }
            nameLabels << name;
            it.status = new QLabel;
            statusLabels << it.status;
            auto *why = muted(it.why);
            g->addWidget(it.box, row, 0, Qt::AlignTop);
            g->addWidget(name, row, 1, Qt::AlignTop);
            g->addWidget(it.status, row, 2, Qt::AlignTop);
            g->addWidget(why, row++, 3);
            connect(it.box, &QCheckBox::toggled, this, [this, key = it.excl, self = it.box](bool on) {
                if (on) untickOthers(key, self);
                updateOutput();
            });
        }
        if (row) v->addWidget(box); else delete box;
    };
    section(tr("Kernel command line — latency"), "Latency");
    section(tr("Kernel command line — performance"), "Performance");
    section(tr("Kernel command line — stability && recovery"), "Stability");
    section(tr("Kernel command line — power saving"), "Power saving");
    int nameW = 0;
    for (QLabel *l : nameLabels) nameW = std::max(nameW, l->sizeHint().width());
    for (QLabel *l : nameLabels) l->setMinimumWidth(nameW);
    const int statusW = std::max(fontMetrics().horizontalAdvance(tr("✓ active")), fontMetrics().horizontalAdvance(tr("not set")))
        + fontMetrics().horizontalAdvance(QStringLiteral("  ")) + 8;
    for (QLabel *l : statusLabels) l->setFixedWidth(statusW);

    auto out = [&](const QString &title, QPlainTextEdit *&edit, const QString &howto) {
        auto *box = new QGroupBox(title);
        auto *l = new QVBoxLayout(box);
        edit = new QPlainTextEdit;
        edit->setReadOnly(true);
        edit->setStyleSheet("font-family: monospace;");
        edit->setMaximumHeight(64);
        auto *row = new QHBoxLayout;
        row->addWidget(muted(howto), 1);
        auto *copy = new QPushButton(QCoreApplication::translate("BootServiceInspector", "Copy"));
        connect(copy, &QPushButton::clicked, this, [edit] { QApplication::clipboard()->setText(edit->toPlainText()); });
        row->addWidget(copy, 0, Qt::AlignTop);
        l->addWidget(edit);
        l->addLayout(row);
        v->addWidget(box);
    };
    out(tr("Add to the kernel command line"), cmdOut_,
        tr("GRUB: append to GRUB_CMDLINE_LINUX_DEFAULT in /etc/default/grub, then grub-mkconfig -o /boot/grub/grub.cfg.  "
        "systemd-boot / UKI (installkernel, dracut): /etc/kernel/cmdline, then reinstall the kernel.  "
        "Built-in: CONFIG_CMDLINE.  Only options not already active are listed."));
    v->addStretch(1);
    scroll->setWidget(page);
    outer->addWidget(scroll);
    refresh();
}

/// The same options as rows of one list, like the settings: what it is, how it stands, a switch at the right end.
void BootAdvisor::arrangeStudio() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 6, 0, 0);
    outer->setSpacing(0);
    auto *heads = new knobs::Heads(knobs::Heads::Options);
    auto *list = new knobs::List;
    list->setHeads(heads);
    QList<QWidget *> order;
    for (const auto &[group, title] : {std::pair("Latency", tr("Latency")), std::pair("Performance", tr("Performance")),
                                       std::pair("Stability", tr("Stability and recovery")), std::pair("Power saving", tr("Power Saving"))}) {
        const qsizetype before = order.size();
        for (int i = 0; i < items_.size(); ++i) {
            Item &it = items_[i];
            if (it.group != QLatin1String(group) || !it.applicable()) continue;
            it.box = new QCheckBox;
            it.row = new knobs::Row(it.box, list->host(), knobs::Columns::Option);
            connect(it.box, &QCheckBox::toggled, this, [this, key = it.excl, self = it.box](bool on) {
                if (on) untickOthers(key, self);
                updateOutput();
            });
            connect(it.row, &knobs::Row::picked, this, [this, i](bool pressed) {
                if (chosen_ >= 0 && items_.at(chosen_).row) items_.at(chosen_).row->setChosen(false);
                chosen_ = i;
                items_.at(i).row->setChosen(true);
                if (pressed) Q_EMIT picked(); else Q_EMIT changed();
            });
            order << it.row;
        }
        if (order.size() > before) order.insert(before, list->caption(title));
    }
    list->arrange(order);
    // The line that comes out of it is always in sight.
    auto *foot = new QWidget;
    auto *row = new QHBoxLayout(foot);
    row->setContentsMargins(knobs::PAD, 10, knobs::PAD, 14);
    cmdOut_ = new QPlainTextEdit;
    cmdOut_->setReadOnly(true);
    cmdOut_->setLineWrapMode(QPlainTextEdit::NoWrap);
    cmdOut_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    cmdOut_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    cmdOut_->setStyleSheet(QStringLiteral("font-family: monospace;"));
    cmdOut_->setAccessibleName(tr("Add to the kernel command line"));
    cmdOut_->setFixedHeight(38);
    row->addWidget(cmdOut_);
    outer->addWidget(heads);
    outer->addWidget(list, 1);
    outer->addWidget(foot);
    refresh();
}

void BootAdvisor::untickOthers(const QString &key, const QCheckBox *self) {
    if (key.isEmpty()) return;
    for (Item &o : items_)
        if (o.box && o.box != self && o.excl == key) o.box->setChecked(false);
}

std::optional<BootAdvisor::Choice> BootAdvisor::chosen() const {
    if (chosen_ < 0) return std::nullopt;
    const Item &it = items_.at(chosen_);
    return Choice{it.text, it.why, it.row ? it.row->face().stock : QString(), it.caution};
}
QString BootAdvisor::running() { return g_cmdline.join(QLatin1Char(' ')); }
QString BootAdvisor::addition() const { return addition_; }
void BootAdvisor::inspectService() { inspectBootService(this); }

void BootAdvisor::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    refresh();
}

void BootAdvisor::refresh() {
    reloadCmdline();
    if (cmdline_) cmdline_->setText(tr("Current command line:  %1").arg(g_cmdline.join(' ')));
    for (Item &it : items_) {
        if (!it.box) continue;
        const int st = it.state();
        const QString state = st == 1 ? tr("✓ active") : st == 0 ? tr("not set") : tr("unknown");
        if (it.status) {
            it.status->setText(state);
            it.status->setStyleSheet(QStringLiteral("color: %1;").arg(st == 1 ? theme::OK : st == 0 ? theme::MUTED : theme::WARN));
        }
        if (it.row) {
            knobs::Face face = it.row->face();
            face.title = it.text;
            const qsizetype end = it.why.indexOf(QStringLiteral(". "));
            face.brief = it.why.left(end < 0 ? it.why.size() : end);
            face.stock = state;
            face.stockInk = st == 1 ? theme::OK : st == 0 ? theme::MUTED : theme::WARN;
            face.caution = it.caution;
            it.row->setFace(face);
        }
        const QSignalBlocker b(it.box);
        // A box that was disabled (already active) or never shown starts from the suggestion; the rest keep the user's choice.
        const bool fresh = !primed_ || !it.box->isEnabled();
        if (st == 1) it.box->setChecked(false);
        else if (fresh) it.box->setChecked(it.suggest);
        it.box->setEnabled(st != 1);
        it.box->setToolTip(st == 1 ? tr("Already in effect") : tr("Include in the generated text below"));
    }
    primed_ = true;
    updateOutput();
}

void BootAdvisor::updateOutput() {
    QStringList cmd;
    for (const Item &it : items_) {
        if (!it.box || !it.box->isChecked() || !it.box->isEnabled()) continue;
        for (const QString &token : it.text.split(' ', Qt::SkipEmptyParts))
            if (!onCmdline(token) && !cmd.contains(token)) cmd << token;
    }
    addition_ = cmd.join(' ');
    cmdOut_->setPlainText(cmd.isEmpty() ? QStringLiteral("# nothing to add") : addition_);
    Q_EMIT changed();
}
