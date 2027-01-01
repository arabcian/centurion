#include "pageparts.h"
#include "onscreen.h"
#include "dgpupage.h"
#include "glyphs.h"
#include "privileged.h"
#include "sysadmin.h"
#include "theme.h"
#include "userhelper.h"

#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QMessageBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <functional>
#include <memory>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

static constexpr int POLL_MS = 1000, HOLDER_EVERY = 10;  // open-handle scan every 10 s

using Row = DgpuPage::Row;
using Report = DgpuPage::Report;

static const QString PCI = QStringLiteral("/sys/bus/pci/devices");
static constexpr int USAGE_EVERY = 60;  // ticks: the usage view is refreshed about once a minute

/// Whole (small) sysfs/procfs file, trimmed; empty when unreadable.
static QString rd(const QString &p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QByteArray data;
    char buf[4096];
    while (data.size() < 64 * 1024) {  // chunked: QFile::read(64 KiB) allocates the full size per call
        const qint64 n = f.read(buf, sizeof buf);
        if (n <= 0) break;
        data.append(buf, int(n));
    }
    return QString::fromUtf8(data).trimmed();
}

/// PCI address of the NVIDIA display function, or empty.
static QString gpuAddr() {
    const QDir d(PCI);
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name))
        if (rd(d.filePath(e) + "/vendor") == QLatin1String("0x10de") && rd(d.filePath(e) + "/class").startsWith(QLatin1String("0x03")))
            return e;
    return {};
}

bool DgpuPage::present() { return !gpuAddr().isEmpty(); }

QString DgpuPage::devicePath() {
#ifdef CENTURION_HOME_TEST
    extern QString testDgpuPath;
    return testDgpuPath;
#endif
    const QString a = gpuAddr();
    return a.isEmpty() ? QString() : QFileInfo(PCI + '/' + a).canonicalFilePath();
}

/// PCI functions on the GPU's D3cold path whose runtime PM is off: the GPU, its sibling functions that have
/// a driver, and the upstream port (the same set the report blames).
static QStringList runtimePmOff() {
    const QString addr = gpuAddr();
    if (addr.isEmpty()) return {};
    QStringList off;
    const QString dev = QFileInfo(PCI + '/' + addr).canonicalFilePath();
    if (rd(dev + "/power/control") == QLatin1String("on")) off << addr;
    const QString slot = addr.section('.', 0, 0) + '.';
    for (const QString &e : QDir(PCI).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name))
        if (e.startsWith(slot) && e != addr && QFileInfo::exists(PCI + '/' + e + "/driver") && rd(PCI + '/' + e + "/power/control") == QLatin1String("on"))
            off << e;
    const QString port = QFileInfo(dev + "/..").canonicalFilePath();
    if (QFileInfo::exists(port + "/vendor") && rd(port + "/power/control") == QLatin1String("on")) off << port.section('/', -1);
    return off;
}

static QString fmtMs(qint64 ms) {
    const qint64 s = ms / 1000;
    if (s >= 3600) return QStringLiteral("%1h %2m").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1m %2s").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

static QString className(const QString &cls) {
    if (cls.startsWith(QLatin1String("0x0403"))) return QStringLiteral("HDMI/DP audio");
    if (cls.startsWith(QLatin1String("0x0c03"))) return QStringLiteral("USB controller");
    if (cls.startsWith(QLatin1String("0x0c80"))) return QStringLiteral("USB-C (UCSI)");
    return QStringLiteral("class ") + cls;
}

static QString driverOf(const QString &dev) {
    const QString t = QFileInfo(dev + "/driver").symLinkTarget();
    return t.isEmpty() ? QStringLiteral("no driver") : t.section('/', -1);
}

/// Runtime-PM / ACPI rows of one PCI function. Returns its runtime_status.
static void pmRows(const QString &section, const QString &dev, QList<Row> &rows) {
    const QString st = rd(dev + "/power/runtime_status");
    rows.append({section, QStringLiteral("Runtime status"), st.isEmpty() ? QStringLiteral("—") : st, st == QLatin1String("suspended") ? 1 : 0});
    if (const QString ps = rd(dev + "/power_state"); !ps.isEmpty())
        rows.append({section, QStringLiteral("PCI power state"), ps, ps == QLatin1String("D3cold") ? 1 : 0});
    const QString ctl = rd(dev + "/power/control");
    rows.append({section, QStringLiteral("Runtime PM (power/control)"),
                 ctl == QLatin1String("auto") ? ctl : ctl + QStringLiteral("  — must be \"auto\" for the device to sleep"),
                 ctl == QLatin1String("auto") ? 1 : 2});
    if (const QString d3 = rd(dev + "/d3cold_allowed"); !d3.isEmpty())
        rows.append({section, QStringLiteral("D3cold allowed"), d3 == QLatin1String("1") ? QStringLiteral("yes") : QStringLiteral("no"),
                     d3 == QLatin1String("1") ? 1 : 2});
    bool okA = false, okS = false;
    const qint64 act = rd(dev + "/power/runtime_active_time").toLongLong(&okA), sus = rd(dev + "/power/runtime_suspended_time").toLongLong(&okS);
    if (okA && okS && act + sus > 0)
        rows.append({section, QStringLiteral("Asleep / awake"),
                     QStringLiteral("%1 / %2  (%3 % asleep)").arg(fmtMs(sus), fmtMs(act)).arg(100 * sus / (act + sus)), 0});
    const QString fw = dev + "/firmware_node";
    if (QFileInfo::exists(fw)) {
        const QString ap = rd(fw + "/path"), aps = rd(fw + "/power_state"), real = rd(fw + "/real_power_state");
        if (!aps.isEmpty())
            rows.append({section, QStringLiteral("ACPI power state"),
                         aps + (real.isEmpty() || real == aps ? QString() : QStringLiteral("  (real: %1)").arg(real))
                             + (ap.isEmpty() ? QString() : QStringLiteral("   ") + ap), 0});
        // Power resources the device needs in D0 (the rail that D3cold switches off).
        const QDir pr(fw + "/power_resources_D0");
        for (const QString &r : pr.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
            const QString inUse = rd(pr.filePath(r) + "/resource_in_use");
            const QString name = rd(pr.filePath(r) + "/path");
            rows.append({section, QStringLiteral("Power resource ") + (name.isEmpty() ? r : name),
                         inUse.isEmpty() ? QStringLiteral("—") : inUse == QLatin1String("0") ? QStringLiteral("off") : QStringLiteral("on"), 0});
        }
    }
}

// Only device nodes attributable to this PCI function are evidence for termination.
// nvidiactl, nvidia-uvm and other shared nodes still appear in diagnostics.
static QSet<QString> gpuNodes(const QString &dev) {
    QSet<QString> nodes;
    if (dev.isEmpty()) return nodes;
    const QDir drm(dev + "/drm");
    for (const QString &n : drm.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        if (QFile::exists(drm.filePath(n) + "/dev")) nodes.insert(QStringLiteral("/dev/dri/") + n);
    }
    // The NVIDIA information callback can read PCI configuration space. Skip it while the card sleeps.
    if (rd(dev + "/power/runtime_status") != QLatin1String("active")) return nodes;
    static const QRegularExpression minor(QStringLiteral("^Device Minor:[ \t]*([0-9]+)$"),
                                          QRegularExpression::MultilineOption);
    const auto match = minor.match(rd(QStringLiteral("/proc/driver/nvidia/gpus/") + dev.section('/', -1) + "/information"));
    if (match.hasMatch()) nodes.insert(QStringLiteral("/dev/nvidia") + match.captured(1));
    return nodes;
}

static quint64 processStart(const QString &base) {
    const QString stat = rd(base + "/stat");
    const qsizetype commEnd = stat.lastIndexOf(')');
    if (commEnd < 0) return 0;
    // The command can contain spaces and ')'. The suffix starts at field 3, and starttime is field 22.
    return stat.mid(commEnd + 1).split(' ', Qt::SkipEmptyParts).value(19).toULongLong();
}

static QStringList processGpuHandles(const QString &base, const QSet<QString> &nodes, bool *holdsCard) {
    const QDir fds(base + "/fd");
    QStringList held;
    char buf[256];
    for (const QString &fd : fds.entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot, QDir::NoSort)) {
        const ssize_t n = ::readlink(QFile::encodeName(fds.filePath(fd)).constData(), buf, sizeof buf);
        if (n <= 0 || n == sizeof buf) continue;
        const QString path = QString::fromUtf8(buf, n);
        if (nodes.contains(path)) *holdsCard = true;
        else if (!path.startsWith(QLatin1String("/dev/nvidia"))) continue;
        const QString name = path.section('/', -1);
        if (!held.contains(name)) held << name;
    }
    held.sort();
    return held;
}

static QList<Row> scanHolders(const QString &dev) {
    const QString section = QStringLiteral("Open handles (your processes)");
    const QSet<QString> nodes = gpuNodes(dev);
    QList<Row> out;
    const uint me = getuid();
    const QDir proc(QStringLiteral("/proc"));
    for (const QString &name : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::NoSort)) {
        const int pid = name.toInt();
        if (pid <= 0) continue;
        const QString base = proc.filePath(name);
        if (QFileInfo(base).ownerId() != me) continue;
        const quint64 started = processStart(base);
        bool holdsCard = false;
        const QStringList held = processGpuHandles(base, nodes, &holdsCard);
        if (held.isEmpty()) continue;
        const QString command = rd(base + "/comm");
        const bool canClose = holdsCard && pid > 1 && pid != getpid() && started && processStart(base) == started;
        out.append({section, QStringLiteral("%1 (%2)").arg(command, name), held.join(QStringLiteral(", ")), 0,
                    canClose ? pid : 0, canClose ? started : 0});
    }
    if (out.isEmpty()) out.append({section, QStringLiteral("none"), QStringLiteral("no process of yours has the NVIDIA device open"), 1});
    out.append({section, QStringLiteral("note"), QStringLiteral("root-owned processes (nvidia-powerd, display manager) are not visible without root"), 0});
    return out;
}

QString DgpuPage::holdersAt(const QString &dev) {
    QStringList out;
    for (const Row &h : scanHolders(dev)) {
        if (h.key == QLatin1String("none") || h.key == QLatin1String("note")) continue;
        out << h.key + QStringLiteral(" → ") + h.value;
    }
    return out.join(QStringLiteral("; "));
}

static Report gather(bool withHolders, const QString &previousDevice, const QList<Row> &holders) {
#ifdef CENTURION_HOME_TEST
    extern std::function<Report()> testDgpuSweep;
    return testDgpuSweep();
#endif
    Report r;
    const QString addr = gpuAddr();
    if (addr.isEmpty()) {
        r.verdict = QStringLiteral("NVIDIA dGPU is not on the PCI bus (iGPU-only mode, or powered off by the firmware).");
        return r;
    }
    const QString dev = QFileInfo(PCI + '/' + addr).canonicalFilePath();
    r.device = dev;
    const QString gpuSec = QStringLiteral("GPU  ") + addr;
    pmRows(gpuSec, dev, r.rows);
    const QString status = rd(dev + "/power/runtime_status"), pstate = rd(dev + "/power_state"), ctl = rd(dev + "/power/control");
    r.pmOff = ctl == QLatin1String("on");
    QStringList blockers;
    if (ctl != QLatin1String("auto")) blockers << QStringLiteral("GPU power/control = %1 (runtime PM off — udev rule missing?)").arg(ctl);
    if (rd(dev + "/d3cold_allowed") == QLatin1String("0")) blockers << QStringLiteral("d3cold_allowed = 0 on the GPU");

    // Other functions of the same card: all of them must be able to suspend.
    const QString slot = addr.section('.', 0, 0) + '.';
    const QString sibSec = QStringLiteral("Sibling functions");
    for (const QString &e : QDir(PCI).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
        if (!e.startsWith(slot) || e == addr) continue;
        const QString p = PCI + '/' + e, drv = driverOf(p), c = rd(p + "/power/control"), st = rd(p + "/power/runtime_status");
        const bool blocks = c != QLatin1String("auto") && QFileInfo::exists(p + "/driver");
        if (blocks && c == QLatin1String("on")) r.pmOff = true;
        r.rows.append({sibSec, e + QStringLiteral("  ") + className(rd(p + "/class")),
                       QStringLiteral("%1  ·  control %2  ·  %3").arg(drv, c, st), blocks ? 2 : 0});
        if (blocks) blockers << QStringLiteral("%1 (%2) power/control = %3").arg(e, drv, c);
    }

    // Upstream port: D3cold is entered by powering the slot off through it.
    const QString port = QFileInfo(dev + "/..").canonicalFilePath();
    if (QFileInfo::exists(port + "/vendor")) {
        pmRows(QStringLiteral("Upstream port  ") + port.section('/', -1), port, r.rows);
        const auto control = rd(port + "/power/control");
        if (control == QLatin1String("on")) r.pmOff = true;
        if (control != QLatin1String("auto")) blockers << QStringLiteral("upstream port power/control is not auto");
        if (rd(port + "/d3cold_allowed") == QLatin1String("0")) blockers << QStringLiteral("d3cold_allowed = 0 on the upstream port");
    }

    // Driver side.
    const QString drvSec = QStringLiteral("NVIDIA driver");
    const QString nv = QStringLiteral("/proc/driver/nvidia");
    if (!QFileInfo::exists(nv)) {
        r.rows.append({drvSec, QStringLiteral("Driver"), driverOf(dev) + QStringLiteral("  (nvidia module not loaded)"), 2});
    } else {
        for (const QString &l : rd(nv + "/version").split('\n'))
            if (l.startsWith(QLatin1String("NVRM version:"))) r.rows.append({drvSec, QStringLiteral("Version"), l.mid(13).simplified(), 0});
        for (const QString &l : rd(nv + "/gpus/" + addr + "/power").split('\n')) {
            const int i = l.indexOf(':');
            if (i <= 0) continue;
            const QString k = l.left(i).simplified(), v = l.mid(i + 1).simplified();
            if (v.isEmpty()) continue;
            int lvl = 0;
            if (k.startsWith(QLatin1String("Runtime D3"))) {
                lvl = v.startsWith(QLatin1String("Enabled")) ? 1 : 2;
                if (lvl == 2) blockers << QStringLiteral("driver reports Runtime D3 status: %1").arg(v);
            }
            r.rows.append({drvSec, k, v, lvl});
        }
        static const char *const PARAMS[] = {"DynamicPowerManagement", "DynamicPowerManagementVideoMemoryThreshold",
            "EnableS0ixPowerManagement", "S0ixPowerManagementVideoMemoryThreshold", "EnableGpuFirmware", "PreserveVideoMemoryAllocations"};
        const QStringList params = rd(nv + "/params").split('\n');
        for (const char *want : PARAMS)
            for (const QString &l : params) {
                if (l.section(':', 0, 0).trimmed() != QLatin1String(want)) continue;
                QString v = l.section(':', 1).trimmed();
                int lvl = 0;
                if (qstrcmp(want, "DynamicPowerManagement") == 0) {
                    if (v == QLatin1String("0")) { v += QStringLiteral("  — off: the GPU never sleeps"); lvl = 2; blockers << QStringLiteral("NVreg_DynamicPowerManagement=0"); }
                    else if (v == QLatin1String("1")) v += QStringLiteral("  — coarse: sleeps only while nothing has the GPU open");
                    else if (v == QLatin1String("2")) { v += QStringLiteral("  — fine-grained"); lvl = 1; }
                    else if (v == QLatin1String("3")) { v += QStringLiteral("  — driver default (fine-grained on supported notebooks)"); lvl = 1; }
                }
                r.rows.append({drvSec, QStringLiteral("NVreg_") + QLatin1String(want), v, lvl});
            }
        QStringList mods;
        for (const QString &l : rd(QStringLiteral("/proc/modules")).split('\n'))
            if (l.startsWith(QLatin1String("nvidia")))
                mods << QStringLiteral("%1 (%2)").arg(l.section(' ', 0, 0), l.section(' ', 2, 2));
        if (!mods.isEmpty()) r.rows.append({drvSec, QStringLiteral("Modules (use count)"), mods.join(QStringLiteral("  ·  ")), 0});
    }

    r.holders = (withHolders || dev != previousDevice) ? scanHolders(dev) : holders;
    r.rows += r.holders;
    QStringList who;
    for (const Row &h : std::as_const(r.holders))
        if (h.level == 0 && h.key != QLatin1String("note")) who << h.key.section(' ', 0, 0);

    // dGPU-only (MUX): no other display function → the GPU drives the panel.
    bool igpu = false;
    for (const QString &e : QDir(PCI).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System))
        if (rd(PCI + '/' + e + "/class").startsWith(QLatin1String("0x03")) && rd(PCI + '/' + e + "/vendor") != QLatin1String("0x10de")) igpu = true;

    if (status == QLatin1String("suspended")) {
        if (pstate.isEmpty() || pstate == QLatin1String("D3cold")) {
            r.level = 1;
            r.verdict = pstate.isEmpty() ? QStringLiteral("Asleep (runtime suspended).") : QStringLiteral("Asleep — D3cold: the GPU is powered off.");
        } else {
            r.level = 2;
            r.verdict = QStringLiteral("Runtime-suspended, but only in %1 — the power rail is still on.").arg(pstate);
            if (!blockers.isEmpty()) r.verdict += QStringLiteral(" Check: ") + blockers.join(QStringLiteral("; ")) + '.';
        }
    } else if (status == QLatin1String("active")) {
        if (!igpu) {
            r.verdict = QStringLiteral("Awake — dGPU-only (MUX) mode: the GPU drives the display and cannot sleep.");
        } else if (!blockers.isEmpty()) {
            r.level = 2;
            r.verdict = QStringLiteral("Awake — it cannot sleep: ") + blockers.join(QStringLiteral("; ")) + '.';
        } else {
            r.verdict = QStringLiteral("Awake — no setting blocks sleep; it is in use, or its idle timer is still running.");
        }
        if (igpu && !who.isEmpty()) r.verdict += QStringLiteral(" Open by: ") + who.join(QStringLiteral(", ")) + '.';
    } else {
        r.level = 2;
        r.verdict = QStringLiteral("Runtime PM state: %1.").arg(status.isEmpty() ? QStringLiteral("unknown") : status);
        if (status == QLatin1String("error")) r.verdict += QStringLiteral(" A suspend/resume of the GPU failed; it stays like this until the driver is rebound or the machine reboots.");
    }
    return r;
}

static QString reportText(const Report &r) {
    QString t = r.verdict + '\n', sec;
    for (const Row &row : r.rows) {
        if (row.section != sec) { sec = row.section; t += QStringLiteral("\n[") + sec + QStringLiteral("]\n"); }
        t += row.key + QStringLiteral(": ") + row.value + '\n';
    }
    return t;
}

DgpuPage::DgpuPage(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(6);

    auto *top = new QHBoxLayout;
    verdict_ = new QLabel(QStringLiteral("…"));
    verdict_->setWordWrap(true);
    top->addWidget(verdict_, 1);
    auto *bRefresh = new QPushButton(tr("Refresh"));
    glyphs::button(bRefresh, "sync");
    connect(bRefresh, &QPushButton::clicked, this, [this] { refresh(true); });
    top->addWidget(bRefresh, 0, Qt::AlignTop);
    auto *bCopy = new QPushButton(tr("Copy report"));
    glyphs::button(bCopy, "copy");
    connect(bCopy, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(shown_); });
    top->addWidget(bCopy, 0, Qt::AlignTop);
    root->addLayout(top);

    // Master switch: pin the dGPU in D0 (workaround for a card that cannot wake from D3cold).
    awake_ = new QCheckBox(tr("Keep the dGPU awake"));
    awake_->setToolTip(tr("Turns runtime PM off for the NVIDIA GPU, its sibling functions and upstream port, and forbids D3cold, "
        "so the card is never powered down. Use it when the GPU fails to wake from D3cold "
        "(\"Unable to change power state from D3cold to D0\"). Survives reboots (udev rule); costs idle power."));
    awake_->setChecked(QFile::exists(QStringLiteral("/etc/centurion/dgpu-awake")));
    connect(awake_, &QCheckBox::toggled, this, &DgpuPage::setAwake);
    auto *awakeRow = new QHBoxLayout;
    awakeRow->addWidget(awake_);
    // Runtime PM switched off by hand or by a tool, while "Keep the dGPU awake" is not on: one button puts it back.
    enablePm_ = new QPushButton(tr("Enable runtime PM"));
    glyphs::button(enablePm_, "power");
    enablePm_->setToolTip(tr("Sets power/control = auto on the GPU, its sibling functions and the upstream port, so the card can power down "
                             "when idle. Until reboot: a udev rule (or the driver's own) decides at boot."));
    enablePm_->setVisible(false);
    connect(enablePm_, &QPushButton::clicked, this, [this] {
        const QStringList off = runtimePmOff();
        if (off.isEmpty()) return;
        if (QMessageBox::question(this, tr("Enable runtime PM"), tr("Allow runtime power management on %1?").arg(off.join(QStringLiteral(", "))),
                                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        enablePm_->setEnabled(false);
        // One request per function, one after the other (the password is asked once, then kept).
        auto next = std::make_shared<std::function<void(int, QStringList)>>();
        // The step holds itself only weakly; each pending helper call holds it strongly (no reference cycle).
        *next = [this, off, weak = std::weak_ptr(next)](int i, QStringList errors) {
            if (i == off.size()) {
                enablePm_->setEnabled(true);
                if (!errors.isEmpty()) QMessageBox::warning(this, tr("Enable runtime PM"), errors.join(QLatin1Char('\n')));
                refresh(false);
                return;
            }
            sysadmin::run(QJsonObject{{QStringLiteral("op"), QStringLiteral("pci_runtime_pm")}, {QStringLiteral("device"), off[i]}, {QStringLiteral("control"), QStringLiteral("auto")}},
                          this, [next = weak.lock(), i, errors](bool ok, const QString &msg) mutable {
                if (!ok) errors << msg;
                (*next)(i + 1, errors);
            });
        };
        (*next)(0, {});
    });
    awakeRow->addWidget(enablePm_);
    awakeRow->addStretch(1);
    root->addLayout(awakeRow);

    closeProcess_ = new QPushButton(tr("Close selected GPU process…"));
    glyphs::button(closeProcess_, "stop");
    closeProcess_->setEnabled(false);
    closeProcess_->setToolTip(tr("Select a process with an open handle to this GPU. Only processes owned by your user can be closed."));
    awakeRow->addWidget(closeProcess_);
    connect(closeProcess_, &QPushButton::clicked, this, &DgpuPage::closeProcess);

    tree_ = new QTreeWidget;
    tree_->setColumnCount(2);
    tree_->setHeaderHidden(true);
    tree_->setAlternatingRowColors(true);
    tree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree_->header()->setStretchLastSection(true);
    root->addWidget(tree_, 1);
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        closeProcess_->setEnabled(!closingProcess_ && item && item->data(0, Qt::UserRole).toInt() > 0);
    });

    auto *hint = new QLabel(tr("Looking at this page does not wake the GPU. For D3cold the GPU, every sibling function and "
        "the upstream port need power/control = auto and d3cold_allowed, and the driver needs NVreg_DynamicPowerManagement "
        "2 or 3. With all of that in place a GPU that stays awake is being used — the open-handles list shows by whom."));
    hint->setWordWrap(true);
    hint->setProperty("tone", "muted");
    root->addWidget(hint);

    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        centred({verdict_, hint});
        finish(root, new ActionBar(awake_, new Keys(bCopy, primary(bRefresh), closeProcess_), enablePm_));
    }

    timer_ = new QTimer(this);
    timer_->setInterval(POLL_MS);
    pause_ = new onscreen::PollPause(this, [this] { timer_->stop(); }, [this] { if (isVisible()) { refresh(true); timer_->start(); } });
    connect(timer_, &QTimer::timeout, this, [this] {
        if (pause_->skip()) return;
        ++tick_;
        refresh(tick_ % HOLDER_EVERY == 0);
        if (tick_ % USAGE_EVERY == 0) refreshUsage();
    });
}

void DgpuPage::closeProcess() {
    const auto *item = tree_->currentItem();
    if (closingProcess_ || !item) return;
    const int pid = item->data(0, Qt::UserRole).toInt();
    const quint64 started = item->data(0, Qt::UserRole + 1).toULongLong();
    const QString device = last_.device;
    if (pid <= 1 || pid == getpid() || !started || device.isEmpty()) return;
    QMessageBox confirm(QMessageBox::Question, tr("Close GPU process"),
                       tr("Ask %1 to close? Unsaved work in that application may be lost.").arg(item->text(0)),
                       QMessageBox::Yes | QMessageBox::Cancel, this);
    confirm.setTextFormat(Qt::PlainText);
    confirm.setDefaultButton(QMessageBox::Cancel);
    if (confirm.exec() != QMessageBox::Yes) return;

    closingProcess_ = true;
    closeProcess_->setEnabled(false);
    QPointer<DgpuPage> self(this);
    QThreadPool::globalInstance()->start([self, pid, started, device] {
        QString error;
        {
            // Keep a reference to this process so PID reuse cannot redirect the signal.
            const int fd = int(::syscall(SYS_pidfd_open, pid, 0));
            if (fd < 0) {
                error = tr("Cannot open the selected process: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
            } else {
                const QString base = QStringLiteral("/proc/%1").arg(pid);
                bool holdsCard = false;
                if (devicePath() == device && QFileInfo(base).ownerId() == getuid() && processStart(base) == started)
                    processGpuHandles(base, gpuNodes(device), &holdsCard);
                if (!holdsCard || processStart(base) != started)
                    error = tr("The selected process has exited or no longer holds this GPU open.");
                else if (::syscall(SYS_pidfd_send_signal, fd, SIGTERM, nullptr, 0) < 0)
                    error = tr("Could not send the close request: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
                ::close(fd);
            }
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, error] {
            if (!self) return;
            self->closingProcess_ = false;
            self->tree_->setCurrentItem(nullptr);
            self->refresh(true);
            if (!error.isEmpty()) QMessageBox::warning(self, tr("Close GPU process"), error);
        }, Qt::QueuedConnection);
    });
}

void DgpuPage::setAwake(bool on) {
    awake_->setEnabled(false);
    privileged::run(privileged::helperPath(QStringLiteral("legion-gpu-helper")), QJsonObject{{"op", "dgpu_awake"}, {"on", on}}, this,
                    [this](const privileged::Result &r) {
        awake_->setEnabled(true);
        if (!r.ok()) {
            const bool flag = QFile::exists(QStringLiteral("/etc/centurion/dgpu-awake"));
            if (flag != awake_->isChecked()) { const QSignalBlocker b(awake_); awake_->setChecked(flag); }
            QMessageBox::warning(this, tr("Keep the dGPU awake"), r.message());
        }
        refresh(false);
    });
}

void DgpuPage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    { const QSignalBlocker b(awake_); awake_->setChecked(QFile::exists(QStringLiteral("/etc/centurion/dgpu-awake"))); }
    session_ = std::make_shared<Session>();
    tick_ = 0;
    refresh(true);
    refreshUsage();
    timer_->start();
}

void DgpuPage::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    timer_->stop();
    session_.reset();
    last_ = {};
    holders_.clear();
    shown_.clear();  // the usage rows stay: they are the first ones, and everything under them would jump when they arrive
    tree_->clear();
    verdict_->setText(QStringLiteral("…"));
    enablePm_->hide();
}

void DgpuPage::refresh(bool scanHolders) {
    if (!session_ || busy_) return;  // never stack sweeps
    std::weak_ptr<Session> session = session_;
    busy_ = true;
    QPointer<DgpuPage> self(this);
    const QList<Row> prev = holders_;
    const QString previousDevice = last_.device;
    QThreadPool::globalInstance()->start([self, session, scanHolders, previousDevice, prev] {
        Report r;
        if (!session.expired()) r = gather(scanHolders || prev.isEmpty(), previousDevice, prev);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, session, r] {
            if (!self) return;
            self->busy_ = false;
            if (session.expired()) {
                // A new showEvent may have arrived while this sweep was busy.
                if (self->session_) self->refresh(true);
                return;
            }
            self->apply(r);
        }, Qt::QueuedConnection);
    });
}

void DgpuPage::refreshUsage() {
    if (!session_ || usageBusy_) return;
    usageBusy_ = true;
    std::weak_ptr<Session> session = session_;
    QPointer<DgpuPage> self(this);
    auto done = [self, session](const QJsonObject &r) {
        if (!self) return;
        self->usageBusy_ = false;
        if (!session.expired()) self->onUsage(r);
        else if (self->session_) self->refreshUsage();
    };
#ifdef CENTURION_HOME_TEST
    extern userhelper::Callback testDgpuUsage;
    testDgpuUsage = done;
#else
    userhelper::run(QJsonObject{{QStringLiteral("op"), QStringLiteral("dgpu_usage")}}, this, done);
#endif
}

void DgpuPage::onUsage(const QJsonObject &r) {
    const QString usage = tr("Usage on battery (this app's record)");
    const QString wakes = tr("Wake-ups (last 20)");
    usageRows_.clear();
    if (r.value(QStringLiteral("ok")).toBool()) {
        const QJsonObject today = r.value(QStringLiteral("today")).toObject();
        const QJsonValue pct = today.value(QStringLiteral("awake_pct"));
        if (pct.isDouble()) {
            usageRows_.append({usage, tr("Awake today"),
                               tr("%1 % of the %2 h on battery").arg(pct.toDouble(), 0, 'f', 1)
                                   .arg(today.value(QStringLiteral("hours")).toDouble(), 0, 'f', 1),
                               r.value(QStringLiteral("level")).toInt() == 1 ? 2 : 1});
        } else {
            usageRows_.append({usage, tr("Awake today"), tr("no battery time recorded today"), 0});
        }
        const QJsonObject power = r.value(QStringLiteral("power")).toObject();
        if (power.value(QStringLiteral("delta_w")).isDouble()) {
            usageRows_.append({usage, tr("Awake against asleep"),
                               tr("about %1 W more while the dGPU is awake (awake %2 W, asleep %3 W)")
                                   .arg(power.value(QStringLiteral("delta_w")).toDouble(), 0, 'f', 1)
                                   .arg(power.value(QStringLiteral("awake_w")).toDouble(), 0, 'f', 1)
                                   .arg(power.value(QStringLiteral("asleep_w")).toDouble(), 0, 'f', 1), 0});
        } else {
            usageRows_.append({usage, tr("Awake against asleep"),
                               tr("not enough yet: at least 30 min on battery in each state"), 0});
        }
        const QJsonArray list = r.value(QStringLiteral("wakes")).toArray();
        if (list.isEmpty()) usageRows_.append({wakes, tr("none recorded yet"), QString(), 0});
        for (const QJsonValue &v : list) {
            const QJsonObject w = v.toObject();
            const QString who = w.value(QStringLiteral("holders")).toString();
            usageRows_.append({wakes, QDateTime::fromSecsSinceEpoch(w.value(QStringLiteral("t")).toInteger()).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")),
                               who.isEmpty() ? tr("no process of yours had the GPU open") : who, 0});
        }
    } else {
        usageRows_.append({usage, tr("Unavailable"), r.value(QStringLiteral("error")).toString(), 0});
    }
    if (!last_.rows.isEmpty()) apply(last_);
}

void DgpuPage::apply(const Report &sysfs) {
    const bool sameProcesses = last_.device == sysfs.device && last_.holders.size() == sysfs.holders.size()
        && std::equal(last_.holders.begin(), last_.holders.end(), sysfs.holders.begin(),
                      [](const Row &a, const Row &b) { return a.pid == b.pid && a.started == b.started; });
    last_ = sysfs;
    enablePm_->setVisible(!awake_->isChecked() && sysfs.pmOff);
    holders_ = sysfs.holders;
    Report r = sysfs;
    r.rows = usageRows_ + sysfs.rows;
    const QString text = reportText(r);
    if (text == shown_ && sameProcesses) return;
    shown_ = text;
    verdict_->setText(r.verdict);
    theme::setSheet(verdict_, QStringLiteral("font-weight:600; color:%1;").arg(r.level == 1 ? theme::OK : r.level == 2 ? theme::WARN : theme::FG_DIM));
    const int scroll = tree_->verticalScrollBar()->value();   // a refresh rebuilds the tree: keep the view where it was
    const auto *selected = tree_->currentItem();
    const int selectedPid = selected ? selected->data(0, Qt::UserRole).toInt() : 0;
    const auto selectedStart = selected ? selected->data(0, Qt::UserRole + 1).toULongLong() : 0;
    tree_->clear();
    QTreeWidgetItem *sec = nullptr;
    QString name;
    for (const Row &row : r.rows) {
        if (!sec || row.section != name) {
            name = row.section;
            sec = new QTreeWidgetItem(tree_, {name});
            sec->setFirstColumnSpanned(true);
            glyphs::cell(sec, 0, name.startsWith(QLatin1String("GPU")) ? QStringLiteral("card")
                                 : name.startsWith(QLatin1String("Upstream")) ? QStringLiteral("link")
                                 : name.startsWith(QLatin1String("NVIDIA")) ? QStringLiteral("chip")
                                 : name.startsWith(QLatin1String("Open handles")) ? QStringLiteral("list") : QStringLiteral("battery"));
            QFont f = sec->font(0);
            f.setBold(true);
            sec->setFont(0, f);
        }
        auto *it = new QTreeWidgetItem(sec, {row.key, row.value});
        if (row.pid > 0) {
            it->setData(0, Qt::UserRole, row.pid);
            it->setData(0, Qt::UserRole + 1, QVariant::fromValue(row.started));
            if (row.pid == selectedPid && row.started == selectedStart) tree_->setCurrentItem(it);
        }
        it->setToolTip(1, row.value);
        if (row.level) glyphs::cell(it, 1, row.level == 1 ? QStringLiteral("ok") : QStringLiteral("notice"));
        if (row.level) it->setForeground(1, QColor(QLatin1String(row.level == 1 ? theme::OK : theme::WARN)));
    }
    tree_->expandAll();
    tree_->verticalScrollBar()->setValue(scroll);
}
