#include "operationevents.h"
#include "diagsources.h"
#include "glyphs.h"
#include <QPlainTextEdit>
#include "tablefit.h"
#include "unlock.h"
#include "navigationtargets.h"
#include <algorithm>
#include <QFontMetrics>
#include <memory>
#include <numeric>
#include "fwattrtab.h"
#include "hometab.h"
#include "nextbootcheck.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <map>
#include "sysinfo.h"
#include "systemdiagnostics.h"
#include "diagreportview.h"
#include <QDateTime>
#include <QThread>
#include <QFileInfo>
#include <QStandardPaths>
#include <QSaveFile>
#include <QShowEvent>
#include "platformprofile.h"
#include "prewrite.h"
#include "privileged.h"
#include "systools.h"
#include "theme.h"
#include "experimentalui.h"
#include "pageparts.h"
#include "limitrow.h"

#include <QDir>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLineEdit>
#include <QStackedWidget>
#include <QTableWidget>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMap>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

// CENTURION_FWATTR_BASE: dev-only override for rendering against a fake tree. The
// helper still refuses any path outside /sys/class/firmware-attributes.

// ── next-boot values: requested vs firmware read-back after the reboot ──────
static QString nextBootFile() {
    return diagsrc::stateDir() + QStringLiteral("/fw-nextboot.json");
}
static void savePendingNextBoot(const QJsonObject &vals) {
    QFile old(nextBootFile());
    QJsonObject o = old.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(old.readAll()).object() : QJsonObject();
    old.close();
    QJsonObject req = o.value(QStringLiteral("boot")).toString() == diagsrc::bootId() ? o.value(QStringLiteral("requested")).toObject() : QJsonObject();
    for (auto it = vals.begin(); it != vals.end(); ++it) req[it.key()] = it.value();
    QDir().mkpath(QFileInfo(nextBootFile()).absolutePath());
    QSaveFile f(nextBootFile());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(QJsonObject{{"boot", diagsrc::bootId()}, {"requested", req}}).toJson(QJsonDocument::Compact));
    f.commit();
}
/// `tunes`: the helper's fw_oc read ({key: {"value"}}). Empty = nothing pending.
static QString pendingNextBootReport(const QJsonObject &tunes) {
    QFile f(nextBootFile());
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    std::map<std::string, int64_t> want, got;
    const QJsonObject req = o.value(QStringLiteral("requested")).toObject();
    for (auto it = req.begin(); it != req.end(); ++it) want[it.key().toStdString()] = it.value().toInteger();
    for (auto it = tunes.begin(); it != tunes.end(); ++it)
        if (it.value().toObject().value(QStringLiteral("value")).isDouble())
            got[it.key().toStdString()] = it.value().toObject().value(QStringLiteral("value")).toInteger();
    const auto rows = nextbootcheck::check(want, o.value(QStringLiteral("boot")).toString().toStdString(), diagsrc::bootId().toStdString(), got);
    QStringList parts;
    for (const auto &r : rows) {
        const QString key = QString::fromStdString(r.key);
        const QString rb = r.readBack ? QString::number(*r.readBack) : QStringLiteral("unreadable");
        switch (r.state) {
        case nextbootcheck::State::Pending: parts << QStringLiteral("%1: %2 requested, applies at next boot").arg(key).arg(r.requested); break;
        case nextbootcheck::State::Matched: parts << QStringLiteral("%1: %2 requested = %3 read back ✓").arg(key).arg(r.requested).arg(rb); break;
        case nextbootcheck::State::Limited: parts << QStringLiteral("%1: %2 requested, firmware reads %3 (limited by firmware)").arg(key).arg(r.requested).arg(rb); break;
        case nextbootcheck::State::Unreadable: parts << QStringLiteral("%1: %2 requested, read-back unavailable").arg(key).arg(r.requested); break;
        }
    }
    if (!rows.empty() && nextbootcheck::settled(rows)) QFile::remove(nextBootFile());
    return parts.join(QStringLiteral(" · "));
}

static const QString BASE = qEnvironmentVariableIsSet("CENTURION_FWATTR_BASE")
    ? qEnvironmentVariable("CENTURION_FWATTR_BASE")
#ifdef CENTURION_HOME_TEST  // never the limits of the machine that builds
    : QStringLiteral("/nonexistent-centurion-test");
#else
    : QStringLiteral("/sys/class/firmware-attributes");
#endif

static QString helperPath() { return privileged::helperPath(QStringLiteral("fwattr-helper")); }
static QString gpuHelperPath() { return privileged::helperPath(QStringLiteral("legion-gpu-helper")); }

// Attributes lenovo-wmi-other lists with min=max=step=0: the kernel rejects any
// sysfs write to them (EINVAL). They are written through \_SB.GZFD.WMAE instead.
// Ranges: only until the helper has read the firmware's own list of values (wmiAllowed), and for firmware without one:
// Dynamic Boost ceiling/floor 0..25 W (as Legion Space shows them), cTGP 5..150 or this GPU model's own ceiling.
// Lower bound 1, never 0: writing 0 makes the firmware treat the feature as off
// and the kernel drops the attribute from sysfs (only a Windows power-profile
// reset brought it back). The helpers refuse 0 as well.
struct WmiKnob { const char *attr, *key; int lo, hi; };
static const WmiKnob WMI_KNOBS[] = {
    {"gpu_nv_ctgp", "ctgp", 5, 150},
    {"gpu_nv_ppab", "boost_up", 1, 25},
    {"gpu_nv_cpu_boost", "boost_down", 1, 25},
    {"ppt_pl1_tau", "pl1_tau", 20, 160},
    // legion_wmi::KWCN_LIMITS. These bounds only hold until the helper has read the firmware's own list.
    {"ppt_cpu_cl", "cpu_cl", 5, 200}, {"cpu_temp", "cpu_temp", 60, 105}, {"gpu_temp", "gpu_temp", 60, 95}, {"gpu_nv_ac_offset", "ac_offset", 1, 150},
};
/// Not among the GPU limits every model has: all five on the 16IRX8, three of them elsewhere (listedHere).
static bool kwcnKnob(const QString &attr) {
    return attr == QLatin1String("ppt_pl1_tau") || attr == QLatin1String("ppt_cpu_cl") || attr == QLatin1String("cpu_temp")
        || attr == QLatin1String("gpu_temp") || attr == QLatin1String("gpu_nv_ac_offset");
}
/// The three GPU limits the kernel lists without a range, on every model that has them.
static bool zeroRangeKnob(const QString &attr) { return attr.startsWith(QLatin1String("gpu_nv_")) && !kwcnKnob(attr); }
// Shown, never written (not even by a scene): dgpu_enable is the same firmware call as
// GameZone NotifyDGPUStatus — a write runs \_SB.GZFD.HTPL, which ejects the dGPU from the
// bus or bus-checks it back (a hot-unplug, not a setting); dgpu_didvid is an identifier;
// gpu_mode is computed by the firmware from the GPU limits (and its read pokes the EC).
bool readOnlyAttr(const QString &n) {
    return n == QLatin1String("dgpu_enable") || n == QLatin1String("dgpu_didvid") || n == QLatin1String("gpu_mode");
}

// Sysfs-backed limits that legion-gpu-helper can also reach over WMAE; used
// only when the attribute has vanished from sysfs AND the WMAE read-back was
// seen to match sysfs on this machine (recorded in the range cache).
static const std::pair<const char *, const char *> WMAE_FALLBACK[] = {
    {"ppt_pl1_spl", "spl"}, {"ppt_pl2_sppt", "sppt"}, {"ppt_pl3_fppt", "fppt"}, {"cpu_temp", "cpu_temp"},
};

/// Last seen firmware ranges, so a row can still be drawn after its attribute
/// disappeared from sysfs. ~/.cache/centurion/fwattr-ranges.json
static QString rangeCacheFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/centurion/fwattr-ranges.json");
}
#ifdef CENTURION_HOME_TEST
QString fwattrTestMachine;
#endif
/// What the cache was recorded on. Ranges and WMAE checks of another model or BIOS say nothing about this one.
/// The same text as legion_wmi::verify_key().
static QString rangeCacheMachine() {
#ifdef CENTURION_HOME_TEST
    if (!fwattrTestMachine.isEmpty()) return fwattrTestMachine;
#endif
    const auto id = [](const char *f) { return sysinfo::dmi(QString::fromLatin1(f)).value_or(QString()).trimmed(); };
    return id("product_name") + QLatin1Char('|') + id("bios_version");
}
/// 16IRX8 with a BIOS whose tables were read (machine::kwcn_firmware).
static bool kwcnFirmware() {
    const QString machine = rangeCacheMachine();
    return machine.startsWith(QLatin1String("82WK")) && (machine.endsWith(QLatin1String("|KWCN47WW")) || machine.endsWith(QLatin1String("|KWCN54WW")));
}
/// Other models: PL1 tau and the temperature limits once the helper has found them in the firmware's own lists
/// (legion_wmi::allowed_values, own_limit). Recorded by readWmi(), so a scene finds them before the page was opened.
static bool openElsewhere(const QString &attr) {
    return attr == QLatin1String("ppt_pl1_tau") || attr == QLatin1String("cpu_temp") || attr == QLatin1String("gpu_temp");
}
static bool listedHere(const QString &attr, const QJsonObject &cache) {
    return openElsewhere(attr) && cache.value(attr).toObject().value("wmi_listed").toBool();
}
static bool knobHere(const WmiKnob &k, const QJsonObject &cache) {
    const QString attr = QString::fromLatin1(k.attr);
    return !kwcnKnob(attr) || kwcnFirmware() || listedHere(attr, cache);
}
/// PL1 and PL2 there: the kernel's current_value is not the firmware's (legion_wmi::kernel_id_misses).
static bool kernelIdMisses(const QString &attr) {
    return (attr == QLatin1String("ppt_pl1_spl") || attr == QLatin1String("ppt_pl2_sppt")) && kwcnFirmware();
}
static QJsonObject readRangeCache() {
    QFile f(rangeCacheFile());
    const QJsonObject o = f.open(QIODevice::ReadOnly) && f.size() < 256 * 1024 ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    return o.value("_machine").toString() == rangeCacheMachine() ? o : QJsonObject();
}
static void writeRangeCache(QJsonObject o) {
    o["_machine"] = rangeCacheMachine();
    QDir().mkpath(QFileInfo(rangeCacheFile()).absolutePath());
    QSaveFile f(rangeCacheFile());
    if (f.open(QIODevice::WriteOnly)) { f.write(QJsonDocument(o).toJson()); f.commit(); }
}
#ifdef CENTURION_HOME_TEST
QString fwattrTestWmiDevices = QStringLiteral("/sys/bus/wmi/devices");
static const QString &WMI_DEVICES = fwattrTestWmiDevices;
#else
static const QString WMI_DEVICES = QStringLiteral("/sys/bus/wmi/devices");
#endif
/// The GameZone "other method" WMI interface (WMAE) is present.
static bool wmaeAvailable() {
    return !QDir(WMI_DEVICES).entryList({"DC2A8805-3A8C-41BA-A6F7-092E0089CD3B*"},
                                        QDir::Dirs | QDir::System | QDir::NoDotAndDotDot).isEmpty();
}

bool FwattrTab::present() {
    const QDir base(BASE);
    for (const QString &dev : base.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System))
        if (!QDir(base.filePath(dev) + QStringLiteral("/attributes")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty())
            return true;
    return wmaeAvailable();
}

static std::optional<int> readInt(const QString &p) {
    auto s = pp::readText(p);
    bool ok = false;
    int v = s ? s->toInt(&ok) : 0;
    return ok ? std::optional(v) : std::nullopt;
}

QList<FwAttr> FwattrTab::discover() {
    QList<FwAttr> out;
    const QJsonObject cache = readRangeCache();
    const QDir base(BASE);
    for (const QString &dev : base.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
        const QDir attrs(base.filePath(dev) + QStringLiteral("/attributes"));
        for (const QString &name : attrs.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString a = attrs.filePath(name) + '/';
            auto cur = readInt(a + "current_value"), def = readInt(a + "default_value"),
                 mn = readInt(a + "min_value"), mx = readInt(a + "max_value"), st = readInt(a + "scalar_increment");
            auto disp = pp::readText(a + "display_name");
            if (!cur || !def || !mn || !mx || !st || !disp) continue;
            FwAttr f;
            f.device = dev; f.name = name; f.path = a + "current_value"; f.displayName = *disp;
            f.capturedAt = QDateTime::currentDateTime().toString(Qt::ISODate);
            f.current = *cur; f.def = *def; f.min = *mn; f.max = *mx; f.step = std::max(*st, 1);
            // Linux 7.4 refuses every positive value if both bounds are zero,
            // even if a future driver supplies a nonzero scalar increment.
            f.ranged = !(*mn == 0 && *mx == 0);
            if (readOnlyAttr(name)) { f.readOnly = true; f.ranged = false; out.append(f); continue; }
            if (f.ranged && kernelIdMisses(name)) {
                f.wmiKey = name == QLatin1String("ppt_pl1_spl") ? QStringLiteral("spl") : QStringLiteral("sppt");
                f.wmiMin = f.min; f.wmiMax = f.max;
            } else if (!f.ranged || ((f.current < f.min || f.current > f.max) && kwcnKnob(name) && name != QLatin1String("ppt_pl1_tau") && kwcnFirmware()))
                for (const WmiKnob &k : WMI_KNOBS)
                    if (name == QLatin1String(k.attr) && knobHere(k, cache)) { f.wmiKey = QString::fromLatin1(k.key); f.wmiMin = k.lo; f.wmiMax = k.hi; }
            out.append(f);
        }
    }

    // Attributes missing from sysfs that are still reachable over WMAE.
    if (!wmaeAvailable()) return out;
    auto have = [&](const char *attr) { return std::any_of(out.cbegin(), out.cend(), [&](const FwAttr &a) { return a.name == QLatin1String(attr); }); };
    const QString dev = out.isEmpty() ? cache.value("_device").toString(QStringLiteral("lenovo-wmi-other-0")) : out.first().device;
    for (const WmiKnob &k : WMI_KNOBS) {
        if (have(k.attr) || !knobHere(k, cache)) continue;
        const QJsonObject c = cache.value(QLatin1String(k.attr)).toObject();
        FwAttr f;
        f.device = dev; f.name = QString::fromLatin1(k.attr);
        f.displayName = c.value("display").toString(f.name) + QStringLiteral("  (missing from sysfs — via WMI)");
        f.ranged = false; f.wmiKey = QString::fromLatin1(k.key); f.wmiMin = k.lo; f.wmiMax = k.hi;
        out.append(f);
    }
    for (const auto &[attr, key] : WMAE_FALLBACK) {
        const QJsonObject c = cache.value(QLatin1String(attr)).toObject();
        if (have(attr) || !c.value("wmae_verified").toBool()) continue;
        FwAttr f;
        f.device = dev; f.name = QString::fromLatin1(attr);
        f.displayName = c.value("display").toString(f.name) + QStringLiteral("  (missing from sysfs — via WMI)");
        f.ranged = false; f.wmiKey = QString::fromLatin1(key);
        f.wmiMin = std::max(1, c.value("min").toInt(1)); f.wmiMax = std::max(f.wmiMin, c.value("max").toInt(f.wmiMin));
        f.def = c.value("default").toInt();  // 0 = unknown
        out.append(f);
    }
    return out;
}

/// What the row of a kwcnKnob says. From the ACPI tables of the 16IRX8 and 16AFR10H; none of it was measured.
static QString kwcnTip(const QString &attr) {
    if (attr == QLatin1String("ppt_pl1_tau"))
        return FwattrTab::tr("How long the CPU may stay above PL1 before it is held to it. Written through Lenovo WMI (acpi_call) in Custom only and read back; "
                             "only the values this BIOS lists are accepted. On AMD the firmware may store the value without using it.");
    const QString about = attr == QLatin1String("ppt_cpu_cl") ? FwattrTab::tr("CPU power limit the firmware applies instead of PL1 while CPU and GPU are both loaded, as in games.")
        : attr == QLatin1String("cpu_temp") ? FwattrTab::tr("CPU temperature limit. The firmware can write it into the same CPU register as Optimizations (cpu.tcc_offset) and "
                                                            "Intel Undervolt: the last write counts, so set it in one place only.")
        : attr == QLatin1String("gpu_temp") ? FwattrTab::tr("Temperature at which the NVIDIA GPU slows down. Needs the GPU to be on.")
        : FwattrTab::tr("Power CPU and GPU may draw together beyond the base budget. Only with the full-power adapter: a higher value can drain the "
                        "battery while plugged in.");
    return about + QLatin1Char('\n') + FwattrTab::tr("Written through Lenovo WMI (acpi_call) in Custom only and read back; range and default come from this BIOS's own list.");
}

static QString category(const QString &n) {
    if (n.startsWith("cpu") || n.startsWith("ppt_cpu") || n.startsWith("ppt_pl")) return QStringLiteral("CPU");
    if (n.startsWith("gpu") || n.startsWith("dgpu")) return QStringLiteral("GPU");
    return QStringLiteral("Other");
}

FwattrTab::FwattrTab(QWidget *parent) : QWidget(parent) {
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(8, 6, 8, 6);
    lay->setSpacing(theme::experimentalEnabled() ? theme::GAP_S : 6);

    banner_ = new QLabel;
    banner_->setWordWrap(true);
    theme::setLiveSheet(banner_, [] { return theme::banner(theme::ACCENT) + QStringLiteral(" padding: 6px 10px;"); });
    // Both states take the same room: a mode change leaves the rows where they are.
    auto *open = new QLabel(tr("Power profile is Custom: the firmware accepts changes to these attributes."));
    open->setProperty("role", "muted");
    open->setWordWrap(true);
    profileState_ = new QStackedWidget;
    profileState_->addWidget(open);
    profileState_->addWidget(banner_);
    lay->addWidget(profileState_);

    // Firmware CPU OC (LENOVO_CPU_METHOD via legion-gpu-helper), filled by readOc().
    oc_ = theme::experimentalEnabled() ? new QWidget : new QGroupBox(tr("CPU Overclocking (Firmware, Next Boot)"));
    oc_->hide();
    lay->addWidget(oc_);

    const bool studio = theme::experimentalEnabled();
    auto *top = new QHBoxLayout;
    auto *src = new QLabel(BASE);
    src->setProperty("role", "muted");
    src->setObjectName(QStringLiteral("fwSource"));
    if (!studio) { top->addWidget(src); top->addStretch(); }
    rescan_ = new QPushButton(tr("Rescan"));
    connect(rescan_, &QPushButton::clicked, this, &FwattrTab::rebuild);
    if (!studio) top->addWidget(rescan_);
    auto *inspect = new QPushButton(tr("Parameter inspector…"));
    navigationtargets::mark(inspect, QStringLiteral("fw.inspector"), QStringLiteral("Parameter inspector"), QStringLiteral("firmware readback parametre inceleyici"));
    connect(inspect, &QPushButton::clicked, this, [this] {
        QDialog dlg(this);
        dlg.setObjectName(QStringLiteral("firmwareParameterInspector"));
        dlg.setWindowTitle(tr("Firmware Parameter Inspector"));
        dlg.resize(920, 520);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("Snapshot of the firmware editor. Last-known values are not live measurements; unsupported ranges are not inferred. Opening this inspector does not rescan or write firmware."));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *search = new QLineEdit;
        search->setPlaceholderText(tr("Search parameter, device or access state…"));
        layout->addWidget(search);
        auto *table = new QTableWidget(rows_.size(), 9);
        table->setHorizontalHeaderLabels({tr("Parameter"), tr("Device"), tr("Last known"), tr("Draft"), tr("Range"), tr("Default"), tr("Access"), tr("Source"), tr("Captured at")});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setStretchLastSection(true);
        for (int i = 0; i < rows_.size(); ++i) {
            const auto &row = rows_[i]; const auto &a = row.info;
            const bool wmi = a.viaWmi();
            const bool known = !wmi || (row.wmiKnown && wmiReady_ && !wmiStale_ && !busy_ && !wmiReading_);
            const QString range = wmi ? QStringLiteral("%1 … %2 (WMI)").arg(a.wmiMin).arg(a.wmiMax)
                : a.ranged ? QStringLiteral("%1 … %2; %3 %4").arg(a.min).arg(a.max).arg(tr("step")).arg(a.step) : QStringLiteral("—");
            const QString baseline = row.baselineNote && !row.baselineNote->isHidden() ? row.baselineNote->text() : QString();
            const QString access = !baseline.isEmpty() ? baseline
                : a.readOnly ? tr("Read-only") : (!a.ranged && !wmi) ? tr("No valid range")
                : busy_ ? tr("Operation in progress") : locked_ ? tr("Profile locked")
                : !unlock::Manager::instance().unlocked() ? tr("Centurion is locked") : !known ? tr("WMI not verified")
                : wmi && !row.wmiWritable ? tr("Not writable") : tr("Reported available");
            const QStringList cells{a.displayName + QStringLiteral(" [") + a.name + QStringLiteral("]"), a.device,
                known ? QString::number(a.current) : QStringLiteral("—"),
                baseline.isEmpty() ? QString::number(row.spin->value()) : QStringLiteral("—"), range,
                a.ranged && !wmi ? QString::number(a.def) : QStringLiteral("—"), access,
                wmi ? tr("WMI readback") : tr("sysfs snapshot"), known && !a.capturedAt.isEmpty() ? a.capturedAt : tr("Unknown")};
            for (int c = 0; c < cells.size(); ++c) { auto *item = new QTableWidgetItem(cells[c]); item->setToolTip(cells[c]); table->setItem(i, c, item); }
        }
        connect(search, &QLineEdit::textChanged, table, [table](const QString &query) { TableFit::filter(table, query.trimmed()); });
        layout->addWidget(table, 1);
        const auto profile = pp::Watcher::instance().current();
        auto *profileLabel = new QLabel(tr("Platform profile (last observed): %1").arg(profile.value_or(tr("Unknown"))));
        profileLabel->setTextFormat(Qt::PlainText); profileLabel->setWordWrap(true); layout->addWidget(profileLabel);
        auto *sources = new QPushButton(tr("Read Power Limit Sources…"));
        navigationtargets::mark(sources, QStringLiteral("fw.sources"), QStringLiteral("Power Limit Sources"), QStringLiteral("PPT PL1 STAPM güç limit kaynakları"));
        sources->setEnabled(!powerSourcesPending_ && !qEnvironmentVariableIsSet("CENTURION_FWATTR_BASE"));
        layout->addWidget(sources);
        auto *sourceView = new DiagReportView; sourceView->setCompact(true); sourceView->hide(); layout->addWidget(sourceView, 1);
        connect(sources, &QPushButton::clicked, &dlg, [this, sources, sourceView, &dlg] {
            if (powerSourcesPending_) return;
            powerSourcesPending_ = true; sources->setEnabled(false);
            auto report = std::make_shared<diag::Report>();
            auto *worker = QThread::create([report] {
                *report = systemdiagnostics::powerLimits();
                // This inspector is strictly informational, even when S08 has actionable findings.
                for (auto &f : report->findings) { f.fix = {}; f.fixLabel.clear(); }
            });
            connect(worker, &QThread::finished, this, [this] { powerSourcesPending_ = false; });
            connect(worker, &QThread::finished, &dlg, [sources, sourceView, report, &dlg] {
                sources->setEnabled(true); sourceView->setReport(*report); sourceView->show();
                // The report needs more room than the table alone; stay within the screen.
                dlg.resize(dlg.width(), qMax(dlg.height(), qMin(860, dlg.screen()->availableGeometry().height() - 60)));
            });
            connect(worker, &QThread::finished, worker, &QObject::deleteLater);
            worker->start();
        });
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        layout->addWidget(bb); dlg.exec();
    });
    if (!studio) top->addWidget(inspect);
    applyAll_ = new QPushButton(tr("Apply All"));
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this] { setBusy(busy_); });
    applyAll_->setObjectName("btnAccent");
    connect(applyAll_, &QPushButton::clicked, this, &FwattrTab::applyAll);
    if (!studio) top->addWidget(applyAll_);
    lay->addLayout(top);

    auto *compare = new QPushButton(tr("Compare GPU power limits"));
    compare_ = compare;
    if (!studio) top->addWidget(compare);
    comparison_ = new QPlainTextEdit;
    comparison_->setReadOnly(true);
    comparison_->setMaximumBlockCount(80);
    comparison_->setMaximumHeight(110);
    comparison_->hide();
    lay->addWidget(comparison_);
    compare->setCheckable(true);
    connect(compare, &QPushButton::toggled, this, [this](bool enabled) {
        comparison_->setVisible(enabled);
        if (enabled) readWmi();
    });
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, [this] {
        if (comparison_->isVisible()) QTimer::singleShot(500, this, [this] { readWmi(); });
    });
    tabs_ = new QTabWidget;
    tabs_->setDocumentMode(!studio);
    tabs_->setTabBarAutoHide(studio);  // one device: its name stands in the bar below
    lay->addWidget(tabs_, 1);

    status_ = new pageparts::Line;  // always there: a message that comes and goes must not resize the page
    status_->setProperty("role", "muted");
    lay->addWidget(status_);
    statusTimer_ = new QTimer(this);
    statusTimer_->setSingleShot(true);
    connect(statusTimer_, &QTimer::timeout, this, [this] { showStatus({}, 0); });
    if (studio) {
        waitingCount_ = new QLabel;
        waitingCount_->setObjectName(QStringLiteral("countBadge"));
        waitingCount_->setAlignment(Qt::AlignCenter);
        waiting_ = new QLabel;
        discard_ = new QPushButton(tr("Discard"));
        discard_->setToolTip(tr("Put every row back to the value the firmware has now. Nothing is written."));
        connect(discard_, &QPushButton::clicked, this, [this] {
            entryWmiDrafts_.clear();
            for (const Row &row : std::as_const(rows_)) if (!row.info.viaWmi() || row.wmiKnown) row.spin->setValue(row.info.current);
        });
        lay->addWidget(new pageparts::ActionBar(pageparts::strip({waitingCount_, waiting_}), new pageparts::Keys(discard_, applyAll_, rescan_),
                                                pageparts::strip({src, compare_, inspect})));
    }

    rebuild();
    // Lock state follows profile-change notifications instead of a 2 s poll.
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, &FwattrTab::refreshLockState);
    refreshLockState();
}

void FwattrTab::readOc() {
    if (ocBusy_ || ocReading_) return;
    ocReading_ = true;
    operations::notifyChanged();
    refreshOc();
    privileged::run(gpuHelperPath(), QJsonObject{{"op", "fw_oc"}}, this, [this](const privileged::Result &r) {
        ocReading_ = false;
        operations::notifyChanged();
        showOc(r);
        refreshOc();
    });
}

// Values written here are remembered with this boot's id; on the first start after the reboot the
// firmware's read-back is compared with them (nextbootcheck), so a limited value shows at once. Same store as the
// BIOS setup page; applied by the firmware at the next boot.
void FwattrTab::showOc(const privileged::Result &r) {
    if (r.reached && r.json == ocShown_) return;  // what stands there; drawing it again would only flash
    ocShown_ = r.reached ? r.json : QJsonObject();
    const bool studio = theme::experimentalEnabled();
    for (const auto &[k, sb] : std::as_const(ocSpins_)) {  // a value set but not applied outlives the read
        if (sb->value() != sb->property("stored").toInt()) ocDrafts_[k] = sb->value();
        else ocDrafts_.remove(k);
    }
    ocSpins_.clear();
    ocApply_ = nullptr;
    ocSwitch_ = nullptr;
    ocNote_ = nullptr;
    navigationtargets::forget(oc_);
    auto *ol = static_cast<QBoxLayout *>(oc_->layout());
    if (!ol) {
        ol = studio ? static_cast<QBoxLayout *>(new QVBoxLayout(oc_)) : new QHBoxLayout(oc_);
        ol->setSpacing(10);
        if (studio) {
            oc_->setAccessibleName(tr("CPU Overclocking (Firmware, Next Boot)"));
            ol->setContentsMargins(0, 0, 0, 0);
        }
    }
    while (QLayoutItem *item = ol->takeAt(0)) { delete item->widget(); delete item; }
    if (!r.ok() && r.message().contains(QLatin1String("unknown"))) { oc_->hide(); return; }  // not a Legion / old helper

    QLabel *note = ocNote_ = studio ? new pageparts::Note : new QLabel;
    note->setProperty("role", "muted");
    // Experimental: one strip, the title at the left, the tunes in the middle, the switch and Apply at the right.
    const auto strip = [&](QWidget *tunes, std::initializer_list<QWidget *> ends) {
        QWidget *title = pageparts::cardTitle(tr("CPU overclocking"), "chip");
        title->setToolTip(oc_->accessibleName());
        note->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        ol->addWidget(new pageparts::ActionBar(title, tunes, pageparts::strip(ends)));
    };
    if (!r.ok()) {
        note->setText(QStringLiteral("Firmware OC unavailable: ") + r.message());
        if (studio) strip(nullptr, {note});
        else { ol->addWidget(note); note->setWordWrap(true); }
        oc_->show();
        return;
    }
    const QJsonObject t = r.json.value("tunes").toObject();
    const int mode = r.json.value("bios_oc_mode").toInt(-1);
    static const struct { const char *key, *text, *tip; } DEFS[] = {
        {"pbo_scalar", "PBO scalar", "Precision Boost Overdrive scalar (x)."},
        {"boost_mhz", "Boost override (MHz)", "Max CPU boost clock override, added to stock fmax."},
        {"curve_optimizer", "All-core CO", "Firmware all-core Curve Optimizer; negative = undervolt.\nRuntime per-core CO stays in the Ryzen tab."},
    };
    auto *middle = studio ? new QWidget : nullptr;
    auto *tunes = studio ? new QHBoxLayout(middle) : nullptr;
    if (tunes) { tunes->setContentsMargins(0, 0, 0, 0); tunes->setSpacing(theme::GAP_S); }
    for (const auto &d : DEFS) {
        if (!t.contains(d.key)) continue;
        const QString key = QString::fromLatin1(d.key);
        const QJsonObject v = t.value(d.key).toObject();
        auto *lbl = new QLabel(d.text);
        auto *sb = new QSpinBox;
        navigationtargets::mark(sb, QStringLiteral("fw.oc.") + key, QString::fromLatin1(d.text), key + QStringLiteral(" BIOS PBO overclock hız aşırtma"));
        sb->setRange(v.value("min").toInt(), v.value("max").toInt());
        sb->setValue(v.value("value").toInt());
        sb->setProperty("stored", sb->value());
        if (const int draft = ocDrafts_.value(key, sb->value()); draft >= sb->minimum() && draft <= sb->maximum()) sb->setValue(draft);
        sb->setToolTip(d.tip);
        connect(sb, &QSpinBox::valueChanged, this, &FwattrTab::refreshOc);
        ocSpins_.append({key, sb});
        if (studio) {
            if (tunes->count()) tunes->addSpacing(theme::GAP_M);
            lbl->setProperty("role", "muted");
            tunes->addWidget(lbl);
            tunes->addWidget(sb);
        } else { ol->addWidget(lbl); ol->addWidget(sb); ol->addSpacing(8); }
    }
    ocDrafts_.clear();
    if (!ocSpins_.isEmpty()) {  // one Apply for all tunes: writes only the changed ones, in one helper call
        ocApply_ = new QPushButton(tr("Apply"));
        ocApply_->setObjectName("btnAccent");
        ocApply_->setToolTip("Stored in the BIOS, applied at the next boot. Asks for the administrator password.");
        connect(ocApply_, &QPushButton::clicked, this, &FwattrTab::applyOc);
        if (!studio) ol->addWidget(ocApply_);
    }
    if (r.json.contains("cpu_oc")) {
        const QJsonValue state = r.json.value("cpu_oc");
        auto *sw = ocSwitch_ = new QCheckBox(studio ? tr("BIOS switch") : tr("CPU overclocking switch"));
        sw->setAccessibleName(tr("CPU overclocking switch"));
        sw->setChecked(state.toBool());
        sw->setProperty("known", state.isBool());
        sw->setToolTip(state.isBool()
            ? tr("The BIOS's own switch for CPU overclocking (firmware feature 0x01080200). Its state is read back,\n"
                 "but what the BIOS changes with it has not been tested. Asks for the administrator password.")
            : tr("The firmware answers only while the full-power adapter is connected."));
        navigationtargets::mark(sw, QStringLiteral("fw.oc.switch"), QStringLiteral("CPU overclocking switch"), QStringLiteral("BIOS CPU OC overclock hız aşırtma anahtarı"));
        connect(sw, &QCheckBox::clicked, this, &FwattrTab::switchOc);
        if (!studio) ol->addWidget(sw);
    }
    if (!studio) { ol->addStretch(1); ol->addWidget(note); }
    else strip(middle, {ocSwitch_, note, ocApply_});
    // The report is given once (its file is then dropped), so it is kept for the reads after it.
    if (const QString check = pendingNextBootReport(t); !check.isEmpty()) ocCheck_ = check;
    QString status = !ocCheck_.isEmpty() ? ocCheck_
        : mode == 0 ? QStringLiteral("OC is disabled in BIOS setup — values are ignored") : QStringLiteral("Takes effect after reboot");
    // NVS OCRT: the BIOS put its OC defaults back after a boot that did not complete.
    if (r.json.value("oc_restored").toBool())
        status = QStringLiteral("BIOS restored the OC settings after a failed boot — check the values. ") + status;
    note->setText(status);
    oc_->show();
}

void FwattrTab::refreshOc() {
    const bool free = !ocBusy_ && !busy_;
    bool dirty = false;
    for (const auto &[k, sb] : std::as_const(ocSpins_)) {
        sb->setEnabled(free);
        dirty |= sb->value() != sb->property("stored").toInt();
    }
    if (ocApply_) ocApply_->setEnabled(free && !ocReading_ && dirty);
    if (ocSwitch_) ocSwitch_->setEnabled(free && !ocReading_ && ocSwitch_->property("known").toBool());
}

void FwattrTab::setOcBusy(bool b) {
    ocBusy_ = b;
    ocShown_ = {};  // written to: the next answer is drawn whatever it says
    setBusy(busy_);
}

void FwattrTab::applyOc() {
    if (busy_ || ocBusy_ || ocReading_) return;
    QJsonObject vals;
    for (const auto &[k, sb] : std::as_const(ocSpins_))
        if (sb->value() != sb->property("stored").toInt()) vals[k] = sb->value();
    if (vals.isEmpty()) return;
    setOcBusy(true);
    prewrite::backupThen(QStringLiteral("biosoc"), this, [this, vals] {
        privileged::run(privileged::helperPath(privileged::FIRMWARE_HELPER), QJsonObject{{"op", "set_fw_oc_many"}, {"values", vals}}, this,
                        [this, vals](const privileged::Result &r) {
            if (r.ok()) {  // what was sent, not what the boxes hold
                for (const auto &[k, sb] : std::as_const(ocSpins_)) if (vals.contains(k)) sb->setProperty("stored", vals.value(k).toInt());
                savePendingNextBoot(vals);
            }
            ocNote_->setText(r.ok() ? QStringLiteral("%1 change(s) saved — reboot to apply").arg(vals.size())
                                    : QStringLiteral("Failed: ") + r.message());
            setOcBusy(false);
        }, privileged::FIRMWARE_TIMEOUT_MS);
    });
}

void FwattrTab::switchOc(bool on) {
    const auto undo = [this, on] { ocSwitch_->setChecked(!on); setOcBusy(false); };
    setOcBusy(true);  // from the question on: a read would replace the switch under it
    if (QMessageBox::question(this, tr("CPU overclocking switch"),
            tr("Turn the BIOS's CPU overclocking switch %1?\n\nThis was read from the firmware code and has not been tested on "
               "hardware. If the laptop does not start afterwards, load the BIOS defaults.").arg(on ? tr("on") : tr("off")))
        != QMessageBox::Yes) { undo(); return; }
    prewrite::backupThen(QStringLiteral("biosoc"), this, [this, on, undo] {
        privileged::run(privileged::helperPath(privileged::FIRMWARE_HELPER), QJsonObject{{"op", "set_cpu_oc"}, {"on", on}}, this,
                        [this, undo](const privileged::Result &r) {
            if (!r.ok()) { undo(); ocNote_->setText(tr("Failed: %1").arg(r.message())); return; }
            ocSwitch_->setChecked(r.json.value("cpu_oc").toBool());
            ocNote_->setText(r.json.value("verified").toBool() ? tr("CPU overclocking switch saved")
                : tr("Request sent, but the firmware still reports the old state — check again after a restart"));
            setOcBusy(false);
        }, privileged::FIRMWARE_TIMEOUT_MS);
    });
}

void FwattrTab::showStatus(const QString &m, int t) {
    status_->setText(m);
    if (t) statusTimer_->start(t);
}

void FwattrTab::setBusy(bool b) {
    busy_ = b;
    operations::notifyChanged();
    // Not while reading: greying out a page that is read again on every visit flickers and takes the focus away.
    const bool canEdit = !b && !ocBusy_ && !locked_ && unlock::Manager::instance().unlocked();
    if (theme::experimentalEnabled()) {  // the rows, not the page: the budget and its key stay readable
        for (const Row &row : std::as_const(rows_)) if (row.line) row.line->setEnabled(canEdit);
        refreshDrafts();
    } else tabs_->setEnabled(canEdit);
    applyAll_->setEnabled(canEdit);
    rescan_->setEnabled(!b && !ocBusy_);
    refreshOc();
    if (!b && !wmiReading_ && !ocBusy_ && entryRefreshPending_ && isVisible())
        QTimer::singleShot(0, this, &FwattrTab::refreshOnEntry);
}

void FwattrTab::refreshLockState() {
    // Firmware only honours these writes in Custom. No platform-profile
    // interface at all → nothing to lock against.
    // Cached handler + value (the old code rescanned /sys/class/platform-profile every 2 s).
    pp::Watcher &w = pp::Watcher::instance();
    w.check();
    const auto profile = w.current();
    const bool locked = profile && *profile != QLatin1String("custom");
    if (locked != locked_) {
        locked_ = locked;
        setBusy(busy_);
    }
    if (locked) {
        banner_->setText(tr("Power profile is currently \"%1\", not Custom. The firmware only accepts changes to these "
            "attributes in Custom mode, so editing is disabled here. Switch to Custom on the Home tab to unlock it.")
            .arg(HomeTab::profileLabel(*profile)));
    }
    profileState_->setVisible(profile.has_value());
    profileState_->setCurrentIndex(locked ? 1 : 0);
}

// Experimental: how a known limit is shown. The driver's own wording stays in the tooltip; an attribute that is
// not listed keeps the driver's name and gets the general picture.
struct LimitLook { QString title, detail; const char *picture, *unit; int rank; };
static LimitLook limitLook(const FwAttr &a) {
    const auto t = [](const char *s) { return FwattrTab::tr(s); };
    const QString &n = a.name;
    if (n == QLatin1String("ppt_pl1_spl")) return {t("Sustained power"), t("CPU sustained power limit"), "sustained", "W", 0};
    if (n == QLatin1String("ppt_pl2_sppt")) return {t("Slow package power"), t("Slow package power tracking limit"), "slow", "W", 1};
    if (n == QLatin1String("ppt_pl3_fppt")) return {t("Fast package power"), t("Fast package power tracking limit"), "fast", "W", 2};
    if (n == QLatin1String("ppt_cpu_cl")) return {t("Cross loading power"), t("CPU cross loading power limit"), "cross", "W", 3};
    if (n == QLatin1String("cpu_temp")) return {t("Thermal limit"), t("CPU thermal load limit"), "temp", "°C", 4};
    if (n == QLatin1String("ppt_pl1_tau")) return {t("PL1 time window"), t("CPU PL1 tau"), "clock", "s", 5};
    if (n == QLatin1String("gpu_nv_ctgp")) return {t("Graphics power"), t("Configurable TGP"), "card", "W", 0};
    if (n == QLatin1String("gpu_nv_ppab")) return {t("Performance aware boost"), t("Power aware boost limit"), "gauge", "W", 1};
    if (n == QLatin1String("gpu_nv_cpu_boost")) return {t("GPU to CPU boost"), t("Dynamic boost limit"), "transfer", "W", 2};
    if (n == QLatin1String("gpu_nv_ac_offset")) return {t("AC power baseline offset"), t("Total processing power on AC"), "plug", "W", 3};
    if (n == QLatin1String("gpu_temp")) return {t("Thermal limit"), t("GPU thermal load limit"), "temp", "°C", 4};
    QString shown = a.displayName;
    if (shown.startsWith(QLatin1String("Set the "))) shown.remove(0, 8);
    return {shown, n, "other", "", 9};
}
// The name column of a row: tinted title, quiet second line, and a tag on limits written over WMI.
static QWidget *limitName(QLabel *title, const QString &detail, bool gpu, bool wmi, bool right) {
    auto *host = new QWidget;
    auto *v = new QVBoxLayout(host);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(1);
    title->setWordWrap(true);
    title->setProperty("role", "limitName");
    title->setProperty("domain", gpu ? "gpu" : "cpu");
    title->setAlignment((right ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    v->addWidget(title);
    auto *line = new QHBoxLayout;
    line->setSpacing(6);
    if (right) line->addStretch(1);
    auto *sub = new QLabel(detail);
    sub->setProperty("role", "muted");
    line->addWidget(sub);
    if (wmi) {
        auto *tag = new QLabel(QStringLiteral("WMI"));
        tag->setObjectName(QStringLiteral("limitTag"));
        line->addWidget(tag);
    }
    if (!right) line->addStretch(1);
    v->addLayout(line);
    return host;
}
static QWidget *stacked(std::initializer_list<QWidget *> parts, bool across = false) {
    auto *host = new QWidget;
    auto *box = new QBoxLayout(across ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom, host);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(across ? 6 : 2);
    if (!across) box->addStretch(1);
    for (QWidget *w : parts) if (w) box->addWidget(w);
    if (!across) box->addStretch(1);
    return host;
}

// The same column widths in every row of a page, from the widest text each column has to hold.
static void alignRows(const QList<limitui::LimitRow *> &lines) {
    int name = 0, value = 0, keys = 0, delta = 0;
    for (limitui::LimitRow *line : lines) {
        for (QWidget *w : line->findChildren<QWidget *>()) w->ensurePolished();
        const auto &p = line->parts();
        p.name->layout()->invalidate();
        name = std::max(name, p.name->sizeHint().width());
        if (p.value) value = std::max(value, p.value->sizeHint().width());
        keys = std::max(keys, p.keys->sizeHint().width());
        if (p.delta) delta = std::max(delta, p.delta->fontMetrics().horizontalAdvance(QStringLiteral("+000 °C")));
    }
    for (limitui::LimitRow *line : lines) line->setColumns(std::min(name, 260), delta, value, keys);
}

// Experimental: what each row says about its value, and the scales over the panels. From the editors only.
void FwattrTab::refreshDrafts() {
    for (const Row &row : std::as_const(rows_)) {
        if (!row.line) continue;
        const FwAttr &a = row.info;
        const int v = planned(row);
        const bool editable = !a.readOnly && (a.ranged || a.viaWmi()), known = !a.viaWmi() || row.wmiKnown;
        row.line->setDirty(editable && known && v != a.current);
        const QString unit = QString::fromUtf8(limitLook(a).unit);
        QLabel *delta = row.line->parts().delta;
        delta->setText(!editable || !known || a.def < row.spin->minimum() || v == a.def ? QString()
            : (v > a.def ? QStringLiteral("+") : QStringLiteral("−")) + QString::number(std::abs(v - a.def)) + (unit.isEmpty() ? QString() : QLatin1Char(' ') + unit));
        delta->setToolTip(delta->text().isEmpty() ? QString() : tr("Difference from the default"));
    }
    for (const Summary &sum : std::as_const(summaries_)) {
        if (!sum.card) continue;
        const auto find = [&](const char *name) -> const Row * {
            for (const Row &row : std::as_const(rows_))
                if (row.info.device == sum.device && row.info.name == QLatin1String(name) && (row.info.ranged || row.wmiKnown)) return &row;
            return nullptr;
        };
        const Row *sustained = find("ppt_pl1_spl"), *slow = find("ppt_pl2_sppt"), *fast = find("ppt_pl3_fppt"), *tgp = find("gpu_nv_ctgp"),
                  *boost = find("gpu_nv_ppab"), *cpuHeat = find("cpu_temp"), *gpuHeat = find("gpu_temp");
        limitui::BudgetDial::Half cpu, gpu;
        for (const Row *row : {fast, slow, sustained})  // the highest limit the firmware knows
            if (row) { cpu = {row->info.current, planned(*row), row->spin->maximum()}; break; }
        if (tgp) gpu = {tgp->info.current + (boost ? boost->info.current : 0), planned(*tgp) + (boost ? planned(*boost) : 0),
                        tgp->spin->maximum() + (boost ? boost->spin->maximum() : 0)};
        const auto say = [](const Row *row, const char *unit) { return row ? QStringLiteral("%1 %2").arg(row->info.current).arg(QString::fromUtf8(unit)) : QString(); };
        const QString levels[3][2] = {{say(sustained, "W"), say(tgp, "W")},
                                      {say(slow, "W"), tgp && boost ? QStringLiteral("%1 W").arg(tgp->info.current + boost->info.current) : QString()},
                                      {say(cpuHeat, "°C"), say(gpuHeat, "°C")}};
        sum.card->set(cpu, gpu, levels);
    }
    if (!waiting_) return;
    QStringList changes;
    for (const Row &row : std::as_const(rows_))
        if (row.line && row.line->property("dirty").toBool()) {
            const LimitLook look = limitLook(row.info);
            changes << tr("%1: %2 → %3").arg(look.title, QString::number(row.info.current), QString::number(snapped(row)) + (*look.unit ? QLatin1Char(' ') + QString::fromUtf8(look.unit) : QString()));
        }
    waitingCount_->setText(QString::number(changes.size()));
    waitingCount_->setVisible(!changes.isEmpty());
    waiting_->setText(changes.isEmpty() ? tr("No changes waiting") : changes.size() == 1 ? changes.first() : tr("changes not applied"));
    waiting_->setToolTip(changes.join(QLatin1Char('\n')));
    discard_->setEnabled(!changes.isEmpty() && !busy_);
}

void FwattrTab::rebuild() {
    if (wmiReading_) { entryRefreshPending_ = true; return; }
    if (busy_ || ocBusy_) return;
    readOc();
    entryWmiDrafts_.clear();
    const QString selectedTab = tabs_->tabText(tabs_->currentIndex());
    ++rowsRevision_;
    while (tabs_->count()) { QWidget *w = tabs_->widget(0); navigationtargets::forget(w); tabs_->removeTab(0); w->deleteLater(); }
    rows_.clear();
    summaries_.clear();
    tauLabel_ = nullptr; tauSlider_ = nullptr; tauSpin_ = nullptr; tauNote_ = nullptr; tauLine_ = nullptr;  // went with the old pages

    const QList<FwAttr> attrs = drawnFrom_ = discover();
    {   // Remember the firmware ranges while the attributes are there.
        QJsonObject cache = readRangeCache();
        for (const FwAttr &a : attrs) {
            if (a.path.isEmpty()) continue;  // synthesized (missing) row
            QJsonObject c = cache.value(a.name).toObject();
            c["display"] = a.displayName;
            if (a.ranged) { c["min"] = a.min; c["max"] = a.max; c["default"] = a.def; }
            cache[a.name] = c;
            cache["_device"] = a.device;
        }
        writeRangeCache(cache);
    }
    if (theme::experimentalEnabled()) {
        const auto known = [&](const char *prefix) { return std::any_of(attrs.cbegin(), attrs.cend(), [&](const FwAttr &a) { return category(a.name) == QLatin1String(prefix); }); };
        compare_->setVisible(!known("CPU") && !known("GPU"));  // else it stands in the budget card
    }
    if (attrs.isEmpty()) {
        tabs_->addTab(new QLabel(tr("No firmware-attributes device found.")), QStringLiteral("—"));
        if (theme::experimentalEnabled()) findChild<QLabel *>(QStringLiteral("fwSource"))->setText(BASE);
        wmiStale_ = true;
        setBusy(false);
        refreshDrafts();
        return;
    }

    QMap<QString, QList<FwAttr>> byDev;
    for (const FwAttr &a : attrs) byDev[a.device].append(a);
    if (theme::experimentalEnabled())
        findChild<QLabel *>(QStringLiteral("fwSource"))->setText(byDev.size() == 1 ? byDev.firstKey() + QStringLiteral("  ·  ") + BASE : BASE);

    for (auto it = byDev.cbegin(); it != byDev.cend(); ++it) {
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        if (theme::experimentalEnabled()) pageparts::even(scroll);
        auto *page = new QWidget;
        auto *pl = new QVBoxLayout(page);
        const bool studio = theme::experimentalEnabled();
        pl->setContentsMargins(studio ? 0 : 2, studio ? 0 : 4, studio ? 0 : 2, studio ? 0 : 2);
        pl->setSpacing(6);
        // Experimental: processor rows left, graphics rows right as their mirror image, the power budget between them.
        limitui::LimitBoard *board = nullptr;
        if (studio) {
            limitui::BudgetCard *card = nullptr;
            if (std::any_of(it->cbegin(), it->cend(), [](const FwAttr &a) { return category(a.name) != QLatin1String("Other"); })) {
                auto *key = new QPushButton(compare_->text());
                key->setCheckable(true);
                key->setChecked(compare_->isChecked());
                connect(key, &QPushButton::toggled, compare_, &QPushButton::setChecked);
                connect(compare_, &QPushButton::toggled, key, &QPushButton::setChecked);
                card = new limitui::BudgetCard(key);
                summaries_.append({it.key(), card});
            }
            board = new limitui::LimitBoard(card);
            pl->addWidget(board, 1);
        }
        for (const QString &group : {QStringLiteral("CPU"), QStringLiteral("GPU"), QStringLiteral("Other")}) {
            QList<FwAttr> items;
            for (const FwAttr &a : *it) if (category(a.name) == group) items.append(a);
            if (items.isEmpty()) continue;
            const bool gpu = group == QLatin1String("GPU"), other = group == QLatin1String("Other");
            auto *box = board ? nullptr : new QGroupBox(group);
            auto *g = board ? nullptr : new QGridLayout(box);
            if (board) std::stable_sort(items.begin(), items.end(), [](const FwAttr &a, const FwAttr &b) { return limitLook(a).rank < limitLook(b).rank; });
            if (g) {
                g->setHorizontalSpacing(8);
                g->setVerticalSpacing(2);
                g->setColumnStretch(1, 1);
            }
            int r = 0;
            for (const FwAttr &a : items) {
                const int index = rows_.size();
                const LimitLook look = limitLook(a);
                const bool right = board && (other ? board->rows(true) < board->rows(false) : gpu);  // the rest fills the shorter side
                auto *label = new QLabel(board ? look.title : a.displayName);
                QString tip = QStringLiteral("%1\nmin=%2  max=%3  step=%4  default=%5")
                                  .arg(a.name).arg(a.min).arg(a.max).arg(a.step).arg(a.def);
                if (a.viaWmi() && kwcnKnob(a.name)) tip = a.name + QLatin1Char('\n') + kwcnTip(a.name);
                else if (a.viaWmi() && a.ranged) tip += QStringLiteral("\n⚙ read and written via Lenovo WMI (acpi_call): the kernel's value is not this BIOS's");
                else if (a.viaWmi()) tip += QStringLiteral("\n⚙ the kernel gives no range — read and written via Lenovo WMI (acpi_call)");
                else if (a.readOnly) tip += QStringLiteral("\n🔒 read-only here: a status value, or a write that is a hardware action (dgpu_enable hot-unplugs the GPU)");
                else if (!a.ranged) tip += a.max == 0 && a.current == 0 && a.def == 0 ? QStringLiteral("\nthe firmware reports 0 for the value, the range and the default: this BIOS does not use the limit")
                                                                       : QStringLiteral("\n⚠ firmware reports no valid range for this attribute");
                label->setToolTip(board ? a.displayName + QLatin1Char('\n') + tip : tip);
                if (!board) g->addWidget(label, r, 0);

                QSlider *slider = nullptr;
                QLabel *noRange = nullptr;
                const int lo = std::max(1, a.viaWmi() ? a.wmiMin : a.min), hi = std::max(lo, a.viaWmi() ? a.wmiMax : a.max);
                if (a.ranged || a.viaWmi()) {
                    slider = board ? new limitui::LimitRail(right, a.def >= lo ? std::optional(a.def) : std::nullopt) : new QSlider(Qt::Horizontal);
                    slider->setRange(lo, hi);
                    slider->setSingleStep(a.viaWmi() ? 1 : a.step);
                    slider->setPageStep(a.viaWmi() ? 1 : a.step);
                    slider->setValue(a.current);
                    if (a.viaWmi() && !board) theme::setLiveSheet(slider, [] { return QStringLiteral("QSlider::sub-page:horizontal { background: %1; }"
                                                                         "QSlider::sub-page:horizontal:disabled { background: %2; }").arg(theme::PURPLE, theme::BG4); });
                    if (!board) g->addWidget(slider, r, 1);
                } else {
                    // All zero: the firmware lists the limit and does nothing with it (PL3 on the 16IRX8), which is no fault.
                    const bool absent = !a.readOnly && a.current == 0 && a.def == 0 && a.min == 0 && a.max == 0;
                    noRange = new QLabel(absent ? tr("Not supported by this BIOS") : tr("⚠ no range"));
                    if (absent) noRange->setProperty("role", "muted");
                    else noRange->setProperty("tone", "warn");
                    if (!board) g->addWidget(noRange, r, 1);
                }
                auto *spin = new QSpinBox;
                navigationtargets::mark(spin, QStringLiteral("fw/") + a.device + QLatin1Char('/') + a.name, a.displayName, a.name + QLatin1Char(' ') + a.device + QStringLiteral(" firmware WMI BIOS güç limit"));
                spin->setMinimumWidth(std::max(70, spin->sizeHint().width()));
                if (a.viaWmi()) spin->setRange(std::max(1, a.wmiMin), std::max(1, a.wmiMax));
                else if (a.ranged) { spin->setRange(std::max(1, a.min), std::max(1, a.max)); spin->setSingleStep(a.step); }
                else { spin->setRange(std::min(0, a.current), std::max(0, a.current)); spin->setButtonSymbols(QAbstractSpinBox::NoButtons); }  // shown as it is, 0 too
                spin->setValue(a.current);
                if (!board) g->addWidget(spin, r, 2);
                if (slider) {
                    connect(slider, &QSlider::valueChanged, spin, &QSpinBox::setValue);
                    connect(spin, &QSpinBox::valueChanged, slider, &QSlider::setValue);
                }
                auto *apply = new QPushButton(tr("Apply"));
                apply->setMinimumWidth(64);
                connect(apply, &QPushButton::clicked, this, [this, index] { applyRow(index); });
                if (!board) g->addWidget(apply, r, 3);
                auto *def = board ? new limitui::GlyphKey(QStringLiteral("undo"), a.def >= lo ? tr("Back to the default, %1").arg(a.def) : tr("Default"))
                                   : new QPushButton(tr("Default"));
                if (!board) def->setMinimumWidth(std::max(72, def->sizeHint().width()));
                connect(def, &QPushButton::clicked, spin, [this, index, spin] { spin->setValue(rows_.at(index).info.def); });
                if (!board) g->addWidget(def, r, 4);
                // No authoritative range → nothing safe to offer: whole row disabled.
                if (!a.ranged && !a.viaWmi()) { spin->setEnabled(false); apply->setEnabled(false); }
                QLabel *baselineNote = nullptr;
                if (a.viaWmi()) {
                    spin->setEnabled(false);
                    slider->setEnabled(false);
                    apply->setEnabled(false);
                    baselineNote = new QLabel;
                    baselineNote->setTextFormat(Qt::PlainText);
                    baselineNote->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                    baselineNote->setProperty("tone", "warn");
                    baselineNote->setWordWrap(true);
                    baselineNote->hide();
                    if (!board) g->addWidget(baselineNote, r, 1);
                }
                rows_.append({a, slider, spin, apply, def, baselineNote});
                refreshDefault(rows_.last(), a.ranged);
                ++r;
                if (board) {
                    spin->setObjectName(QStringLiteral("limitValue"));
                    spin->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                    if (*look.unit) spin->setSuffix(QLatin1Char(' ') + QString::fromUtf8(look.unit));
                    apply->setObjectName(QStringLiteral("limitApply"));
                    QFont heavy = apply->font();  // a changed row names its key in bold
                    heavy.setBold(true);
                    apply->setMinimumWidth(std::max(64, QFontMetrics(heavy).horizontalAdvance(apply->text()) + 30));
                    auto *delta = new QLabel;
                    delta->setProperty("role", "limitDelta");
                    delta->setProperty("domain", right ? "gpu" : "cpu");
                    auto *scale = slider ? new limitui::RailScale(static_cast<limitui::LimitRail *>(slider)) : nullptr;
                    rows_.last().scale = scale;
                    rows_.last().line = board->add(new limitui::LimitRow({new limitui::LimitIcon(QString::fromLatin1(look.picture), right),
                        limitName(label, look.detail, right, a.viaWmi(), right), stacked({slider ? static_cast<QWidget *>(slider) : noRange, scale, baselineNote}),
                        spin, right ? stacked({apply, def}, true) : stacked({def, apply}, true), delta}, right), right);
                    connect(spin, &QSpinBox::valueChanged, this, &FwattrTab::refreshDrafts);
                }
            }
            const auto isTau = [](const FwAttr &a) { return a.viaWmi() && a.name == QLatin1String("ppt_pl1_tau"); };
            if (group == QLatin1String("CPU") && !tauSlider_ && std::none_of(items.cbegin(), items.cend(), isTau)) {
                // PL1 tau: laid out like the rows above but never editable (no kernel attribute; on AMD
                // nothing in the ACPI tables passes a write on). Hidden until the EC has been read.
                const QString tip = QStringLiteral(
                    "PL1 tau: how long the CPU may stay above PL1 before it is held to it. The firmware keeps it in the EC\n"
                    "(WMI feature 0x01070000) without a kernel attribute, in the steps of Intel's time-window encoding\n"
                    "(20, 24, 28, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160 s). On AMD nothing in the ACPI tables passes it on,\n"
                    "so whether changing it would do anything is unknown: shown, not offered.");
                tauLabel_ = new QLabel(tr("CPU PL1 tau (time window)"));
                tauSlider_ = new QSlider(Qt::Horizontal);
                tauSlider_->setRange(20, 160);
                tauSlider_->setEnabled(false);
                tauSpin_ = new QSpinBox;
                tauSpin_->setMinimumWidth(std::max(70, tauSpin_->sizeHint().width()));
                tauSpin_->setRange(0, 999);
                tauSpin_->setSuffix(QStringLiteral(" s"));
                tauSpin_->setButtonSymbols(QAbstractSpinBox::NoButtons);
                tauSpin_->setEnabled(false);
                tauNote_ = board ? new glyphs::Caption(tr("read-only"), QStringLiteral("lock")) : new QLabel(tr("🔒 read-only"));
                tauNote_->setProperty("role", "muted");
                tauNote_->setEnabled(!board);  // a quiet lock: nothing to press here
                tauNote_->setAlignment(Qt::AlignCenter);
                for (QWidget *w : {static_cast<QWidget *>(tauLabel_), static_cast<QWidget *>(tauSlider_),
                                   static_cast<QWidget *>(tauSpin_), static_cast<QWidget *>(tauNote_)})
                    w->setToolTip(tip);
                if (board) {
                    delete tauSlider_;
                    auto *rail = new limitui::LimitRail(false, std::nullopt);
                    rail->setRange(20, 160);
                    rail->setEnabled(false);
                    rail->setToolTip(tip);
                    tauSlider_ = rail;
                    tauLabel_->setText(tr("PL1 time window"));
                    tauSpin_->setObjectName(QStringLiteral("limitValue"));
                    tauSpin_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                    tauSpin_->setSpecialValueText(QStringLiteral("—"));
                    auto *icon = new limitui::LimitIcon(QStringLiteral("clock"), false);
                    icon->setEnabled(false);
                    tauLine_ = board->add(new limitui::LimitRow({icon, limitName(tauLabel_, tr("CPU PL1 tau"), false, false, false),
                        stacked({rail, new limitui::RailScale(rail)}), tauSpin_, stacked({tauNote_}, true), new QLabel}), false);
                } else {
                    g->addWidget(tauLabel_, r, 0);
                    g->addWidget(tauSlider_, r, 1);
                    g->addWidget(tauSpin_, r, 2);
                    g->addWidget(tauNote_, r, 3, 1, 2);
                    ++r;
                }
                showTau();
            }
            // Explain the WMI rows right under the box that contains them.
            bool anyWmi = false;
            for (const FwAttr &a : items) anyWmi |= a.viaWmi() && !a.ranged && zeroRangeKnob(a.name);  // the note is about the GPU limits
            if (anyWmi) {
                auto *note = new QLabel(tr("<span style='color:%1'>⚙</span> <b>cTGP</b>, <b>power performance aware boost</b> and <b>GPU to CPU dynamic "
                    "boost</b> are reported by the firmware without a valid range (min = max = 0), so the kernel refuses "
                    "to write them through sysfs. These three are written directly through the Lenovo WMI method "
                    "(<tt>\\_SB.GZFD.WMAE</tt>) with <tt>acpi_call</tt> and read back from it. The values come from the firmware's own list. Firmware without one gets fixed limits: Dynamic Boost 1–25 W, "
                    "cTGP from 5 W up to the vBIOS max power limit of the GPU minus Dynamic Boost (150 W on an RTX 5080 Laptop). 0 is never written: the firmware would drop the attribute. "
                    "Needs the <tt>acpi_call</tt> module.").arg(theme::PURPLE));
                note->setTextFormat(Qt::RichText);
                note->setWordWrap(true);
                note->setProperty("role", "muted");
                if (board) {
                    auto *title = new QLabel(tr("Written through Lenovo WMI"));
                    auto *details = new QPushButton(tr("Details"));
                    connect(details, &QPushButton::clicked, this, [this, note] {
                        QMessageBox::information(this, tr("Written through Lenovo WMI"), note->text());
                    });
                    note->hide();
                    auto *summary = new QLabel(tr("The kernel gives no range for these three. They are written with acpi_call and read back after each write."));
                    summary->setProperty("role", "muted");
                    summary->setWordWrap(true);
                    summary->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                    board->add(new limitui::LimitRow({new limitui::LimitIcon(QStringLiteral("rom"), true), limitName(title, tr("Limits marked"), true, true, true),
                        stacked({summary, note}), nullptr, details, nullptr}, true), true)->setProperty("info", true);
                } else g->addWidget(note, r++, 0, 1, 5);
            }
            if (box) pl->addWidget(box);
        }
        if (!board) pl->addStretch();
        scroll->setWidget(page);
        tabs_->addTab(scroll, it.key());
        if (board) alignRows(board->lines(false) + board->lines(true));
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (tabs_->tabText(i) == selectedTab) { tabs_->setCurrentIndex(i); break; }
    for (const Row &row : std::as_const(rows_)) if (row.info.viaWmi()) showUnknown(row, tr("Not read yet"), {});
    setBusy(false);
    refreshDrafts();
    // WMI rows are read through pkexec + acpi_call: only once the tab is
    // actually shown. The constructor runs at login with the app hidden in the
    // tray, where it used to cost a root helper run (and, in a session polkit
    // does not treat as active, a password prompt out of nowhere).
    wmiStale_ = true;
    if (isVisible()) readWmi();
}

void FwattrTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    // Scenes, profile changes and other tools rewrite these values while the tab is not looking, so every
    // (re)open reads all of them again. While an apply is running the read waits for its end.
    refreshOnEntry();
}

/// The same limits with the same ranges as the ones drawn: their new values go into the rows that stand there, so size,
/// scroll position, focus and unsaved values stay. A WMI row keeps its last reading until the next one is in.
/// False, and nothing touched, when the page has to be drawn again.
bool FwattrTab::refreshInPlace() {
    const QList<FwAttr> now = discover();
    const auto same = [](const FwAttr &a, const FwAttr &b) {
        return a.path == b.path && a.device == b.device && a.name == b.name && a.displayName == b.displayName && a.wmiKey == b.wmiKey
            && a.ranged == b.ranged && a.readOnly == b.readOnly && a.def == b.def && a.min == b.min && a.max == b.max && a.step == b.step
            && (a.ranged || (a.current == 0) == (b.current == 0));  // all zero is drawn as "not supported"
    };
    if (rows_.isEmpty() || !std::equal(now.cbegin(), now.cend(), drawnFrom_.cbegin(), drawnFrom_.cend(), same)) return false;
    readOc();
    for (Row &row : rows_) {
        if (row.info.viaWmi()) continue;
        const auto a = std::find_if(now.cbegin(), now.cend(), [&](const FwAttr &x) { return x.path == row.info.path; });
        const bool draft = !row.info.readOnly && touched(row);
        row.info.current = a->current;
        row.info.capturedAt = a->capturedAt;
        if (!a->ranged) row.spin->setRange(std::min(0, a->current), std::max(0, a->current));
        if (!draft && row.spin->value() != a->current) row.spin->setValue(a->current);  // not over a number that is being typed
    }
    refreshDrafts();
    wmiStale_ = true;
    readWmi();
    return true;
}

void FwattrTab::refreshOnEntry() {
    if (!isVisible()) return;
    if (busy_ || wmiReading_ || ocBusy_ || confirming_) { entryRefreshPending_ = true; return; }
    entryRefreshPending_ = false;
    refreshLockState();
    if (refreshInPlace()) return;
    // Explicit Rescan still rebuilds from scratch. On navigation preserve drafts by
    // hardware identity and refresh their baselines independently.
    QMap<QString, int> drafts = entryWmiDrafts_;
    for (const Row &r : std::as_const(rows_))
        if (!r.info.readOnly && (!r.info.viaWmi() || r.wmiKnown) && touched(r))
            drafts.insert(r.info.device + '/' + r.info.name, r.spin->value());
    const auto *old = qobject_cast<QScrollArea *>(tabs_->currentWidget());
    const int scrolled = old ? old->verticalScrollBar()->value() : 0;
    rebuild();
    if (auto *now = qobject_cast<QScrollArea *>(tabs_->currentWidget()); now && scrolled)
        QTimer::singleShot(0, now, [now, scrolled] { now->verticalScrollBar()->setValue(scrolled); });
    for (Row &r : rows_) {
        const auto key = r.info.device + '/' + r.info.name;
        if (!drafts.contains(key)) continue;
        if (r.info.viaWmi()) entryWmiDrafts_[key] = drafts[key];
        else if (drafts[key] >= r.spin->minimum() && drafts[key] <= r.spin->maximum())
            r.spin->setValue(drafts[key]);
    }
    if (wmiStale_) readWmi();
}

/// The box holds something other than what the firmware has. A value outside the offered range (0 where 1 is the least that
/// is written) shows as the nearest one that can be chosen; that alone is no change.
bool FwattrTab::touched(const Row &r) {
    return r.spin->value() != std::clamp(r.info.current, r.spin->minimum(), r.spin->maximum());
}

/// Value snapped onto the driver's min + k·step grid (the helper checks the
/// range but not the step; an off-grid value is rounded by the WMI method
/// in firmware-specific ways, so it's never sent).
int FwattrTab::snapped(const Row &r) const {
    const int v = r.spin->value();
    if (r.info.viaWmi() && !r.info.wmiAllowed.isEmpty())  // the firmware's own list; a value in between goes to the nearest one
        return *std::min_element(r.info.wmiAllowed.cbegin(), r.info.wmiAllowed.cend(),
                                 [v](int a, int b) { return std::abs(a - v) < std::abs(b - v); });
    if (r.info.viaWmi() || !r.info.ranged || r.info.step <= 1) return v;
    const int first = std::max(0, (1 - r.info.min + r.info.step - 1) / r.info.step);
    const int last = (r.info.max - r.info.min) / r.info.step;
    if (first > last) return v; // helper will refuse an invalid firmware range
    const int k = std::clamp(qRound(double(v - r.info.min) / r.info.step), first, last);
    return r.info.min + k * r.info.step;
}

/// What Apply would leave in the firmware: the value it sends, or the current one while the box was not changed.
int FwattrTab::planned(const Row &r) const { return touched(r) ? snapped(r) : r.info.current; }

/// Default is offered only when the firmware reported one inside the range that may be written (0 = none).
void FwattrTab::refreshDefault(const Row &r, bool writable) {
    const bool known = r.info.def >= r.spin->minimum() && r.info.def <= r.spin->maximum();
    r.def->setEnabled(writable && known);
    if (!known) r.def->setToolTip(tr("The firmware reports no usable default for this limit"));
}

/// A WMI row whose value is not known shows `note` in place of its rail and "—" in place of a number.
void FwattrTab::showUnknown(const Row &r, const QString &note, const QString &tip) {
    r.baselineNote->setText(note);
    r.baselineNote->setToolTip(tip);
    r.baselineNote->setVisible(!note.isEmpty());
    r.slider->setVisible(note.isEmpty());
    if (r.scale) r.scale->setVisible(note.isEmpty());
    r.spin->setSpecialValueText(note.isEmpty() ? QString() : QStringLiteral("—"));
    if (!note.isEmpty()) r.spin->setValue(r.spin->minimum());
}

bool FwattrTab::confirmChanges(const QList<int> &indices) {
    if (busy_ || wmiReading_ || locked_ || indices.isEmpty()) return false;
    const auto revision = rowsRevision_;
    struct Change { int index; QString path, key; int oldValue, draft; };
    QList<Change> captured;
    QStringList lines;
    for (int i : indices) {
        if (i < 0 || i >= rows_.size()) return false;
        const auto &row = rows_.at(i); const auto &a = row.info;
        if (a.readOnly || (!a.ranged && !a.viaWmi())) return false;
        if (a.viaWmi() && (!wmiReady_ || wmiStale_ || !row.wmiKnown || !row.wmiWritable)) return false;
        // Firmware sysfs reads are direct, never display-cache evidence. A
        // change since the last scan requires another explicit rescan/review.
        const auto current = a.viaWmi() ? std::optional<int>(a.current) : readInt(a.path);
        if (!current || *current != a.current) {
            QMessageBox::warning(this, tr("Firmware changes"), tr("A parameter changed or cannot be read. Rescan and review the draft before applying."));
            return false;
        }
        if (*current <= 0) {
            if (indices.size() != 1 || a.viaWmi()) {
                QMessageBox::warning(this, tr("Firmware changes"), tr("This parameter has no recoverable original value. Apply a single sysfs parameter separately; automatic or WMI batch writes are refused."));
                return false;
            }
            lines << tr("Warning: %1 has no recoverable original value. If this write fails, rollback is not guaranteed.").arg(a.name);
        }
        const int value = snapped(row);
        captured.append(Change{i, a.path, a.wmiKey, *current, value});
        const QString transport = a.viaWmi() ? tr("WMI (last read; checked again before writing)") : tr("sysfs (direct read)");
        lines << QStringLiteral("%1 / %2: %3 → %4 · %5").arg(a.device, a.name).arg(*current).arg(value).arg(transport);
    }
    QMessageBox dialog(QMessageBox::Question, tr("Firmware changes"),
        tr("Review the exact firmware values to be sent. The numbers use the firmware's native units. Cancel sends no write request."),
        QMessageBox::Ok | QMessageBox::Cancel, this);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setInformativeText(lines.join(QLatin1Char('\n')));
    dialog.setDefaultButton(QMessageBox::Cancel);
    confirming_ = true;
    const bool agreed = dialog.exec() == QMessageBox::Ok;
    confirming_ = false;
    if (entryRefreshPending_) QTimer::singleShot(0, this, &FwattrTab::refreshOnEntry);  // it waited for the answer
    if (!agreed) return false;
    refreshLockState();
    if (busy_ || wmiReading_ || locked_ || revision != rowsRevision_) return false;
    for (const auto &change : captured) {
        if (change.index >= rows_.size()) return false;
        const auto &row = rows_.at(change.index);
        if (row.info.path != change.path || row.info.wmiKey != change.key || row.info.current != change.oldValue || snapped(row) != change.draft) return false;
        if (!row.info.viaWmi() && readInt(change.path) != std::optional<int>(change.oldValue)) {
            QMessageBox::warning(this, tr("Firmware changes"), tr("A parameter changed during confirmation. Nothing was sent.")); return false;
        }
        if (row.info.viaWmi() && (!wmiReady_ || wmiStale_ || !row.wmiKnown || !row.wmiWritable)) return false;
    }
    return true;
}

/// Apply pressed while the values are being read: it goes on with the new ones.
bool FwattrTab::waitForRead(const std::function<void()> &then) {
    if (wmiReading_) afterRead_ = [this, then, revision = rowsRevision_] { if (revision == rowsRevision_) then(); };
    return wmiReading_;
}

void FwattrTab::applyRow(int index) {
    if (waitForRead([this, index] { applyRow(index); })) return;
    if (busy_ || locked_ || index < 0 || index >= rows_.size() || rows_[index].info.readOnly) return;
    if (!confirmChanges({index})) return;
    if (rows_[index].info.viaWmi()) { applyWmi({index}); return; }
    if (!rows_[index].info.ranged) return;
    const int value = snapped(rows_[index]);
    rows_[index].spin->setValue(value);
    const QString name = rows_[index].info.name, path = rows_[index].info.path;
    setBusy(true);
    privileged::run(helperPath(), QJsonObject{{"path", path}, {"value", value},
        {"expected", rows_[index].info.current}, {"allow_unrecoverable", rows_[index].info.current <= 0}}, this,
        [this, index, value, name](const privileged::Result &r) {
            setBusy(false);
            if (!r.reached) { QMessageBox::critical(this, "Authorization failed", r.error); return; }
            if (index >= rows_.size()) return;
            // Also after a failure: the firmware may have kept another value.
            const auto actual = readInt(rows_[index].info.path);
            if (actual) { rows_[index].info.current = *actual; rows_[index].info.capturedAt = QDateTime::currentDateTime().toString(Qt::ISODate); }
            refreshDrafts();
            if (!r.ok()) {
                QMessageBox::critical(this, "Error", name + " not written:\n" + (r.message().isEmpty() ? "unknown error" : r.message()));
                return;
            }
            if (!actual || *actual != value) {
                showStatus(tr("%1: write returned, but direct readback did not verify the requested value.").arg(name), 10000);
                return;
            }
            showStatus(tr("%1 = %2 (readback matches)").arg(name).arg(value));
        });
}

void FwattrTab::applyAll() {
    if (waitForRead([this] { applyAll(); })) return;
    if (busy_ || locked_) return;
    QList<int> changed, wmiChanged;
    QJsonArray items;
    for (int i = 0; i < rows_.size(); ++i) {
        Row &r = rows_[i];
        if (r.info.readOnly) continue;
        if (r.info.viaWmi()) { if (wmiReady_ && !wmiStale_ && r.wmiKnown && r.wmiWritable && touched(r)) wmiChanged << i; continue; }
        if (!r.info.ranged) continue;
        const int v = snapped(r);
        if (!touched(r) || v == r.info.current) continue;
        changed << i;
        items.append(QJsonObject{{"path", r.info.path}, {"value", v}, {"expected", r.info.current}});
    }
    if (changed.isEmpty() && wmiChanged.isEmpty()) { QMessageBox::information(this, "Apply All", "No changes to apply."); return; }
    for (int i : changed) {
        if (rows_[i].info.current <= 0) {
            QMessageBox::warning(this, tr("Firmware changes"),
                tr("%1 has no recoverable original value. Use its individual Apply button and review the rollback warning. No batch was sent.").arg(rows_[i].info.name));
            return;
        }
    }
    if (!confirmChanges(changed + wmiChanged)) return;
    if (changed.isEmpty()) { applyWmi(wmiChanged); return; }
    for (int i : changed) rows_[i].spin->setValue(snapped(rows_[i]));
    if (wmiChanged.isEmpty()) { applySysfs(changed, items, {}); return; }
    // Two helpers, two writes: the second one is checked in full before the first one starts.
    setBusy(true);
    privileged::run(gpuHelperPath(), wmiRequest(QStringLiteral("check"), wmiChanged), this, [this, changed, wmiChanged, items](const privileged::Result &r) {
        setBusy(false);
        if (r.ok()) { applySysfs(changed, items, wmiChanged); return; }
        QMessageBox::warning(this, tr("Firmware changes"), tr("Nothing was written. The WMI limits cannot be applied now:\n%1").arg(wmiFailure(r)));
        readWmi();
    });
}

void FwattrTab::applySysfs(const QList<int> &changed, const QJsonArray &items, const QList<int> &wmiChanged) {
    setBusy(true);
    privileged::run(helperPath(), QJsonDocument(items).toJson(QJsonDocument::Compact), this,
        [this, changed, wmiChanged, items](const privileged::Result &r) {
            setBusy(false);
            if (!r.reached) { QMessageBox::critical(this, "Authorization failed", r.error); return; }
            const QJsonArray results = r.json.value("results").toArray();
            QStringList failures;
            int applied = 0;
            for (int k = 0; k < changed.size(); ++k) {
                Row &row = rows_[changed[k]];
                const QJsonObject res = results.at(k).toObject();
                const int requested = items.at(k).toObject().value(QStringLiteral("value")).toInt();
                const auto actual = readInt(row.info.path);
                if (actual) { row.info.current = *actual; row.info.capturedAt = QDateTime::currentDateTime().toString(Qt::ISODate); }
                if (res.value("ok").toBool() && res.value("path").toString() == row.info.path && actual && *actual == requested) ++applied;
                else failures << row.info.name + ": " + res.value("error").toString(tr("Write or direct readback not verified"));
            }
            refreshDrafts();
            if (!r.ok() && !r.json.contains("results")) failures = {r.firmwareMessage()};
            if (failures.isEmpty()) showStatus(QStringLiteral("Applied %1 attribute(s)").arg(applied));
            else QMessageBox::warning(this, "Some writes failed",
                QStringLiteral("%1/%2 attribute(s) applied.\n\nFailures:\n").arg(applied).arg(changed.size()) + failures.join('\n'));
            if (!wmiChanged.isEmpty()) {
                if (failures.isEmpty() && r.ok()) {
                    QJsonArray undo;
                    for (const auto &item : items)
                        undo.append(QJsonObject{{"path", item.toObject().value("path")}, {"value", item.toObject().value("expected")}, {"expected", item.toObject().value("value")}});
                    applyWmi(wmiChanged, undo);
                } else showStatus(tr("WMI phase not sent because the sysfs phase was not fully verified. Review and retry separately."), 10000);
            }
        });
}

/// The knobs of `indices` with the values to write and, as "expected", the ones they were chosen against.
/// The helper compares those with the firmware under its lock and writes nothing if one has changed.
QJsonObject FwattrTab::wmiRequest(const QString &op, const QList<int> &indices) const {
    QJsonObject values, expected;
    for (int i : indices) {
        values[rows_[i].info.wmiKey] = snapped(rows_[i]);
        expected[rows_[i].info.wmiKey] = rows_[i].info.current;
    }
    return {{"op", op}, {"values", values}, {"expected", expected}};
}

QString FwattrTab::wmiFailure(const privileged::Result &r) {
    const QString why = r.reached ? r.firmwareMessage() : r.error;
    return r.json.value("rollback_verified") == QJsonValue(false) ? why + QLatin1Char('\n') + tr("The previous WMI limits could not be confirmed after the failure.") : why;
}

/// The sysfs limits of an Apply All are written but its WMI limits are not: say so and offer the way back.
/// `undo` = fwattr-helper batch with the previous values; empty when there was no sysfs part.
void FwattrTab::offerSysfsUndo(const QJsonArray &undo, const QString &reason) {
    if (undo.isEmpty()) return;
    setBusy(true);  // the page stays as it is while the question is open
    if (QMessageBox::question(this, tr("Only part of the changes was applied"),
            tr("%n sysfs limit(s) were written, but the WMI limits were not confirmed:\n%1\n\nPut the sysfs limits back to their previous values?", nullptr, int(undo.size())).arg(reason))
        != QMessageBox::Yes) {
        setBusy(false);
        showStatus(tr("Partly applied: the sysfs limits are new, the WMI limits were not confirmed."), 10000);
        readWmi();
        return;
    }
    privileged::run(helperPath(), QJsonDocument(undo).toJson(QJsonDocument::Compact), this, [this, undo](const privileged::Result &r) {
        for (const auto &item : undo)
            for (Row &row : rows_)
                if (row.info.path == item.toObject().value("path").toString())
                    if (const auto actual = readInt(row.info.path)) { row.info.current = *actual; row.info.capturedAt = QDateTime::currentDateTime().toString(Qt::ISODate); }
        setBusy(false);
        refreshDrafts();
        if (r.ok()) showStatus(tr("The previous sysfs limits are back."), 10000);
        else QMessageBox::warning(this, tr("Only part of the changes was applied"), tr("The previous sysfs limits could not be restored:\n%1").arg(r.reached ? r.firmwareMessage() : r.error));
        readWmi();
    });
}

void FwattrTab::applyWmi(const QList<int> &indices, const QJsonArray &undo) {
    if (busy_ || wmiReading_ || indices.isEmpty()) return;
    if (locked_) { offerSysfsUndo(undo, tr("The power profile is no longer Custom.")); return; }
    if (!wmiReady_) {
        QMessageBox::warning(this, "acpi_call needed", tr("These attributes are written through acpi_call, which is not available.\n"
                                            "Load it with: modprobe acpi_call (install: %1).").arg(systools::installCommand(QStringLiteral("acpi_call"))));
        return;
    }
    for (int i : indices)
        if (i < 0 || i >= rows_.size() || rows_[i].info.readOnly || !rows_[i].info.viaWmi() || !rows_[i].wmiKnown || !rows_[i].wmiWritable || wmiStale_) return;
    if (comparison_->isVisible()) {
        QStringList changes;
        for (int index : indices) {
            const Row &row = rows_[index];
            changes << tr("%1: %2 → %3").arg(row.info.wmiKey).arg(row.info.current).arg(snapped(row));
        }
        comparison_->appendPlainText(tr("Before apply → requested (WMAE): %1").arg(changes.join(", ")));
    }
    const QJsonObject request = wmiRequest(QStringLiteral("apply"), indices);
    setBusy(true);
    privileged::run(gpuHelperPath(), request, this,
        [this, undo, requested = request.value("values").toObject()](const privileged::Result &r) {
            wmiStale_ = true;
            if (!r.ok() && !undo.isEmpty()) { offerSysfsUndo(undo, wmiFailure(r)); return; }
            setBusy(false);
            if (!r.reached) { QMessageBox::critical(this, "Authorization failed", r.error); readWmi(); return; }
            QStringList fails, oks;
            for (const auto &x : r.json.value("results").toArray()) {
                const QJsonObject o = x.toObject();
                (o.value("ok").toBool() ? oks : fails) << o.value("message").toString();
            }
            if (r.json.value("code").toString() == QLatin1String("power_baseline_unavailable"))
                showStatus(tr("Firmware values were not changed. The original power limit could not be verified."), 10000);
            else if (!r.ok()) QMessageBox::warning(this, "WMI write failed", wmiFailure(r));
            else if (!fails.isEmpty()) QMessageBox::warning(this, "WMI write failed", fails.join('\n'));
            if (r.ok() && !oks.isEmpty()) showStatus(tr("WMI write returned; refreshing hardware values.") + QStringLiteral(" · ") + oks.join(" · "), 5000);
            wmiStale_ = true;
            readWmi(r.ok() ? requested : QJsonObject());  // show what the EC holds now
        });
}

void FwattrTab::readWmi(const QJsonObject &requested) {
    bool any = false;
    for (const Row &r : std::as_const(rows_)) any |= r.info.viaWmi();
    if ((!any && !comparison_->isVisible()) || busy_ || wmiReading_) return;
    wmiReading_ = true;
    operations::notifyChanged();
    const auto revision = rowsRevision_;
    setBusy(false);
    privileged::run(gpuHelperPath(), QJsonObject{{"op", "status"}, {"envelope", comparison_->isVisible()}}, this, [this, revision, requested](const privileged::Result &r) {
        wmiReading_ = false;
        operations::notifyChanged();
        setBusy(false);
        if (const auto then = std::exchange(afterRead_, {})) QTimer::singleShot(0, this, then);
        if (revision != rowsRevision_) { wmiStale_ = true; return; }
        wmiReady_ = r.ok() && r.json.value("acpi").toBool();
        wmiStale_ = !wmiReady_;
        const QJsonObject vals = r.json.value("values").toObject();
        if (comparison_->isVisible()) {
            const auto ctgp = vals.value("ctgp").toObject().value("value");
            const auto current = r.json.value("envelope").toObject().value("gpu_current_w");
            comparison_->appendPlainText(tr("%1  %2  ·  Lenovo cTGP (WMAE): %3  ·  NVIDIA current power limit: %4")
                .arg(QDateTime::currentDateTime().toString(Qt::ISODate),
                     r.json.value("profile").toString(QStringLiteral("—")),
                     ctgp.isDouble() ? QString::number(ctgp.toInt()) + " W" : tr("unavailable"),
                     current.isDouble() ? QString::number(current.toDouble()) + " W" : tr("unavailable")));
        }
        tauSeconds_ = r.json.value("pl1_tau_s").toInt();
        showTau();
        {   // WMAE id check for the CPU limits: the fallback is only offered
            // once WMAE has been seen to report exactly what sysfs reports.
            QJsonObject cache = readRangeCache();
            bool changed = false;
            for (auto it = vals.begin(); it != vals.end(); ++it) {
                const QJsonObject o = it.value().toObject();
                if (!o.contains("wmae") || !o.value("present").toBool() || !o.contains("value")) continue;
                const QString attr = o.value("attr").toString();
                const bool match = o.value("wmae").toInt() == o.value("value").toInt();
                QJsonObject c = cache.value(attr).toObject();
                if (c.value("wmae_verified").toBool() != match) { c["wmae_verified"] = match; cache[attr] = c; changed = true; }
                if (!match) showStatus(QStringLiteral("⚠ %1: WMAE reads %2 but sysfs %3 — its WMI fallback stays off.")
                                           .arg(attr).arg(o.value("wmae").toInt()).arg(o.value("value").toInt()), 10000);
            }
            bool found = false;
            for (auto it = vals.begin(); it != vals.end() && !kwcnFirmware(); ++it) {
                const QJsonObject o = it.value().toObject();
                const QString attr = o.value("attr").toString();
                if (!openElsewhere(attr) || !o.value("via_acpi").toBool() || listedHere(attr, cache)) continue;
                QJsonObject c = cache.value(attr).toObject();
                c["wmi_listed"] = true;
                cache[attr] = c;
                found = true;
            }
            if (changed || found) writeRangeCache(cache);
            if (found) { refreshOnEntry(); return; }  // once per machine and BIOS: the rows are drawn now, and read again
        }
        for (Row &row : rows_) {
            if (!row.info.viaWmi()) continue;
            const QJsonObject o = vals.value(row.info.wmiKey).toObject();
            const auto value = o.value("value");
            const QString issue = o.value("baseline_issue").toString();
            QString note;
            if (wmiReady_ && (issue == QLatin1String("zero") || (value.isDouble() && value.toInt() == 0)))
                note = tr("Firmware returned 0. Rescan to check again.");
            else if (wmiReady_ && (issue == QLatin1String("unreadable") || issue == QLatin1String("invalid")))
                note = tr("Original limit unavailable. Rescan to check again.");
            const bool have = wmiReady_ && value.isDouble() && value.toInt() > 0;
            if (!have && note.isEmpty()) note = tr("Unavailable");
            const QString why = wmiReady_ ? o.value("error").toString() : r.reached ? tr("acpi_call not loaded") : r.error;
            const bool wasKnown = row.wmiKnown;
            row.wmiKnown = have;
            row.wmiWritable = have && o.value("writable").toBool(true);
            if (!have && wasKnown && touched(row)) entryWmiDrafts_[row.info.device + '/' + row.info.name] = row.spin->value();
            showUnknown(row, note, why.isEmpty() ? note : why);
            if (have) {
                const auto key = row.info.device + '/' + row.info.name;
                const int draft = entryWmiDrafts_.contains(key) ? entryWmiDrafts_.take(key)
                    : wasKnown && touched(row) ? row.spin->value() : 0;
                const int v = value.toInt();
                row.info.current = v;
                row.info.capturedAt = QDateTime::currentDateTime().toString(Qt::ISODate);
                // Range from the helper: the firmware's own list, or for cTGP the vBIOS
                // max power limit minus Dynamic Boost, cached while the dGPU sleeps.
                if (o.contains("min") && o.contains("max")) {
                    const int lo = std::max(1, o.value("min").toInt()), hi = std::max(lo, o.value("max").toInt());
                    row.info.wmiMin = lo; row.info.wmiMax = hi;
                    row.spin->setRange(lo, hi);
                    if (row.slider) row.slider->setRange(lo, hi);
                }
                row.info.wmiAllowed.clear();
                const auto allowed = o.value("allowed").toArray();
                for (const auto &a : allowed) row.info.wmiAllowed << a.toInt();
                int step = 0;  // the largest one that reaches every listed value
                for (const int a : std::as_const(row.info.wmiAllowed)) step = std::gcd(step, a - row.info.wmiAllowed.first());
                row.spin->setSingleStep(std::max({1, step, o.value("step").toInt()}));
                if (row.info.def <= 0) row.info.def = o.value("default").toInt();  // from the firmware's list; 0 = unknown
                const int show = draft >= row.spin->minimum() && draft <= row.spin->maximum() ? draft : v;
                if (row.spin->value() != show) row.spin->setValue(show);
            }
            row.spin->setEnabled(row.wmiWritable);
            if (row.slider) row.slider->setEnabled(row.wmiWritable);
            if (row.apply) row.apply->setEnabled(row.wmiWritable);
            refreshDefault(row, row.wmiWritable);
            row.spin->setToolTip(row.wmiWritable ? QString() : why);
            if (const int holds = o.value("cpu_holds").toInt(); have && holds > 0) {
                const QString conflict = tr("The CPU itself limits at %1 °C now: Optimizations (cpu.tcc_offset) or Intel Undervolt wrote the same register. "
                                            "The last write counts, so set the temperature limit in one place only.").arg(holds);
                row.spin->setToolTip(conflict);
                showStatus(conflict, 10000);
            }
        }
        refreshDrafts();
        if (!wmiReady_ && r.reached) showStatus("acpi_call not loaded — the three WMI-handled GPU attributes are read-only (modprobe acpi_call).", 8000);
        if (requested.isEmpty()) return;
        // The value the firmware holds now, against the one that was asked for.
        QStringList same, other;
        for (const Row &row : std::as_const(rows_)) {
            if (!requested.contains(row.info.wmiKey)) continue;
            const int want = requested.value(row.info.wmiKey).toInt();
            if (!row.wmiKnown) other << tr("%1: %2 requested, but the value could not be read back").arg(row.info.name).arg(want);
            else if (row.info.current != want) other << tr("%1: %2 requested, the firmware holds %3").arg(row.info.name).arg(want).arg(row.info.current);
            else same << tr("%1 = %2 (readback matches)").arg(row.info.name).arg(want);
        }
        showStatus((other + same).join(QStringLiteral(" · ")), other.isEmpty() ? 5000 : 10000);
    });
}

void FwattrTab::showTau() {
    if (!tauSlider_) return;
    const bool have = tauSeconds_ > 0;
    if (tauLine_) {  // a Lenovo page keeps the row, so both panels stay equal while the value is not read
        tauLine_->setVisible(have || wmaeAvailable());
        tauSpin_->setValue(tauSeconds_);
    } else {
        for (QWidget *w : {static_cast<QWidget *>(tauLabel_), static_cast<QWidget *>(tauSlider_),
                           static_cast<QWidget *>(tauSpin_), static_cast<QWidget *>(tauNote_)})
            w->setVisible(have);
    }
    if (!have) return;
    tauSlider_->setRange(std::min(20, tauSeconds_), std::max(160, tauSeconds_));
    tauSlider_->setValue(tauSeconds_);
    tauSpin_->setValue(tauSeconds_);
}

QMap<QString, int> FwattrTab::wmiValues() const {
    QMap<QString, int> out;
    if (!wmiReady_ || wmiStale_ || wmiReading_) return out;
    for (const Row &r : rows_) if (r.info.viaWmi() && r.wmiKnown && r.wmiWritable && r.info.current > 0) out.insert(r.info.name, r.info.current);
    return out;
}
