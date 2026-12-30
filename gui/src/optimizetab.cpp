#include "decisionmargins.h"
#include "operationevents.h"
#include "onscreen.h"
#include "glyphs.h"
#include "presetapprovals.h"
#include "presetstorage.h"
#include "trialbar.h"
#include "tuningnavigation.h"
#include "unlock.h"
#include <QUuid>
#include "consolelog.h"
#include "autotuneprogress.h"
#include "autotunehistory.h"
#include "tuningsemantic.h"
#include "draftidentity.h"
#include "calibrationcoverage.h"
#include "calibrationreportpage.h"
#include "calibrationmath.h"
#include "abverify.h"
#include "i18n.h"
#include "insights.h"
#include "optimizetab.h"
#include "dials.h"
#include "pageparts.h"
#include "tunerail.h"
#include "tablefit.h"
#include "wraprow.h"
#include "mangohud.h"
#include "calibrationdialog.h"
#include "calibrationjobstatus.h"
#include <QResizeEvent>
#include <QTabBar>
#include "abcoverage.h"
#include "profilediff.h"
#include "frametime.h"
#include "frametimepair.h"
#include "charts.h"
#include "tuningviewstate.h"
#include "workspacestate.h"
#include "tunejournal.h"
#include "tuneoutcome.h"
#include "tuneissues.h"
#include "privileged.h"
#include "inteltab.h"
#include "ryzentab.h"
#include "scenes.h"
#include "bootadvisor.h"
#include "lazywidget.h"
#include "sysinfo.h"
#include "theme.h"
#include "experimentalui.h"
#include "knobcatalog.h"
#include "optimizestudio.h"
#include "autotunereport.h"
#include "diagsources.h"
#include "effectadvice.h"
#include "workloadnote.h"
#include "integerunits.h"

#include <memory>
#include <utility>
#include <limits>
#include <cmath>
#include <QItemSelectionModel>
#include <QElapsedTimer>
#include <unistd.h>
#include <QApplication>
#include <QCoreApplication>
#include <QCheckBox>
#include <QCompleter>
#include <QStringListModel>
#include <QStandardItemModel>
#include <QToolButton>
#include <QToolTip>
#include <QHelpEvent>
#include <QClipboard>
#include <QAbstractItemView>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QDateTime>
#include <QProgressBar>
#include <QHeaderView>
#include <QTableWidget>
#include <QMap>
#include <QMenu>
#include <QAction>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPainter>
#include <QPaintEvent>
#include <QPolygonF>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QLockFile>
#include <QSignalBlocker>
#include <QScrollArea>
#include <QSet>
#include <QSpacerItem>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QSettings>
#include "int64spinbox.h"
#include <QStandardPaths>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QSplitter>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <climits>

static constexpr int POLL_MS = 4000, DESCRIBE_TIMEOUT_MS = 8000, PKEXEC_TIMEOUT_MS = 120000, AUTOTUNE_TIMEOUT_MS = 600000;
static constexpr qint64 MAX_PRESET_BYTES = 256 * 1024;
static const char *GROUPS[] = {"CPU", "Memory", "Scheduler", "Storage", "Network", "Devices", "Power", "Stability"};
static const QString GAMEMODE = QStringLiteral("/usr/bin/centurion-gamemode");
// centurion-calibrate is installed to bin/ (ebuild dobin, install-files.sh), not the helper dir.
// A fixed path: pkexec runs it as root, so it is never resolved through $PATH.
static const QString CALIBRATE = QStringLiteral("/usr/bin/centurion-calibrate");

// Fixed pkexec locations, like privileged.cpp: never resolved through $PATH.
static QString pkexecPath() {
    for (const char *c : {"/usr/bin/pkexec", "/bin/pkexec"})
        if (QFileInfo(QString::fromLatin1(c)).isFile()) return QString::fromLatin1(c);
    return {};
}
// centurion-gamemode PRE/WRAP apply these curve profiles (exact name) when enabled.
static const QString UNDERVOLT_PROFILE = QStringLiteral("GAMING");
static const QString NVCURVE_PROFILES = QStringLiteral("/etc/nvcurve/profiles");

static QString helperPath() { return privileged::helperPath(QStringLiteral("tune-helper")); }
/// Where centurion-gamemode keeps its records.
static QString gameStateDir() {
    const QString base = qEnvironmentVariable("XDG_STATE_HOME");  // GenericStateLocation needs Qt 6.7
    return (base.startsWith('/') ? base : QDir::homePath() + QStringLiteral("/.local/state")) + QStringLiteral("/centurion");
}
static bool optimizationHelperActive() {
    return privileged::resourceActive(QStringLiteral("tune-helper")) || privileged::resourceActive(QStringLiteral("tune-profile-helper"));
}
QString OptimizeTab::helperPathForDescribe() { return helperPath(); }

// Ops that can only put saved originals back or apply an *approved* preset by name go to tune-profile-helper;
// raw values, the boot preset, the preset store and driver options go to tune-helper (install.sh security level 3
// asks for the password there only).
static QString helperForOp(const QString &op) {
    static const QStringList profileOps{"snapshot", "apply_preset", "release", "prune", "restore", "restore_keys", "restore_defaults", "boost", "isolate_join", "tool", "tune_keep", "tune_revert"};
    // What root applies at every boot and the unlock PIN go through tune-admin-helper: the administrator password
    // every time (crates/centurion-helpers/src/bin/tune-helper.rs ADMIN_OPS). The preset store needs the unlocked window.
    static const QStringList adminOps{"set_boot", "calibrate_on_boot", "calibrate_now", "verify_now", "calibrate_stop", "wakeup_set", "set_wireless_pm_lock", "pin_set"};
    if (adminOps.contains(op)) return privileged::helperPath(QStringLiteral("tune-admin-helper"));
    return privileged::helperPath(profileOps.contains(op) ? QStringLiteral("tune-profile-helper") : QStringLiteral("tune-helper"));
}

// Root-owned copy of a preset that tune-profile-helper / centurion-gamemode apply by name.
static QString storeFile(const QString &name) {
#ifdef CENTURION_HOME_TEST
    // Test scenes use an isolated XDG config. Installed presets must not participate.
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/fixture-approved/" + name + ".json";
#else
    return QStringLiteral("/etc/centurion/presets/") + name + QStringLiteral(".json");
#endif
}
static bool storeHas(const QString &name) { return QFile::exists(storeFile(name)); }

// Radio on/off rows (rf.wlan / rf.bluetooth / rf.wwan; tune::user_switch in the helper). Their early-boot
// state is not a default (rfkill is restored later by systemd-rfkill / NetworkManager), so no fill puts them
// into a preset: they change only when the user checks the row.
static bool isRadioSwitch(const QString &key) { return key.startsWith(QLatin1String("rf.")); }

// ── built-in presets ────────────────────────────────────────────────────────
// Templates only: values a machine does not offer are skipped on load. Keep
// the names valid for centurion-gamemode (letters, digits, space, _ - .).

// `vendor`: "amd" / "intel" = only listed on that CPU vendor, nullptr = everywhere.
struct Builtin { const char *vendor, *name, *summary, *json; };
static const Builtin BUILTINS[] = {
    {"amd", "Gaming X3D",
     QT_TRANSLATE_NOOP("OptimizeTab", "Full lutris-game-tune set plus X3D placement: game on the V-Cache CCD, IRQs and kernel work on the other one."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance","cpu.epp_boost":"1",
        "cpu.governor_ccd0":"powersave","cpu.governor_ccd1":"powersave","cpu.epp_ccd0":"performance","cpu.epp_ccd1":"balance_power",
        "cpu.boost":"1","cpu.min_freq":"lowest_nonlinear","cpu.x3d_mode":"cache",
        "thp.enabled":"madvise","thp.shmem_enabled":"advise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,
        "mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,"mm.ksm_run":0,"vm.max_map_count":2147483642,
        "vm.swappiness":10,"vm.compaction_proactiveness":5,"vm.watermark_boost_factor":15000,
        "vm.watermark_scale_factor":50,"vm.min_free_kbytes":262144,"vm.zone_reclaim_mode":0,
        "vm.page_lock_unfairness":1,"vm.stat_interval":10,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,
        "kernel.sched_autogroup":1,"kernel.cfs_bandwidth_slice_us":3000,
        "sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"sched.migration_cost_ns":500000,"sched.nr_migrate":32,
        "wq.cpumask":"frequency","irq.affinity":"frequency",
        "blk.scheduler":"none","pci.aspm":"performance","pci.latency_timer":"tuned",
        "snd.hda_power_save":0,"snd.hda_power_save_controller":"0","usb.autosuspend":-1,"gpu.amdgpu_dpm":"low"},
      "run":{"nice":-5,"autogroup":true,"affinity":"cache"}})"},
    {"amd", "Competitive",
     QT_TRANSLATE_NOOP("OptimizeTab", "Gaming X3D taken to the limit: frequency CCD parked (in game mode emptied, not taken offline), deep C-states off. Maximum determinism, most heat."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance","cpu.epp_boost":"1","cpu.boost":"1",
        "cpu.governor_ccd0":"powersave","cpu.governor_ccd1":"powersave","cpu.epp_ccd0":"performance","cpu.epp_ccd1":"balance_power",
        "cpu.min_freq":"lowest_nonlinear","cpu.x3d_mode":"cache","cpu.cstate_max":"1",
        "thp.enabled":"madvise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,"mm.lru_gen_min_ttl":1000,
        "mm.ksm_run":0,"vm.max_map_count":2147483642,"vm.swappiness":10,"vm.stat_interval":10,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,"kernel.timer_migration":0,
        "sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"blk.scheduler":"none","pci.aspm":"performance","snd.hda_power_save":0,"usb.autosuspend":-1,
        "gpu.amdgpu_dpm":"low","cpu.ccd_park":"frequency"},
      "run":{"nice":-10,"autogroup":true,"affinity":"cache"}})"},
    {"amd", "Low latency desktop",
     QT_TRANSLATE_NOOP("OptimizeTab", "Everyday responsiveness without the power cost: efficient floor clock, full preemption, no compaction stalls."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance",
        "cpu.min_freq":"lowest_nonlinear","thp.enabled":"madvise","thp.defrag":"defer+madvise",
        "mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,"vm.max_map_count":2147483642,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"sched.preempt":"full","snd.hda_power_save":0},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"amd", "Compile throughput",
     QT_TRANSLATE_NOOP("OptimizeTab", "Long parallel builds (emerge, kernel): frequency CCD preferred, throughput preemption, bigger slices."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance","cpu.epp_boost":"1","cpu.boost":"1",
        "cpu.x3d_mode":"frequency","cpu.smt":"on","cpu.ccd_park":"none","cpu.cstate_max":"all",
        "thp.enabled":"always","thp.defrag":"madvise","vm.swappiness":60,
        "sched.preempt":"lazy","sched.base_slice_ns":3000000,"sched.min_base_slice_ns":3000000,"sched.migration_cost_ns":500000,
        "wq.cpumask":"all","irq.affinity":"all","blk.scheduler":"mq-deadline"},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"amd", "CO validation",
     QT_TRANSLATE_NOOP("OptimizeTab", "For proving Curve Optimizer offsets: boost on, every idle state on (idle-to-boost transitions are where CO fails), MCE polled every 10 s."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance","cpu.boost":"1",
        "cpu.min_freq":"cpuinfo_min","cpu.cstate_max":"all","cpu.smt":"on","cpu.ccd_park":"none",
        "kernel.watchdog":1,"mce.check_interval":10},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"amd", "Quiet battery",
     QT_TRANSLATE_NOOP("OptimizeTab", "Unplugged: power EPP, no turbo, lowest floor clock, aggressive device power saving."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"power","cpu.boost":"0",
        "cpu.min_freq":"cpuinfo_min","cpu.cstate_max":"all","pci.aspm":"powersupersave",
        "snd.hda_power_save":1,"snd.hda_power_save_controller":"1","usb.autosuspend":2,
        "kernel.watchdog":1,"gpu.amdgpu_dpm":"auto","vm.stat_interval":10,
        "net.wol":"0","gpu.amdgpu_abm":3,
        "pm.ahci_runtime_timeout":15000,"pm.ahci_disk_runtime":"auto","pm.ahci_port_runtime":"auto","disk.apm_0":128,"disk.apm_1":128},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    // ── Intel (hybrid P/E-core) ──────────────────────────────────────────────
    {"intel", "Intel gaming hybrid",
     QT_TRANSLATE_NOOP("OptimizeTab", "lutris-game-tune set for a hybrid Intel CPU: P-cores on performance EPP, E-cores on balance_power, kernel work and IRQs steered to the E-cores."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance",
        "cpu.epp_pcore":"performance","cpu.epp_ecore":"balance_power","cpu.boost":"1","cpu.hwp_dynamic_boost":"1",
        "thp.enabled":"madvise","thp.shmem_enabled":"advise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,
        "mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,"mm.ksm_run":0,"vm.max_map_count":2147483642,
        "vm.swappiness":10,"vm.compaction_proactiveness":5,"vm.watermark_boost_factor":15000,
        "vm.watermark_scale_factor":50,"vm.min_free_kbytes":262144,"vm.zone_reclaim_mode":0,
        "vm.page_lock_unfairness":1,"vm.stat_interval":10,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,
        "kernel.sched_autogroup":1,"kernel.cfs_bandwidth_slice_us":3000,
        "sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"sched.migration_cost_ns":500000,"sched.nr_migrate":32,
        "wq.cpumask":"ecore","irq.affinity":"ecore",
        "blk.scheduler":"none","pci.aspm":"performance","pci.latency_timer":"tuned",
        "snd.hda_power_save":0,"snd.hda_power_save_controller":"0","usb.autosuspend":-1,
        "gpu.intel_slpc_profile":"power_saving"},
      "run":{"nice":-5,"autogroup":true,"affinity":"none"}})"},
    {"intel", "Intel competitive",
     QT_TRANSLATE_NOOP("OptimizeTab", "Intel gaming hybrid taken further: game pinned to the P-cores, every core on performance EPP, deep C-states off. Most deterministic, most heat."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance",
        "cpu.epp_pcore":"performance","cpu.epp_ecore":"balance_performance","cpu.boost":"1","cpu.hwp_dynamic_boost":"1",
        "cpu.cstate_max":"1","thp.enabled":"madvise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,
        "mm.lru_gen_min_ttl":1000,"mm.ksm_run":0,"vm.max_map_count":2147483642,"vm.swappiness":10,"vm.stat_interval":10,
        "vm.page_cluster":0,"kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,
        "kernel.timer_migration":0,"sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"wq.cpumask":"ecore","irq.affinity":"ecore","blk.scheduler":"none","pci.aspm":"performance",
        "snd.hda_power_save":0,"usb.autosuspend":-1,"gpu.intel_slpc_profile":"power_saving"},
      "run":{"nice":-10,"autogroup":true,"affinity":"pcore"}})"},
    {"intel", "Intel low latency desktop",
     QT_TRANSLATE_NOOP("OptimizeTab", "Everyday responsiveness on Intel: balance_performance EPP, HWP dynamic boost, full preemption, no compaction stalls."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance","cpu.hwp_dynamic_boost":"1",
        "thp.enabled":"madvise","thp.defrag":"defer+madvise","mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,
        "vm.max_map_count":2147483642,"vm.page_cluster":0,"kernel.split_lock_mitigate":0,"sched.preempt":"full",
        "snd.hda_power_save":0},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"intel", "Intel compile throughput",
     QT_TRANSLATE_NOOP("OptimizeTab", "Long parallel builds: every P- and E-core busy, balance_performance EPP, throughput preemption, bigger slices."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance",
        "cpu.epp_pcore":"balance_performance","cpu.epp_ecore":"balance_performance","cpu.boost":"1",
        "cpu.ccd_park":"none","cpu.cstate_max":"all","thp.enabled":"always","thp.defrag":"madvise","vm.swappiness":60,
        "sched.preempt":"lazy","sched.base_slice_ns":3000000,"sched.min_base_slice_ns":3000000,"sched.migration_cost_ns":500000,
        "wq.cpumask":"all","irq.affinity":"all","blk.scheduler":"mq-deadline"},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"intel", "Intel quiet battery",
     QT_TRANSLATE_NOOP("OptimizeTab", "Unplugged: power EPP, no turbo, E-cores capped by EPP, iGPU power saving, aggressive device power saving."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"power","cpu.epp_pcore":"balance_power",
        "cpu.epp_ecore":"power","cpu.boost":"0","cpu.hwp_dynamic_boost":"0","cpu.min_freq":"cpuinfo_min",
        "cpu.cstate_max":"all","pci.aspm":"powersupersave","snd.hda_power_save":1,"snd.hda_power_save_controller":"1",
        "usb.autosuspend":2,"kernel.watchdog":1,"gpu.intel_slpc_profile":"power_saving",
        "vm.stat_interval":10,"net.wol":"0",
        "pm.ahci_runtime_timeout":15000,"pm.ahci_disk_runtime":"auto","pm.ahci_port_runtime":"auto","disk.apm_0":128,"disk.apm_1":128},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
};

static bool builtinForThisCpu(const Builtin &b) {
    if (!b.vendor) return true;
    const QLatin1String v(b.vendor);
    return (v == QLatin1String("amd") && sysinfo::isAmd()) || (v == QLatin1String("intel") && sysinfo::isIntel());
}

static const Builtin *builtin(const QString &name) {
    for (const Builtin &b : BUILTINS) if (builtinForThisCpu(b) && name == QLatin1String(b.name)) return &b;
    return nullptr;
}

static QJsonObject builtinObject(const Builtin &b) {
    QJsonObject o = QJsonDocument::fromJson(QByteArray(b.json)).object();
    o["summary"] = QString::fromUtf8(b.summary);
    return o;
}

QJsonObject OptimizeTab::builtinValues(const QString &name) {
    const Builtin *b = builtin(name);
    return b ? builtinObject(*b).value(QStringLiteral("values")).toObject() : QJsonObject();
}

bool OptimizeTab::isBuiltin(const QString &name) { return builtin(name) && !QFile::exists(presetsDir() + QLatin1Char('/') + name + QStringLiteral(".json")); }

/// Same rule as centurion-gamemode's valid_name().
bool OptimizeTab::validPresetName(const QString &n) {
    static const QRegularExpression re(QStringLiteral(R"(^[\p{L}\p{N}][\p{L}\p{N} _.\-]{0,63}\z)"));
    return re.match(n).hasMatch() && !n.contains(QStringLiteral("..")) && n.toUtf8().size() <= 64;
}

static QJsonObject readJsonFile(const QString &path) {
    QFile f(path);
    if (f.size() > MAX_PRESET_BYTES || !f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

static bool writeJsonFile(const QString &path, const QJsonObject &o, QString *err) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) { if (err) *err = f.errorString(); return false; }
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    if (!f.commit()) { if (err) *err = f.errorString(); return false; }
    return true;
}

QString OptimizeTab::presetsDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
           QStringLiteral("/centurion/tune-presets");
}
QString OptimizeTab::configFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
           QStringLiteral("/centurion/tune.json");
}
// Read the same root-owned record the apply helper uses. Older records
// contain only the validated values; newer ones also record the submitted
// values when validation adjusted them.
bool OptimizeTab::storeFresh(const QString &name, const QJsonObject &preset, QByteArray *storeBytes) {
    const auto values = preset.value("values").toObject();
    if (!validPresetName(name) || values.isEmpty()) return false;
    const QString path = storeFile(name);
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.ownerId() != 0
        || (info.permissions() & (QFileDevice::WriteGroup | QFileDevice::WriteOther))) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > MAX_PRESET_BYTES) return false;
    const QByteArray bytes = file.read(MAX_PRESET_BYTES + 1);
    if (storeBytes) *storeBytes = bytes;
    // This version approves the copy's values differently (presetapprovals): it needs a new approval.
    if (presetapprovals::stale(name, bytes)) return false;
    const auto record = QJsonDocument::fromJson(bytes).object();
    const auto approved = record.value(QStringLiteral("values"));
    if (!approved.isObject()) return false;
    const auto storedTargets = record.value("storage_targets").toObject();
    const auto localTargets = preset.value("storage_targets").toObject();
    for (const QString &key : approved.toObject().keys()) {
        if (storedTargets.value(key).toString() != localTargets.value(key).toString()) return false;
    }
    const auto submitted = record.value(QStringLiteral("submitted_values_json"));
    if (submitted.isUndefined()) return approved.toObject() == values;
    return submitted.isString() && QJsonDocument::fromJson(submitted.toString().toUtf8()).object() == values;
}

QString OptimizeTab::gamePreset() const {
    const QString n = readJsonFile(configFile()).value("game_preset").toString();
    return validPresetName(n) ? n : QString();
}

// ── UI ──────────────────────────────────────────────────────────────────────

static QGroupBox *box(const QString &title, const char *objName) {
    auto *b = new QGroupBox(title);
    b->setObjectName(QString::fromLatin1(objName));
    return b;
}

static QLabel *muted(const QString &t) {
    auto *l = new QLabel(t);
    l->setProperty("role", "muted");
    l->setWordWrap(true);
    return l;
}


// The two action groups retain their order when the available row becomes narrow.
class AdaptiveActionRows final : public QWidget {
public:
    AdaptiveActionRows() : first(new QHBoxLayout), second(new QHBoxLayout),
        groups(new QBoxLayout(QBoxLayout::LeftToRight, this)) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        groups->setContentsMargins(0, 0, 0, 0);
        groups->setSpacing(theme::GAP_S);
        first->setSpacing(theme::GAP_XS);
        second->setSpacing(theme::GAP_XS);
        groups->addLayout(first, 1);
        groups->addLayout(second);
    }
    QHBoxLayout *first;
    QHBoxLayout *second;
protected:
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        const int natural = first->sizeHint().width() + second->sizeHint().width() + groups->spacing();
        groups->setDirection(event->size().width() < natural ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    }
private:
    QBoxLayout *groups;
};

OptimizeTab::OptimizeTab(QWidget *parent) : QWidget(parent) {
    // Before anything (a login scene) applies a preset by name.
    radioRepaired_ = repairRadioFill();
    buildUi();
    reloadPresets();
    poll_ = new QTimer(this);
    poll_->setInterval(POLL_MS);
    connect(poll_, &QTimer::timeout, this, [this] { if (!pause_->skip()) refresh(true); });
    // The timer also serves the settings shown on other pages: only the window counts here, not this page.
    pause_ = new onscreen::PollPause(this, [this] { poll_->stop(); }, [this] { if (settingsShown()) { refresh(true); poll_->start(); } });
    refresh();
}

OptimizeTab::~OptimizeTab() {
    // QProcess can emit finished while QWidget deletes its children, after our
    // row and status maps are gone. Stop UI callbacks before member destruction.
    for (auto *process : findChildren<QProcess *>(Qt::FindDirectChildrenOnly))
        process->disconnect(this);
    // A number box that has the focus reports the end of editing while it goes, too.
    for (auto *box : findChildren<Int64SpinBox *>()) box->disconnect(this);
}

void OptimizeTab::buildUi() {
    const bool studio = theme::experimentalEnabled();
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(studio ? theme::GAP_S : 6);

    // State banner: is anything changed right now, by whom, and the way back.
    auto *bannerFrame = new QFrame;
    bannerFrame->setObjectName("tuneBanner");
    auto *bl = new QHBoxLayout(bannerFrame);
    bl->setContentsMargins(10, 6, 8, 6);
    auto *btext = new QVBoxLayout;
    btext->setSpacing(0);
    banner_ = new QLabel;
    banner_->setStyleSheet("font-weight: 600; background: transparent;");
    bannerDetail_ = muted({});
    btext->addWidget(banner_);
    btext->addWidget(bannerDetail_);
    bl->addLayout(btext, 1);
    defaultsBtn_ = new QPushButton(QCoreApplication::translate("OptimizeTab", "↺ Return to boot-guard defaults"));
    defaultsBtn_->setToolTip(QCoreApplication::translate("OptimizeTab", "Pause Scenes and write every setting back to the value centurion-boot-guard captured at the start of this boot —\n"
                             "a clean baseline for calibration, even if TLP or a scene changed things since."));
    connect(defaultsBtn_, &QPushButton::clicked, this, &OptimizeTab::returnToBootDefaults);
    bl->addWidget(defaultsBtn_);
    restoreBtn_ = new QPushButton(QCoreApplication::translate("OptimizeTab", "Restore originals"));
    restoreBtn_->setObjectName("btnDanger");
    restoreBtn_->setToolTip(QCoreApplication::translate("OptimizeTab", "Write every saved original value back (hot-plugged CPUs first)."));
    connect(restoreBtn_, &QPushButton::clicked, this, [this] { restoreAll(true); });
    bl->addWidget(restoreBtn_);
    if (!studio) root->addWidget(bannerFrame);
    conflictBanner_ = muted({});
    conflictBanner_->setObjectName("optimizationConflicts");
    conflictBanner_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    conflictBanner_->hide();
    auto *conflictRow = new QHBoxLayout;
    conflictRow->addWidget(conflictBanner_, 1);
    auto *sourceInspector = new QPushButton(tr("Sources & Conflicts…").replace(QLatin1Char('&'), QStringLiteral("&&")));
    connect(sourceInspector, &QPushButton::clicked, this, &OptimizeTab::sourceWorkspace);
    if (!studio) { conflictRow->addWidget(sourceInspector); root->addLayout(conflictRow); }

    // Drift banner: hidden until DriftWatch finds a setting changed behind Centurion's back.
    driftBar_ = new QFrame;
    driftBar_->setObjectName("driftBar");
    theme::setLiveSheet(driftBar_, [] { return theme::banner(theme::WARN, QStringLiteral("#driftBar")); });
    auto *dl = new QHBoxLayout(driftBar_);
    dl->setContentsMargins(10, 4, 8, 4);
    driftText_ = new QLabel;
    driftText_->setWordWrap(true);
    driftText_->setTextFormat(Qt::RichText);
    dl->addWidget(driftText_, 1);
    auto *dRe = new QPushButton(QCoreApplication::translate("OptimizeTab", "Re-apply"));
    dRe->setToolTip(QCoreApplication::translate("OptimizeTab", "Apply the active scene again (or the preset, without a scene)."));
    connect(dRe, &QPushButton::clicked, this, [this] { if (driftReapply_) driftReapply_(); driftBar_->hide(); });
    auto *dHide = new QPushButton(QCoreApplication::translate("OptimizeTab", "Dismiss"));
    dHide->setObjectName("btnMini");
    connect(dHide, &QPushButton::clicked, driftBar_, &QWidget::hide);
    dl->addWidget(dRe);
    dl->addWidget(dHide);
    driftBar_->hide();
    if (!studio) root->addWidget(driftBar_);

    // Master switch: outranks every scene, preset and autotune result.
    wirelessLock_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Forcefully disable Wi-Fi and Bluetooth power management"));
    wirelessLock_->setToolTip(QCoreApplication::translate("OptimizeTab", 
        "Master switch. While it is on, Wi-Fi power save, runtime power management of the Wi-Fi and Bluetooth devices and\n"
        "Bluetooth USB autosuspend are kept off — scenes, presets, game mode and autotune cannot turn them back on.\n"
        "With NetworkManager installed a drop-in is also written so it does not re-enable Wi-Fi power save on reconnect.\n\n"
        "Recommended if you have any wireless trouble: random Wi-Fi disconnects, an adapter that stops responding until the\n"
        "module is reloaded or the machine is rebooted, Bluetooth devices dropping out, or ping spikes on an idle link.\n"
        "Power management of Wi-Fi and Bluetooth chips (802.11 power save, PCIe ASPM, runtime PM, USB autosuspend) has been\n"
        "unreliable on Linux for many years, and several drivers and firmwares (notably some MediaTek adapters) misbehave when\n"
        "the radio or its link is put to sleep. The price is a little more idle power."));
    if (!studio) root->addWidget(wirelessLock_);
    connect(wirelessLock_, &QCheckBox::toggled, this, [this](bool on) {
        auto revert = [this, on] { const QSignalBlocker b(wirelessLock_); wirelessLock_->setChecked(!on); };
        if (busy_) { revert(); return; }
        // Deliberately not runOp(): its setBusy() greys out and re-enables the whole group tree and its
        // epilogue refills the preset combo — that was the full-tab repaint. The switch changes none of
        // that state, so only the checkbox itself is locked while the helper runs; the poll refresh
        // afterwards updates the affected rows in place.
        const QString what = tr("Wi-Fi / Bluetooth power management lock");
        wirelessLock_->setEnabled(false);
        showStatus(what + QStringLiteral("…"), theme::MUTED, 0);
        privileged::runUntilExit(helperForOp(QStringLiteral("set_wireless_pm_lock")), QJsonObject{{"op", "set_wireless_pm_lock"}, {"on", on}}, this,
                        [this, what, revert](const privileged::Result &r) {
            wirelessLock_->setEnabled(true);
            if (!r.reached) {
                revert();
                showStatus(tr("%1 failed.").arg(what), theme::DANGER);
                QMessageBox::critical(this, what, r.error);
            } else if (!r.ok()) {
                revert();
                showStatus(tr("%1 failed.").arg(what), theme::DANGER);
                QMessageBox::critical(this, what, r.message().isEmpty() ? tr("unknown error") : r.message());
            } else {
                showStatus(tr("%1 updated.").arg(what), theme::OK, 4000);
            }
            refresh();
        }, PKEXEC_TIMEOUT_MS, [this] { showStatus(tr("Optimization helper timed out; waiting for its process to exit."), theme::WARN, 0); });
    });

    // Presets
    auto *pbox = box(tr("Preset"), "box_purple");
    auto *pl = new QGridLayout(pbox);
    pl->setHorizontalSpacing(6);
    presetCombo_ = new QComboBox;
    presetCombo_->setToolTip(tr("✓ Saved preset · Approval covers the stored values. System availability is checked when applied."));
    presetCombo_->setMinimumWidth(160);
    auto *bLoad = new QPushButton(QCoreApplication::translate("OptimizeTab", "Load")), *bSave = new QPushButton(QCoreApplication::translate("OptimizeTab", "Save as…")), *bDel = new QPushButton(QCoreApplication::translate("OptimizeTab", "Delete"));
    bDel->setObjectName("btnDanger");
    gameBtn_ = new QPushButton;
    bootBtn_ = new QPushButton(QCoreApplication::translate("OptimizeTab", "⏻ Apply at boot"));
    bootBtn_->setToolTip(QCoreApplication::translate("OptimizeTab", "Store the checked rows as the boot preset (root-owned\n"
                         "/etc/centurion/tune-boot.json, applied by the centurion-tune OpenRC service)."));
    bootClear_ = new QPushButton(QCoreApplication::translate("OptimizeTab", "Clear boot"));
    connect(bLoad, &QPushButton::clicked, this, &OptimizeTab::loadSelected);
    presetLoad_ = bLoad;
    presetSave_ = bSave;
    presetDelete_ = bDel;
    connect(bSave, &QPushButton::clicked, this, &OptimizeTab::saveAs);
    connect(bDel, &QPushButton::clicked, this, &OptimizeTab::deleteSelected);
    connect(gameBtn_, &QPushButton::clicked, this, &OptimizeTab::useForGames);
    connect(bootBtn_, &QPushButton::clicked, this, [this] { setBoot(); });
    connect(bootClear_, &QPushButton::clicked, this, &OptimizeTab::clearBoot);
    QLabel *summary = muted({});
    connect(presetCombo_, &QComboBox::currentIndexChanged, this, [this, summary] {
        const QString n = presetCombo_->currentData().toString();
        const bool isGamePreset = !n.isEmpty() && n == gamePreset();
        gameBtn_->setText(isGamePreset ? tr("★ Clear game preset") : tr("★ Use for games"));
        gameBtn_->setToolTip(isGamePreset ? tr("Clear the default game preset selection.")
            : tr("Make the selected preset the default of centurion-gamemode (Lutris / Steam hooks).\n"
                 "A built-in preset is copied to your preset folder first."));
        const bool user = QFile::exists(presetsDir() + '/' + n + ".json");
        const Builtin *b = user ? nullptr : builtin(n);
        const QString s = b ? tr(b->summary) : presetObject(n).value("summary").toString();
        summary->setText(s.isEmpty() ? (user ? tr("Your preset.") : QString()) : s);
    });
    pl->addWidget(presetCombo_, 0, 0);
    pl->addWidget(bLoad, 0, 1);
    auto *applySaved = new QPushButton(tr("Apply preset"));
    presetApply_ = applySaved;
    connect(presetCombo_, &QComboBox::currentIndexChanged, this, &OptimizeTab::refreshPresetApplyLock);
    connect(applySaved, &QPushButton::clicked, this, [this] {
        if (busy_) return;
        const QString name = presetCombo_->currentData().toString();
        const auto preset = presetObject(name);
        if (preset.value("values").toObject().isEmpty()) return;
        if (storeFresh(name, preset)) applyNamedPreset(name);
        else if (unlock::Manager::instance().unlocked()
                 && QMessageBox::question(this, tr("Approve preset"),
                     tr("Approve and apply the saved values of '%1'?").arg(name)) == QMessageBox::Yes
                 && unlock::Manager::instance().unlocked())
            approvePreset(name, preset, [this, name] { applyNamedPreset(name); });
    });
    applySaved->setToolTip(tr("Apply the selected preset's approved values. Works while the window is locked; "
                              "a preset that was never approved asks for approval first."));
    pl->addWidget(applySaved, 1, 4);
    pl->addWidget(bSave, 0, 2);
    pl->addWidget(bDel, 0, 3);
    pl->addItem(new QSpacerItem(0, 0, QSizePolicy::Expanding), 0, 4);
    pl->setColumnStretch(4, 1);
    pl->addWidget(gameBtn_, 0, 5);
    pl->addWidget(bootBtn_, 0, 6);
    pl->addWidget(bootClear_, 0, 7);
    pl->addWidget(summary, 1, 0, 1, 4);
    bootLabel_ = muted({});
    bootLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    pl->addWidget(bootLabel_, 1, 5, 1, 3);
    presetApprovalCheck_ = new QPushButton(tr("Recheck preset approvals"));
    presetApprovalCheck_->setObjectName(QStringLiteral("presetApprovalCheck"));
    connect(presetApprovalCheck_, &QPushButton::clicked, this, &OptimizeTab::presetApprovalCheckRequested);
    pl->addWidget(presetApprovalCheck_, 2, 0, 1, 2, Qt::AlignLeft);
    presetApprovalList_ = new QPushButton(tr("Waiting for approval…"));
    presetApprovalList_->setObjectName(QStringLiteral("presetApprovalListButton"));
    presetApprovalList_->setToolTip(tr("Every preset, startup copy and scene step that has not been approved yet, and how to approve it."));
    connect(presetApprovalList_, &QPushButton::clicked, this, &OptimizeTab::waitingApprovalsRequested);
    pl->addWidget(presetApprovalList_, 2, 2, 1, 6, Qt::AlignLeft);

    // Autotune: pick a base, the helper profiles the hardware and fills the rows.
    auto *autoRow = pageparts::wrapRow();
    autoRow->setSpacing(6);
    auto *autoLbl = new QLabel(QCoreApplication::translate("OptimizeTab", "Autotune for"));
    autoGoal_ = new QComboBox;
    autoGoal_->addItem(QCoreApplication::translate("OptimizeTab", "Power saving"), QStringLiteral("powersave"));
    autoGoal_->addItem(QCoreApplication::translate("OptimizeTab", "Gaming (latency + throughput)"), QStringLiteral("gaming"));
    autoGoal_->addItem(QCoreApplication::translate("OptimizeTab", "Bare throughput"), QStringLiteral("throughput"));
    autoGoal_->addItem(QCoreApplication::translate("OptimizeTab", "Optimal desktop"), QStringLiteral("desktop"));
    autoGoal_->setCurrentIndex(3);
    autoGoal_->setToolTip(QCoreApplication::translate("OptimizeTab", "Power saving: battery life and low heat first.\n"
                                         "Gaming: frame-time consistency and input latency, then throughput.\n"
                                         "Bare throughput: most work per second for builds, encodes, compute.\n"
                                         "Optimal desktop: responsive everyday use at sensible power."));
    autoBtn_ = new QPushButton(QCoreApplication::translate("OptimizeTab", "⚙ Autotune"));
    autoBtn_->setToolTip(QCoreApplication::translate("OptimizeTab", "Profile this machine (CPU topology, V-Cache/hybrid, cpufreq driver, C-state latencies, RAM, swap,\n"
                                        "storage, battery, GPUs, kernel) and check every row with the value the chosen base calls for.\n"
                                        "Nothing is written until you press Apply checked; Save turns it into a preset."));
    connect(autoBtn_, &QPushButton::clicked, this, [this] { runAutotune(); });
    autoMode_ = new QComboBox;
    autoMode_->addItem(QCoreApplication::translate("OptimizeTab", "Fast"), QStringLiteral("fast"));
    autoMode_->addItem(QCoreApplication::translate("OptimizeTab", "Balanced"), QStringLiteral("balanced"));
    autoMode_->addItem(QCoreApplication::translate("OptimizeTab", "Deep"), QStringLiteral("deep"));
    autoMode_->setToolTip(QCoreApplication::translate("OptimizeTab", "Fast: main decision only. Balanced: main decision and 3 trade-offs. "
                                         "Deep: also explores +/-30% objective-weight sensitivity. "
                                         "No option applies settings automatically."));
    autoExploreBtn_ = new QPushButton(QCoreApplication::translate("OptimizeTab", "Explore…"));
    autoExploreBtn_->setEnabled(false);
    autoExploreBtn_->setToolTip(QCoreApplication::translate("OptimizeTab", "Run trade-off comparisons on demand after the fast decision."));
    // Trade-offs for the result on screen: the same request as Balanced, but the table and the user's
    // edits to it stay as they are and the mode choice is not changed (it was switched to Balanced and
    // the whole preset was loaded again, dropping every check the user had changed).
    connect(autoExploreBtn_, &QPushButton::clicked, this, [this] { runAutotune(true); });
    connect(autoMode_, &QComboBox::currentIndexChanged, this, [this] { autoExploreBtn_->setEnabled(false); });
    auto *weightsBtn = new QPushButton(QCoreApplication::translate("OptimizeTab", "Weights and thresholds…"));
    weightsBtn->setToolTip(QCoreApplication::translate("OptimizeTab", "How much this base values latency, throughput, power, memory footprint, stability\n"
                                          "and how much the calibrated storage benchmarks count.\n"
                                          "Autotune writes a setting only when its expected gain under these weights beats leaving it alone;\n"
                                          "hard safety limits cannot be bought with weights."));
    connect(weightsBtn, &QPushButton::clicked, this, &OptimizeTab::editAutotuneWeights);
    autoCtx_ = new QComboBox;
    autoCtx_->setToolTip(QCoreApplication::translate("OptimizeTab", "The power profile the preset will run under. A knob's measured effect depends on it (EPP and boost\n"
                                        "act differently under a 45 W and a 130 W limit): autotune reads the calibration measured under\n"
                                        "that profile. \"Live profile\" = whatever is active now; a scene = the profile that scene sets."));
    fillAutotuneContexts();
    auto *calBtn = new QPushButton(tr("Calibration…"));
    auto *calMenu = new QMenu(calBtn);
    calNowAction_ = calMenu->addAction(tr("Calibrate now…"), this, [this] { openCalibration(false); });
    verifyNowAction_ = calMenu->addAction(tr("Verify saved preset…"), this, &OptimizeTab::verifyPresetNow);
    calMenu->addAction(tr("Verification results…"), this, &OptimizeTab::showVerificationHistory);
    calStopAction_ = calMenu->addAction(tr("Stop active calibration / verification…"), this, &OptimizeTab::stopCalibrationNow);
    calStopAction_->setEnabled(false);
    calMenu->addSeparator();
    calMenu->addAction(tr("Calibrate at next boot…"), this, [this] { openCalibration(true); });
    calBtn->setMenu(calMenu);
    calBtn->setToolTip(tr("Start independent calibration or verification, view results, stop safely, or schedule calibration for the next boot."));
    auto *fieldBtn = new QPushButton(QCoreApplication::translate("OptimizeTab", "Import game CSV…"));
    fieldBtn->setToolTip(QCoreApplication::translate("OptimizeTab", "Import FLM or MangoHud frame-time logs from your own recorded game sessions. "
        "This does not modify hardware settings; matching A/B game sessions are needed before they affect the model."));
    connect(fieldBtn, &QPushButton::clicked, this, &OptimizeTab::importFieldData);
    calLabel_ = muted({});
    calLabel_->setTextFormat(Qt::PlainText);
    autoRow->addWidget(autoLbl);
    autoRow->addWidget(autoGoal_);
    autoRow->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "for")));
    autoRow->addWidget(autoCtx_);
    autoRow->addWidget(autoMode_);
    autoRow->addWidget(autoBtn_);
    autoRow->addWidget(autoExploreBtn_);
    autoRow->addWidget(weightsBtn);
    autoRow->addWidget(fieldBtn);
    autoRow->addWidget(calBtn);
    auto *calData = new QPushButton(tr("Calibration Data…"));
    const auto viewCalibration = [this](const QString &path, bool live) {
        QFile f(path);
        if(!QFileInfo(path).isFile() || !f.open(QIODevice::ReadOnly) || f.size() > (8LL<<20)) { QMessageBox::warning(this,tr("Calibration Data"),tr("Signature unavailable or exceeds the 8 MiB limit.")); return; }
        const auto bytes=f.read((8LL<<20)+1);
        const auto doc=QJsonDocument::fromJson(bytes);
        if(bytes.size()>(8LL<<20) || f.error()!=QFileDevice::NoError || !doc.isObject()) { QMessageBox::warning(this,tr("Calibration Data"),tr("Invalid signature.")); return; }
        const auto sig=doc.object();
        if(!calibrationcoverage::supportedSignature(sig)) { QMessageBox::warning(this,tr("Calibration Data"),tr("Unsupported signature format.")); return; }
        if(sig.value("rows").toArray().size()>20000) { QMessageBox::warning(this,tr("Calibration Data"),tr("Signature exceeds the viewer limit of 20,000 rows.")); return; }
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("calibrationData")); dlg.setWindowTitle(tr("Calibration Data")); dlg.resize(970,600);
        auto *layout=new QVBoxLayout(&dlg);
        auto *hint=new QLabel(tr("Historical records only. This viewer does not establish current model validity or modify calibration data. File timestamp: %1").arg(QFileInfo(f).lastModified().toString(Qt::ISODate))); hint->setWordWrap(true); layout->addWidget(hint);
        auto *origin = new QLabel(live ? tr("Live signature snapshot (read-only)") : tr("External signature snapshot (not installed)"));
        layout->addWidget(origin);
        auto *tabs=new QTabWidget; layout->addWidget(tabs,1);
        auto *summary=new QPlainTextEdit; summary->setReadOnly(true);
        QJsonObject meta; for(const char *key:{"version","fingerprint","on_battery","strategies","contexts"}) meta.insert(QLatin1String(key),sig.value(QLatin1String(key)));
        summary->setPlainText(profilediff::display(meta)); tabs->addTab(summary,tr("Metadata & Contexts"));
        auto *table=new QTableWidget; table->setColumnCount(5); table->setHorizontalHeaderLabels({tr("Session"),tr("Phase ID"),tr("Kernel"),tr("Power source"),tr("Records")}); table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        QMap<QString,int> counts; QMap<QString,QStringList> fields;
        for(const auto &v:sig.value("rows").toArray()) { const auto r=v.toObject(); const QStringList cells{profilediff::display(r.value("s")),profilediff::display(r.value("ph")),r.value("k").toString(),r.value("ps").toString()}; const auto key=QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(cells)).toJson(QJsonDocument::Compact)); ++counts[key]; fields[key]=cells; }
        for(auto it=counts.cbegin();it!=counts.cend();++it) { int row=table->rowCount(); table->insertRow(row); const auto cells=fields.value(it.key()); for(int c=0;c<4;++c)table->setItem(row,c,new QTableWidgetItem(cells[c])); table->setItem(row,4,new QTableWidgetItem(QString::number(it.value()))); }
        auto *sessionPage=new QWidget; auto *sessionLayout=new QVBoxLayout(sessionPage);
        auto *sessionSearch=new QLineEdit;sessionSearch->setPlaceholderText(tr("Filter session, phase, kernel or power source…"));sessionLayout->addWidget(sessionSearch);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::SingleSelection);table->setSortingEnabled(true);sessionLayout->addWidget(table,1);
        auto *sessionDetail=new QPlainTextEdit;sessionDetail->setReadOnly(true);sessionLayout->addWidget(sessionDetail,1);
        const auto frozenRows=sig.value("rows").toArray();
        connect(table,&QTableWidget::itemSelectionChanged,&dlg,[table,sessionDetail,frozenRows,sig] {
            const int r=table->currentRow();if(r<0 || !table->item(r,0)){sessionDetail->clear();return;}
            const QStringList selected{table->item(r,0)->text(),table->item(r,1)->text(),table->item(r,2)->text(),table->item(r,3)->text()};
            QJsonArray rows,baselines;QSet<QString> contexts;
            for(const auto &v:frozenRows){const auto o=v.toObject();if(QStringList{profilediff::display(o.value("s")),profilediff::display(o.value("ph")),o.value("k").toString(),o.value("ps").toString()}!=selected)continue;rows.append(v);const auto cx=o.value("cx").toString();if(!cx.isEmpty())contexts.insert(cx);}
            // Baselines carry session and named phase, not row kernel. Keep them
            // separately labelled as same-session candidates, not exact matches.
            for(const auto &v:sig.value("baselines").toArray())if(profilediff::display(v.toObject().value("sess"))==selected.at(0))baselines.append(v);
            QJsonObject descriptors;for(const auto &cx:contexts)if(sig.value("contexts").toObject().contains(cx))descriptors.insert(cx,sig.value("contexts").toObject().value(cx));
            const QJsonObject evidence{{"session",selected.at(0)},{"phase",selected.at(1)},{"kernel",selected.at(2)},{"power_source",selected.at(3)},{"contexts",descriptors},{"same_session_baseline_candidates",baselines},{"rows",rows}};
            sessionDetail->setPlainText(profilediff::display(evidence));
        });
        connect(sessionSearch,&QLineEdit::textChanged,&dlg,[table,sessionDetail](const QString &q){table->clearSelection();sessionDetail->clear();for(int r=0;r<table->rowCount();++r){bool match=q.isEmpty();for(int c=0;c<table->columnCount();++c)match|=table->item(r,c)->text().contains(q,Qt::CaseInsensitive);table->setRowHidden(r,!match);}});
        tabs->addTab(sessionPage,tr("Measurement Sessions"));
        auto *coverage = new QTableWidget; coverage->setColumnCount(12);
        coverage->setHorizontalHeaderLabels({tr("Phase ID"), tr("Kernel"), tr("Context"), tr("Power source"), tr("Records"), tr("Latency"), tr("Throughput"), tr("Power"), tr("Memory"), tr("Unknown / nonpositive weight"),tr("Latest record"),tr("Benchmark versions")});
        coverage->setEditTriggers(QAbstractItemView::NoEditTriggers);
        coverage->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        for (const auto &g : calibrationcoverage::summarize(sig.value("rows").toArray())) {
            const int row = coverage->rowCount(); coverage->insertRow(row);
            QStringList cells; for (const auto &field : g.fields) cells << (field.isEmpty() ? tr("Unknown") : field);
            cells << QString::number(g.rows);
            for (auto n : g.measured) cells << QStringLiteral("%1 / %2").arg(n).arg(g.rows);
            cells << QString::number(g.unknownWeight);
            cells << (g.latest ? QDateTime::fromSecsSinceEpoch(g.latest).toString(Qt::ISODate) : tr("Unknown"));
            auto versions=g.benchmarkVersions.values(); std::sort(versions.begin(),versions.end());
            QStringList versionNames; for(int bv:versions) versionNames << QString::number(bv);
            if(g.unknownBenchmark) versionNames << tr("Unknown (%1 records)").arg(g.unknownBenchmark);
            cells << versionNames.join(QStringLiteral(", "));
            for (int c = 0; c < cells.size(); ++c) coverage->setItem(row,c,new QTableWidgetItem(cells.at(c)));
        }
        auto *coveragePage = new QWidget; auto *coverageLayout = new QVBoxLayout(coveragePage);
        auto *coverageHint = new QLabel(tr("Counts of recorded finite objective values, grouped by phase, kernel, context and power source. Null values are not measurements. These counts do not establish model validity or sufficient coverage."));
        coverageHint->setWordWrap(true); coverageLayout->addWidget(coverageHint); coverageLayout->addWidget(coverage,1);
        tabs->addTab(coveragePage,tr("Measurement Coverage"));

        // Descriptive comparison only. Match the actual fingerprint tolerance, without claiming
        // that a successful identity comparison means a usable fitted model.
        auto *validity = new QPlainTextEdit; validity->setReadOnly(true);
        const auto fp = sig.value("fingerprint").toObject();
        const auto product = (diagsrc::read(QStringLiteral("/sys/class/dmi/id/product_name")) + QLatin1Char(' ') +
            diagsrc::read(QStringLiteral("/sys/class/dmi/id/product_version"))).trimmed();
        const auto bios = diagsrc::read(QStringLiteral("/sys/class/dmi/id/bios_version"));
        const auto cpuMatch = QRegularExpression(QStringLiteral("(?m)^model name\\s*:\\s*([^\\r\\n]+)")).match(diagsrc::read(QStringLiteral("/proc/cpuinfo")));
        const auto memMatch = QRegularExpression(QStringLiteral("(?m)^MemTotal:\\s*([0-9]+)\\s*kB")).match(diagsrc::read(QStringLiteral("/proc/meminfo")));
        bool ramOk = false; const auto ram = memMatch.captured(1).toULongLong(&ramOk)/1024;
        const double oldRam = fp.value("ram_mib").toDouble(-1);
        QStringList checks;
        const auto compareText = [&checks](const QString &label, const QString &saved, const QString &current) {
            checks << tr("%1: saved %2 / current %3 — %4").arg(label,
                saved.isEmpty()?tr("Unknown"):saved, current.isEmpty()?tr("Unknown"):current,
                saved.isEmpty() || current.isEmpty()?tr("Unknown"):saved==current?tr("Match"):tr("Different"));
        };
        compareText(tr("Product"),fp.value("product").toString(),product);
        compareText(tr("CPU"),fp.value("cpu").toString(),cpuMatch.captured(1).trimmed());
        compareText(tr("BIOS"),fp.value("bios").toString(),bios);
        if (ramOk && ram > 0 && oldRam > 0 && oldRam <= 9007199254740991. && std::trunc(oldRam)==oldRam)
            checks << tr("RAM: saved %1 / current %2 MiB — %3 (saved RAM tolerance 2%)").arg(oldRam,0,'f',0).arg(ram).arg(calibrationmath::ramMatches(static_cast<quint64>(oldRam),ram)?tr("Match"):tr("Different"));
        else checks << tr("RAM comparison unavailable.");
        checks << tr("Current kernel: %1").arg(diagsrc::read(QStringLiteral("/proc/sys/kernel/osrelease")));
        checks << tr("BIOS differences alone do not invalidate a signature. Kernel, benchmark version, context and power source affect model evidence; this view is not the solver's validity decision.");
        validity->setPlainText(checks.join(QLatin1Char('\n'))); tabs->addTab(validity,tr("Compatibility"));

        // predcheck is emitted by calib::note_predcheck_in. No inferred pairing across runs.
        auto *predictionPage = new QWidget; auto *predictionLayout = new QVBoxLayout(predictionPage);
        auto *predictionFilter = new QLineEdit; predictionFilter->setPlaceholderText(tr("Filter source, phase, goal or session"));
        auto *predictionSummary = new QLabel; predictionSummary->setWordWrap(true);
        auto *predictionTable = new QTableWidget; predictionTable->setColumnCount(10);
        predictionTable->setHorizontalHeaderLabels({tr("Time"),tr("Session"),tr("Source"),tr("Phase"),tr("Goal"),tr("Predicted"),tr("Uncertainty (SD)"),tr("Measured"),tr("Error (measured − predicted)"),tr("Standardized error")});
        predictionTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        predictionTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        auto *predictionChart = new LineChart;
        predictionLayout->addWidget(predictionFilter); predictionLayout->addWidget(predictionSummary);
        predictionLayout->addWidget(predictionTable,2); predictionLayout->addWidget(predictionChart,1);
        const auto records = sig.value("predcheck").toArray();
        auto refillPrediction = [records,predictionFilter,predictionSummary,predictionTable,predictionChart] {
            predictionTable->setRowCount(0); QVector<LineChart::Point> points;
            qsizetype valid=0, inside=0, invalid=0; bool gap=false; QStringList previousGroup;
            const auto begin=std::max(qsizetype(0),records.size()-200);
            const auto filter=predictionFilter->text().trimmed();
            for (qsizetype i=begin;i<records.size();++i) {
                const auto r=records.at(i).toObject();
                const QStringList meta{profilediff::display(r.value("t")),profilediff::display(r.value("sess")),r.value("src").toString(),r.value("phase").toString(),r.value("goal").toString()};
                if (!filter.isEmpty() && !meta.join(QLatin1Char(' ')).contains(filter,Qt::CaseInsensitive)) { gap=true; continue; }
                const auto mu=r.value("mu"),sd=r.value("sd"),obs=r.value("obs");
                const auto result = mu.isDouble() && sd.isDouble() && obs.isDouble() ? calibrationmath::prediction(mu.toDouble(),sd.toDouble(),obs.toDouble()) : std::optional<calibrationmath::Prediction>{};
                QStringList cells=meta;
                const auto displayNumber=[](const QJsonValue &v) { return v.isDouble() && std::isfinite(v.toDouble()) ? QString::number(v.toDouble(),'g',12) : tr("Unknown"); };
                cells << displayNumber(mu) << displayNumber(sd) << displayNumber(obs);
                if (result) {
                    ++valid; if(result->withinTwoSigma) ++inside;
                    cells << QString::number(result->error,'g',12) << QString::number(result->z,'g',12);
                    const QStringList group{meta.at(1),meta.at(2),meta.at(3),meta.at(4)};
                    points.append({double(i+1),result->z,meta.join(QStringLiteral(" / ")),gap || group!=previousGroup}); gap=false; previousGroup=group;
                } else { ++invalid; gap=true; cells << tr("Unknown") << tr("Unknown"); }
                const int row=predictionTable->rowCount(); predictionTable->insertRow(row);
                for(int c=0;c<cells.size();++c) predictionTable->setItem(row,c,new QTableWidgetItem(cells.at(c)));
            }
            predictionChart->setPoints(points,QStringLiteral(" SD"));
            predictionSummary->setText(tr("Last 200 records at most; %1 valid, %2 invalid, %3 within ±2 SD. Historical objective utility, not FPS or a probability of success. Chart X is record order, not elapsed time.").arg(valid).arg(invalid).arg(inside));
        };
        connect(predictionFilter,&QLineEdit::textChanged,&dlg,refillPrediction); refillPrediction();
        tabs->addTab(predictionPage,tr("Prediction Checks"));

        // The historical signature stores actual paired ABBA measurements; retain the raw
        // record as well. Never reconstruct a pair or infer that a saved result is valid today.
        auto *abPage = new QWidget; auto *abLayout = new QVBoxLayout(abPage);
        auto *abHint = new QLabel(tr("Historical paired benchmark evidence. Gains are objective utility differences, not FPS. The decision interval can differ from the nominal 95% interval for sequential runs. No benchmark or tuning is started."));
        abHint->setWordWrap(true); abLayout->addWidget(abHint);
        auto *abFilter = new QLineEdit; abFilter->setPlaceholderText(tr("Filter preset, goal, phase or context")); abLayout->addWidget(abFilter);
        auto *abTable = new QTableWidget(0, 10);
        abTable->setHorizontalHeaderLabels({tr("Time"),tr("Preset"),tr("Goal"),tr("Phase ID"),tr("Context"),tr("Complete blocks"),tr("Mean gain"),tr("Standard error"),tr("Decision interval"),tr("Historical result")});
        abTable->setEditTriggers(QAbstractItemView::NoEditTriggers); abTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        abTable->setSelectionMode(QAbstractItemView::SingleSelection); abTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        abLayout->addWidget(abTable,2);
        auto *abDetails = new QPlainTextEdit; abDetails->setReadOnly(true); abLayout->addWidget(abDetails,1);
        const auto verification = sig.value("verify").toArray();
        const auto contexts = sig.value("contexts").toObject();
        const auto number = [](const QJsonValue &v) { return v.isDouble() && std::isfinite(v.toDouble()) ? QString::number(v.toDouble(),'g',8) : tr("Unknown"); };
        const auto pair = [](const QJsonValue &v) -> std::optional<abverify::Pair> {
            const auto a=v.toArray(); if(a.size()!=2 || !a[0].isDouble() || !a[1].isDouble()) return {};
            const abverify::Pair p{a[0].toDouble(),a[1].toDouble()};
            return abverify::finite(p) ? std::optional<abverify::Pair>(p) : std::nullopt;
        };
        const auto count = [](const QJsonValue &v) { const double n=v.toDouble(-1); return v.isDouble() && n>=0 && n<=INT_MAX && std::trunc(n)==n ? int(n) : -1; };
        const auto refillAb = [=] {
            abTable->setRowCount(0); abDetails->clear();
            const auto filter=abFilter->text().trimmed();
            const auto begin=std::max(qsizetype(0),verification.size()-200);
            for(qsizetype i=begin;i<verification.size();++i) {
                const auto r=verification.at(i).toObject();
                const QStringList meta{profilediff::display(r.value("t")),r.value("preset").toString(),r.value("goal").toString(),r.value("phase").toString(),r.value("cx").toString()};
                if(!filter.isEmpty() && !meta.join(QLatin1Char(' ')).contains(filter,Qt::CaseInsensitive)) continue;
                abverify::Evidence e;
                e.schema=r.value("verification_v").toDouble(-1)==1. || r.value("verification_v").toDouble(-1)==2. || r.value("verification_v").toDouble(-1)==3.; e.paired=r.value("paired").toBool();
                e.complete=r.value("complete").toBool(); e.passed=r.value("passed").toBool();
                e.ended=r.value("ended_early").isString();
                e.validFlags=r.value("paired").isBool() && r.value("complete").isBool() && r.value("passed").isBool() && (e.ended || r.value("ended_early").isNull());
                e.validContext=!meta.at(4).isEmpty() && contexts.value(meta.at(4)).isObject() && r.value("verified_values").isObject();
                e.rounds=count(r.value("rounds")); e.skipped=r.value("skipped").isArray()?int(r.value("skipped").toArray().size()):-1;
                e.presetOoms=count(r.value("oom_kills").toObject().value("preset"));
                e.gain=pair(r.value("gain")); e.decision=pair(r.value("decision_ci"));
                QString state;
                switch(abverify::status(e)) {
                case abverify::Status::ReportedPass: state=tr("Reported pass (historical)"); break;
                case abverify::Status::NotPassed: state=tr("Not passed"); break;
                case abverify::Status::Incomplete: state=tr("Incomplete measurement"); break;
                case abverify::Status::Inconsistent: state=tr("Inconsistent record"); break;
                default: state=tr("Unknown evidence"); break;
                }
                QStringList cells=meta;
                cells << (e.rounds<0?tr("Unknown"):QString::number(e.rounds));
                const bool gainOk=e.gain && abverify::validEstimate(*e.gain);
                cells << (gainOk?QString::number(e.gain->first,'g',8):tr("Unknown")) << (gainOk?QString::number(e.gain->second,'g',8):tr("Unknown"));
                cells << (e.decision && abverify::validInterval(*e.decision)?QStringLiteral("%1 … %2").arg(e.decision->first,0,'g',8).arg(e.decision->second,0,'g',8):tr("Unknown")) << state;
                const int row=abTable->rowCount(); abTable->insertRow(row);
                for(int c=0;c<cells.size();++c) { auto *item=new QTableWidgetItem(cells.at(c).isEmpty()?tr("Unknown"):cells.at(c)); item->setData(Qt::UserRole,qlonglong(i)); abTable->setItem(row,c,item); }
            }
            if(abTable->rowCount()) abTable->selectRow(abTable->rowCount()-1);
        };
        connect(abTable,&QTableWidget::itemSelectionChanged,&dlg,[=] {
            const auto items=abTable->selectedItems(); if(items.isEmpty()) {abDetails->clear();return;}
            const auto index=items.first()->data(Qt::UserRole).toLongLong();
            if(index<0 || index>=verification.size()) return;
            const auto r=verification.at(index).toObject();
            QStringList lines{tr("Coverage:")};
            for (const auto &l : abcoverage::lines(abcoverage::of(r))) lines << QStringLiteral("  ") + l;
            lines << tr("Recorded context: %1").arg(profilediff::display(contexts.value(r.value("cx").toString())));
            lines += QStringList{
                tr("Nominal 95% interval: %1").arg(profilediff::display(r.value("ci95"))),
                tr("Skipped settings: %1").arg(profilediff::display(r.value("skipped"))),
                tr("OOM counts: %1").arg(profilediff::display(r.value("oom_kills"))),
                tr("Early termination: %1").arg(profilediff::display(r.value("ended_early"))),
                tr("Measured objective gain / SE:")};
            const auto objectives=r.value("objectives").toObject();
            for(auto it=objectives.constBegin();it!=objectives.constEnd();++it) {
                const auto value=pair(it.value()); lines << QStringLiteral("%1: %2").arg(it.key(),value && abverify::validEstimate(*value)?QStringLiteral("%1 / %2").arg(value->first,0,'g',8).arg(value->second,0,'g',8):tr("Unknown"));
            }
            lines << tr("Verified settings (historical):") << profilediff::display(r.value("verified_values"));
            abDetails->setPlainText(lines.join(QLatin1Char('\n')));
        });
        connect(abFilter,&QLineEdit::textChanged,&dlg,refillAb); refillAb();
        tabs->addTab(abPage,tr("Measured ABBA History"));

        auto *gamePage=new QWidget; auto *gameLayout=new QVBoxLayout(gamePage);
        auto *gameHint=new QLabel(tr("Matched results use two reference launches with the same recorded conditions. The synthetic load prediction is shown in model units. Game results show frame-time change in percent."));
        gameHint->setWordWrap(true); gameLayout->addWidget(gameHint);
        auto *gameFilter=new QLineEdit; gameFilter->setPlaceholderText(tr("Filter game sessions")); gameLayout->addWidget(gameFilter);
        auto *gameTabs=new QTabWidget; gameLayout->addWidget(gameTabs,1);
        auto makeGameTable=[&](const QString &title) {
            auto *table=new QTableWidget(0,8);
            table->setHorizontalHeaderLabels({tr("Game"),tr("Start"),tr("Session ID"),tr("Median (ms)"),tr("Tail (ms)"),tr("Pacing (ms)"),tr("Frames"),tr("Comparison")});
            table->setEditTriggers(QAbstractItemView::NoEditTriggers);
            table->setSelectionBehavior(QAbstractItemView::SelectRows);
            table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
            gameTabs->addTab(table,title);
            return table;
        };
        // Per game: the preset launches against the reference launches, all of them together.
        auto *summaryTable=new QTableWidget(0,7);
        summaryTable->setHorizontalHeaderLabels({tr("Game"),tr("Workload"),tr("Reference launches"),tr("Preset launches"),
            tr("Median reduction (95% interval)"),tr("Worst 1% reduction (95% interval)"),tr("Pacing reduction (95% interval)")});
        summaryTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        summaryTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        for(const auto &entry:sig.value("field_summary").toArray()) {
            const auto s=entry.toObject();
            const auto figure=[&](const char *key) {return autotunereport::frameReduction(s.value(QLatin1String(key)).toObject());};
            const QStringList cells{s.value("game").toString(),s.value("workload").toString(),QString::number(s.value("a").toInt()),
                QString::number(s.value("b").toInt()),figure("med"),figure("tail"),figure("pacing")};
            const int row=summaryTable->rowCount(); summaryTable->insertRow(row);
            for(int column=0;column<cells.size();++column) summaryTable->setItem(row,column,new QTableWidgetItem(cells.at(column)));
        }
        summaryTable->resizeColumnsToContents();
        auto *matchedTable=makeGameTable(tr("Matched"));
        auto *unmatchedTable=makeGameTable(tr("Unmatched"));
        auto *gameDetails=new QPlainTextEdit; gameDetails->setReadOnly(true);
        gameDetails->setMaximumHeight(180); gameLayout->addWidget(gameDetails);
        const auto sessions=sig.value("fs").toArray();
        QHash<QString,QJsonObject> comparisons;
        QSet<QString> references;
        for(const auto &entry:sig.value("field_comparisons").toArray()) {
            const auto comparison=entry.toObject();
            const auto id=comparison.value("id").toString();
            if(id.isEmpty()) continue;
            comparisons.insert(id,comparison);
            for(const auto &reference:comparison.value("references").toArray())
                if(reference.isString()) references.insert(reference.toString());
        }
        const auto refillGame=[=] {
            matchedTable->setRowCount(0);
            unmatchedTable->setRowCount(0);
            gameDetails->clear();
            const auto filter=gameFilter->text().trimmed();
            const auto begin=std::max(qsizetype(0),sessions.size()-400);
            for(qsizetype i=begin;i<sessions.size();++i) {
                const auto record=sessions.at(i).toObject();
                const QString game=record.value("game").toString(), id=record.value("id").toString();
                if(!filter.isEmpty() && !game.contains(filter,Qt::CaseInsensitive)) continue;
                const auto comparison=comparisons.value(id);
                const bool reference=references.contains(id);
                auto *table=comparison.isEmpty() && !reference ? unmatchedTable : matchedTable;
                const auto format=[&](const QJsonValue &v) {return v.isDouble()?number(v):tr("Unknown");};
                const auto start=record.value("start");
                const auto prediction=comparison.value("prediction").toObject();
                QString result, detail;
                if(!comparison.isEmpty()) {
                    result=tr("Median reduction %1%").arg(format(comparison.value("med")));
                    detail=tr("Median reduction %1%, tail reduction %2%, pacing reduction %3%")
                        .arg(format(comparison.value("med")),format(comparison.value("tail")),format(comparison.value("pacing")));
                    const bool hasPrediction=prediction.value("mean").isDouble() && prediction.value("sd").isDouble();
                    detail+=QLatin1Char('\n')+(hasPrediction
                        ? tr("Synthetic gaming load prediction %1 ± %2").arg(format(prediction.value("mean")),format(prediction.value("sd")))
                        : tr("No synthetic load prediction for these recorded conditions."));
                    detail+=QLatin1Char('\n')+tr("Matching group %1").arg(comparison.value("group").toString());
                    detail+=QLatin1Char('\n')+tr("Reference sessions %1").arg(profilediff::display(comparison.value("references")));
                } else if(reference) {
                    result=tr("Reference launch");
                }
                const QStringList cells{game.isEmpty()?tr("Unknown"):game,format(start),id.isEmpty()?tr("Unknown"):id,
                    format(record.value("med")),format(record.value("tail")),format(record.value("pacing")),format(record.value("n")),result};
                const int row=table->rowCount(); table->insertRow(row);
                for(int column=0;column<cells.size();++column) {
                    auto *item=new QTableWidgetItem(cells.at(column));
                    if(column==0) item->setData(Qt::UserRole,detail+QLatin1Char('\n')+profilediff::display(record));
                    table->setItem(row,column,item);
                }
            }
        };
        for(auto *table:{matchedTable,unmatchedTable}) {
            connect(table,&QTableWidget::itemSelectionChanged,&dlg,[table,gameDetails] {
                const auto *item=table->item(table->currentRow(),0);
                gameDetails->setPlainText(item?item->data(Qt::UserRole).toString().trimmed():QString());
            });
        }
        connect(gameTabs,&QTabWidget::currentChanged,&dlg,[=](int index) {
            if(index>1) { gameDetails->clear(); return; }
            auto *table=index==0?matchedTable:unmatchedTable;
            const auto *item=table->item(table->currentRow(),0);
            gameDetails->setPlainText(item?item->data(Qt::UserRole).toString().trimmed():QString());
        });
        connect(gameFilter,&QLineEdit::textChanged,&dlg,refillGame); refillGame();
        if(matchedTable->rowCount()==0) gameTabs->setCurrentIndex(1);
        gameTabs->addTab(summaryTable,tr("Per game"));
        tabs->addTab(gamePage,tr("Measured Game Sessions"));
        auto *qualityPage=new QWidget; auto *qualityLayout=new QVBoxLayout(qualityPage);
        auto *qualityTable=new QTableWidget(0,8);
        qualityTable->setHorizontalHeaderLabels({tr("Session"),tr("Phase ID"),tr("Runs"),tr("Reference runs"),tr("Weak measurements"),tr("Dropped measurements"),tr("Refused measurements"),tr("Ended early")});
        qualityTable->setEditTriggers(QAbstractItemView::NoEditTriggers); qualityTable->setSelectionBehavior(QAbstractItemView::SelectRows); qualityTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        qualityLayout->addWidget(qualityTable,1);
        auto *qualityDetails=new QPlainTextEdit; qualityDetails->setReadOnly(true); qualityLayout->addWidget(qualityDetails,1);
        const auto quality=sig.value("quality").toArray();
        for(qsizetype i=std::max(qsizetype(0),quality.size()-1000);i<quality.size();++i) {
            const auto record=quality.at(i).toObject(); const int r=qualityTable->rowCount(); qualityTable->insertRow(r); int c=0;
            for(const char *key:{"sess","phase","runs","refs","weak","dropped","refused","ended_early"}) {
                auto *item=new QTableWidgetItem(profilediff::display(record.value(QLatin1String(key))));
                if(c==0) item->setData(Qt::UserRole,qlonglong(i));
                qualityTable->setItem(r,c++,item);
            }
        }
        connect(qualityTable,&QTableWidget::itemSelectionChanged,&dlg,[qualityTable,qualityDetails,quality]{
            const auto *item=qualityTable->item(qualityTable->currentRow(),0); qualityDetails->setPlainText(item?profilediff::display(quality.at(item->data(Qt::UserRole).toLongLong())):QString());
        });
        qualityTable->setSortingEnabled(true); tabs->addTab(qualityPage,tr("Quality"));
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
        auto *exportSnapshot=buttons->addButton(tr("Export Snapshot…"),QDialogButtonBox::ActionRole);
        connect(exportSnapshot,&QPushButton::clicked,&dlg,[&dlg,bytes] {
            if(QMessageBox::question(&dlg,tr("Export Snapshot"),tr("This copies the complete historical signature, including hardware and game metadata. Export does not anonymize it. Continue?"))!=QMessageBox::Yes) return;
            const auto chosen=QFileDialog::getExistingDirectory(&dlg,tr("Choose a directory inside your home folder"),QDir::homePath());
            if(chosen.isEmpty()) return;
            const auto dir=QFileInfo(chosen).canonicalFilePath(), home=QFileInfo(QDir::homePath()).canonicalFilePath();
            if(dir.isEmpty() || home.isEmpty() || dir==QStringLiteral("/var/lib/centurion") || dir.startsWith(QStringLiteral("/var/lib/centurion/")) || (dir!=home && !dir.startsWith(home+QLatin1Char('/')))) { QMessageBox::warning(&dlg,tr("Export Snapshot"),tr("Choose a directory inside your home folder.")); return; }
            const auto target=QDir(dir).filePath(QStringLiteral("centurion-signature-%1.json").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
            QSaveFile out(target); out.setDirectWriteFallback(false);
            if(QFileInfo::exists(target) || !out.open(QIODevice::WriteOnly) || !out.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) || out.write(bytes)!=bytes.size() || !out.commit()) { QMessageBox::warning(&dlg,tr("Export Snapshot"),tr("Snapshot could not be saved.")); return; }
            QMessageBox::information(&dlg,tr("Export Snapshot"),tr("Saved %1\nSHA-256: %2").arg(target,QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())));
        });
        connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
    };
    auto *calDataMenu=new QMenu(calData);
    calDataMenu->addAction(tr("Inspect Live Signature"),this,[viewCalibration] { viewCalibration(QStringLiteral("/var/lib/centurion/signature.json"),true); });
    calDataMenu->addAction(tr("Inspect External Snapshot…"),this,[this,viewCalibration] {
        const auto path=QFileDialog::getOpenFileName(this,tr("Inspect External Snapshot"),QDir::homePath(),tr("JSON files (*.json)"));
        if(!path.isEmpty()) viewCalibration(path,false);
    });
    calData->setMenu(calDataMenu);

    auto *presetDiff = new QPushButton(tr("Compare Presets…"));
    connect(presetDiff, &QPushButton::clicked, this, [this] {
        profilediff::show(this, presetNames(), [](const QString &name) -> std::optional<QJsonObject> {
            const auto preset = presetObject(name);
            if (preset.isEmpty()) return std::nullopt;
            return preset;
        }, {}, [this](const QString &name) { return presetDisplayName(name); });
    });
    auto *inspectMenu = new QPushButton(tr("Inspect…"));
    auto *inspectActions = new QMenu(inspectMenu);
    auto *calAction = inspectActions->addAction(calData->text());
    auto *diffAction = inspectActions->addAction(presetDiff->text());
    auto *historyAction = inspectActions->addAction(tr("Autotune Run History…"));
    connect(historyAction, &QAction::triggered, this, &OptimizeTab::showAutotuneHistory);
    auto *timelineAction = inspectActions->addAction(tr("Autotune Timeline…"));
    connect(timelineAction, &QAction::triggered, this, [this] {
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("autotuneTimeline")); dlg.setWindowTitle(tr("Autotune Timeline")); dlg.resize(650,420);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("Elapsed times from actual helper stage markers. No percentage is estimated; a stage marker is not a successful result."));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *out = new QPlainTextEdit; out->setReadOnly(true); layout->addWidget(out,1);
        auto refresh = [this,out] { const auto s = autoTimeline_.join(QLatin1Char('\n')); if (out->toPlainText()!=s) out->setPlainText(s); };
        QTimer timer; connect(&timer,&QTimer::timeout,&dlg,refresh); timer.start(300); refresh();
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
        connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
    });
    auto *pairAction = inspectActions->addAction(tr("Compare Frametime Logs…"));
    connect(pairAction,&QAction::triggered,this,&OptimizeTab::showFrametimePair);
    auto *frameAction = inspectActions->addAction(tr("Frametime Analysis…"));
    connect(frameAction, &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Open frametime log"), QDir::homePath(), tr("Frametime logs (*.csv *.txt);;All files (*)"));
        if (path.isEmpty()) return;
        QFile f(path);
        constexpr qint64 limit = 16LL << 20;
        if (!QFileInfo(path).isFile() || !f.open(QIODevice::ReadOnly) || f.size() > limit) {
            QMessageBox::warning(this, tr("Frametime Analysis"), tr("Log unavailable or larger than 16 MiB.")); return;
        }
        auto bytes = f.read(limit + 1);
        if (bytes.size() > limit || f.error() != QFileDevice::NoError) {
            QMessageBox::warning(this, tr("Frametime Analysis"), tr("Log unavailable or larger than 16 MiB.")); return;
        }
        auto log = frametime::parse(std::string_view(bytes.constData(), std::size_t(bytes.size())));
        bytes.clear();
        if (!log.supported || log.ms.empty()) {
            QMessageBox::warning(this, tr("Frametime Analysis"), tr("No valid samples. Use FLM interval_ns, MangoHud frametime, or one millisecond value per line.")); return;
        }
        const auto samples = log.ms.size();
        const auto envelope = frametime::envelope(log.ms);
        const auto stats = frametime::stats(std::move(log.ms));
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("frametimeAnalysis")); dlg.setWindowTitle(tr("Frametime Analysis")); dlg.resize(860, 520);
        auto *layout = new QVBoxLayout(&dlg);
        auto *summary = new QLabel(tr("%1 accepted samples · %2 rejected · %3 FPS (1000 / mean ms)\nMean %4 ms · P50 %5 ms · P95 %6 ms · P99 %7 ms · Max %8 ms")
            .arg(qulonglong(samples)).arg(qulonglong(log.rejected)).arg(stats.fps, 0, 'f', 2)
            .arg(stats.mean, 0, 'f', 2).arg(stats.p50, 0, 'f', 2).arg(stats.p95, 0, 'f', 2).arg(stats.p99, 0, 'f', 2).arg(stats.maximum, 0, 'f', 2));
        summary->setTextFormat(Qt::PlainText); summary->setWordWrap(true); layout->addWidget(summary);
        auto *hint = new QLabel(tr("All valid samples are included in statistics. The chart retains bucket minima and maxima. Sample order is not elapsed time. No calibration data is written."));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *chart = new LineChart; QVector<LineChart::Point> points;
        for (const auto &p : envelope) points.append({double(p.index + 1), p.ms, tr("Sample %1").arg(qulonglong(p.index + 1))});
        chart->setPoints(points, QStringLiteral(" ms")); layout->addWidget(chart, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); layout->addWidget(buttons);
        dlg.exec();
    });
    calData->setParent(inspectMenu); calData->hide();
    presetDiff->setParent(inspectMenu); presetDiff->hide();
    connect(calAction, &QAction::triggered, calData, &QPushButton::click);
    connect(diffAction, &QAction::triggered, presetDiff, &QPushButton::click);
    inspectMenu->setMenu(inspectActions); autoRow->addWidget(inspectMenu);
    autoRow->addStretch(1);
    pl->addLayout(autoRow, 3, 0, 1, 8);
    pl->addWidget(calLabel_, 4, 0, 1, 8);
    refreshCalibrationStatus();
    if (!studio) root->addWidget(pbox);
    groups_ = new QTabWidget;
    groups_->setDocumentMode(!theme::experimentalEnabled());
    if (!studio) root->addWidget(groups_, 1);

    // Action bar
    auto *bar = new QHBoxLayout;
    auto *sel = new QLabel(QCoreApplication::translate("OptimizeTab", "Select:"));
    sel->setProperty("role", "muted");
    if (!studio) bar->addWidget(sel);
    auto selector = [this](const QString &text, const QString &tip, std::function<bool(const Row &)> pred) {
        auto *b = new QPushButton(text);
        b->setToolTip(tip);
        connect(b, &QPushButton::clicked, this, [this, pred] {
            buildAllRows();
            for (Row &r : rows_) if (r.include && r.include->isEnabled()) r.include->setChecked(pred(r));
        });
        return b;
    };
    auto *pickChanged = selector(tr("Changed"), tr("Check exactly the rows whose editor differs from the live value"),
                            [this](const Row &r) { return differs(r); });
    auto *pickNone = selector(tr("None"), tr("Uncheck every row"), [](const Row &) { return false; });
    if (!studio) { bar->addWidget(pickChanged); bar->addWidget(pickNone); }
    bar->addSpacing(12);
    status_ = new QLabel;
    status_->setWordWrap(true);
    if (!studio) bar->addWidget(status_, 1);
    auto *refreshBtn = new QPushButton(QCoreApplication::translate("OptimizeTab", "Refresh"));
    connect(refreshBtn, &QPushButton::clicked, this, &OptimizeTab::refreshDebugfs);
    if (!studio) bar->addWidget(refreshBtn);
    auto *draftBtn = new QPushButton(tr("Draft…"));
    draftBtn->setToolTip(tr("Save or restore an editor-only draft without applying it."));
    connect(draftBtn, &QPushButton::clicked, this, &OptimizeTab::draftWorkspace);
    if (!studio) bar->addWidget(draftBtn);
    applyBtn_ = new QPushButton(QCoreApplication::translate("OptimizeTab", "Apply checked"));
    applyBtn_->setEnabled(unlock::Manager::instance().unlocked());
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this] {
        presetCombo_->hidePopup();
        reloadPresets();
        refreshEditorLock();
    });
    applyBtn_->setObjectName("btnAccent");
    applyBtn_->setMinimumWidth(132);
    connect(applyBtn_, &QPushButton::clicked, this, [this] { applySelected(); });
    if (!studio) {
        bar->addWidget(applyBtn_);
        root->addLayout(bar);
    } else {
        // Studio shows a page of its own (optimizestudio.h). It borrows the choices of Autotune and the calibration
        // menu; the other controls stay hidden, and the operations behind them are the same.
        delete bar;
        delete conflictRow;
        autoGoal_->setCurrentIndex(autoGoal_->findData(onBattery() ? QStringLiteral("powersave") : QStringLiteral("gaming")));
        autoMode_->setCurrentIndex(autoMode_->findData(QStringLiteral("balanced")));  // Fast finds no other balance to choose from
        studio_ = new optimizestudio::Page(this, groups_, {calBtn, inspectMenu, fieldBtn, weightsBtn});
        root->addWidget(studio_, 1);
        auto *shelf = new QWidget(this);
        shelf->hide();
        for (QWidget *w : std::initializer_list<QWidget *>{bannerFrame, conflictBanner_, sourceInspector, driftBar_, pbox, sel, pickChanged, pickNone, status_, refreshBtn, draftBtn, applyBtn_})
            w->setParent(shelf);
    }

    statusTimer_ = new QTimer(this);
    statusTimer_->setSingleShot(true);
    connect(statusTimer_, &QTimer::timeout, status_, &QLabel::clear);
    updateStateBanner();
    refreshEditorLock();
}

QWidget *OptimizeTab::buildLaunchPage() {
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    auto *page = new QWidget;
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(2, 6, 2, 2);
    v->setSpacing(5);
    auto *runBox = box(tr("Launch boost  (saved in the preset's \"run\" block)"), "box_green");
    auto *g = new QGridLayout(runBox);
    g->setHorizontalSpacing(10);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Nice")), 0, 0);
    nice_ = new QSpinBox;
    nice_->setRange(-20, 0);
    nice_->setSpecialValueText("off");
    nice_->setFixedWidth(90);
    g->addWidget(nice_, 0, 1);
    g->addWidget(muted(tr("Priority for the game process tree. -5 is a sane start; -15…-20 can starve compositor and audio.")), 0, 2);
    autogroup_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Also renice the autogroup"));
    autogroup_->setChecked(true);
    g->addWidget(autogroup_, 1, 1, 1, 2);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "CPU affinity")), 2, 0);
    affinity_ = new pageparts::Choice;
    affinity_->setMinimumWidth(180);
    g->addWidget(affinity_, 2, 1);
    g->addWidget(muted(sysinfo::isIntel()
        ? tr("Pins the game to the P-cores (or E-cores). Pair it with \"Unbound workqueue CPUs\" / \"IRQ affinity\" on the E-cores.")
        : tr("Pins the game to one CCD. Pair it with \"Unbound workqueue CPUs\" / \"IRQ affinity\" on the other CCD.")), 2, 2);
    preciseTimers_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Precise timers (timer slack 1 ns)"));
    preciseTimers_->setToolTip(QCoreApplication::translate("OptimizeTab", "The kernel may deliver a normal thread's sleep or wait time-out up to 50 µs late (default timer slack,\n"
                                              "used to batch wake-ups). With this on, the game's whole process tree gets 1 ns: frame limiters, audio\n"
                                              "and Wine's waits wake when they asked to. Costs a few more timer interrupts; needs RUN / WRAP."));
    g->addWidget(preciseTimers_, 3, 1, 1, 2);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Time slice")), 4, 0);
    sliceUs_ = new pageparts::Choice;
    for (const auto &[label, us] : std::initializer_list<std::pair<const char *, int>>{{"off", 0}, {"1 ms", 1000}, {"2 ms", 2000}, {"3 ms", 3000}}) sliceUs_->addItem(label, us);
    g->addWidget(sliceUs_, 4, 1);
    g->addWidget(muted(tr("EEVDF slice for the game's threads (sched_setattr, kernel 6.12+). Shorter = a waking thread preempts sooner\n"
                       "(steadier frame pacing); too short costs throughput. No effect under sched_ext or Project C. Needs RUN / WRAP.")), 4, 2);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Game CPU share")), 5, 0);
    gameShare_ = new pageparts::Choice;
    for (const auto &[label, w] : std::initializer_list<std::pair<const char *, int>>{{"off", 0}, {"2× the rest", 200}, {"4× the rest", 400}, {"8× the rest", 800}}) gameShare_->addItem(label, w);
    g->addWidget(gameShare_, 5, 1);
    g->addWidget(muted(tr("The game runs in its own cgroup with this cpu.weight against everything else (default 100): background work\n"
                       "(builds, indexers) keeps running but yields. Needs cgroup v2 with the cpu controller; removed when game mode ends.")), 5, 2);
    zramRecompress_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Recompress cold zram pages after the game"));
    zramRecompress_->setToolTip(QCoreApplication::translate("OptimizeTab", "At game start every zram page is marked idle; when game mode ends, pages the session never touched are\n"
                                               "recompressed with the secondary algorithm (at most 64 MiB per device): more free RAM afterwards.\n"
                                               "Needs a recompression algorithm set in the boot zram configuration (it cannot be set on a live device)."));
    g->addWidget(zramRecompress_, 6, 1, 1, 2);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Game uclamp minimum")), 7, 0);
    uclampMin_ = new pageparts::Choice;
    for (const auto &[label, val] : std::initializer_list<std::pair<const char *, int>>{
        {"off", 0}, {"12.5%", 128}, {"25%", 256}, {"37.5%", 384}, {"50%", 512}, {"75%", 768}}) uclampMin_->addItem(label, val);
    g->addWidget(uclampMin_, 7, 1);
    g->addWidget(muted(tr("Minimum scheduler utilization for the game. Raising it can increase power use.")), 7, 2);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Game uclamp maximum")), 8, 0);
    uclampMax_ = new pageparts::Choice;
    for (const auto &[label, val] : std::initializer_list<std::pair<const char *, int>>{
        {"off (100%)", 1024}, {"93.75%", 960}, {"87.5%", 896}, {"75%", 768}, {"50%", 512}, {"25%", 256}}) uclampMax_->addItem(label, val);
    g->addWidget(uclampMax_, 8, 1);
    g->addWidget(muted(tr("Caps scheduler utilization, which can sharply reduce performance. The frequency depends on the CPU driver, governor and workload.")), 8, 2);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Protect game memory")), 9, 0);
    memoryLow_ = new pageparts::Choice;
    for (const auto &[label, mib] : std::initializer_list<std::pair<const char *, int>>{
        {"off", 0}, {"1 GiB", 1024}, {"2 GiB", 2048}, {"4 GiB", 4096}, {"8 GiB", 8192}}) memoryLow_->addItem(label, mib);
    g->addWidget(memoryLow_, 9, 1);
    g->addWidget(muted(tr("memory.low is best-effort protection of this game's active pages under memory pressure, not reserved RAM. Cgroup v2 memory controller required.")), 9, 2);
    g->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Reserve L3 cache for the game")), 10, 0);
    l3Reserve_ = new pageparts::Choice;
    for (const auto &[label, pct] : std::initializer_list<std::pair<const char *, int>>{
        {"off", 0}, {"50%", 50}, {"75%", 75}, {"90%", 90}}) l3Reserve_->addItem(label, pct);
    g->addWidget(l3Reserve_, 10, 1);
    g->addWidget(muted(tr("While the game runs, only this share of the L3 cache is kept for it (resctrl): everything else is limited to the remaining ways, so on an X3D chip background programs cannot evict the game from the V-Cache. Needs a CPU with L3 cache allocation (cat_l3); the game's live cache use is shown with the game status.")), 10, 2);
    g->setColumnStretch(2, 1);
    v->addWidget(runBox);

    // Global (tune.json), not per preset: takes effect on the next game start.
    auto *uvBox = box(tr("System at game start"), "box_purple");
    auto *ug = new QGridLayout(uvBox);
    ug->setHorizontalSpacing(10);
    ug->setVerticalSpacing(6);
    const QJsonObject cfg = readJsonFile(configFile());
    ug->addWidget(new QLabel(QCoreApplication::translate("OptimizeTab", "Scene")), 0, 0);
    gameScene_ = new pageparts::Choice;
    gameScene_->setMinimumWidth(160);
    gameScene_->setToolTip(QCoreApplication::translate("OptimizeTab", "The first game to start switches the machine to this scene; when the last game exits it goes "
                           "back to the scene active before (or to the AC / battery scene if automatic switching is on).\n"
                           "The scene's Optimizations preset is not used while playing — the ★ game preset handles tuning."));
    ug->addWidget(gameScene_, 0, 1, 1, 2);
    gameSceneNote_ = muted({});
    ug->addWidget(gameSceneNote_, 1, 1, 1, 2);
    uvCpu_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Undervolt CPU"));
    uvCpu_->setChecked(cfg.value("undervolt_cpu").toBool());
    uvGpu_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Undervolt GPU"));
    uvGpu_->setChecked(cfg.value("undervolt_gpu").toBool());
    if (!sysinfo::isAmd() && !sysinfo::isIntel()) {
        uvCpu_->setChecked(false);
        uvCpu_->setEnabled(false);
        uvCpu_->setToolTip(QCoreApplication::translate("OptimizeTab", "No CPU undervolt backend for this CPU."));
    }
    ug->addWidget(uvCpu_, 2, 0);
    ug->addWidget(uvGpu_, 2, 1);
    uvInfo_ = new QLabel;
    uvInfo_->setTextFormat(Qt::RichText);
    uvInfo_->setWordWrap(true);
    ug->addWidget(uvInfo_, 2, 2);
    ug->addWidget(muted(tr("With a scene: the undervolt boxes decide whether its CPU / GPU curve is applied — unticked, "
                                       "the scene loads without touching the curves. Without a scene: the \"%1\" curve profiles "
                                       "are applied (CPU first, GPU 2 s later). Run by centurion-gamemode PRE / WRAP.").arg(UNDERVOLT_PROFILE)),
                   3, 0, 1, 3);
    fieldAb_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "A/B field comparison: alternate applying and skipping the game preset"));
    fieldAb_->setChecked(cfg.value("field_ab").toBool());
    fieldAb_->setToolTip(tr("Launches alternate between the game preset and skipping the preset. "
        "Set CENTURION_GAME_WORKLOAD to the same label for a fixed benchmark route and graphics setup. "
        "Import frame-time logs after both reference launches and a preset launch finish."));
    connect(fieldAb_, &QCheckBox::toggled, this, [this](bool on) {
        QJsonObject cfg = readJsonFile(configFile());
        if (on) cfg["field_ab"] = true; else cfg.remove("field_ab");
        QString err;
        if (!writeJsonFile(configFile(), cfg, &err)) { showStatus(tr("Could not save: %1").arg(err), theme::DANGER); return; }
        showStatus(on ? tr("A/B comparison on: the next launch of each game uses the preset, the one after the boot defaults.")
                      : tr("A/B comparison off."), theme::OK, 6000);
    });
    if (!studio_) ug->addWidget(fieldAb_, 4, 0, 1, 2);
    auto *fieldLog = new QCheckBox(tr("Record their frame times (MangoHud)"));
    fieldLog->setChecked(cfg.value("field_log").toBool());
    fieldLog->setEnabled(fieldAb_->isChecked() && mangohud::available());
    fieldLog->setToolTip(mangohud::available()
        ? tr("MangoHud logs every frame of an A/B launch for ten minutes, from 30 seconds after the start. "
             "Your MangoHud settings stay as they are; the overlay is not shown unless you use it already. "
             "Vulkan games need nothing else; OpenGL games need mangohud in their launch options. "
             "Import the logs with \"Import game telemetry\".")
        : tr("MangoHud is not installed."));
    connect(fieldAb_, &QCheckBox::toggled, fieldLog, [fieldLog](bool on) { fieldLog->setEnabled(on && mangohud::available()); });
    connect(fieldLog, &QCheckBox::toggled, this, [this](bool on) {
        QJsonObject cfg = readJsonFile(configFile());
        if (on) cfg["field_log"] = true; else cfg.remove("field_log");
        QString err;
        if (!writeJsonFile(configFile(), cfg, &err)) { showStatus(tr("Could not save: %1").arg(err), theme::DANGER); return; }
        showStatus(on ? tr("Frame times of the next A/B launches are recorded.") : tr("Frame-time recording off."), theme::OK, 6000);
    });
    if (studio_) studio_->setFieldSwitches(fieldAb_, fieldLog);  // with the results of the game measurements
    else ug->addWidget(fieldLog, 4, 2);
    detectLaunchers_ = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Detect games started from Heroic and Bottles (no launch options needed)"));
    detectLaunchers_->setChecked(cfg.value("detect_launchers").toBool());
    detectLaunchers_->setToolTip(QCoreApplication::translate("OptimizeTab", "Heroic and Bottles have no pre/post hook like Lutris. With this on, Centurion notices their games itself\n"
                                                "(Heroic: HEROIC_APP_NAME in the game's environment; Bottles: a Windows program running in a bottle) and\n"
                                                "runs the same game start / end as the Lutris hook: game scene, ★ game preset, session record.\n"
                                                "Costs a process-name sweep every 15 s; game processes are only looked at while Heroic or Bottles runs.\n"
                                                "Games you already wrap with centurion-gamemode WRAP are left alone."));
    connect(detectLaunchers_, &QCheckBox::toggled, this, [this](bool on) {
        QJsonObject cfg = readJsonFile(configFile());
        if (on) cfg["detect_launchers"] = true; else cfg.remove("detect_launchers");
        QString err;
        if (!writeJsonFile(configFile(), cfg, &err)) { showStatus(tr("Could not save: %1").arg(err), theme::DANGER); return; }
        Q_EMIT detectLaunchersChanged(on);
        showStatus(on ? tr("Heroic / Bottles games now start game mode on their own.")
                      : tr("Heroic / Bottles detection off."), theme::OK, 6000);
    });
    ug->addWidget(detectLaunchers_, 5, 0, 1, 3);
    auto *ntsync = new QCheckBox(QCoreApplication::translate("OptimizeTab", "NTSYNC for Wine / Proton (PROTON_USE_NTSYNC=1)"));
    ntsync->setChecked(cfg.value("ntsync").toBool());
    ntsync->setToolTip(QCoreApplication::translate("OptimizeTab", "NTSYNC is the kernel's driver for Windows synchronisation objects (/dev/ntsync): Wine and Proton use it\n"
                                      "instead of esync / fsync for lower overhead in games with many threads. Wine 11 uses it on its own;\n"
                                      "GE-Proton 10 and builds like it only when PROTON_USE_NTSYNC=1 is set. With this on, centurion-gamemode\n"
                                      "WRAP / RUN (Steam launch options) set it for the game, unless the launch options already do. Lutris\n"
                                      "starts the game itself (PRE / POST hooks): set the variable in the game's environment there."));
    connect(ntsync, &QCheckBox::toggled, this, [this](bool on) {
        QJsonObject cfg = readJsonFile(configFile());
        if (on) cfg["ntsync"] = true; else cfg.remove("ntsync");
        QString err;
        if (!writeJsonFile(configFile(), cfg, &err)) { showStatus(tr("Could not save: %1").arg(err), theme::DANGER); return; }
        showStatus(on ? tr("NTSYNC on for games started through centurion-gamemode WRAP / RUN.") : tr("NTSYNC variable off."), theme::OK, 6000);
    });
    ug->addWidget(ntsync, 6, 0, 1, 2);
    // Readiness: the device exists (module ntsync or CONFIG_NTSYNC=y) and this user may read and write it
    // (mode 0666 since Linux 6.14; older kernels need a udev rule).
    const bool dev = QFileInfo::exists(QStringLiteral("/dev/ntsync"));
    const bool rw = dev && ::access("/dev/ntsync", R_OK | W_OK) == 0;
    auto *ntsyncState = new QLabel(QStringLiteral("<span style='color:%1'>%2</span>").arg(rw ? theme::OK : theme::WARN,
        rw ? tr("/dev/ntsync ready")
           : dev ? tr("/dev/ntsync is not read / write for you: a udev rule KERNEL==\"ntsync\", MODE=\"0666\" (kernels before 6.14)")
                 : tr("/dev/ntsync missing: modprobe ntsync (or a kernel with CONFIG_NTSYNC)")));
    ntsyncState->setTextFormat(Qt::RichText);
    ntsyncState->setWordWrap(true);
    ug->addWidget(ntsyncState, 6, 2);
    auto *forget = new QPushButton(tr("Delete game history…"));
    glyphs::button(forget, "trash");
    forget->setObjectName(QStringLiteral("deleteGameHistory"));
    forget->setToolTip(tr("Centurion notes which game started and ended when (game-sessions.jsonl), for the A/B comparison."));
    connect(forget, &QPushButton::clicked, this, [this] {
        const QString file = gameStateDir() + QStringLiteral("/game-sessions.jsonl");
        if (!QFileInfo::exists(file)) { showStatus(tr("There is no game history."), theme::OK, 6000); return; }
        if (QMessageBox::question(this, tr("Delete game history"),
                tr("Delete the record of which games were played when? The A/B comparison can then no longer use earlier launches.")) != QMessageBox::Yes) return;
        QFile f(file);
        if (f.remove()) showStatus(tr("Game history deleted."), theme::OK, 6000);
        else showStatus(tr("Could not delete %1: %2").arg(file, f.errorString()), theme::DANGER);
    });
    ug->addWidget(forget, 7, 0);
    ug->setColumnStretch(2, 1);
    v->addWidget(uvBox);
    fillGameScenes();

    auto *topo = box(tr("CPU topology"), "box_blue");
    auto *tl = new QVBoxLayout(topo);
    topoLabel_ = new QLabel;
    topoLabel_->setTextFormat(Qt::RichText);
    topoLabel_->setWordWrap(true);
    tl->addWidget(topoLabel_);
    v->addWidget(topo);

    auto *hooks = box(tr("Lutris / Steam  (replaces lutris-game-tune-wrapper — no setuid)"), "box_yellow");
    auto *hg = new QGridLayout(hooks);
    hg->setHorizontalSpacing(8);
    auto line = [&](int r, const QString &label, QLineEdit *&edit) {
        hg->addWidget(new QLabel(label), r, 0);
        edit = new QLineEdit;
        edit->setReadOnly(true);
        edit->setStyleSheet("font-family: monospace;");
        hg->addWidget(edit, r, 1);
        auto *copy = new QPushButton(QCoreApplication::translate("OptimizeTab", "Copy"));
        connect(copy, &QPushButton::clicked, this, [this, edit] {
            QApplication::clipboard()->setText(edit->text());
            showStatus(tr("Copied: %1").arg(edit->text()), theme::OK, 3000);
        });
        hg->addWidget(copy, r, 2);
    };
    line(0, tr("Lutris pre-game script"), lutrisPre_);
    line(1, tr("Lutris post-game script"), lutrisPost_);
    line(2, tr("Lutris command prefix"), lutrisPrefix_);
    line(3, tr("Steam launch options"), steam_);
    hg->addWidget(muted(tr("Lutris: Configure → System options (per game or in Preferences for all games). Without a preset "
                        "name the ★ game preset is used; append a name to pin one per game, e.g. PRE \"Competitive\". "
                        "Game mode is reference counted: the first PRE applies, the last POST restores. Launch boost "
                        "(nice, affinity) comes from the RUN prefix / WRAP.")), 4, 0, 1, 3);
    hg->setColumnStretch(1, 1);
    v->addWidget(hooks);
    v->addStretch();
    scroll->setWidget(page);
    QWidget *shown = scroll;
    if (studio_) {
        // Experimental: the same controls as rows of one list, like the settings. The boxes around them go.
        const auto name = [](const char *text) { return QCoreApplication::translate("OptimizeTab", text); };
        const auto said = [](const QWidget *w) { return QString(w->toolTip()).replace(QLatin1Char('\n'), QLatin1Char(' ')); };
        const QString boost = tr("Launch Boost"), start = tr("At Game Start"), stores = tr("Lutris and Steam");
        const QString undervolt = tr("With a scene: the undervolt boxes decide whether its CPU / GPU curve is applied — unticked, "
                                     "the scene loads without touching the curves. Without a scene: the \"%1\" curve profiles "
                                     "are applied (CPU first, GPU 2 s later). Run by centurion-gamemode PRE / WRAP.").arg(UNDERVOLT_PROFILE);
        const QString lutris = tr("Lutris: Configure → System options (per game or in Preferences for all games). Without a preset "
                        "name the ★ game preset is used; append a name to pin one per game, e.g. PRE \"Competitive\". "
                        "Game mode is reference counted: the first PRE applies, the last POST restores. Launch boost "
                        "(nice, affinity) comes from the RUN prefix / WRAP.");
        for (QLineEdit *command : {lutrisPre_, lutrisPost_, lutrisPrefix_, steam_}) {
            command->setCursorPosition(0);
            connect(command->addAction(glyphs::icon(QStringLiteral("copy")), QLineEdit::TrailingPosition), &QAction::triggered, this, [this, command] {
                QApplication::clipboard()->setText(command->text());
                showStatus(tr("Copied: %1").arg(command->text()), theme::OK, 3000);
            });
        }
        shown = studio_->launchList({
            {boost, name("Nice"), nice_, tr("Priority for the game process tree. -5 is a sane start; -15…-20 can starve compositor and audio."), {}, nullptr},
            {boost, name("Also renice the autogroup"), autogroup_, tr("The kernel ranks programs inside groups of one session. This gives the group of the game the same priority, so that it also counts against the other sessions."), tr("The group of the game gets the same priority, so that it counts against other sessions too"), nullptr},
            {boost, name("CPU affinity"), affinity_, sysinfo::isIntel()
                ? tr("Pins the game to the P-cores (or E-cores). Pair it with \"Unbound workqueue CPUs\" / \"IRQ affinity\" on the E-cores.")
                : tr("Pins the game to one CCD. Pair it with \"Unbound workqueue CPUs\" / \"IRQ affinity\" on the other CCD."), {}, nullptr},
            {boost, name("Precise timers (timer slack 1 ns)"), preciseTimers_, said(preciseTimers_), tr("The game's waits and frame limiters wake when they asked to, not up to 50 µs later"), nullptr},
            {boost, name("Time slice"), sliceUs_, tr("EEVDF slice for the game's threads (sched_setattr, kernel 6.12+). Shorter = a waking thread preempts sooner\n"
                       "(steadier frame pacing); too short costs throughput. No effect under sched_ext or Project C. Needs RUN / WRAP."), tr("Shorter gives steadier frames, too short costs throughput (kernel 6.12 or newer)"), nullptr},
            {boost, name("Game CPU share"), gameShare_, tr("The game runs in its own cgroup with this cpu.weight against everything else (default 100): background work\n"
                       "(builds, indexers) keeps running but yields. Needs cgroup v2 with the cpu controller; removed when game mode ends."), tr("How much processor time the game gets when other programs want it too (default 100)"), nullptr},
            {boost, name("Recompress cold zram pages after the game"), zramRecompress_, said(zramRecompress_), tr("Pages the game never touched are packed tighter, so more memory is free afterwards"), nullptr},
            {boost, name("Game uclamp minimum"), uclampMin_, tr("Minimum scheduler utilization for the game. Raising it can increase power use."), tr("The cores never clock lower than this load asks for; costs power"), nullptr},
            {boost, name("Game uclamp maximum"), uclampMax_, tr("Caps scheduler utilization, which can sharply reduce performance. The frequency depends on the CPU driver, governor and workload."), tr("A ceiling for the clock of the game; can cost much performance"), nullptr},
            {boost, name("Protect game memory"), memoryLow_, tr("memory.low is best-effort protection of this game's active pages under memory pressure, not reserved RAM. Cgroup v2 memory controller required."), tr("The pages the game uses are pushed out last when memory gets tight"), nullptr},
            {boost, name("Reserve L3 cache for the game"), l3Reserve_, tr("While the game runs, only this share of the L3 cache is kept for it (resctrl): everything else is limited to the remaining ways, so on an X3D chip background programs cannot evict the game from the V-Cache. Needs a CPU with L3 cache allocation (cat_l3); the game's live cache use is shown with the game status."),
                tr("Background programs cannot push the game out of this share of the cache"), nullptr},
            {start, name("Scene"), gameScene_, said(gameScene_), tr("Taken when the first game starts, given back when the last one ends"), gameSceneNote_},
            {start, name("Undervolt CPU"), uvCpu_, undervolt, tr("Applies the CPU curve of the scene, or the \"%1\" profile without a scene").arg(UNDERVOLT_PROFILE), uvInfo_},
            {start, name("Undervolt GPU"), uvGpu_, undervolt, tr("Applies the GPU curve of the scene, or the \"%1\" profile without a scene").arg(UNDERVOLT_PROFILE), nullptr},
            {start, tr("Detect games from Heroic and Bottles"), detectLaunchers_, said(detectLaunchers_), tr("Starts and ends game mode for them without launch options"), nullptr},
            {start, tr("NTSYNC for Wine and Proton"), ntsync, said(ntsync), tr("The kernel's own Windows synchronisation: less overhead in games with many threads"), ntsyncState},
            {stores, tr("Lutris pre-game script"), lutrisPre_, lutris, tr("Lutris: Configure → System options → Pre-launch script"), nullptr},
            {stores, tr("Lutris post-game script"), lutrisPost_, lutris, tr("Lutris: Configure → System options → Post-exit script"), nullptr},
            {stores, tr("Lutris command prefix"), lutrisPrefix_, lutris, tr("Lutris: Configure → System options → Command prefix"), nullptr},
            {stores, tr("Steam launch options"), steam_, tr("In Steam: the properties of the game → General → Launch options. The ★ game preset is applied when the game starts and taken back when it ends."),
                tr("Steam: Properties → General → Launch options"), nullptr}});
        topoLabel_->setParent(shown);
        topoLabel_->hide();
        delete scroll;
    }

    auto onRun = [this] { updateLaunchPreview(); };
    connect(nice_, &QSpinBox::valueChanged, this, onRun);
    connect(affinity_, &QComboBox::currentIndexChanged, this, onRun);
    connect(preciseTimers_, &QCheckBox::toggled, this, onRun);
    connect(sliceUs_, &QComboBox::currentIndexChanged, this, onRun);
    connect(gameShare_, &QComboBox::currentIndexChanged, this, onRun);
    connect(uclampMin_, &QComboBox::currentIndexChanged, this, onRun);
    connect(uclampMax_, &QComboBox::currentIndexChanged, this, onRun);
    connect(uclampMin_, &QComboBox::activated, this, [this] {
        const int minimum = uclampMin_->currentData().toInt();
        if (minimum <= uclampMax_->currentData().toInt()) return;
        // Max options are ordered from highest to lowest; keep the tightest valid cap.
        int index = uclampMax_->currentIndex();
        while (uclampMax_->itemData(index).toInt() < minimum) --index;
        uclampMax_->setCurrentIndex(index);
    });
    connect(uclampMax_, &QComboBox::activated, this, [this] {
        const int maximum = uclampMax_->currentData().toInt();
        if (uclampMin_->currentData().toInt() <= maximum) return;
        const int index = uclampMin_->findData(maximum);
        uclampMin_->setCurrentIndex(index < 0 ? 0 : index);
    });
    connect(memoryLow_, &QComboBox::currentIndexChanged, this, onRun);
    connect(l3Reserve_, &QComboBox::currentIndexChanged, this, onRun);
    connect(zramRecompress_, &QCheckBox::toggled, this, onRun);
    connect(uvCpu_, &QCheckBox::toggled, this, &OptimizeTab::saveUndervolt);
    connect(uvGpu_, &QCheckBox::toggled, this, &OptimizeTab::saveUndervolt);
    connect(gameScene_, &QComboBox::activated, this, &OptimizeTab::saveUndervolt);
    return shown;
}

OptimizeTab::GameLaunch OptimizeTab::gameLaunch() {
    const auto cfg = readJsonFile(configFile());
    return {cfg.value("game_scene").toString(), cfg.value("detect_launchers").toBool()};
}

// Merge only the wizard's edits. Never replace a broken or unreadable tune.json
// with an empty configuration, or change preset, undervolt or A/B preferences.
bool OptimizeTab::saveGameLaunch(const GameLaunch &before, const GameLaunch &after, QString *error) {
    QJsonObject cfg;
    QFile file(configFile());
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly)) { *error = file.errorString(); return false; }
        const auto bytes = file.read(MAX_PRESET_BYTES + 1);
        const auto doc = QJsonDocument::fromJson(bytes);
        if (file.error() != QFile::NoError || bytes.size() > MAX_PRESET_BYTES || !doc.isObject()) {
            *error = tr("Cannot read tune.json. Game settings were left unchanged.");
            return false;
        }
        cfg = doc.object();
    }
    if (before.scene != after.scene) {
        if (after.scene.isEmpty()) cfg.remove("game_scene");
        else cfg["game_scene"] = after.scene;
    }
    if (before.detectLaunchers != after.detectLaunchers) {
        if (after.detectLaunchers) cfg["detect_launchers"] = true;
        else cfg.remove("detect_launchers");
    }
    if (!writeJsonFile(configFile(), cfg, error)) return false;
    fillGameScenes();
    updateLaunchPreview();
    if (before.detectLaunchers != after.detectLaunchers) {
        if (detectLaunchers_) {
            const QSignalBlocker blocker(detectLaunchers_);
            detectLaunchers_->setChecked(after.detectLaunchers);
        }
        Q_EMIT detectLaunchersChanged(after.detectLaunchers);
    }
    return true;
}

void OptimizeTab::fillGameScenes() {
    if (!gameScene_) return;
    const QString sel = readJsonFile(configFile()).value("game_scene").toString();
    const QSignalBlocker b(gameScene_);
    gameScene_->clear();
    gameScene_->addItem(QCoreApplication::translate("OptimizeTab", "— none (keep the current scene)"), QString());
    const QStringList names = scenes::names();
    for (const QString &n : names) gameScene_->addItem(presetstorage::label(n), n);
    if (!sel.isEmpty() && !names.contains(sel)) gameScene_->addItem(sel + QStringLiteral("  (missing)"), sel);
    gameScene_->setCurrentIndex(std::max(0, gameScene_->findData(sel)));
}

void OptimizeTab::forgetGameScene(const QString &name) {
    QJsonObject cfg = readJsonFile(configFile());
    if (name.isEmpty() || cfg.value("game_scene").toString() != name) return;
    cfg.remove("game_scene");
    QString err;
    if (!writeJsonFile(configFile(), cfg, &err)) { showStatus(tr("Could not clear the game scene: %1").arg(err), theme::DANGER); return; }
    fillGameScenes();
    updateLaunchPreview();
}

void OptimizeTab::saveUndervolt() {
    if (!uvCpu_) return;
    QJsonObject cfg = readJsonFile(configFile());
    cfg["undervolt_cpu"] = uvCpu_->isChecked() && (sysinfo::isAmd() || sysinfo::isIntel());
    cfg["undervolt_gpu"] = uvGpu_->isChecked();
    const QString scene = gameScene_ ? gameScene_->currentData().toString() : QString();
    if (scene.isEmpty()) cfg.remove("game_scene"); else cfg["game_scene"] = scene;
    QString err;
    if (!writeJsonFile(configFile(), cfg, &err)) { showStatus(tr("Could not save the game start setting: %1").arg(err), theme::DANGER); return; }
    updateLaunchPreview();
    QStringList on;
    if (uvCpu_->isChecked()) on << "CPU";
    if (uvGpu_->isChecked()) on << "GPU";
    const QString uv = on.isEmpty() ? tr("no undervolt") : tr("undervolt %1").arg(on.join(" + "));
    showStatus(scene.isEmpty() ? tr("Game start: %1 (\"%2\" profiles)").arg(uv, UNDERVOLT_PROFILE)
                               : tr("Game start: scene \"%1\", %2").arg(scene, uv), theme::OK, 5000);
}

// The game launcher runs without the window: say what it leaves out of the chosen scene, inherited options included.
void OptimizeTab::updateGameSceneNote() {
    if (!gameSceneNote_) return;
    const auto draft = scenes::load(gameScene_->currentData().toString());
    const auto scene = draft ? scenes::resolve(*draft) : std::nullopt;
    QStringList options;
    for (const QString &key : scene ? scenes::windowOnly(*scene) : QStringList{})
        options << (key == QLatin1String("amd") ? tr("AMD GPU trial") : key == QLatin1String("effect") ? tr("live lighting effect")
                    : key == QLatin1String("before") ? tr("command before apply") : tr("command after success"));
    gameSceneNote_->setText(options.isEmpty() ? QString()
        : tr("Not applied at game start, only from the Centurion window: %1. The scene is then shown as partly applied.").arg(options.join(QStringLiteral(", "))));
    gameSceneNote_->setVisible(!studio_ && !options.isEmpty());  // Experimental shows it beside the list
}

void OptimizeTab::updateLaunchPreview() {
    if (studio_) studio_->launchChanged();
    if (!lutrisPre_) return;
    const QString gp = gamePreset();
    lutrisPre_->setText(GAMEMODE + " PRE");
    lutrisPost_->setText(GAMEMODE + " POST");
    lutrisPrefix_->setText(GAMEMODE + " RUN");
    steam_->setText(QStringLiteral("centurion-gamemode WRAP -- %command%"));
    const QString who = gp.isEmpty() ? tr("⚠ no ★ game preset chosen yet — the hooks will refuse to run")
                                     : tr("uses ★ \"%1\"").arg(gp);
    for (QLineEdit *e : {lutrisPre_, lutrisPrefix_, steam_}) e->setToolTip(who);
    autogroup_->setEnabled(nice_->value() < 0);

    updateGameSceneNote();
    if (uvInfo_ && gameScene_ && !gameScene_->currentData().toString().isEmpty()) {
        // Scene mode: say which curve the scene would load, or that it leaves it alone.
        const auto sc = scenes::load(gameScene_->currentData().toString());
        auto part = [](const char *what, const std::optional<scenes::Scene> &s, bool cpu, bool on) {
            const scenes::Choice c = !s ? scenes::Choice{} : cpu ? s->cpu : s->gpu;
            const QString v = c.kind == scenes::Choice::Profile ? "\"" + c.name + "\""
                            : c.kind == scenes::Choice::Reset ? QStringLiteral("reset") : QStringLiteral("unchanged");
            const char *col = !on || c.kind == scenes::Choice::Unchanged ? theme::MUTED : theme::OK;
            return QStringLiteral("<span style='color:%1'>%2: %3%4</span>").arg(col, what, on ? v : QStringLiteral("skipped"),
                                                                           on || c.kind == scenes::Choice::Unchanged ? QString() : " (" + v + ")");
        };
        uvInfo_->setText(!sc ? QStringLiteral("<span style='color:%1'>scene not found</span>").arg(theme::WARN)
                             : part("CPU", sc, true, uvCpu_->isChecked()) + " &nbsp;·&nbsp; " + part("GPU", sc, false, uvGpu_->isChecked()));
    } else if (uvInfo_) {
        const bool cpu = QFileInfo((sysinfo::isIntel() ? inteluv::profilesDir() : ryzen::profilesDir()) + '/' + UNDERVOLT_PROFILE + ".json").isFile();
        const bool gpu = QFileInfo(NVCURVE_PROFILES + '/' + UNDERVOLT_PROFILE + ".json").isFile();
        auto tag = [](const char *what, bool found, bool on) {
            const char *c = !on ? theme::MUTED : found ? theme::OK : theme::WARN;
            return QStringLiteral("<span style='color:%1'>%2 %3</span>").arg(c, what, found ? tr("✓ found") : tr("✗ missing"));
        };
        const QString cpuTag = sysinfo::isAmd() ? tag("Ryzen", cpu, uvCpu_->isChecked())
            : sysinfo::isIntel() ? tag("Intel", cpu, uvCpu_->isChecked())
            : QStringLiteral("<span style='color:%1'>CPU: no undervolt backend</span>").arg(theme::MUTED);
        uvInfo_->setText(cpuTag + " &nbsp;·&nbsp; " + tag("NVIDIA", gpu, uvGpu_->isChecked()));
    }
}

// ── describe ────────────────────────────────────────────────────────────────

void OptimizeTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    fillGameScenes();  // scenes may have been added or deleted meanwhile
    fillAutotuneContexts();
    updateLaunchPreview();
    refreshDebugfs();
    poll_->start();
}
void OptimizeTab::refreshDebugfs() {
    if (debugfsRefreshing_) return;
    if (!qEnvironmentVariableIsEmpty("CENTURION_TUNE_FAKE")) { refresh(); return; }
    // Refresh the existing privileged read-only snapshot before the full describe.
    // The old showEvent raced a describe and its callback could be discarded.
    const QString hr = privileged::helperPath(QStringLiteral("health-reader"));
    if (!QFileInfo(hr).isExecutable()) { refresh(); return; }
    debugfsRefreshing_ = true;
    privileged::run(hr,QJsonObject{{QStringLiteral("op"),QStringLiteral("debugfs_snapshot")}},this,
        [this](const privileged::Result &) { debugfsRefreshing_=false; needFull_=true; refresh(); },15000);
}

/// Rows whose value is a CCD role (tune.rs maps the same ones in validate).
/// Other rows use "cache"/"frequency" as their own values (cpu.x3d_mode) and
/// must not be rewritten to "ccdN".
bool OptimizeTab::ccdRole(const QString &key) {
    return key == QLatin1String("wq.cpumask") || key == QLatin1String("kernel.watchdog_cpumask") || key == QLatin1String("cpu.ccd_park") || key.startsWith(QLatin1String("irq."))
        || key == QLatin1String("net.rps_cpus") || key == QLatin1String("net.xps_cpus");
}

static QString jsonText(const QJsonValue &v) { return v.isDouble() ? QString::number(v.toVariant().toLongLong()) : v.toVariant().toString(); }

void OptimizeTab::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    // The manual Network/Storage/Kernel pages belong to Health, not to this tab.
    // Do not stop their live-value updates when Optimize is hidden.
    if (!settingsShown()) poll_->stop();
}

bool OptimizeTab::onBattery() { return scenes::onAc(true, nullptr) == std::optional(false); }

/// This page or one of the settings placed on another page is shown.
bool OptimizeTab::settingsShown() const {
    return isVisible() || std::any_of(homeHolders_.cbegin(), homeHolders_.cend(), [](const auto &w) { return w && w->isVisible(); });
}

bool OptimizeTab::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::Show) {
        const QVariant section = watched->property("optimizationSection");
        if (section.isValid() && section.toInt() < sections_.size() && sections_[section.toInt()].page == watched)
            buildSection(section.toInt());
    }
    if (event->type() == QEvent::Show || event->type() == QEvent::Hide) {
        for (QWidget *holder : std::as_const(homeHolders_)) {
            if (watched != holder) continue;
            // Delay until QStackedWidget finishes its show/hide transition.
            QTimer::singleShot(0, this, [this] {
                bool visible = isVisible();
                for (QWidget *home : std::as_const(homeHolders_))
                    if (home && home->isVisible()) { visible = true; break; }
                if (visible) {
                    if (studio_) studio_->refreshed();
                    refresh();
                    poll_->start();
                } else {
                    poll_->stop();
                }
            });
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

// `fromPoll`: the 4 s timer. It asks for a light describe (rows that need iw / ethtool / hdparm or PCI
// config reads are served from the last full one); every other caller -- first show, after an apply or
// restore -- gets a full describe.
void OptimizeTab::refresh(bool fromPoll) {
    if (!fromPoll) needFull_ = true;
    refreshCalibrationStatus();
    if (describing_ || busy_ || debugfsRefreshing_) return;
    // CENTURION_TUNE_FAKE=/path/describe.json renders canned data (dev only).
    if (const QString fake = qEnvironmentVariable("CENTURION_TUNE_FAKE"); !fake.isEmpty()) {
        QFile canned(fake);  // a full describe is larger than a preset may be
        onDescribe(canned.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(canned.readAll()).object() : QJsonObject());
        return;
    }
    if (!QFileInfo(helperPath()).isExecutable()) {
        helperMissing_ = true;
        setReadbackStale(true);
        updateStateBanner();
        return;
    }
    describing_ = true;
    const bool light = !std::exchange(needFull_, false);
    // describe only reads, so it runs unprivileged (no polkit round-trip).
    auto *p = new QProcess(this);
    consolelog::watch(p);
    QPointer<QProcess> guard(p);
    connect(p, &QProcess::finished, this, [this, p, light, gen = opGen_](int exitCode, QProcess::ExitStatus exitStatus) {
        describing_ = false;
        const QByteArray out = p->readAllStandardOutput().trimmed();
        p->deleteLater();
        // Started before an apply/restore: it read the values from before that write. Shown, they became the
        // editors' values (touched is cleared after an apply) and a second Apply wrote the old values back.
        if (gen != opGen_) { needFull_ = true; refresh(); return; }
        const QJsonObject d = QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1)).object();
        if (exitStatus != QProcess::NormalExit || exitCode != 0 || !d.value("ok").toBool()) { needFull_ = true; setReadbackStale(true); return; }
        onDescribe(d, light);
        if (needFull_) refresh();  // asked for while this one was under way, or found necessary by it
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        describing_ = false;
        helperMissing_ = true;
        needFull_ = true;
        setReadbackStale(true);
        updateStateBanner();
        p->deleteLater();
    });
    QTimer::singleShot(DESCRIBE_TIMEOUT_MS, p, [guard] { if (guard && guard->state() != QProcess::NotRunning) guard->kill(); });
    p->start(helperPath(), {});
    p->write(light ? R"({"op":"describe","light":true})" : R"({"op":"describe"})");
    p->closeWriteChannel();
}

void OptimizeTab::onDescribe(const QJsonObject &d, bool light) {
    helperMissing_ = false;
    // describe runs every 4 s while the tab is shown; the topology only
    // changes on hot-plug (SMT, CCD parking), so what is built from it is
    // rebuilt only then — not a combo clear/refill and a rich-text relayout per poll.
    const QJsonObject topo = d.value("topology").toObject();
    bool topoChanged = topo != topology_;
    topology_ = topo;
    const QJsonObject before = std::exchange(state_, d.value("state").toObject());
    // Somebody else applied or took back something (a scene, a game, a terminal): the slow rows were kept from before that.
    if (light) for (const char *part : {"keys", "preset", "refcount", "originals"}) needFull_ |= before.value(QLatin1String(part)) != state_.value(QLatin1String(part));
    isolation_ = d.value("isolation").toObject();  // same describe poll: no extra cost
    boot_ = d.value("boot").toObject();
    if (!light) baselineValues_ = bootDefaults();
    reportedConflicts_ = d.value("conflicts").toArray();
    {
        QStringList issues;
        for (const QJsonValue &v : d.value("conflicts").toArray()) {
            const QString message = v.toObject().value("message").toString();
            if (!message.isEmpty()) issues << message;
        }
        QStringList swap;
        for (const QJsonValue &v : d.value("swap_tiers").toArray()) {
            const QJsonObject o = v.toObject();
            swap << QStringLiteral("%1 (prio %2, %3 MiB used)")
                .arg(o.value("device").toString())
                .arg(o.value("priority").toInt())
                .arg(o.value("used_kib").toVariant().toLongLong() / 1024);
        }
        const QJsonObject fw = d.value("firmware_limits").toObject();
        QString firmware;
        if (!fw.isEmpty()) {
            QStringList values;
            struct Item { const char *label; const char *key; const char *unit; };
            for (const Item &item : { Item{"PL1", "ppt_pl1_spl", "W"}, Item{"PL2", "ppt_pl2_sppt", "W"},
                    Item{"PL3", "ppt_pl3_fppt", "W"}, Item{"CPU CL", "ppt_cpu_cl", "W"},
                    Item{"GPU cTGP", "gpu_nv_ctgp", "W"}, Item{"CPU temp", "cpu_temp", "°C"},
                    Item{"GPU temp", "gpu_temp", "°C"} }) {
                if (fw.contains(QLatin1String(item.key))) values << QString::fromLatin1(item.label) + QLatin1Char(' ')
                    + QString::number(fw.value(QLatin1String(item.key)).toInt()) + QString::fromUtf8(item.unit);
            }
            firmware_ = values.join(QStringLiteral(" · "));
            firmware = tr("Firmware limits (readback): ") + firmware_;
        }
        swapTiers_ = swap.join(QLatin1Char('\n'));
        QString report;
        if (!issues.isEmpty()) report = tr("Optimization conflicts: ") + issues.join(QStringLiteral(" | "));
        if (!firmware.isEmpty()) {
            if (!report.isEmpty()) report += QLatin1Char('\n');
            report += firmware;
        }
        if (!swap.isEmpty()) {
            if (!report.isEmpty()) report += QLatin1Char('\n');
            report += tr("Swap tiers (read-only): ") + swap.join(QStringLiteral(" → "));
        }
        conflictBanner_->setText(report);
        if (!studio_) conflictBanner_->setVisible(!report.isEmpty());
    }
    if (!light) {
        discovered_ = d.value("discovered").toArray();
        shadows_ = d.value("shadows").toArray();
        refines_ = d.value("refines").toArray();
    }
    if (wirelessLock_ && !busy_) {  // the root-owned marker is the truth, not the checkbox
        const QSignalBlocker b(wirelessLock_);
        wirelessLock_->setChecked(d.value("wireless_pm_lock").toBool());
    }
    // A light describe marks the slow rows "cached": fill them in from the last full one.
    QJsonArray rows = d.value("tunables").toArray();
    for (int i = 0; i < rows.size(); ++i) {
        const QJsonObject o = rows.at(i).toObject();
        const QString key = o.value("key").toString();
        if (!o.value("cached").toBool()) {
            if (o.value("slow").toBool()) slowKeep_.insert(key, o);
            continue;
        }
        const auto it = slowKeep_.constFind(key);
        if (it == slowKeep_.cend()) { setReadbackStale(true); refresh(); return; }  // nothing to fill in from: ask for everything
        QJsonObject cached = *it;
        cached.insert(QStringLiteral("gui_cached"), true);
        rows[i] = cached;
    }

    QStringList keys;
    for (const auto &v : rows) keys << v.toObject().value("key").toString();
    QStringList have;
    for (const Row &r : rows_) have << r.key;
    if (light && keys != have) { setReadbackStale(true); refresh(); return; }
    readbackStale_ = false;
    if (keys != have) {
        // A light reply carries no help texts (tune.rs): rows are only ever built from a full one.
        if (light) { refresh(); return; }
        buildRows(rows);
        topoChanged = true;  // new affinity combo / topology label
    } else {
        for (int i = 0; i < rows.size(); ++i) updateRow(rows_[i], rows[i].toObject());
    }
    applyShadows();
    updateHomeBootStatuses();
    if (!pendingNavigationKey_.isEmpty()) {
        const QString key = std::exchange(pendingNavigationKey_, QString());
        bool visible = isVisible();
        for (QWidget *holder : std::as_const(homeHolders_)) if (holder && holder->isVisible()) visible = true;
        if (visible && !focusSettingKey(key)) showStatus(tr("Setting unavailable on this machine: %1").arg(key));
    }

    // Affinity choices follow the live topology.
    if (affinity_ && (topoChanged || affinity_->count() == 0) && !affinity_->view()->isVisible()) {
        const QString keep = canonicalCcd(affinity_->currentData().toString());
        const QSignalBlocker b(affinity_);
        affinity_->clear();
        affinity_->addItem(QCoreApplication::translate("OptimizeTab", "none (scheduler decides)"), "none");
        const QJsonArray ccds = topology_.value("ccds").toArray();
        // One entry per CCD, named by its role (no separate cache/frequency aliases).
        const int cacheCcd = topology_.value("cache_ccd").toInt(-1), freqCcd = topology_.value("frequency_ccd").toInt(-1);
        if (ccds.size() > 1 && cacheCcd >= 0 && freqCcd >= 0 && cacheCcd != freqCcd)
            affinity_->addItem(QCoreApplication::translate("OptimizeTab", "Adaptive X3D (follow cache/frequency profile)"), "adaptive");
        if (ccds.size() > 1) for (const auto &c : ccds) {
            const int i = c.toObject().value("index").toInt();
            const QString role = i == cacheCcd ? QStringLiteral(" V-Cache") : i == freqCcd ? QStringLiteral(" frequency") : QString();
            affinity_->addItem(QCoreApplication::translate("OptimizeTab", "CCD%1%2 (%3)").arg(i).arg(role, c.toObject().value("cpus").toString()), QStringLiteral("ccd%1").arg(i));
        }
        if (const QJsonObject h = topology_.value("hybrid").toObject(); !h.isEmpty()) {
            affinity_->addItem(QCoreApplication::translate("OptimizeTab", "P-cores (") + h.value("pcores").toString() + ")", "pcore");
            affinity_->addItem(QCoreApplication::translate("OptimizeTab", "E-cores (") + h.value("ecores").toString() + ")", "ecore");
        }
        const int k = affinity_->findData(keep);
        affinity_->setCurrentIndex(k < 0 ? 0 : k);
    }
    if (topoLabel_ && topoChanged) {
        QStringList lines;
        const int cache = topology_.value("cache_ccd").toInt(-1), freq = topology_.value("frequency_ccd").toInt(-1);
        for (const auto &cv : topology_.value("ccds").toArray()) {
            const QJsonObject c = cv.toObject();
            const int i = c.value("index").toInt();
            QString role = i == cache ? QStringLiteral(" <b style='color:%1'>V-Cache</b>").arg(theme::OK)
                         : i == freq ? QStringLiteral(" <b style='color:%1'>frequency</b>").arg(theme::ACCENT) : QString();
            lines << QStringLiteral("<b>CCD%1</b> · CPUs %2 · %3 MB L3 · max %4 MHz%5").arg(i)
                         .arg(c.value("cpus").toString()).arg(c.value("l3_kib").toInt() / 1024)
                         .arg(c.value("max_khz").toInt() / 1000).arg(role);
        }
        const QJsonObject hy = topology_.value("hybrid").toObject();
        if (!hy.isEmpty()) {
            // Intel hybrid: one shared L3, the useful split is P-cores vs E-cores.
            lines.clear();
            const QJsonArray cc = topology_.value("ccds").toArray();
            const int l3 = cc.isEmpty() ? 0 : cc.first().toObject().value("l3_kib").toInt() / 1024;
            lines << QStringLiteral("<b style='color:%1'>P-cores</b> · CPUs %2 · max %3 MHz")
                         .arg(theme::ACCENT, hy.value("pcores").toString()).arg(hy.value("pcore_max_khz").toInt() / 1000);
            lines << QStringLiteral("<b style='color:%1'>E-cores</b> · CPUs %2 · max %3 MHz")
                         .arg(theme::OK, hy.value("ecores").toString()).arg(hy.value("ecore_max_khz").toInt() / 1000);
            if (l3 > 0) lines << QStringLiteral("Shared L3 · %1 MB").arg(l3);
        }
        if (lines.isEmpty()) lines << "No L3 topology found.";
        if (topology_.value("online").toString() != topology_.value("present").toString())
            lines << QStringLiteral("<span style='color:%1'>Online CPUs: %2 of %3 — %4 parked or SMT is off.</span>")
                         .arg(theme::WARN, topology_.value("online").toString(), topology_.value("present").toString(),
                              hy.isEmpty() ? QStringLiteral("a CCD is") : QStringLiteral("E-cores are"));
        else if (hy.isEmpty() && topology_.value("ccds").toArray().size() < 2)
            lines << QStringLiteral("<span style='color:%1'>Single CCD: affinity, workqueue/IRQ steering and CCD parking do not apply.</span>").arg(theme::MUTED);
        topoLabel_->setText(lines.join("<br>"));
    }
    if (studio_) {
        startupDraftChecked_ = true;  // the page offers what waited there
        studio_->setTrial(d.value("trial").toObject());
        studio_->bringTriedBack();
    }
    updateLaunchPreview();
    if (!light && !startupDraftChecked_ && !rows_.isEmpty()) {
        if (!busy_ && !autoRunning_ && !state_.value("active").toBool()) restoreStartupDraft();
        else { startupDraftChecked_=true; if(QSettings().value(QStringLiteral("optimization/restore_draft_on_start"),false).toBool())startupDraftNotice_=tr("Startup draft not restored: another tuning operation is active."); }
    }
    updateStateBanner();
    reloadPresets(presetCombo_->currentData().toString(), true);
    // The list names the preset that runs, or none; one picked by hand stays.
    const QString active = state_.value("active").toBool() ? state_.value("preset").toString() : QString();
    if (const QString before = std::exchange(activePreset_, active); before != active) {
        const QString shown = presetCombo_->currentData().toString();
        if (shown.isEmpty() || shown == before) presetCombo_->setCurrentIndex(active.isEmpty() ? -1 : presetCombo_->findData(active));
    }
    // Out of the describe callback: it may open a question.
    if (!radioRepairOffered_) QTimer::singleShot(0, this, &OptimizeTab::offerRadioRepairApproval);
}

bool OptimizeTab::focusSettingKey(const QString &key) {
    Row *r = row(key);
    if (r) buildSection(r->section);
    if (!r || !r->include) return false;
    if (studio_) {
        if (!r->home.isEmpty() && (!homeHolders_.value(r->home) || !homeHolders_.value(r->home)->isVisible())) return false;
        return studio_->reveal(key);
    }
    if (r->home.isEmpty()) {
        for (int i=0; i<groups_->count(); ++i)
            if (groups_->widget(i)->property("optimizationGroup").toString() == r->group) { groups_->setCurrentIndex(i); break; }
    } else if (!homeHolders_.value(r->home) || !homeHolders_.value(r->home)->isVisible()) return false;
    revealRow(*r);
    for (QWidget *p = r->name->parentWidget(); p; p=p->parentWidget())
        if (auto *scroll = qobject_cast<QScrollArea *>(p)) { scroll->ensureWidgetVisible(r->name,14,40); break; }
    if (r->include && r->include->isEnabled()) r->include->setFocus(Qt::OtherFocusReason);
    return true;
}

void OptimizeTab::navigateSetting(const QString &key) {
    pendingNavigationKey_ = key;
    if (focusSettingKey(key)) pendingNavigationKey_.clear();
    // The selected page already requests describe on show. Do not launch another query here.
}

QString OptimizeTab::homeOf(const QString &key) {
    for (const auto &entry : tuningnavigation::entries) if (key == QLatin1String(entry.key)) return QString::fromLatin1(entry.home);
    return {};
}

static QString tuningRowLabel(const QJsonObject &row) {
    const QString label = row.value("label").toString();
    const QString base = row.value("base_label").toString();
    const QString source = !base.isEmpty() && label.startsWith(base) ? base : label;
    return QCoreApplication::translate("OptimizationLabels", source.toUtf8().constData()) + label.mid(source.size());
}

// A drive's model name made every per-device row twice as long as its neighbours:
// "NVMe 1 · Read-ahead (KiB) · PM9A1 NVMe Samsung 1024GB (nvme1n1)" is shown as
// "NVMe 1 · Read-ahead (KiB) · nvme1n1". Only the device suffix after base_label is
// touched; the full label stays in the tooltip.
static QString shortStorageLabel(const QString &label, const QJsonObject &row) {
    const QString raw = row.value("label").toString(), base = row.value("base_label").toString();
    if (base.isEmpty() || !raw.startsWith(base)) return label;
    static const QRegularExpression model(QStringLiteral("^ · .* \\(([^()]+)\\)$"));
    const QString suffix = raw.mid(base.size());
    const auto m = model.match(suffix);
    if (!m.hasMatch() || !label.endsWith(suffix)) return label;
    return label.left(label.size() - suffix.size()) + QStringLiteral(" · ") + m.captured(1);
}

QString OptimizeTab::shortLabel(const Row &r) { return shortStorageLabel(r.label, r.last); }

/// What only the full describe carries. The light one, every few seconds, must not take it away.
void OptimizeTab::readFacts(Row &r, const QJsonObject &o) {
    r.risk = tuneplan::risk(o);
    r.riskWhen = o.value("risk_when").toObject();
    r.riskWhy = o.value("risk_why").toString();
    r.hotplug = o.value("hotplug").toBool();
    r.unit = o.value("unit").toString();
    if (r.unit == QLatin1String("us")) r.unit = QStringLiteral("µs");
    r.step = o.value("step");
    r.limits = o.value("limits").toObject();
    r.blocked = o.value("unavailable").toObject();
    r.confirmed = o.value("confirmed").toArray();
    r.suspects = o.value("suspect").toArray();
    r.off.clear();
    for (const auto &v : o.value("options_off").toArray()) r.off << tuningview::valueText(v.isObject() ? v.toObject().value("value") : v);
}

void OptimizeTab::buildRows(const QJsonArray &rows) {
    QJsonObject values = collectValues();  // keep the user's edits across a rebuild
    const QJsonObject targets = selectedStorage(values);
    QHash<QString,QString> previousIdentities;
    for (const Row &r : rows_) previousIdentities.insert(r.key,r.draftIdentity);
    QHash<QString, QString> uncheckedDrafts;
    for (const Row &r : rows_) if (r.include && !r.include->isChecked() && r.touched)
        uncheckedDrafts.insert(r.key, editorValue(r));
    const QJsonObject run = collectRun();
    const int tabIndex = groups_->currentIndex();
    QWidget *calibrationPage=nullptr;
    bool calibrationSelected=false;
    for(int i=0;i<groups_->count();++i)if(groups_->widget(i)->property("calibrationReportTab").toBool()){
        calibrationPage=groups_->widget(i);calibrationSelected=(i==tabIndex);groups_->removeTab(i);break;
    }
    while (groups_->count()) { QWidget *w = groups_->widget(0); groups_->removeTab(0); w->deleteLater(); }
    rows_.clear();
    nice_ = nullptr; affinity_ = nullptr; autogroup_ = nullptr; preciseTimers_ = nullptr; topoLabel_ = nullptr;
    sliceUs_ = gameShare_ = uclampMin_ = uclampMax_ = memoryLow_ = l3Reserve_ = nullptr; zramRecompress_ = nullptr;
    uvCpu_ = uvGpu_ = nullptr; uvInfo_ = nullptr;
    lutrisPre_ = lutrisPost_ = lutrisPrefix_ = steam_ = nullptr;

    for (const auto &v : rows) {
        const QJsonObject o = v.toObject();
        Row r;
        r.key = o.value("key").toString();
        r.group = o.value("group").toString();
        r.label = tuningRowLabel(o);
        // Per-CCD rows: name the die's role from the live topology.
        static const QRegularExpression ccdKey(QStringLiteral("_ccd(\\d+)$"));  // compiled once, not per row
        if (const auto m = ccdKey.match(r.key); m.hasMatch()) {
            const int i = m.captured(1).toInt();
            if (topology_.value("cache_ccd").toInt(-1) == i) r.label += "  (V-Cache)";
            else if (topology_.value("frequency_ccd").toInt(-1) == i) r.label += "  (frequency)";
        }
        r.help = QCoreApplication::translate("OptimizationBackend", o.value("help").toString().toUtf8().constData());
        r.kind = o.value("kind").toString();
        r.storageBound = o.value("storage_bound").toBool();
        r.rootOnly = o.value("root_only").toBool();
        r.debugfs = r.rootOnly || o.value("debugfs").toBool();
        r.effects = o.value("effects").toObject();
        readFacts(r, o);
        r.conflict = o.value("conflict").toString();
        r.home = o.value("home").toString();
        r.userSwitch = o.value("user_switch").toBool() || isRadioSwitch(r.key);
        rows_.append(r);
    }

    // One tab per group, minus the rows that live on a System tools page (r.home); each of those
    // pages is filled the same way from its own rows. A page gets its row widgets when it is first
    // shown (buildSection): about ten widgets for each of ~300 rows were most of the window's memory
    // and a long freeze right after start, almost all of them on pages that were never opened.
    sections_.clear();
    for (const char *gname : GROUPS) sections_.append(RowSection{QString::fromLatin1(gname), QString()});
    for (const char *h : {"network", "storage", "kernel"}) sections_.append(RowSection{QString(), QString::fromLatin1(h)});
    const auto setHome = [this](const QString &home, QWidget *content) {
        auto *lay = qobject_cast<QVBoxLayout *>(homePage(home)->layout());
        int first = 1;  // after the page's own controls
        if (auto *slot = homePage(home)->findChild<QWidget *>(QStringLiteral("homeRows"))) {
            lay = qobject_cast<QVBoxLayout *>(slot->layout());
            first = 0;
        }
        while (lay->count() > first) {
            QLayoutItem *it = lay->takeAt(first);
            if (it->widget()) it->widget()->deleteLater();
            delete it;
        }
        if (content) lay->addWidget(content, 1);
    };
    for (int index = 0; index < sections_.size(); ++index) {
        RowSection &sec = sections_[index];
        const QString &group = sec.group;
        const auto inSection = [&](const Row &r) {
            return sec.home.isEmpty() ? r.group == group && r.home.isEmpty() : r.home == sec.home;
        };
        if (std::none_of(rows_.cbegin(), rows_.cend(), inSection)) {
            if (!sec.home.isEmpty() && !studio_) setHome(sec.home, nullptr);
            continue;
        }
        // Before the page exists: a page that shows at once (the current tab) is built right away.
        int available = 0;
        for (int i = 0; i < rows_.size(); ++i) {
            Row &r = rows_[i];
            if (!inSection(r)) continue;
            r.section = index;
            r.last = rows[i].toObject();
            updateRow(r, r.last);  // the row's data; its widgets come with the page
            if (r.available) ++available;
        }
        if (studio_) continue;  // its lists take the rows from here
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        auto *page = new QWidget;
        auto *grid = new QGridLayout(page);
        grid->setContentsMargins(8, 8, 8, 8);
        grid->setHorizontalSpacing(12);
        grid->setVerticalSpacing(0);
        // The (still empty) page goes into the tab widget first and is filled in place, every
        // row widget created as its child. Built detached, each widget was matched against the
        // style sheet up to three times: when its size was asked for, again when the page moved
        // into the scroll area and again when that moved into the tab widget - most of the time
        // this function took.
        scroll->setWidget(page);
        sec.page = page;
        sec.grid = grid;
        page->setProperty("optimizationSection", index);
        page->installEventFilter(this);
        const QString displayGroup = QCoreApplication::translate("OptimizationGroups", group.toUtf8().constData());
        int tab = -1;
        if (sec.home.isEmpty()) {
            tab = groups_->addTab(scroll, displayGroup);
            scroll->setProperty("optimizationGroup", group);
        } else {
            setHome(sec.home, scroll);
        }
        if (tab >= 0) groups_->setTabText(tab, QStringLiteral("%1  %2").arg(displayGroup).arg(available));
    }
    groups_->addTab(buildLaunchPage(), tr("Game Launch"));
    groups_->addTab(new LazyWidget([] { return new BootAdvisor; }), tr("Boot Options"));  // built on first open
    if(!calibrationPage){
        calibrationPage=new LazyWidget([]{
            return new CalibrationReportPage(nullptr,CALIBRATE,[](const QStringList &keys,QObject *context,std::function<void(const QString &)> done){
                privileged::run(helperPath(),QJsonObject{{"op","calibration_park"},{"unpark",QJsonArray::fromStringList(keys)}},context,
                                [done](const privileged::Result &r){done(r.ok()?QString():r.message());});
            });
        });
        calibrationPage->setProperty("calibrationReportTab",true);
    }
    groups_->addTab(calibrationPage,tr("Calibration"));
    if(calibrationSelected)groups_->setCurrentWidget(calibrationPage);
    else if (tabIndex >= 0 && tabIndex < groups_->count()) groups_->setCurrentIndex(tabIndex);
    // Dev aids for screenshots (like CENTURION_TAB): CENTURION_OPT_SUBTAB=N, CENTURION_OPT_LOAD=<preset>.
    if (studio_) {
        studio_->rowsReplaced();
        if (qEnvironmentVariableIsSet("CENTURION_OPT_SUBTAB")) studio_->openSettings(qEnvironmentVariableIntValue("CENTURION_OPT_SUBTAB"));
        if (const QString n = qEnvironmentVariable("CENTURION_OPT_LOAD"); !n.isEmpty()) studio_->openPreset(n);
    }
    if (!studio_ && qEnvironmentVariableIsSet("CENTURION_OPT_SUBTAB")) groups_->setCurrentIndex(qEnvironmentVariableIntValue("CENTURION_OPT_SUBTAB"));
    if (const QString n = qEnvironmentVariable("CENTURION_OPT_LOAD"); !studio_ && !n.isEmpty() && values.isEmpty())
        QTimer::singleShot(0, this, [this, n] { const int i = presetCombo_->findData(n); if (i >= 0) { presetCombo_->setCurrentIndex(i); loadSelected(); } });

    QStringList lost;
    for (const Row &r : rows_) if (previousIdentities.contains(r.key) && previousIdentities.value(r.key)!=r.draftIdentity) {
        if (values.contains(r.key) || uncheckedDrafts.contains(r.key)) lost << r.key;
        values.remove(r.key); uncheckedDrafts.remove(r.key);
    }
    if (studio_) {
        if (!run.isEmpty()) loadRun(run);
        for (auto it = values.constBegin(); it != values.constEnd(); ++it) studio_->stage(it.key(), tuningview::valueText(it.value()));
    } else if (!values.isEmpty() || !run.isEmpty()) {
        // Restores exactly what was checked before the rebuild: no boot-default fill, or a row the
        // user had unchecked would come back checked.
        QJsonObject p{{"values", values}, {"run", run}, {"storage_targets", targets}};
        loadPresetObject(p, nullptr, false);
    }
    for (Row &r : rows_) if (uncheckedDrafts.contains(r.key)) {
        const QString draft = uncheckedDrafts.take(r.key);
        if (validFor(r, draft) && setEditorValue(r, draft)) {
            r.touched = true;
            const QSignalBlocker block(r.include);
            r.include->setChecked(false);
            markRow(r);
        } else lost << r.key;
    }
    for (const QString &key : uncheckedDrafts.keys()) lost << key;
    if (!lost.isEmpty()) showStatus(tr("Some drafts are no longer available or their target changed: %1").arg(lost.join(QStringLiteral(", "))), theme::WARN, 10000);
}

// Experimental: the part of a System tools page a setting belongs to. "" = this list is short enough to stay whole.
QString OptimizeTab::rowPart(const QString &group, const QString &home, const QString &key) {
    const auto starts = [&key](std::initializer_list<const char *> prefixes) {
        return std::any_of(prefixes.begin(), prefixes.end(), [&key](const char *p) { return key.startsWith(QLatin1String(p)); });
    };
    if (home == QLatin1String("network")) {
        if (starts({"net.wifi", "net.mt76", "bt."})) return OptimizeTab::tr("Wi-Fi and Bluetooth");
        if (starts({"net.tcp_rto", "net.tcp_comp", "net.tcp_fin", "net.tcp_keepalive"})) return OptimizeTab::tr("TCP Timers");
        return starts({"net.tcp_"}) ? OptimizeTab::tr("TCP") : OptimizeTab::tr("Queues and Polling");
    }
    if (home == QLatin1String("kernel")) return QCoreApplication::translate("OptimizationGroups", group.toUtf8().constData());
    return {};
}

/// Shows a row that a filter or another tab of its list hides.
void OptimizeTab::revealRow(const Row &r) {
    if (r.filter) r.filter->setCurrentIndex(0);
}

// Builds the row widgets of one page, where buildRows left it empty: on its first show, or when
// something has to check or edit rows on pages nobody opened (buildAllRows). Until then a row is
// data only, never checked or edited.
void OptimizeTab::buildSection(int index) {
    if (index < 0 || index >= sections_.size() || sections_[index].built || (!studio_ && !sections_[index].page)) return;
    sections_[index].built = true;
    if (studio_) { studio_->buildEditors(index); return; }
    QWidget *page = sections_[index].page;
    QGridLayout *grid = sections_[index].grid;
    const QString group = sections_[index].group, home = sections_[index].home;
    auto *filter = new QComboBox(page);
    filter->addItem(tr("All settings"), 0);
    filter->addItem(tr("Selected"), 1);
    filter->addItem(tr("Edited"), 2);
    filter->addItem(tr("Boot differs"), 3);
    filter->addItem(tr("Saved for boot"), 4);
    filter->addItem(tr("Unavailable / unverified"), 5);
    filter->setToolTip(tr("Display filter only. Hidden checked rows remain selected for Apply and Save."));
    filter->setAccessibleName(tr("Setting filter"));
    auto *filterHint = new QLabel(tr("Filtering does not change selection."), page);
    filterHint->setWordWrap(true);
    filterHint->setProperty("role", "muted");
    grid->addWidget(filter, 0, 0, 1, 3);
    grid->addWidget(filterHint, 0, 3, 1, 5);
    connect(filter, &QComboBox::currentIndexChanged, this, [this, filter] {
        for (Row &r : rows_) if (r.filter == filter) updateRowPresentation(r);
    });
    const char *heads[] = {"", "Setting", "Live value", "Boot default", "Saved for boot", "New value", "State", ""};
    for (int c = 0; c < 8; ++c) {
        auto *h = new QLabel(tr(heads[c]), page);
        h->setProperty("role", "muted");
        grid->addWidget(h, 1, c);
    }
    int line = 2;
    QString lastGroup;
    for (Row &r : rows_) {
        if (r.section != index) continue;
        if (!home.isEmpty() && r.group != lastGroup) {  // a System tools page mixes groups: name them
            lastGroup = r.group;
            auto *head = new QLabel(QCoreApplication::translate("OptimizationGroups", r.group.toUtf8().constData()), page);
            head->setProperty("role", "muted");
            grid->addWidget(head, line++, 0, 1, 8);
        }
        r.filter = filter;
        r.grid = grid;
        r.gridLine = line;
        const QString key = r.key;
        r.include = new QCheckBox(page);
        r.include->setToolTip(includeTip(r));
        const QString shown = shortStorageLabel(r.label, r.last);
        r.name = new QLabel((r.risky() || !r.conflict.isEmpty() ? QStringLiteral("⚠ ") : QString()) + shown, page);
        // Fixed-width div: Qt wraps rich-text tooltips to the widget's width by
        // default, which for a short label would squeeze a long explanation into
        // a tall, narrow column. 420px reads as normal paragraphs instead.
        QString tip = QStringLiteral("<div style='max-width:420px;'><b>%1</b><br>%2</div>")
                          .arg(r.key.toHtmlEscaped(), r.help.toHtmlEscaped());
        if (shown != r.label) tip.prepend(r.label.toHtmlEscaped() + QStringLiteral("<br>"));
        if (r.rootOnly) tip += tr("<br><i>The current value can only be read by root.</i>");
        else if (r.debugfs) tip += tr("<br><i>debugfs: current values can only be read by root.</i>");
        if (r.hotplug) tip += tr("<br><i>Hot-plugs CPU cores: applied last and restored first.</i>");
        if (r.risky()) tip += QStringLiteral("<br><span style='color:%1'>%2</span>").arg(theme::WARN, tr("May adversely affect stability, temperature or idle power consumption."));
        if (!r.conflict.isEmpty()) tip += QStringLiteral("<br><span style='color:%1'>%2</span>").arg(theme::WARN, r.conflict.toHtmlEscaped());
        const auto shownValue = [&r](const QString &v) {
            for (const Option &o : std::as_const(r.options)) if (o.value == v) return QCoreApplication::translate("OptimizationOptions", o.label.toUtf8().constData());
            const QByteArray id = r.key.toUtf8();
            bool ok = false;
            const qint64 n = v.toLongLong(&ok);
            return ok && r.kind == QLatin1String("int") ? Int64SpinBox::friendly(n, inBytes(r.key), integerunits::timeUnitForKey({id.constData(), std::size_t(id.size())})) : v;
        };
        if (const QStringList said = effectadvice::lines(r.effects, r.current, shownValue); !said.isEmpty())
            tip += QStringLiteral("<div style='max-width:420px;'><br>%1</div>").arg(said.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
        r.name->setToolTip(tip);
        r.name->setTextFormat(Qt::PlainText);
        r.cur = new QLabel(page);
        r.cur->setMinimumWidth(std::max(72, r.cur->fontMetrics().horizontalAdvance(tr("n/a")) + theme::GAP_XS));
        r.baseline = new QLabel(page);
        r.bootValue = new QLabel(page);
        r.viewState = new QLabel(page);
        for (QLabel *value : {r.baseline, r.bootValue, r.viewState}) {
            value->setTextFormat(Qt::PlainText);
            value->setTextInteractionFlags(Qt::TextSelectableByMouse);
            value->setWordWrap(true);
        }
        r.cur->setTextFormat(Qt::PlainText);
        r.cur->setWordWrap(true);
        r.name->setWordWrap(true);
        r.name->setMinimumWidth(r.name->fontMetrics().horizontalAdvance(QStringLiteral("MMMMMMMMMM")));
        r.cur->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QWidget *editor = makeEditor(r, page);
        editor->setToolTip(tip);
        // Buttons as tall as the editor: a glyph the UI font lacks (ⓘ, ↺) is drawn from a
        // fallback font whose line height can be twice as tall, and that doubled the row.
        const int buttonHeight = editor->sizeHint().height();
        r.revert = new QPushButton("↺", page);
        r.revert->setFixedSize(30, buttonHeight);
        r.revert->setToolTip(tr("Restore this setting's original value"));
        connect(r.revert, &QPushButton::clicked, this, [this, key] { revertRow(key); });
        connect(r.include, &QCheckBox::toggled, this, [this, key] { if (Row *x = row(key)) markRow(*x); applyShadows(); });
        grid->addWidget(r.include, line, 0);
        grid->addWidget(r.name, line, 1);
        grid->addWidget(r.cur, line, 2);
        // One column width for every editor, so the value controls line up.
        editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        editor->setMaximumWidth(340);
        grid->addWidget(r.baseline, line, 3);
        grid->addWidget(r.bootValue, line, 4);
        grid->addWidget(editor, line, 5);
        grid->addWidget(r.viewState, line, 6);
        if (r.storageBound) {
            auto *actions = new QWidget(page);
            auto *buttons = new QHBoxLayout(actions);
            buttons->setContentsMargins(0, 0, 0, 0);
            auto *target = new QToolButton(actions);
            target->setText(QStringLiteral("ⓘ"));
            target->setFixedSize(30, buttonHeight);
            target->setAccessibleName(tr("Verify storage target"));
            target->setToolTip(tr("Verify storage target"));
            buttons->addWidget(target);
            r.target = target;
            buttons->addWidget(r.revert);
            connect(target, &QToolButton::clicked, this, [this, key] {
                const Row *targetRow = row(key);
                if (!targetRow) return;
                QString message = targetRow->label;
                if (readbackStale_ || targetRow->cached || targetRow->storageInstance.isEmpty())
                    message += QStringLiteral("\n\n") + tr("The current storage target could not be verified.");
                else if (targetRow->storageTarget.startsWith(QStringLiteral("session-")))
                    message += tr("\n\nThis target can be verified only for the current boot.");
                else
                    message += tr("\n\nCenturion can verify this target across boots.");
                message += tr("\n\nTo bind an old preset, select the intended device and value, then save the preset again.");
                QMessageBox box(QMessageBox::Information, tr("Verify storage target"), message, QMessageBox::Ok, this);
                box.setTextFormat(Qt::PlainText);
                box.exec();
            });
            grid->addWidget(actions, line, 7);
        } else {
            grid->addWidget(r.revert, line, 7);
        }
        // Zebra stripe behind every other row, so a setting and its editor
        // across the wide gap read as one line. Layout itself is unchanged.
        if (line % 2 == 0) {
            auto *stripe = new QWidget(page);
            r.stripe = stripe;
            stripe->setAttribute(Qt::WA_StyledBackground);
            stripe->setStyleSheet(QStringLiteral("background: rgba(127,127,127,0.09); border-radius: 4px;"));
            stripe->setAttribute(Qt::WA_TransparentForMouseEvents);
            grid->addWidget(stripe, line, 0, 1, 8);
            stripe->lower();
        }
        grid->setRowMinimumHeight(line, editor->sizeHint().height() + 6);  // keeps the old 4px spacing
        ++line;
        updateRow(r, r.last);
    }
    if (group == QLatin1String("Scheduler") && !discovered_.isEmpty()) {
        QStringList items;
        for (const auto &v : discovered_)
            items << QStringLiteral("%1 = %2").arg(v.toObject().value("name").toString(), v.toObject().value("value").toString());
        auto *disc = new QLabel(QCoreApplication::translate("OptimizeTab", "Discovered (not in Centurion's table; shown only, set by hand, not calibrated): ") + items.join(QStringLiteral(", ")), page);
        disc->setWordWrap(true);
        disc->setTextInteractionFlags(Qt::TextSelectableByMouse);
        disc->setProperty("role", "muted");
        grid->addWidget(disc, line++, 0, 1, 8);
    }
    grid->setColumnStretch(1, 2);
    grid->setColumnStretch(5, 2);
    grid->setRowStretch(line, 1);
    // On a page that is showing already the new widgets would appear one event loop pass later.
    if (page->isVisible())
        for (QWidget *w : page->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
            if (!(w->testAttribute(Qt::WA_WState_ExplicitShowHide) && w->isHidden())) w->show();
}

/// The live editor of a setting: a number field or a drop-down. The same one in both looks.
QWidget *OptimizeTab::makeEditor(Row &r, QWidget *page) {
    const QString key = r.key;
    QWidget *editor;
    if (r.kind == "int") {
        r.spin = new Int64SpinBox(page);
        if (inBytes(key))
            r.spin->enableByteUnits();
        else {
            const auto utf8 = key.toUtf8();
            const auto unit = integerunits::timeUnitForKey({utf8.constData(), static_cast<std::size_t>(utf8.size())});
            if (unit != integerunits::TimeUnit::None) r.spin->enableTimeUnits(unit);
        }
        r.spin->setClampAbove(clampsAbove(r));
        r.spin->setMinimumWidth(120);
        r.spin->setAccelerated(true);
        // Keyboard tracking off means valueChanged only fires on Enter/focus-out,
        // not per keystroke - correct for the wheel/arrow case, but it left a gap
        // while typing: the 4s poll could overwrite whatever partial number was
        // on screen before a signal ever told us the row was touched. hasFocus()
        // closes that gap without touching on every keystroke.
        r.spin->setKeyboardTracking(false);
        editor = r.spin;
        connect(r.spin, &Int64SpinBox::valueChanged, this, [this, key] {
            if (Row *x = row(key); x && studio_) { studio_->edited(*x); return; }
            if (Row *x = row(key)) { x->touched = true; x->include->setChecked(true); markRow(*x); }
            applyShadows();
        });
        // valueChanged doesn't fire if focus is lost without the number actually
        // changing (e.g. typed it, then re-typed the same value) - editingFinished
        // still does, and touched must be true the moment focus leaves or the next
        // poll's updateRow (midEdit now false) would treat it as never-edited.
        connect(r.spin, &Int64SpinBox::editingFinished, this, [this, key] {
            if (Row *x = row(key)) x->touched = !studio_ || differs(*x);
        });
    } else {
        r.combo = new pageparts::Choice(page);
        r.combo->setMinimumWidth(120);
        r.combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        editor = r.combo;
        connect(r.combo, &QComboBox::activated, this, [this, key] {
            if (Row *x = row(key); x && studio_) { studio_->edited(*x); return; }
            if (Row *x = row(key)) { x->touched = true; x->include->setChecked(!editorValue(*x).isEmpty()); markRow(*x); }
            applyShadows();
        });
    }
    return editor;
}

void OptimizeTab::buildAllRows() {
    for (int i = 0; i < sections_.size(); ++i) buildSection(i);
}

QString OptimizeTab::includeTip(const Row &r) const {
    return r.shadowedBy.isEmpty() ? tr("Include in Apply, Save and boot preset")
                                  : tr("Controlled by \"%1\" while that row is checked; uncheck it to set this one").arg(r.shadowedBy);
}

void OptimizeTab::updateRow(Row &r, const QJsonObject &o) {
    const QString oldCurrent = r.current;
    const QString oldEditor = editorValue(r);
    const QString instance = o.value("storage_instance").toString();
    const QString identity = draftidentity::identity(r.key, r.storageBound ? o.value("storage_instance") : o.value("draft_identity"));
    r.storageInstance = instance;
    r.storageTarget = o.value("storage_target").toString();
    const bool deviceLabel = o.contains("base_label") || r.key.startsWith(QStringLiteral("blk.nvme"));
    const QString label = deviceLabel ? tuningRowLabel(o) : QString();
    const bool targetChanged = ((!r.draftIdentity.isEmpty() || r.touched) && r.draftIdentity != identity)
        || (r.key.startsWith(QStringLiteral("f2fs.")) && !label.isEmpty() && label != r.label);
    r.draftIdentity = identity;
    r.conflict = o.value("conflict").toString();
    if (deviceLabel) {
        if (!label.isEmpty() && label!=r.label) { r.label=label; if (r.name) r.name->setText((r.risky() || !r.conflict.isEmpty()?QStringLiteral("⚠ "):QString())+shortStorageLabel(label, o)); }
    }
    if (targetChanged) {
        // A numbered device slot must not retain an edit for its predecessor.
        const QSignalBlocker blocker(r.include);
        if (r.spin) { const QSignalBlocker b(r.spin); r.spin->clearFocus(); }
        if (r.combo) { const QSignalBlocker b(r.combo); r.combo->clearFocus(); }
        r.touched = false;
        if (r.include) r.include->setChecked(false);
    }
    r.available = o.value("available").toBool();
    r.cached = o.value(QStringLiteral("gui_cached")).toBool();
    r.current = o.value("current").isNull() ? QString() : o.value("current").toString();
    r.min = o.value("min").toVariant().toLongLong();
    r.max = o.value("max").toVariant().toLongLong();
    if (o.contains("help") || o.contains("risk")) readFacts(r, o);
    if (const QJsonValue v = r.limits.value("min"); v.isDouble()) r.min = std::max(r.min, v.toInteger());
    if (const QJsonValue v = r.limits.value("max"); v.isDouble()) r.max = std::min(r.max, v.toInteger());
    QList<Option> opts;
    for (const auto &v : o.value("options").toArray())
        opts.append({v.toObject().value("value").toString(), v.toObject().value("label").toString()});
    if (r.kind == "bool") opts = {{"1", "enabled"}, {"0", "disabled"}};
    if (!r.include) {  // page not built yet: the data only (the combo branch below keeps the options)
        if (r.kind != "int") r.options = opts;
        // What the row's widgets start from when the page is opened: the latest answer, not the first.
        if (studio_) for (auto it = o.constBegin(); it != o.constEnd(); ++it) r.last.insert(it.key(), it.value());
        return;
    }

    const bool rootOnly = r.available && r.current.isEmpty() && r.debugfs;
    if (r.cur) {
        r.cur->setText(!r.available ? tr("n/a") : rootOnly ? tr("root only")
                                    : r.kind == "bool" ? (r.current == "1" ? tr("enabled") : r.current == "0" ? tr("disabled") : r.current)
                                    : QCoreApplication::translate("OptimizationOptions", r.current.toUtf8().constData()));
        // Show the separate persistent boot value next to the live readback without
        // turning the Apply checkbox into a misleading boot-enabled indicator.
        const QJsonValue bootRaw = boot_.value(QStringLiteral("values")).toObject().value(r.key);
        const QString bootExpected = bootRaw.isString() ? bootRaw.toString()
                                   : bootRaw.isDouble() ? QString::number(bootRaw.toVariant().toLongLong()) : QString();
        const bool bootDiffers = !readbackStale_ && !r.cached && r.available && !rootOnly && !r.current.isEmpty()
                               && !bootExpected.isEmpty() && bootExpected != r.current;
        theme::setLiveSheet(r.cur, [bootDiffers, readable=r.available && !rootOnly] { return QStringLiteral("color:%1; background:transparent;")
                                .arg(bootDiffers ? theme::WARN : readable ? theme::FG_DIM : theme::MUTED); });
    }
    QString liveTip = r.available ? tr("%1 file(s)").arg(o.value("files").toInt())
                                  : tr("Not present on this kernel/hardware");
    if (r.available && o.value("zone_reclaim_off").toBool()) {
        if (r.cur) r.cur->setText(tr("%1 (inactive)").arg(r.current));
        liveTip += QLatin1Char('\n') + tr("Local reclaim is off (zone_reclaim_mode = 0). This threshold has no effect.");
    }
    if (const auto irqs = o.value("irqs").toObject(); irqs.value("kept").toInt() > 0) {
        const int kept = irqs.value("kept").toInt(), movable = irqs.value("movable").toInt();
        liveTip += QLatin1Char('\n') + (movable ? tr("%1 of %2 interrupts can be moved. The kernel places the other %3 itself; that is no error.").arg(movable).arg(movable + kept).arg(kept)
                                                : tr("None of the %1 interrupts can be moved: the kernel places them itself.").arg(kept));
        if (r.key.startsWith(QLatin1String("irq.nvme"))) liveTip += QLatin1Char(' ') + tr("They belong to the disk queues and answer on the core that asked for the data.");
    }
    if (r.available && o.value("pressure_denom").isDouble() && !r.current.isEmpty())
        liveTip += QLatin1Char('\n') + tr("VFS cache pressure ratio %1 / %2").arg(r.current).arg(o.value("pressure_denom").toInteger());
    if (r.available && o.contains("gc_context")) {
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
    if (r.available && o.contains("npu")) {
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
    r.liveTip = liveTip;
    if (r.cur) r.cur->setToolTip(liveTip);

    // Keep a user edit; otherwise follow the live value. A spin box mid-edit
    // (has focus, keyboard tracking off so no valueChanged yet) is left alone
    // outright - re-syncing its range/value while someone is still typing a
    // 7-digit kHz number is what let the periodic poll stomp on it before.
    const bool midEdit = !targetChanged && r.spin && r.spin->hasFocus();
    if (r.current == MIXED) r.open = false;
    const QString want = (r.touched || midEdit) ? oldEditor : r.open ? MIXED : r.current;
    if (r.combo) {
        const bool offered = std::any_of(opts.begin(), opts.end(), [&](const Option &x) { return x.value == r.current; });
        // What the drop-down offers besides values: the state it is in, "mixed" for a row with narrower ones, its stock.
        QList<Option> before, after;
        const bool parts = studio_ && !narrower(r.key).isEmpty();
        const QString oneByOne = tr("Mixed · one by one");
        if (studio_ && !offered && !r.current.isEmpty())
            before << Option{r.current, r.current == MIXED && parts ? oneByOne : QCoreApplication::translate("OptimizationOptions", r.current.toUtf8().constData())};
        // A live state that is not a choice (mixed, "offline 8-15", "4000 kHz"): shown, not applicable.
        else if (!offered) before << Option{QString(), r.current.isEmpty() ? QStringLiteral("—") : QStringLiteral("— (%1)").arg(r.current)};
        if (parts && r.current != MIXED) after << Option{MIXED, oneByOne};
        if (studio_ && ownStock(r)) after << Option{STOCK, tr("Stock · each its own")};
        QStringList extras;
        for (const auto &x : before + after) extras << x.value;
        extras += r.off;
        bool same = r.options.size() == opts.size() && r.combo->property("extras").toStringList() == extras;
        for (int i = 0; same && i < opts.size(); ++i) same = r.options[i].value == opts[i].value;
        r.options = opts;
        const QSignalBlocker b(r.combo);
        if (!same || r.combo->count() == 0 || oldCurrent != r.current) {
            r.combo->clear();
            for (const Option &x : std::as_const(before)) r.combo->addItem(x.label, x.value);
            for (const Option &x : opts) r.combo->addItem(QCoreApplication::translate("OptimizationOptions", x.label.toUtf8().constData()), x.value);
            for (const Option &x : std::as_const(after)) r.combo->addItem(x.label, x.value);
            // Known, but not taken by this kernel: named, so that nobody looks for it in vain.
            for (const QString &v : std::as_const(r.off)) {
                r.combo->addItem(tr("%1 · not on this kernel").arg(QCoreApplication::translate("OptimizationOptions", v.toUtf8().constData())));
                if (auto *model = qobject_cast<QStandardItemModel *>(r.combo->model())) model->item(r.combo->count() - 1)->setEnabled(false);
            }
            r.combo->setProperty("extras", extras);
        }
        if (!setEditorValue(r, want)) {
            if (r.touched && !want.isEmpty()) {
                // The user's choice is not offered right now (e.g. the CCD it
                // parks is offline, so sysfs no longer describes it). Keep it
                // instead of silently falling back to a value-less placeholder,
                // which Save then dropped without a word.
                r.combo->addItem(tr("%1  (not offered right now)").arg(want), want);
                setEditorValue(r, want);
            } else {
                setEditorValue(r, r.current);
            }
        }
    } else if (r.spin) {
        if (midEdit) {
            // Still typing: don't touch range or value, just let the row's
            // "current" and availability update underneath for when they blur out.
        } else {
            const QSignalBlocker b(r.spin);
            r.spin->setUnit(r.unit);
            r.spin->setRange(r.min, r.max);
            if (!setEditorValue(r, want)) setEditorValue(r, r.current);
        }
    }
    if (r.revert) r.revert->setVisible(state_.value("keys").toArray().contains(r.key));
    for (QWidget *w : {static_cast<QWidget *>(r.include), static_cast<QWidget *>(r.name), static_cast<QWidget *>(r.combo),
                       static_cast<QWidget *>(r.spin)})
        if (w) w->setEnabled(editable(r));
    if (!r.available) r.include->setChecked(false);
    if (studio_ && (r.include->isChecked() || r.touched) && !differs(r)) {  // what waited is in place now
        const QSignalBlocker b(r.include);
        r.include->setChecked(false);
        r.touched = false;
    }
    markRow(r);
}

/// Studio collects edits while the window is locked and asks for the PIN when they are applied.
bool OptimizeTab::editable(const Row &r) const {
    return (studio_ || unlock::Manager::instance().unlocked()) && r.available && r.shadowedBy.isEmpty();
}

/// A plain number from 0 to 255 for an EPP row whose driver takes numbers (it then offers the steps in between).
static bool rawEpp(const auto &r, const QString &v) {
    if (r.kind != QLatin1String("choice") || !r.key.startsWith(QLatin1String("cpu.epp"))
        || std::none_of(r.options.begin(), r.options.end(), [](const auto &o) { return o.value == QLatin1String("64"); })) return false;
    bool ok = false;
    const uint n = v.toUInt(&ok);
    return ok && n <= 255 && QString::number(n) == v;
}

bool OptimizeTab::validFor(const Row &r, const QString &v) {
    if (v.isEmpty() || !r.available) return false;
    if (r.kind == "int") {
        bool ok = false;
        const qint64 n = v.toLongLong(&ok);
        return ok && n >= r.min && (n <= r.max || clampsAbove(r));
    }
    if (r.kind == "bool") return v == "1" || v == "0";
    // debugfs choice rows are Fixed lists; the kernel has the last word.
    return std::any_of(r.options.begin(), r.options.end(), [&](const Option &o) { return o.value == v; }) || rawEpp(r, v);
}

QStringList OptimizeTab::narrower(const QString &key) const {
    QStringList out;
    // The byte and the percent form of a limit are two ways to say one thing, not a whole and its parts.
    if (key.startsWith(QLatin1String("vm."))) return out;
    for (const auto &family : tuneplan::families(shadows_, refines_)) {
        if (family.global != key || family.when.isString()) continue;
        for (const Row &r : rows_) if (r.available && family.keys.contains(r.key)) out << r.key;
    }
    return out;
}

bool OptimizeTab::ownStock(const Row &r) const {
    return held(r.key) && state_.value("originals").toObject().value(r.key).isUndefined() && baselineValues_.value(r.key).isUndefined();
}

QString OptimizeTab::editorValue(const Row &r) const {
    if (r.spin && r.spin->hasWord()) return r.spin->word();
    if (r.spin) return QString::number(r.spin->value());
    if (r.combo) return r.combo->currentData().toString();
    return {};
}

/// Legacy "cache"/"frequency" (older presets, built-ins) → the CCD they are here.
QString OptimizeTab::canonicalCcd(const QString &v) const {
    if (v == QLatin1String("cache") || v == QLatin1String("frequency")) {
        const int i = topology_.value(v == QLatin1String("cache") ? "cache_ccd" : "frequency_ccd").toInt(-1);
        if (i >= 0) return QStringLiteral("ccd%1").arg(i);
    }
    return v;
}

bool OptimizeTab::setEditorValue(Row &r, const QString &v0) {
    const QString v = r.combo && ccdRole(r.key) ? canonicalCcd(v0) : v0;
    if (r.spin) {
        bool ok = false;
        const qint64 n = v.toLongLong(&ok);
        const QSignalBlocker b(r.spin);
        if (studio_ && !ok && (v == STOCK || v == r.current)) {  // no number: shown as it is, until one is chosen
            r.spin->setWord(v, v == STOCK ? tr("Stock") : v.isEmpty() ? QStringLiteral("—") : QCoreApplication::translate("OptimizationOptions", v.toUtf8().constData()));
            return true;
        }
        if (!ok || n < r.min || (n > r.max && !clampsAbove(r))) return false;
        r.spin->setValue(n);
        return true;
    }
    if (r.combo) {
        const QSignalBlocker b(r.combo);
        int i = r.combo->findData(v);
        if (i < 0 && rawEpp(r, v)) { i = r.combo->count(); r.combo->addItem(v, v); }
        if (i < 0) return false;
        r.combo->setCurrentIndex(i);
        return true;
    }
    return false;
}

bool OptimizeTab::differs(const Row &r) const {
    const QString v = editorValue(r);
    return r.available && !v.isEmpty() && v != r.current;
}

void OptimizeTab::markRow(Row &r) {
    if (studio_) { studio_->rowChanged(r); return; }
    if (!r.name) return;
    const bool pending = r.include->isChecked() && differs(r);
    const char *color = !r.available || !r.shadowedBy.isEmpty() ? theme::MUTED : pending ? theme::ACCENT : r.risky() ? theme::WARN : theme::FG;
    theme::setLiveSheet(r.name, [color, pending] { return QStringLiteral("color:%1; background:transparent;%2").arg(color, pending ? " font-weight:600;" : ""); });
    updateRowPresentation(r);
}

void OptimizeTab::updateRowPresentation(Row &r) {
    if (!r.bootValue || !r.baseline || !r.viewState) return;
    const QJsonObject saved = boot_.value(QStringLiteral("values")).toObject();
    const QString boot = tuningview::valueText(saved.value(r.key));
    const QString baseline = tuningview::valueText(baselineValues_.value(r.key));
    const auto match = tuningview::bootMatch(saved.contains(r.key), r.available && !r.cached && !readbackStale_, r.current, boot);
    using tuningview::BootMatch;
    r.baseline->setText(baseline.isEmpty() ? QStringLiteral("—") : baseline);
    r.baseline->setToolTip(tr("Boot guard snapshot, not a factory default or a restore-original value."));
    r.bootValue->setText(boot.isEmpty() ? QStringLiteral("—") : boot);
    r.bootValue->setToolTip(tr("Saved configuration only; does not prove the boot service ran."));
    QStringList state;
    if (readbackStale_) state << tr("Stale readback");
    if (!r.available) state << tr("Unavailable");
    else if (r.cached) state << tr("Cached readback");
    else if (r.current.isEmpty()) state << tr("Unreadable");
    if (match == BootMatch::Matches) state << tr("Boot matches");
    else if (match == BootMatch::Different) state << tr("Boot differs");
    else if (match == BootMatch::Unknown) state << tr("Boot unverified");
    if (!r.shadowedBy.isEmpty()) state << tr("Covered by %1").arg(r.shadowedBy);
    if (r.include && r.include->isChecked()) state << tr("Selected");
    if (r.touched && differs(r)) state << tr("Edited");
    r.viewState->setText(state.isEmpty() ? QStringLiteral("—") : state.join(QStringLiteral(" · ")));
    const bool different=match == BootMatch::Different;
    const bool unknown=readbackStale_ || r.cached || !r.available || r.current.isEmpty();
    theme::setLiveSheet(r.bootValue, [different] { return QStringLiteral("color:%1; background:transparent;").arg(different ? theme::WARN : theme::FG_DIM); });
    theme::setLiveSheet(r.viewState, [warn=different || readbackStale_] { return QStringLiteral("color:%1; background:transparent;").arg(warn ? theme::WARN : theme::FG_DIM); });
    theme::setLiveSheet(r.cur, [unknown, different] { return QStringLiteral("color:%1; background:transparent;").arg(unknown ? theme::MUTED : different ? theme::WARN : theme::FG_DIM); });
    r.cur->setAccessibleDescription(readbackStale_ ? tr("Stale readback") : r.cached ? tr("Cached readback") : QString());
    if (r.filter && r.grid && r.gridLine >= 0) {
        bool visible = true;
        switch (r.filter->currentData().toInt()) {
        case 1: visible = r.include->isChecked(); break;
        case 2: visible = r.touched && differs(r); break;
        case 3: visible = match == BootMatch::Different; break;
        case 4: visible = saved.contains(r.key); break;
        case 5: visible = !r.available || r.current.isEmpty() || readbackStale_ || r.cached; break;
        default: break;
        }
        // Filtering only affects presentation; do not toggle include or change an editor.
        // Keep a focused editor visible until the next refresh to avoid losing typed input.
        if ((r.spin && r.spin->hasFocus()) || (r.combo && r.combo->hasFocus())) visible = true;
        QWidget *editor = r.spin ? static_cast<QWidget *>(r.spin) : static_cast<QWidget *>(r.combo);
        r.grid->setRowMinimumHeight(r.gridLine, visible && editor ? editor->sizeHint().height() + 6 : 0);
        for (QWidget *widget : {static_cast<QWidget *>(r.include), static_cast<QWidget *>(r.name),
                               static_cast<QWidget *>(r.cur), static_cast<QWidget *>(r.baseline),
                               static_cast<QWidget *>(r.bootValue), static_cast<QWidget *>(r.viewState), editor})
            if (widget) widget->setVisible(visible);
        r.revert->setVisible(visible && state_.value("keys").toArray().contains(r.key));
        if (r.stripe) r.stripe->setVisible(visible);
        if (r.target) r.target->setVisible(visible);
    }
}

void OptimizeTab::setReadbackStale(bool stale) {
    readbackStale_ = stale;
    updateHomeBootStatuses();
}

QString OptimizeTab::changePreview(const QJsonObject &values, bool forBoot) const {
    QStringList lines;
    const QJsonObject saved = boot_.value(QStringLiteral("values")).toObject();
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        QString previous;
        for (const Row &r : rows_) if (r.key == it.key()) {
            if (forBoot) previous = tuningview::valueText(saved.value(r.key));
            else if (!readbackStale_ && !r.cached && r.available) previous = r.current;
            break;
        }
        lines << QStringLiteral("%1: %2 → %3").arg(it.key(), previous.isEmpty() ? tr("Unknown / not saved") : previous, tuningview::valueText(it.value()));
    }
    if (forBoot) for (auto it = saved.constBegin(); it != saved.constEnd(); ++it)
        if (!values.contains(it.key())) lines << tr("%1: removed from boot preset").arg(it.key());
    return lines.join(QLatin1Char('\n'));
}

bool OptimizeTab::wouldShadow(const QString &key, const QString &value, const QSet<QString> &keys) const {
    for (const QJsonValue &v : shadows_) {
        const QJsonObject s = v.toObject();
        if (s.value("global").toString() != key) continue;
        if (s.value("when").isString() && s.value("when").toString() != value) continue;
        for (const QJsonValue &k : s.value("keys").toArray()) if (keys.contains(k.toString())) return true;
    }
    return false;
}

void OptimizeTab::applyShadows() {
    QHash<QString, QString> by;  // shadowed key -> label of the global row
    for (const QJsonValue &v : shadows_) {
        const QJsonObject s = v.toObject();
        const Row *g = row(s.value("global").toString());
        if (!g || !g->include || !g->include->isChecked() || !g->available) continue;
        const QString val = editorValue(*g);
        if (val.isEmpty() || (s.value("when").isString() && s.value("when").toString() != val)) continue;
        for (const QJsonValue &k : s.value("keys").toArray()) by.insert(k.toString(), studio_ && !knobcatalog::title(g->key).isEmpty() ? knobcatalog::title(g->key) : g->label);
    }
    for (Row &r : rows_) {
        const QString was = r.shadowedBy;
        r.shadowedBy = by.value(r.key);
        if (!r.include || r.shadowedBy == was) continue;
        if (!r.shadowedBy.isEmpty()) {
            const QSignalBlocker b(r.include);
            r.include->setChecked(false);
            if (studio_) { r.touched = false; setEditorValue(r, r.current); }
        }
        for (QWidget *w : {static_cast<QWidget *>(r.include), static_cast<QWidget *>(r.name), static_cast<QWidget *>(r.combo),
                           static_cast<QWidget *>(r.spin)})
            if (w) w->setEnabled(editable(r));
        r.include->setToolTip(includeTip(r));
        markRow(r);
    }
}

OptimizeTab::Row *OptimizeTab::row(const QString &key) {
    for (Row &r : rows_) if (r.key == key) return &r;
    return nullptr;
}

void OptimizeTab::updateStateBanner() {
    if (studio_) {
        active_ = state_.value("active").toBool();
        loadGameRun();
        studio_->refreshed();
        return;
    }
    auto *frame = banner_->parentWidget();
    const char *accent = theme::OK;
    if (helperMissing_) {
        accent = theme::DANGER;
        banner_->setText(tr("tune-helper is not installed"));
        bannerDetail_->setText(tr("Expected at %1. Run install.sh (or the ebuild) to install the helpers.").arg(helperPath()));
    } else if (state_.value("unknown").toBool()) {
        accent = theme::DANGER;
        banner_->setText(tr("Optimization recovery state unknown"));
        bannerDetail_->setTextFormat(Qt::PlainText);
        bannerDetail_->setText(tr("The helper could not read the saved originals. Do not assume the system is at its original values."));
    } else if (state_.value("active").toBool()) {
        accent = theme::WARN;
        const int games = state_.value("refcount").toInt();
        const QString src = state_.value("source").toString();
        const QString preset = state_.value("preset").toString();
        banner_->setText(games > 0 ? tr("Game mode active — %1 game(s) running").arg(games)
                                   : src == "boot" ? tr("Boot preset active") : tr("Tuning active"));
        QString part;
        if (isolation_.value("active").toBool())
            part = tr("\nGame CPU partition: CPUs %1 (%2 process(es)) — the rest of the system runs on the other CCD.")
                       .arg(isolation_.value("cpus").toString()).arg(isolation_.value("procs").toInt());
        else if (games > 0 && isolation_.value("unsupported").isString())
            part = tr("\nNo game CPU partition: %1").arg(isolation_.value("unsupported").toString());
        const QJsonObject l3 = isolation_.value("l3").toObject();
        if (l3.value("active").toBool()) {
            part += tr("\nGame L3 cache group: %1 thread(s)").arg(l3.value("threads").toInt());
            if (l3.value("llc_occupancy_kib").isDouble())
                part += tr(", %1 MiB of cache in use").arg(qRound64(l3.value("llc_occupancy_kib").toDouble() / 1024.0));
            if (l3.value("mbm_total_mib").isDouble())
                part += tr(", %1 MiB memory traffic since it started").arg(qRound64(l3.value("mbm_total_mib").toDouble()));
            part += QLatin1Char('.');
        }
        bannerDetail_->setText(tr("%1%2 setting(s), %3 file(s) with saved originals. Restoring writes them back.%4")
            .arg(preset.isEmpty() ? QString() : tr("Preset \"%1\" · ").arg(preset))
            .arg(state_.value("keys").toArray().size()).arg(state_.value("saved_files").toInt()).arg(part));
    } else {
        banner_->setText(tr("System at its original values"));
        bannerDetail_->setText(tr("Nothing changed by Centurion is in effect. Every change you apply is recorded and reversible."));
    }
    if (!startupDraftNotice_.isEmpty()) bannerDetail_->setText(bannerDetail_->text() + QLatin1Char('\n') + startupDraftNotice_);
    active_ = state_.value("active").toBool();
    theme::setLiveSheet(frame, [accent] { return theme::banner(accent, QStringLiteral("#tuneBanner")); });
    theme::setLiveSheet(banner_, [accent] { return QStringLiteral("font-weight:600; background:transparent; color:%1;").arg(accent); });
    restoreBtn_->setEnabled(active_ && !busy_);

    const QString bootName = boot_.value("preset").toString();
    const int bootCount = boot_.value("values").toObject().size();
    bootLabel_->setText(boot_.isEmpty() ? tr("No boot preset")
                        : tr("⏻ Boot: \"%1\" · %2 setting(s)")
                              .arg(bootName.isEmpty() ? tr("unnamed") : bootName).arg(bootCount));
    bootLabel_->setToolTip(QCoreApplication::translate("OptimizeTab", "Applied by the centurion-tune OpenRC service. Enable it once with:\n    rc-update add centurion-tune boot"));
    bootClear_->setEnabled(!boot_.isEmpty() && !busy_);
}

// ── presets ─────────────────────────────────────────────────────────────────

QStringList OptimizeTab::presetNames() const {
    QStringList out;
    for (const Builtin &b : BUILTINS) if (builtinForThisCpu(b)) out << QString::fromLatin1(b.name);
    QStringList user = QDir(presetsDir()).entryList({"*.json"}, QDir::Files, QDir::Name);
    for (QString &s : user) { s.chop(5); if (validPresetName(s) && !out.contains(s)) out << s; }
    return out;
}

QJsonObject OptimizeTab::presetObject(const QString &name) {
    if (!validPresetName(name)) return {};
    const QString file = presetsDir() + '/' + name + ".json";
    if (QFile::exists(file)) {
        // Saved from the live readback by an earlier version: "mixed" is no value, the narrower rows carry them.
        QJsonObject preset = readJsonFile(file);
        if (preset.value("values").isObject()) preset["values"] = tuneplan::withoutSummaries(preset.value("values").toObject());
        return preset;
    }
    if (const Builtin *b = builtin(name)) return builtinObject(*b);
    return {};
}

QString OptimizeTab::approvalBadge(const QString &name, bool *fresh) const {
    *fresh = false;
    if (!storeHas(name)) return {};
    QByteArray bytes;
    *fresh = storeFresh(name, presetObject(name), &bytes);
    const auto status = presetapprovals::status(name, bytes);
    return status == presetapprovals::CopyStatus::Unknown ? tr("Approval status unknown")
        : *fresh && status == presetapprovals::CopyStatus::Current ? tr("Approved") : tr("Approval needs review");
}

QString OptimizeTab::presetNote(const QString &name, bool *approved) const {
    const QString badge = approvalBadge(name, approved);
    if (!*approved) return badge.isEmpty() ? tr("Never approved") : badge;
    return builtin(name) && QFile::exists(presetsDir() + '/' + name + ".json") ? tr("Edited") : QString();
}

QString OptimizeTab::presetDisplayName(const QString &name, bool *approved) const {
    const bool saved = QFile::exists(presetsDir() + '/' + name + ".json");
    QString label = (builtin(name) && !saved ? QStringLiteral("◆ ") : QString()) + name;
    if (builtin(name) && saved) label += QStringLiteral("  (edited)");
    bool fresh = false;
    if (const QString badge = approvalBadge(name, &fresh); !badge.isEmpty()) label.prepend(QStringLiteral("[%1]  ").arg(badge));
    if (approved) *approved = fresh;
    return saved ? presetstorage::label(label) : label;
}

QList<presetapprovals::Waiting> OptimizeTab::waitingApprovals(const QMap<QString, QStringList> &sceneUse) const {
    using presetapprovals::Waiting;
    QList<Waiting> out;
    const auto outdated = presetapprovals::notCurrent();
    const QString game = gamePreset();
    QStringList names = presetNames();
    for (const auto &name : outdated) if (!names.contains(name)) names << name;  // only the approved copy is left
    for (const auto &name : names) {
        const auto preset = presetObject(name);
        const bool stored = storeHas(name), used = sceneUse.contains(name) || name == game;
        if (!stored && !used && !QFile::exists(presetsDir() + '/' + name + ".json")) continue;
        if (preset.value("values").toObject().isEmpty() && !outdated.contains(name)) continue;  // nothing to approve
        if (storeFresh(name, preset)) continue;
        QString why = tr("Never approved");
        if (stored) {
            why = presetapprovals::reason(name);
            if (why.isEmpty()) why = tr("Changed since it was approved");
        }
        QStringList users;
        if (name == game) users << tr("Game launches");
        for (const auto &scene : sceneUse.value(name)) users << tr("Scene %1").arg(scene);
        out.append({Waiting::Preset, name, why, users.join(QStringLiteral(", ")), !preset.value("values").toObject().isEmpty()});
    }
    // Startup applies a copy of its own, which approving the preset again does not renew.
    const auto boot = presetapprovals::boot();
    if (!boot.set) return out;
    QString why = boot.reason;
    if (why.isEmpty() && storeFresh(boot.preset, presetObject(boot.preset))) {
        const auto approved = readJsonFile(storeFile(boot.preset)).value("values").toObject();
        const auto startup = readJsonFile(QStringLiteral("/etc/centurion/tune-boot.json")).value("values").toObject();
        QStringList keys;
        // Rows only the startup copy has were added to it on purpose (setBoot from a page).
        for (auto it = approved.begin(); it != approved.end(); ++it) if (startup.value(it.key()) != it.value()) keys << it.key();
        if (!keys.isEmpty()) why = tr("Startup still uses other values than the approved preset for: %1").arg(keys.join(QStringLiteral(", ")));
    }
    if (!why.isEmpty()) out.append({Waiting::Startup, boot.preset.isEmpty() ? tr("unnamed") : boot.preset, why, tr("Startup")});
    return out;
}

void OptimizeTab::reviewPreset(const QString &name) {
    if (name.isEmpty() || !presetNames().contains(name)) {
        showStatus(tr("This preset is no longer available."), theme::WARN);
        return;
    }
    if (studio_) studio_->openPreset(name);
    else reloadPresets(name);
}

void OptimizeTab::setPresetApprovalCheck(bool running, bool complete) {
    presetApprovalCheck_->setEnabled(!running);
    const QString text = running ? tr("Checking preset approvals…")
        : complete ? tr("Recheck preset approvals") : tr("Approval status unknown. Recheck");
    presetApprovalCheck_->setText(text);
    if (studio_ && presetApprovalCheck_->property("userRequested").toBool()) {
        if (running) studio_->say(text, theme::MUTED, 0);
        else {
            presetApprovalCheck_->setProperty("userRequested", false);
            studio_->say(complete ? tr("Approval check finished. Review the status of the selected preset.")
                                  : tr("Some approvals could not be checked. Try again."),
                         complete ? theme::OK : theme::WARN, 10000);
        }
    }
    if (!running) {
        reloadPresets({}, true);
        if (studio_) studio_->refreshed();
    }
}

void OptimizeTab::reloadPresets(const QString &select, bool poll) {
    // The periodic describe refresh leaves an open drop-down alone (clearing
    // the model closed it under the cursor).
    if (poll && presetCombo_->view()->isVisible()) return;
    const QString keep = select.isEmpty() ? presetCombo_->currentData().toString() : select;
    const QString game = gamePreset(), bootName = boot_.value("preset").toString();
    const bool unlocked = unlock::Manager::instance().unlocked();
    struct Item { QString label, name; bool enabled; };
    QList<Item> items;
    auto *model = qobject_cast<QStandardItemModel *>(presetCombo_->model());
    for (const QString &n : presetNames()) {
        bool approved = false;
        QString label = presetDisplayName(n, &approved);
        if (n == game) label += "  ★";
        if (!bootName.isEmpty() && n == bootName) label += "  ⏻";
        items.append({label, n, unlocked || approved});
    }
    if (poll) {
        // Only refill when a name or marker changes, including changes made outside this tab.
        bool same = presetCombo_->count() == items.size();
        for (int i = 0; same && i < items.size(); ++i)
            same = presetCombo_->itemText(i) == items[i].label && presetCombo_->itemData(i).toString() == items[i].name
                && model->item(i)->isEnabled() == items[i].enabled;
        if (same) return;
    }
    {
        const QSignalBlocker b(presetCombo_);
        presetCombo_->clear();
        int current = -1;
        for (const auto &[label, name, enabled] : items) {
            const int index = presetCombo_->count();
            presetCombo_->addItem(label, name);
            model->item(index)->setEnabled(enabled);
            if (enabled && name == keep) current = index;
        }
        presetCombo_->setCurrentIndex(current);
    }
    Q_EMIT presetCombo_->currentIndexChanged(presetCombo_->currentIndex());
}

QString OptimizeTab::draftFingerprint() const {
    const QString machine = diagsrc::read(QStringLiteral("/etc/machine-id"), 128);
    if (machine.isEmpty() || topology_.isEmpty()) return {};
    return QString::fromLatin1(QCryptographicHash::hash(machine.toUtf8() + '\n' + QJsonDocument(topology_).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}

/// Studio: what waited on the page when the program was closed. Not the draft somebody saved by hand in Classic.
QString OptimizeTab::draftFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/optimization-waiting-v1.json");
}

static QString draftPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/optimization-draft-v1.json");
}

void OptimizeTab::restoreStartupDraft() {
    startupDraftChecked_=true;
    if(!QSettings().value(QStringLiteral("optimization/restore_draft_on_start"),false).toBool())return;
    if(!QFileInfo::exists(draftPath()))return;
    const auto record=draftidentity::record(draftidentity::snapshot(draftPath())); const auto fingerprint=draftFingerprint();
    if(!draftidentity::validRecord(record,fingerprint)) {
        startupDraftNotice_=tr("Saved startup draft is damaged or incompatible. No editors changed.");return;
    }
    const auto values=record.value("values").toObject();
    if(values.size()>512){startupDraftNotice_=tr("Draft exceeds the setting limit.");return;}
    buildAllRows();
    const auto bootValues=boot_.value("values").toObject(); int restored=0,skipped=0; QStringList mismatch;
    for(auto it=values.constBegin();it!=values.constEnd();++it){
        auto *r=row(it.key()); const auto saved=it.value().toObject(); const auto value=saved.value("draft").toString();
        if(!r||!draftidentity::compatible(record.value("version").toInt(),it.key(),saved,r->draftIdentity)||!r->include||r->include->isChecked()||r->touched||!r->available||r->cached||!r->shadowedBy.isEmpty()||r->current.isEmpty()||!validFor(*r,value)||(r->spin&&r->spin->hasFocus())||(r->combo&&r->combo->hasFocus())){++skipped;continue;}
        if(!setEditorValue(*r,value)){++skipped;continue;}
        // No apply, no helper calls; never check restored editors.
        const QSignalBlocker blocker(r->include);r->include->setChecked(false);r->touched=true;markRow(*r);++restored;
        if(saved.value("live").toString()!=r->current||saved.value("boot").toString()!=tuningview::valueText(bootValues.value(r->key)))mismatch<<r->key;
    }
    applyShadows();
    startupDraftNotice_=tr("Startup draft: %1 restored unchecked, %2 skipped. No settings applied.").arg(restored).arg(skipped);
    if(!mismatch.isEmpty())startupDraftNotice_+=QStringLiteral("\n")+tr("Baseline changed: %1").arg(mismatch.join(QStringLiteral(", ")));
}

void OptimizeTab::draftWorkspace() {
    buildAllRows();  // reads or sets the editors of rows on any page
    if (busy_ || active_ || describing_ || readbackStale_ || rows_.isEmpty()) {
        QMessageBox::information(this, tr("Optimization Draft"), tr("Wait for a fresh, idle settings readback before managing drafts.")); return;
    }
    const QString fingerprint = draftFingerprint();
    if (fingerprint.isEmpty()) { QMessageBox::warning(this, tr("Optimization Draft"), tr("Machine or topology identity is unavailable.")); return; }
    const QString path = draftPath();
    QMessageBox choice(this); choice.setWindowTitle(tr("Optimization Draft"));
    choice.setText(tr("Save or restore global settings and identified NVMe queue editors. Other device slots are excluded. Changed identities are skipped. Restored values are never automatically checked or applied."));
    auto *store = choice.addButton(tr("Save draft"), QMessageBox::ActionRole);
    auto *load = choice.addButton(tr("Restore draft"), QMessageBox::ActionRole);
    auto *discard = choice.addButton(tr("Delete saved draft"), QMessageBox::DestructiveRole);
    const bool startupEnabled=QSettings().value(QStringLiteral("optimization/restore_draft_on_start"),false).toBool();
    auto *startup=choice.addButton(startupEnabled?tr("Disable startup restore"):tr("Enable startup restore"),QMessageBox::ActionRole);
    choice.addButton(QMessageBox::Cancel); choice.exec();
    if (busy_ || active_ || describing_ || readbackStale_ || fingerprint != draftFingerprint()) return;
    if (choice.clickedButton()==startup) {
        QSettings settings;settings.setValue(QStringLiteral("optimization/restore_draft_on_start"),!startupEnabled);settings.sync();
        if(settings.status()!=QSettings::NoError)QMessageBox::warning(this,tr("Optimization Draft"),tr("Could not save startup restore preference."));
        else showStatus(!startupEnabled?tr("Startup restore enabled for unchecked editors."):tr("Startup restore disabled."));
        return;
    }
    if (choice.clickedButton() == store) {
        QJsonObject values;
        const auto bootValues = boot_.value(QStringLiteral("values")).toObject();
        for (const Row &r : rows_) if (!r.draftIdentity.isEmpty() && r.include && r.available && !r.cached && !r.current.isEmpty() && r.shadowedBy.isEmpty() && (r.touched || r.include->isChecked())) {
            const QString value = editorValue(r);
            if (validFor(r, value)) values.insert(r.key, QJsonObject{{"draft", value}, {"live", r.current}, {"boot", tuningview::valueText(bootValues.value(r.key))}, {"identity",r.draftIdentity}});
        }
        if (values.isEmpty()) { QMessageBox::information(this, tr("Optimization Draft"), tr("No eligible edited values to save.")); return; }
        const auto previous=draftidentity::snapshot(path);
        if (!previous) { QMessageBox::warning(this,tr("Optimization Draft"),tr("The draft file cannot be safely read or replaced.")); return; }
        if (previous->exists && QMessageBox::question(this, tr("Optimization Draft"), tr("Replace the saved draft?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        if (busy_ || active_ || describing_ || readbackStale_ || fingerprint != draftFingerprint()) return;
        // The overwrite confirmation runs a nested event loop. Reject any
        // changed editor or identity rather than saving the old snapshot.
        for (auto it=values.constBegin();it!=values.constEnd();++it) {
            const Row *r=row(it.key()); const auto saved=it.value().toObject();
            if (!r || !r->available || r->cached || !r->shadowedBy.isEmpty() || r->draftIdentity!=saved.value("identity").toString() ||
                editorValue(*r)!=saved.value("draft").toString() || r->current!=saved.value("live").toString() ||
                tuningview::valueText(boot_.value("values").toObject().value(r->key))!=saved.value("boot").toString()) {
                QMessageBox::warning(this,tr("Optimization Draft"),tr("Settings changed during review. Open the draft again.")); return;
            }
        }
        if (!QDir().mkpath(QFileInfo(path).absolutePath())) { QMessageBox::warning(this,tr("Optimization Draft"),tr("The draft file cannot be safely read or replaced.")); return; }
        QLockFile lock(path+QStringLiteral(".lock"));
        if (!lock.tryLock(0) || draftidentity::snapshot(path)!=previous) { QMessageBox::warning(this,tr("Optimization Draft"),tr("The saved draft changed or is busy. Open it again.")); return; }
        const QString error = diagsrc::saveJson(path, QJsonObject{{"version", 2}, {"fingerprint", fingerprint}, {"saved", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}, {"values", values}});
        if (!error.isEmpty()) QMessageBox::warning(this, tr("Optimization Draft"), error);
        else showStatus(tr("Editor draft saved. No settings applied."));
    } else if (choice.clickedButton() == discard) {
        const auto previous=draftidentity::snapshot(path);
        if (!previous) { QMessageBox::warning(this,tr("Optimization Draft"),tr("The draft file cannot be safely read or replaced.")); return; }
        if (!previous->exists || QMessageBox::question(this, tr("Optimization Draft"), tr("Delete only the saved editor draft?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        QLockFile lock(path+QStringLiteral(".lock"));
        if (!lock.tryLock(0) || draftidentity::snapshot(path)!=previous) { QMessageBox::warning(this,tr("Optimization Draft"),tr("The saved draft changed or is busy. Open it again.")); return; }
        if (!QFile::remove(path)) QMessageBox::warning(this,tr("Optimization Draft"),tr("Could not delete the saved draft."));
    } else if (choice.clickedButton() == load) {
        const auto previous=draftidentity::snapshot(path);
        const auto record=draftidentity::record(previous);
        if (!draftidentity::validRecord(record,fingerprint)) {
            QMessageBox::warning(this, tr("Optimization Draft"), tr("Draft missing, damaged, incompatible, or from a different topology.")); return;
        }
        const auto values = record.value(QStringLiteral("values")).toObject();
        if (values.size() > 512) { QMessageBox::warning(this, tr("Optimization Draft"), tr("Draft exceeds the setting limit.")); return; }
        QStringList preview, skipped;
        QMap<QString, QString> accepted;
        const auto bootValues = boot_.value(QStringLiteral("values")).toObject();
        for (auto it = values.begin(); it != values.end(); ++it) {
            Row *r = row(it.key()); const auto saved = it.value().toObject(); const auto v = saved.value(QStringLiteral("draft")).toString();
            if (!r || !draftidentity::compatible(record.value("version").toInt(),it.key(),saved,r->draftIdentity) || !r->include || !r->available || r->current.isEmpty() || !validFor(*r, v) || r->cached || !r->shadowedBy.isEmpty()) { skipped << it.key(); continue; }
            accepted.insert(it.key(), v);
            const QString live = saved.value(QStringLiteral("live")).toString();
            const QString boot = saved.value(QStringLiteral("boot")).toString();
            const bool mismatch = live.isEmpty() || live != r->current || boot != tuningview::valueText(bootValues.value(r->key));
            preview << QStringLiteral("%1: %2 → %3%4").arg(r->key, editorValue(*r), v, mismatch ? tr(" (baseline changed or unavailable)") : QString());
        }
        if (!skipped.isEmpty()) preview << tr("Skipped: %1").arg(skipped.join(QStringLiteral(", ")));
        if (accepted.isEmpty()) { QMessageBox::information(this, tr("Optimization Draft"), tr("No compatible draft values.") + QLatin1Char('\n') + preview.join(QLatin1Char('\n'))); return; }
        // Modal review can run event-loop callbacks: use a frozen current state to reject a stale preview.
        QJsonObject reviewState;
        for (auto it = accepted.cbegin(); it != accepted.cend(); ++it) { const Row *r = row(it.key()); reviewState.insert(it.key(), QJsonArray{r->current, editorValue(*r), r->include->isChecked(), tuningview::valueText(bootValues.value(r->key)), r->draftIdentity}); }
        QDialog review(this); review.setObjectName(QStringLiteral("restoreOptimizationDraft")); review.setWindowTitle(tr("Restore editor draft")); review.resize(650, 450);
        auto *layout = new QVBoxLayout(&review); layout->addWidget(muted(tr("Restoring replaces only the listed editors and unchecks those rows. No hardware write.")));
        auto *text = new QPlainTextEdit(preview.join(QLatin1Char('\n'))); text->setReadOnly(true); layout->addWidget(text, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel); connect(buttons, &QDialogButtonBox::accepted, &review, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &review, &QDialog::reject); layout->addWidget(buttons);
        if (review.exec() != QDialog::Accepted) return;
        if (busy_ || active_ || describing_ || readbackStale_ || fingerprint != draftFingerprint() || draftidentity::snapshot(path)!=previous) return;
        for (auto it = accepted.cbegin(); it != accepted.cend(); ++it) {
            Row *r = row(it.key());
            if (!r || !r->include || !r->available || !validFor(*r, it.value()) || r->cached || !r->shadowedBy.isEmpty() || reviewState.value(it.key()).toArray() != QJsonArray{r->current, editorValue(*r), r->include->isChecked(), tuningview::valueText(boot_.value(QStringLiteral("values")).toObject().value(r->key)), r->draftIdentity}) {
                QMessageBox::warning(this, tr("Optimization Draft"), tr("Settings changed during review. Open the draft again.")); return;
            }
        }
        for (auto it = accepted.cbegin(); it != accepted.cend(); ++it) {
            Row *r = row(it.key()); if (!setEditorValue(*r, it.value())) continue;
            const QSignalBlocker blocker(r->include); r->include->setChecked(false); r->touched = true; markRow(*r);
        }
        applyShadows(); showStatus(tr("Draft restored to unchecked editors. No settings applied."));
    }
}

QJsonObject OptimizeTab::collectValues() const {
    QJsonObject v;
    for (const Row &r : rows_) {
        if (!r.include || !r.include->isChecked() || !r.available) continue;
        const QString val = editorValue(r);
        if (val.isEmpty() || val == STOCK) continue;
        v[r.key] = r.kind == "int" ? QJsonValue(val.toLongLong()) : QJsonValue(val);
    }
    return v;
}

QJsonObject OptimizeTab::valuesToApply(const QString &home) const {
    QJsonObject values = collectValues();
    if (!home.isEmpty()) for (const Row &r : rows_) if (r.home != home) values.remove(r.key);
    // An Autotune preset never sets System tools rows; one saved by an older version may still hold some
    // (tune-helper drops them too).
    if (home.isEmpty() && autotuneOrigin_.value(QStringLiteral("autotune")).isObject())
        for (const Row &r : rows_) if (!r.home.isEmpty()) values.remove(r.key);
    return values;
}

QJsonObject OptimizeTab::collectRun() const {
    if (!nice_) return {};
    QJsonObject run{{"nice", nice_->value()}, {"autogroup", autogroup_->isChecked()},
                    {"affinity", affinity_->currentData().toString().isEmpty() ? QStringLiteral("none") : affinity_->currentData().toString()}};
    if (preciseTimers_ && preciseTimers_->isChecked()) run["timerslack_ns"] = 1;
    if (sliceUs_ && sliceUs_->currentData().toInt() > 0) run["slice_us"] = sliceUs_->currentData().toInt();
    if (gameShare_ && gameShare_->currentData().toInt() > 0) run["cpu_weight"] = gameShare_->currentData().toInt();
    if (uclampMin_ && uclampMin_->currentData().toInt() > 0) run["uclamp_min"] = uclampMin_->currentData().toInt();
    if (uclampMax_ && uclampMax_->currentData().toInt() < 1024) run["uclamp_max"] = uclampMax_->currentData().toInt();
    if (memoryLow_ && memoryLow_->currentData().toInt() > 0) run["memory_low_mb"] = memoryLow_->currentData().toInt();
    if (l3Reserve_ && l3Reserve_->currentData().toInt() > 0) run["l3_reserve_pct"] = l3Reserve_->currentData().toInt();
    if (zramRecompress_ && zramRecompress_->isChecked()) run["zram_recompress"] = true;
    return run;
}

QJsonObject OptimizeTab::bootDefaults() {
    QFile f(QStringLiteral("/var/lib/centurion/defaults.json"));
    if (f.size() > 512 * 1024 || !f.open(QIODevice::ReadOnly)) return {};
    QJsonObject v = QJsonDocument::fromJson(f.readAll()).object().value("values").toObject();
    for (const QString &k : v.keys()) if (isRadioSwitch(k)) v.remove(k);
    return v;
}

static const QString RADIO_REPAIR_DONE = QStringLiteral("migrations/radioFill1");
static const QString RADIO_REPAIR_PENDING = QStringLiteral("migrations/radioFill1Pending");

QStringList OptimizeTab::repairRadioFill() {
    QSettings st;
    if (st.value(RADIO_REPAIR_DONE).toBool()) return {};
    // The raw snapshot, radio rows included (older captures stored them): a radio value equal to it in a
    // preset is what the fill put there.
    QJsonObject raw;
    {
        QFile f(QStringLiteral("/var/lib/centurion/defaults.json"));
        if (f.size() <= 512 * 1024 && f.open(QIODevice::ReadOnly)) raw = QJsonDocument::fromJson(f.readAll()).object().value("values").toObject();
    }
    QStringList fixed;
    const QDir dir(presetsDir());
    for (const QString &fn : dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        const QString path = dir.filePath(fn);
        QJsonObject p = readJsonFile(path);
        QJsonObject values = p.value("values").toObject();
        // Autotune never decides a radio: in an autotuned preset every radio row came from the fill.
        const bool autotuned = p.value("autotune").isObject();
        bool changed = false;
        for (const QString &k : values.keys()) {
            if (!isRadioSwitch(k)) continue;
            const QJsonValue snap = raw.value(k);
            if (autotuned || (!snap.isUndefined() && jsonText(snap) == jsonText(values.value(k)))) { values.remove(k); changed = true; }
        }
        if (!changed) continue;
        p["values"] = values;
        if (writeJsonFile(path, p, nullptr)) fixed << QFileInfo(fn).completeBaseName();
    }
    st.setValue(RADIO_REPAIR_DONE, true);
    if (!fixed.isEmpty()) {
        QStringList pending = st.value(RADIO_REPAIR_PENDING).toStringList();
        for (const QString &n : fixed) if (!pending.contains(n)) pending << n;
        st.setValue(RADIO_REPAIR_PENDING, pending);
    }
    return fixed;
}

void OptimizeTab::offerRadioRepairApproval() {
    if (radioRepairOffered_ || busy_ || !isVisible()) return;
    radioRepairOffered_ = true;
    QSettings st;
    const QStringList pending = st.value(RADIO_REPAIR_PENDING).toStringList();
    if (pending.isEmpty()) return;
    // Root-owned copies (scenes, centurion-gamemode) that still hold the radio rows.
    QJsonObject presets, targets;
    for (const QString &n : pending) {
        const auto preset = presetObject(n);
        const auto values = preset.value("values").toObject();
        if (!values.isEmpty() && storeHas(n) && !storeFresh(n, preset)) {
            presets[n] = values;
            targets[n] = preset.value("storage_targets").toObject();
        }
    }
    // The boot preset, when it was stored from one of the repaired presets.
    QJsonObject bootValues = boot_.value("values").toObject();
    const auto bootTargets = boot_.value("storage_targets");
    const QString bootName = boot_.value("preset").toString();
    bool bootFix = false;
    if (pending.contains(bootName))
        for (const QString &k : bootValues.keys()) if (isRadioSwitch(k)) { bootValues.remove(k); bootFix = true; }
    if (presets.isEmpty() && !bootFix) { st.remove(RADIO_REPAIR_PENDING); return; }
    QStringList what;
    if (!presets.isEmpty()) what << tr("the approved copies of: %1").arg(presets.keys().join(QStringLiteral(", ")));
    if (bootFix) what << tr("the boot preset \"%1\"").arg(bootName);
    const QString msg = tr(
        "Earlier versions filled the Wi-Fi / Bluetooth radio rows of a preset from the boot-guard snapshot, which is taken "
        "before the radios are switched on — so these presets turned Wi-Fi off at every scene change.\n\n"
        "Your preset files are repaired (the radio rows are left as they are now). Still holding the old values: %1.\n\n"
        "Approve the repaired versions now? (Administrator password, once. Otherwise Scenes ask at their next switch, "
        "and the game preset and boot preset keep the old values until you save them again.)").arg(what.join(QStringLiteral("; ")));
    if (QMessageBox::question(this, tr("Presets switched Wi-Fi off"), msg) != QMessageBox::Yes) { st.remove(RADIO_REPAIR_PENDING); return; }
    auto fixBoot = [this, bootFix, bootValues, bootName, bootTargets] {
        if (!bootFix) { QSettings().remove(RADIO_REPAIR_PENDING); return; }
        runOp({{"op", "set_boot"}, {"values", bootValues}, {"preset", bootName}, {"storage_targets", bootTargets}}, tr("Boot preset"), [this](const QJsonObject &res) {
            if (!res.value("ok").toBool()) return;
            QSettings().remove(RADIO_REPAIR_PENDING);
            showStatus(tr("Repaired presets approved; Wi-Fi is no longer switched off by them."), theme::OK, 10000);
        });
    };
    if (presets.isEmpty()) { fixBoot(); return; }
    runOp({{"op", "preset_save"}, {"presets", presets}, {"preset_storage_targets", targets}}, tr("Approve repaired presets"), [this, fixBoot](const QJsonObject &res) {
        if (!res.value("ok").toBool()) return;
        Q_EMIT presetApprovalCheckRequested();
        showStatus(tr("Repaired presets approved; Wi-Fi is no longer switched off by them."), theme::OK, 10000);
        // runOp has cleared busy_ before calling back: the boot preset can follow right away.
        fixBoot();
    });
}

QString OptimizeTab::bootValueFor(const Row &r, const QJsonObject &defs, bool *live) const {
    if (live) *live = false;
    if (!r.available || r.userSwitch) return {};  // radios: left as they are, never a "default"
    const QJsonValue d = defs.value(r.key);
    const QString raw = d.isString() ? d.toString() : d.isDouble() ? QString::number(d.toVariant().toLongLong()) : QString();
    const QString boot = ccdRole(r.key) ? canonicalCcd(raw) : raw;
    if (validFor(r, boot)) return boot;
    // Not in the snapshot (the guard skips best-effort rows: IRQs, PCI, USB and AHCI power states), or
    // not a value this row offers right now: the live value is still the boot state while Centurion
    // has not changed the key. One Centurion changed has no trustworthy default here.
    if (state_.value("keys").toArray().contains(r.key)) return {};
    const QString cur = ccdRole(r.key) ? canonicalCcd(r.current) : r.current;
    if (!validFor(r, cur)) return {};
    if (live) *live = true;
    return cur;
}

QJsonObject OptimizeTab::selectedStorage(const QJsonObject &values, bool instances) const {
    QJsonObject targets;
    if (readbackStale_) return targets;
    for (const Row &r : rows_) {
        const auto &token = instances ? r.storageInstance : r.storageTarget;
        if (r.storageBound && r.available && !r.cached && !token.isEmpty() && values.contains(r.key))
            targets[r.key] = token;
    }
    return targets;
}

QJsonObject OptimizeTab::withBootDefaults(const QJsonObject &values) const {
    QJsonObject out = values;
    const QJsonObject defs = bootDefaults();
    for (const Row &r : rows_) {
        if (!r.include || r.storageBound || out.contains(r.key)) continue;
        const QString v = bootValueFor(r, defs);
        if (v.isEmpty()) continue;
        const QStringList have = values.keys();
        if (wouldShadow(r.key, v, QSet<QString>(have.cbegin(), have.cend()))) continue;
        out[r.key] = r.kind == "int" ? QJsonValue(v.toLongLong()) : QJsonValue(v);
    }
    return out;
}

QString OptimizeTab::fillSummary(const Fill &f) const {
    QString s = tr("%1 from the preset, %2 at the boot-guard default").arg(f.preset).arg(f.boot);
    if (f.live) s += tr(", %1 at the live value (no boot-guard default)").arg(f.live);
    if (f.unchecked) s += tr(", %1 left unchecked (no trustworthy default)").arg(f.unchecked);
    if (f.radios) s += tr(", %1 radio switch(es) left as they are").arg(f.radios);
    return s;
}

int OptimizeTab::loadPresetObject(const QJsonObject &p, QStringList *skipped, bool fillDefaults, Fill *fill) {
    buildAllRows();  // reads or sets the editors of rows on any page
    const QJsonObject values = p.value("values").toObject();
    const QJsonObject targets = p.value("storage_targets").toObject();
    if (fillDefaults) {  // without the fill it is the draft itself coming back after a rebuild
        autotuneOrigin_ = {};
        if (p.value("autotune").isObject()) for (const char *k : {"autotune", "summary"}) if (p.contains(k)) autotuneOrigin_[k] = p.value(k);
    }
    int n = 0;
    for (Row &r : rows_) {
        if (!r.include) continue;
        const QSignalBlocker b(r.include);
        r.include->setChecked(false);
        r.touched = false;
        setEditorValue(r, r.current);
    }
    QSet<QString> set;
    for (auto it = values.begin(); it != values.end(); ++it) {
        Row *r = row(it.key());
        const QString raw = it->isString() ? it->toString() : QString::number(it->toVariant().toLongLong());
        const QString v = ccdRole(it.key()) ? canonicalCcd(raw) : raw;
        if (!r || (r->storageBound && (readbackStale_ || r->cached || r->storageTarget.isEmpty()
                || targets.value(r->key).toString() != r->storageTarget))
                || !validFor(*r, v) || !setEditorValue(*r, v)) { if (skipped) *skipped << it.key(); continue; }
        r->touched = true;
        const QSignalBlocker b(r->include);
        r->include->setChecked(true);
        set.insert(r->key);
        ++n;
    }
    Fill f;
    f.preset = n;
    if (fillDefaults) {
        // Every row the preset leaves alone is checked as well, at the value centurion-boot-guard
        // captured at boot: applying the preset then also puts back whatever an earlier preset, a
        // manual edit or another tool left behind, and a saved copy holds the whole state.
        const QJsonObject defs = bootDefaults();
        for (Row &r : rows_) {
            if (!r.include || !r.available || r.storageBound || set.contains(r.key)) continue;
            if (r.userSwitch) { ++f.radios; continue; }  // Wi-Fi / Bluetooth on-off is the user's, not the snapshot's
            bool live = false;
            const QString v = bootValueFor(r, defs, &live);
            if (v.isEmpty() || !setEditorValue(r, v)) { ++f.unchecked; continue; }
            // A boot-default global row must not override the preset's own per-device rows.
            if (wouldShadow(r.key, v, set)) { setEditorValue(r, r.current); ++f.unchecked; continue; }
            r.touched = true;
            const QSignalBlocker b(r.include);
            r.include->setChecked(true);
            ++(live ? f.live : f.boot);
        }
    }
    if (fill) *fill = f;
    for (Row &r : rows_) markRow(r);
    applyShadows();
    if (const QJsonObject run = p.value("run").toObject(); !run.isEmpty()) loadRun(run);
    return n;
}

void OptimizeTab::loadRun(const QJsonObject &run) {
    if (!nice_) return;
    nice_->setValue(std::clamp(run.value("nice").toInt(0), -20, 0));
    autogroup_->setChecked(run.value("autogroup").toBool(true));
    const int i = affinity_->findData(canonicalCcd(run.value("affinity").toString("none")));
    affinity_->setCurrentIndex(i < 0 ? 0 : i);
    if (preciseTimers_) preciseTimers_->setChecked(run.value("timerslack_ns").toInt(0) > 0);
    if (sliceUs_) { const int i = sliceUs_->findData(run.value("slice_us").toInt(0)); sliceUs_->setCurrentIndex(i < 0 ? 0 : i); }
    if (gameShare_) { const int i = gameShare_->findData(run.value("cpu_weight").toInt(0)); gameShare_->setCurrentIndex(i < 0 ? 0 : i); }
    if (uclampMin_) { const int i = uclampMin_->findData(std::min(run.value("uclamp_min").toInt(0), run.value("uclamp_max").toInt(1024))); uclampMin_->setCurrentIndex(i < 0 ? 0 : i); }
    if (uclampMax_) { const int i = uclampMax_->findData(run.value("uclamp_max").toInt(1024)); uclampMax_->setCurrentIndex(i < 0 ? 0 : i); }
    if (memoryLow_) { const int i = memoryLow_->findData(run.value("memory_low_mb").toInt(0)); memoryLow_->setCurrentIndex(i < 0 ? 0 : i); }
    if (l3Reserve_) { const int i = l3Reserve_->findData(run.value("l3_reserve_pct").toInt(0)); l3Reserve_->setCurrentIndex(i < 0 ? 0 : i); }
    if (zramRecompress_) zramRecompress_->setChecked(run.value("zram_recompress").toBool(false));
}

/// Studio: the launch page shows what the game preset holds.
void OptimizeTab::loadGameRun() {
    if (!nice_ || !affinity_->count()) return;
    const QString name = gamePreset();
    if (savedRun_ && name == runPreset_) return;
    runPreset_ = name;
    loadRun(presetObject(name).value("run").toObject());
    savedRun_ = collectRun();
}

void OptimizeTab::loadSelected() {
    if (!presetLoad_->isEnabled()) return;
    const QString name = presetCombo_->currentData().toString();
    const QJsonObject p = presetObject(name);
    if (p.isEmpty()) { QMessageBox::warning(this, tr("Load preset"), tr("Cannot read preset \"%1\".").arg(name)); return; }
    QStringList skipped;
    Fill f;
    loadPresetObject(p, &skipped, true, &f);
    loadedPreset_ = name;
    QString msg = tr("Loaded \"%1\": every row checked — %2").arg(name, fillSummary(f));
    if (bootDefaults().isEmpty()) msg += tr(" (no boot-guard snapshot yet: enable centurion-boot-guard and reboot once)");
    if (!skipped.isEmpty()) {
        msg += tr(", %1 not offered here (%2)").arg(skipped.size()).arg(skipped.join(", "));
        if (std::any_of(skipped.cbegin(), skipped.cend(), [](const QString &key) {
                return key.startsWith("f2fs.") || key.startsWith("blk.nvme") || key.startsWith("pm.nvme");
            }))
            msg += tr(". Review skipped storage rows and select the intended target before saving again");
    }
    showStatus(msg + tr(". Review, then Apply checked."), skipped.isEmpty() ? theme::OK : theme::WARN, 10000);
}

bool OptimizeTab::writeUserPreset(const QString &name, const QJsonObject &p, QString *err) {
    if (!validPresetName(name)) { if (err) *err = tr("invalid name"); return false; }
    QJsonObject o = p;
    o["version"] = 1;
    return writeJsonFile(presetsDir() + '/' + name + ".json", o, err);
}

QJsonObject OptimizeTab::draftPreset(const QJsonObject &values) const {
    QJsonObject p = autotuneOrigin_;
    p["values"] = values;
    p["run"] = collectRun();
    p["storage_targets"] = selectedStorage(values);
    return p;
}

void OptimizeTab::saveAs() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    const QJsonObject values = collectValues();
    const QJsonObject targets = selectedStorage(values);
    for (const Row &r : rows_) {
        if (r.storageBound && values.contains(r.key) && !targets.contains(r.key)) {
            QMessageBox::warning(this, tr("Save preset"),
                tr("The current storage target could not be verified."));
            return;
        }
    }
    const QJsonObject preset = draftPreset(values);
    // Checked rows that have no value to save: say so instead of dropping them.
    QStringList dropped;
    for (const Row &r : rows_)
        if (r.include && r.include->isChecked() && r.available && editorValue(r).isEmpty()) dropped << r.name->text();
    if (!dropped.isEmpty() &&
        QMessageBox::warning(this, tr("Save preset"),
            tr("These checked rows have no value selected and will not be saved:\n\n• %1\n\nPick a value for them first, or save without them?")
                .arg(dropped.join("\n• ")),
            QMessageBox::Save | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Save)
        return;
    if (values.isEmpty()) { QMessageBox::information(this, tr("Save preset"), tr("Check at least one row first.")); return; }
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save preset"),
        tr("Preset name (letters, digits, space, _ - .):"), QLineEdit::Normal, loadedPreset_, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (!validPresetName(name)) { QMessageBox::warning(this, tr("Save preset"), tr("Invalid name.")); return; }
    if (QFile::exists(presetsDir() + '/' + name + ".json") &&
        QMessageBox::question(this, tr("Save preset"), tr("Overwrite \"%1\"?").arg(name)) != QMessageBox::Yes) return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    QString err;
    if (!writeUserPreset(name, preset, &err)) {
        QMessageBox::critical(this, tr("Save preset"), err);
        return;
    }
    loadedPreset_ = name;
    reloadPresets(name);
    approvePreset(name, preset, [this, name, n = values.size()] {
        showStatus(tr("Saved \"%1\" (%2 settings)").arg(name).arg(n), theme::OK);
    });
}

void OptimizeTab::deleteSelected() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    const QString name = presetCombo_->currentData().toString();
    const QString file = presetsDir() + '/' + name + ".json";
    if (!QFile::exists(file)) return;
    const QString extra = builtin(name) ? tr("\n\nThe built-in version comes back.") : QString();
    if (studio_) { if (!optimizestudio::Page::ask(this, tr("Delete preset"), tr("Delete \"%1\"?").arg(name) + extra, tr("Delete"), true)) return; }
    else if (QMessageBox::question(this, tr("Delete preset"), tr("Delete \"%1\"?").arg(name) + extra) != QMessageBox::Yes) return;
    if (!unlock::Manager::instance().canWrite(session) || busy_) return;
    if (storeHas(name) && optimizationHelperActive()) {
        showStatus(tr("An optimization helper is still running. Wait for its process to exit before retrying."), theme::WARN);
        return;
    }
    if (const Builtin *b = builtin(name); b && gamePreset() == name) {
        // Still the game preset: centurion-gamemode reads the user's file and the approved store, never the
        // built-ins. Put the built-in back into both instead of leaving the ★ preset unreadable.
        const QJsonObject p = builtinObject(*b);
        QString err;
        if (!writeUserPreset(name, p, &err)) { QMessageBox::critical(this, tr("Delete preset"), err); return; }
        reloadPresets(name);
        updateLaunchPreview();
        approvePreset(name, p, [this, name] {
            showStatus(tr("\"%1\" is back to its built-in values (kept as the game preset).").arg(name), theme::OK, 8000);
        });
        return;
    }
    if (!QFile::remove(file)) {
        QMessageBox::critical(this, tr("Delete preset"), tr("Could not remove '%1'.").arg(file));
        return;
    }
    if (gamePreset() == name && !builtin(name)) {
        QJsonObject cfg = readJsonFile(configFile());
        cfg.remove("game_preset");
        writeJsonFile(configFile(), cfg, nullptr);
    }
    reloadPresets();
    updateLaunchPreview();
    if (storeHas(name)) runOp({{"op", "preset_delete"}, {"name", name}}, tr("Remove approved copy"), nullptr);
}

void OptimizeTab::useForGames() {
    if (!studio_) buildAllRows();  // reads or sets the editors of rows on any page
    const QString name = presetCombo_->currentData().toString();
    if (name.isEmpty()) return;
    QString err;
    QJsonObject cfg = readJsonFile(configFile());
    if (cfg.value("game_preset").toString() == name) {
        cfg.remove("game_preset");
        if (!writeJsonFile(configFile(), cfg, &err)) {
            QMessageBox::critical(this, tr("★ Clear game preset"), err);
            return;
        }
        reloadPresets(name);
        updateLaunchPreview();
        showStatus(tr("Default game preset cleared."), theme::OK, 6000);
        return;
    }
    QJsonObject p = presetObject(name);
    if (p.isEmpty()) return;
    const bool copy = !QFile::exists(presetsDir() + '/' + name + ".json");
    // A built-in copied for centurion-gamemode carries every row (the others at their boot-guard
    // defaults), the same state loading it in the tab shows.
    if (copy && !studio_) p["values"] = withBootDefaults(p.value("values").toObject());
    if (!unlock::Manager::instance().unlocked() && !storeFresh(name, p)) return;
    if (copy && !writeUserPreset(name, p, &err)) {
        QMessageBox::critical(this, tr("Use for games"), err);
        return;
    }
    auto announce = [this, name] {
        if (!storeFresh(name, presetObject(name))) {
            showStatus(tr("The saved preset needs approval before it can be applied."), theme::WARN);
            return;
        }
        auto config = readJsonFile(configFile());
        config["game_preset"] = name;
        QString error;
        if (!writeJsonFile(configFile(), config, &error)) {
            QMessageBox::critical(this, tr("Use for games"), error);
            return;
        }
        reloadPresets(name);
        updateLaunchPreview();
        showStatus(tr("★ \"%1\" is now the game preset. Hook centurion-gamemode into Lutris/Steam (Game launch tab).").arg(name), theme::OK, 10000);
    };
    // centurion-gamemode applies the root-owned approved copy, by name.
    if (storeFresh(name, p)) announce(); else approvePreset(name, p, announce);
}

void OptimizeTab::setBoot(const QString &home) {
    QJsonObject values = collectValues();
    if (studio_) for (const Row &r : std::as_const(rows_))  // the page as it stands: what waits and what is written already
        if (r.home == home && !values.contains(r.key) && !(r.include && r.include->isChecked()) && validFor(r, r.current) && held(r.key))
            values[r.key] = r.kind == "int" ? QJsonValue(r.current.toLongLong()) : QJsonValue(r.current);
    QJsonObject targets = selectedStorage(values);
    if (!home.isEmpty()) {
        QJsonObject mergedTargets = boot_.value("storage_targets").toObject();
        // A page's button never replaces the stored boot preset: its checked rows are added to (or updated in) it.
        QJsonObject merged = boot_.value("values").toObject();
        bool any = false;
        for (const Row &r : rows_) if (r.home == home && values.contains(r.key)) {
            merged[r.key] = values.value(r.key);
            if (targets.contains(r.key)) mergedTargets[r.key] = targets.value(r.key);
            else mergedTargets.remove(r.key);
            any = true;
        }
        if (!any) {
            QMessageBox::information(this, tr("Apply at boot"), studio_ ? tr("No setting of this page has a value that can be written at boot.") : tr("Check the rows to apply at boot first."));
            return;
        }
        values = merged;
        targets = mergedTargets;
    }
    if (values.isEmpty()) { QMessageBox::information(this, tr("Apply at boot"), tr("Check the rows to apply at boot first.")); return; }
    QStringList risky;
    for (const Row &r : rows_) if (values.contains(r.key) && r.riskOf(values.value(r.key)) >= tuneplan::High) risky << r.label;
    QString msg = tr("Store %1 checked setting(s) as the boot preset?\n\nThey are applied early at every boot by the "
                     "centurion-tune OpenRC service:\n    rc-update add centurion-tune boot").arg(values.size());
    if (!risky.isEmpty()) msg += tr("\n\n⚠ Includes: %1. A bad value here is applied before you can log in.").arg(risky.join(", "));
    QMessageBox preview(QMessageBox::Question, tr("Apply at boot"), msg, QMessageBox::Yes | QMessageBox::No, this);
    preview.setTextFormat(Qt::PlainText);
    preview.setDetailedText(changePreview(values, true));
    preview.setDefaultButton(QMessageBox::No);
    if (studio_ ? !optimizestudio::Page::ask(this, tr("Also at boot"), tr("Write the changed settings of this page at every start of the system too? The rest of what is written at boot stays as it is.")
            + (risky.isEmpty() ? QString() : QStringLiteral("\n\n") + tr("Risky settings are among them: %1. A bad value would be written before you can sign in.").arg(risky.join(QStringLiteral(", ")))), tr("Write at boot"), !risky.isEmpty())
                : preview.exec() != QMessageBox::Yes) return;
    const QString bootPreset = boot_.value("preset").toString();
    const QString name = !home.isEmpty() && validPresetName(bootPreset) ? bootPreset
                       : validPresetName(loadedPreset_) ? loadedPreset_ : QStringLiteral("Custom");
    runOp({{"op", "set_boot"}, {"values", values}, {"preset", name}, {"storage_targets", targets}}, tr("Boot preset"), [this, name](const QJsonObject &res) {
        if (!res.value("ok").toBool()) {
            showStatus(tr("Boot preset not stored: %1").arg(res.value("error").toString()), theme::DANGER, 10000);
            return;
        }
        QStringList dropped;
        for (const QJsonValue &d : res.value("dropped").toArray()) dropped << d.toObject().value("key").toString();
        if (dropped.isEmpty()) showStatus(tr("Boot preset \"%1\" stored.").arg(name), theme::OK);
        else showStatus(tr("Boot preset \"%1\" stored without %2 (refused by the safety audit).").arg(name, dropped.join(", ")), theme::WARN, 10000);
    });
}

void OptimizeTab::clearBoot() {
    if (QMessageBox::question(this, tr("Clear boot preset"), tr("Stop applying a preset at boot?")) != QMessageBox::Yes) return;
    runOp({{"op", "set_boot"}, {"values", QJsonValue::Null}}, tr("Clear boot preset"),
          [this](const QJsonObject &res) {
              if (res.value("ok").toBool()) showStatus(tr("Boot preset cleared."), theme::OK);
              else showStatus(tr("Boot preset was not cleared."), theme::DANGER);
          });
}

// ── autotune ────────────────────────────────────────────────────────────────
static QString autotuneHistoryPath() {
    const auto dir=QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return dir.isEmpty()?QString():dir+QStringLiteral("/centurion/autotune-runs-v1.json");
}

void OptimizeTab::showAutotuneHistory() {
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("autotuneRunHistory")); dlg.setWindowTitle(tr("Autotune Run History")); dlg.resize(1060,650);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Local solver reports and staging outcomes, not applied settings or measured A/B results. Pending means no terminal response was recorded. Up to 100 runs / 4 MiB are retained."));
    hint->setWordWrap(true); layout->addWidget(hint);
    const auto path=autotuneHistoryPath();
    const auto data=path.isEmpty()?std::optional<QJsonArray>{}:tunejournal::read(path);
    if(!data) hint->setText(tr("The journal is unreadable or invalid; it has not been overwritten."));
    auto *filter=new QLineEdit; filter->setPlaceholderText(tr("Filter run ID, goal, mode or outcome…")); layout->addWidget(filter);
    auto *table=new QTableWidget(0,7); table->setHorizontalHeaderLabels({tr("Time"),tr("Goal"),tr("Mode"),tr("Outcome"),tr("Elapsed (ms)"),tr("Boot ID"),tr("Run ID")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows); table->setSelectionMode(QAbstractItemView::SingleSelection);
    QMap<QString,QJsonObject> byId; QStringList names;
    if(data) for(qsizetype i=data->size();i>0;--i) {
        const auto record=data->at(i-1).toObject(); const auto req=record.value("request").toObject(); const auto id=record.value("id").toString();
        byId.insert(id,record);
        const auto outcome=record.value("outcome").toString();
        const auto report=record.value("report").toObject();
        if((outcome=="staged" || outcome=="explore_only" || outcome=="draft_changed" || outcome=="context_changed") && report.value("ok").toBool() && report.value("preset").isObject())names<<id;
        const auto label=outcome=="pending"?tr("Pending / interrupted"):outcome=="staged"?tr("Staged in editor"):outcome=="explore_only"?tr("Explore only"):outcome=="draft_changed"?tr("Draft changed; result read-only"):outcome=="context_changed"?tr("Power profile changed; result read-only"):outcome=="timeout"?tr("Timed out"):outcome=="cancelled"?tr("Cancelled"):outcome=="output_limit"?tr("Output limit exceeded"):outcome=="failed_to_start"?tr("Helper failed to start"):outcome=="failed"?tr("Request failed"):tr("Unknown");
        const QStringList cells{record.value("started").toString(),req.value("goal").toString(),req.value("mode").toString(),label,profilediff::display(record.value("elapsed_ms")),record.value("boot").toString(),id};
        const int r=table->rowCount(); table->insertRow(r); for(int c=0;c<cells.size();++c)table->setItem(r,c,new QTableWidgetItem(cells.at(c)));
    }
    TableFit::apply(table); table->setSortingEnabled(true); layout->addWidget(table,1);
    auto *detail=new QPlainTextEdit; detail->setReadOnly(true); layout->addWidget(detail,1);
    connect(table,&QTableWidget::itemSelectionChanged,&dlg,[table,detail,byId] {
        const int r=table->currentRow(); if(r<0 || !table->item(r,6)) {detail->clear();return;}
        detail->setPlainText(profilediff::display(byId.value(table->item(r,6)->text())));
    });
    connect(filter,&QLineEdit::textChanged,&dlg,[table,detail](const QString &q){
        table->clearSelection(); detail->clear();
        for(int r=0;r<table->rowCount();++r){bool match=q.isEmpty();for(int c=0;c<table->columnCount();++c)match|=table->item(r,c)->text().contains(q,Qt::CaseInsensitive);table->setRowHidden(r,!match);}
    });
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    auto *compare=buttons->addButton(tr("Compare Solver Reports…"),QDialogButtonBox::ActionRole); compare->setEnabled(names.size()>=2);
    connect(compare,&QPushButton::clicked,&dlg,[&dlg,names,byId] {
        profilediff::show(&dlg,names,[&byId](const QString &id)->std::optional<QJsonObject>{
            const auto record=byId.value(id); const auto report=record.value("report").toObject();
            const auto outcome=record.value("outcome").toString();
            if((outcome!="staged" && outcome!="explore_only" && outcome!="draft_changed" && outcome!="context_changed") || report.isEmpty() || !report.value("ok").toBool() || !report.value("preset").isObject()) return std::nullopt;
            auto request=record.value("request").toObject(); request.remove("progress_run_id");
            QJsonObject comparable{{"request",request},{"boot",record.value("boot")}};
            for(const char *k:{"preset","weights","profile","prefit_context","calibration_evidence","predicted","constraints","decisions","skipped"}) if(report.contains(QLatin1String(k))) comparable.insert(QLatin1String(k),report.value(QLatin1String(k)));
            return comparable;
        });
    });
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
}

void OptimizeTab::runAutotune(bool exploreOnly) {
    if (privileged::coSearchActive()) { showStatus(privileged::coSearchUnavailable(), theme::WARN); return; }
    if (autoRunning_ || busy_) return;
    if (exploreOnly && exploreReq_.isEmpty()) return;
    if (rows_.isEmpty()) { showStatus(tr("The tunable list is not loaded yet."), theme::WARN); return; }
    if (!QFileInfo(helperPath()).isExecutable()) { helperMissing_ = true; updateStateBanner(); return; }
    const QString goal = exploreOnly ? exploreReq_.value("goal").toString() : autoGoal_->currentData().toString();
    const QString mode = exploreOnly ? QStringLiteral("balanced") : autoMode_->currentData().toString();
    auto draft = [this] {
        QJsonObject editors;
        for (const auto &r : rows_) if (r.include && (r.touched || r.include->isChecked()))
            editors[r.key] = QJsonObject{{"value",editorValue(r)}, {"checked",r.include->isChecked()}, {"touched",r.touched}};
        return QJsonObject{{"rows",editors},{"run",collectRun()},{"selected_preset",loadedPreset_}};
    };
    const auto initialDraft = draft();
    autoRunning_ = true;
    autoCancelled_ = false;
    autoWorking_ = goal;
    if (!exploreOnly) autoOptions_ = autotuneOptions(goal);
    operations::notifyChanged();
    autoTimeline_.clear(); autoTimeline_ << tr("Request started");
    auto elapsed = std::make_shared<QElapsedTimer>(); elapsed->start();
    const QString runId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto progress = std::make_shared<autotuneprogress::Run>(runId);
    QJsonObject req{{"op", "autotune"}, {"goal", goal}, {"mode", mode}, {"progress", true}};
    if (exploreOnly) {
        req = exploreReq_;
        req["mode"] = mode;
        req["record"] = false;  // the Fast run recorded this state already (history, "seen")
    } else {
        if (const QJsonObject w = autotuneWeights(goal); !w.isEmpty()) req["weights"] = w;
        req["margins"] = decisionmargins::settings();
        req["estimates"] = decisionmargins::estimates();
        if (autoCtx_ && !autoCtx_->currentData().toString().isEmpty()) req["profile"] = autoCtx_->currentData().toString();
        exploreReq_ = mode == QLatin1String("fast") ? req : QJsonObject();
    }
    req["progress_run_id"] = runId;
    const auto historyPath = autotuneHistoryPath();
    const QJsonObject runRecord{{"id",runId},{"started",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"boot",diagsrc::bootId()},{"outcome","pending"},{"request",req},{"explore",exploreOnly}};
    const bool tracked = !qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") && !historyPath.isEmpty();
    const bool recorded = tracked && QDir().mkpath(QFileInfo(historyPath).absolutePath()) && tunejournal::store(historyPath,runRecord,false);
    if(tracked && !recorded) autoTimeline_ << tr("Run history could not be saved.");
    const auto finishHistory = [this,historyPath,runRecord,recorded,elapsed](const QString &outcome,const QJsonObject &report,int code,const QStringList &notLoaded=QStringList{}) {
        auto record=runRecord;
        if(outcome==QStringLiteral("staged"))record["gui_not_loaded"]=QJsonArray::fromStringList(notLoaded);
        if(recorded && !tunejournal::store(historyPath,autotunehistory::completed(record,outcome,report,elapsed->elapsed(),code,autoTimeline_),true))
            autoTimeline_ << tr("Run history could not be saved.");
    };
    autoBtn_->setEnabled(false);
    autoExploreBtn_->setEnabled(false);
    showStatus(QCoreApplication::translate("OptimizeTab", "Autotune · Inputs…"), theme::MUTED, 0);
    // Read-only op: runs unprivileged, like describe.
    auto *p = new QProcess(this);
    consolelog::watch(p);
    QPointer<QProcess> guard(p);
    autoProcess_ = p;
    auto timedOut = std::make_shared<bool>(false);
    auto errorLog = std::make_shared<QByteArray>();
    auto partialLine = std::make_shared<QByteArray>();
    auto output = std::make_shared<QByteArray>();
    auto oversized = std::make_shared<bool>(false);
    const auto drainOutput = [p,output,oversized] {
        constexpr qsizetype cap=16LL<<20;
        const auto chunk=p->readAllStandardOutput();
        if(*oversized) return;
        if(chunk.size()>cap-output->size()) { *oversized=true; output->clear(); if(p->state()!=QProcess::NotRunning)p->kill(); return; }
        output->append(chunk);
    };
    connect(p,&QProcess::readyReadStandardOutput,this,drainOutput);
    connect(p, &QProcess::readyReadStandardError, this, [this, p, errorLog, partialLine, elapsed, progress] {
        const QByteArray chunk = p->readAllStandardError();
        errorLog->append(chunk);
        if (errorLog->size() > 32768) *errorLog = errorLog->right(32768);
        partialLine->append(chunk);
        int end = -1;
        while ((end = partialLine->indexOf('\n')) >= 0) {
            const QByteArray line = partialLine->left(end).trimmed();
            partialLine->remove(0, end + 1);
            const auto stage = progress->accept(line);
            if (!stage) continue;
            QString label;
            if (*stage == 0) label = QCoreApplication::translate("OptimizeTab", "Inputs");
            else if (*stage == 1) label = QCoreApplication::translate("OptimizeTab", "Model");
            else if (*stage == 2) label = QCoreApplication::translate("OptimizeTab", "Decision");
            else if (*stage == 3) label = QCoreApplication::translate("OptimizeTab", "Validation");
            else if (*stage == 4) label = tr("Solver returned");
            autoTimeline_ << QStringLiteral("%1 ms · %2").arg(elapsed->elapsed()).arg(label);
            showStatus(QCoreApplication::translate("OptimizeTab", "Autotune · %1…").arg(label), theme::MUTED, 0);
        }
        if (partialLine->size() > 8192) partialLine->clear();
    });
    connect(p, &QProcess::finished, this, [this, p, goal, mode, exploreOnly, timedOut, errorLog, elapsed, draft, initialDraft, finishHistory, drainOutput, output, oversized](int code, QProcess::ExitStatus st) {
        autoRunning_ = false;
        operations::notifyChanged();
        autoBtn_->setEnabled(!busy_);
        drainOutput();
        const QByteArray out = output->trimmed();
        const QByteArray err = (*errorLog + p->readAllStandardError()).trimmed();
        p->deleteLater();
        const QJsonObject d = QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1)).object();
        if (autoCancelled_) {
            autoTimeline_ << QStringLiteral("%1 ms · %2").arg(elapsed->elapsed()).arg(tr("Cancelled"));
            finishHistory(QStringLiteral("cancelled"), {}, code);
            showStatus(tr("Autotune was cancelled. Nothing was changed."), theme::MUTED, 8000);
            return;
        }
        if (*timedOut || *oversized || st != QProcess::NormalExit || code != 0 || !d.value("ok").toBool() || !d.value("preset").isObject() || !d.value("preset").toObject().value("values").isObject()) {
            autoTimeline_ << QStringLiteral("%1 ms · %2").arg(elapsed->elapsed()).arg(*timedOut ? tr("Timed out") : tr("Request failed"));
            finishHistory(*timedOut ? QStringLiteral("timeout") : *oversized ? QStringLiteral("output_limit") : QStringLiteral("failed"), d, code);
            // No JSON reply: say why (killed at the timeout, crashed) instead of a bare "no answer".
            QString why = d.value("error").toString();
            if (why.isEmpty()) {
                if (*oversized) why = tr("Autotune response exceeds the 16 MiB limit.");
                else if (*timedOut) why = QStringLiteral("tune-helper did not finish within %1 s").arg(AUTOTUNE_TIMEOUT_MS / 1000);
                else if (!err.isEmpty()) why = QString::fromUtf8(err.mid(err.lastIndexOf('\n') + 1)).left(300);
                else if (st == QProcess::CrashExit) why = tr("tune-helper crashed");
                else why = tr("no answer from tune-helper");
            }
            showStatus(tr("Autotune failed: %1").arg(why), theme::DANGER, 10000);
            return;
        }
        autoTimeline_ << QStringLiteral("%1 ms · %2").arg(elapsed->elapsed()).arg(tr("Result received"));
        const QString outcome = autotunehistory::successfulOutcome(d, exploreOnly || studio_, !studio_ && (draft() != initialDraft || busy_));
        if (outcome == QLatin1String("context_changed")) {
            finishHistory(outcome, d, code);
            if (studio_) { studio_->autotuneFailed(tr("The power profile changed meanwhile, so the proposal no longer fits. Work it out again.")); return; }
            showStatus(tr("Autotune finished, but the power profile changed during the request. "
                          "The result is read-only; run Autotune again before applying."), theme::WARN, 12000);
            showAutotuneReport(d, {}, true);
            return;
        }
        if (outcome == QLatin1String("explore_only") && !studio_) {
            finishHistory(QStringLiteral("explore_only"),d,code);
            showStatus(QCoreApplication::translate("OptimizeTab", "Autotune · trade-offs computed; the table was left as it was."), theme::OK, 8000);
            showAutotuneReport(d, {}, true);
            return;
        }
        if (outcome == QLatin1String("draft_changed")) {
            finishHistory(QStringLiteral("draft_changed"),d,code);
            showStatus(tr("Autotune finished, but the editor changed during the request. The draft was preserved; the result is read-only."), theme::WARN, 12000);
            showAutotuneReport(d, {}, true);
            return;
        }
        if (studio_) { finishHistory(outcome, d, code); studio_->showReport(d); return; }
        QStringList notLoaded;
        Fill f;
        loadPresetObject(d.value("preset").toObject(), &notLoaded, true, &f);
        // Autotune never decides a radio (Wi-Fi / Bluetooth / WWAN are the user's choice): never leave one checked.
        for (Row &r : rows_) {
            if (!r.userSwitch || !r.include || !r.include->isChecked()) continue;
            const QSignalBlocker b(r.include);
            r.include->setChecked(false);
            r.touched = false;
            setEditorValue(r, r.current);
            markRow(r);
        }
        loadedPreset_ = d.value("name").toString();
        finishHistory(outcome,d,code,notLoaded);
        autoExploreBtn_->setEnabled(mode == QLatin1String("fast") && d.value("explore_available").toBool());
        showStatus(tr("Autotune · %1: every row checked — %2. Review, then Apply checked or Save.")
                       .arg(d.value("goal_label").toString(), fillSummary(f)), theme::OK, 12000);
        showAutotuneReport(d, notLoaded);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, finishHistory](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        autoRunning_ = false;
        operations::notifyChanged();
        autoBtn_->setEnabled(!busy_);
        autoTimeline_ << tr("Helper failed to start");
        finishHistory(QStringLiteral("failed_to_start"),{},-1);
        showStatus(tr("tune-helper could not be started."), theme::DANGER);
        p->deleteLater();
    });
    QTimer::singleShot(AUTOTUNE_TIMEOUT_MS, p, [guard, timedOut] { if (guard && guard->state() != QProcess::NotRunning) { *timedOut = true; guard->kill(); } });
    p->start(helperPath(), {});
    p->write(QJsonDocument(req).toJson(QJsonDocument::Compact));
    p->closeWriteChannel();
}

void OptimizeTab::cancelAutotune() {
    if (!autoRunning_ || !autoProcess_ || autoProcess_->state() == QProcess::NotRunning) return;
    autoCancelled_ = true;
    autoProcess_->kill();  // it only reads
}

QJsonObject OptimizeTab::autotuneOptions(const QString &goal) const {
    return {{"weights", autotuneWeights(goal)}, {"margins", decisionmargins::settings()}, {"profile", autoCtx_ ? autoCtx_->currentData().toString() : QString()},
            {"mode", autoMode_ ? autoMode_->currentData().toString() : QString()}, {"estimates", decisionmargins::estimates()}};
}

static const char *const WEIGHT_KEYS[] = {"latency", "throughput", "power", "footprint", "stability", "storage", "load", "heat", "budget"};
static constexpr int N_WEIGHTS = int(sizeof(WEIGHT_KEYS) / sizeof(WEIGHT_KEYS[0]));

// Normalized weight comparison. Missing helper values leave an open segment,
// not a false zero. Numeric table in the same dialog is the accessible equivalent.
class WeightRadar final : public QWidget {
public:
    WeightRadar(QList<double> base, QList<double> effective, QWidget *parent=nullptr)
        : QWidget(parent), base_(std::move(base)), effective_(std::move(effective)) { setMinimumSize(270,260); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
        const QPointF center(width()/2.,height()/2.);
        const double radius=std::max(10.,std::min(width(),height())/2.-fontMetrics().height()*2.);
        const auto point=[&](int i,double fraction) {
            const double angle=6.283185307179586*i/N_WEIGHTS-1.5707963267948966;
            return center+QPointF(std::cos(angle)*radius*fraction,std::sin(angle)*radius*fraction);
        };
        p.setPen(QPen(QColor(theme::BORDER),1));
        for(double f:{0.25,0.5,0.75,1.0}) {
            QPolygonF ring; for(int i=0;i<N_WEIGHTS;++i) ring << point(i,f); p.drawPolygon(ring);
        }
        for(int i=0;i<N_WEIGHTS;++i) {
            p.setPen(QColor(theme::BORDER)); p.drawLine(center,point(i,1));
            p.setPen(QColor(theme::FG)); const QPointF label=point(i,1.18);
            p.drawText(QRectF(label.x()-15,label.y()-12,30,24),Qt::AlignCenter,QString::number(i+1));
        }
        const auto series=[&](const QList<double> &values,const QColor &color,Qt::PenStyle style) {
            p.setPen(QPen(color,2,style));
            for(int i=0;i<N_WEIGHTS;++i) {
                const int j=(i+1)%N_WEIGHTS;
                if(!calibrationmath::validWeight(i,values.at(i))) continue;
                const auto a=point(i,values.at(i)/calibrationmath::high(i));
                p.drawEllipse(a,2.5,2.5);
                if(calibrationmath::validWeight(j,values.at(j))) p.drawLine(a,point(j,values.at(j)/calibrationmath::high(j)));
            }
        };
        series(base_,QColor(theme::FG_DIM),Qt::DashLine); series(effective_,QColor(theme::ACCENT),Qt::SolidLine);
    }
private:
    QList<double> base_,effective_;
};

// Fallback copy of centurion_helpers::autotune::Weights::for_goal, used only when tune-helper cannot
// answer "autotune_defaults" (not installed yet, too old, timed out).
static QList<double> fallbackWeights(const QString &goal) {
    if (goal == QLatin1String("gaming")) return {1.0, 0.6, 0.15, 0.4, 1.0, 0.5, 0.6, 0.5, 1.0};
    if (goal == QLatin1String("throughput")) return {0.2, 1.0, 0.2, 0.5, 1.0, 0.7, 0.7, 0.6, 0.0};
    if (goal == QLatin1String("powersave")) return {0.2, 0.1, 1.0, 0.5, 1.0, 0.4, 0.2, 0.0, 0.0};
    return {0.7, 0.3, 0.7, 0.6, 1.0, 0.6, 0.4, 0.15, 0.0};
}

// tune-helper's "autotune_defaults" reply (read-only op, no authentication; asked once per run of the GUI).
struct HelperWeights { QJsonObject goals, adapted; QStringList keys; };
static HelperWeights &helperWeights() {
    static HelperWeights h;
    return h;
}

// Weight row (helper key order) mapped onto WEIGHT_KEYS; keys the helper does not send keep `base`.
static QList<double> weightRow(const QJsonArray &row, QList<double> base) {
    const QStringList &keys = helperWeights().keys;
    for (int i = 0; i < N_WEIGHTS; ++i) {
        const qsizetype j = keys.indexOf(QString::fromLatin1(WEIGHT_KEYS[i]));
        if (j >= 0 && j < row.size() && row.at(j).isDouble() && calibrationmath::validWeight(i,row.at(j).toDouble())) base[i] = row.at(j).toDouble();
    }
    return base;
}

// The goal's default weights as the helper defines them; the fallback copy when it cannot answer.
static QList<double> defaultWeights(const QString &goal) {
    return weightRow(helperWeights().goals.value(goal).toArray(), fallbackWeights(goal));
}

QJsonObject OptimizeTab::autotuneWeights(const QString &goal) const {
    const QByteArray raw = QSettings().value(QStringLiteral("autotune/weights/") + goal).toByteArray();
    return QJsonDocument::fromJson(raw).object();
}

QList<double> OptimizeTab::goalWeights(const QString &goal) const {
    QList<double> all = defaultWeights(goal);
    const QJsonObject own = autotuneWeights(goal);
    for (int i = 0; i < N_WEIGHTS; ++i)
        if (const QJsonValue v = own.value(QLatin1String(WEIGHT_KEYS[i])); v.isDouble() && calibrationmath::validWeight(i, v.toDouble())) all[i] = v.toDouble();
    return all;
}

void OptimizeTab::storeAutotuneWeights(const QString &goal, const QJsonObject &weights) {
    const QList<double> def = defaultWeights(goal);
    QJsonObject w;
    for (int i = 0; i < N_WEIGHTS; ++i)
        if (weights.contains(WEIGHT_KEYS[i]) && qAbs(weights.value(WEIGHT_KEYS[i]).toDouble() - def[i]) > 1e-6) w[WEIGHT_KEYS[i]] = weights.value(WEIGHT_KEYS[i]).toDouble();
    const QString key = QStringLiteral("autotune/weights/") + goal;
    if (w.isEmpty()) QSettings().remove(key); else QSettings().setValue(key, QJsonDocument(w).toJson(QJsonDocument::Compact));
}

void OptimizeTab::editAutotuneWeights() {
    if (weightsPending_ || busy_) return;
    if (!helperWeights().goals.isEmpty()) { showAutotuneWeights(); return; }
    weightsPending_ = true;
    const QString goal = autoGoal_->currentData().toString();
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    const QPointer<OptimizeTab> alive(this);
    auto complete = [p, alive, goal](bool success) {
        const auto bytes = p->readAllStandardOutput();
        p->deleteLater();
        if (!alive) return;
        alive->weightsPending_ = false;
        if (success && bytes.size() <= 1024 * 1024) {
            const auto r = QJsonDocument::fromJson(bytes).object();
            if (r.value(QStringLiteral("ok")).toBool()) {
                HelperWeights h;
                h.goals = r.value(QStringLiteral("goals")).toObject();
                h.adapted = r.value(QStringLiteral("adapted")).toObject();
                for (const auto &k : r.value(QStringLiteral("keys")).toArray()) h.keys << k.toString();
                helperWeights() = h;
            }
        }
        if (alive->isVisible() && !alive->busy() && alive->autoGoal_->currentData().toString() == goal)
            alive->showAutotuneWeights();
    };
    connect(p, &QProcess::finished, p, [complete](int code, QProcess::ExitStatus status) {
        complete(code == 0 && status == QProcess::NormalExit);
    });
    connect(p, &QProcess::errorOccurred, p, [complete](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) complete(false);
    });
    QTimer::singleShot(5000, p, [p] { if (p->state() != QProcess::NotRunning) p->kill(); });
    p->start(helperPath(), {});
    p->write(R"({"op":"autotune_defaults"})");
    p->closeWriteChannel();
}

void OptimizeTab::showAutotuneWeights() {
    const QString goal = autoGoal_->currentData().toString();
    const QList<double> def = defaultWeights(goal);
    const QJsonObject cur = autotuneWeights(goal);
    // What autotune uses for a weight left at its default: leaned towards this machine's history.
    const QJsonObject adapted = helperWeights().adapted.value(goal).toObject();
    const QList<double> eff = weightRow(adapted.value(QStringLiteral("weights")).toArray(), def);
    const QJsonObject effWhy = adapted.value(QStringLiteral("why")).toObject();
    QList<bool> effectiveKnown;
    const auto adaptedRow=adapted.value(QStringLiteral("weights")).toArray();
    for(int i=0;i<N_WEIGHTS;++i) {
        const auto j=helperWeights().keys.indexOf(QString::fromLatin1(WEIGHT_KEYS[i]));
        effectiveKnown << (j>=0 && j<adaptedRow.size() && adaptedRow.at(j).isDouble() && calibrationmath::validWeight(i,adaptedRow.at(j).toDouble()));
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("autotuneWeights"));
    dlg.setWindowTitle(tr("Weights and thresholds — %1").arg(autoGoal_->currentText()));
    auto *form = new QFormLayout(&dlg);
    if (studio_) {
        dlg.setWindowTitle(tr("Weights and thresholds — %1").arg(autoGoal_->currentText()));
        form->setHorizontalSpacing(24);
        form->setVerticalSpacing(10);
        auto *intro = muted(tr("How much each of these counts when Autotune chooses between two values. 0 leaves it out, 1 is normal, higher counts more. The numbers are kept for this goal only."));
        intro->setWordWrap(true);
        intro->setMinimumWidth(560);
        form->addRow(intro);
    } else form->addRow(muted(tr("0 = ignore this objective, 1 = the goal's normal emphasis, up to 3.\n"
                                      "Stability cannot go below 0.5. Saved per goal.\n"
                                      "Storage: how much the calibrated disk benchmarks count (Storage rows, dirty window);\n"
                                      "their latency/throughput/power/footprint are weighed with the weights above times this.\n"
                                      "Load share (0-1): how much the calibration's loaded-machine phase (memory short, half the CPUs busy)\n"
                                      "counts against the quiet-machine phase. Left at the defaults, footprint, storage and load share\n"
                                      "lean towards what this machine's recorded history shows (see the report's notes).\n"
                                      "Heat share (0-1): how much the calibration's heat-soaked runs count (long games and builds run hot).\n"
                                      "GPU budget (0-1): credit CPU power savings as GPU clock where the GPU takes what the CPU leaves\n"
                                      "(NVIDIA Dynamic Boost; gaming only).")));
    const auto savedMargins = decisionmargins::settings();
    auto *marginHint = muted(tr("Win thresholds apply to all goals. Lower values accept smaller score gains and may be more sensitive to noise; safety checks still apply."));
    marginHint->setWordWrap(true);
    form->addRow(marginHint);
    const auto marginBox = [&](const QString &label, const QString &name, const char *key) {
        auto *box = new QDoubleSpinBox;
        box->setObjectName(name);
        box->setAccessibleName(label);
        box->setDecimals(3);
        box->setRange(decisionmargins::MIN, decisionmargins::MAX);
        box->setSingleStep(0.001);
        box->setValue(savedMargins.value(key).toDouble());
        form->addRow(label, box);
        return box;
    };
    auto *estimate = marginBox(tr("Autotune win threshold (estimated)"), QStringLiteral("autotuneEstimateMargin"), "estimate");
    auto *measured = marginBox(tr("Calibration win threshold (measured)"), QStringLiteral("autotuneMeasuredMargin"), "measured");
    QCheckBox *researched = nullptr;
    if (studio_) {
        researched = new QCheckBox(tr("Also choose settings on researched estimates"));
        researched->setObjectName(QStringLiteral("autotuneEstimates"));
        researched->setToolTip(tr("Some settings show in no benchmark. Autotune then weighs what documentation and published tests say, counts it less the more seldom it shows, and never trades stability for it. Applies to all goals."));
        researched->setChecked(decisionmargins::estimates());
        form->addRow(researched);
    }
    const QStringList labels = {tr("Latency / smoothness"), tr("Throughput"), tr("Power / heat"),
                                tr("Memory footprint"), tr("Stability"), tr("Storage (I/O) relevance"),
                                tr("Load share (loaded vs quiet machine)"), tr("Heat share (heat-soaked vs cool)"),
                                tr("CPU→GPU power budget")};
    const QStringList plain = {tr("Steady frames and quick reactions."), tr("Work done per second: builds, encodes, averages."),
                               tr("Less power drawn, less heat and noise, longer battery life."), tr("More memory left free for programs."),
                               tr("Fewer risky values. It cannot go below 0.5."), tr("Speed and power of the drives, as far as they were measured."),
                               tr("0 trusts the measurements of the quiet computer, 1 those taken under load with little free memory."),
                               tr("0 trusts the measurements of the cool computer, 1 those taken after it had warmed up."),
                               tr("For games: power the processor saves counts as speed of the graphics card (NVIDIA Dynamic Boost).")};
    QList<QDoubleSpinBox *> boxes;
    for (int i = 0; i < N_WEIGHTS; ++i) {
        auto *b = new QDoubleSpinBox;
        b->setRange(calibrationmath::low(i), calibrationmath::high(i));
        b->setSingleStep(0.1);
        b->setDecimals(2);
        const auto saved=cur.value(WEIGHT_KEYS[i]);
        b->setValue(saved.isDouble() && calibrationmath::validWeight(i,saved.toDouble()) ? saved.toDouble() : def[i]);
        if (studio_) {
            auto *about = new QWidget;
            auto *lines = new QVBoxLayout(about);
            lines->setContentsMargins(0, 0, 0, 0);
            lines->setSpacing(1);
            lines->addWidget(new QLabel(labels[i]));
            QString text = plain[i];
            if (qAbs(eff[i] - def[i]) > 1e-6) text += QLatin1Char(' ') + tr("Left at %1, the history of this computer makes it %2.").arg(QLocale().toString(def[i], 'f', 2), QLocale().toString(eff[i], 'f', 2));
            auto *detail = muted(text);
            detail->setWordWrap(true);
            detail->setFixedWidth(480);
            detail->ensurePolished();
            detail->setMinimumHeight(detail->heightForWidth(480));  // the form gives a label one height for every width
            detail->setToolTip(effWhy.value(QLatin1String(WEIGHT_KEYS[i])).toString());
            lines->addWidget(detail);
            b->setAccessibleName(labels[i]);
            b->setMinimumWidth(96);
            form->addRow(about, b);
            boxes << b;
            continue;
        }
        auto *row = new QWidget;
        auto *h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(b);
        auto *meter = new QProgressBar;
        meter->setRange(0, int(b->maximum() * 100));
        meter->setValue(qRound(b->value() * 100));
        meter->setTextVisible(false);
        meter->setAccessibleName(labels[i]);
        meter->setToolTip(tr("Configured weight relative to its allowed maximum; not a measured performance effect."));
        connect(b, &QDoubleSpinBox::valueChanged, meter, [meter](double value) { meter->setValue(qRound(value * 100)); });
        h->addWidget(meter, 1);
        auto *effective = new QLabel;
        effective->setTextFormat(Qt::PlainText);
        auto updateEffective = [b,effective,i,def,eff,effectiveKnown] {
            const auto value=calibrationmath::effectiveWeight(i,b->value(),def[i],eff[i]);
            if (!value || (qAbs(b->value()-def[i])<=1e-6 && !effectiveKnown.at(i))) effective->setText(tr("Effective weight: unknown"));
            else effective->setText(tr("Effective preview: %1 / %2").arg(*value,0,'g',12).arg(calibrationmath::high(i),0,'g',12));
        };
        connect(b,&QDoubleSpinBox::valueChanged,effective,updateEffective); updateEffective();
        h->addWidget(effective);
        if (qAbs(eff[i] - def[i]) > 1e-6) {
            auto *hint = muted(tr("default %1 → in effect %2").arg(def[i], 0, 'f', 2).arg(eff[i], 0, 'f', 2));
            const QString why = effWhy.value(QLatin1String(WEIGHT_KEYS[i])).toString();
            hint->setToolTip(why);
            b->setToolTip(why);
            h->addWidget(hint, 1);
        }
        form->addRow(labels[i], row);
        boxes << b;
    }
    auto *compareWeights=new QPushButton(tr("Compare Weight Profiles…")); form->addRow(compareWeights);
    connect(compareWeights,&QPushButton::clicked,&dlg,[&dlg,boxes,def,eff,effectiveKnown,labels] {
        QDialog comparison(&dlg); comparison.setObjectName(QStringLiteral("autotuneWeightComparison")); comparison.setWindowTitle(tr("Weight Comparison")); comparison.resize(680,530);
        auto *layout=new QVBoxLayout(&comparison);
        auto *hint=new QLabel(tr("Dashed: goal defaults. Solid: effective preview using the last helper response. Each axis is weight / legal maximum; stability retains its 0.5 minimum. Missing helper evidence leaves a gap. These are weights, not measured gains."));
        hint->setWordWrap(true); layout->addWidget(hint);
        QList<double> actual;
        auto *table=new QTableWidget(N_WEIGHTS,4); table->setHorizontalHeaderLabels({tr("Objective"),tr("Default"),tr("Edited"),tr("Effective preview")});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setStretchLastSection(true);
        for(int i=0;i<N_WEIGHTS;++i) {
            auto value=calibrationmath::effectiveWeight(i,boxes[i]->value(),def[i],eff[i]);
            if(qAbs(boxes[i]->value()-def[i])<=1e-6 && !effectiveKnown.at(i)) value.reset();
            actual << value.value_or(std::numeric_limits<double>::quiet_NaN());
            const QStringList cells{QStringLiteral("%1. %2").arg(i+1).arg(labels.at(i)),QString::number(def[i],'g',12),QString::number(boxes[i]->value(),'g',12),value?QString::number(*value,'g',12):tr("Unknown")};
            for(int c=0;c<cells.size();++c) table->setItem(i,c,new QTableWidgetItem(cells.at(c)));
        }
        auto *radar=new WeightRadar(def,actual,&comparison); radar->setAccessibleName(tr("Weight Comparison")); layout->addWidget(radar,1); layout->addWidget(table,1);
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close); connect(close,&QDialogButtonBox::rejected,&comparison,&QDialog::reject); layout->addWidget(close); comparison.exec();
    });
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults);
    connect(bb->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dlg, [&] { for (int i = 0; i < N_WEIGHTS; ++i) boxes[i]->setValue(def[i]); estimate->setValue(decisionmargins::DEFAULT); measured->setValue(decisionmargins::DEFAULT); if (researched) researched->setChecked(true); });
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(bb);
    if (dlg.exec() != QDialog::Accepted) return;
    QJsonObject w;
    bool custom = false;
    for (int i = 0; i < N_WEIGHTS; ++i) {
        // Only what was changed is stored and sent: a weight left at its default stays free to
        // lean towards the machine's recorded history (the helper adapts footprint, storage, load).
        if (qAbs(boxes[i]->value() - def[i]) <= 1e-6) continue;
        w[WEIGHT_KEYS[i]] = boxes[i]->value();
        custom = true;
    }
    const QString key = QStringLiteral("autotune/weights/") + goal;
    if (custom) QSettings().setValue(key, QJsonDocument(w).toJson(QJsonDocument::Compact));
    else QSettings().remove(key);
    if (researched) QSettings().setValue(QStringLiteral("autotune/estimates"), researched->isChecked());
    const QJsonObject margins{{"estimate", estimate->value()}, {"measured", measured->value()}};
    if (margins != savedMargins) {
        QSettings().setValue(QStringLiteral("autotune/decision_margins"), QJsonDocument(margins).toJson(QJsonDocument::Compact));
        showStatus(tr("Win thresholds saved; run Autotune again to use them."), theme::OK, 6000);
    } else showStatus(custom ? tr("Custom weights saved for %1; run Autotune to use them.").arg(autoGoal_->currentText())
                      : tr("%1 uses its default weights.").arg(autoGoal_->currentText()), theme::OK, 6000);
    if (studio_) studio_->optionsChanged();
}

void OptimizeTab::fillAutotuneContexts() {
    if (!autoCtx_) return;
    const QString sel = autoCtx_->currentData().toString();
    const QSignalBlocker b(autoCtx_);
    autoCtx_->clear();
    autoCtx_->addItem(QCoreApplication::translate("OptimizeTab", "live profile"), QString());
    QStringList seen;
    for (const QString &n : scenes::names()) {
        const auto s = scenes::load(n);
        if (!s || s->platformProfile.isEmpty()) continue;
        autoCtx_->addItem(QCoreApplication::translate("OptimizeTab", "scene %1 (%2)").arg(n, s->platformProfile), s->platformProfile);
    }
    autoCtx_->setCurrentIndex(std::max(0, autoCtx_->findData(sel)));
}

static const QString REST_DISCARDED = QStringLiteral("optimization/calibration_rest_discarded");

/// The interrupted calibration that can go on: none while one runs or waits, or after "Discard".
static calibrationplan::Rest unfinishedCalibration(const calibrationjob::Status &job) {
    const QString boot = readJsonFile(QStringLiteral("/run/centurion/calibrate-status.json")).value("state").toString();
    if ((job.active && !job.stale) || boot == QLatin1String("running") || boot == QLatin1String("waiting")) return {};
    auto rest = calibrationplan::parseRest(readJsonFile(QStringLiteral("/var/lib/centurion/calibrate-resume.json")));
    return rest.valid() && QSettings().value(REST_DISCARDED).toString() != rest.id ? rest : calibrationplan::Rest{};
}

void OptimizeTab::refreshCalibrationStatus() {
    if (!calLabel_) return;
    const auto job = calibrationjob::parse(readJsonFile(QStringLiteral("/run/centurion/calibrate-now.json")), QDateTime::currentSecsSinceEpoch());
    if (calNowAction_) calNowAction_->setEnabled(!calRequest_ && (!job.active || job.stale));
    if (verifyNowAction_) verifyNowAction_->setEnabled(!calRequest_ && (!job.active || job.stale));
    if (calStopAction_) calStopAction_->setEnabled(!calRequest_ && job.active && (job.state != "stopping" || job.stale));
    calLabel_->setToolTip({});
    if (job.valid && job.active) {
        QString phase;
        if (job.phase == "idle") phase = tr("Idle");
        else if (job.phase == "load") phase = tr("Load");
        else if (job.phase == "io") phase = tr("Storage");
        else if (job.phase == "dev") phase = tr("Devices");
        else if (job.phase == "restoring") phase = tr("Restoring / saving");
        else phase = tr("Preparing");
        if (job.verify) {
            if (job.stale) calLabel_->setText(tr("Verification status is stale — check recovery before restarting."));
            else if (job.state == "stopping") calLabel_->setText(tr("Stopping verification safely… waiting for restoration."));
            else if (job.phase == "restoring") calLabel_->setText(tr("Verifying %1: restoring / saving results").arg(job.preset));
            else calLabel_->setText(tr("Verifying %1: ABBA block %2/%3 · %4").arg(job.preset).arg(std::max(1,job.session)).arg(job.sessions).arg(phase));
            return;
        }
        if (job.stale) calLabel_->setText(tr("Calibration status is stale — check recovery; start/stop rechecks the active run."));
        else if (job.state == "stopping") calLabel_->setText(tr("Stopping calibration safely… waiting for restoration."));
        else if (job.session == 0) calLabel_->setText(tr("Calibration: preparing session 1 of %1").arg(job.sessions));
        else calLabel_->setText(tr("Calibration: session %1/%2 · %3").arg(job.session).arg(job.sessions).arg(phase)
                                + (job.minutesLeft > 0 ? QStringLiteral(" · ") + tr("about %1 min left").arg(job.minutesLeft) : QString()));
        return;
    }
    const QJsonObject st = readJsonFile(QStringLiteral("/run/centurion/calibrate-status.json"));
    const QJsonObject flag = readJsonFile(QStringLiteral("/var/lib/centurion/calibrate-on-boot.json"));
    const QString state = st.value("state").toString();
    QString t;
    if (job.valid && job.verify && !job.active &&
        (job.state == "recovery_required" || job.state == "failed" || (state != "running" && state != "waiting"))) {
        if (job.state == "done") t = tr("Verification completed: %1 — see Verification results; no preset applied.").arg(job.preset);
        else if (job.state == "stopped") t = tr("Verification stopped: %1 — recovery journals clear.").arg(job.preset);
        else if (job.state == "recovery_required") t = tr("Verification needs recovery: sudo centurion-calibrate --restore");
        else t = tr("Verification failed or incomplete: %1 — see status and results.").arg(job.preset);
        calLabel_->setToolTip((job.message + (job.detail.isEmpty() ? QString() : QStringLiteral("\n") + job.detail)).toHtmlEscaped());
    } else if (job.valid && (job.state == "recovery_required" || job.state == "failed")) {
        t = job.state == "recovery_required" ? tr("Calibration needs recovery: sudo centurion-calibrate --restore") : tr("Calibration failed — see status details.");
        calLabel_->setToolTip((job.message + (job.detail.isEmpty() ? QString() : QStringLiteral("\n") + job.detail)).toHtmlEscaped());
    } else if (state == QLatin1String("waiting")) t = tr("boot calibration: %1").arg(st.value("why").toString());
    else if (state == QLatin1String("running")) t = tr("boot calibration: session %1 of %2 running").arg(st.value("session").toInt()).arg(st.value("sessions").toInt());
    else if (job.valid) {
        if (job.state == "done") t = tr("Calibration completed — recovery journals clear.");
        else if (job.state == "stopped") t = tr("Calibration stopped — recovery journals clear.");
        else if (job.state == "recovery_required") t = tr("Calibration needs recovery: sudo centurion-calibrate --restore");
        else t = tr("Calibration failed — see status details.");
        if (job.writeLimited && job.state == "done") t += QLatin1Char(' ') + tr("The storage tests ended at the daily write limit, the others got their time.");
        if (job.reapplied == 1) t += QLatin1Char(' ') + tr("“%1” is active again.").arg(job.reapply);
        else if (job.reapplied == 0) t += QLatin1Char(' ') + tr("“%1” could not be applied again.").arg(job.reapply);
        calLabel_->setToolTip((job.message + (job.detail.isEmpty() ? QString() : QStringLiteral("\n") + job.detail)).toHtmlEscaped());
        if (!flag.isEmpty()) calLabel_->setToolTip(calLabel_->toolTip() + QStringLiteral("<br>") + tr("Another calibration is scheduled for the next boot."));
    } else if (!flag.isEmpty()) t = tr("calibration scheduled for the next boot (%1 × %2 min)").arg(flag.value("sessions").toInt()).arg(flag.value("budget").toDouble(), 0, 'f', 0);
    else if (state == QLatin1String("done") || state == QLatin1String("incomplete") || state == QLatin1String("stopped"))
        t = tr("boot calibration %1: %2 of %3 session(s)").arg(state).arg(st.value("done").toInt()).arg(st.value("sessions").toInt());
    else t = studio_ ? tr("Measures what the settings do on this computer. Autotune weighs its proposals with the result.")
                     : tr("Autotune: a hardware-aware preset for the chosen goal, reviewed before anything is applied.");
    if (const auto rest = unfinishedCalibration(job); rest.valid()) t += QLatin1Char(' ') + tr("An unfinished calibration with %1 min left can be resumed.").arg(rest.minutes);
    calLabel_->setText(t);
}

/// What Optimizations changed and a calibration needs back at its default; the latency timer is no part of it.
static int changedForCalibration(const QJsonObject &state) {
    int n = 0;
    for (const auto &key : state.value(QStringLiteral("keys")).toArray()) n += key.toString() != QLatin1String("pci.latency_timer");
    return n;
}

void OptimizeTab::openCalibration(bool atBoot) {
    if (calRequest_) return;
    const auto job = calibrationjob::parse(readJsonFile(QStringLiteral("/run/centurion/calibrate-now.json")), QDateTime::currentSecsSinceEpoch());
    CalibrationDialog::Setup setup;
    setup.atBoot = atBoot;
    setup.scheduled = !readJsonFile(QStringLiteral("/var/lib/centurion/calibrate-on-boot.json")).isEmpty();
    setup.canStart = !job.active || job.stale;
    // Runs are planned for the four goals' default weights; a goal the user reweighted can turn on other settings.
    setup.goal = autoGoal_->currentData().toString();
    setup.goalName = autoGoal_->currentText();
    setup.ownWeights = autotuneWeights(setup.goal);
    setup.measuredMargin = decisionmargins::settings().value("measured").toDouble();
    setup.scenes << qMakePair(tr("Current power context"), QString());
    for (const QString &name : scenes::names()) setup.scenes << qMakePair(presetstorage::label(name), name);
    setup.changed = changedForCalibration(state_);
    if (state_.value("active").toBool()) setup.preset = state_.value("preset").toString();
    const QString LIMIT = QStringLiteral("optimization/calibration_write_limit");
    setup.writeLimit = std::clamp(QSettings().value(LIMIT, calibrationplan::WRITE_LIMIT).toInt(), 1, 200);
    setup.locale = QLocale(i18n::effective());
    setup.rest = unfinishedCalibration(job);
    CalibrationDialog dlg(setup, this);
    const bool go = dlg.exec() == QDialog::Accepted;
    if (dlg.restDiscarded()) { QSettings().setValue(REST_DISCARDED, setup.rest.id); refreshCalibrationStatus(); }
    if (!go) return;
    if (!dlg.resumed()) QSettings().setValue(LIMIT, dlg.writeLimit());
    if (!dlg.atBoot()) { startCalibration(dlg.request()); return; }
    privileged::run(helperForOp(QStringLiteral("calibrate_on_boot")), dlg.request(), this, [this](const privileged::Result &r) {
        if (!r.ok()) { QMessageBox::warning(this, tr("Calibration"), tr("The calibration was not scheduled: %1").arg(r.message())); return; }
        showStatus(r.json.value("message").toString(), theme::OK, 12000);
        refreshCalibrationStatus();
    });
}

/// A calibration measures from the defaults. What stands in its way is said here and put right with the user's
/// consent, in one authorization: a changed setting, an interrupted run, a game.
void OptimizeTab::startCalibration(QJsonObject req) {
    const QString title = tr("Calibration");
    if (calRequest_ || busy_ || autoRunning_ || optimizationHelperActive()) {
        QMessageBox::information(this, title, tr("Another change to the settings is still being written. Start the calibration again when it has finished."));
        return;
    }
    if (state_.value("refcount").toInt() > 0) {
        QMessageBox::information(this, title, tr("A game is running. Close it first: it would disturb every measurement, and its settings are in use."));
        return;
    }
    const auto job = calibrationjob::parse(readJsonFile(QStringLiteral("/run/centurion/calibrate-now.json")), QDateTime::currentSecsSinceEpoch());
    if (job.state == QLatin1String("recovery_required") || job.stale) {
        if (QMessageBox::question(this, title, tr("The last calibration ended before every setting was back at its place. Put them back now and then start?"),
                                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes) != QMessageBox::Yes) return;
        req["recover"] = true;
    }
    const int changed = changedForCalibration(state_);
    const bool unknown = state_.value("unknown").toBool() || helperMissing_, active = state_.value("active").toBool();
    if (changed > 0 || active || unknown) {
        const QString preset = active ? state_.value("preset").toString() : QString();
        const bool snapshot = !bootDefaults().isEmpty();
        QMessageBox ask(QMessageBox::Question, title, tr("The settings need to return to their defaults first. Do you accept?"), QMessageBox::NoButton, this);
        QString why = !preset.isEmpty() ? tr("The preset “%1” is active and changes %n setting(s).", nullptr, changed).arg(preset)
                      : changed > 0     ? tr("%n setting(s) differ from the defaults.", nullptr, changed)
                                        : tr("Some settings may differ from the defaults.");
        why += QLatin1Char(' ') + tr("A calibration compares every setting with its default, so a changed one would falsify the result.") + QStringLiteral("\n\n");
        why += snapshot ? tr("All of them go back to the values this computer started with, and then the calibration starts.")
                        : tr("All of them go back to the values they had before Centurion changed them, and then the calibration starts.");
        why += QLatin1Char(' ') + tr("Your saved presets stay as they are.");
        ask.setInformativeText(why);
        QCheckBox *again = nullptr;
        if (!preset.isEmpty()) {
            again = new QCheckBox(tr("Apply “%1” again when the calibration has finished").arg(preset));
            again->setChecked(true);
            ask.setCheckBox(again);
        }
        auto *go = ask.addButton(tr("Return to defaults and start"), QMessageBox::AcceptRole);
        ask.addButton(QMessageBox::Cancel);
        ask.setDefaultButton(go);
        ask.exec();
        if (ask.clickedButton() != go) return;
        req["restore"] = snapshot ? QStringLiteral("defaults") : QStringLiteral("originals");
        if (again && again->isChecked()) req["reapply"] = true;
    }
    calRequest_ = true;
    refreshCalibrationStatus();
    showStatus(req.contains("restore") ? tr("Returning to the defaults, then the calibration starts…") : tr("Starting the calibration…"), theme::MUTED, 0);
    const bool again = req.value("reapply").toBool();
    privileged::run(helperForOp(QStringLiteral("calibrate_now")), req, this, [this, title, again](const privileged::Result &r) {
        calRequest_ = false;
        refresh();  // the settings may be back at their defaults, also when the start failed after that
        if (!r.ok()) {
            showStatus(tr("The calibration did not start."), theme::DANGER, 12000);
            QMessageBox::warning(this, title, tr("The calibration did not start.") + QStringLiteral("\n\n") + r.message());
            return;
        }
        const QJsonObject started = r.json.value("calibration").toObject();
        QString text = tr("The calibration is starting. It goes on when Centurion is closed.");
        if (again && !started.contains("reapply")) text += QLatin1Char(' ') + tr("The preset is not approved, so it will not be applied again by itself.");
        showStatus(text, theme::OK, 12000);
        watchCalibration(started.value("run_id").toString());
    }, privileged::FIRMWARE_TIMEOUT_MS);
}

/// The helper only registers the run: what stops it later, in its own process, is told in a window as well.
void OptimizeTab::watchCalibration(const QString &id) {
    calWatched_ = id;
    if (!calWatch_) {
        calWatch_ = new QTimer(this);
        connect(calWatch_, &QTimer::timeout, this, [this] {
            const auto job = calibrationjob::parse(readJsonFile(QStringLiteral("/run/centurion/calibrate-now.json")), QDateTime::currentSecsSinceEpoch());
            refreshCalibrationStatus();
            if (job.valid && job.id == calWatched_ && job.active) { calWatch_->setInterval(job.session > 0 ? 5000 : 1500); return; }
            calWatch_->stop();
            if (!job.valid || job.id != calWatched_) return;
            refresh();
            if (job.state != QLatin1String("failed") && job.state != QLatin1String("recovery_required")) return;
            auto *box = new QMessageBox(QMessageBox::Warning, tr("Calibration"),
                job.state == QLatin1String("failed") ? tr("The calibration ended early.") : tr("The calibration ended early, and some settings are not back at their place yet."),
                QMessageBox::Close, this);
            box->setAttribute(Qt::WA_DeleteOnClose);
            QString why = job.detail.isEmpty() ? job.message : job.detail;
            if (job.state == QLatin1String("recovery_required")) why += QStringLiteral("\n\n") + tr("“Put back and start again” is offered when you start the next calibration.");
            box->setInformativeText(why);
            box->setTextFormat(Qt::PlainText);
            box->open();
        });
    }
    calWatch_->start(1500);
    refreshCalibrationStatus();
}

void OptimizeTab::stopCalibrationNow() {
    if (calRequest_) return;
    const auto job = calibrationjob::parse(readJsonFile(QStringLiteral("/run/centurion/calibrate-now.json")), QDateTime::currentSecsSinceEpoch());
    if (!job.active || !job.valid) { refreshCalibrationStatus(); return; }
    if (QMessageBox::question(this, job.verify ? tr("Stop verification") : tr("Stop calibration"),
        tr("Request a graceful stop? Wait for restoration to finish; completed measurements are retained. Do not force-kill the calibration.")) != QMessageBox::Yes) return;
    calRequest_ = true;
    refreshCalibrationStatus();
    privileged::run(helperForOp(QStringLiteral("calibrate_stop")), QJsonObject{{"op", "calibrate_stop"}, {"run_id", job.id}}, this,
        [this](const privileged::Result &r) {
            calRequest_ = false;
            showStatus(r.ok() ? tr("Stop requested — waiting for restoration.") : tr("Calibration stop: %1").arg(r.message()), r.ok() ? theme::OK : theme::DANGER, 12000);
            refreshCalibrationStatus();
        }, privileged::FIRMWARE_TIMEOUT_MS);
}

bool sameVerificationValues(const QJsonObject &a, const QJsonObject &b) {
    if (a.size() != b.size()) return false;
    for (auto it = a.begin(); it != a.end(); ++it) {
        if (!b.contains(it.key())) return false;
        const QJsonValue x = it.value(), y = b.value(it.key());
        if (x == y) continue;
        if ((x.isBool() && y.isString() && y.toString() == (x.toBool() ? "1" : "0"))
            || (y.isBool() && x.isString() && x.toString() == (y.toBool() ? "1" : "0"))) continue;
        const auto number = x.isDouble() ? x : y;
        const auto str = x.isDouble() ? y : x;
        if (!number.isDouble() || !str.isString()) return false;
        bool ok = false;
        const auto integer = str.toString().toLongLong(&ok);
        if (!ok || QJsonValue(integer) != number) return false;
    }
    return true;
}

void OptimizeTab::verifyPresetNow() {
    if (calRequest_ || busy_ || autoRunning_) return;
    QStringList names;
    for (const auto &name : presetNames()) {
        const auto p = presetObject(name);
        if (storeFresh(name, p) && sameVerificationValues(readJsonFile(storeFile(name)).value("values").toObject(), p.value("values").toObject())
            && !p.value("values").toObject().isEmpty()) names << name;
    }
    if (names.isEmpty()) {
        QMessageBox::information(this, tr("Verify saved preset"),
            tr("Save and approve an exact preset without omitted values before verifying it."));
        return;
    }
    bool ok=false;
    const auto name=QInputDialog::getItem(this,tr("Verify saved preset"),tr("Approved preset"),names,
        std::max(0,int(names.indexOf(loadedPreset_))),false,&ok);
    if (ok) verifyPreset(name);
}

void OptimizeTab::verifyPreset(const QString &name) {
    if (calRequest_ || busy_ || autoRunning_) return;
    bool ok=false;
    const auto p=presetObject(name);
    auto criteria=p.value("autotune").toObject();
    if (criteria.isEmpty()) {
        // Made by hand, or saved without its Autotune record: whatever goal Autotune happens to be set to
        // is not this preset's. The gain means nothing without a goal, so ask.
        QStringList labels;
        for (int i=0;i<autoGoal_->count();++i) labels << autoGoal_->itemText(i);
        const auto picked=QInputDialog::getItem(this,tr("Verify saved preset"),
            tr("\"%1\" has no recorded goal. Which goal should the measurement be judged by (with that goal's default weights)?").arg(name),
            labels,std::max(0,autoGoal_->currentIndex()),false,&ok);
        if (!ok) return;
        criteria=QJsonObject{{"goal",autoGoal_->itemData(int(labels.indexOf(picked))).toString()},{"weights",QJsonObject{}}};
    }
    startPresetVerification(name,p.value("values").toObject(),criteria);
}

void OptimizeTab::startPresetVerification(const QString &name,const QJsonObject &values,const QJsonObject &criteria) {
    if (calRequest_ || busy_ || autoRunning_ || optimizationHelperActive()) {
        QMessageBox::warning(this,tr("Optimization operation"),tr("An optimization helper is still running. Wait for its process to exit before retrying."));
        return;
    }
    const auto job=calibrationjob::parse(readJsonFile(QStringLiteral("/run/centurion/calibrate-now.json")),QDateTime::currentSecsSinceEpoch());
    if (job.active && !job.stale) { refreshCalibrationStatus(); return; }
    if (privileged::coSearchActive()) { showStatus(privileged::coSearchUnavailable(),theme::WARN); return; }
    if (!validPresetName(name) || values.isEmpty() || !storeFresh(name,presetObject(name)) ||
        !sameVerificationValues(readJsonFile(storeFile(name)).value("values").toObject(), values)) {
        QMessageBox::warning(this,tr("Verify saved preset"),tr("Save and approve an exact preset without omitted values before verifying it."));
        return;
    }
    const auto goal=criteria.value("goal").toString();
    if (!QStringList{"gaming","desktop","throughput","powersave"}.contains(goal) || !criteria.value("weights").isObject()) {
        QMessageBox::warning(this,tr("Verify saved preset"),tr("The preset has invalid or missing verification criteria."));
        return;
    }
    QMessageBox confirm(QMessageBox::Warning,tr("Verify saved preset"),
        tr("Verify %1 for %2 with four fixed ABBA blocks against the boot settings? Restore active Optimizations presets first. "
           "Only a quiet machine is measured: what the settings do under load and on the disk is not covered. "
           "Unsupported settings cannot pass verification. This temporarily changes settings and may take several minutes. "
           "Closing Centurion does not stop the test. Use Stop active calibration / verification to request restoration. "
           "The result is saved; nothing is automatically applied.").arg(name,goal),
        QMessageBox::Yes|QMessageBox::No,this);
    confirm.setTextFormat(Qt::PlainText);confirm.setDefaultButton(QMessageBox::No);
    if (confirm.exec()!=QMessageBox::Yes) return;
    calRequest_=true;refreshCalibrationStatus();
    const QJsonObject req{{"op","verify_now"},{"preset",name},{"expected_values",values},{"goal",goal},{"weights",criteria.value("weights")}};
    privileged::run(helperForOp(QStringLiteral("verify_now")),req,this,[this](const privileged::Result &r){
        calRequest_=false;
        showStatus(r.ok()?tr("Verification launch registered — monitor progress and results."):tr("Verification: %1").arg(r.message()),
            r.ok()?theme::OK:theme::DANGER,12000);
        refreshCalibrationStatus();
    },privileged::FIRMWARE_TIMEOUT_MS);
}

void OptimizeTab::showVerificationHistory() {
    for (int i=0;groups_ && i<groups_->count();++i) {
        auto *tab=groups_->widget(i);
        if (!tab->property("calibrationReportTab").toBool()) continue;
        if (studio_) studio_->openVerification(); else groups_->setCurrentIndex(i);
        if (auto *lazy=dynamic_cast<LazyWidget*>(tab))
            if (auto *report=qobject_cast<CalibrationReportPage*>(lazy->content())) {
                const auto job=calibrationjob::parse(readJsonFile(QStringLiteral("/run/centurion/calibrate-now.json")),QDateTime::currentSecsSinceEpoch());
                report->showVerifyHistory(job.valid && job.verify?job.id:QString());
            }
        return;
    }
}

void OptimizeTab::importFieldData() {
    if (busy_ || autoRunning_) return;
    // Where centurion-gamemode records A/B launches, once there is a recording.
    const QString recorded = gameStateDir() + QStringLiteral("/frametimes");
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("Import game telemetry"),
        QDir(recorded).exists() ? recorded : QStandardPaths::writableLocation(QStandardPaths::HomeLocation),
        tr("Frame-time logs (*.csv *.log *.txt);;All files (*)"));
    if (files.isEmpty()) return;
    if (files.size() > 4) {
        QMessageBox::warning(this, tr("Import game telemetry"), tr("Select at most four logs per import."));
        return;
    }
    const QString pkexec = pkexecPath();
    if (!QFileInfo(CALIBRATE).isExecutable() || pkexec.isEmpty()) {
        QMessageBox::warning(this, tr("Import game telemetry"), tr("centurion-calibrate or pkexec is not installed."));
        return;
    }
    // Not parented to this tab: once pkexec has exec'd the root tool our kill() is refused, and a
    // QProcess destructor would block the GUI until it exits (see privileged.cpp).
    auto *proc = new QProcess;
    consolelog::watch(proc);
    connect(proc, &QProcess::finished, proc, &QObject::deleteLater);
    auto finished = std::make_shared<bool>(false);
    setBusy(true);
    showStatus(tr("Importing frame-time logs and matching recorded game sessions…"), theme::MUTED, 0);
    connect(proc, &QProcess::finished, this,
        [this, proc, finished](int code, QProcess::ExitStatus st) {
            if (*finished) return;
            *finished = true;
            const QString output = QString::fromUtf8(proc->readAllStandardOutput()).right(5000);
            const QString error = QString::fromUtf8(proc->readAllStandardError()).right(1000);
            setBusy(false);
            const bool ok = st == QProcess::NormalExit && code == 0;
            showStatus(ok ? tr("Game telemetry imported. Open Measured Game Sessions to see the results.")
                          : tr("Game telemetry import failed."), ok ? theme::OK : theme::WARN, 12000);
            QMessageBox::information(this, tr("Game telemetry import"),
                (output.isEmpty() ? error : output + (error.isEmpty() ? QString() : QStringLiteral("\n") + error)));
        });
    connect(proc, &QProcess::errorOccurred, this, [this, proc, finished](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || *finished) return;
        *finished = true;
        setBusy(false);
        QMessageBox::warning(this, tr("Game telemetry import"), proc->errorString());
        proc->deleteLater();
    });
    QStringList args{CALIBRATE, QStringLiteral("--field")};
    args.append(files);
    proc->start(pkexec, args);
}

// Below this stability score a decision counts as risky (application_advice in autotune.rs).
static constexpr double RISK_FLAG = -0.05;

void OptimizeTab::showAutotuneReport(const QJsonObject &d, const QStringList &notLoaded, bool exploreOnly) {
    if (!studio_) buildAllRows();  // reads or sets the editors of rows on any page
    const QJsonObject preset = d.value("preset").toObject();
    const QJsonObject values = preset.value("values").toObject();
    const QJsonObject why = d.value("rationale").toObject();
    const QString goal = d.value("goal").toString();

    const auto session = unlock::Manager::instance().writeSession();
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("autotuneProgress"));
    dlg.setWindowTitle(tr("Autotune — %1").arg(d.value("goal_label").toString()));
    dlg.resize(980, 650);
    auto *root = new QVBoxLayout(&dlg);
    auto *tabs = new QTabWidget;
    root->addWidget(tabs, 1);
    const auto scrollPage = [this, tabs](const QString &title) {
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        layout->setSpacing(6);
        scroll->setWidget(page);
        tabs->addTab(scroll, QString(title).replace(QLatin1Char('&'), QStringLiteral("&&")));
        return layout;
    };
    auto *v = scrollPage(tr("Summary & evidence"));
    if (exploreOnly && !studio_) {  // the Experimental page keeps the proposal and decides beside its list
        auto *notice = new QLabel(d.contains(QStringLiteral("context_changed"))
            ? tr("Autotune finished, but the power profile changed during the request. "
                          "The result is read-only; run Autotune again before applying.")
            : tr("Explore is a read-only report. Values below come from this result, not the editable optimization table. Use these weights to run a new Autotune before saving or applying."));
        notice->setWordWrap(true);
        v->addWidget(notice);
    }
    auto *head = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Machine</b>&nbsp; %1").arg(d.value("profile_summary").toString().toHtmlEscaped()));
    head->setWordWrap(true);
    head->setTextFormat(Qt::RichText);
    head->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(head);
    const auto masked = d.value(QStringLiteral("calibration_evidence")).toObject()
        .value(QStringLiteral("masked_battery_power_rows")).toInteger();
    if (masked > 0) {
        auto *note = new QLabel(tr("%1 old battery power measurements were excluded. Run the Idle phase again on battery to refresh the power objective.").arg(masked));
        note->setWordWrap(true);
        v->addWidget(note);
    }
    const QJsonObject timings = d.value(QStringLiteral("timings_ms")).toObject();
    if (!timings.isEmpty()) {
        const QString mode = d.value(QStringLiteral("explore_mode")).toString(QStringLiteral("fast"));
        auto *perf = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>%1</b> · Inputs %2 ms · Model %3 ms · Decision %4 ms · Total %5 ms")
            .arg(mode.toHtmlEscaped())
            .arg(timings.value("inputs").toInteger())
            .arg(timings.value("model").toInteger())
            .arg(timings.value("decision").toInteger())
            .arg(timings.value("total").toInteger()));
        perf->setTextFormat(Qt::RichText);
        perf->setWordWrap(true);
        v->addWidget(perf);
    }
    if (d.value(QStringLiteral("explore_available")).toBool()) {
        auto *hint = new QLabel(studio_ ? tr("Fast result: other balances and close calls were skipped. “Explore…” beside the proposal works them out.")
            : QCoreApplication::translate("OptimizeTab", "Fast result: trade-offs and weight sensitivity were skipped. Use Explore after closing this report to calculate comparisons on demand."));
        hint->setWordWrap(true);
        v->addWidget(hint);
    }
    if (const QJsonObject a = d.value(QStringLiteral("application_advice")).toObject(); !a.isEmpty()) {
        // Proposed, different from the boot value, different from the live value and added by the editor are
        // four numbers: one count of "settings" read as if all of them were changes.
        const auto n = [&a](const char *k) { return a.value(QLatin1String(k)).toInt(); };
        QStringList lines{tr("Suggested next step: %1").arg(QCoreApplication::translate("OptimizeTab", a.value(QStringLiteral("text")).toString().toUtf8().constData()))};
        if (a.contains(QStringLiteral("differs_from_boot"))) {
            int unknownBoot = 0, unknownLive = 0;
            for (const auto &x : d.value(QStringLiteral("decisions")).toArray()) {
                unknownBoot += x.toObject().value(QStringLiteral("differs_from_boot")).isNull();
                unknownLive += x.toObject().value(QStringLiteral("differs_from_live")).isNull();
            }
            lines << tr("Proposed: %1 · differ from the boot value: %2 (unknown: %3) · differ from the live value: %4 (unknown: %5)")
                         .arg(n("settings")).arg(n("differs_from_boot")).arg(unknownBoot).arg(n("differs_from_live")).arg(unknownLive);
            if (!exploreOnly) {
                int filled = 0;
                for (const auto &k : collectValues().keys()) filled += !values.contains(k);
                if (filled) lines << tr("The editor also checked %1 setting(s) Autotune did not propose, at their boot or live value.").arg(filled);
            }
            lines << tr("Effects: %1 uncertain · %2 measured, too small to see · %3 measured, not decided yet · %4 never measured")
                         .arg(n("uncertain_effects")).arg(n("no_effect_seen")).arg(n("effect_unknown")).arg(n("not_modelled"));
        }
        auto *label = new QLabel(lines.join(QLatin1Char('\n')));
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(label);
    }
    if (const QString ev = d.value(QStringLiteral("evidence_summary")).toString(); !ev.isEmpty()) {
        auto *evl = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Observed</b>&nbsp; %1").arg(ev.toHtmlEscaped()));
        evl->setWordWrap(true);
        evl->setTextFormat(Qt::RichText);
        evl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(evl);
    }

    {
        QStringList w;
        const QJsonObject wo = d.value(QStringLiteral("weights")).toObject();
        for (const char *k : WEIGHT_KEYS) w << QStringLiteral("%1 %2").arg(autotunereport::objectiveName(QLatin1String(k))).arg(wo.value(k).toDouble(), 0, 'f', 2);
        QStringList extra;
        for (const auto &c : d.value(QStringLiteral("constraints")).toArray()) extra << tr("constraint: %1").arg(c.toString());
        for (const auto &i : d.value(QStringLiteral("live_issues")).toArray()) {
            const QJsonObject o = i.toObject();
            extra << tr("live %1: %2").arg(o.value("key").toString(), o.value("message").toString());
        }
        auto *wl = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Weights</b>&nbsp; %1%2").arg(w.join(QStringLiteral(" · ")).toHtmlEscaped(),
            extra.isEmpty() ? QString() : QStringLiteral("<br>") + extra.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"))));
        wl->setWordWrap(true);
        wl->setTextFormat(Qt::RichText);
        wl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(wl);
        if (const auto margins = d.value("margins").toObject(); !margins.isEmpty()) {
            auto *thresholds = muted(tr("Win thresholds: Autotune %1 · Calibration %2")
                .arg(margins.value("estimate").toDouble(), 0, 'f', 3).arg(margins.value("measured").toDouble(), 0, 'f', 3));
            v->addWidget(thresholds);
        }
        // Context, joint-model and evidence messages (older reports mixed them into "constraints").
        if (const QJsonArray notes = d.value(QStringLiteral("notes")).toArray(); !notes.isEmpty()) {
            QStringList nl;
            for (const auto &n : notes) nl << n.toString().toHtmlEscaped();
            auto *btn = new QToolButton;
            btn->setText(tr("Notes / Evidence (%1)").arg(notes.size()));
            btn->setCheckable(true);
            btn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            btn->setArrowType(Qt::RightArrow);
            auto *body = new QLabel(nl.join(QStringLiteral("<br>")));
            body->setWordWrap(true);
            body->setTextFormat(Qt::RichText);
            body->setTextInteractionFlags(Qt::TextSelectableByMouse);
            body->hide();
            connect(btn, &QToolButton::toggled, body, [btn, body](bool on) { body->setVisible(on); btn->setArrowType(on ? Qt::DownArrow : Qt::RightArrow); });
            v->addWidget(btn);
            v->addWidget(body);
        }
    }
    v->addStretch();
    auto *recommendations = new QWidget;
    v = new QVBoxLayout(recommendations);
    tabs->addTab(recommendations, tr("Recommendations"));
    // Source / confidence columns only when the report carries "decisions" (older helpers: old layout).
    const QHash<QString, QJsonObject> dec = autotunereport::decisionsByKey(d);
    const QJsonObject scores = d.value(QStringLiteral("scores")).toObject();
    const bool rich = !dec.isEmpty();
    const QHash<QString, QString> since = autotunereport::changedSinceLast(d);
    auto *evidence = new QPushButton(tr("Calibration Confidence Explorer…"));
    evidence->setToolTip(tr("Inspect sample coverage, uncertainty and which knob needs more evidence; read-only."));
    connect(evidence, &QPushButton::clicked, &dlg, [this, d] { insights::show(this, tr("Calibration Confidence"), insights::confidence(d)); });
    v->addWidget(evidence);
    auto *onlyChanges = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Only changes"));
    auto *filters = new QHBoxLayout;
    filters->addWidget(onlyChanges);
    auto *search = new QLineEdit;
    search->setPlaceholderText(tr("Search settings, sources and rationale…"));
    filters->addWidget(search, 1);
    v->addLayout(filters);
    auto *table = new QTableWidget(0, rich ? 6 : 4);
    if (rich) table->setHorizontalHeaderLabels({tr("Group"), tr("Setting"), tr("Value"), tr("Source"), tr("Confidence"), tr("Why (for this machine)")});
    else table->setHorizontalHeaderLabels({tr("Group"), tr("Setting"), tr("Value"), tr("Why (for this machine)")});
    table->verticalHeader()->hide();
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(exploreOnly ? QAbstractItemView::SingleSelection : QAbstractItemView::ExtendedSelection);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setWordWrap(true);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    for (int c = 3; c < table->columnCount() - 1; ++c) table->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(table->columnCount() - 1, QHeaderView::Stretch);
    // What-if: the user's current weights for this goal against the weights this report was computed with.
    // The scores were made with `weights_used`: `weights` plus the CPU-GPU budget credit on power.
    const QJsonObject adapted = d.value(QStringLiteral("weights")).toObject();
    const QJsonObject reportWeights = d.contains(QStringLiteral("weights_used")) ? d.value(QStringLiteral("weights_used")).toObject() : adapted;
    QJsonObject nowWeights = reportWeights;
    if (const QJsonObject w = autotuneWeights(goal); !w.isEmpty()) for (auto it = w.begin(); it != w.end(); ++it) nowWeights[it.key()] = it.value();
    if (const double credit = reportWeights.value("power").toDouble() - adapted.value("power").toDouble(); credit > 0 && autotuneWeights(goal).contains("power"))
        nowWeights["power"] = std::min(3.0, nowWeights.value("power").toDouble() + credit);
    auto add = [table, rich, &dec, &scores, reportWeights, nowWeights](const QString &key, const QString &g, const QString &name, const QString &val, const QString &reason, bool changes, const QStringList &facts = {}) {
        const int r = table->rowCount();
        table->insertRow(r);
        auto *a = new QTableWidgetItem(g), *b = new QTableWidgetItem(name), *c = new QTableWidgetItem(val), *e = new QTableWidgetItem(reason);
        if (changes) { QFont f = c->font(); f.setBold(true); c->setFont(f); }
        else c->setToolTip(QCoreApplication::translate("OptimizeTab", "Already the live value."));
        for (auto *it : {a, b, c, e}) it->setToolTip(reason);
        a->setData(Qt::UserRole, changes);
        a->setData(Qt::UserRole + 1, key);
        a->setData(Qt::UserRole + 2, facts);
        table->setItem(r, 0, a); table->setItem(r, 1, b); table->setItem(r, 2, c);
        if (!rich) { table->setItem(r, 3, e); return; }
        const QJsonObject o = dec.value(key);
        auto *s = new QTableWidgetItem(autotunereport::badge(o.value(QStringLiteral("source")).toString()));
        auto *k = new QTableWidgetItem(autotunereport::confidence(o));
        const QJsonArray traceArr = scores.value(key).toArray();
        const QString trace = autotunereport::scoreTrace(traceArr);
        QString tip = trace.isEmpty() ? reason : tr("Scores (value → U): %1").arg(trace);
        // One row per candidate: what it does to latency, throughput and power (before weighting).
        for (const auto &cv : traceArr) {
            const QJsonObject co = cv.toObject();
            if (const QString t = autotunereport::tradeoff(co); !t.isEmpty()) {
                const QJsonValue v = co.value(QStringLiteral("value"));
                tip += QStringLiteral("\n  %1: %2").arg(v.isString() ? v.toString() : QString::number(v.toDouble(), 'g', 12), t);
            }
        }
        if (nowWeights != reportWeights) {
            const int w = autotunereport::winnerUnder(traceArr, nowWeights);
            const QString by = autotunereport::decidingObjective(traceArr, reportWeights, nowWeights);
            if (w >= 0 && !by.isEmpty()) {
                const QJsonValue v = traceArr.at(w).toObject().value(QStringLiteral("value"));
                tip += QLatin1Char('\n') + tr("With your current weights: %1 would probably win (decided by the %2 weight). Approximate: this setting alone, without the joint search.")
                           .arg(v.isString() ? v.toString() : QString::number(v.toDouble(), 'g', 12), autotunereport::objectiveName(by));
            }
        }
        for (auto *it : {s, k}) { it->setToolTip(tip); it->setData(Qt::UserRole, !trace.isEmpty()); }
        table->setItem(r, 3, s); table->setItem(r, 4, k); table->setItem(r, 5, e);
    };
    // Risk, support, readback and undo of one recommendation, for the details under the table.
    const QJsonArray owned = state_.value(QStringLiteral("keys")).toArray();
    const auto actionFacts = [this, &owned, &dec](const Row &r, double penalty, bool known, bool changes) {
        const QJsonValue boot = dec.value(r.key).value(QStringLiteral("differs_from_boot"));
        QStringList risk, support{r.available ? tr("Available") : tr("Not present on this kernel/hardware")};
        if (r.risky()) risk << tr("May adversely affect stability, temperature or idle power consumption.");
        if (penalty < RISK_FLAG) risk << tr("Stability penalty in this report: %1").arg(penalty, 0, 'f', 2);
        if (!r.conflict.isEmpty()) risk << r.conflict;
        if (!r.shadowedBy.isEmpty()) support << tr("Covered by %1").arg(r.shadowedBy);
        const QString undo = !r.available ? tr("Nothing is written.")
            : owned.contains(r.key) ? tr("Restore originals returns the value saved before Centurion first changed it.")
            : !known ? tr("The helper reads and saves the value first; a value it cannot read is not overwritten.")
            : !changes ? tr("Already the live value.")
            : tr("Restore originals returns the value held just before Apply (now %1).").arg(r.current);
        return QStringList{tr("Risk: %1").arg(risk.isEmpty() ? tr("not flagged") : risk.join(QLatin1Char(' '))),
                           tr("Support: %1").arg(support.join(QStringLiteral(" · "))),
                           tr("Live value: %1 (%2)").arg(r.current.isEmpty() ? tr("Unknown") : r.current, readbackQuality(r)),
                           tr("Against the boot value: %1").arg(!boot.isBool() ? tr("Unknown") : boot.toBool() ? tr("differs") : tr("the same")),
                           tr("Undo: %1").arg(undo)};
    };
    int changing = 0;
    for (const char *gname : GROUPS) {
        for (const Row &r : rows_) {
            if (r.group != QLatin1String(gname) || !values.contains(r.key) || notLoaded.contains(r.key)) continue;
            const QString proposed = tuningview::valueText(values.value(r.key));
            const QString shown = exploreOnly ? proposed : (r.combo ? r.combo->currentText() : editorValue(r));
            const bool known = r.available && !r.cached && !readbackStale_ && !r.current.isEmpty();
            const bool ch = !known || (exploreOnly ? proposed != r.current : differs(r));
            changing += ch;
            const QString was = since.value(r.key);
            const double penalty = dec.value(r.key).value(QStringLiteral("risk")).toDouble();
            const bool flagged = r.risky() || !r.conflict.isEmpty() || penalty < RISK_FLAG;
            add(r.key, r.group, (flagged ? QStringLiteral("⚠ ") : QString()) + r.label, shown + (!known ? QStringLiteral(" (%1)").arg(readbackQuality(r)) : ch ? QString() : QStringLiteral("  (=)")) + (was.isEmpty() ? QString() : QStringLiteral("  ↻")),
                was.isEmpty() ? why.value(r.key).toString() : tr("Changed since the last autotune: %1. %2").arg(was, why.value(r.key).toString()), ch, actionFacts(r, penalty, known, ch));
        }
    }
    const QJsonObject run = preset.value("run").toObject();
    if (why.contains("run"))
        add(QStringLiteral("run"), tr("Launch"), tr("Game launch boost"),
            QStringLiteral("nice %1 · %2%3").arg(run.value("nice").toInt()).arg(run.value("affinity").toString(),
                run.value("timerslack_ns").toInt(0) > 0 ? tr(" · precise timers") : QString())
                + (run.value("slice_us").toInt(0) > 0 ? tr(" · slice %1 µs").arg(run.value("slice_us").toInt()) : QString()), why.value("run").toString(), true);
    table->resizeRowsToContents();
    // Again with the width the last column has on screen: the text in it wraps.
    QTimer::singleShot(0, table, &QTableWidget::resizeRowsToContents);
    onlyChanges->setText(tr("Changes or unverified"));
    auto *count = new QLabel;
    filters->addWidget(count);
    const auto filter = [table, search, onlyChanges, count] {
        int visible = 0;
        for (int r = 0; r < table->rowCount(); ++r) {
            const QString q = search->text().trimmed();
            bool match = q.isEmpty();
            for (int c = 0; c < table->columnCount(); ++c) {
                auto *item = table->item(r, c);
                if (item) match |= item->text().contains(q, Qt::CaseInsensitive) || item->toolTip().contains(q, Qt::CaseInsensitive);
            }
            const bool show = match && (!onlyChanges->isChecked() || table->item(r, 0)->data(Qt::UserRole).toBool());
            table->setRowHidden(r, !show);
            visible += show;
        }
        count->setText(tr("%1 / %2").arg(visible).arg(table->rowCount()));
    };
    connect(onlyChanges, &QCheckBox::toggled, table, filter);
    connect(search, &QLineEdit::textChanged, table, filter);
    filter();
    auto *split = new QSplitter(Qt::Vertical);
    split->addWidget(table);
    auto *detail = new QPlainTextEdit;
    detail->setReadOnly(true);
    detail->setPlaceholderText(tr("Select a recommendation to inspect its rationale and candidate scores."));
    detail->setAccessibleName(tr("Recommendation details"));
    split->addWidget(detail);
    split->setStretchFactor(0, 4); split->setStretchFactor(1, 1);
    connect(table, &QTableWidget::currentCellChanged, detail, [table, detail](int r, int, int, int) {
        QStringList lines;
        if (r >= 0) lines << table->item(r, 0)->data(Qt::UserRole + 2).toStringList();
        if (r >= 0) for (int c = 0; c < table->columnCount(); ++c) {
            const auto *item = table->item(r, c);
            if (!item) continue;
            lines << table->horizontalHeaderItem(c)->text() + QStringLiteral(": ") + item->text();
            if (c >= 3 && item->data(Qt::UserRole).toBool()) lines << item->toolTip();
        }
        detail->setPlainText(lines.join(QStringLiteral("\n")));
    });
    v->addWidget(split, 1);
    if (!exploreOnly) {
        const auto initialSelection = collectValues();
        auto *stage = new QPushButton(tr("Keep only selected recommendations checked"));
        stage->setToolTip(tr("Select rows with Ctrl or Shift. Only the selected setting rows remain checked in the draft; nothing is applied. Launch configuration is unchanged."));
        v->addWidget(stage);
        connect(stage, &QPushButton::clicked, &dlg, [this, &dlg, table, values, initialSelection] {
            QSet<QString> keys;
            for (const auto &index : table->selectionModel()->selectedRows()) {
                const QString key = table->item(index.row(), 0)->data(Qt::UserRole + 1).toString();
                if (!values.contains(key) || !initialSelection.contains(key) || table->isRowHidden(index.row())) {
                    QMessageBox::warning(&dlg, tr("Recommendation selection"), tr("Select only available setting recommendations, not launch or unavailable rows.")); return;
                }
                keys.insert(key);
            }
            if (keys.isEmpty()) return;
            if (busy_ || autoRunning_ || initialSelection != collectValues()) {
                QMessageBox::warning(&dlg, tr("Recommendation selection"), tr("The draft changed during review. Reopen the report before selecting recommendations.")); return;
            }
            for (const auto &key : keys) {
                const Row *r = row(key);
                if (!r || !r->available || !r->include || !r->shadowedBy.isEmpty() || !validFor(*r, editorValue(*r)) || wouldShadow(key, editorValue(*r), keys)) {
                    QMessageBox::warning(&dlg, tr("Recommendation selection"), tr("A selected setting is no longer available or overlaps another selected setting.")); return;
                }
            }
            // Only selection changes. Keep the existing Apply checked and autotune verification path.
            for (Row &r : rows_) if (r.include) { const QSignalBlocker blocker(r.include); r.include->setChecked(keys.contains(r.key)); }
            applyShadows(); for (Row &r : rows_) markRow(r);
            showStatus(tr("Selected recommendations staged; no settings applied.")); dlg.reject();
        });
    }
    v = scrollPage(tr("Predictions & trade-offs"));
    auto *predictionNote = new QLabel(tr("Model estimates and uncertainty are not measured benchmark gains. Missing predictions mean unavailable evidence, not zero effect."));
    predictionNote->setWordWrap(true);
    v->addWidget(predictionNote);

    // What the calibrated part is predicted to do, other trade-offs on the same data, and the
    // decisions a small change of the weights would flip.
    const auto objectives = [](const QJsonObject &o) {
        QStringList p;
        for (const char *k : {"latency", "throughput", "power", "memory"}) {
            const QJsonArray a = o.value(QLatin1String(k)).toArray();
            if (a.size() == 2 && a[0].isDouble() && a[1].isDouble() && std::isfinite(a[0].toDouble()) && std::isfinite(a[1].toDouble()) && a[1].toDouble() >= 0) p << QStringLiteral("%1 %2 % ± %3").arg(autotunereport::objectiveName(QLatin1String(k))).arg(a[0].toDouble() * 100.0, 0, 'f', 1).arg(a[1].toDouble() * 100.0, 0, 'f', 1);
        }
        return p.join(QStringLiteral(" · "));
    };
    if (const QJsonObject pr = d.value(QStringLiteral("predicted")).toObject(); !pr.isEmpty()) {
        auto *l = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Predicted</b>&nbsp; (calibrated settings, against the boot state) %1").arg(objectives(pr).toHtmlEscaped()));
        l->setTextFormat(Qt::RichText);
        l->setWordWrap(true);
        v->addWidget(l);
    }
    if (d.value(QStringLiteral("explore_truncated")).toBool()) {
        auto *l = new QLabel(QCoreApplication::translate("OptimizeTab", "Trade-offs / sensitivity cut short (time budget): the list below is partial."));
        l->setWordWrap(true);
        v->addWidget(l);
    }
    const QJsonArray alts = d.value(QStringLiteral("alternatives")).toArray();
    bool rerun = false;
    if (!alts.isEmpty()) {
        auto *ab = new QGroupBox(QCoreApplication::translate("OptimizeTab", "Other trade-offs on the same measurements"));
        auto *al = new QVBoxLayout(ab);
        al->setSpacing(4);
        for (const auto &x : alts) {
            const QJsonObject a = x.toObject();
            QStringList ch;
            for (const auto &c : a.value(QStringLiteral("changes")).toArray()) {
                const QJsonObject o = c.toObject();
                ch << QStringLiteral("%1 %2 → %3").arg(o.value("key").toString(), o.value("from").toString(QStringLiteral("(leave)")), o.value("value").toString(QStringLiteral("(leave)")));
            }
            auto *row = new QHBoxLayout;
            auto *l = new QLabel(QStringLiteral("<b>%1</b><br>%2<br><span style='color:gray'>%3</span>").arg(a.value("label").toString().toHtmlEscaped(),
                                    ch.join(QStringLiteral(" · ")).toHtmlEscaped(), objectives(a.value(QStringLiteral("predicted")).toObject()).toHtmlEscaped()));
            l->setTextFormat(Qt::RichText);
            l->setWordWrap(true);
            l->setTextInteractionFlags(Qt::TextSelectableByMouse);
            row->addWidget(l, 1);
            auto *use = new QPushButton(QCoreApplication::translate("OptimizeTab", "Use these weights"));
            use->setToolTip(QCoreApplication::translate("OptimizeTab", "Saves this trade-off's weights for the goal and runs Autotune again."));
            const QJsonObject wts = a.value(QStringLiteral("weights")).toObject();
            connect(use, &QPushButton::clicked, &dlg, [&dlg, &rerun, goal, wts] {
                storeAutotuneWeights(goal, wts);
                rerun = true;
                dlg.reject();
            });
            row->addWidget(use, 0, Qt::AlignTop);
            al->addLayout(row);
        }
        v->addWidget(ab);
    }
    if (const QJsonArray sens = d.value(QStringLiteral("sensitivity")).toArray(); !sens.isEmpty()) {
        QStringList lines;
        for (const auto &x : sens) {
            const QJsonObject o = x.toObject();
            QStringList f;
            for (const auto &y : o.value(QStringLiteral("flips")).toArray()) f << y.toString();
            lines << QStringLiteral("%1 = %2: %3").arg(o.value("key").toString(), o.value("value").toString(QStringLiteral("(leave)")), f.join(QStringLiteral("; ")));
        }
        QStringList untried;
        for (const auto &x : d.value(QStringLiteral("sensitivity_untried")).toArray()) untried << autotunereport::objectiveName(x.toString());
        if (!untried.isEmpty()) lines << tr("Not tried: the weights of %1.").arg(untried.join(QStringLiteral(", ")));
        auto *l = muted(tr("Close calls (a weight 30 % lower / higher changes them):") + QLatin1Char('\n') + lines.join(QLatin1Char('\n')));
        l->setWordWrap(true);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(l);
    }

    QStringList off, forGoal;
    const auto unneeded = autotunereport::leftOut(d, true);
    for (const auto &s : d.value("skipped").toArray()) {
        const QString key = s.toObject().value("key").toString(), reason = s.toObject().value("why").toString();
        if (unneeded.contains(key)) { forGoal << key; continue; }
        const Row *r = row(key);
        off << (reason.isEmpty() || !r || !r->available ? key : QStringLiteral("%1 (%2)").arg(key, reason));
    }
    off << notLoaded;
    off.removeDuplicates();
    auto *foot = muted((studio_ ? tr("%1 proposed values; %2 of them differ from now or could not be read. Nothing is written before Apply.%3")
                                  : exploreOnly ? tr("Explore only: %1 proposed values; %2 displayed rows differ or have unverified live values. The editor was not changed.%3")
                                  : tr("%1 proposed values; %2 displayed rows differ or have unverified live values. Nothing has been written to hardware: review selections in the tab, then Apply checked.%3"))
                           .arg(values.size() - notLoaded.size()).arg(changing)
                           .arg(off.isEmpty() ? QString() : tr("\nNot offered on this machine/kernel: ") + off.join(QStringLiteral(", "))));
    if (!forGoal.isEmpty()) foot->setText(foot->text() + QLatin1Char('\n') + workloadnote::tr(QT_TRANSLATE_NOOP("WorkloadNote", "Left out for this goal: %1")).arg(forGoal.join(QStringLiteral(", "))));
    v->addWidget(foot);
    v->addStretch();
    tabs->setCurrentWidget(recommendations);

    auto *bb = new QDialogButtonBox;
    auto *save = exploreOnly || !session ? nullptr : bb->addButton(tr("Save as preset…"), QDialogButtonBox::AcceptRole);
    QPushButton *saveGame = !exploreOnly && session && goal == QLatin1String("gaming") ? bb->addButton(tr("Save + ★ use for games"), QDialogButtonBox::AcceptRole) : nullptr;
    bb->addButton(tr("Close"), QDialogButtonBox::RejectRole);
    root->addWidget(bb);
    bool forGames = false;
    if (save) connect(save, &QPushButton::clicked, &dlg, &QDialog::accept);
    if (saveGame) connect(saveGame, &QPushButton::clicked, &dlg, [&] { forGames = true; dlg.accept(); });
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) {
        if (rerun) QTimer::singleShot(0, this, [this] { runAutotune(); });
        return;
    }

    if (exploreOnly || !unlock::Manager::instance().canWrite(session)) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save autotuned preset"),
        tr("Preset name (letters, digits, space, _ - .):"), QLineEdit::Normal, d.value("name").toString(), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (!validPresetName(name)) { QMessageBox::warning(this, tr("Save preset"), tr("Invalid name.")); return; }
    if (QFile::exists(presetsDir() + '/' + name + ".json") &&
        QMessageBox::question(this, tr("Save preset"), tr("Overwrite \"%1\"?").arg(name)) != QMessageBox::Yes) return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    // What is saved is what the tab now holds (the user may have edited rows
    // while the report was open), plus the autotune record and summary.
    const QJsonObject p = draftPreset(collectValues());
    QString err;
    if (!writeUserPreset(name, p, &err)) { QMessageBox::critical(this, tr("Save preset"), err); return; }
    loadedPreset_ = name;
    reloadPresets(name);
    approvePreset(name, p, [this, name, forGames] {
        if (forGames) useForGames();
        else showStatus(tr("Saved \"%1\".").arg(name), theme::OK);
    });
}

// Only a *matching*, recent ABBA proof can authorize a high-risk autotuned
// preset. The signature is root-owned; older verification records do not
// carry the exact value snapshot and therefore cannot be treated as proof.
static bool verifiedAutotunePreset(const QString &name, const QJsonObject &values, const QJsonObject &criteria) {
    QFile signatureFile(QStringLiteral("/var/lib/centurion/signature.json"));
    // A calibration signature may be several MiB (unlike a 256 KiB preset).
    // Use the same 8 MiB upper bound as calib::MAX_FILE; fail closed.
    if (!signatureFile.open(QIODevice::ReadOnly) || signatureFile.size() > (8LL << 20)) return false;
    const QJsonObject signature = QJsonDocument::fromJson(signatureFile.readAll()).object();
    const QJsonArray records = signature.value(QStringLiteral("verify")).toArray();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    for (int i = records.size() - 1; i >= 0; --i) {
        const QJsonObject v = records.at(i).toObject();
        if (v.value(QStringLiteral("preset")).toString() != name ||
            !sameVerificationValues(v.value(QStringLiteral("verified_values")).toObject(), values)) continue;
        if (v.value(QStringLiteral("verification_v")).toDouble(-1) != 3. ||
            !v.value("coverage_confirmed").toBool() || !v.value("context_confirmed").toBool() ||
            diagsrc::bootId().isEmpty() || v.value("boot_id").toString() != diagsrc::bootId() ||
            !v.value("restore_confirmed").toBool() || !v.value("ended_early").isNull() ||
            v.value("oom_kills").toObject().value("boot").toInt(-1) != 0 ||
            v.value("oom_kills").toObject().value("preset").toInt(-1) != 0 ||
            v.value(QStringLiteral("goal")) != criteria.value(QStringLiteral("goal")) ||
            (v.value(QStringLiteral("weights")).toObject() != criteria.value(QStringLiteral("weights")).toObject() &&
             v.value(QStringLiteral("weight_overrides")).toObject() != criteria.value(QStringLiteral("weights")).toObject()) ||
            !v.value(QStringLiteral("paired")).toBool() ||
            !v.value(QStringLiteral("complete")).toBool() ||
            !v.value(QStringLiteral("passed")).toBool() ||
            v.value(QStringLiteral("rounds")).toInt() < 3 ||
            !v.value(QStringLiteral("skipped")).isArray() ||
            !v.value(QStringLiteral("skipped")).toArray().isEmpty()) return false;
        const double when = v.value(QStringLiteral("t")).toDouble(-1);
        if (!(when > 0 && when <= now && now - when <= 24 * 3600)) return false;
        const QJsonArray ci = v.value(QStringLiteral("decision_ci")).toArray();
        if (ci.size() != 2 || !ci.at(0).isDouble() || !ci.at(1).isDouble() ||
            ci.at(0).toDouble() <= 0.0 || ci.at(1).toDouble() < ci.at(0).toDouble()) return false;
        return true;
    }
    return false;
}

// ── apply / restore ─────────────────────────────────────────────────────────

void OptimizeTab::applySelected(const QString &home) {
    if (privileged::coSearchActive() && (home.isEmpty() || home == QLatin1String("kernel"))) {
        showStatus(privileged::coSearchUnavailable(), theme::WARN); return;
    }
    if (!unlock::Manager::instance().unlocked()) return;
    const QJsonObject values = valuesToApply(home);
    if (values.isEmpty()) { QMessageBox::information(this, tr("Apply"), tr("No row is checked.")); return; }
    const QJsonObject instances = selectedStorage(values, true);
    const QStringList risky = riskyChanges(values);
    QString summary = tr("Apply %1 selected setting(s) to the running system? This does not save a boot preset.").arg(values.size());
    if (!risky.isEmpty()) summary += tr("\n\nThese changes can cost stability, heat or idle power:\n") + risky.join(QLatin1Char('\n'));
    QMessageBox preview(risky.isEmpty() ? QMessageBox::Question : QMessageBox::Warning,
        tr("Apply Preview"), summary, QMessageBox::Yes | QMessageBox::No, this);
    preview.setTextFormat(Qt::PlainText);
    preview.setDetailedText(changePreview(values, false));
    preview.setDefaultButton(QMessageBox::No);
    if (preview.exec() != QMessageBox::Yes) return;
    QJsonObject verifiedFor;
    if (home.isEmpty() && !confirmAutotuneRisk(loadedPreset_, values, autotuneOrigin_.value(QStringLiteral("autotune")).toObject(), &verifiedFor)) return;
    applyValues(values, loadedPreset_, verifiedFor, false, instances, true);
}

QStringList OptimizeTab::riskyChanges(const QJsonObject &values, int level, QStringList *keys) const {
    QStringList risky;
    for (const Row &r : rows_) if (values.contains(r.key) && r.riskOf(values.value(r.key)) >= level && differs(r)) {
        risky << "• " + r.label + " → " + (r.combo ? r.combo->currentText() : editorValue(r));
        if (keys) *keys << r.key;
    }
    return risky;
}

bool OptimizeTab::confirmCritical(const QJsonObject &values, QJsonObject *confirmed) {
    QStringList keys;
    const QStringList lines = riskyChanges(values, tuneplan::Critical, &keys);
    for (int i = 0; i < keys.size(); ++i) {
        if (QMessageBox::warning(this, tr("Apply"), tr("This value can cost data or make a drive or the graphics card disappear. The 20 seconds of a trial may not show it.\n\n%1\n\nTry it?").arg(lines.at(i)),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return false;
        confirmed->insert(keys.at(i), values.value(keys.at(i)));
    }
    return true;
}

/// The helper counts and takes the values back by itself, whether this window lives or not.
void OptimizeTab::offerTrial(const QJsonObject &trial) {
    const QString id = trial.value("id").toString();
    if (id.isEmpty()) return;
    auto *dialog = new QDialog(window());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("tuneTrial"));
    dialog->setWindowTitle(tr("Trying the risky settings"));
    auto *column = new QVBoxLayout(dialog);
    const auto keys = trial.value("keys").toArray();
    QStringList names;
    for (const auto &k : keys) names << words().title(k.toString());
    auto *text = new QLabel(tr("Are sound, picture and mouse smooth? Without an answer the old values come back.") + (names.isEmpty() ? QString() : QStringLiteral("\n\n") + names.join(QLatin1Char('\n'))));
    text->setTextFormat(Qt::PlainText);
    text->setWordWrap(true);
    column->addWidget(text);
    auto *left = new QLabel;
    column->addWidget(left);
    auto *buttons = new QDialogButtonBox;
    auto *keep = buttons->addButton(tr("Keep"), QDialogButtonBox::AcceptRole);
    auto *back = buttons->addButton(tr("Take back"), QDialogButtonBox::RejectRole);
    column->addWidget(buttons);
    const auto decide = [this, id, dialog](bool keep) {
        dialog->close();
        runOp({{"op", keep ? "tune_keep" : "tune_revert"}, {"id", id}}, keep ? tr("Keep") : tr("Take back"), [this, keep](const QJsonObject &reply) {
            if (reply.value("ok").toBool()) showStatus(keep ? tr("Kept the applied settings.") : tr("The old values are back."), theme::OK);
        });
    };
    connect(keep, &QPushButton::clicked, dialog, [decide] { decide(true); });
    connect(back, &QPushButton::clicked, dialog, [decide] { decide(false); });
    auto *clock = new QTimer(dialog);
    const auto tick = [this, dialog, left, deadline = qint64(trial.value("deadline_ms").toDouble())] {
        const qint64 rest = deadline - TrialBar::nowMs();
        left->setText(tr("Old values back in %1 s").arg(std::max<qint64>(0, (rest + 999) / 1000)));
        if (rest > 0) return;
        dialog->close();
        showStatus(tr("Nobody confirmed the risky settings in time, so their old values are back."), theme::WARN, 0);
        refresh();
    };
    connect(clock, &QTimer::timeout, dialog, tick);
    clock->start(250);
    tick();
    dialog->show();
}

// An autotuned preset with potentially destabilizing changes must be
// proved against the *current boot baseline* before Apply. For ordinary
// manual presets the legacy explicit caution confirmation still applies.
bool OptimizeTab::confirmAutotuneRisk(const QString &name, const QJsonObject &values, const QJsonObject &autotune, QJsonObject *verifiedFor) {
    if (autotune.isEmpty()) return true;
    const QJsonObject preset = presetObject(name);
    // Extensive = many rows that actually change something (an autotuned preset checks every row,
    // most of them already at their live value).
    int changed = 0;
    for (const Row &r : rows_) if (values.contains(r.key) && differs(r)) ++changed;
    const QStringList risky = riskyChanges(values);
    // No rows yet (tray, before the first describe): the risk is unknown, so ask.
    if (!rows_.isEmpty() && risky.isEmpty() && changed < 12) return true;
    // The proof holds only from the boot settings; the helper refuses it while other tuning is active.
    bool clean = state_.value("refcount").toInt() == 0;
    for (const auto &key : state_.value("keys").toArray()) clean &= key.toString() == QLatin1String("pci.latency_timer");
    const QJsonObject criteria{{"goal", autotune.value(QStringLiteral("goal"))}, {"weights", autotune.value(QStringLiteral("weights"))}};
    if (clean && verifiedAutotunePreset(name, values, criteria)) { *verifiedFor = criteria; return true; }
    if (!validPresetName(name) || !storeHas(name) || preset.value(QStringLiteral("values")).toObject() != values) {
        QMessageBox::warning(this, tr("Verify before apply"),
            tr("Save these exact settings as a preset and approve its root-owned copy first. "
               "Any changed value invalidates the previous ABBA verification."));
        return false;
    }
    QMessageBox question(QMessageBox::Warning, tr("ABBA verification required"),
        tr("This autotuned preset contains high-risk or extensive changes. "
           "Run a paired ABBA benchmark against your boot settings before applying it? "
           "The test temporarily changes settings, journals originals, and restores them.\n\n"
           "Some settings (SMT, power limits, TCC offset, IRQ affinity, radios…) cannot be measured by ABBA; "
           "a preset containing them never passes and can only be applied without verification."),
        QMessageBox::Cancel, this);
    question.setTextFormat(Qt::PlainText);
    if (!risky.isEmpty()) question.setInformativeText((tr("\n\nThese changes can cost stability, heat or idle power:\n") + risky.join(QLatin1Char('\n'))).trimmed());
    QPushButton *verify = question.addButton(tr("Verify now"), QMessageBox::AcceptRole);
    QPushButton *anyway = question.addButton(tr("Apply without verification"), QMessageBox::DestructiveRole);
    question.exec();
    if (question.clickedButton() == verify) startPresetVerification(name, values, criteria);
    return question.clickedButton() == anyway;
}

void OptimizeTab::applyValues(const QJsonObject &values, const QString &preset, const QJsonObject &verifiedFor, bool approvedPreset,
                              const QJsonObject &storageInstances, bool trial) {
    QJsonObject req{{"op", "apply"}, {"mode", "manual"}, {"values", values}, {"storage_instances", storageInstances}};
    if (approvedPreset) req = QJsonObject{{"op", "apply_preset"}, {"mode", "manual"}};
    if (validPresetName(preset)) req["preset"] = preset;
    if (!verifiedFor.isEmpty()) { req["require_verified"] = true; req["verified_for"] = verifiedFor; }
    // Without a trial the helper writes a risky value only if it was kept on this computer before.
    if (trial && state_.value("refcount").toInt() == 0 && !riskyChanges(values).isEmpty()) {
        QJsonObject confirmed;
        if (!confirmCritical(values, &confirmed)) return;
        req["trial_ms"] = 20000;
        if (!confirmed.isEmpty()) req["confirm"] = confirmed;
    }
    runOp(req, tr("Apply"), [this, values](const QJsonObject &res) {
        const auto result = tuneoutcome::applied(res, values);
        QList<QJsonObject> failed;
        for (const auto &row : tunerefusal::rows({{"values", values}}, res)) if (!tunerefusal::harmless(tunerefusal::code(row))) failed << row;
        const QString why = tunerefusal::report(failed, words());
        if (res.contains(QStringLiteral("rolled_back"))) {
            const bool complete = res.value("rolled_back").toBool();
            const QString text = complete ? tr("Apply failed; the previous values were restored.")
                : tr("Apply failed and not every previous value could be restored. Check the live values, then use Restore originals.");
            showStatus(text, complete ? theme::WARN : theme::DANGER, 15000);
            QMessageBox::warning(this, tr("Apply"), text + QStringLiteral("\n\n") + why);
            return;
        }
        QString msg = tr("Applied: %1 file(s) written").arg(result.written);
        if (result.skipped) msg += tr(", %1 not available").arg(result.skipped);
        const auto omitted = res.value("approval_omitted_keys").toArray();
        if (!omitted.isEmpty()) msg += tr(" · %1 setting(s) omitted from the approved copy").arg(omitted.size());
        if (result.refused) msg += tr(", %1 refused by the kernel (IRQ/PCI, expected)").arg(result.refused);
        if (res.contains(QStringLiteral("guard")))
            msg += tr(" · pressure guard watching %1 memory/writeback setting(s) for %2 s")
                       .arg(res.value("guard").toObject().value("keys").toArray().size()).arg(res.value("guard").toObject().value("seconds").toInt());
        if (result.notStuck > 0) msg += tr(" · %1 value(s) did not stick").arg(result.notStuck);
        const bool verified = result.verified;
        // Clear only unambiguous matches, before opening any modal dialogs.
        for (const auto &key : result.confirmed)
            if (Row *r = row(key)) r->touched = false;
        if (!verified) msg += tr(" · not fully verified");
        showStatus(msg, verified ? theme::OK : theme::WARN, 10000);
        offerTrial(res.value("trial").toObject());
        // Beside a running trial, not in front of it.
        if (!failed.isEmpty()) tuneissues::show(this, tr("Settings that were not applied"), why);
    });
}

OptimizeTab::NamedApply OptimizeTab::applyNamedPreset(const QString &name, bool confirmRisk) {
    if (busy_) return NamedApply::Unavailable;
    const QJsonObject p = presetObject(name);
    if (p.isEmpty()) return NamedApply::Unavailable;
    const auto all = p.value("values").toObject();
    if (all.isEmpty() || !storeFresh(name, p)) {
        showStatus(tr("The saved preset needs approval before it can be applied."), theme::WARN);
        return NamedApply::Unavailable;
    }
    if (studio_) return studio_->applyNamed(name, confirmRisk) ? NamedApply::Started : NamedApply::Declined;
    loadPresetObject(p, nullptr);
    loadedPreset_ = name;
    QJsonObject verifiedFor;
    if (confirmRisk && !confirmAutotuneRisk(name, all, p.value("autotune").toObject(), &verifiedFor)) return NamedApply::Declined;
    applyValues(all, name, verifiedFor, true, {}, confirmRisk);
    return NamedApply::Started;
}

void OptimizeTab::revertRow(const QString &key) {
    runOp({{"op", "restore_keys"}, {"keys", QJsonArray{key}}}, tr("Restore"),
          [this, key](const QJsonObject &res) {
              if (Row *r = row(key)) {
                  const auto result = tuneoutcome::restored(res);
                  if (result.confirmed.size() == 1 && result.confirmed.contains(key)) {
                      r->touched = false; showStatus(tr("Restore reported: %1 (not independently verified)").arg(r->label), theme::MUTED);
                  } else showStatus(tr("Restore not fully confirmed."),theme::WARN);
              }
          });
}

void OptimizeTab::restoreAll(bool confirm) {
    if (busy_ || !active_) return;
    if (confirm) {
        QString msg = tr("Write every saved original value back?");
        if (state_.value("refcount").toInt() > 0)
            msg += tr("\n\n%1 game session(s) are active; their POST hook will then have nothing left to restore.")
                       .arg(state_.value("refcount").toInt());
        if (QMessageBox::question(this, tr("Restore originals"), msg) != QMessageBox::Yes) return;
    }
    runOp({{"op", "restore"}}, tr("Restore"), [this](const QJsonObject &res) {
        const auto result = tuneoutcome::restored(res);
        if (studio_ && result.verified && !result.deferred) { showStatus(tr("Everything Centurion changed is back at its stock value."), theme::OK, 10000); return; }
        if (result.verified)
            for (Row &x : rows_) if (result.confirmed.contains(x.key)) x.touched = false;
        QString message = tr("Restore reported %1 file(s); deferred: %2.").arg(result.restored).arg(result.deferred);
        if (!result.verified) message += tr(" · not fully verified");
        showStatus(message, result.verified ? theme::MUTED : theme::WARN);
    });
}

void OptimizeTab::returnToBootDefaults() {
    if (busy_) return;
    const QString title = tr("Return to boot-guard defaults");
    QFile f(QStringLiteral("/var/lib/centurion/defaults.json"));
    const QJsonObject snap = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    if (snap.value("values").toObject().isEmpty()) {
        QMessageBox::warning(this, title, tr("centurion-boot-guard has not captured boot defaults yet. Enable the centurion-boot-guard service and reboot once."));
        return;
    }
    if (scenes_ && scenes_->busy()) {
        QMessageBox::information(this, title, tr("A scene is being applied right now. Try again when it has finished."));
        return;
    }
    QString msg = tr("Scenes will be paused (no automatic scene changes until you resume them in the Scenes tab), game mode ends, and "
                                 "all %1 Optimizations settings are written back to the values centurion-boot-guard captured at the start of this boot.\n\n"
                                 "Power profile, firmware limits, curves, lighting and the Wi-Fi / Bluetooth radio switches are not part of that snapshot and stay as they are.")
                      .arg(bootDefaults().size());
    if (!snap.value("clean").toBool())
        msg += tr("\n\nNote: that snapshot was taken after TLP or Centurion had already run, so it may not be the pristine kernel default.");
    if (QMessageBox::question(this, title, msg) != QMessageBox::Yes) return;
    if (busy_ || optimizationHelperActive()) {
        QMessageBox::warning(this,tr("Optimization operation"),tr("An optimization helper is still running. Wait for its process to exit before retrying.")); return;
    }
    if (scenes_) {
        QString err;
        if (!scenes_->setPaused(true, &err)) {
            QMessageBox::critical(this, title, tr("Could not pause Scenes: %1").arg(err));
            return;
        }
    }
    runOp({{"op", "restore_defaults"}}, title, [this](const QJsonObject &res) {
        if (!res.contains("snapshot")) { showStatus(tr("Restore not fully confirmed."),theme::WARN); return; }
        const QJsonArray failed = res.value("failed").toArray();
        const auto confirmed = tuneoutcome::confirmedDefaults(res);
        const bool verified = !confirmed.isEmpty();
        for (Row &x : rows_) if (confirmed.contains(x.key)) x.touched = false;
        if (failed.isEmpty()) {
            showStatus(tr("Boot defaults: %1 file(s) written. Scenes are paused. %2").arg(res.value("written").toInt()).arg(verified ? tr("Checked values matched at helper readback") : tr("Not fully verified")), verified ? theme::MUTED : theme::WARN, 10000);
            return;
        }
        QStringList keys;
        for (const QJsonValue &v : failed) keys << v.toString();
        showStatus(tr("%1 setting(s) could not be returned to their boot default.").arg(failed.size()), theme::DANGER, 15000);
        QMessageBox::warning(this, tr("Return to boot-guard defaults"),
                             tr("These settings could not be written back:\n\n%1").arg(keys.join(QStringLiteral(", "))));
    });
}

tunerefusal::Words OptimizeTab::words() const {
    if (studio_) return studio_->wording();
    tunerefusal::Words out;
    const auto find = [this](const QString &key) { const auto it = std::find_if(rows_.cbegin(), rows_.cend(), [&key](const Row &r) { return r.key == key; }); return it == rows_.cend() ? nullptr : &*it; };
    out.title = [find](const QString &key) { const Row *r = find(key); return r && !r->label.isEmpty() ? r->label : key; };
    out.value = [find](const QString &key, const QJsonValue &v) {
        const QString raw = tuningview::valueText(v);
        if (const Row *r = find(key)) for (const Option &o : r->options) if (o.value == raw) return QCoreApplication::translate("OptimizationOptions", o.label.toUtf8().constData());
        return raw;
    };
    return out;
}

QString OptimizeTab::issueDetails(const QJsonObject &request, const QJsonObject &reply) const {
    QStringList lines;
    const bool blocked = tuneissues::restoreBlocked(reply);
    if (blocked) {
        if (const QString old = reply.value("previous_preset").toString(request.value("previous_preset").toString()); !old.isEmpty()) lines << tr("Previous preset: %1").arg(old);
        if (const QString name = request.value("preset").toString(); !name.isEmpty()) lines << tr("Requested preset: %1").arg(name);
    }
    if (reply.contains("rolled_back"))
        lines << (reply.value("rolled_back").toBool() ? tr("Changes rolled back.") : tr("Rollback incomplete. Check the current values."));
    const auto rows = tunerefusal::rows(request, reply);
    if (!rows.isEmpty()) lines << tunerefusal::report(rows, words());
    else if (!reply.value("ok").toBool()) {
        const QString why = reply.value("state_error").toString(reply.value("error").toString());
        lines << (why.isEmpty() ? tr("The helper did not report a reason.") : why);
    }
    if (blocked) lines << tr("After resolving the issue, retry Apply. To discard all current tuning instead, use Back to stock → Everything Centurion changed. Check the restore result before trying another preset.");
    return lines.join(QStringLiteral("\n\n"));
}

void OptimizeTab::approvePreset(const QString &name, const QJsonObject &preset, std::function<void()> then, bool force) {
    if (!busy_) approving_ = {name, preset, then ? then : [] {}};
    QJsonObject req{{"op", "preset_save"}, {"name", name}, {"values", preset.value("values")}, {"storage_targets", preset.value("storage_targets")}};
    if (force) req["force"] = true;
    runOp(req, tr("Approve preset"),
          [this, then, force](const QJsonObject &res) {
              if (!res.value(QStringLiteral("ok")).toBool()) return;
              reloadPresets();
              Q_EMIT presetApprovalCheckRequested();
              if ((force || res.value("dropped").toArray().isEmpty()) && then) then();
          });
}

void OptimizeTab::approveWaiting(QWidget *over, const QStringList &names, std::function<void(const QString &error)> done) {
    auto &manager = unlock::Manager::instance();
    if (!manager.unlocked()) {
        const QPointer<OptimizeTab> self(this);
        if (!manager.requestUnlockFor(over, [self, over, names, done] {
                if (self) self->approveWaiting(over, names, done);
            })) done(tr("Another PIN operation is in progress. Try again when it finishes."));
        return;
    }
    const auto session = manager.writeSession();

    QDialog dialog(over);
    dialog.setObjectName(QStringLiteral("approvePresets"));
    dialog.setWindowTitle(tr("Approve presets"));
    dialog.resize(820, 560);
    auto *layout = new QVBoxLayout(&dialog);
    auto *note = new QLabel(tr("From now on scenes, game launches and shortcuts may write exactly these values without asking you. Nothing is written now. "
                               "A preset whose values changed since you approved it is not ticked: look at its changes first. If you did not make them, do not approve it."));
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *tree = new QTreeWidget;
    tree->setObjectName(QStringLiteral("approvePresetValues"));
    tree->setHeaderLabels({tr("Preset and setting"), tr("Approved before"), tr("To approve")});
    tree->setSelectionMode(QAbstractItemView::NoSelection);
    // The style's own box is black on the dark surface: an unticked preset would look as if it had none.
    theme::setLiveSheet(tree, [] {
        return QStringLiteral("QTreeWidget::indicator { width: 14px; height: 14px; border: 1px solid %1; border-radius: 4px; background: transparent; }"
                              "QTreeWidget::indicator:checked { background: %2; border-color: %2; image: url(:/theme/check.png); }")
            .arg(QLatin1String(theme::MUTED), QLatin1String(theme::ACCENT));
    });
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    layout->addWidget(tree, 1);

    QList<Approval> shown;  // what is on screen is what gets approved, whatever happens to the files meanwhile
    for (const auto &name : names) {
        const auto preset = presetObject(name);
        const auto values = preset.value("values").toObject();
        if (!validPresetName(name) || values.isEmpty()) continue;
        const auto record = readJsonFile(storeFile(name));
        const auto submitted = record.value("submitted_values_json");
        const auto before = submitted.isString() ? QJsonDocument::fromJson(submitted.toString().toUtf8()).object() : record.value("values").toObject();
        const auto targetsBefore = record.value("storage_targets").toObject(), targets = preset.value("storage_targets").toObject();
        struct Line { QString name, before, now; };
        QList<Line> changed, same;
        const auto text = [](const QJsonValue &v) { return v.isUndefined() ? QStringLiteral("—") : profilediff::display(v); };
        QStringList keys = values.keys();
        for (const auto &key : before.keys()) if (!values.contains(key)) keys << key;
        for (const auto &key : keys) {
            const QString known = knobcatalog::title(key), label = known.isEmpty() ? key : QStringLiteral("%1  (%2)").arg(known, key);
            (before.value(key) != values.value(key) ? changed : same) << Line{label, text(before.value(key)), text(values.value(key))};
            if (!before.isEmpty() && targetsBefore.value(key) != targets.value(key))
                changed << Line{tr("%1: drive").arg(label), text(targetsBefore.value(key)), text(targets.value(key))};
        }
        const bool known = !before.isEmpty(), edited = known && !changed.isEmpty();
        auto *top = new QTreeWidgetItem(tree, {name, known ? QString() : tr("never"),
            edited ? tr("%n change(s)", nullptr, int(changed.size())) : known ? tr("same values") : tr("%n setting(s)", nullptr, int(values.size()))});
        top->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        top->setCheckState(0, edited ? Qt::Unchecked : Qt::Checked);
        QFont bold = top->font(0);
        bold.setBold(true);
        top->setFont(0, bold);
        for (const auto &line : changed + same) {
            auto *item = new QTreeWidgetItem(top, {line.name, line.before, line.now});
            for (int c = 0; c < 3; ++c) item->setToolTip(c, item->text(c));
        }
        if (edited) for (int i = 0; i < changed.size(); ++i) top->child(i)->setForeground(2, QColor(theme::WARN));
        top->setExpanded(edited || names.size() == 1);
        shown << Approval{name, preset};
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto *approve = buttons->addButton(tr("Approve"), QDialogButtonBox::AcceptRole);
    layout->addWidget(buttons);
    const auto count = [tree, approve] {
        int n = 0;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) n += tree->topLevelItem(i)->checkState(0) == Qt::Checked;
        approve->setText(n ? tr("Approve %n preset(s)", nullptr, n) : tr("Approve"));
        approve->setEnabled(n > 0);
    };
    connect(tree, &QTreeWidget::itemChanged, &dialog, count);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    count();
    if (dialog.exec() != QDialog::Accepted) return;
    if (!manager.canWrite(session)) { done(tr("Centurion was locked meanwhile. Nothing was approved.")); return; }
    QList<Approval> chosen;
    for (int i = 0; i < shown.size(); ++i) if (tree->topLevelItem(i)->checkState(0) == Qt::Checked) chosen << shown.at(i);
    approveNext(session, std::move(chosen), {}, std::move(done));
}

void OptimizeTab::approveNext(quint64 session, QList<Approval> left, QStringList errors, std::function<void(const QString &error)> done) {
    if (!left.isEmpty() && !unlock::Manager::instance().canWrite(session)) {
        errors << tr("The unlock session ended. Remaining presets were not approved: %1").arg(left.size());
        left.clear();
    }
    if (left.isEmpty()) {
        reloadPresets();
        Q_EMIT presetApprovalCheckRequested();
        done(errors.join(QLatin1Char('\n')));
        return;
    }
    if (busy_) { done((errors << tr("Another optimization operation is running. Try again when it has finished.")).join(QLatin1Char('\n'))); return; }
    const auto [name, preset] = left.takeFirst();
    // The next one starts once runOp() has finished with this reply.
    const auto next = [this, session, name, left, errors, done](const QString &error) {
        QTimer::singleShot(0, this, [this, session, left, done, errors = error.isEmpty() ? errors : errors + QStringList{QStringLiteral("%1: %2").arg(name, error)}] {
            approveNext(session, left, errors, done);
        });
    };
    const QJsonObject request{{"op", "preset_save"}, {"name", name}, {"values", preset.value("values")}, {"storage_targets", preset.value("storage_targets")}};
    runOp(request, tr("Approve preset"), [this, session, name, request, next, preset](const QJsonObject &reply) {
              const QString details = issueDetails(preset, reply);
              if (!studio_ || reply.value("ok").toBool() || reply.value("results").toArray().isEmpty()) { next(details); return; }
              // Asked once runOp() has finished, like the next preset.
              QTimer::singleShot(0, this, [this, session, name, request, next, preset, details] {
                  if (!optimizestudio::Page::ask(this, tr("Approve preset"), tr("“%1” holds values this computer refuses. Approve it without them?").arg(name) + QStringLiteral("\n\n") + details, tr("Approve without them"), true)
                      || !unlock::Manager::instance().canWrite(session)) { next(details); return; }
                  QJsonObject forced = request;
                  forced["force"] = true;
                  runOp(forced, tr("Approve preset"), [this, next, preset](const QJsonObject &again) { next(again.value("ok").toBool() ? QString() : issueDetails(preset, again)); }, next);
              });
          }, next);
}

static QString tuneJournalPath() {
    const auto dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return dir.isEmpty() ? QString() : dir + QStringLiteral("/centurion/optimization-transactions-v1.json");
}
static QString tuneReceiptLabel(const QJsonObject &o) {
    using tunereceipt::Status;
    switch (tunejournal::status(o)) {
    case Status::Failed: return QCoreApplication::translate("OptimizeTab", "Reported failure");
    case Status::Partial: return QCoreApplication::translate("OptimizeTab", "Partial result");
    case Status::Skipped: return QCoreApplication::translate("OptimizeTab", "Skipped");
    case Status::Unverified: return QCoreApplication::translate("OptimizeTab", "Not fully verified");
    case Status::Mismatch: return QCoreApplication::translate("OptimizeTab", "Readback mismatch");
    case Status::Match: return QCoreApplication::translate("OptimizeTab", "Checked values matched at helper readback");
    default: return QCoreApplication::translate("OptimizeTab", "Unknown");
    }
}
void OptimizeTab::showTransactionJournal() {
    QDialog dialog(this); dialog.setObjectName(QStringLiteral("optimizationTransactionJournal")); dialog.setWindowTitle(tr("Optimization Transaction Journal")); dialog.resize(1050, 620);
    auto *layout = new QVBoxLayout(&dialog);
    auto *note = new QLabel(tr("Local historical evidence only. Pending records have no recorded reply. A helper readback is not proof of the current state. Restore summaries without per-key receipts are unverified. Up to 100 transactions are retained (4 MiB limit); unresolved records are not evicted."));
    note->setWordWrap(true); layout->addWidget(note);
    const auto path = tuneJournalPath();
    const std::optional<QJsonArray> data = path.isEmpty() ? std::optional<QJsonArray>{} : tunejournal::read(path);
    if (!data) { note->setText(tr("The journal is unreadable or invalid; it has not been overwritten.")); }
    auto *filter = new QLineEdit; filter->setPlaceholderText(tr("Filter transaction ID, operation, setting or result…")); layout->addWidget(filter);
    auto *table = new QTableWidget(0, 9);
    table->setHorizontalHeaderLabels({tr("Transaction"),tr("Time"),tr("Operation"),tr("Setting"),tr("Requested"),tr("Result"),tr("Helper reply"),tr("Boot ID"),tr("Helper receipt")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto add = [&](const QJsonObject &tx, const QString &key, const QJsonValue &requested, const QJsonObject &receipt, const QString &result) {
        QString operation = tx.value("op").toString();
        if (tx.contains("preset")) operation += " · " + tx.value("preset").toString();
        if (tx.value("failure_stage") == "restore_previous") operation += tr(" · original settings blocked the switch");
        if (tx.contains("rolled_back")) operation += tx.value("rolled_back").toBool() ? tr(" · rolled back") : tr(" · rollback incomplete");
        const QStringList cells{tx.value("id").toString(), tx.value("started").toString(), operation,key,
            requested.isUndefined() || requested.isNull() ? QStringLiteral("—") : tuningview::valueText(requested), result, tx.value("reply").toString(), tx.value("boot").toString(),
            profilediff::display(receipt)};
        const int row = table->rowCount(); table->insertRow(row);
        for (int c = 0; c < cells.size(); ++c) {
            auto *item = new QTableWidgetItem(cells.at(c));
            item->setToolTip(cells.at(c).toHtmlEscaped());
            table->setItem(row, c, item);
        }
    };
    if (data) for (qsizetype i = data->size(); i > 0; --i) {
        const auto tx = data->at(i-1).toObject(); const auto requested = tx.value("requested").toObject();
        const auto reply = tx.value("reply").toString();
        const auto receipts = tx.value("receipts").toArray(); QSet<QString> reported;
        for (const auto &v : receipts) {
            const auto o = v.toObject(); const auto key = o.value("key").toString();
            if (!key.isEmpty()) reported.insert(key);
            add(tx,key,requested.value(key),o,key.isEmpty() ? tr("Aggregate receipt; per-key result unknown") : tuneReceiptLabel(o));
        }
        const auto unknown = reply == QStringLiteral("pending") ? tr("Pending / interrupted") : tr("No per-key receipt");
        for (auto it = requested.constBegin(); it != requested.constEnd(); ++it)
            if (!reported.contains(it.key())) add(tx,it.key(),it.value(),{},unknown);
        if (receipts.isEmpty() && requested.isEmpty()) add(tx,{},QJsonValue(),{},unknown);
    }
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive); table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 230); table->setColumnWidth(1, 175); table->setColumnWidth(3, 170);
    table->setSortingEnabled(true); layout->addWidget(table,1);
    connect(filter,&QLineEdit::textChanged,table,[table](const QString &q) {
        for (int r=0;r<table->rowCount();++r) { bool match=q.isEmpty(); for (int c=0;c<table->columnCount();++c) match |= table->item(r,c)->text().contains(q,Qt::CaseInsensitive); table->setRowHidden(r,!match); }
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject); layout->addWidget(buttons);
    dialog.exec();
}

void OptimizeTab::runOp(const QJsonObject &req, const QString &what, std::function<void(const QJsonObject &)> then,
                        std::function<void(const QString &)> unreached) {
    if (busy_) {
        const auto why = tr("Another optimization operation is running. Try again when it has finished.");
        if (unreached) unreached(why); else showStatus(why, theme::WARN);
        return;
    }
    if (optimizationHelperActive()) {
        if (unreached) { unreached(tr("An optimization helper is still running. Wait for its process to exit before retrying.")); return; }
        QMessageBox::warning(this,tr("Optimization operation"),tr("An optimization helper is still running. Wait for its process to exit before retrying.")); return;
    }
    setBusy(true);
    const QString op = req.value("op").toString();
    if (privileged::coSearchActive() && privileged::coSearchBlocks(QFileInfo(helperForOp(op)).fileName(), req)) {
        setBusy(false);
        showStatus(privileged::coSearchUnavailable(), theme::WARN);
        if (unreached) unreached(privileged::coSearchUnavailable());
        return;
    }
    const bool tracked = !qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") && (op == "apply" || op == "apply_preset" || op == "restore" || op == "restore_keys" || op == "restore_defaults" || op == "set_boot");
    const QString path = tracked ? tuneJournalPath() : QString();
    QJsonObject tx;
    bool journaled = false;
    if (tracked) {
        QJsonObject requested;
        const auto values = req.value("values").toObject();
        for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
            const auto value = it.value();
            if (value.isDouble() || (value.isString() && value.toString().size() <= 4096)) requested.insert(it.key(),value);
        }
        const auto keys = op == "restore" || op == "restore_defaults" ? state_.value("keys").toArray() : req.value("keys").toArray();
        for (const auto &key : keys) if (key.isString()) requested.insert(key.toString(),QJsonValue::Null);
        tx = QJsonObject{{"id",QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"op",op}, {"started",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"boot",diagsrc::bootId()}, {"requested",requested}, {"reply","pending"}};
        if (op == "apply_preset") tx.insert("preset", req.value("preset"));
        journaled = !path.isEmpty() && QDir().mkpath(QFileInfo(path).absolutePath()) && tunejournal::store(path,tx,false);
        // Do not disable recovery because a user-local evidence file is broken.
        // No nested event loop between the resource check and helper dispatch.
        if (!journaled) qWarning("Optimization journal could not record the transaction");
    }
    if (!studio_) showStatus(what + "…" + (tracked && !journaled ? tr(" · transaction journal unavailable") : QString()),
        tracked && !journaled ? theme::WARN : theme::MUTED, 0);
    QJsonObject snapshot = req;
    snapshot["previous_preset"] = state_.value("preset");
    if (op == "apply_preset") snapshot["values"] = presetObject(req.value("preset").toString()).value("values");
    privileged::runUntilExit(helperForOp(op), req, this, [this, snapshot, what, then, unreached, tx, path, journaled, tracked, op](const privileged::Result &r) mutable {
        if (tracked && !journaled) QMessageBox::warning(this,tr("Optimization Transaction Journal"),tr("Could not record this transaction. The existing journal was preserved."));
        if (journaled) {
            QJsonArray receipts;
            const auto results = r.json.value("results").toArray();
            if (tuneissues::restoreBlocked(r.json)) tx.insert("failure_stage", "restore_previous");
            if (r.json.contains("rolled_back")) tx.insert("rolled_back", r.json.value("rolled_back"));
            for (const auto &row : r.json.value("restored").toObject().value("per_key").toArray()) {
                auto receipt = tunejournal::receipt(row.toObject());
                receipt["phase"] = "restore";
                receipts.append(receipt);
            }
            for (const auto &v : results) if (v.isObject()) {
                const auto o = v.toObject();
                receipts.append(tunejournal::receipt(o));
                for (const auto &row : o.value("per_key").toArray())
                    if (row.isObject()) receipts.append(tunejournal::receipt(row.toObject()));
            }
            if (op == "restore_defaults") for (const auto &v : r.json.value("applied").toArray()) if (v.isObject()) receipts.append(tunejournal::receipt(v.toObject()));
            for (const auto &v : r.json.value("rollback_per_key").toArray()) {
                auto receipt = tunejournal::receipt(v.toObject());
                receipt["phase"] = "rollback";
                receipts.append(receipt);
            }
            tx.insert("receipts",receipts);
            tx.insert("finished",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
            tx.insert("reply",!r.reached ? "unknown" : r.ok() ? "reported_ok" : "reported_failure");
            if (!tunejournal::store(path,tx,true)) QMessageBox::warning(this,tr("Optimization Transaction Journal"),tr("Could not record the reply. The earlier pending record was preserved."));
        }
        setBusy(false);
        if (!r.reached) {
            if (studio_) showStatus(tr("%1 failed.").arg(what) + QLatin1Char(' ') + r.error, theme::DANGER, 0);
            else {
                showStatus(tr("%1 failed.").arg(what), theme::DANGER);
                if (!unreached) QMessageBox::critical(this, what, r.error);
            }
            if (unreached) unreached(r.error);
        } else {
            if (r.json.contains("state")) state_ = r.json.value("state").toObject();
            if (r.json.contains("boot")) boot_ = r.json.value("boot").toObject();
            const bool writes = QStringList{"apply", "apply_preset", "set_boot", "restore", "restore_keys", "preset_save"}.contains(op);
            if (studio_ && writes && !unreached) studio_->keepResults(snapshot, r.json);
            else if (!unreached && op == "preset_save" && (!r.ok() || !r.json.value("dropped").toArray().isEmpty()))
                tuneissues::show(this, what, issueDetails(snapshot, r.json));
            if (then) then(r.json);
            if (studio_ && writes && !unreached) studio_->pointToResults(op, r.ok());
            const bool silent = !r.ok() && (r.json.value("state_error").isString() || r.json.value("results").toArray().isEmpty());
            // Studio's page says why itself after these.
            if (silent && studio_ && op != "preset_save" && !QStringList{"apply", "apply_preset", "tune_keep", "tune_revert", "set_boot"}.contains(op))
                showStatus(tr("%1 failed.").arg(what) + QLatin1Char(' ') + r.message(), theme::DANGER, 0);
            else if (silent && !studio_ && !unreached && op != "preset_save")
                QMessageBox::critical(this, what, r.message().isEmpty() ? tr("unknown error") : r.message());
        }
        updateStateBanner();
        updateHomeBootStatuses();
        reloadPresets();
        refresh();
    }, PKEXEC_TIMEOUT_MS, [this] { showStatus(tr("Optimization helper timed out; waiting for its process to exit."), theme::WARN, 0); });
}

// A persisted boot preset is not the same thing as checked rows in the editor.
// Keep a read-only summary visible on every manual System Tools page so a reboot
// cannot make saved values look as though they disappeared.
void OptimizeTab::updateHomeBootStatuses() {
    const QJsonObject saved = boot_.value(QStringLiteral("values")).toObject();
    const QJsonObject targets = boot_.value("storage_targets").toObject();
    for (Row &r : rows_) updateRowPresentation(r);
    for (auto it = homeBootStatus_.cbegin(); it != homeBootStatus_.cend(); ++it) {
        const QString home = it.key();
        QLabel *label = it.value();
        int stored = 0, matching = 0, different = 0, unknown = 0;
        for (const Row &r : rows_) {
            if (r.home != home || !saved.contains(r.key)) continue;
            ++stored;
            if (r.storageBound && (r.storageTarget.isEmpty() || targets.value(r.key).toString() != r.storageTarget)) {
                ++unknown;
                continue;
            }
            const QJsonValue raw = saved.value(r.key);
            const QString expected = raw.isString() ? raw.toString()
                                   : raw.isDouble() ? QString::number(raw.toVariant().toLongLong()) : QString();
            if (readbackStale_ || r.cached || !r.available || r.current.isEmpty() || expected.isEmpty()) ++unknown;
            else if (r.current == expected) ++matching;
            else ++different;
        }
        QString message;
        if (stored == 0) {
            message = tr("No boot settings saved for this page. Enabling centurion-tune alone does not save values.");
        } else {
            message = tr("Saved for boot: %1 | Live matches: %2 | Different: %3 | Unavailable: %4. ")
                          .arg(stored).arg(matching).arg(different).arg(unknown);
            if (different)
                message += tr("Check the OpenRC service, boot guard and other tuning services. ");
            if (!studio_) message += tr("Checkboxes select pending changes; they do not indicate boot status.");
        }
        if (label->text() != message) label->setText(message);
        theme::setLiveSheet(label, [different] { return QStringLiteral("color:%1; background:transparent;")
                             .arg(different ? theme::WARN : theme::FG_DIM); });
        if (QPushButton *load = homeBootLoad_.value(home)) load->setEnabled(!busy_ && stored > 0);
    }
}

void OptimizeTab::loadHomeBootValues(const QString &home) {
    buildAllRows();  // reads or sets the editors of rows on any page
    if (busy_) return;
    const QJsonObject saved = boot_.value(QStringLiteral("values")).toObject();
    const QJsonObject targets = boot_.value("storage_targets").toObject();
    bool available = false, pending = false;
    for (const Row &r : rows_) {
        if (r.home != home || !r.include) continue;
        available |= saved.contains(r.key);
        pending |= r.touched || r.include->isChecked() || (r.spin && r.spin->hasFocus());
    }
    if (!available) {
        QMessageBox::information(this, tr("Load Boot Values"), tr("No boot values are saved for this page."));
        return;
    }
    if (pending && !studio_ && QMessageBox::question(this, tr("Load Boot Values"),
            tr("Replace this page's uncommitted editor selections with the saved boot values? "
               "Other System Tools pages will not be changed.")) != QMessageBox::Yes) return;
    if (studio_) {
        int waiting = 0;
        for (auto it = saved.constBegin(); it != saved.constEnd(); ++it)
            if (const Row *r = row(it.key()); r && r->home == home && r->current != tuningview::valueText(it.value())) { studio_->stage(it.key(), tuningview::valueText(it.value())); ++waiting; }
        showStatus(waiting ? tr("The values written at boot wait here now. Press Apply to write them.") : tr("This page already has the values written at boot."), theme::OK, 10000);
        return;
    }
    // Never write to the system as part of loading; Apply Checked remains explicit.
    int loaded = 0;
    QStringList skipped;
    for (Row &r : rows_) {
        if (r.home != home || !r.include) continue;
        const QSignalBlocker block(r.include);
        r.include->setChecked(false);
        r.touched = false;
        setEditorValue(r, r.current);
    }
    for (Row &r : rows_) {
        if (r.home != home || !r.include || !saved.contains(r.key)) continue;
        const QJsonValue raw = saved.value(r.key);
        const QString value = raw.isString() ? raw.toString()
                            : raw.isDouble() ? QString::number(raw.toVariant().toLongLong()) : QString();
        if ((r.storageBound && (readbackStale_ || r.cached || r.storageTarget.isEmpty()
                || targets.value(r.key).toString() != r.storageTarget))
                || !validFor(r, value) || !setEditorValue(r, value)) { skipped << r.label; continue; }
        r.touched = true;
        const QSignalBlocker block(r.include);
        r.include->setChecked(true);
        ++loaded;
    }
    applyShadows();
    for (Row &r : rows_) if (r.home == home) markRow(r);
    QString message = tr("Loaded %1 saved boot setting(s) into the editor only. Nothing was applied.").arg(loaded);
    if (!skipped.isEmpty()) message += tr(" Unavailable or invalid: %1.").arg(skipped.join(QStringLiteral(", ")));
    QMessageBox::information(this, tr("Load Boot Values"), message);
}

QWidget *OptimizeTab::homePage(const QString &home) {
    QWidget *&holder = homeHolders_[home];
    if (holder) return holder;
    holder = new QWidget;
    holder->installEventFilter(this);
    auto *lay = new QVBoxLayout(holder);
    lay->setContentsMargins(8, 8, 8, 0);
    auto *bar = new QWidget(holder);
    auto *barLayout = new QVBoxLayout(bar);
    barLayout->setContentsMargins(0, 0, 0, 0);
    barLayout->setSpacing(5);
    auto *note = new QLabel(QCoreApplication::translate("OptimizeTab",
        "These settings are not measured by calibration or Autotune: set them by hand. Check a row, then press Apply checked "
        "(only this page's rows). Presets, Restore originals and the boot defaults treat them like every other row."), bar);
    note->setWordWrap(true);
    note->setProperty("role", "muted");
    barLayout->addWidget(note);
    auto *controls = new QHBoxLayout;
    controls->setContentsMargins(0, 0, 0, 0);
    auto *bootStatus = new QLabel(tr("Reading saved boot settings…"), bar);
    bootStatus->setWordWrap(true);
    bootStatus->setProperty("role", "muted");
    controls->addWidget(bootStatus, 1);
    homeBootStatus_.insert(home, bootStatus);
    auto *load = new QPushButton(tr("Load Boot Values"), bar);
    load->setToolTip(tr("Load this page's saved boot values into the editor without applying them to the system."));
    connect(load, &QPushButton::clicked, this, [this, home] { loadHomeBootValues(home); });
    controls->addWidget(load);
    homeBootLoad_.insert(home, load);
    auto *boot = new QPushButton(QCoreApplication::translate("OptimizeTab", "⏻ Apply at boot"), bar);
    boot->setToolTip(QCoreApplication::translate("OptimizeTab", "Add this page's checked rows to the boot preset (the rest of the boot preset stays as it is)."));
    connect(boot, &QPushButton::clicked, this, [this, home] { setBoot(home); });
    controls->addWidget(boot);
    auto *apply = new QPushButton(QCoreApplication::translate("OptimizeTab", "Apply checked"), bar);
    apply->setObjectName("btnAccent");
    apply->setMinimumWidth(132);
    connect(apply, &QPushButton::clicked, this, [this, home] { applySelected(home); });
    controls->addWidget(apply);
    barLayout->addLayout(controls);
    if (studio_) {
        // One line about boot, the list, the page's own bar.
        lay->setContentsMargins(8, 0, 8, 6);
        lay->setSpacing(theme::GAP_S);
        auto *line = new QHBoxLayout;
        line->addWidget(bootStatus, 1);
        glyphs::button(load, "history");
        line->addWidget(load);
        lay->addLayout(line);
        for (QWidget *w : {static_cast<QWidget *>(note), static_cast<QWidget *>(boot), static_cast<QWidget *>(apply)}) w->setParent(bar);
        delete barLayout;
        bar->hide();  // Classic's keys; the page has its own
        studio_->fillHome(home, holder);
    } else
    lay->addWidget(bar);
    updateHomeBootStatuses();
    holder->setEnabled(studio_ || !busy_);
    homeApply_.insert(home, apply);
    refreshEditorLock();
    return holder;
}

void OptimizeTab::refreshPresetApplyLock() {
    if (!presetApply_) return;
    const QString name = presetCombo_->currentData().toString();
    const bool unlocked = unlock::Manager::instance().unlocked();
    const bool approved = !busy_ && !name.isEmpty() && !unlocked
        && storeFresh(name, presetObject(name));
    const bool selectable = !busy_ && !name.isEmpty() && (unlocked || approved);
    presetApply_->setEnabled(selectable);
    presetLoad_->setEnabled(selectable);
    presetDelete_->setEnabled(unlocked && !busy_ && !name.isEmpty()
                             && QFile::exists(presetsDir() + '/' + name + ".json"));
    const bool savedLocally = approved && QFile::exists(presetsDir() + '/' + name + ".json");
    gameBtn_->setEnabled(!busy_ && !name.isEmpty() && (unlocked || savedLocally || name == gamePreset()));
}

void OptimizeTab::refreshEditorLock() {
    refreshPresetApplyLock();
    const bool unlocked = unlock::Manager::instance().unlocked();
    const QString lockedHint = unlocked ? QString()
        : tr("Locked: unlock to write edited values. An approved preset can still be applied with \"Apply preset\".");
    if (presetSave_) presetSave_->setEnabled(unlocked && !busy_);
    if (applyBtn_) { applyBtn_->setEnabled(unlocked && !busy_); applyBtn_->setToolTip(lockedHint); }
    for (QPushButton *button : std::as_const(homeApply_)) { button->setEnabled(unlocked && !busy_); button->setToolTip(lockedHint); }
    for (const Row &r : rows_) {
        const bool enabled = editable(r);
        for (QWidget *editor : {static_cast<QWidget *>(r.include), static_cast<QWidget *>(r.combo),
                                static_cast<QWidget *>(r.spin)})
            if (editor) editor->setEnabled(enabled);
    }
}

void OptimizeTab::setBusy(bool b) {
    busy_ = b;
    operations::notifyChanged();
    if (b) { ++opGen_; readbackStale_ = true; }
    if (!studio_) {  // Studio's keys say that something is written; its page stays as it is
        groups_->setEnabled(!b);
        for (QWidget *h : std::as_const(homeHolders_)) h->setEnabled(!b);
    }
    refreshEditorLock();
    bootBtn_->setEnabled(!b);
    restoreBtn_->setEnabled(!b && active_);
    defaultsBtn_->setEnabled(!b);
    bootClear_->setEnabled(!b && !boot_.isEmpty());
    if (autoBtn_) autoBtn_->setEnabled(!b && !autoRunning_);
    updateHomeBootStatuses();
    if (studio_) studio_->refreshed();
}

void OptimizeTab::showStatus(const QString &msg, const char *color, int ms) {
    if (studio_) { studio_->say(msg.toHtmlEscaped(), color, ms); return; }
    status_->setText(msg);
    theme::setLiveSheet(status_, [color] { return QStringLiteral("color:%1; background:transparent;").arg(color ? color : theme::FG_DIM); });
    if (ms > 0) statusTimer_->start(ms); else statusTimer_->stop();
}

void OptimizeTab::setDrift(const QStringList &lines, const QString &culprits, std::function<void()> reapply) {
    if (!driftBar_) return;
    reportedDrift_ = lines; reportedDriftCandidates_ = culprits;
    driftReapply_ = std::move(reapply);
    if (studio_) {
        QStringList keys;  // "key: now X (was Y …)"
        for (const QString &l : lines) keys << l.section(QStringLiteral(": "), 0, 0);
        studio_->setDrift(keys, culprits);
        return;
    }
    if (lines.isEmpty()) { driftBar_->hide(); return; }
    QStringList esc;
    for (const QString &l : lines.mid(0, 8)) esc << l.toHtmlEscaped();
    if (lines.size() > 8) esc << QStringLiteral("… and %1 more").arg(lines.size() - 8);
    driftText_->setText(QStringLiteral("<b>Changed by something other than Centurion since it applied them:</b><br>") + esc.join(QStringLiteral("<br>"))
                        + (culprits.isEmpty() ? QString() : QStringLiteral("<br><i>Running / enabled: ") + culprits.toHtmlEscaped() + QStringLiteral("</i>")));
    driftBar_->show();
}

QString OptimizeTab::readbackQuality(const Row &r) const {
    return readbackStale_ ? tr("Stale readback") : !r.available ? tr("Unavailable") : r.cached ? tr("Cached readback") : r.current.isEmpty() ? tr("Unreadable") : tr("Last helper readback");
}

void OptimizeTab::sourceWorkspace() {
    buildAllRows();  // reads or sets the editors of rows on any page
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("optimizationSourcesConflicts")); dlg.setWindowTitle(tr("Optimization Sources & Conflicts")); dlg.resize(1040, 650);
    auto *layout = new QVBoxLayout(&dlg);
    auto *note = new QLabel(tr("Snapshot of the last helper report and current draft. Saved originals show Centurion ownership history, not proof of the current writer. Running services are candidates only.")); note->setWordWrap(true); note->setTextFormat(Qt::PlainText); layout->addWidget(note);
    auto *tabs = new QTabWidget; layout->addWidget(tabs, 1);
    auto *page = new QWidget; auto *v = new QVBoxLayout(page);
    auto *search = new QLineEdit; search->setPlaceholderText(tr("Filter setting keys and sources…")); v->addWidget(search);
    auto *table = new QTableWidget(0, 7); table->setHorizontalHeaderLabels({tr("Setting"),tr("Live"),tr("Boot preset"),tr("Draft"),tr("Readback quality"),tr("Recorded ownership"),tr("Policy conflict / coverage")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows);
    const auto saved = boot_.value("values").toObject(); const auto owned = state_.value("keys").toArray(); const auto tlp = state_.value("tlp_originals").toArray();
    for (const Row &r : rows_) {
        QStringList owner;
        if (owned.contains(r.key)) owner << tr("Centurion saved original");
        if (tlp.contains(r.key)) owner << tr("TLP candidate at capture (not verified)");
        if (saved.contains(r.key)) owner << tr("Boot configuration");
        const QString unknown = tr("Unknown");
        const QString quality = readbackQuality(r);
        QStringList policy; if (!r.conflict.isEmpty()) policy << r.conflict; if (!r.shadowedBy.isEmpty()) policy << tr("Covered by %1").arg(r.shadowedBy);
        const QStringList cells{r.key, r.current.isEmpty() ? unknown : r.current, saved.contains(r.key) ? tuningview::valueText(saved.value(r.key)) : tr("Not saved"), r.include ? editorValue(r) : unknown, quality, owner.isEmpty() ? unknown : owner.join(QStringLiteral(" · ")), policy.join(QStringLiteral(" · "))};
        const int n = table->rowCount(); table->insertRow(n);
        for (int c = 0; c < cells.size(); ++c) table->setItem(n, c, new QTableWidgetItem(cells.at(c)));
    }
    TableFit::apply(table); table->setSortingEnabled(true); v->addWidget(table, 1); tabs->addTab(page, tr("Setting sources"));
    connect(search, &QLineEdit::textChanged, table, [table](const QString &q) { for (int r = 0; r < table->rowCount(); ++r) { bool match = q.isEmpty(); for (int c = 0; c < table->columnCount(); ++c) match |= table->item(r,c)->text().contains(q, Qt::CaseInsensitive); table->setRowHidden(r, !match); } });
    auto *relations = new QTableWidget(0, 3); relations->setHorizontalHeaderLabels({tr("Covering setting"),tr("Required value"),tr("Covered setting")}); relations->setEditTriggers(QAbstractItemView::NoEditTriggers);
    for (const auto &entry : shadows_) {
        const auto o = entry.toObject(); for (const auto &key : o.value("keys").toArray()) {
            int r = relations->rowCount(); relations->insertRow(r); const QStringList cells{o.value("global").toString(),o.value("when").isString() ? o.value("when").toString() : tr("Any value"),key.toString()};
            for (int c = 0; c < cells.size(); ++c) relations->setItem(r,c,new QTableWidgetItem(cells.at(c)));
        }
    }
    TableFit::apply(relations); tabs->addTab(relations,tr("Coverage rules"));
    auto *conflicts = new QPlainTextEdit; conflicts->setReadOnly(true); QStringList lines;
    for (const auto &entry : reportedConflicts_) { const auto o = entry.toObject(); lines << o.value("kind").toString() + QStringLiteral(": ") + o.value("message").toString(); }
    if (lines.isEmpty()) lines << tr("No conflict messages in the last response; this does not prove there are no conflicts.");
    if (!reportedDrift_.isEmpty()) { lines << QString() << tr("Last observed drift:") << reportedDrift_; if (!reportedDriftCandidates_.isEmpty()) lines << tr("Possible competing services: %1").arg(reportedDriftCandidates_); }
    conflicts->setPlainText(lines.join(QLatin1Char('\n'))); tabs->addTab(conflicts,tr("Conflict & drift").replace(QLatin1Char('&'), QStringLiteral("&&")));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *semantic = buttons->addButton(tr("Live / Boot / Preset Diff…"),QDialogButtonBox::ActionRole);
    connect(semantic,&QPushButton::clicked,this,&OptimizeTab::showSemanticDiff);
    auto *journal = buttons->addButton(tr("Transaction Journal…"),QDialogButtonBox::ActionRole);
    connect(journal,&QPushButton::clicked,this,&OptimizeTab::showTransactionJournal);
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
}

void OptimizeTab::showSemanticDiff() {
    buildAllRows();  // reads or sets the editors of rows on any page
    using namespace tuningsemantic;
    // Freeze all values, including the editor's checked subset. No refresh or
    // writes are initiated by viewing, changing filters, or comparing presets.
    struct Entry { Kind kind=Kind::Unknown; QString live; bool readable=false; bool available=false; QString draft; bool checked=false; QString coverage; };
    QMap<QString,Entry> entries;
    for(const auto &r:rows_) {
        auto kind=r.kind=="int"?Kind::Integer:r.kind=="bool"?Kind::Boolean:r.kind=="choice"?Kind::Choice:Kind::Unknown;
        entries.insert(r.key,Entry{kind,r.current,!readbackStale_ && !r.cached && r.available && !r.current.isEmpty(),r.available,editorValue(r),r.include && r.include->isChecked(),r.shadowedBy});
    }
    const auto boot=boot_.value("values").toObject(); const bool bootReadable=!readbackStale_;
    const auto topology=topology_;
    const auto normalizeRole=[topology](const QString &v){ if(v=="cache" || v=="frequency"){const int i=topology.value(v=="cache"?"cache_ccd":"frequency_ccd").toInt(-1);if(i>=0)return QStringLiteral("ccd%1").arg(i);}return v;};
    const auto names=presetNames(); QMap<QString,QJsonObject> presets;
    for(const auto &name:names) { const auto p=presetObject(name); if(p.value("values").isObject()) presets.insert(name,p.value("values").toObject()); }
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("optimizationPresetDiff")); dlg.setWindowTitle(tr("Live / Boot / Preset Diff")); dlg.resize(1120,650);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Frozen last helper snapshot, saved boot configuration and checked draft only. Missing values do not mean reset; stale live values cannot prove a match. This view cannot apply or merge settings.")); hint->setWordWrap(true); layout->addWidget(hint);
    auto *controls=new QHBoxLayout; auto *preset=new QComboBox;
    for (const QString &name : presets.keys()) preset->addItem(presetDisplayName(name), name);
    if (const int index = preset->findData(loadedPreset_); index >= 0) preset->setCurrentIndex(index);
    auto *filter=new QLineEdit; filter->setPlaceholderText(tr("Filter keys or values…"));
    auto *different=new QCheckBox(tr("Hide verified equal rows")); auto *checked=new QCheckBox(tr("Checked draft only"));
    controls->addWidget(preset,1);controls->addWidget(filter,2);controls->addWidget(different);controls->addWidget(checked);layout->addLayout(controls);
    auto *table=new QTableWidget(0,9);table->setHorizontalHeaderLabels({tr("Setting"),tr("Live"),tr("Boot preset"),tr("Selected preset"),tr("Checked draft"),tr("Live / Boot"),tr("Live / Preset"),tr("Boot / Preset"),tr("Scope / Coverage")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setSelectionBehavior(QAbstractItemView::SelectRows);table->horizontalHeader()->setSectionsMovable(true);table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);table->horizontalHeader()->setStretchLastSection(true);layout->addWidget(table,1);
    auto *summary=new QLabel;layout->addWidget(summary);
    const auto relation=[](Relation r){switch(r){case Relation::Equal:return tr("Match");case Relation::Different:return tr("Different");case Relation::LeftMissing:return tr("Left missing");case Relation::RightMissing:return tr("Right missing");case Relation::BothMissing:return tr("Both missing");case Relation::Invalid:return tr("Invalid value");default:return tr("Unknown");}};
    // JSON integers are converted losslessly by Qt, never through double or QVariant rounding.
    const auto text=[](const QJsonValue &v){ if(v.isString())return v.toString(); if(v.isDouble() && v.toInteger(0)==v.toInteger(1))return QString::number(v.toInteger());return QString(); };
    const auto refill=[=] {
        table->setSortingEnabled(false);table->setRowCount(0);
        const bool hasPreset=preset->currentIndex()>=0;const auto values=presets.value(preset->currentData().toString());
        QSet<QString> keys;for(auto it=entries.cbegin();it!=entries.cend();++it)keys.insert(it.key());for(const auto &k:boot.keys())keys.insert(k);for(const auto &k:values.keys())keys.insert(k);
        auto sorted=keys.values();std::sort(sorted.begin(),sorted.end());int total=0,shown=0;
        for(const auto &key:sorted) {
            const auto e=entries.value(key); if(checked->isChecked() && !e.checked)continue;
            auto lv=e.live,bv=text(boot.value(key)),pv=text(values.value(key));
            if(ccdRole(key)){lv=normalizeRole(lv);bv=normalizeRole(bv);pv=normalizeRole(pv);}
            const auto a=lv.toUtf8(),b=bv.toUtf8(),c=pv.toUtf8();
            const auto roleKnown=[&key](const QString &v){return !ccdRole(key) || (v!=QStringLiteral("cache") && v!=QStringLiteral("frequency"));};
            const Value live{entries.contains(key),e.readable && roleKnown(lv),std::string_view(a.constData(),std::size_t(a.size()))};
            const Value bootV{boot.contains(key),bootReadable && roleKnown(bv),std::string_view(b.constData(),std::size_t(b.size()))};
            const Value presetV{values.contains(key),hasPreset && roleKnown(pv),std::string_view(c.constData(),std::size_t(c.size()))};
            const auto lb=bootReadable?compare(e.kind,live,bootV):Relation::Unknown;
            const auto lp=hasPreset?compare(e.kind,live,presetV):Relation::Unknown;
            const auto bp=bootReadable && hasPreset?compare(e.kind,bootV,presetV):Relation::Unknown;
            ++total;
            if(different->isChecked() && lb==Relation::Equal && lp==Relation::Equal && bp==Relation::Equal)continue;
            const QStringList cells{key,entries.contains(key)?(e.readable?e.live:tr("Unknown")):tr("Unavailable"),boot.contains(key)?profilediff::display(boot.value(key)):bootReadable?tr("Not saved"):tr("Unknown"),values.contains(key)?profilediff::display(values.value(key)):hasPreset?tr("Not specified"):tr("Unknown"),e.checked?e.draft:tr("Not checked"),relation(lb),relation(lp),relation(bp),!e.available?tr("Unavailable"):e.coverage.isEmpty()?tr("Available"):tr("Covered by %1").arg(e.coverage)};
            bool match=filter->text().isEmpty();for(const auto &cell:cells)match|=cell.contains(filter->text(),Qt::CaseInsensitive);if(!match)continue;
            const int r=table->rowCount();table->insertRow(r);++shown;for(int i=0;i<cells.size();++i){auto *item=new QTableWidgetItem(cells.at(i));item->setToolTip(cells.at(i));table->setItem(r,i,item);}
        }
        table->setSortingEnabled(true);summary->setText(tr("%1 of %2 setting keys shown.").arg(shown).arg(total));
    };
    connect(preset,&QComboBox::currentIndexChanged,&dlg,refill);connect(filter,&QLineEdit::textChanged,&dlg,refill);connect(different,&QCheckBox::toggled,&dlg,refill);connect(checked,&QCheckBox::toggled,&dlg,refill);refill();
    const auto stateKey=workspace::key(theme::experimentalEnabled(),QStringLiteral("optimization/semantic-diff"));const auto state=workspace::read(stateKey);
    auto *header=table->horizontalHeader();const int count=table->columnCount();const auto order=workspace::integers(state.value("order")),widths=workspace::integers(state.value("widths"));
    if(workspacefields::permutation(order,count))for(int i=0;i<count;++i)header->moveSection(header->visualIndex(order[i]),i);
    // Names and values whole at first; a very long value stops at a third of the window. The last column takes what is left.
    const auto ownWidths=[=]{table->resizeColumnsToContents();for(int i=0;i<count;++i)table->setColumnWidth(i,std::max(header->sectionSizeHint(i),std::min(table->columnWidth(i),360)));};
    if(workspacefields::widths(widths,count,header->minimumSectionSize()))for(int i=0;i<count;++i)table->setColumnWidth(i,widths[i]);else ownWidths();
    const auto optionalColumn=[](int i){return (i>=1 && i<=4)||i==8;};
    const auto hidden=state.value("hidden").toArray();if(hidden.size()==count)for(int i=1;i<count;++i)if(optionalColumn(i)&&hidden.at(i).isBool())table->setColumnHidden(i,hidden.at(i).toBool());
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);auto *columnButton=buttons->addButton(tr("Columns"),QDialogButtonBox::ActionRole);auto *menu=new QMenu(columnButton);
    QList<QAction*> columnActions;
    for(int i=1;i<count;++i){if(!optionalColumn(i))continue;auto *action=menu->addAction(table->horizontalHeaderItem(i)->text());columnActions<<action;action->setCheckable(true);action->setChecked(!table->isColumnHidden(i));connect(action,&QAction::toggled,table,[table,i](bool on){table->setColumnHidden(i,!on);});}columnButton->setMenu(menu);
    menu->addSeparator();auto *reset=menu->addAction(tr("Reset columns"));connect(reset,&QAction::triggered,&dlg,[=]{for(auto *action:columnActions)action->setChecked(true);for(int i=0;i<count;++i){header->moveSection(header->visualIndex(i),i);}ownWidths();});
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);layout->addWidget(buttons);dlg.exec();
    if(!qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")){QJsonArray o,w,h;for(int i=0;i<count;++i){o.append(header->logicalIndex(i));w.append(table->isColumnHidden(i)?std::max(header->minimumSectionSize(),header->defaultSectionSize()):table->columnWidth(i));h.append(table->isColumnHidden(i));}workspace::write(stateKey,QJsonObject{{"order",o},{"widths",w},{"hidden",h}});}
}

void OptimizeTab::showFrametimePair() {
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("compareFrametimeLogs"));dlg.setWindowTitle(tr("Compare Frametime Logs"));dlg.resize(880,600);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Select measured A and B logs from the same game, workload, resolution, graphics settings, kernel, firmware and power context. The tuning configuration may differ. This is a user-declared comparison, not a controlled experiment or model input."));hint->setWordWrap(true);layout->addWidget(hint);
    struct Capture {
        std::size_t accepted, rejected;
        std::optional<frametime::Stats> stats;
        QByteArray fileHash, sampleHash;
    };
    std::array<std::optional<Capture>,2> captures;
    std::array<QLabel*,2> descriptions{};
    auto *context=new QLineEdit;context->setMaxLength(512);context->setPlaceholderText(tr("Describe common game, workload, resolution, kernel and power context"));
    auto *configA=new QLineEdit;configA->setMaxLength(512);configA->setPlaceholderText(tr("A configuration / baseline"));
    auto *configB=new QLineEdit;configB->setMaxLength(512);configB->setPlaceholderText(tr("B configuration / candidate"));
    auto *same=new QCheckBox(tr("I confirm the recorded conditions are comparable except for the declared tuning change."));
    auto *result=new QTableWidget(0,4);result->setHorizontalHeaderLabels({tr("Metric"),tr("Reference A"),tr("Candidate B"),tr("B vs A (%)")});result->setEditTriggers(QAbstractItemView::NoEditTriggers);result->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto *status=new QLabel;status->setWordWrap(true);
    const auto refresh=[&] {
        result->setRowCount(0);
        const auto validContext=same->isChecked()&&!context->text().trimmed().isEmpty()&&!configA->text().trimmed().isEmpty()&&!configB->text().trimmed().isEmpty()&&configA->text().trimmed()!=configB->text().trimmed();
        std::optional<frametimepair::Comparison> comparison;
        if (validContext && captures[0] && captures[1]) {
            const auto &a = *captures[0], &b = *captures[1];
            if (a.stats && b.stats && a.fileHash != b.fileHash && a.sampleHash != b.sampleHash)
                comparison = frametimepair::compareStats(*a.stats, *b.stats);
        }
        const auto add=[&](const QString &metric,const QString &a,const QString &b,const QString &diff){int r=result->rowCount();result->insertRow(r);const QStringList cells{metric,a,b,diff};for(int c=0;c<cells.size();++c)result->setItem(r,c,new QTableWidgetItem(cells.at(c)));};
        const auto count=[&](int i,bool rejected){return captures[i]?QString::number(qulonglong(rejected?captures[i]->rejected:captures[i]->accepted)):tr("Unknown");};
        add(tr("Accepted samples"),count(0,false),count(1,false),tr("Not applicable"));add(tr("Rejected samples"),count(0,true),count(1,true),tr("Not applicable"));
        if(!comparison){status->setText(tr("No paired delta. Two distinct logs, at least 300 valid samples each, no more than 5% rejected samples, distinct configuration labels and a confirmed common context are required."));return;}
        const auto &a=comparison->a,&b=comparison->b;
        const auto metric=[&](const QString &label,double x,double y,int i){add(label,QString::number(x,'f',3),QString::number(y,'f',3),QString::number(comparison->delta[i],'f',2));};
        metric(tr("Mean frametime (ms)"),a.mean,b.mean,0);metric(tr("P50 (ms)"),a.p50,b.p50,1);metric(tr("P95 (ms)"),a.p95,b.p95,2);metric(tr("P99 (ms)"),a.p99,b.p99,3);metric(tr("FPS (1000 / mean ms)"),a.fps,b.fps,4);
        QString verdict;
        switch(frametimepair::direction(*comparison)){
        case frametimepair::Direction::MeanBetterTailWorse: verdict=tr("Average frame time improved (%1 %), but P99 got worse (%2 %): more stutter despite the higher average speed. ").arg(comparison->delta[0],0,'f',1).arg(comparison->delta[3],0,'f',1); break;
        case frametimepair::Direction::MeanWorseTailBetter: verdict=tr("Average frame time got worse (%1 %), but P99 improved (%2 %): fewer stutters at a lower average speed. ").arg(comparison->delta[0],0,'f',1).arg(comparison->delta[3],0,'f',1); break;
        default: break;
        }
        status->setText(verdict+tr("Descriptive differences only. Negative frametime and positive FPS changes indicate lower observed frame times. Repeated controlled runs are required to assess variability or causation. No data has been written to calibration."));
    };
    for(int i=0;i<2;++i){auto *row=new QHBoxLayout;auto *pick=new QPushButton(i==0?tr("Select Reference A…"):tr("Select Candidate B…"));descriptions[i]=new QLabel(tr("No log selected"));descriptions[i]->setTextFormat(Qt::PlainText);descriptions[i]->setWordWrap(true);row->addWidget(pick);row->addWidget(descriptions[i],1);layout->addLayout(row);
        connect(pick,&QPushButton::clicked,&dlg,[&,i]{const auto path=QFileDialog::getOpenFileName(&dlg,tr("Open frametime log"),QDir::homePath(),tr("Frametime logs (*.csv *.txt);;All files (*)"));if(path.isEmpty())return;
            captures[i].reset();same->setChecked(false);descriptions[i]->setText(tr("No log selected"));
            QFile f(path);constexpr qint64 cap=16LL<<20;if(!QFileInfo(path).isFile()||!f.open(QIODevice::ReadOnly)||f.size()>cap){refresh();return;}
            auto bytes=f.read(cap+1);if(bytes.size()>cap||f.error()!=QFileDevice::NoError){refresh();return;}
            auto log = frametime::parse(std::string_view(bytes.constData(), std::size_t(bytes.size())));
            const auto hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
            bytes.clear();
            Capture capture{log.ms.size(), log.rejected, {}, hash, {}};
            if (frametimepair::eligible(log)) {
                // Hash the ordered positive finite samples before stats sorts them.
                const QByteArrayView samples(reinterpret_cast<const char *>(log.ms.data()),
                                             qsizetype(log.ms.size() * sizeof(double)));
                capture.sampleHash = QCryptographicHash::hash(samples, QCryptographicHash::Sha256);
                capture.stats = frametime::stats(std::move(log.ms));
            }
            captures[i] = std::move(capture);
            descriptions[i]->setText(QFileInfo(path).fileName() + QStringLiteral(" · SHA-256 ") + QString::fromLatin1(hash));
            refresh();
        });
    }
    layout->addWidget(context);layout->addWidget(configA);layout->addWidget(configB);layout->addWidget(same);layout->addWidget(result,1);layout->addWidget(status);
    for(auto *edit:{context,configA,configB})connect(edit,&QLineEdit::textChanged,&dlg,[&]{same->setChecked(false);refresh();});
    connect(same,&QCheckBox::toggled,&dlg,refresh);refresh();
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);layout->addWidget(buttons);connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);dlg.exec();
}
